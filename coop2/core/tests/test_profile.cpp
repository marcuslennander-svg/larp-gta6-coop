// Our own co-op profile file must stay byte-for-byte what the Rust mod writes.
#include <filesystem>

#include "proto/hash.h"
#include "proto/local_profile.h"
#include "test.h"

using namespace coop;

namespace {
// Written by Rust v4.1.4 (larp-amd\data\coop-profile-TestHost.ini).
constexpr const char* kRustProfile =
    "; Independent per-player co-op vehicle, wallet snapshot & storage\r\n"
    "[profile]\r\n"
    "personal_vehicle_name = comet7\r\n"
    "personal_vehicle_key = 0xF061C09618DF81F2\r\n"
    "weapon_loadout_idx = 0\r\n"
    "storage_items = Basic Weapon Loadout, Personal Trunk Stash, Co-op Repair Kit\r\n"
    "last_wallet_cash = 2071\r\n"
    "last_bank_cash = 0\r\n"
    "last_stash_cash = 2480\r\n";
}  // namespace

TEST(local_profile_matches_rust_file) {
    LocalProfile p = local_profile_from_ini(kRustProfile);
    CHECK_EQ(p.personal_vehicle_name, std::string("comet7"));
    CHECK_EQ(p.personal_vehicle_key, 0xF061C09618DF81F2ull);
    CHECK_EQ(p.personal_vehicle_key, model_key(kDefaultP2VehicleModel));
    CHECK_EQ(p.storage_items.size(), size_t(3));
    CHECK_EQ(p.last_wallet_cash, int64_t(2071));
    CHECK_EQ(p.last_stash_cash, int64_t(2480));
    CHECK_EQ(local_profile_to_ini(p), std::string(kRustProfile));
    // Defaults are the same profile with no cash.
    LocalProfile d = LocalProfile::defaults();
    d.last_wallet_cash = 2071;
    d.last_stash_cash = 2480;
    CHECK(d == p);
}

TEST(local_profile_bad_lines_keep_defaults) {
    LocalProfile p = local_profile_from_ini(
        "[profile]\r\npersonal_vehicle_key = 0\r\nweapon_loadout_idx = 300\r\nlast_wallet_cash = lots\r\n"
        "storage_items = \r\nweapon_loadout_idx = 2\r\n");
    CHECK_EQ(p.personal_vehicle_key, model_key(kDefaultP2VehicleModel));
    CHECK_EQ(p.weapon_loadout_idx, uint8_t(2));
    CHECK_EQ(p.last_wallet_cash, int64_t(0));
    CHECK_EQ(p.storage_items.size(), size_t(3));
    ProfileSync s = p.to_sync();
    CHECK_EQ(s.storage_items_count, 3u);
    CHECK_EQ(s.storage_summary, std::string("Basic Weapon Loadout, Personal Trunk Stash, Co-op Repair Kit"));
}

TEST(local_profile_file_roundtrip) {
    auto dir = std::filesystem::temp_directory_path() / "coop2-profile-test";
    std::filesystem::remove_all(dir);
    LocalProfileFile f;
    f.load_or_create(dir, "Show id!");
    CHECK(std::filesystem::exists(dir / "coop-profile-Show_id_.ini"));
    f.update_balances(150, 2000, 7);
    f.set_personal_vehicle(0x1234, "testcar");
    f.set_weapon_loadout(3);
    LocalProfileFile g;
    g.load_or_create(dir, "Show id!");
    CHECK(g.get() == f.get());
    CHECK_EQ(g.get().last_bank_cash, int64_t(2000));
    f.switch_player_name(dir, "Other");
    CHECK(std::filesystem::exists(dir / "coop-profile-Other.ini"));
    std::filesystem::remove_all(dir);
}
