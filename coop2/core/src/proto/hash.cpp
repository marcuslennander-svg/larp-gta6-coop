#include "proto/hash.h"

#include <cctype>
#include <cstring>
#include <string>

namespace coop {
namespace {

constexpr uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

constexpr uint64_t fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

constexpr Preset kNpcPeds[] = {
    {"Private Security (M)", "s_m_x_aa_privatesecurityhighend_00"},
    {"Private Security (F)", "s_f_x_aa_privatesecurityhighend_00"},
    {"Armored SWAT", "s_m_x_aa_armoredswat_00"},
    {"Light SWAT", "s_m_x_aa_lightarmoredswat_00"},
    {"Penthouse Security", "g_m_m_penthouse_security_00"},
    {"Club Bouncer", "s_m_m_aa_bouncerhigh_00"},
    {"Guardia", "g_m_m_guardia_00"},
    {"Corporate Formal", "a_m_m_aa_corporate_formal_mixed_high_00"},
    {"Vice Tourist", "a_m_m_aa_touristhigh_mixed_mixed_high_00"},
    {"Activewear Casual", "a_m_o_aa_activewear_casual_mixed_mid_00"},
};

constexpr Preset kVehicles[] = {
    {"Comet S2 (Sports)", "comet7"},          {"Cheetah Classic (Super)", "cheetah2"},
    {"Buffalo STX (Sports)", "buffalo6"},     {"Dominator GT (Muscle)", "dominator9"},
    {"Banshee (Sports)", "banshee"},          {"Itali RSX (Super)", "italirsx"},
    {"Elegy (Sports)", "elegy"},              {"Sultan (Sports)", "sultan"},
    {"Vigero ZX (Muscle)", "vigero3"},        {"Emerus (Super)", "emerus"},
};

constexpr Preset kLoadouts[] = {
    {"Basic Weapons", "LOADOUT_CHEAT_BASIC_WEAPONS"},
    {"Gunslinger", "LOADOUT_CHEAT_GUNSLINGER_WEAPONS"},
    {"Heavy Weapons", "LOADOUT_CHEAT_HEAVY_WEAPONS"},
    {"Stealth Loadout", "LOADOUT_CHEAT_STEALTH_WEAPONS"},
};

}  // namespace

uint64_t model_key(std::string_view name) {
    std::string lower(name);
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const auto* data = reinterpret_cast<const uint8_t*>(lower.data());
    const size_t len = lower.size();
    const size_t nblocks = len / 16;
    uint64_t h1 = 0, h2 = 0;
    constexpr uint64_t C1 = 0x87c37b91114253d5ULL, C2 = 0x4cf5ad432745937fULL;

    for (size_t i = 0; i < nblocks; ++i) {
        uint64_t k1, k2;
        std::memcpy(&k1, data + i * 16, 8);
        std::memcpy(&k2, data + i * 16 + 8, 8);
        k1 *= C1; k1 = rotl(k1, 31); k1 *= C2; h1 ^= k1;
        h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
        k2 *= C2; k2 = rotl(k2, 33); k2 *= C1; h2 ^= k2;
        h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
    }

    const uint8_t* tail = data + nblocks * 16;
    uint64_t k1 = 0, k2 = 0;
    switch (len & 15) {
        case 15: k2 ^= uint64_t(tail[14]) << 48; [[fallthrough]];
        case 14: k2 ^= uint64_t(tail[13]) << 40; [[fallthrough]];
        case 13: k2 ^= uint64_t(tail[12]) << 32; [[fallthrough]];
        case 12: k2 ^= uint64_t(tail[11]) << 24; [[fallthrough]];
        case 11: k2 ^= uint64_t(tail[10]) << 16; [[fallthrough]];
        case 10: k2 ^= uint64_t(tail[9]) << 8; [[fallthrough]];
        case 9:
            k2 ^= uint64_t(tail[8]);
            k2 *= C2; k2 = rotl(k2, 33); k2 *= C1; h2 ^= k2;
            [[fallthrough]];
        case 8: k1 ^= uint64_t(tail[7]) << 56; [[fallthrough]];
        case 7: k1 ^= uint64_t(tail[6]) << 48; [[fallthrough]];
        case 6: k1 ^= uint64_t(tail[5]) << 40; [[fallthrough]];
        case 5: k1 ^= uint64_t(tail[4]) << 32; [[fallthrough]];
        case 4: k1 ^= uint64_t(tail[3]) << 24; [[fallthrough]];
        case 3: k1 ^= uint64_t(tail[2]) << 16; [[fallthrough]];
        case 2: k1 ^= uint64_t(tail[1]) << 8; [[fallthrough]];
        case 1:
            k1 ^= uint64_t(tail[0]);
            k1 *= C1; k1 = rotl(k1, 31); k1 *= C2; h1 ^= k1;
            break;
        default: break;
    }
    h1 ^= len;
    h2 ^= len;
    h1 += h2;
    h2 += h1;
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    return h1 + h2;
}

uint32_t joaat(std::string_view name) {
    uint32_t h = 0;
    for (unsigned char b : name) {
        h += static_cast<uint32_t>(std::tolower(b));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

std::span<const Preset> npc_ped_presets() { return kNpcPeds; }
std::span<const Preset> vehicle_presets() { return kVehicles; }
std::span<const Preset> weapon_loadouts() { return kLoadouts; }

const char* char_display_name(uint32_t h) {
    if (h == kCharJason) return "Jason";
    if (h == kCharLucia) return "Lucia";
    return "Custom / NPC";
}

}  // namespace coop
