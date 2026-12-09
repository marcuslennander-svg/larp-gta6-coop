#pragma once
// Clothes sync rules that need no game: which worn items to send, and which wardrobe items
// to switch on or off to match an outfit (port of wardrobe.rs capture / apply logic).
#include <algorithm>
#include <array>
#include <cstdint>
#include <tuple>
#include <vector>

#include "proto/packet.h"  // kMaxWornItems

namespace coop {

struct WardrobeEntry {
    uint32_t item_id = 0, slot = 0;
    std::array<uint64_t, 2> guid{};
    bool worn = false;
};

// INVENTORY_GET_INVENTORY_ID_FROM_PED returns -1 on failure; real handles often have bit 31
// set (e.g. 0xC0000003), so "inv <= 0" would reject valid inventories.
inline bool is_valid_inv_id(int32_t inv) { return inv != 0 && inv != -1; }

inline void sort_wardrobe(std::vector<WardrobeEntry>& e) {
    std::sort(e.begin(), e.end(), [](const WardrobeEntry& a, const WardrobeEntry& b) {
        return std::tie(a.slot, a.item_id) < std::tie(b.slot, b.item_id);
    });
}

// The worn item ids to send: sorted, no duplicates, at most 48.
inline std::vector<uint32_t> worn_item_ids(const std::vector<WardrobeEntry>& entries) {
    std::vector<uint32_t> ids;
    for (const auto& e : entries)
        if (e.worn) ids.push_back(e.item_id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    if (ids.size() > kMaxWornItems) ids.resize(kMaxWornItems);
    return ids;
}

// How to make a wardrobe wear `want`: `matched` items of `want` are owned here; when any are,
// `toggle` lists the entries whose worn state must flip. When none are, the caller falls back
// to the outfit preset.
struct OutfitPlan {
    size_t matched = 0;
    std::vector<size_t> toggle;
};
inline OutfitPlan plan_outfit(const std::vector<WardrobeEntry>& entries, const std::vector<uint32_t>& want) {
    OutfitPlan p;
    auto wanted = [&](uint32_t id) { return std::find(want.begin(), want.end(), id) != want.end(); };
    for (const auto& e : entries)
        if (wanted(e.item_id)) ++p.matched;
    if (p.matched == 0) return p;
    for (size_t i = 0; i < entries.size(); ++i)
        if (wanted(entries[i].item_id) != entries[i].worn) p.toggle.push_back(i);
    return p;
}

}  // namespace coop
