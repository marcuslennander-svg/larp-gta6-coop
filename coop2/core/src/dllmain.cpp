// gta6coop.dll entry point. larp.exe loads every DLL in mods\ with LoadLibraryW; the mod
// stays dormant unless larp was started with a mod profile (LARP_MOD_PROFILE), so
// Singleplayer never runs co-op code.
//
// The worker thread here owns the config, the network thread, the F5 menu's non-game
// commands, the F6-F8 hotkeys, the launcher's command file (logs\coop-cmd.txt) and status
// file (logs\coop-status.json). The game thread (engine) does everything that touches the game.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "engine/engine.h"
#include "net/net_thread.h"
#include "net/upnp.h"
#include "proto/config.h"
#include "proto/hash.h"
#include "proto/ini_util.h"
#include "rage/image.h"
#include "ui/overlay.h"
#include "util/log.h"
#include "util/win32.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

std::atomic<bool> g_shutdown{false};
HMODULE g_module = nullptr;

constexpr const char* kCoreVersion = "2.0.0-dev";

struct Paths {
    fs::path root, mods, data, logs;
};

Paths resolve_paths() {
    Paths p;
    if (auto dll = coop::win::module_path(g_module)) {
        p.mods = dll->parent_path();
        p.root = p.mods.parent_path();
    } else {
        p.root = fs::current_path();
        p.mods = p.root / "mods";
    }
    std::string slot = coop::win::env(L"LARP_MOD_PROFILE").value_or("coop");
    if (auto d = coop::win::env(L"LARP_DATA_DIR")) p.data = coop::win::to_wide(*d);
    else p.data = p.root / ("data-" + slot);
    p.logs = p.root / "logs";
    return p;
}

std::optional<fs::file_time_type> mtime(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    if (ec) return std::nullopt;
    return t;
}

// ---------------------------------------------------------------------------------------
// Small Windows helpers

using coop::win::clipboard_get_text;
using coop::win::clipboard_set_text;

bool key_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

struct Edge {
    bool was = false;
    bool pressed(bool now) {
        bool hit = now && !was;
        was = now;
        return hit;
    }
};

std::string json_escape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) o += coop::ini::fmt("\\u%04x", c);
                else o += static_cast<char>(c);
        }
    }
    return o;
}

// ---------------------------------------------------------------------------------------
// Network side: the net thread pulls captured frames from the engine and pushes the played-
// out remote player, saved data and cash back. A joiner reports its cash as its own only once
// its saved data is applied (restore_settled), which keeps the host's copy of that save intact.

struct NetStatus {
    std::mutex mu;
    bool connected = false;
    std::string peer;
    float rtt = -1;
    uint64_t rx = 0, tx = 0, states = 0;
    double delay = 0, ext = 0;
    float jitter = 0, send_ms = 0;
    uint64_t interp = 0, extrap = 0, stale = 0;
    std::optional<uint64_t> since_rx_ms;
    uint32_t p2_char = 0;
    std::optional<coop::ProfileSync> p2_profile;
};
NetStatus g_net;
coop::net::NetThread g_net_thread;

void wake_net() { g_net_thread.wake(); }

// The joiner's current state in the host-save format, for its local backup.
coop::PeerSaveRestore own_save_snapshot(const coop::engine::GameSnapshot& g) {
    coop::PeerSaveRestore r;
    const auto& p = g.local_profile;
    r.wallet_cash = p.wallet_cash;
    r.bank_cash = p.bank_cash;
    r.stash_cash = p.stash_cash;
    r.char_hash = g.local_char_hash;
    r.model_key = g.local_model_key;
    r.personal_vehicle_key = p.personal_vehicle_key;
    r.personal_vehicle_name = p.personal_vehicle_name;
    r.weapon_loadout_idx = p.weapon_loadout_idx;
    r.storage_summary = p.storage_summary;
    r.has_last_pos = std::isfinite(g.local_pos[0]) && std::isfinite(g.local_pos[1]) && std::isfinite(g.local_pos[2]) &&
                     (std::fabs(g.local_pos[0]) > 0.1f || std::fabs(g.local_pos[1]) > 0.1f);
    r.last_pos = g.local_pos;
    r.last_heading = g.local_heading;
    r.weapon_hash = g.local_weapon_hash;
    r.last_vehicle_key = g.local_vehicle && g.local_vehicle->occupied ? g.local_vehicle->model_key : 0;
    r.health = p.health;
    return r;
}

coop::net::NetHooks make_hooks(coop::Role role) {
    using namespace coop;
    net::NetHooks h;
    h.gather = [role](net::LocalTick& in) {
        auto& sh = engine::shared();
        std::lock_guard lk(sh.mu);
        in.frames.swap(sh.local_frames);
        sh.local_frames.clear();
        const auto& g = sh.game;
        in.game_live = g.has_live_player;
        in.idle = PlayerState{};
        in.profile = g.local_profile;
        in.restore_settled = role == Role::Host || g.restore_settled;
        in.outfit = sh.local_outfit;
        in.outfit_dirty = std::exchange(sh.local_outfit_dirty, false);
        in.own_backup.reset();
        if (role == Role::Join && g.restore_settled && g.has_live_player) {
            in.own_backup = own_save_snapshot(g);
            if (sh.local_outfit) {
                in.own_backup->outfit_hash = sh.local_outfit->outfit_hash;
                in.own_backup->worn_items = sh.local_outfit->worn_items;
            }
        }
        in.world.reset();
        if (role == Role::Host && g.have_world) in.world = g.local_world;
        in.world_entities.clear();
        if (role == Role::Host) in.world_entities.swap(sh.world_out);
    };
    h.publish = [](net::Session& s, uint64_t now_ms) {
        auto rp = s.sample_player(now_ms);
        auto rv = s.sample_vehicle(now_ms);
        const net::Peer* p = s.peer();
        {
            auto& sh = engine::shared();
            std::lock_guard lk(sh.mu);
            sh.remote.peer_connected = p != nullptr;
            sh.remote.peer_name = p ? p->name : std::string();
            sh.remote.player = p ? rp : std::nullopt;
            sh.remote.vehicle = p ? rv : std::nullopt;
            sh.remote.sample_ms = now_ms;
            sh.remote.outfit = p ? p->last_outfit : std::nullopt;
        }
        std::lock_guard lk(g_net.mu);
        g_net.connected = p != nullptr;
        if (p) {
            g_net.peer = p->name;
            g_net.rtt = p->rtt_ms.value_or(-1);
            g_net.rx = p->rx;
            g_net.tx = p->tx;
            g_net.since_rx_ms = now_ms >= p->last_rx_ms ? std::optional<uint64_t>(now_ms - p->last_rx_ms) : std::nullopt;
            g_net.p2_char = p->last_char_hash;
            g_net.p2_profile = p->last_profile;
        } else {
            g_net.since_rx_ms.reset();
            g_net.p2_profile.reset();
            g_net.p2_char = 0;
        }
        const auto& po = s.player_playout();
        g_net.states = po.stats().received;
        g_net.delay = po.target_delay_ms();
        g_net.ext = po.stats().ext_ratio();
        g_net.jitter = po.stats().jitter_ms;
        g_net.interp = po.stats().interpolated;
        g_net.extrap = po.stats().extrapolated;
        g_net.stale = po.stats().dropped_stale;
        g_net.send_ms = po.send_interval_p95();
    };
    h.on_event = [](const net::Event& e) {
        std::visit(
            [](auto&& m) {
                using T = std::decay_t<decltype(m)>;
                auto& sh = engine::shared();
                if constexpr (std::is_same_v<T, net::ev::Log>) {
                    log::write(m.level, m.text);
                } else if constexpr (std::is_same_v<T, net::ev::Connected>) {
                    ui::set_toast("Player 2 '" + m.name + "' connected!");
                    std::lock_guard lk(sh.mu);
                    sh.local_outfit_dirty = true;  // send our clothes to them right away
                } else if constexpr (std::is_same_v<T, net::ev::Disconnected>) {
                    log::info("Peer '%s' gone: %s", m.name.c_str(), m.reason.c_str());
                    ui::set_toast("'" + m.name + "' left: " + m.reason);
                } else if constexpr (std::is_same_v<T, net::ev::Rejected>) {
                    log::error("Host rejected us: %s", m.reason.c_str());
                    ui::set_toast("Host rejected us: " + m.reason);
                } else if constexpr (std::is_same_v<T, net::ev::CashIn>) {
                    log::info("Cash in #%u: $%lld (%s) -> wallet", m.id, static_cast<long long>(m.amount), m.memo.c_str());
                    std::lock_guard lk(sh.mu);
                    sh.inbound_cash.push_back({m.id, m.amount, m.memo});
                } else if constexpr (std::is_same_v<T, net::ev::Restore>) {
                    log::info("Saved data %s (wallet=$%lld bank=$%lld) -> applying it in game",
                              m.from_backup ? "from local backup" : "from host",
                              static_cast<long long>(m.data.wallet_cash), static_cast<long long>(m.data.bank_cash));
                    std::lock_guard lk(sh.mu);
                    sh.pending_restore = std::pair{m.data, m.from_backup};
                } else if constexpr (std::is_same_v<T, net::ev::StartFresh>) {
                    std::lock_guard lk(sh.mu);
                    sh.start_fresh = true;
                } else if constexpr (std::is_same_v<T, net::ev::WorldEntitiesIn>) {
                    std::lock_guard lk(sh.mu);
                    if (sh.world_in.size() < 64) sh.world_in.push_back(m.w);
                } else if constexpr (std::is_same_v<T, net::ev::World>) {
                    std::lock_guard lk(sh.mu);
                    sh.remote.host_world = m.w;
                    ++sh.remote.host_world_seq;
                }
            },
            e);
    };
    return h;
}

// ---------------------------------------------------------------------------------------
// Worker

class Worker {
public:
    void run();

private:
    void load_config();
    bool save_config();
    void reload_config();
    void start_net();
    void stop_net(const std::string& reason);
    void restart_net_if_running();
    void set_name(const std::string& raw);
    void handle(const coop::ui::MenuCommand& c);
    void engine_cmd(coop::ui::Cmd c, int64_t arg = 0);
    void hotkeys();
    void poll_ipc();
    void sync_ui();
    void write_status(bool running);
    void log_status();
    std::string invite() const;
    std::string upnp_status() const;

    Paths paths_;
    coop::CoopConfig cfg_;
    fs::path ini_;
    std::optional<fs::file_time_type> ini_mtime_;
    std::string game_hash_;
    bool engine_ok_ = false;
    Edge f6_, f7_, f8_;
    uint64_t last_toast_seq_ = 0;
    uint64_t wardrobe_seq_ = 0;
    // network debug panel (per-second rates)
    coop::ui::NetDebug dbg_;
    Clock::time_point dbg_last_sec_ = Clock::now();
    uint64_t prev_interp_ = 0, prev_extrap_ = 0, prev_rx_ = 0, prev_frames_ = 0, prev_moves_ = 0;
    // Host's UPnP port mapping; works in the background (the router can take seconds).
    coop::upnp::Mapper upnp_{{[](coop::LogLevel l, const std::string& m) { coop::log::write(l, m); },
                              [](const std::string& t) { coop::ui::set_toast(t); }}};
};

void Worker::load_config() {
    ini_ = paths_.mods / "coop.ini";
    if (auto text = coop::ini::read_text(ini_)) {
        cfg_ = coop::CoopConfig::parse(*text);
        coop::log::set_level(cfg_.log_level);
        coop::log::info("Loaded config from %s", ini_.string().c_str());
    } else {
        cfg_ = coop::CoopConfig{};
        (void)coop::ini::write_atomic(ini_, cfg_.to_ini_string(), nullptr);
        coop::log::info("Wrote default config to %s", ini_.string().c_str());
    }
    ini_mtime_ = mtime(ini_);
}

bool Worker::save_config() {
    std::string err;
    bool ok = coop::ini::write_atomic(ini_, cfg_.to_ini_string(), &err);
    if (!ok) coop::log::warn("Saving %s failed: %s", ini_.string().c_str(), err.c_str());
    ini_mtime_ = mtime(ini_);
    return ok;
}

// mods\coop.ini changed (launcher or menu): take the new settings; reconnect only when a
// network setting changed.
void Worker::reload_config() {
    ini_mtime_ = mtime(ini_);
    auto text = coop::ini::read_text(ini_);
    if (!text) return;
    auto n = coop::CoopConfig::parse(*text);
    const bool net_changed = n.role != cfg_.role || n.host != cfg_.host || n.listen_port != cfg_.listen_port ||
                             n.upnp != cfg_.upnp || n.token != cfg_.token;
    coop::log::set_level(n.log_level);
    cfg_.show_hud_badge = n.show_hud_badge;
    cfg_.debug_overlay = n.debug_overlay;
    cfg_.sync_host_save = n.sync_host_save;
    cfg_.world_sync = n.world_sync;
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        sh.world_sync_enabled = cfg_.world_sync;
    }
    cfg_.auto_connect = n.auto_connect;
    cfg_.log_level = n.log_level;
    if (n.player_name != cfg_.player_name) set_name(n.player_name);
    if (net_changed) {
        cfg_.role = n.role;
        cfg_.host = n.host;
        cfg_.listen_port = n.listen_port;
        cfg_.upnp = n.upnp;
        cfg_.token = n.token;
        restart_net_if_running();
        coop::log::info("Hot-reloaded network settings (role=%s host=%s port=%u)", coop::role_name(cfg_.role),
                        cfg_.host.c_str(), cfg_.listen_port);
    }
    coop::ui::set_toast("Settings reloaded from mods\\coop.ini");
}

void Worker::start_net() {
    using namespace coop;
    if (g_net_thread.running() || !engine_ok_) return;
    net::SessionConfig sc;
    sc.role = cfg_.role;
    sc.token = cfg_.token;
    sc.player_name = cfg_.player_name;
    sc.game_hash = game_hash_;
    uint16_t port = 0;
    if (cfg_.role == Role::Host) {
        port = cfg_.listen_port;
    } else {
        sc.join_target = net::resolve(cfg_.host);
        if (!sc.join_target) {
            log::error("Cannot resolve host '%s' - set it in mods\\coop.ini", cfg_.host.c_str());
            ui::set_toast("Cannot resolve host '" + cfg_.host + "'");
            return;
        }
        log::info("Join target resolved: %s", sc.join_target->str().c_str());
    }
    std::string err;
    auto host_store = std::make_unique<PeerStore>(paths_.data / "peers");
    auto backup = std::make_unique<PeerStore>(paths_.data / "host-backups");
    if (!g_net_thread.start(sc, port, make_hooks(cfg_.role), std::move(host_store), std::move(backup), &err)) {
        log::error("Network start failed: %s", err.c_str());
        ui::set_toast("Network start failed: " + err);
        return;
    }
    engine::set_frame_listener(&wake_net);
    log::info("Transport STARTED (%s) on UDP %u", role_name(cfg_.role), g_net_thread.local_port());
    if (cfg_.role == Role::Host && cfg_.upnp) upnp_.open(g_net_thread.local_port(), cfg_.token);
}

void Worker::stop_net(const std::string& reason) {
    if (!g_net_thread.running()) return;
    upnp_.close();
    g_net_thread.stop(reason);
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        sh.remote = coop::engine::RemoteView{};
    }
    {
        std::lock_guard lk(g_net.mu);
        g_net.connected = false;
        g_net.p2_profile.reset();
        g_net.since_rx_ms.reset();
    }
    coop::log::info("Transport STOPPED (%s)", reason.c_str());
}

void Worker::restart_net_if_running() {
    if (!g_net_thread.running()) return;
    stop_net("settings changed");
    start_net();
}

void Worker::set_name(const std::string& raw) {
    std::string clean = coop::sanitize_player_name(raw);
    if (clean.empty() || clean == cfg_.player_name) return;
    coop::log::info("Player name '%s' -> '%s'", cfg_.player_name.c_str(), clean.c_str());
    cfg_.player_name = clean;
    save_config();
    if (g_net_thread.running()) g_net_thread.post([clean](coop::net::Session& s) { s.set_player_name(clean); });
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        sh.player_name = clean;
    }
    coop::ui::set_toast("Name set to '" + clean + "'");
}

// UPnP address when the router mapped the port, else this PC's LAN address (as in Rust).
std::string Worker::invite() const {
    if (auto ext = upnp_.external()) return *ext + " | " + cfg_.token;
    auto ip = coop::upnp::detect_local_ipv4().value_or("127.0.0.1");
    return ip + ":" + std::to_string(cfg_.listen_port) + " | " + cfg_.token;
}

// For the status lines: the mapped address, "local:PORT" while the transport runs, else offline.
std::string Worker::upnp_status() const {
    if (auto ext = upnp_.external()) return *ext;
    return g_net_thread.running() ? "local:" + std::to_string(g_net_thread.local_port()) : std::string("offline");
}

void Worker::engine_cmd(coop::ui::Cmd c, int64_t arg) {
    auto& sh = coop::engine::shared();
    std::lock_guard lk(sh.mu);
    sh.engine_cmds.push_back({c, arg, cfg_.role});
}

void Worker::handle(const coop::ui::MenuCommand& c) {
    using coop::ui::Cmd;
    namespace ui = coop::ui;
    coop::log::debug("Menu command %s (%lld)", ui::command_name(c.cmd), static_cast<long long>(c.arg));
    if (ui::is_engine_command(c.cmd)) {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        sh.engine_cmds.push_back(c);
        return;
    }
    switch (c.cmd) {
        case Cmd::SetNetActive:
            if (c.arg && !g_net_thread.running()) {
                start_net();
            } else if (!c.arg && g_net_thread.running()) {
                stop_net("menu");
                ui::set_toast("Disconnected from Co-op");
            }
            break;
        case Cmd::SetRole:
            if (c.role != cfg_.role) {
                cfg_.role = c.role;
                restart_net_if_running();
                ui::set_toast(std::string("Role set to ") + (c.role == coop::Role::Host ? "Host" : "Join"));
            }
            break;
        case Cmd::ToggleUpnp:
            cfg_.upnp = !cfg_.upnp;
            ui::set_toast(std::string("UPnP ") + (cfg_.upnp ? "ON" : "OFF") + " (reconnect to apply)");
            break;
        case Cmd::ToggleHudBadge:
            cfg_.show_hud_badge = !cfg_.show_hud_badge;
            save_config();
            ui::set_toast(std::string("Live Name HUD ") + (cfg_.show_hud_badge ? "ON" : "OFF"));
            break;
        case Cmd::PastePlayerName:
            if (auto t = clipboard_get_text(); t && !coop::sanitize_player_name(*t).empty()) set_name(*t);
            else ui::set_toast("Copy a name to clipboard first (or use Launcher)");
            break;
        case Cmd::CopyInvite: {
            const std::string inv = invite();
            if (clipboard_set_text(inv)) {
                ui::set_toast("Copied: " + inv);
                coop::log::info("Copied invite to clipboard");
            } else {
                ui::set_toast("Clipboard copy failed");
            }
            break;
        }
        case Cmd::PasteInvite: {
            auto raw = clipboard_get_text();
            if (!raw) {
                ui::set_toast("Clipboard is empty");
                break;
            }
            std::string t = coop::ini::trim(*raw), host = t, tok;
            if (auto bar = t.find('|'); bar != std::string::npos) {
                host = coop::ini::trim(t.substr(0, bar));
                tok = coop::ini::trim(t.substr(bar + 1));
            }
            if (host.find(':') == std::string::npos || host.find(' ') != std::string::npos) {
                ui::set_toast("Clipboard has no valid IP:PORT");
                break;
            }
            cfg_.host = host;
            if (!tok.empty()) cfg_.token = tok;
            cfg_.role = coop::Role::Join;
            save_config();
            restart_net_if_running();
            ui::set_toast("Host set: " + cfg_.host);
            coop::log::info("Pasted invite from clipboard: host=%s", cfg_.host.c_str());
            break;
        }
        case Cmd::ReloadConfig: reload_config(); break;
        case Cmd::SaveConfig: ui::set_toast(save_config() ? "Saved mods\\coop.ini!" : "Save failed"); break;
        case Cmd::SavePeerNow:
            if (cfg_.role != coop::Role::Host) {
                ui::set_toast("Host saves your data automatically!");
            } else if (!g_net_thread.running()) {
                ui::set_toast("No Player 2 connected to save");
            } else {
                g_net_thread.post([](coop::net::Session& s) {
                    const auto* p = s.peer();
                    if (!p) ui::set_toast("No Player 2 connected to save");
                    else if (s.save_peer_now()) ui::set_toast("Saved '" + p->name + "' on Host!");
                    else ui::set_toast("Save error (see log)");
                });
            }
            break;
        case Cmd::ToggleDebugPanel:
            cfg_.debug_overlay = !cfg_.debug_overlay;
            save_config();
            ui::set_toast(std::string("Network debug panel ") + (cfg_.debug_overlay ? "ON" : "OFF"));
            break;
        case Cmd::ResyncPeer:
            if (g_net_thread.running()) g_net_thread.post([](coop::net::Session& s) { s.resync(); });
            ui::set_toast("Player 2 resynced");
            break;
        case Cmd::LogStatus:
            coop::log::info("--- [MENU STATUS SNAPSHOT] ---");
            log_status();
            ui::set_toast("Status written to logs\\coop-mod.log");
            break;
        default: break;
    }
    sync_ui();
}

// F6 send $1,000, F7 save/summon personal car, F8 status to the log (menu closed or open).
void Worker::hotkeys() {
    const bool focus = coop::ui::game_has_focus();
    if (f6_.pressed(focus && key_down(VK_F6))) engine_cmd(coop::ui::Cmd::SendCash, 1000);
    if (f7_.pressed(focus && key_down(VK_F7))) {
        bool in_veh;
        {
            auto& sh = coop::engine::shared();
            std::lock_guard lk(sh.mu);
            in_veh = sh.game.local_in_vehicle;
        }
        engine_cmd(in_veh ? coop::ui::Cmd::SaveCurrentVehicle : coop::ui::Cmd::SummonPersonalVehicle);
    }
    if (f8_.pressed(focus && key_down(VK_F8))) {
        coop::log::info("--- [F8 STATUS SNAPSHOT] ---");
        log_status();
    }
}

// The launcher's commands (logs\coop-cmd.txt, one per line), and mods\coop.ini edits.
void Worker::poll_ipc() {
    using coop::ui::Cmd;
    const fs::path cmd_file = paths_.logs / "coop-cmd.txt";
    if (auto text = coop::ini::read_text(cmd_file)) {
        std::error_code ec;
        fs::remove(cmd_file, ec);
        std::istringstream in(*text);
        std::string line;
        while (std::getline(in, line)) {
            line = coop::ini::trim(line);
            if (line.empty()) continue;
            auto sp = line.find(' ');
            std::string verb = coop::ini::lower(line.substr(0, sp));
            std::string arg = sp == std::string::npos ? "" : coop::ini::trim(line.substr(sp + 1));
            coop::log::info("Launcher command: %s %s", verb.c_str(), arg.c_str());
            if (verb == "reload_config") reload_config();
            else if (verb == "connect") start_net();
            else if (verb == "disconnect") {
                if (g_net_thread.running()) {
                    stop_net("launcher");
                    coop::ui::set_toast("Disconnected via Launcher");
                }
            } else if (verb == "toggle_menu") coop::ui::toggle_menu();
            else if (verb == "menu_key" && !arg.empty()) coop::ui::menu_key(arg[0]);
            else if (verb == "resync_peer") handle({Cmd::ResyncPeer});
            else if (verb == "switch_jason") engine_cmd(Cmd::SwitchToJason);
            else if (verb == "switch_lucia") engine_cmd(Cmd::SwitchToLucia);
            else if (verb == "teleport_peer") engine_cmd(Cmd::TeleportToPeer);
            else if (verb == "send_cash") {
                int64_t amt = coop::ini::parse_i64(arg).value_or(1000);
                engine_cmd(Cmd::SendCash, std::clamp<int64_t>(amt, 100, 100000));
            } else if (verb == "save_peer") handle({Cmd::SavePeerNow});
            else if (verb == "set_name" && !arg.empty()) set_name(arg);
            else if (verb == "summon_car") engine_cmd(Cmd::SummonPersonalVehicle);
            else if (verb == "log_status") handle({Cmd::LogStatus});
        }
    }
    auto t = mtime(ini_);
    if (t && t != ini_mtime_) reload_config();
}

void Worker::sync_ui() {
    coop::engine::GameSnapshot g;
    uint64_t toast_seq;
    std::string toast;
    std::optional<std::vector<coop::ui::WardrobeItem>> wardrobe;
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        g = sh.game;
        toast_seq = sh.toast_seq;
        toast = sh.toast;
        if (sh.wardrobe_seq != wardrobe_seq_) {
            wardrobe_seq_ = sh.wardrobe_seq;
            wardrobe = sh.wardrobe_items;
        }
        for (auto& c : sh.outbound_cash)
            g_net_thread.post([c](coop::net::Session& s) { s.send_cash(c.id, c.amount, c.memo); });
        sh.outbound_cash.clear();
    }
    if (toast_seq != last_toast_seq_) {
        last_toast_seq_ = toast_seq;
        coop::ui::set_toast(toast);
    }
    NetStatus n;
    {
        std::lock_guard lk(g_net.mu);
        n.connected = g_net.connected;
        n.peer = g_net.peer;
        n.rtt = g_net.rtt;
        n.rx = g_net.rx;
        n.tx = g_net.tx;
        n.delay = g_net.delay;
        n.jitter = g_net.jitter;
        n.send_ms = g_net.send_ms;
        n.interp = g_net.interp;
        n.extrap = g_net.extrap;
        n.stale = g_net.stale;
        n.since_rx_ms = g_net.since_rx_ms;
        n.p2_char = g_net.p2_char;
        n.p2_profile = g_net.p2_profile;
    }
    // Once a second: rates and the ping sparkline.
    const auto now = Clock::now();
    if (now - dbg_last_sec_ >= 1s) {
        const float secs = std::chrono::duration<float>(now - dbg_last_sec_).count();
        dbg_last_sec_ = now;
        const uint64_t di = n.interp - std::min(prev_interp_, n.interp), de = n.extrap - std::min(prev_extrap_, n.extrap);
        dbg_.ext_pct_recent = di + de ? 100.0f * float(de) / float(di + de) : 0.0f;
        dbg_.rx_per_sec = float(n.rx - std::min(prev_rx_, n.rx)) / secs;
        dbg_.game_fps = float(g.frames_run - std::min(prev_frames_, g.frames_run)) / secs;
        dbg_.p2_moves_per_sec = float(g.p2_moves - std::min(prev_moves_, g.p2_moves)) / secs;
        prev_interp_ = n.interp;
        prev_extrap_ = n.extrap;
        prev_rx_ = n.rx;
        prev_frames_ = g.frames_run;
        prev_moves_ = g.p2_moves;
        if (n.connected && n.rtt >= 0) {
            dbg_.ping_history.push_back(n.rtt);
            while (dbg_.ping_history.size() > coop::ui::kPingHistory) dbg_.ping_history.pop_front();
        }
    }
    dbg_.jitter_ms = n.jitter;
    dbg_.delay_ms = static_cast<uint64_t>(std::max(n.delay, 0.0));
    dbg_.peer_send_ms = n.send_ms;
    dbg_.dropped_stale = n.stale;
    dbg_.tx_packets = n.tx;
    dbg_.rx_packets = n.rx;
    dbg_.ms_since_rx = n.since_rx_ms;
    dbg_.p2_distance_m = g.p2_dist_m >= 0 ? std::optional<float>(g.p2_dist_m) : std::nullopt;
    dbg_.p2_rebuilds = g.p2_rebuilds;

    std::error_code ec;
    const bool p2_saved = n.connected && fs::exists(coop::PeerStore(paths_.data / "peers").file(n.peer), ec);
    const bool net_on = g_net_thread.running();
    coop::ui::update_snapshot([&](coop::ui::MenuSnapshot& s) {
        s.engine_active = g.frames_run > 0;
        s.net_active = net_on;
        s.role = cfg_.role;
        s.local_player_name = cfg_.player_name;
        s.show_hud_badge = cfg_.show_hud_badge;
        s.show_debug_panel = cfg_.debug_overlay;
        s.upnp_enabled = cfg_.upnp;
        s.host_addr = cfg_.host;
        s.listen_port = cfg_.listen_port;
        s.token = cfg_.token;
        s.upnp_external = upnp_.external();
        s.peer_connected = n.connected;
        s.peer_name = n.connected ? n.peer : std::string();
        s.rtt_ms = n.connected && n.rtt >= 0 ? std::optional<float>(n.rtt) : std::nullopt;
        s.p1_char_hash = g.local_char_hash;
        s.p1_wallet = g.local_profile.wallet_cash;
        s.p1_bank = g.local_profile.bank_cash;
        s.p1_car_name = g.local_profile.personal_vehicle_name;
        s.p1_loadout_idx = g.local_profile.weapon_loadout_idx;
        s.p2_char_hash = n.p2_char;
        s.p2_wallet = n.p2_profile ? n.p2_profile->wallet_cash : 0;
        s.p2_bank = n.p2_profile ? n.p2_profile->bank_cash : 0;
        s.p2_car_name = n.p2_profile ? n.p2_profile->personal_vehicle_name : std::string();
        s.p2_save_active = p2_saved;
        s.natives_bound = g.natives_bound;
        s.net = dbg_;
        if (wardrobe) s.wardrobe_items = std::move(*wardrobe);
    });
}

// logs\coop-status.json for the launcher (same fields as the Rust mod).
void Worker::write_status(bool running) {
    coop::engine::GameSnapshot g;
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        g = sh.game;
    }
    bool connected;
    std::string peer;
    float rtt;
    uint32_t p2_char;
    std::optional<coop::ProfileSync> p2;
    {
        std::lock_guard lk(g_net.mu);
        connected = g_net.connected;
        peer = g_net.peer;
        rtt = g_net.rtt;
        p2_char = g_net.p2_char;
        p2 = g_net.p2_profile;
    }
    using coop::ini::fmt;
    std::error_code ec;
    const bool p2_saved = connected && fs::exists(coop::PeerStore(paths_.data / "peers").file(peer), ec);
    const auto epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    std::string net = "null";
    if (running && connected) {
        net = "{ \"jitter_ms\": " + fmt("%.1f", dbg_.jitter_ms) + ", \"delay_ms\": " + std::to_string(dbg_.delay_ms) +
              ", \"peer_send_ms\": " + fmt("%.0f", dbg_.peer_send_ms) + ", \"ext_pct\": " +
              fmt("%.1f", dbg_.ext_pct_recent) + ", \"stale\": " + std::to_string(dbg_.dropped_stale) +
              ", \"rx_per_sec\": " + fmt("%.0f", dbg_.rx_per_sec) + ", \"p2_distance_m\": " +
              (dbg_.p2_distance_m ? fmt("%.1f", *dbg_.p2_distance_m) : std::string("null")) +
              ", \"p2_moves_per_sec\": " + fmt("%.0f", dbg_.p2_moves_per_sec) +
              ", \"p2_rebuilds\": " + std::to_string(dbg_.p2_rebuilds) + " }";
    }
    std::string toast;
    coop::ui::update_snapshot([&](coop::ui::MenuSnapshot& s) {
        if (s.toast_active(Clock::now())) toast = s.toast;
    });
    auto b = [](bool v) { return v ? "true" : "false"; };
    auto q = [](const std::string& s) { return "\"" + json_escape(s) + "\""; };
    std::string j = "{\r\n";
    auto kv = [&](const char* k, const std::string& v, bool last = false) {
        j += std::string("  \"") + k + "\": " + v + (last ? "\r\n" : ",\r\n");
    };
    kv("running", b(running));
    kv("pid", std::to_string(GetCurrentProcessId()));
    kv("updated_epoch_ms", std::to_string(epoch_ms));
    kv("protocol_version", std::to_string(coop::kProtocolVersion));
    kv("player_name", q(cfg_.player_name));
    kv("role", cfg_.role == coop::Role::Host ? "\"host\"" : "\"join\"");
    kv("net_active", b(g_net_thread.running()));
    kv("upnp_enabled", b(cfg_.upnp));
    kv("show_hud_badge", b(cfg_.show_hud_badge));
    kv("listen_port", std::to_string(cfg_.listen_port));
    kv("host_addr", q(cfg_.host));
    kv("token", q(cfg_.token));
    kv("upnp_external", q(upnp_.external().value_or("")));
    kv("invite_string", q(invite()));
    kv("peer_connected", b(connected));
    kv("peer_name", q(connected ? peer : ""));
    kv("rtt_ms", connected && rtt >= 0 ? fmt("%.1f", rtt) : "null");
    kv("p1_char", q(g.hook_installed ? coop::char_display_name(g.local_char_hash) : "Loading"));
    kv("p1_wallet", std::to_string(g.local_profile.wallet_cash));
    kv("p1_bank", std::to_string(g.local_profile.bank_cash));
    kv("p1_car", q(g.local_profile.personal_vehicle_name));
    kv("p2_char", q(connected ? coop::char_display_name(p2_char) : "None"));
    kv("p2_wallet", std::to_string(p2 ? p2->wallet_cash : 0));
    kv("p2_bank", std::to_string(p2 ? p2->bank_cash : 0));
    kv("p2_car", q(p2 ? p2->personal_vehicle_name : ""));
    kv("p2_ped_spawned", b(g.p2_ped_spawned));
    kv("p2_veh_spawned", b(g.p2_veh_spawned));
    kv("p2_saved_on_host", b(p2_saved));
    kv("natives_bound", std::to_string(g.natives_bound));
    kv("debug_overlay", b(cfg_.debug_overlay));
    kv("sync_host_save", b(cfg_.sync_host_save));
    kv("net", net);
    kv("toast", q(toast), true);
    j += "}\r\n";
    (void)coop::ini::write_atomic(paths_.logs / "coop-status.json", j, nullptr);
}

void Worker::log_status() {
    coop::engine::GameSnapshot g;
    std::optional<coop::PlayerState> rp;
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        g = sh.game;
        rp = sh.remote.player;
    }
    if (g.hook_installed) {
        coop::log::info("STATUS frames=%llu thread=%lld player=%s pos=(%.1f, %.1f, %.1f) speed=%.1f in_vehicle=%s char=%s",
                        static_cast<unsigned long long>(g.frames_run), static_cast<long long>(g.elected_thread),
                        g.has_live_player ? "yes" : "no", g.local_pos[0], g.local_pos[1], g.local_pos[2], g.local_speed,
                        g.local_in_vehicle ? "yes" : "no", coop::char_display_name(g.local_char_hash));
        if (g.has_live_player)
            coop::log::info("WALLET cash=$%lld bank=$%lld stash=$%lld car='%s' loadout=%u settled=%s",
                            static_cast<long long>(g.local_profile.wallet_cash),
                            static_cast<long long>(g.local_profile.bank_cash),
                            static_cast<long long>(g.local_profile.stash_cash),
                            g.local_profile.personal_vehicle_name.c_str(), g.local_profile.weapon_loadout_idx,
                            cfg_.role == coop::Role::Host ? "host" : g.restore_settled ? "yes" : "no");
        if (g.world_sent || g.world_copies || g.world_mirror_active)
            coop::log::info("WORLD %s", cfg_.role == coop::Role::Host
                                            ? coop::log::format("sending %zu cars/people", g.world_sent).c_str()
                                            : coop::log::format("showing %zu of the host's cars/people", g.world_copies).c_str());
        if (g.p2_ped_spawned || g.p2_veh_spawned)
            coop::log::info("P2 ped=%s veh=%s dist=%.1fm moves=%llu rebuilds=%llu", g.p2_ped_spawned ? "yes" : "no",
                            g.p2_veh_spawned ? "yes" : "no", g.p2_dist_m, static_cast<unsigned long long>(g.p2_moves),
                            static_cast<unsigned long long>(g.p2_rebuilds));
    }
    if (g_net_thread.running()) {
        std::lock_guard lk(g_net.mu);
        if (g_net.connected)
            coop::log::info(
                "NET peer='%s' rtt=%.1fms rx=%llu tx=%llu states=%llu delay=%.0fms ext=%.1f%% remote=(%.1f, %.1f, %.1f) upnp=[%s]",
                g_net.peer.c_str(), g_net.rtt, static_cast<unsigned long long>(g_net.rx),
                static_cast<unsigned long long>(g_net.tx), static_cast<unsigned long long>(g_net.states), g_net.delay,
                g_net.ext * 100.0, rp ? rp->pos[0] : 0.f, rp ? rp->pos[1] : 0.f, rp ? rp->pos[2] : 0.f,
                upnp_status().c_str());
        else
            coop::log::info("NET waiting for a peer (%s on UDP %u) upnp=[%s]", coop::role_name(cfg_.role),
                            g_net_thread.local_port(), upnp_status().c_str());
    } else {
        coop::log::info("NET off");
    }
}

void drain_engine_events() {
    std::vector<std::string> ev;
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        ev.swap(sh.events);
    }
    for (auto& e : ev) coop::log::info("[ENGINE] %s", e.c_str());
}

void Worker::run() {
    paths_ = resolve_paths();
    coop::log::open(paths_.logs / "coop-mod.log", coop::LogLevel::Info);
    coop::log::info("=== gta6coop.dll %s (Co-op 2.0 C++ core) initialized ===", kCoreVersion);
    load_config();
    if (auto n = coop::win::env(L"LARP_COOP_PLAYER_NAME")) {
        auto clean = coop::sanitize_player_name(*n);
        if (clean != "Player") cfg_.player_name = clean;
    }
    {
        auto& sh = coop::engine::shared();
        std::lock_guard lk(sh.mu);
        sh.player_name = cfg_.player_name;
        sh.world_sync_enabled = cfg_.world_sync;
    }
    coop::log::info("Config: role=%s, player='%s', port=%u, host='%s', upnp=%s, auto_connect=%s, hud_badge=%s, world_sync=%s",
                    coop::role_name(cfg_.role), cfg_.player_name.c_str(), cfg_.listen_port, cfg_.host.c_str(),
                    cfg_.upnp ? "on" : "off", cfg_.auto_connect ? "on" : "off", cfg_.show_hud_badge ? "on" : "off",
                    cfg_.world_sync ? "on" : "off");
    coop::log::info("Hotkeys: [F5] Co-op Menu | [F6] Send $1,000 | [F7] Personal Car | [F8] Log Snapshot | [F9] Network Debug Panel");
    coop::ui::start_overlay();
    sync_ui();

    std::optional<rage::GameImage> image;
    bool hook_attempted = false;
    auto last_status = Clock::now(), last_ui = Clock::now(), last_ipc = Clock::now(), last_json = Clock::now();

    while (!g_shutdown.load()) {
        if (!image) {
            image = rage::detect_game_image();
            if (image) {
                coop::log::info(
                    "DETECTED GAME IMAGE: %s @ 0x%016llX (size=%zu MB, hash=%s, pe_ts=0x%08X, build_ok=%s)",
                    image->module_name.c_str(), static_cast<unsigned long long>(image->base),
                    image->size / (1024 * 1024), image->hash_prefix.c_str(), image->pe_timestamp,
                    image->is_supported_build() ? "yes" : "NO");
            }
        }
        if (image && !hook_attempted) {
            hook_attempted = true;
            if (!image->is_supported_build()) {
                coop::log::error(
                    "Unsupported game build (hash %s, PE timestamp 0x%08X; need %s / 0x%08X). "
                    "Co-op stays off so nothing is called at a wrong address.",
                    image->hash_prefix.c_str(), image->pe_timestamp, rage::kExpectedHashPrefix,
                    rage::kExpectedPeTimestamp);
            } else {
                auto r = coop::engine::install(*image, cfg_.role, cfg_.player_name, paths_.data);
                if (r.ok) coop::log::info("ENGINE HOOK INSTALLED: %zu natives bound", r.natives);
                else coop::log::error("Engine hook failed: %s", r.error.c_str());
                engine_ok_ = r.ok;
                game_hash_ = image->hash_prefix;
                if (r.ok && cfg_.auto_connect) start_net();
            }
        }

        for (auto& c : coop::ui::drain_commands()) handle(c);
        hotkeys();
        drain_engine_events();

        const auto now = Clock::now();
        if (now - last_ui >= 200ms) {
            last_ui = now;
            sync_ui();
        }
        if (now - last_ipc >= 250ms) {
            last_ipc = now;
            poll_ipc();
        }
        if (now - last_json >= 500ms) {
            last_json = now;
            write_status(true);
        }
        upnp_.tick();
        if (now - last_status >= 5s) {
            last_status = now;
            log_status();
        }
        std::this_thread::sleep_for(image ? 20ms : 250ms);
    }
    stop_net("game closed");
    write_status(false);
    coop::engine::uninstall();
    coop::ui::stop_overlay();
    coop::log::info("Worker stopped.");
}

DWORD WINAPI worker_entry(LPVOID) {
    try {
        Worker w;
        w.run();
    } catch (...) {
        coop::log::error("Worker crashed with a C++ exception; co-op is off for this session.");
    }
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        wchar_t buf[64];
        if (GetEnvironmentVariableW(L"LARP_MOD_PROFILE", buf, 64) == 0) return TRUE;  // dormant
        g_module = hinst;
        if (HANDLE h = CreateThread(nullptr, 0, worker_entry, nullptr, 0, nullptr)) CloseHandle(h);
    } else if (reason == DLL_PROCESS_DETACH) {
        g_shutdown.store(true);
    }
    return TRUE;
}
