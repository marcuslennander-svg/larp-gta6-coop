#include "proto/peer_store.h"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

#include "proto/ini_util.h"

namespace coop {
namespace ini {

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

std::string lower(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// Whole string must parse (like Rust's str::parse).
std::optional<uint64_t> parse_u64(const std::string& v) {
    if (v.empty()) return std::nullopt;
    const char* s = v.c_str();
    int base = 10;
    if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
        s += 2;
        base = 16;
    }
    if (*s == '-' || *s == '+' || *s == ' ') return std::nullopt;
    errno = 0;
    char* end = nullptr;
    unsigned long long n = std::strtoull(s, &end, base);
    if (errno || end == s || *end) return std::nullopt;
    return n;
}

std::optional<int64_t> parse_i64(const std::string& v) {
    if (v.empty() || v[0] == ' ') return std::nullopt;
    errno = 0;
    char* end = nullptr;
    long long n = std::strtoll(v.c_str(), &end, 10);
    if (errno || end == v.c_str() || *end) return std::nullopt;
    return n;
}

std::optional<float> parse_f32(const std::string& v) {
    if (v.empty()) return std::nullopt;
    char* end = nullptr;
    float f = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || *end) return std::nullopt;
    return f;
}

std::vector<std::string> split_commas(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : v) {
        if (c == ',') {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(trim(cur));
    return out;
}

std::string fmt(const char* f, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

bool write_atomic(const std::filesystem::path& path, std::string_view body, std::string* error) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (f) f.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!f) {
            if (error) *error = "failed to write " + tmp.string();
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        if (error) *error = "failed to replace " + path.string() + ": " + ec.message();
        return false;
    }
    return true;
}

std::optional<std::string> read_text(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace ini
using namespace ini;

std::string peer_file_stem(std::string_view name) {
    // Rust maps each char (not byte) to one '_' when it isn't ASCII alphanumeric.
    std::string s;
    for (size_t i = 0; i < name.size();) {
        unsigned char c = static_cast<unsigned char>(name[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        s += alnum ? static_cast<char>(c) : '_';
        i += len;
    }
    return s.empty() ? "Player2" : s;
}

std::string peer_save_to_ini(std::string_view peer_name, const PeerSaveRestore& d) {
    std::string worn;
    for (size_t i = 0; i < d.worn_items.size(); ++i) {
        if (i) worn += ", ";
        worn += fmt("0x%08X", d.worn_items[i]);
    }
    std::string s;
    s += "; Host-Authoritative Player 2 Save for '" + std::string(peer_name) + "'\r\n";
    s += "; Automatically restored when this player reconnects to your host!\r\n";
    s += "[peer_save]\r\n";
    s += fmt("wallet_cash = %lld\r\n", static_cast<long long>(d.wallet_cash));
    s += fmt("bank_cash = %lld\r\n", static_cast<long long>(d.bank_cash));
    s += fmt("stash_cash = %lld\r\n", static_cast<long long>(d.stash_cash));
    s += fmt("char_hash = 0x%08X\r\n", d.char_hash);
    s += fmt("model_key = 0x%016llX\r\n", static_cast<unsigned long long>(d.model_key));
    s += fmt("outfit_hash = 0x%08X\r\n", d.outfit_hash);
    s += "worn_items = " + worn + "\r\n";
    s += fmt("personal_vehicle_key = 0x%016llX\r\n", static_cast<unsigned long long>(d.personal_vehicle_key));
    s += "personal_vehicle_name = " + d.personal_vehicle_name + "\r\n";
    s += fmt("weapon_loadout_idx = %u\r\n", d.weapon_loadout_idx);
    s += "storage_summary = " + d.storage_summary + "\r\n";
    s += fmt("weapon_hash = 0x%08X\r\n", d.weapon_hash);
    s += fmt("last_vehicle_key = 0x%016llX\r\n", static_cast<unsigned long long>(d.last_vehicle_key));
    s += fmt("health = %u\r\n", d.health);
    if (d.has_last_pos) {
        s += fmt("last_pos = %.3f, %.3f, %.3f\r\n", d.last_pos[0], d.last_pos[1], d.last_pos[2]);
        s += fmt("last_heading = %.4f\r\n", d.last_heading);
    }
    return s;
}

PeerSaveRestore peer_save_from_ini(std::string_view text) {
    PeerSaveRestore r;
    std::istringstream in{std::string(text)};
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '[') continue;
        auto eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = lower(trim(std::string_view(t).substr(0, eq)));
        std::string val = trim(std::string_view(t).substr(eq + 1));
        if (key == "wallet_cash") { if (auto n = parse_i64(val)) r.wallet_cash = *n; }
        else if (key == "bank_cash") { if (auto n = parse_i64(val)) r.bank_cash = *n; }
        else if (key == "stash_cash") { if (auto n = parse_i64(val)) r.stash_cash = *n; }
        else if (key == "char_hash") { if (auto n = parse_u64(val)) r.char_hash = static_cast<uint32_t>(*n); }
        else if (key == "model_key") { if (auto n = parse_u64(val)) r.model_key = *n; }
        else if (key == "outfit_hash") { if (auto n = parse_u64(val)) r.outfit_hash = static_cast<uint32_t>(*n); }
        else if (key == "worn_items" && !val.empty()) {
            r.worn_items.clear();
            for (auto& part : split_commas(val))
                if (auto n = parse_u64(part)) r.worn_items.push_back(static_cast<uint32_t>(*n));
        }
        else if (key == "personal_vehicle_key") { if (auto n = parse_u64(val)) r.personal_vehicle_key = *n; }
        else if (key == "personal_vehicle_name") r.personal_vehicle_name = val;
        else if (key == "weapon_loadout_idx") { if (auto n = parse_u64(val); n && *n <= 255 && val.find('x') == std::string::npos) r.weapon_loadout_idx = static_cast<uint8_t>(*n); }
        else if (key == "storage_summary") r.storage_summary = val;
        else if (key == "last_pos") {
            std::vector<float> parts;
            for (auto& p : split_commas(val))
                if (auto f = parse_f32(p)) parts.push_back(*f);
            if (parts.size() == 3) {
                r.last_pos = {parts[0], parts[1], parts[2]};
                r.has_last_pos = true;
            }
        }
        else if (key == "last_heading") { if (auto f = parse_f32(val)) r.last_heading = *f; }
        else if (key == "weapon_hash") { if (auto n = parse_u64(val)) r.weapon_hash = static_cast<uint32_t>(*n); }
        else if (key == "health") { if (auto n = parse_u64(val); n && *n <= 65535 && val.find('x') == std::string::npos) r.health = static_cast<uint16_t>(*n); }
        else if (key == "last_vehicle_key") { if (auto n = parse_u64(val)) r.last_vehicle_key = *n; }
    }
    return r;
}

std::filesystem::path PeerStore::file(std::string_view peer_name) const {
    return dir_ / (peer_file_stem(peer_name) + ".ini");
}

std::optional<PeerSaveRestore> PeerStore::load(std::string_view peer_name) const {
    std::ifstream f(file(peer_name), std::ios::binary);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return peer_save_from_ini(ss.str());
}

std::optional<std::string> PeerStore::save(std::string_view peer_name, const PeerSaveRestore& d) const {
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    if (ec) return "failed to create " + dir_.string() + ": " + ec.message();
    auto path = file(peer_name);
    // Write to a temp file and swap it in, so a crash mid-write never leaves half a save.
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return "failed to write " + tmp.string();
        auto body = peer_save_to_ini(peer_name, d);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
        if (!f) return "failed to write " + tmp.string();
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) return "failed to replace " + path.string() + ": " + ec.message();
    return std::nullopt;
}

}  // namespace coop
