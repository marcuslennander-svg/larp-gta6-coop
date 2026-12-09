#pragma once
// Playout buffer for remote snapshots (blueprint Part 3 "NetClock + Hermite"), replacing the
// Rust jitter.rs. Fixes from the blueprint audit (M2):
//  * clock offset: median of the first 5 snapshots, then a slow symmetric filter with a
//    +-2 ms deadband - no instant downward ratchet that starves the buffer;
//  * delay target = clamp(p95 send interval * 1.15 + jitter * 2, 35, 120) ms, and the playout
//    clock *slews* towards it at 0.97x..1.03x instead of jumping (no 154 ms spikes);
//  * cubic Hermite position with tangents from neighbouring snapshots, speed capped
//    (the old finite differences could reach thousands of m/s);
//  * clear() resets the statistics too, so a reconnect starts at 0 % extrapolation.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "proto/packet.h"

namespace coop {

constexpr float kPi = 3.14159265358979f;
constexpr float kTau = 6.28318530717959f;

inline float wrap_tau(float a) {
    a = std::fmod(a, kTau);
    return a < 0 ? a + kTau : a;
}

// Shortest-way angle blend in radians, result in [0, 2pi).
inline float lerp_angle_rad(float a, float b, float t) {
    float diff = wrap_tau(b - a + kPi) - kPi;
    return wrap_tau(a + diff * t);
}

inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline Vec3f lerp3(const Vec3f& a, const Vec3f& b, float t) {
    return {lerpf(a[0], b[0], t), lerpf(a[1], b[1], t), lerpf(a[2], b[2], t)};
}

// Per-type behaviour of a snapshot in the buffer.
template <class T>
struct SnapshotTraits;

template <>
struct SnapshotTraits<PlayerState> {
    static constexpr double kMaxExtrapolationMs = 150;
    static constexpr float kMaxSpeed = 40;  // m/s: sprinting, falling, ragdoll
    static bool moving(const PlayerState&) { return true; }
    static PlayerState blend(const PlayerState& a, const PlayerState& b, float t) {
        PlayerState o = b;
        o.pos = lerp3(a.pos, b.pos, t);
        o.vel = lerp3(a.vel, b.vel, t);
        o.heading = lerp_angle_rad(a.heading, b.heading, t);
        o.speed = lerpf(a.speed, b.speed, t);
        return o;
    }
};

template <>
struct SnapshotTraits<VehicleState> {
    // A moving car keeps its momentum: carry it further through a late packet.
    static constexpr double kMaxExtrapolationMs = 300;
    static constexpr float kMaxSpeed = 120;  // m/s
    // A parked, empty car must stay still even if it was nudged between snapshots.
    static bool moving(const VehicleState& s) { return s.occupied; }
    static VehicleState blend(const VehicleState& a, const VehicleState& b, float t) {
        VehicleState o = b;
        o.pos = lerp3(a.pos, b.pos, t);
        o.vel = lerp3(a.vel, b.vel, t);
        o.heading = lerp_angle_rad(a.heading, b.heading, t);
        o.speed = lerpf(a.speed, b.speed, t);
        o.steer = lerpf(a.steer, b.steer, t);
        return o;
    }
};

struct PlayoutStats {
    uint64_t received = 0, dropped_stale = 0, interpolated = 0, extrapolated = 0, held = 0;
    float jitter_ms = 0;
    double ext_ratio() const {
        uint64_t n = interpolated + extrapolated;
        return n ? double(extrapolated) / double(n) : 0.0;
    }
};

template <class T>
class PlayoutBuffer {
    using Tr = SnapshotTraits<T>;

public:
    static constexpr size_t kMaxSamples = 64;
    static constexpr double kClockResetMs = 1500;     // sender clock moved this far: peer restarted
    static constexpr uint32_t kStaleResetCount = 20;  // this many very old packets: seq restarted
    static constexpr float kMaxJumpM = 30;            // further between snapshots = teleport
    static constexpr float kMaxLearnedIntervalMs = 200;  // longer gaps are pauses, not the rate
    static constexpr double kMaxSlew = 0.03;          // playout runs at 0.97x .. 1.03x
    static constexpr double kSnapMs = 300;            // further off than this: jump, don't slew

    PlayoutBuffer(double min_delay_ms = 35, double max_delay_ms = 120)
        : min_delay_(min_delay_ms), max_delay_(max_delay_ms) {}

    // Everything starts over, statistics included (reconnect).
    void clear() {
        reset_timeline();
        stats_ = {};
    }

    const PlayoutStats& stats() const { return stats_; }
    size_t buffered() const { return samples_.size(); }
    std::optional<T> peek_latest() const {
        if (samples_.empty()) return std::nullopt;
        return samples_.back().state;
    }

    // p95 of recent sender intervals (ms); 33 until learned.
    float send_interval_p95() const {
        if (intervals_.empty()) return 33.0f;
        std::array<float, kIntervalRing> tmp{};
        size_t n = intervals_.size();
        std::copy(intervals_.begin(), intervals_.end(), tmp.begin());
        size_t k = std::min(n - 1, static_cast<size_t>(std::ceil(0.95 * double(n))) - 1);
        std::nth_element(tmp.begin(), tmp.begin() + static_cast<ptrdiff_t>(k), tmp.begin() + static_cast<ptrdiff_t>(n));
        return tmp[k];
    }

    double target_delay_ms() const {
        double d = double(send_interval_p95()) * 1.15 + double(stats_.jitter_ms) * 2.0;
        return std::clamp(d, min_delay_, max_delay_);
    }

    void push(uint64_t recv_ms, const T& state) {
        ++stats_.received;
        bool is_new = true;
        if (latest_seq_) {
            int32_t delta = static_cast<int32_t>(state.seq - *latest_seq_);
            if (delta <= -48) {
                ++stats_.dropped_stale;
                if (++stale_in_row_ < kStaleResetCount && !clock_jumped(recv_ms, state.tick_ms)) return;
                reset_timeline();  // sender restarted its counters
            } else if (delta <= 0) {
                is_new = false;
            }
        }
        stale_in_row_ = 0;

        int64_t sender_ms = unwrap_tick(state.tick_ms);
        double d = double(recv_ms) - double(sender_ms);
        // Only fresh snapshots move the clock; keep-alive resends of an old one would drag it.
        if (is_new || !offset_) {
            if (offset_ && std::abs(d - *offset_) > kClockResetMs) {
                reset_timeline();
                sender_ms = state.tick_ms;
                d = double(recv_ms) - double(sender_ms);
            }
            update_offset(d);
        }

        if (is_new) {
            if (last_arrival_ && last_sender_) {
                float arrival_diff = float(double(recv_ms) - double(*last_arrival_));
                float sender_diff = float(sender_ms - *last_sender_);
                if (sender_diff > 0) {
                    float jd = std::min(std::abs(arrival_diff - sender_diff), 250.0f);
                    stats_.jitter_ms += (jd - stats_.jitter_ms) / 16.0f;
                    if (sender_diff <= kMaxLearnedIntervalMs) push_interval(sender_diff);
                }
            }
            latest_seq_ = state.seq;
            last_arrival_ = recv_ms;
            last_sender_ = sender_ms;
        }

        // Same seq again (a keep-alive resend): keep the first copy, it has the real timing.
        for (const auto& s : samples_)
            if (s.state.seq == state.seq) return;
        auto it = std::find_if(samples_.begin(), samples_.end(), [&](const Sample& s) { return s.sender_ms > sender_ms; });
        samples_.insert(it, Sample{sender_ms, state});
        while (samples_.size() > kMaxSamples) samples_.erase(samples_.begin());
    }

    // The blended remote state for local time now_ms. Call once per game frame.
    std::optional<T> sample(uint64_t now_ms) {
        if (samples_.empty()) return std::nullopt;
        if (samples_.size() == 1) return samples_[0].state;
        const double play = advance_clock(now_ms);

        // Forget snapshots we can never need again (keep two before the playout point).
        size_t keep_from = 0;
        for (size_t i = 0; i < samples_.size(); ++i)
            if (double(samples_[i].sender_ms) < play - 1000.0) keep_from = i + 1;
        keep_from = std::min(keep_from, samples_.size() - 2);
        if (keep_from) samples_.erase(samples_.begin(), samples_.begin() + static_cast<ptrdiff_t>(keep_from));
        const size_t n = samples_.size();

        if (play <= double(samples_[0].sender_ms)) {
            ++stats_.held;
            return samples_[0].state;
        }
        for (size_t i = 0; i + 1 < n; ++i) {
            const Sample& a = samples_[i];
            const Sample& b = samples_[i + 1];
            if (play >= double(a.sender_ms) && play <= double(b.sender_ms)) {
                ++stats_.interpolated;
                return interpolate(i, play);
            }
        }

        // Ran past the newest snapshot: keep moving briefly, then hold.
        ++stats_.extrapolated;
        const Sample& b = samples_[n - 1];
        T out = b.state;
        if (!Tr::moving(b.state)) {
            out.vel = {0, 0, 0};
            return out;
        }
        double late = play - double(b.sender_ms);
        double over = std::min(late, Tr::kMaxExtrapolationMs);
        auto v = tangent(n - 1);
        if (v) {
            float dt = float(over / 1000.0);
            for (int k = 0; k < 3; ++k) out.pos[k] += (*v)[k] * dt;
            // Once the position holds, the velocity must too: a car told to keep going while
            // held in place shudders back and forth.
            out.vel = late > over ? Vec3f{0, 0, 0} : *v;
        }
        return out;
    }

private:
    static constexpr size_t kIntervalRing = 32;

    struct Sample {
        int64_t sender_ms;  // sender capture time, unwrapped to 64 bits
        T state;
    };

    void reset_timeline() {
        samples_.clear();
        latest_seq_.reset();
        last_sender_.reset();
        last_arrival_.reset();
        offset_.reset();
        lock_samples_.clear();
        intervals_.clear();
        stale_in_row_ = 0;
        play_.reset();
        last_now_.reset();
        stats_.jitter_ms = 0;
    }

    int64_t unwrap_tick(uint32_t tick) const {
        if (!last_sender_) return tick;
        return *last_sender_ + static_cast<int32_t>(tick - static_cast<uint32_t>(*last_sender_));
    }

    bool clock_jumped(uint64_t recv_ms, uint32_t tick) const {
        if (!offset_) return false;
        double d = double(recv_ms) - double(unwrap_tick(tick));
        return std::abs(d - *offset_) > kClockResetMs;
    }

    void update_offset(double d) {
        if (lock_samples_.size() < 5) {
            lock_samples_.push_back(d);
            if (lock_samples_.size() == 5) {
                auto tmp = lock_samples_;
                std::nth_element(tmp.begin(), tmp.begin() + 2, tmp.end());
                offset_ = tmp[2];  // median lock
            } else {
                offset_ = offset_ ? std::min(*offset_, d) : d;  // until locked: fastest packet
            }
            return;
        }
        double err = d - *offset_;
        if (std::abs(err) > 2.0) *offset_ += err * 0.005;  // slow, symmetric, with deadband
    }

    void push_interval(float ms) {
        if (intervals_.size() == kIntervalRing) intervals_.erase(intervals_.begin());
        intervals_.push_back(ms);
    }

    // Moves the playout point (sender timeline) for this frame and returns it.
    double advance_clock(uint64_t now_ms) {
        double target = double(now_ms) - offset_.value_or(0.0) - target_delay_ms();
        if (!play_ || !last_now_ || now_ms < *last_now_) {
            play_ = target;
        } else {
            double dt = std::min(double(now_ms - *last_now_), 250.0);
            double err = target - (*play_ + dt);
            if (std::abs(err) > kSnapMs) {
                play_ = target;
            } else {
                double rate = 1.0 + std::clamp(err / 1000.0, -kMaxSlew, kMaxSlew);
                *play_ += dt * rate;
            }
        }
        last_now_ = now_ms;
        return *play_;
    }

    // Velocity at snapshot i from its neighbours (m/s), capped; nullopt across a teleport.
    std::optional<Vec3f> segment_velocity(size_t i, size_t j) const {
        const Sample& a = samples_[i];
        const Sample& b = samples_[j];
        float dt = float(b.sender_ms - a.sender_ms) / 1000.0f;
        if (dt < 0.004f || dt > 0.5f) return std::nullopt;
        Vec3f d{b.state.pos[0] - a.state.pos[0], b.state.pos[1] - a.state.pos[1], b.state.pos[2] - a.state.pos[2]};
        float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (len > kMaxJumpM) return std::nullopt;
        Vec3f v{d[0] / dt, d[1] / dt, d[2] / dt};
        float sp = len / dt;
        if (sp > Tr::kMaxSpeed) {
            float k = Tr::kMaxSpeed / sp;
            v = {v[0] * k, v[1] * k, v[2] * k};
        }
        return v;
    }

    std::optional<Vec3f> tangent(size_t i) const {
        const size_t n = samples_.size();
        std::optional<Vec3f> before = i > 0 ? segment_velocity(i - 1, i) : std::nullopt;
        std::optional<Vec3f> after = i + 1 < n ? segment_velocity(i, i + 1) : std::nullopt;
        if (before && after) return lerp3(*before, *after, 0.5f);
        return before ? before : after;
    }

    T interpolate(size_t i, double play) const {
        const Sample& a = samples_[i];
        const Sample& b = samples_[i + 1];
        double span = double(b.sender_ms - a.sender_ms);
        float t = span <= 0 ? 1.0f : std::clamp(float((play - double(a.sender_ms)) / span), 0.0f, 1.0f);
        T out = Tr::blend(a.state, b.state, t);
        if (!Tr::moving(b.state)) {
            out.vel = {0, 0, 0};
            return out;
        }
        auto seg = segment_velocity(i, i + 1);
        if (!seg) return out;  // teleport: plain blend, no made-up speed
        Vec3f m0 = tangent(i).value_or(*seg), m1 = tangent(i + 1).value_or(*seg);
        float h = float(span / 1000.0);
        float t2 = t * t, t3 = t2 * t;
        float h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t, h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
        float d00 = 6 * t2 - 6 * t, d10 = 3 * t2 - 4 * t + 1, d01 = -6 * t2 + 6 * t, d11 = 3 * t2 - 2 * t;
        for (int k = 0; k < 3; ++k) {
            float p0 = a.state.pos[k], p1 = b.state.pos[k];
            out.pos[k] = h00 * p0 + h10 * h * m0[k] + h01 * p1 + h11 * h * m1[k];
            out.vel[k] = (d00 * p0 + d10 * h * m0[k] + d01 * p1 + d11 * h * m1[k]) / h;
        }
        return out;
    }

    double min_delay_, max_delay_;
    std::vector<Sample> samples_;
    std::optional<uint32_t> latest_seq_;
    std::optional<int64_t> last_sender_;
    std::optional<uint64_t> last_arrival_;
    std::optional<double> offset_;
    std::vector<double> lock_samples_;
    std::vector<float> intervals_;
    uint32_t stale_in_row_ = 0;
    std::optional<double> play_;
    std::optional<uint64_t> last_now_;
    PlayoutStats stats_;
};

using PlayerPlayout = PlayoutBuffer<PlayerState>;
using VehiclePlayout = PlayoutBuffer<VehicleState>;

}  // namespace coop
