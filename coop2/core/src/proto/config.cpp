#include "proto/config.h"

#include <cctype>
#include <charconv>

namespace coop {
namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool is_on(std::string_view v) {
    auto l = lower(v);
    return l == "on" || l == "true" || l == "1" || l == "yes";
}

bool is_off(std::string_view v) {
    auto l = lower(v);
    return l == "off" || l == "false" || l == "0" || l == "no";
}

std::string_view strip_comment(std::string_view line) {
    auto pos = line.find_first_of(";#");
    return pos == std::string_view::npos ? line : line.substr(0, pos);
}

// Decodes one UTF-8 code point; returns its byte length (1 for invalid bytes).
size_t utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

}  // namespace

const char* role_name(Role r) { return r == Role::Host ? "Host" : "Join"; }

std::string sanitize_player_name(std::string_view raw) {
    std::string cleaned;
    bool prev_space = false;
    size_t chars = 0;
    std::string_view s = trim(raw);
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = utf8_len(c);
        if (i + n > s.size()) break;
        if (n == 1) {
            if (c < 0x20 || c == 0x7F || c == ';' || c == '#' || c == '=' || c == '|' || c == '"' ||
                c == '\\' || c == '/') {
                i += 1;
                continue;
            }
            if (std::isspace(c)) {
                if (!prev_space && !cleaned.empty()) {
                    cleaned.push_back(' ');
                    prev_space = true;
                }
                i += 1;
                continue;
            }
        }
        cleaned.append(s.substr(i, n));
        prev_space = false;
        i += n;
        if (++chars >= 24) break;
    }
    auto t = std::string(trim(cleaned));
    return t.empty() ? std::string("Player") : t;
}

CoopConfig CoopConfig::parse(std::string_view text) {
    CoopConfig cfg;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = trim(strip_comment(text.substr(start, end - start)));
        start = end + 1;
        if (line.empty() || (line.front() == '[' && line.back() == ']')) {
            if (end == text.size()) break;
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            if (end == text.size()) break;
            continue;
        }
        std::string key = lower(trim(line.substr(0, eq)));
        std::string_view val = trim(line.substr(eq + 1));
        if (key == "role") {
            auto l = lower(val);
            if (l == "host") cfg.role = Role::Host;
            else if (l == "join" || l == "client") cfg.role = Role::Join;
        } else if (key == "host") {
            if (!val.empty()) cfg.host = std::string(val);
        } else if (key == "listen_port") {
            unsigned p = 0;
            auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), p);
            if (ec == std::errc() && ptr == val.data() + val.size() && p > 0 && p <= 65535)
                cfg.listen_port = static_cast<uint16_t>(p);
        } else if (key == "token") {
            if (!val.empty()) cfg.token = std::string(val);
        } else if (key == "upnp") {
            cfg.upnp = is_on(val);
        } else if (key == "auto_connect") {
            cfg.auto_connect = is_on(val);
        } else if (key == "show_hud_badge" || key == "hud_badge") {
            cfg.show_hud_badge = is_on(val);
        } else if (key == "debug_overlay" || key == "debug_panel" || key == "net_debug") {
            cfg.debug_overlay = is_on(val);
        } else if (key == "world_sync" || key == "traffic_sync") {
            cfg.world_sync = !is_off(val);
        } else if (key == "sync_host_save") {
            cfg.sync_host_save = !is_off(val);
        } else if (key == "player_name") {
            if (!val.empty()) cfg.player_name = sanitize_player_name(val);
        } else if (key == "log_level") {
            auto l = lower(val);
            if (l == "error") cfg.log_level = LogLevel::Error;
            else if (l == "warn" || l == "warning") cfg.log_level = LogLevel::Warn;
            else if (l == "info") cfg.log_level = LogLevel::Info;
            else if (l == "debug" || l == "trace") cfg.log_level = LogLevel::Debug;
        }
        if (end == text.size()) break;
    }
    return cfg;
}

std::string CoopConfig::to_ini_string() const {
    auto onoff = [](bool b) { return b ? "on" : "off"; };
    const char* level = "info";
    switch (log_level) {
        case LogLevel::Error: level = "error"; break;
        case LogLevel::Warn: level = "warn"; break;
        case LogLevel::Info: level = "info"; break;
        case LogLevel::Debug: level = "debug"; break;
    }
    std::string s;
    s += "; larp 2-Player Free-Roam Co-op configuration\r\n";
    s += "; Press F5 in-game to open the Co-op Menu (Connect / Disconnect / Characters / Clothes / Cars / Cash).\r\n";
    s += "\r\n[coop]\r\n";
    s += std::string("role = ") + (role == Role::Host ? "host" : "join") + "\r\n";
    s += "host = " + host + "\r\n";
    s += "listen_port = " + std::to_string(listen_port) + "\r\n";
    s += "token = " + token + "\r\n";
    s += std::string("upnp = ") + onoff(upnp) + "\r\n";
    s += std::string("auto_connect = ") + onoff(auto_connect) + "\r\n";
    s += std::string("show_hud_badge = ") + onoff(show_hud_badge) + "\r\n";
    s += std::string("debug_overlay = ") + onoff(debug_overlay) + "\r\n";
    s += std::string("sync_host_save = ") + onoff(sync_host_save) + "\r\n";
    s += std::string("world_sync = ") + onoff(world_sync) + "\r\n";
    s += "player_name = " + sanitize_player_name(player_name) + "\r\n";
    s += std::string("log_level = ") + level + "\r\n";
    return s;
}

}  // namespace coop
