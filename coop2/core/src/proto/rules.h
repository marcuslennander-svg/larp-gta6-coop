#pragma once
// Small game-independent rules both players' mods share (port of coop-proto sync.rs).
#include <cstdint>
#include <optional>

#include "proto/hash.h"

namespace coop {

// VehicleState::net_id bit: the id names a vehicle the *receiver* owns (the sender sits in
// the receiver's car, which it only sees as a copy).
constexpr uint32_t kVehIdReceiverOwned = 0x80000000u;
constexpr uint32_t kVehIdLegacy = 1;  // every car's id before cars were told apart
constexpr uint32_t kVehIdFirst = 2;   // first id handed out for our own cars
// Ids from here name the HOST's traffic cars (base + the world id the joiner shows the car
// under), so a player who gets into a shared car names the one car both games have.
constexpr uint32_t kVehIdWorldBase = 0x40000000u;
inline std::optional<uint16_t> world_vehicle_id(uint32_t id) {
    if (id < kVehIdWorldBase || id >= kVehIdWorldBase + 0x10000u) return std::nullopt;
    return static_cast<uint16_t>(id - kVehIdWorldBase);
}

inline bool is_story_char(uint32_t h) { return h == kCharJason || h == kCharLucia; }
inline uint32_t other_story_char(uint32_t h) {
    return h == kCharJason ? kCharLucia : h == kCharLucia ? kCharJason : 0;
}
// One story save, so one Jason and one Lucia per world: the joiner must not play the host's.
inline bool joiner_conflicts_with_host(uint32_t host_char, uint32_t joiner_char) {
    return is_story_char(host_char) && host_char == joiner_char;
}
inline std::optional<uint32_t> receiver_owned_vehicle_id(uint32_t net_id) {
    if (net_id & kVehIdReceiverOwned) return net_id & ~kVehIdReceiverOwned;
    return std::nullopt;
}

// Signed local - host difference in game seconds, the short way around midnight.
inline int clock_diff_secs(uint8_t lh, uint8_t lm, uint8_t ls, uint8_t hh, uint8_t hm, uint8_t hs) {
    constexpr int kDay = 24 * 3600;
    auto secs = [](int h, int m, int s) { return (h % 24) * 3600 + (m % 60) * 60 + (s % 60); };
    int raw = secs(lh, lm, ls) - secs(hh, hm, hs);
    int x = (raw + kDay + kDay / 2) % kDay;
    if (x < 0) x += kDay;
    return x - kDay / 2;
}

// Acts on a value only once it has held for a while.
template <class T>
class Debounce {
public:
    bool update(const T& v, uint64_t frame, uint64_t hold) {
        if (!value_ || !(*value_ == v)) {
            value_ = v;
            since_ = frame;
        }
        return frame >= since_ && frame - since_ >= hold;
    }
    void reset() {
        value_.reset();
        since_ = 0;
    }

private:
    std::optional<T> value_;
    uint64_t since_ = 0;
};

}  // namespace coop
