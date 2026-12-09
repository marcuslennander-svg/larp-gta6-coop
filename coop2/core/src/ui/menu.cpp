#include "ui/menu.h"

#include <cctype>
#include <cstdio>

#include "proto/hash.h"

namespace coop::ui {
namespace {

std::string money(int64_t v) { return "$" + std::to_string(v); }

std::string f1(const char* fmt, double v) {
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}

size_t wrap(size_t i, int dir, size_t n) {
    if (n == 0) return 0;
    long long x = (static_cast<long long>(i) + dir) % static_cast<long long>(n);
    if (x < 0) x += static_cast<long long>(n);
    return static_cast<size_t>(x);
}

}  // namespace

bool is_engine_command(Cmd c) { return c >= Cmd::SwitchToJason; }

const char* command_name(Cmd c) {
    switch (c) {
        case Cmd::SetNetActive: return "SetNetActive";
        case Cmd::SetRole: return "SetRole";
        case Cmd::ToggleUpnp: return "ToggleUpnp";
        case Cmd::ToggleHudBadge: return "ToggleHudBadge";
        case Cmd::PastePlayerName: return "PastePlayerName";
        case Cmd::CopyInvite: return "CopyInvite";
        case Cmd::PasteInvite: return "PasteInvite";
        case Cmd::ReloadConfig: return "ReloadConfig";
        case Cmd::SaveConfig: return "SaveConfig";
        case Cmd::SavePeerNow: return "SavePeerNow";
        case Cmd::ToggleDebugPanel: return "ToggleDebugPanel";
        case Cmd::ResyncPeer: return "ResyncPeer";
        case Cmd::LogStatus: return "LogStatus";
        case Cmd::SwitchToJason: return "SwitchToJason";
        case Cmd::SwitchToLucia: return "SwitchToLucia";
        case Cmd::SwitchToNpc: return "SwitchToNpc";
        case Cmd::RestoreStoryChar: return "RestoreStoryChar";
        case Cmd::RefreshWardrobe: return "RefreshWardrobe";
        case Cmd::ToggleWardrobeItem: return "ToggleWardrobeItem";
        case Cmd::ForceSyncClothes: return "ForceSyncClothes";
        case Cmd::SaveCurrentVehicle: return "SaveCurrentVehicle";
        case Cmd::SummonPersonalVehicle: return "SummonPersonalVehicle";
        case Cmd::SelectPersonalVehicle: return "SelectPersonalVehicle";
        case Cmd::EquipWeaponLoadout: return "EquipWeaponLoadout";
        case Cmd::TeleportToPeer: return "TeleportToPeer";
        case Cmd::SendCash: return "SendCash";
    }
    return "?";
}

const char* page_crumb(Page p) {
    switch (p) {
        case Page::Main: return "MAIN";
        case Page::Connection: return "MAIN > CONNECTION";
        case Page::Character: return "MAIN > CHARACTER";
        case Page::Wardrobe: return "MAIN > CHARACTER > WARDROBE";
        case Page::VehicleStorage: return "MAIN > VEHICLE";
        case Page::MoneySave: return "MAIN > MONEY";
        case Page::Network: return "MAIN > NETWORK & DEBUG";
    }
    return "";
}

const char* row_help(Page p, size_t i) {
    switch (p) {
        case Page::Main:
            switch (i) {
                case 0: return "Connect, host, change name, invites, UPnP.";
                case 1: return "Switch Jason / Lucia / NPC and sync clothes.";
                case 2: return "Summon or save your personal car and weapons.";
                case 3: return "Send cash and manage Player 2's save on the host.";
                case 4: return "Live ping, jitter, delay and fail-safe tools.";
                case 5: return "Teleport next to the other player.";
                case 6: return "Start or stop the co-op connection right now.";
            }
            break;
        case Page::Connection:
            switch (i) {
                case 1: return "Copy a name to the clipboard, then press Enter.";
                case 2: return "Left/Right switches between Host and Join.";
                case 3: return "Opens your router port automatically (reconnect).";
                case 6: return "Copy the host's invite first, then press Enter.";
                case 7: return "Re-reads mods\\coop.ini after launcher changes.";
            }
            break;
        case Page::Character:
            if (i == 2) return "Left/Right picks a model, Enter switches.";
            break;
        case Page::VehicleStorage:
            if (i == 2) return "Left/Right picks a car, Enter summons it.";
            if (i == 3) return "Left/Right picks a loadout, Enter equips it.";
            break;
        case Page::MoneySave:
            if (i == 0) return "Left/Right picks the amount, Enter sends it.";
            break;
        case Page::Network:
            switch (i) {
                case 0: return "Small live panel under the badge. Hotkey: F9.";
                case 1: return "Round trip to the other player. Under 80 ms is great.";
                case 2: return "How uneven packet arrival is. Lower is smoother.";
                case 3: return "How far behind P2 is drawn to hide jitter.";
                case 4: return "How often the other game sends its position.";
                case 5: return "Frames where P2's position had to be guessed.";
                case 6: return "Late packets that arrived after newer ones.";
                case 7: return "Packets received / sent, and the receive rate.";
                case 8: return "Distance between you and Player 2.";
                case 9: return "Fail-safe: fixes a stuck or rubber-banding P2.";
                case 10: return "Fail-safe: drops the connection immediately.";
                case 11: return "Writes a full status line to logs (same as F8).";
            }
            break;
        default: break;
    }
    return "";
}

int signal_bars(std::optional<float> rtt, float jitter, bool connected) {
    if (!connected || !rtt) return 0;
    float score = *rtt + jitter * 4.0f;
    return score < 60 ? 4 : score < 120 ? 3 : score < 200 ? 2 : 1;
}

std::string fmt_opt_ms(std::optional<float> v) { return v ? f1("%.0f ms", *v) : "---"; }

Tone value_tone(const std::string& v) {
    std::string u = v;
    for (auto& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u.find("STOP") != std::string::npos) return Tone::Red;
    if (u.find("< ON >") != std::string::npos || u.find("[ACTIVE]") != std::string::npos ||
        u.find("[WORN]") != std::string::npos || u.rfind("LIVE", 0) == 0 || u == "ACTIVE")
        return Tone::Green;
    if (u.find("< OFF >") != std::string::npos || u == "OFF" || u == "OFFLINE" || u == "---" || u == "HOST ONLY")
        return Tone::Dim;
    return Tone::Cyan;
}

std::pair<const char*, std::vector<MenuRow>> MenuState::rows() const {
    const MenuSnapshot& s = snap;
    const std::string dash = "---";
    const std::string peer_lbl = s.peer_connected && !s.peer_name.empty() ? s.peer_name : "Player 2";
    switch (page) {
        case Page::Main: {
            std::string conn = !s.net_active        ? "OFFLINE"
                               : s.peer_connected   ? "LIVE (" + s.peer_name + ")"
                               : s.role == Role::Host ? "HOSTING"
                                                      : "JOINING...";
            return {"MAIN MENU",
                    {{"Connection & Player Name", conn + " >"},
                     {"Character & Clothes (Jason / Lucia)", std::string(char_display_name(s.p1_char_hash)) + " >"},
                     {"Personal Vehicle & Storage", s.p1_car_name + " >"},
                     {"Money & Host Player 2 Save", money(s.p1_wallet + s.p1_bank) + " >"},
                     {"Network & Debug / Fail-safe", (s.peer_connected ? fmt_opt_ms(s.rtt_ms) : dash) + " >"},
                     {"Teleport to " + peer_lbl, s.peer_connected ? "GO" : "---"},
                     {s.net_active ? "Quick Disconnect" : "Quick Connect / Host", s.net_active ? "STOP" : "START"}}};
        }
        case Page::Connection: {
            std::string invite = s.upnp_external ? *s.upnp_external : "port " + std::to_string(s.listen_port);
            return {"CONNECTION & NAME",
                    {{s.net_active ? "Disconnect / Stop Co-op"
                      : s.role == Role::Host ? "Start Hosting Co-op"
                                             : "Connect to Host",
                      s.net_active ? "ACTIVE" : "OFFLINE"},
                     {"Player Name (Enter = Paste)", s.local_player_name},
                     {"Mode / Role", s.role == Role::Host ? "< Host >" : "< Join >"},
                     {"UPnP Auto Port-Forward", s.upnp_enabled ? "< On >" : "< Off >"},
                     {"Live Name HUD Badge", s.show_hud_badge ? "< On >" : "< Off >"},
                     {"Copy My Invite (IP + Token)", invite},
                     {"Paste Host Invite from Clipboard", s.host_addr},
                     {"Reload Settings from Launcher", "SYNC"},
                     {"Save Settings to mods\\coop.ini", "SAVE"}}};
        }
        case Page::Character: {
            auto npcs = npc_ped_presets();
            const char* npc = npc_idx < npcs.size() ? npcs[npc_idx].label : "Security";
            return {"CHARACTER & CLOTHES",
                    {{"Switch to Jason", s.p1_char_hash == kCharJason ? "[ACTIVE]" : "SELECT"},
                     {"Switch to Lucia", s.p1_char_hash == kCharLucia ? "[ACTIVE]" : "SELECT"},
                     {"Switch to NPC Model", std::string("< ") + npc + " >"},
                     {"Restore Story Character", "RESTORE"},
                     {"Wardrobe / Synced Clothes", std::to_string(s.wardrobe_items.size()) + " items >"},
                     {"Force Sync My Clothes to P2", "SYNC"}}};
        }
        case Page::Wardrobe: {
            std::vector<MenuRow> rows{{"Refresh Wardrobe Inventory", std::to_string(s.wardrobe_items.size()) + " found"}};
            for (size_t i = 0; i < s.wardrobe_items.size(); ++i) {
                char b[48];
                std::snprintf(b, sizeof b, "Item #%02zu  0x%08X", i + 1, s.wardrobe_items[i].item_id);
                rows.push_back({b, s.wardrobe_items[i].worn ? "[WORN]" : "off"});
            }
            return {"WARDROBE (ENTER = TOGGLE)", std::move(rows)};
        }
        case Page::VehicleStorage: {
            auto vehs = vehicle_presets();
            auto los = weapon_loadouts();
            const char* veh = veh_idx < vehs.size() ? vehs[veh_idx].label : "Comet S2";
            const char* lo = loadout_idx < los.size() ? los[loadout_idx].label : "Basic";
            return {"VEHICLE & STORAGE",
                    {{"Summon Personal Vehicle", s.p1_car_name},
                     {"Save Current Car as Personal", "SAVE"},
                     {"Pick Garage Vehicle & Summon", std::string("< ") + veh + " >"},
                     {"Equip Personal Weapon Storage", std::string("< ") + lo + " >"},
                     {"Teleport to Player 2", s.peer_connected ? "TP" : "---"}}};
        }
        case Page::MoneySave: {
            const int64_t amt = kCashAmounts[cash_idx % std::size(kCashAmounts)];
            const std::string my = s.local_player_name.empty() ? "Your" : s.local_player_name;
            const bool host = s.role == Role::Host;
            return {"MONEY & HOST P2 SAVE",
                    {{"Send Cash to " + peer_lbl, "< " + money(amt) + " >"},
                     {my + " Cash / Bank", money(s.p1_wallet) + " / " + money(s.p1_bank)},
                     {peer_lbl + " Cash / Bank",
                      s.peer_connected ? money(s.p2_wallet) + " / B:" + money(s.p2_bank) : "offline"},
                     {"Host Save (" + peer_lbl + ")",
                      host ? (s.p2_save_active ? "SAVED ON HOST" : "AUTO") : "HOST-SYNCED"},
                     {"Flush " + peer_lbl + " Save to Disk Now", host ? "SAVE" : "HOST ONLY"}}};
        }
        case Page::Network: {
            const NetDebug& n = s.net;
            const bool live = s.peer_connected;
            std::string send = live && n.peer_send_ms > 0
                                   ? f1("%.0f ms", n.peer_send_ms) + f1(" (%.0f/s)", 1000.0 / n.peer_send_ms)
                                   : dash;
            return {"NETWORK & DEBUG",
                    {{"Network Debug Panel  [F9]", s.show_debug_panel ? "< On >" : "< Off >"},
                     {"Ping (round trip)", live ? fmt_opt_ms(s.rtt_ms) : dash},
                     {"Jitter", live ? f1("%.1f ms", n.jitter_ms) : dash},
                     {"Playback Delay", live ? std::to_string(n.delay_ms) + " ms" : dash},
                     {"Peer Send Interval", send},
                     {"Guessed Ahead (last 1 s)", live ? f1("%.1f %%", n.ext_pct_recent) : dash},
                     {"Late Packets (total)", live ? std::to_string(n.dropped_stale) : dash},
                     {live ? "Packets In / Out  (" + f1("%.0f", n.rx_per_sec) + "/s)" : "Packets In / Out",
                      live ? std::to_string(n.rx_packets) + " / " + std::to_string(n.tx_packets) : dash},
                     {"Player 2 Distance", live && n.p2_distance_m ? f1("%.1f m", *n.p2_distance_m) : dash},
                     {"Resync Player 2 (fail-safe)", live ? "RESYNC" : "---"},
                     {"Emergency Disconnect (fail-safe)", s.net_active ? "STOP" : "OFFLINE"},
                     {"Write Status to Log  [F8]", "LOG"}}};
        }
    }
    return {"", {}};
}

void MenuState::clamp_cursor() {
    const size_t len = rows().second.size();
    if (len == 0) {
        cursor = scroll = 0;
        return;
    }
    if (cursor >= len) cursor = len - 1;
    if (cursor < scroll) scroll = cursor;
    else if (cursor >= scroll + kMaxVisibleRows) scroll = cursor + 1 - kMaxVisibleRows;
}

void MenuState::on_up() {
    const size_t len = rows().second.size();
    if (!len) return;
    cursor = cursor == 0 ? len - 1 : cursor - 1;
    clamp_cursor();
}

void MenuState::on_down() {
    const size_t len = rows().second.size();
    if (!len) return;
    cursor = (cursor + 1) % len;
    clamp_cursor();
}

void MenuState::on_left_right(int dir) {
    switch (page) {
        case Page::Connection:
            if (cursor == 2) commands.push_back({Cmd::SetRole, 0, snap.role == Role::Host ? Role::Join : Role::Host});
            else if (cursor == 3) push(Cmd::ToggleUpnp);
            else if (cursor == 4) push(Cmd::ToggleHudBadge);
            break;
        case Page::Network:
            if (cursor == 0) push(Cmd::ToggleDebugPanel);
            break;
        case Page::Character:
            if (cursor == 2) npc_idx = wrap(npc_idx, dir, npc_ped_presets().size());
            break;
        case Page::VehicleStorage:
            if (cursor == 2) veh_idx = wrap(veh_idx, dir, vehicle_presets().size());
            else if (cursor == 3) loadout_idx = wrap(loadout_idx, dir, weapon_loadouts().size());
            break;
        case Page::MoneySave:
            if (cursor == 0) cash_idx = wrap(cash_idx, dir, std::size(kCashAmounts));
            break;
        default: break;
    }
}

void MenuState::open(Page p) {
    page = p;
    cursor = scroll = 0;
}

void MenuState::on_select() {
    switch (page) {
        case Page::Main:
            switch (cursor) {
                case 0: open(Page::Connection); break;
                case 1: open(Page::Character); push(Cmd::RefreshWardrobe); break;
                case 2: open(Page::VehicleStorage); break;
                case 3: open(Page::MoneySave); break;
                case 4: open(Page::Network); break;
                case 5: push(Cmd::TeleportToPeer); break;
                case 6: push(Cmd::SetNetActive, snap.net_active ? 0 : 1); break;
            }
            break;
        case Page::Connection:
            switch (cursor) {
                case 0: push(Cmd::SetNetActive, snap.net_active ? 0 : 1); break;
                case 1: push(Cmd::PastePlayerName); break;
                case 2: on_left_right(1); break;
                case 3: push(Cmd::ToggleUpnp); break;
                case 4: push(Cmd::ToggleHudBadge); break;
                case 5: push(Cmd::CopyInvite); break;
                case 6: push(Cmd::PasteInvite); break;
                case 7: push(Cmd::ReloadConfig); break;
                case 8: push(Cmd::SaveConfig); break;
            }
            break;
        case Page::Character:
            switch (cursor) {
                case 0: push(Cmd::SwitchToJason); break;
                case 1: push(Cmd::SwitchToLucia); break;
                case 2: push(Cmd::SwitchToNpc, static_cast<int64_t>(npc_idx)); break;
                case 3: push(Cmd::RestoreStoryChar); break;
                case 4: open(Page::Wardrobe); push(Cmd::RefreshWardrobe); break;
                case 5: push(Cmd::ForceSyncClothes); break;
            }
            break;
        case Page::Wardrobe:
            if (cursor == 0) push(Cmd::RefreshWardrobe);
            else push(Cmd::ToggleWardrobeItem, static_cast<int64_t>(cursor - 1));
            break;
        case Page::VehicleStorage:
            switch (cursor) {
                case 0: push(Cmd::SummonPersonalVehicle); break;
                case 1: push(Cmd::SaveCurrentVehicle); break;
                case 2: push(Cmd::SelectPersonalVehicle, static_cast<int64_t>(veh_idx)); break;
                case 3: push(Cmd::EquipWeaponLoadout, static_cast<int64_t>(loadout_idx)); break;
                case 4: push(Cmd::TeleportToPeer); break;
            }
            break;
        case Page::MoneySave:
            if (cursor == 0) push(Cmd::SendCash, kCashAmounts[cash_idx % std::size(kCashAmounts)]);
            else if (cursor == 4) push(Cmd::SavePeerNow);
            break;
        case Page::Network:
            if (cursor == 0) push(Cmd::ToggleDebugPanel);
            else if (cursor == 9) push(Cmd::ResyncPeer);
            else if (cursor == 10 && snap.net_active) push(Cmd::SetNetActive, 0);
            else if (cursor == 11) push(Cmd::LogStatus);
            break;
    }
}

void MenuState::on_back() {
    switch (page) {
        case Page::Main: visible = false; return;
        case Page::Wardrobe:
            page = Page::Character;
            cursor = 4;
            scroll = 0;
            return;
        case Page::Character: cursor = 1; break;
        case Page::VehicleStorage: cursor = 2; break;
        case Page::MoneySave: cursor = 3; break;
        case Page::Network: cursor = 4; break;
        default: cursor = 0; break;
    }
    // Land back on the Main row that opened this page.
    page = Page::Main;
    scroll = 0;
    clamp_cursor();
}

}  // namespace coop::ui
