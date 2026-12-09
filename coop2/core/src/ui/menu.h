#pragma once
// The F5 co-op menu's model: pages, rows, navigation and the commands it produces. No
// Windows or game code here (the overlay draws it, the worker and engine run the commands),
// so it is unit-tested. Port of overlay.rs (v4.1.4) MenuUiState / MenuSnapshot / MenuCommand.
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "proto/config.h"

namespace coop::ui {

using Clock = std::chrono::steady_clock;

struct WardrobeItem {
    uint32_t item_id = 0, slot = 0;
    bool worn = false;
};

enum class Cmd {
    // network / connection (worker)
    SetNetActive,  // arg 1 = on, 0 = off
    SetRole,       // role
    ToggleUpnp,
    ToggleHudBadge,
    PastePlayerName,
    CopyInvite,
    PasteInvite,
    ReloadConfig,
    SaveConfig,
    SavePeerNow,
    ToggleDebugPanel,
    ResyncPeer,  // fail-safe: drop Player 2's buffered movement
    LogStatus,
    // character & clothes (engine)
    SwitchToJason,
    SwitchToLucia,
    SwitchToNpc,  // arg = preset index
    RestoreStoryChar,
    RefreshWardrobe,
    ToggleWardrobeItem,  // arg = item index
    ForceSyncClothes,
    // vehicle, storage & money (engine)
    SaveCurrentVehicle,
    SummonPersonalVehicle,
    SelectPersonalVehicle,  // arg = preset index
    EquipWeaponLoadout,     // arg = preset index
    TeleportToPeer,
    SendCash,  // arg = amount
};

struct MenuCommand {
    Cmd cmd;
    int64_t arg = 0;
    Role role = Role::Host;
    bool operator==(const MenuCommand&) const = default;
};
// Engine commands run on the game thread; the rest on the worker.
bool is_engine_command(Cmd c);
const char* command_name(Cmd c);

// Live network numbers for the debug panel and the Network page.
struct NetDebug {
    float jitter_ms = 0;
    uint64_t delay_ms = 0;
    float peer_send_ms = 0;
    float ext_pct_recent = 0;  // share of Player 2 frames guessed ahead, last second
    uint64_t dropped_stale = 0;
    uint64_t tx_packets = 0, rx_packets = 0;
    float rx_per_sec = 0;
    std::optional<uint64_t> ms_since_rx;
    std::optional<float> p2_distance_m;
    float game_fps = 0;
    float p2_moves_per_sec = 0;
    uint64_t p2_rebuilds = 0;
    std::deque<float> ping_history;  // one sample a second, newest last
};
constexpr size_t kPingHistory = 60;

struct MenuSnapshot {
    bool engine_active = false;
    bool net_active = true;
    Role role = Role::Host;
    std::string local_player_name = "Host";
    bool show_hud_badge = true;
    bool upnp_enabled = true;
    std::string host_addr = "127.0.0.1:27960";
    uint16_t listen_port = 27960;
    std::string token = "coop-dev-1234";
    std::optional<std::string> upnp_external;
    bool peer_connected = false;
    std::string peer_name;
    std::optional<float> rtt_ms;
    uint32_t p1_char_hash = 0;
    int64_t p1_wallet = 0, p1_bank = 0;
    std::string p1_car_name = "comet7";
    size_t p1_loadout_idx = 0;
    uint32_t p2_char_hash = 0;
    int64_t p2_wallet = 0, p2_bank = 0;
    std::string p2_car_name;
    bool p2_save_active = false;
    size_t natives_bound = 0;
    std::vector<WardrobeItem> wardrobe_items;
    std::string toast = "Press F5 anytime to open Co-op Menu";
    std::optional<Clock::time_point> toast_until;
    bool show_debug_panel = false;
    NetDebug net;

    bool toast_active(Clock::time_point now) const { return toast_until && now < *toast_until && !toast.empty(); }
};

enum class Page { Main, Connection, Character, Wardrobe, VehicleStorage, MoneySave, Network };
const char* page_crumb(Page p);
const char* row_help(Page p, size_t idx);

struct MenuRow {
    std::string label, value;
};

constexpr size_t kMaxVisibleRows = 10;
inline constexpr int64_t kCashAmounts[] = {500, 1'000, 5'000, 10'000};

class MenuState {
public:
    bool visible = false;
    Page page = Page::Main;
    size_t cursor = 0, scroll = 0;
    size_t npc_idx = 0, veh_idx = 0, loadout_idx = 0;
    size_t cash_idx = 1;  // $1,000
    MenuSnapshot snap;
    std::vector<MenuCommand> commands;

    std::pair<const char*, std::vector<MenuRow>> rows() const;
    void clamp_cursor();
    void on_up();
    void on_down();
    void on_left_right(int dir);
    void on_select();
    void on_back();

private:
    void open(Page p);
    void push(Cmd c, int64_t arg = 0) { commands.push_back({c, arg, snap.role}); }
};

// 0..4 bars from ping and jitter, for the signal meter.
int signal_bars(std::optional<float> rtt, float jitter, bool connected);
std::string fmt_opt_ms(std::optional<float> v);

// How a row's value is coloured.
enum class Tone { Cyan, Green, Dim, Red };
Tone value_tone(const std::string& v);

}  // namespace coop::ui
