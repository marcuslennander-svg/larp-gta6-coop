// Host weather / season rules the joiner follows (Rust weather_tests ported).
#include "proto/hash.h"
#include "proto/world.h"
#include "test.h"

using namespace coop;

TEST(finished_blend_matches_the_next_transition) {
    // Host held at storm -> rain 100%; our game moved on to rain -> X at 2%.
    CHECK(weather_looks_same({1, 2, 1.0f}, {2, 9, 0.02f}));
    CHECK(!weather_looks_same({1, 2, 1.0f}, {2, 9, 0.30f}));
    CHECK(weather_looks_same({1, 2, 0.50f}, {1, 2, 0.53f}));
    CHECK(!weather_looks_same({1, 2, 0.50f}, {1, 2, 0.60f}));
    CHECK(!weather_looks_same({1, 2, 0.50f}, {1, 3, 0.50f}));
    CHECK(weather_looks_same({4, 4, 0.7f}, {4, 8, 0.0f}));
    CHECK(!weather_looks_same({4, 4, 0.0f}, {5, 5, 0.0f}));
}

TEST(weather_and_season_names) {
    CHECK_EQ(weather_name(joaat("rain")), std::string("RAIN"));
    CHECK_EQ(weather_name(0x12345678), std::string("0x12345678"));
    CHECK_EQ(std::string(season_name(joaat("summer"))), std::string("summer"));
    CHECK(season_name(0x12345678) == nullptr);
}
