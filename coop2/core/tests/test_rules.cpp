// Same cases as the Rust sync.rs tests.
#include <utility>

#include "proto/rules.h"
#include "test.h"

using namespace coop;

TEST(protagonist_rules) {
    CHECK(is_story_char(kCharJason) && is_story_char(kCharLucia));
    CHECK(!is_story_char(0) && !is_story_char(0x1234));
    CHECK_EQ(other_story_char(kCharJason), kCharLucia);
    CHECK_EQ(other_story_char(kCharLucia), kCharJason);
    CHECK_EQ(other_story_char(0), 0u);
    CHECK(joiner_conflicts_with_host(kCharJason, kCharJason));
    CHECK(!joiner_conflicts_with_host(kCharJason, kCharLucia));
    CHECK(!joiner_conflicts_with_host(0, 0));
}

TEST(clock_diff_wraps_midnight) {
    CHECK_EQ(clock_diff_secs(12, 0, 30, 12, 0, 0), 30);
    CHECK_EQ(clock_diff_secs(12, 0, 0, 12, 1, 0), -60);
    CHECK_EQ(clock_diff_secs(0, 0, 10, 23, 59, 50), 20);
    CHECK_EQ(clock_diff_secs(23, 59, 50, 0, 0, 10), -20);
    int d = clock_diff_secs(6, 0, 0, 18, 0, 0);
    CHECK(d == 12 * 3600 || d == -12 * 3600);
    (void)clock_diff_secs(255, 255, 255, 0, 0, 0);
}

TEST(vehicle_ids) {
    CHECK(!receiver_owned_vehicle_id(kVehIdLegacy));
    CHECK(!receiver_owned_vehicle_id(7));
    CHECK(receiver_owned_vehicle_id(kVehIdReceiverOwned | 7) == 7u);
    CHECK(kVehIdFirst != kVehIdLegacy);
    // Host traffic cars: base + world id, also when named as the receiver's car.
    CHECK(world_vehicle_id(kVehIdWorldBase + 0x1234) == uint16_t(0x1234));
    CHECK(!world_vehicle_id(kVehIdWorldBase - 1));
    CHECK(!world_vehicle_id(kVehIdWorldBase + 0x10000));
    CHECK(!world_vehicle_id(7));
    auto r = receiver_owned_vehicle_id(kVehIdReceiverOwned | (kVehIdWorldBase + 5));
    CHECK(r && world_vehicle_id(*r) == uint16_t(5));
}

TEST(debounce_waits_for_a_stable_value) {
    Debounce<std::pair<uint32_t, uint64_t>> d;
    CHECK(!d.update({1, 0}, 100, 25));
    CHECK(!d.update({1, 0}, 120, 25));
    CHECK(d.update({1, 0}, 125, 25));
    CHECK(!d.update({2, 0}, 126, 25));
    CHECK(!d.update({2, 0}, 150, 25));
    CHECK(d.update({2, 0}, 151, 25));
    Debounce<int> z;
    CHECK(z.update(5, 3, 0));
}
