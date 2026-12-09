#pragma once
// A ped's wardrobe (GTA VI inventory tree) and its outfit: read, equip, capture and apply.
// Port of wardrobe.rs (v4.1.4); tree hashes verified on 1.0.2.1 (Kerosene wardrobe.cpp).
// Game script thread only.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "proto/outfit.h"
#include "proto/packet.h"
#include "rage/natives.h"

namespace rage {

using coop::OutfitSync;
using coop::WardrobeEntry;

// Is `ped` the persistent Jason or Lucia? Their char hash, else 0.
uint32_t detect_story_char(const NativeTable& n, Entity ped);

// The ped's inventory id and its owned clothes / hair / accessories (sorted by slot, item).
std::pair<int32_t, std::vector<WardrobeEntry>> scan_wardrobe(const NativeTable& n, Entity ped);

// Where reading the wardrobe stops, for the log when clothes sync finds nothing (read only).
std::string diagnose_wardrobe(const NativeTable& n, Entity ped);

bool equip_guid(const NativeTable& n, int32_t inv, const std::array<uint64_t, 2>& guid, bool on);

// The ped's look for the network: preset outfit (story characters) and worn items.
OutfitSync capture_outfit(const NativeTable& n, Entity ped, uint32_t char_hash, uint64_t model_key);

// Puts `o` on a story character's wardrobe. `changed` means the ped must be rebuilt to show it.
struct OutfitApply {
    bool changed = false;
    size_t matched = 0, requested = 0;
};
OutfitApply apply_outfit_to_inventory(const NativeTable& n, Entity ped, uint32_t char_hash, const OutfitSync& o);

}  // namespace rage
