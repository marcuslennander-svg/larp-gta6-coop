#include "proto/local_profile.h"

#include <sstream>

#include "proto/hash.h"
#include "proto/ini_util.h"
#include "proto/peer_store.h"

namespace coop {
namespace {

std::string join(const std::vector<std::string>& items) {
    std::string s;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) s += ", ";
        s += items[i];
    }
    return s;
}

std::filesystem::path profile_path(const std::filesystem::path& data_dir, std::string_view name) {
    return data_dir / ("coop-profile-" + peer_file_stem(name) + ".ini");
}

}  // namespace

LocalProfile LocalProfile::defaults() {
    LocalProfile p;
    p.personal_vehicle_name = kDefaultP2VehicleModel;
    p.personal_vehicle_key = model_key(kDefaultP2VehicleModel);
    p.storage_items = {"Basic Weapon Loadout", "Personal Trunk Stash", "Co-op Repair Kit"};
    return p;
}

ProfileSync LocalProfile::to_sync() const {
    ProfileSync s;
    s.wallet_cash = last_wallet_cash;
    s.bank_cash = last_bank_cash;
    s.stash_cash = last_stash_cash;
    s.personal_vehicle_key = personal_vehicle_key;
    s.personal_vehicle_name = personal_vehicle_name;
    s.weapon_loadout_idx = weapon_loadout_idx;
    s.storage_items_count = static_cast<uint32_t>(storage_items.size());
    s.storage_summary = join(storage_items);
    return s;
}

std::string local_profile_to_ini(const LocalProfile& p) {
    using ini::fmt;
    std::string s;
    s += "; Independent per-player co-op vehicle, wallet snapshot & storage\r\n";
    s += "[profile]\r\n";
    s += "personal_vehicle_name = " + p.personal_vehicle_name + "\r\n";
    s += fmt("personal_vehicle_key = 0x%016llX\r\n", static_cast<unsigned long long>(p.personal_vehicle_key));
    s += fmt("weapon_loadout_idx = %u\r\n", p.weapon_loadout_idx);
    s += "storage_items = " + join(p.storage_items) + "\r\n";
    s += fmt("last_wallet_cash = %lld\r\n", static_cast<long long>(p.last_wallet_cash));
    s += fmt("last_bank_cash = %lld\r\n", static_cast<long long>(p.last_bank_cash));
    s += fmt("last_stash_cash = %lld\r\n", static_cast<long long>(p.last_stash_cash));
    return s;
}

LocalProfile local_profile_from_ini(std::string_view text) {
    using namespace ini;
    LocalProfile p = LocalProfile::defaults();
    std::istringstream in{std::string(text)};
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '[') continue;
        auto eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = lower(trim(std::string_view(t).substr(0, eq)));
        std::string val = trim(std::string_view(t).substr(eq + 1));
        if (key == "personal_vehicle_name") {
            if (!val.empty()) p.personal_vehicle_name = val;
        } else if (key == "personal_vehicle_key") {
            if (auto n = parse_u64(val); n && *n) p.personal_vehicle_key = *n;
        } else if (key == "weapon_loadout_idx") {
            if (auto n = parse_u64(val); n && *n <= 255 && val.find('x') == std::string::npos)
                p.weapon_loadout_idx = static_cast<uint8_t>(*n);
        } else if (key == "storage_items") {
            if (!val.empty()) {
                p.storage_items.clear();
                for (auto& item : split_commas(val))
                    if (!item.empty()) p.storage_items.push_back(item);
            }
        } else if (key == "last_wallet_cash") {
            if (auto n = parse_i64(val)) p.last_wallet_cash = *n;
        } else if (key == "last_bank_cash") {
            if (auto n = parse_i64(val)) p.last_bank_cash = *n;
        } else if (key == "last_stash_cash") {
            if (auto n = parse_i64(val)) p.last_stash_cash = *n;
        }
    }
    return p;
}

void LocalProfileFile::load_or_create(const std::filesystem::path& data_dir, std::string_view player_name) {
    path_ = profile_path(data_dir, player_name);
    if (auto text = ini::read_text(path_)) {
        p_ = local_profile_from_ini(*text);
    } else {
        p_ = LocalProfile::defaults();
        save();
    }
}

void LocalProfileFile::set_personal_vehicle(uint64_t key, std::string label) {
    if (!key) return;
    p_.personal_vehicle_key = key;
    p_.personal_vehicle_name = std::move(label);
    save();
}

void LocalProfileFile::set_weapon_loadout(uint8_t idx) {
    p_.weapon_loadout_idx = idx;
    save();
}

void LocalProfileFile::switch_player_name(const std::filesystem::path& data_dir, std::string_view new_name) {
    auto np = profile_path(data_dir, new_name);
    if (np != path_) {
        path_ = np;
        save();
    }
}

void LocalProfileFile::update_balances(int64_t wallet, int64_t bank, int64_t stash) {
    bool changed = p_.last_wallet_cash != wallet || p_.last_bank_cash != bank || p_.last_stash_cash != stash;
    p_.last_wallet_cash = wallet;
    p_.last_bank_cash = bank;
    p_.last_stash_cash = stash;
    if (changed) save();
}

void LocalProfileFile::save() const {
    if (path_.empty()) return;
    (void)ini::write_atomic(path_, local_profile_to_ini(p_), nullptr);
}

}  // namespace coop
