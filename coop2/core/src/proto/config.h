#pragma once
// coop.ini: same keys and defaults as the Rust mod (coop-proto config.rs), so existing
// friend kits keep working.
#include <cstdint>
#include <string>
#include <string_view>

namespace coop {

constexpr uint16_t kDefaultPort = 27960;

enum class Role { Host, Join };
enum class LogLevel : int { Error = 0, Warn = 1, Info = 2, Debug = 3 };

struct CoopConfig {
    Role role = Role::Host;
    std::string host = "127.0.0.1:27960";
    uint16_t listen_port = kDefaultPort;
    std::string token = "coop-dev-1234";
    bool upnp = true;
    bool auto_connect = true;
    bool show_hud_badge = true;
    bool debug_overlay = false;
    bool sync_host_save = true;
    bool world_sync = true;  // shared traffic and pedestrians (Co-op 2.0 peers only)
    std::string player_name = "Host";
    LogLevel log_level = LogLevel::Info;

    static CoopConfig parse(std::string_view text);
    std::string to_ini_string() const;
    bool operator==(const CoopConfig&) const = default;
};

// Cleans a display name for INI files, HUD, packets and file names (max 24 chars).
std::string sanitize_player_name(std::string_view raw);

const char* role_name(Role r);

}  // namespace coop
