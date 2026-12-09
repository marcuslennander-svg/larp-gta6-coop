// Playout buffer: the Rust jitter.rs behaviour that still applies, plus the blueprint fixes.
#include <cmath>

#include "proto/playout.h"
#include "test.h"

using namespace coop;

namespace {

PlayerState mk(uint32_t seq, uint32_t tick, float x, float heading = 0) {
    PlayerState s;
    s.seq = seq;
    s.tick_ms = tick;
    s.pos = {x, 0, 10};
    s.heading = heading;
    return s;
}

bool near(float a, float b, float eps) { return std::abs(a - b) < eps; }

}  // namespace

TEST(interpolates_position_and_shortest_heading_wrap) {
    PlayerPlayout jb(100, 100);
    jb.push(1000, mk(1, 0, 0, 6.18f));
    jb.push(1100, mk(2, 100, 10, 0.10f));
    auto s = jb.sample(1150);  // offset 1000, delay 100 -> sender time 50 = halfway
    CHECK(s && near(s->pos[0], 5.0f, 1e-3f));
    CHECK(s && (s->heading < 0.3f || s->heading > 6.0f));
}

TEST(reorders_out_of_order_packets_and_drops_very_stale) {
    PlayerPlayout jb(50, 50);
    jb.push(1000, mk(100, 1000, 10));
    jb.push(1060, mk(102, 1060, 20));
    jb.push(1065, mk(101, 1030, 15));
    jb.push(1070, mk(40, 1040, 0));
    CHECK_EQ(jb.stats().dropped_stale, 1u);
    CHECK_EQ(jb.buffered(), 3u);
    auto s = jb.sample(1030 + 50);  // offset 0 (fastest), sender time 1030 = seq 101
    CHECK(s && near(s->pos[0], 15.0f, 0.05f));
}

TEST(velocity_is_continuous_across_snapshots) {
    // Accelerating: x = 0, .25, .75, 1.5, 2.5 every 50 ms (segment speeds 5, 10, 15, 20 m/s).
    PlayerPlayout jb(20, 20);
    const float xs[] = {0, 0.25f, 0.75f, 1.5f, 2.5f};
    for (uint32_t i = 0; i < 5; ++i) jb.push(1000 + i * 50, mk(i, i * 50, xs[i]));
    // offset locks at the 5th sample's median = 1000. Around sender time 100 (x = 0.75):
    auto before = jb.sample(1000 + 99 + 20);
    PlayerPlayout jb2(20, 20);
    for (uint32_t i = 0; i < 5; ++i) jb2.push(1000 + i * 50, mk(i, i * 50, xs[i]));
    auto after = jb2.sample(1000 + 101 + 20);
    CHECK(before && after);
    if (before && after) {
        CHECK(near(before->vel[0], after->vel[0], 0.5f));
        CHECK(near(before->vel[0], 12.5f, 0.5f));  // average of the 10 and 15 m/s segments
        CHECK(near(before->pos[0], 0.75f, 0.03f));
    }
}

TEST(held_position_after_long_gap_has_no_velocity) {
    PlayerPlayout jb(20, 20);
    jb.push(1000, mk(1, 0, 0));
    jb.push(1050, mk(2, 50, 1));
    auto moving = jb.sample(1000 + 100 + 20);
    CHECK(moving && moving->vel[0] > 10.0f);
    PlayerPlayout jb2(20, 20);
    jb2.push(1000, mk(1, 0, 0));
    jb2.push(1050, mk(2, 50, 1));
    auto held = jb2.sample(1000 + 2000 + 20);
    CHECK(held && held->vel == Vec3f{0, 0, 0});
}

TEST(delay_is_low_on_a_fast_steady_link) {
    PlayerPlayout jb;
    for (uint32_t i = 0; i < 20; ++i) jb.push(1000 + i * 16, mk(i, i * 16, float(i)));
    CHECK(jb.target_delay_ms() <= 40);
}

TEST(delay_covers_slow_senders) {
    // A game at ~17 fps sends a fresh snapshot every ~59 ms: delay must exceed one interval.
    PlayerPlayout jb;
    for (uint32_t i = 0; i < 30; ++i) jb.push(1000 + i * 59, mk(i, i * 59, float(i)));
    double d = jb.target_delay_ms();
    CHECK(d >= 65 && d <= 80);
}

TEST(delay_never_exceeds_the_cap) {
    // Blueprint: no 154 ms spikes - the target is capped at 120 ms even on a terrible link.
    PlayerPlayout jb;
    uint64_t arrival = 1000;
    for (uint32_t i = 0; i < 40; ++i) {
        arrival += (i % 2) ? 10 : 190;  // wildly uneven arrivals
        jb.push(arrival, mk(i, i * 100, float(i)));
    }
    CHECK(jb.target_delay_ms() <= 120.0);
}

TEST(playout_clock_slews_instead_of_jumping) {
    // Steady 30 ms sender; then the link gets jittery so the target delay rises.
    // Successive samples 16 ms apart must never move the playout point by more than 16 ms * 1.03.
    PlayerPlayout jb;
    uint32_t seq = 0;
    for (; seq < 10; ++seq) jb.push(1000 + seq * 30, mk(seq, seq * 30, float(seq)));
    std::optional<float> prev_x;
    for (int f = 0; f < 60; ++f) {
        uint64_t now = 1300 + uint64_t(f) * 16;
        // keep feeding, with growing jitter
        while (seq * 30 + 1000 <= now) {
            uint64_t jitter = (seq % 3) * 25;
            jb.push(1000 + seq * 30 + jitter, mk(seq, seq * 30, float(seq)));
            ++seq;
        }
        auto s = jb.sample(now);
        CHECK(s.has_value());
        if (s && prev_x) {
            // 1 m per 30 ms sender time -> 16 ms * 1.03 of playout = at most ~0.55 m per frame
            CHECK(s->pos[0] - *prev_x <= 16.0f * 1.03f / 30.0f + 0.02f);
            CHECK(s->pos[0] - *prev_x >= 0.0f);
        }
        if (s) prev_x = s->pos[0];
    }
}

TEST(motion_follows_sender_clock_not_arrival_jitter) {
    PlayerPlayout jb(100, 100);
    const uint64_t arrivals[] = {1000, 1075, 1121, 1190, 1240, 1318, 1361};
    for (uint32_t i = 0; i < 7; ++i) jb.push(arrivals[i], mk(i, i * 60, float(i)));
    std::optional<float> prev;
    for (uint64_t k = 0; k < 12; ++k) {
        auto s = jb.sample(1260 + k * 20);
        CHECK(s.has_value());
        if (s && prev) CHECK(near(s->pos[0] - *prev, 1.0f / 3.0f, 0.02f));
        if (s) prev = s->pos[0];
    }
}

TEST(speed_is_capped_on_bad_snapshots) {
    // 25 m in 5 ms would be 5000 m/s: the tangent must be capped at 40 m/s for a person.
    PlayerPlayout jb(20, 20);
    jb.push(1000, mk(1, 0, 0));
    jb.push(1005, mk(2, 5, 25));
    jb.push(1100, mk(3, 100, 25));
    auto s = jb.sample(1000 + 50 + 20);
    CHECK(s.has_value());
    if (s) {
        float sp = std::sqrt(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1]);
        CHECK(sp <= 41.0f);
    }
}

TEST(extrapolation_is_capped) {
    PlayerPlayout jb(100, 100);
    jb.push(1000, mk(1, 0, 0));
    jb.push(1100, mk(2, 100, 1));  // 10 m/s
    auto s = jb.sample(5000);      // at most 150 ms of extra movement (1.5 m)
    CHECK(s && near(s->pos[0], 2.5f, 1e-3f));
    CHECK_EQ(jb.stats().extrapolated, 1u);
}

TEST(keepalive_resend_does_not_add_samples_or_jitter) {
    PlayerPlayout jb;
    jb.push(1000, mk(1, 0, 0));
    jb.push(1050, mk(2, 50, 1));
    jb.push(1300, mk(2, 50, 1));
    jb.push(1550, mk(2, 50, 1));
    CHECK_EQ(jb.buffered(), 2u);
    CHECK(jb.stats().jitter_ms < 0.01f);
}

TEST(sender_restart_resets_timeline) {
    PlayerPlayout jb(50, 50);
    for (uint32_t i = 0; i < 10; ++i) jb.push(1000 + i * 50, mk(1000 + i, 500000 + i * 50, float(i)));
    jb.push(2000, mk(1, 10, 100));
    jb.push(2050, mk(2, 60, 101));
    CHECK_EQ(jb.buffered(), 2u);
    auto s = jb.sample(2050 + 50);
    CHECK(s && s->pos[0] >= 100.0f);
}

TEST(clear_resets_statistics_for_a_reconnect) {
    PlayerPlayout jb(20, 20);
    jb.push(1000, mk(1, 0, 0));
    jb.push(1050, mk(2, 50, 1));
    jb.sample(9000);
    CHECK(jb.stats().extrapolated == 1 && jb.stats().received == 2);
    jb.clear();
    CHECK(jb.stats().extrapolated == 0 && jb.stats().received == 0 && jb.stats().ext_ratio() == 0.0);
    CHECK_EQ(jb.buffered(), 0u);
}

TEST(parked_vehicle_does_not_drift) {
    VehiclePlayout vb;
    auto mkv = [](uint32_t seq, uint32_t tick, float x) {
        VehicleState v;
        v.seq = seq;
        v.tick_ms = tick;
        v.pos = {x, 0, 0};
        v.occupied = false;
        return v;
    };
    vb.push(1000, mkv(1, 0, 0));
    vb.push(1050, mkv(2, 50, 0.5f));
    auto s = vb.sample(9000);
    CHECK(s && near(s->pos[0], 0.5f, 1e-3f) && s->vel == Vec3f{0, 0, 0});
}

TEST(parked_updates_do_not_inflate_delay_when_driving_starts) {
    VehiclePlayout vb;
    auto mkv = [](uint32_t seq, uint32_t tick, bool occ) {
        VehicleState v;
        v.seq = seq;
        v.tick_ms = tick;
        v.occupied = occ;
        return v;
    };
    for (uint32_t i = 0; i < 10; ++i) vb.push(1000 + i * 1200, mkv(i * 20, i * 1200, false));
    for (uint32_t i = 0; i < 3; ++i) vb.push(1000 + 12000 + i * 59, mkv(200 + i, 12000 + i * 59, true));
    CHECK(vb.target_delay_ms() <= 80);
}

TEST(lerp_angle_takes_the_short_way) {
    CHECK(near(lerp_angle_rad(6.0f, 0.2f, 0.5f), wrap_tau(6.0f + 0.2416f), 0.01f));
    CHECK(near(lerp_angle_rad(1.0f, 2.0f, 0.5f), 1.5f, 1e-4f));
}
