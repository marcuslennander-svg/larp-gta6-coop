// Clothes sync rules: inventory ids, which worn items are sent, and how an outfit is put on.
#include "proto/outfit.h"
#include "test.h"

using namespace coop;

namespace {
WardrobeEntry item(uint32_t id, uint32_t slot, bool worn) { return {id, slot, {id, slot}, worn}; }
}  // namespace

TEST(outfit_accepts_rage9_high_bit_inventory_ids) {
    // Real Jason handle seen in coop-mod.log: 0xC0000003.
    CHECK(is_valid_inv_id(static_cast<int32_t>(0xC0000003u)));
    CHECK(is_valid_inv_id(1));
    CHECK(!is_valid_inv_id(0));
    CHECK(!is_valid_inv_id(-1));
}

TEST(outfit_worn_ids_sorted_unique_capped) {
    std::vector<WardrobeEntry> e{item(30, 1, true), item(10, 2, true), item(20, 3, false), item(10, 4, true)};
    CHECK((worn_item_ids(e) == std::vector<uint32_t>{10, 30}));
    std::vector<WardrobeEntry> many;
    for (uint32_t i = 0; i < 60; ++i) many.push_back(item(1000 - i, i, true));
    auto ids = worn_item_ids(many);
    CHECK_EQ(ids.size(), kMaxWornItems);
    CHECK_EQ(ids.front(), 941u);  // the lowest ids are kept
}

TEST(outfit_sorted_by_slot_then_item) {
    std::vector<WardrobeEntry> e{item(5, 2, false), item(9, 1, false), item(3, 2, false)};
    sort_wardrobe(e);
    CHECK_EQ(e[0].item_id, 9u);
    CHECK_EQ(e[1].item_id, 3u);
    CHECK_EQ(e[2].item_id, 5u);
}

TEST(outfit_plan_flips_only_what_differs) {
    std::vector<WardrobeEntry> e{item(1, 0, true), item(2, 1, false), item(3, 2, true), item(4, 3, false)};
    OutfitPlan p = plan_outfit(e, {2, 3, 99});  // 99 is not owned here
    CHECK_EQ(p.matched, size_t(2));
    CHECK((p.toggle == std::vector<size_t>{0, 1}));  // take off 1, put on 2; 3 stays on
}

TEST(outfit_plan_without_owned_items_changes_nothing) {
    std::vector<WardrobeEntry> e{item(1, 0, true), item(2, 1, false)};
    OutfitPlan p = plan_outfit(e, {77, 78});
    CHECK_EQ(p.matched, size_t(0));
    CHECK(p.toggle.empty());  // the caller falls back to the preset outfit
    CHECK(plan_outfit(e, {}).toggle.empty());
}
