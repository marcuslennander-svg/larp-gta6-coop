#pragma once
// Game hashes and verified presets (port of coop-proto hash.rs).
#include <cstdint>
#include <span>
#include <string_view>

namespace coop {

// 64-bit model key: low 64 bits of MurmurHash3_x64_128(seed 0) over the lowercased name.
uint64_t model_key(std::string_view name);
// 32-bit RAGE Jenkins one-at-a-time hash (lowercased).
uint32_t joaat(std::string_view name);

// Verified persistent protagonist hashes (PERSCHAR).
constexpr uint32_t kCharJason = 0x072B3FF4;
constexpr uint32_t kCharLucia = 0xD058819F;

constexpr const char* kDefaultP2PedModel = "s_m_x_aa_privatesecurityhighend_00";
constexpr const char* kDefaultP2VehicleModel = "comet7";
constexpr const char* kProtagonistPedModel = "player_story000_00";

struct Preset {
    const char* label;
    const char* name;
};

// Verified working NPC ped models for menu switching.
std::span<const Preset> npc_ped_presets();
// Verified working personal vehicle models.
std::span<const Preset> vehicle_presets();
// Verified weapon storage loadouts (GIVE_WEAPON_COLLECTION_TO_PED).
std::span<const Preset> weapon_loadouts();

const char* char_display_name(uint32_t char_hash);

}  // namespace coop
