#pragma once
// Our own per-player co-op profile (data-<slot>\coop-profile-<name>.ini): personal car,
// weapon loadout, storage and the last wallet we saw. Same file format as the Rust mod's
// LocalCoopProfile (profile.rs), so profiles made by v4.x keep loading.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "proto/packet.h"

namespace coop {

struct LocalProfile {
    std::string personal_vehicle_name;
    uint64_t personal_vehicle_key = 0;
    uint8_t weapon_loadout_idx = 0;
    std::vector<std::string> storage_items;
    int64_t last_wallet_cash = 0, last_bank_cash = 0, last_stash_cash = 0;

    static LocalProfile defaults();
    // What we tell the other player (health is filled in from the live character).
    ProfileSync to_sync() const;
    bool operator==(const LocalProfile&) const = default;
};

std::string local_profile_to_ini(const LocalProfile& p);
// Missing or bad lines keep their default.
LocalProfile local_profile_from_ini(std::string_view text);

class LocalProfileFile {
public:
    // Loads data_dir\coop-profile-<name>.ini, or writes the defaults there.
    void load_or_create(const std::filesystem::path& data_dir, std::string_view player_name);
    const LocalProfile& get() const { return p_; }

    void set_personal_vehicle(uint64_t key, std::string label);
    void set_weapon_loadout(uint8_t idx);
    void switch_player_name(const std::filesystem::path& data_dir, std::string_view new_name);
    // Saves only when something changed.
    void update_balances(int64_t wallet, int64_t bank, int64_t stash);
    void save() const;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
    LocalProfile p_ = LocalProfile::defaults();
};

}  // namespace coop
