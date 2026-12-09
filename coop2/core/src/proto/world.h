#pragma once
// Host clock / season / weather rules the joiner follows (port of engine.rs v4.1.4 helpers).
#include <cstdint>
#include <optional>
#include <string>

namespace coop {

// Game seconds two clocks may differ before the joiner's clock is set to the host's.
constexpr int kClockToleranceSecs = 20;

struct WeatherMix {
    uint32_t prev = 0, next = 0;
    float blend = 0;  // 0..1 from prev to next
};

// Two weather states look the same when they show the same single weather (one type, or a
// blend at either end), or the same pair less than 5% apart. After a blend reaches 100% the
// game moves on by itself (next becomes prev at 0%), which must not count as a difference.
inline bool weather_looks_same(const WeatherMix& a, const WeatherMix& b) {
    constexpr float kNear = 0.05f;
    auto single = [](const WeatherMix& w) -> std::optional<uint32_t> {
        if (w.prev == w.next || w.blend <= kNear) return w.prev;
        if (w.blend >= 1.0f - kNear) return w.next;
        return std::nullopt;
    };
    auto sa = single(a), sb = single(b);
    if (sa && sb) return *sa == *sb;
    if (!sa && !sb) {
        float d = a.blend - b.blend;
        return a.prev == b.prev && a.next == b.next && (d < 0 ? -d : d) <= kNear;
    }
    return false;
}

// One of the game's four seasons by hash, else nullptr.
const char* season_name(uint32_t hash);
// A base weather name (upper case) by hash, else the hash in hex.
std::string weather_name(uint32_t hash);

}  // namespace coop
