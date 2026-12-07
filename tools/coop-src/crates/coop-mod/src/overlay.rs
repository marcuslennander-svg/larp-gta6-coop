use crate::win32;
use coop_proto::config::Role;
use coop_proto::hash::{char_display_name, NPC_PED_PRESETS, VEHICLE_PRESETS, WEAPON_LOADOUTS};
use std::ffi::c_void;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Mutex;
use std::time::{Duration, Instant};

const MENU_W: i32 = 410;
const MENU_H: i32 = 590;
const HUD_W: i32 = 410;
const HUD_H: i32 = 34;
/// Height of the network debug panel drawn under the HUD badge.
const DEBUG_H: i32 = 197;
/// Ping samples kept for the sparkline (one per second).
const PING_HISTORY: usize = 60;
const MAX_VISIBLE_ROWS: usize = 10;

const WS_POPUP: u32 = 0x8000_0000;
const WS_EX_TOPMOST: u32 = 0x0000_0008;
const WS_EX_TRANSPARENT: u32 = 0x0000_0020;
const WS_EX_TOOLWINDOW: u32 = 0x0000_0080;
const WS_EX_LAYERED: u32 = 0x0008_0000;
const WS_EX_NOACTIVATE: u32 = 0x0800_0000;
const LWA_ALPHA: u32 = 0x0000_0002;
const SW_HIDE: i32 = 0;
const SW_SHOWNOACTIVATE: i32 = 4;
const SWP_NOACTIVATE: u32 = 0x0010;
const SWP_NOSIZE: u32 = 0x0001;
const SWP_NOMOVE: u32 = 0x0002;
const HWND_TOPMOST: *mut c_void = -1isize as *mut c_void;
const PM_REMOVE: u32 = 0x0001;
const WM_PAINT: u32 = 0x000F;
const TRANSPARENT_BK: i32 = 1;
const SRCCOPY: u32 = 0x00CC_0020;
const DT_LEFT: u32 = 0x0000;
const DT_RIGHT: u32 = 0x0002;
const DT_VCENTER: u32 = 0x0004;
const DT_SINGLELINE: u32 = 0x0020;
const DT_END_ELLIPSIS: u32 = 0x8000;
const DT_NOPREFIX: u32 = 0x0800;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct Rect {
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
}

#[repr(C)]
struct PaintStruct {
    hdc: *mut c_void,
    f_erase: i32,
    rc_paint: Rect,
    f_restore: i32,
    f_inc_update: i32,
    rgb_reserved: [u8; 32],
}

#[repr(C)]
struct Msg {
    hwnd: *mut c_void,
    message: u32,
    w_param: usize,
    l_param: isize,
    time: u32,
    pt_x: i32,
    pt_y: i32,
}

#[repr(C)]
struct WndClassExW {
    cb_size: u32,
    style: u32,
    lpfn_wnd_proc: unsafe extern "system" fn(*mut c_void, u32, usize, isize) -> isize,
    cb_cls_extra: i32,
    cb_wnd_extra: i32,
    h_instance: *mut c_void,
    h_icon: *mut c_void,
    h_cursor: *mut c_void,
    hbr_background: *mut c_void,
    lpsz_menu_name: *const u16,
    lpsz_class_name: *const u16,
    h_icon_sm: *mut c_void,
}

#[link(name = "user32")]
extern "system" {
    fn RegisterClassExW(lpwcx: *const WndClassExW) -> u16;
    fn CreateWindowExW(
        dw_ex_style: u32,
        lp_class_name: *const u16,
        lp_window_name: *const u16,
        dw_style: u32,
        x: i32,
        y: i32,
        n_width: i32,
        n_height: i32,
        h_wnd_parent: *mut c_void,
        h_menu: *mut c_void,
        h_instance: *mut c_void,
        lp_param: *mut c_void,
    ) -> *mut c_void;
    fn DestroyWindow(hwnd: *mut c_void) -> i32;
    fn ShowWindow(hwnd: *mut c_void, n_cmd_show: i32) -> i32;
    fn SetWindowPos(
        hwnd: *mut c_void,
        hwnd_insert_after: *mut c_void,
        x: i32,
        y: i32,
        cx: i32,
        cy: i32,
        u_flags: u32,
    ) -> i32;
    fn SetLayeredWindowAttributes(hwnd: *mut c_void, cr_key: u32, b_alpha: u8, dw_flags: u32) -> i32;
    fn GetWindowRect(hwnd: *mut c_void, lp_rect: *mut Rect) -> i32;
    fn InvalidateRect(hwnd: *mut c_void, lp_rect: *const Rect, b_erase: i32) -> i32;
    fn BeginPaint(hwnd: *mut c_void, lp_paint: *mut PaintStruct) -> *mut c_void;
    fn EndPaint(hwnd: *mut c_void, lp_paint: *const PaintStruct) -> i32;
    fn PeekMessageW(
        lp_msg: *mut Msg,
        hwnd: *mut c_void,
        w_msg_filter_min: u32,
        w_msg_filter_max: u32,
        w_remove_msg: u32,
    ) -> i32;
    fn TranslateMessage(lp_msg: *const Msg) -> i32;
    fn DispatchMessageW(lp_msg: *const Msg) -> isize;
    fn DefWindowProcW(hwnd: *mut c_void, msg: u32, w_param: usize, l_param: isize) -> isize;
    fn EnumWindows(
        lp_enum_func: unsafe extern "system" fn(*mut c_void, isize) -> i32,
        l_param: isize,
    ) -> i32;
    fn GetWindowThreadProcessId(hwnd: *mut c_void, lpdw_process_id: *mut u32) -> u32;
    fn IsWindowVisible(hwnd: *mut c_void) -> i32;
    fn FillRect(hdc: *mut c_void, lprc: *const Rect, hbr: *mut c_void) -> i32;
    fn DrawTextW(
        hdc: *mut c_void,
        lpch_text: *const u16,
        cch_text: i32,
        lprc: *mut Rect,
        format: u32,
    ) -> i32;
}

#[link(name = "gdi32")]
extern "system" {
    fn CreateCompatibleDC(hdc: *mut c_void) -> *mut c_void;
    fn DeleteDC(hdc: *mut c_void) -> i32;
    fn CreateCompatibleBitmap(hdc: *mut c_void, cx: i32, cy: i32) -> *mut c_void;
    fn SelectObject(hdc: *mut c_void, h: *mut c_void) -> *mut c_void;
    fn DeleteObject(ho: *mut c_void) -> i32;
    fn BitBlt(
        hdc: *mut c_void,
        x: i32,
        y: i32,
        cx: i32,
        cy: i32,
        hdc_src: *mut c_void,
        x1: i32,
        y1: i32,
        rop: u32,
    ) -> i32;
    fn CreateSolidBrush(color: u32) -> *mut c_void;
    fn CreateFontW(
        c_height: i32,
        c_width: i32,
        c_escapement: i32,
        c_orientation: i32,
        c_weight: i32,
        b_italic: u32,
        b_underline: u32,
        b_strike_out: u32,
        i_char_set: u32,
        i_out_precision: u32,
        i_clip_precision: u32,
        i_quality: u32,
        i_pitch_and_family: u32,
        psz_face_name: *const u16,
    ) -> *mut c_void;
    fn SetBkMode(hdc: *mut c_void, mode: i32) -> i32;
    fn SetTextColor(hdc: *mut c_void, color: u32) -> u32;
}

const fn rgb(r: u8, g: u8, b: u8) -> u32 {
    (r as u32) | ((g as u32) << 8) | ((b as u32) << 16)
}

#[derive(Debug, Clone)]
pub struct WardrobeMenuItem {
    pub item_id: u32,
    pub slot: u32,
    pub worn: bool,
}

#[derive(Debug, Clone)]
pub enum MenuCommand {
    // Network / Connection
    SetNetActive(bool),
    SetRole(Role),
    ToggleUpnp,
    ToggleHudBadge,
    PastePlayerName,
    CopyInvite,
    PasteInvite,
    ReloadConfig,
    SaveConfig,
    SavePeerNow,

    // Character & Clothes
    SwitchToJason,
    SwitchToLucia,
    SwitchToNpc(usize),
    RestoreStoryChar,
    RefreshWardrobe,
    ToggleWardrobeItem(usize),
    ForceSyncClothes,

    // Vehicle, Storage & Money
    SaveCurrentVehicle,
    SummonPersonalVehicle,
    SelectPersonalVehicle(usize),
    EquipWeaponLoadout(usize),
    TeleportToPeer,
    SendCash(i64),

    // Network & Debug
    ToggleDebugPanel,
    /// Fail-safe: throws away Player 2's buffered movement so it re-syncs from fresh packets.
    ResyncPeer,
    LogStatus,
}

/// Live network numbers shown on the debug panel and the Network page.
#[derive(Debug, Clone, Default)]
pub struct NetDebug {
    pub jitter_ms: f32,
    pub delay_ms: u64,
    pub peer_send_ms: f32,
    /// Share of Player 2 frames that had to be guessed ahead, over the last second.
    pub ext_pct_recent: f32,
    pub dropped_stale: u64,
    pub tx_packets: u64,
    pub rx_packets: u64,
    pub rx_per_sec: f32,
    pub ms_since_rx: Option<u64>,
    pub p2_distance_m: Option<f32>,
    pub game_fps: f32,
    /// Game frames per second in which Player 2's puppet was moved to the received position.
    pub p2_moves_per_sec: f32,
    /// Times Player 2's puppet was deleted and rebuilt this session (should stay low).
    pub p2_rebuilds: u64,
    pub ping_history: std::collections::VecDeque<f32>,
}

/// Live UI view-model updated by the worker/engine threads and rendered by the overlay thread.
#[derive(Debug, Clone)]
pub struct MenuSnapshot {
    pub engine_active: bool,
    pub net_active: bool,
    pub role: Role,
    pub local_player_name: String,
    pub show_hud_badge: bool,
    pub upnp_enabled: bool,
    pub host_addr: String,
    pub listen_port: u16,
    pub token: String,
    pub upnp_external: Option<String>,
    pub peer_connected: bool,
    pub peer_name: String,
    pub rtt_ms: Option<f32>,
    pub p1_char_hash: u32,
    pub p1_wallet: i64,
    pub p1_bank: i64,
    pub p1_car_name: String,
    pub p1_loadout_idx: usize,
    pub p2_char_hash: u32,
    pub p2_wallet: i64,
    pub p2_bank: i64,
    pub p2_car_name: String,
    pub p2_save_active: bool,
    pub natives_bound: usize,
    pub wardrobe_items: Vec<WardrobeMenuItem>,
    pub toast: String,
    pub toast_until: Option<Instant>,
    pub show_debug_panel: bool,
    pub net: NetDebug,
}

impl Default for MenuSnapshot {
    fn default() -> Self {
        Self {
            engine_active: false,
            net_active: true,
            role: Role::Host,
            local_player_name: "Host".to_string(),
            show_hud_badge: true,
            upnp_enabled: true,
            host_addr: "127.0.0.1:27960".to_string(),
            listen_port: 27960,
            token: "coop-dev-1234".to_string(),
            upnp_external: None,
            peer_connected: false,
            peer_name: String::new(),
            rtt_ms: None,
            p1_char_hash: 0,
            p1_wallet: 0,
            p1_bank: 0,
            p1_car_name: "comet7".to_string(),
            p1_loadout_idx: 0,
            p2_char_hash: 0,
            p2_wallet: 0,
            p2_bank: 0,
            p2_car_name: String::new(),
            p2_save_active: false,
            natives_bound: 0,
            wardrobe_items: Vec::new(),
            toast: "Press F5 anytime to open Co-op Menu".to_string(),
            toast_until: None,
            show_debug_panel: false,
            net: NetDebug::default(),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Page {
    Main,
    Connection,
    Character,
    Wardrobe,
    VehicleStorage,
    MoneySave,
    Network,
}

impl Page {
    fn crumb(self) -> &'static str {
        match self {
            Page::Main => "MAIN",
            Page::Connection => "MAIN > CONNECTION",
            Page::Character => "MAIN > CHARACTER",
            Page::Wardrobe => "MAIN > CHARACTER > WARDROBE",
            Page::VehicleStorage => "MAIN > VEHICLE",
            Page::MoneySave => "MAIN > MONEY",
            Page::Network => "MAIN > NETWORK & DEBUG",
        }
    }
}

/// One-line help shown under the rows for the selected entry.
fn row_help(page: Page, idx: usize) -> &'static str {
    match (page, idx) {
        (Page::Main, 0) => "Connect, host, change name, invites, UPnP.",
        (Page::Main, 1) => "Switch Jason / Lucia / NPC and sync clothes.",
        (Page::Main, 2) => "Summon or save your personal car and weapons.",
        (Page::Main, 3) => "Send cash and manage Player 2's save on the host.",
        (Page::Main, 4) => "Live ping, jitter, delay and fail-safe tools.",
        (Page::Main, 5) => "Teleport next to the other player.",
        (Page::Main, 6) => "Start or stop the co-op connection right now.",
        (Page::Connection, 1) => "Copy a name to the clipboard, then press Enter.",
        (Page::Connection, 2) => "Left/Right switches between Host and Join.",
        (Page::Connection, 3) => "Opens your router port automatically (reconnect).",
        (Page::Connection, 6) => "Copy the host's invite first, then press Enter.",
        (Page::Connection, 7) => "Re-reads mods\\coop.ini after launcher changes.",
        (Page::Character, 2) => "Left/Right picks a model, Enter switches.",
        (Page::VehicleStorage, 2) => "Left/Right picks a car, Enter summons it.",
        (Page::VehicleStorage, 3) => "Left/Right picks a loadout, Enter equips it.",
        (Page::MoneySave, 0) => "Left/Right picks the amount, Enter sends it.",
        (Page::Network, 0) => "Small live panel under the badge. Hotkey: F9.",
        (Page::Network, 1) => "Round trip to the other player. Under 80 ms is great.",
        (Page::Network, 2) => "How uneven packet arrival is. Lower is smoother.",
        (Page::Network, 3) => "How far behind P2 is drawn to hide jitter.",
        (Page::Network, 4) => "How often the other game sends its position.",
        (Page::Network, 5) => "Frames where P2's position had to be guessed.",
        (Page::Network, 6) => "Late packets that arrived after newer ones.",
        (Page::Network, 7) => "Packets received / sent, and the receive rate.",
        (Page::Network, 8) => "Distance between you and Player 2.",
        (Page::Network, 9) => "Fail-safe: fixes a stuck or rubber-banding P2.",
        (Page::Network, 10) => "Fail-safe: drops the connection immediately.",
        (Page::Network, 11) => "Writes a full status line to logs (same as F8).",
        _ => "",
    }
}

/// 0..=4 bars from ping and jitter, for the signal meter.
fn signal_bars(rtt: Option<f32>, jitter: f32, connected: bool) -> u8 {
    let Some(rtt) = rtt.filter(|_| connected) else {
        return 0;
    };
    let score = rtt + jitter * 4.0;
    if score < 60.0 {
        4
    } else if score < 120.0 {
        3
    } else if score < 200.0 {
        2
    } else {
        1
    }
}

fn fmt_opt_ms(v: Option<f32>) -> String {
    v.map(|r| format!("{:.0} ms", r)).unwrap_or_else(|| "---".into())
}

struct MenuUiState {
    visible: bool,
    page: Page,
    cursor: usize,
    scroll: usize,
    npc_idx: usize,
    veh_idx: usize,
    loadout_idx: usize,
    cash_idx: usize,
    snap: MenuSnapshot,
    commands: Vec<MenuCommand>,
}

const CASH_AMOUNTS: &[i64] = &[500, 1_000, 5_000, 10_000];

static UI_STATE: Mutex<Option<MenuUiState>> = Mutex::new(None);
static OVERLAY_STOP: AtomicBool = AtomicBool::new(false);

pub fn start_overlay_thread() {
    if let Ok(mut g) = UI_STATE.lock() {
        if g.is_some() {
            return;
        }
        *g = Some(MenuUiState {
            visible: false,
            page: Page::Main,
            cursor: 0,
            scroll: 0,
            npc_idx: 0,
            veh_idx: 0,
            loadout_idx: 0,
            cash_idx: 1, // $1,000 default
            snap: MenuSnapshot::default(),
            commands: Vec::new(),
        });
    }
    let _ = std::thread::spawn(|| {
        let _ = std::panic::catch_unwind(run_overlay_loop);
    });
}

pub fn stop_overlay() {
    OVERLAY_STOP.store(true, Ordering::Release);
}

pub fn update_snapshot<F: FnOnce(&mut MenuSnapshot)>(f: F) {
    if let Ok(mut g) = UI_STATE.lock() {
        if let Some(st) = g.as_mut() {
            f(&mut st.snap);
        }
    }
}

pub fn set_toast(msg: impl Into<String>) {
    update_snapshot(|s| {
        s.toast = msg.into();
        s.toast_until = Some(Instant::now() + Duration::from_secs(4));
    });
}

pub fn toggle_menu() {
    if let Ok(mut g) = UI_STATE.lock() {
        if let Some(st) = g.as_mut() {
            st.visible = !st.visible;
        }
    }
}

pub fn current_toast() -> String {
    if let Ok(g) = UI_STATE.lock() {
        if let Some(st) = g.as_ref() {
            let active = st
                .snap
                .toast_until
                .map(|t| Instant::now() < t)
                .unwrap_or(false);
            if active {
                return st.snap.toast.clone();
            }
        }
    }
    String::new()
}

pub fn drain_commands() -> Vec<MenuCommand> {
    if let Ok(mut g) = UI_STATE.lock() {
        if let Some(st) = g.as_mut() {
            return std::mem::take(&mut st.commands);
        }
    }
    Vec::new()
}

struct MenuRow {
    label: String,
    value: String,
}

impl MenuUiState {
    fn rows(&self) -> (&'static str, Vec<MenuRow>) {
        let s = &self.snap;
        match self.page {
            Page::Main => {
                let conn_val = if !s.net_active {
                    "OFFLINE".to_string()
                } else if s.peer_connected {
                    format!("LIVE ({})", s.peer_name)
                } else if s.role == Role::Host {
                    "HOSTING".to_string()
                } else {
                    "JOINING...".to_string()
                };
                let char_val = char_display_name(s.p1_char_hash).to_string();
                let money_val = format!("${}", s.p1_wallet + s.p1_bank);
                let peer_lbl = if s.peer_connected && !s.peer_name.is_empty() {
                    s.peer_name.as_str()
                } else {
                    "Player 2"
                };
                (
                    "MAIN MENU",
                    vec![
                        MenuRow {
                            label: "Connection & Player Name".into(),
                            value: format!("{} >", conn_val),
                        },
                        MenuRow {
                            label: "Character & Clothes (Jason / Lucia)".into(),
                            value: format!("{} >", char_val),
                        },
                        MenuRow {
                            label: "Personal Vehicle & Storage".into(),
                            value: format!("{} >", s.p1_car_name),
                        },
                        MenuRow {
                            label: "Money & Host Player 2 Save".into(),
                            value: format!("{} >", money_val),
                        },
                        MenuRow {
                            label: "Network & Debug / Fail-safe".into(),
                            value: format!(
                                "{} >",
                                if s.peer_connected { fmt_opt_ms(s.rtt_ms) } else { "---".into() }
                            ),
                        },
                        MenuRow {
                            label: format!("Teleport to {}", peer_lbl),
                            value: if s.peer_connected { "GO" } else { "---" }.into(),
                        },
                        MenuRow {
                            label: if s.net_active {
                                "Quick Disconnect"
                            } else {
                                "Quick Connect / Host"
                            }
                            .into(),
                            value: if s.net_active { "STOP" } else { "START" }.into(),
                        },
                    ],
                )
            }
            Page::Connection => {
                let role_s = match s.role {
                    Role::Host => "< Host >",
                    Role::Join => "< Join >",
                };
                let upnp_s = if s.upnp_enabled { "< On >" } else { "< Off >" };
                let hud_s = if s.show_hud_badge { "< On >" } else { "< Off >" };
                let invite_s = s
                    .upnp_external
                    .clone()
                    .unwrap_or_else(|| format!("port {}", s.listen_port));
                (
                    "CONNECTION & NAME",
                    vec![
                        MenuRow {
                            label: if s.net_active {
                                "Disconnect / Stop Co-op"
                            } else if s.role == Role::Host {
                                "Start Hosting Co-op"
                            } else {
                                "Connect to Host"
                            }
                            .into(),
                            value: if s.net_active { "ACTIVE" } else { "OFFLINE" }.into(),
                        },
                        MenuRow {
                            label: "Player Name (Enter = Paste)".into(),
                            value: s.local_player_name.clone(),
                        },
                        MenuRow {
                            label: "Mode / Role".into(),
                            value: role_s.into(),
                        },
                        MenuRow {
                            label: "UPnP Auto Port-Forward".into(),
                            value: upnp_s.into(),
                        },
                        MenuRow {
                            label: "Live Name HUD Badge".into(),
                            value: hud_s.into(),
                        },
                        MenuRow {
                            label: "Copy My Invite (IP + Token)".into(),
                            value: invite_s,
                        },
                        MenuRow {
                            label: "Paste Host Invite from Clipboard".into(),
                            value: s.host_addr.clone(),
                        },
                        MenuRow {
                            label: "Reload Settings from Launcher".into(),
                            value: "SYNC".into(),
                        },
                        MenuRow {
                            label: "Save Settings to mods\\coop.ini".into(),
                            value: "SAVE".into(),
                        },
                    ],
                )
            }
            Page::Character => {
                let npc_label = NPC_PED_PRESETS
                    .get(self.npc_idx)
                    .map(|p| p.0)
                    .unwrap_or("Security");
                (
                    "CHARACTER & CLOTHES",
                    vec![
                        MenuRow {
                            label: "Switch to Jason".into(),
                            value: if s.p1_char_hash == coop_proto::hash::CHAR_JASON {
                                "[ACTIVE]"
                            } else {
                                "SELECT"
                            }
                            .into(),
                        },
                        MenuRow {
                            label: "Switch to Lucia".into(),
                            value: if s.p1_char_hash == coop_proto::hash::CHAR_LUCIA {
                                "[ACTIVE]"
                            } else {
                                "SELECT"
                            }
                            .into(),
                        },
                        MenuRow {
                            label: "Switch to NPC Model".into(),
                            value: format!("< {} >", npc_label),
                        },
                        MenuRow {
                            label: "Restore Story Character".into(),
                            value: "RESTORE".into(),
                        },
                        MenuRow {
                            label: "Wardrobe / Synced Clothes".into(),
                            value: format!("{} items >", s.wardrobe_items.len()),
                        },
                        MenuRow {
                            label: "Force Sync My Clothes to P2".into(),
                            value: "SYNC".into(),
                        },
                    ],
                )
            }
            Page::Wardrobe => {
                let mut rows = vec![MenuRow {
                    label: "Refresh Wardrobe Inventory".into(),
                    value: format!("{} found", s.wardrobe_items.len()),
                }];
                for (i, item) in s.wardrobe_items.iter().enumerate() {
                    rows.push(MenuRow {
                        label: format!("Item #{:02}  0x{:08X}", i + 1, item.item_id),
                        value: if item.worn { "[WORN]" } else { "off" }.into(),
                    });
                }
                ("WARDROBE (ENTER = TOGGLE)", rows)
            }
            Page::VehicleStorage => {
                let veh_label = VEHICLE_PRESETS
                    .get(self.veh_idx)
                    .map(|v| v.0)
                    .unwrap_or("Comet S2");
                let load_label = WEAPON_LOADOUTS
                    .get(self.loadout_idx)
                    .map(|w| w.0)
                    .unwrap_or("Basic");
                (
                    "VEHICLE & STORAGE",
                    vec![
                        MenuRow {
                            label: "Summon Personal Vehicle".into(),
                            value: s.p1_car_name.clone(),
                        },
                        MenuRow {
                            label: "Save Current Car as Personal".into(),
                            value: "SAVE".into(),
                        },
                        MenuRow {
                            label: "Pick Garage Vehicle & Summon".into(),
                            value: format!("< {} >", veh_label),
                        },
                        MenuRow {
                            label: "Equip Personal Weapon Storage".into(),
                            value: format!("< {} >", load_label),
                        },
                        MenuRow {
                            label: "Teleport to Player 2".into(),
                            value: if s.peer_connected { "TP" } else { "---" }.into(),
                        },
                    ],
                )
            }
            Page::MoneySave => {
                let amt = CASH_AMOUNTS[self.cash_idx % CASH_AMOUNTS.len()];
                let my_lbl = if s.local_player_name.is_empty() {
                    "Your"
                } else {
                    s.local_player_name.as_str()
                };
                let peer_lbl = if s.peer_connected && !s.peer_name.is_empty() {
                    s.peer_name.as_str()
                } else {
                    "Player 2"
                };
                let p2_money = if s.peer_connected {
                    format!("${} / B:${}", s.p2_wallet, s.p2_bank)
                } else {
                    "offline".to_string()
                };
                (
                    "MONEY & HOST P2 SAVE",
                    vec![
                        MenuRow {
                            label: format!("Send Cash to {}", peer_lbl),
                            value: format!("< ${} >", amt),
                        },
                        MenuRow {
                            label: format!("{} Cash / Bank", my_lbl),
                            value: format!("${} / ${}", s.p1_wallet, s.p1_bank),
                        },
                        MenuRow {
                            label: format!("{} Cash / Bank", peer_lbl),
                            value: p2_money,
                        },
                        MenuRow {
                            label: format!("Host Save ({})", peer_lbl),
                            value: if s.role == Role::Host {
                                if s.p2_save_active { "SAVED ON HOST" } else { "AUTO" }
                            } else {
                                "HOST-SYNCED"
                            }
                            .into(),
                        },
                        MenuRow {
                            label: format!("Flush {} Save to Disk Now", peer_lbl),
                            value: if s.role == Role::Host { "SAVE" } else { "HOST ONLY" }.into(),
                        },
                    ],
                )
            }
            Page::Network => {
                let n = &s.net;
                let live = s.peer_connected;
                let dash = || "---".to_string();
                (
                    "NETWORK & DEBUG",
                    vec![
                        MenuRow {
                            label: "Network Debug Panel  [F9]".into(),
                            value: if s.show_debug_panel { "< On >" } else { "< Off >" }.into(),
                        },
                        MenuRow {
                            label: "Ping (round trip)".into(),
                            value: if live { fmt_opt_ms(s.rtt_ms) } else { dash() },
                        },
                        MenuRow {
                            label: "Jitter".into(),
                            value: if live { format!("{:.1} ms", n.jitter_ms) } else { dash() },
                        },
                        MenuRow {
                            label: "Playback Delay".into(),
                            value: if live { format!("{} ms", n.delay_ms) } else { dash() },
                        },
                        MenuRow {
                            label: "Peer Send Interval".into(),
                            value: if live && n.peer_send_ms > 0.0 {
                                format!("{:.0} ms ({:.0}/s)", n.peer_send_ms, 1000.0 / n.peer_send_ms)
                            } else {
                                dash()
                            },
                        },
                        MenuRow {
                            label: "Guessed Ahead (last 1 s)".into(),
                            value: if live { format!("{:.1} %", n.ext_pct_recent) } else { dash() },
                        },
                        MenuRow {
                            label: "Late Packets (total)".into(),
                            value: if live { n.dropped_stale.to_string() } else { dash() },
                        },
                        MenuRow {
                            label: if live {
                                format!("Packets In / Out  ({:.0}/s)", n.rx_per_sec)
                            } else {
                                "Packets In / Out".into()
                            },
                            value: if live {
                                format!("{} / {}", n.rx_packets, n.tx_packets)
                            } else {
                                dash()
                            },
                        },
                        MenuRow {
                            label: "Player 2 Distance".into(),
                            value: n
                                .p2_distance_m
                                .filter(|_| live)
                                .map(|d| format!("{:.1} m", d))
                                .unwrap_or_else(dash),
                        },
                        MenuRow {
                            label: "Resync Player 2 (fail-safe)".into(),
                            value: if live { "RESYNC" } else { "---" }.into(),
                        },
                        MenuRow {
                            label: "Emergency Disconnect (fail-safe)".into(),
                            value: if s.net_active { "STOP" } else { "OFFLINE" }.into(),
                        },
                        MenuRow {
                            label: "Write Status to Log  [F8]".into(),
                            value: "LOG".into(),
                        },
                    ],
                )
            }
        }
    }

    fn clamp_cursor(&mut self) {
        let len = self.rows().1.len();
        if len == 0 {
            self.cursor = 0;
            self.scroll = 0;
        } else {
            if self.cursor >= len {
                self.cursor = len - 1;
            }
            let max_vis = MAX_VISIBLE_ROWS;
            if self.cursor < self.scroll {
                self.scroll = self.cursor;
            } else if self.cursor >= self.scroll + max_vis {
                self.scroll = self.cursor + 1 - max_vis;
            }
        }
    }

    fn on_up(&mut self) {
        let len = self.rows().1.len();
        if len > 0 {
            self.cursor = if self.cursor == 0 { len - 1 } else { self.cursor - 1 };
            self.clamp_cursor();
        }
    }

    fn on_down(&mut self) {
        let len = self.rows().1.len();
        if len > 0 {
            self.cursor = (self.cursor + 1) % len;
            self.clamp_cursor();
        }
    }

    fn on_left_right(&mut self, dir: i32) {
        match (self.page, self.cursor) {
            (Page::Connection, 2) => {
                let next = if self.snap.role == Role::Host {
                    Role::Join
                } else {
                    Role::Host
                };
                self.commands.push(MenuCommand::SetRole(next));
            }
            (Page::Connection, 3) => {
                self.commands.push(MenuCommand::ToggleUpnp);
            }
            (Page::Network, 0) => self.commands.push(MenuCommand::ToggleDebugPanel),
            (Page::Connection, 4) => {
                self.commands.push(MenuCommand::ToggleHudBadge);
            }
            (Page::Character, 2) => {
                let n = NPC_PED_PRESETS.len();
                self.npc_idx = (self.npc_idx as isize + dir as isize).rem_euclid(n as isize) as usize;
            }
            (Page::VehicleStorage, 2) => {
                let n = VEHICLE_PRESETS.len();
                self.veh_idx = (self.veh_idx as isize + dir as isize).rem_euclid(n as isize) as usize;
            }
            (Page::VehicleStorage, 3) => {
                let n = WEAPON_LOADOUTS.len();
                self.loadout_idx =
                    (self.loadout_idx as isize + dir as isize).rem_euclid(n as isize) as usize;
            }
            (Page::MoneySave, 0) => {
                let n = CASH_AMOUNTS.len();
                self.cash_idx =
                    (self.cash_idx as isize + dir as isize).rem_euclid(n as isize) as usize;
            }
            _ => {}
        }
    }

    fn on_select(&mut self) {
        match (self.page, self.cursor) {
            (Page::Main, 0) => {
                self.page = Page::Connection;
                self.cursor = 0;
                self.scroll = 0;
            }
            (Page::Main, 1) => {
                self.page = Page::Character;
                self.cursor = 0;
                self.scroll = 0;
                self.commands.push(MenuCommand::RefreshWardrobe);
            }
            (Page::Main, 2) => {
                self.page = Page::VehicleStorage;
                self.cursor = 0;
                self.scroll = 0;
            }
            (Page::Main, 3) => {
                self.page = Page::MoneySave;
                self.cursor = 0;
                self.scroll = 0;
            }
            (Page::Main, 4) => {
                self.page = Page::Network;
                self.cursor = 0;
                self.scroll = 0;
            }
            (Page::Main, 5) => self.commands.push(MenuCommand::TeleportToPeer),
            (Page::Main, 6) => self.commands.push(MenuCommand::SetNetActive(!self.snap.net_active)),

            (Page::Connection, 0) => {
                self.commands.push(MenuCommand::SetNetActive(!self.snap.net_active))
            }
            (Page::Connection, 1) => self.commands.push(MenuCommand::PastePlayerName),
            (Page::Connection, 2) => self.on_left_right(1),
            (Page::Connection, 3) => self.commands.push(MenuCommand::ToggleUpnp),
            (Page::Connection, 4) => self.commands.push(MenuCommand::ToggleHudBadge),
            (Page::Connection, 5) => self.commands.push(MenuCommand::CopyInvite),
            (Page::Connection, 6) => self.commands.push(MenuCommand::PasteInvite),
            (Page::Connection, 7) => self.commands.push(MenuCommand::ReloadConfig),
            (Page::Connection, 8) => self.commands.push(MenuCommand::SaveConfig),

            (Page::Character, 0) => self.commands.push(MenuCommand::SwitchToJason),
            (Page::Character, 1) => self.commands.push(MenuCommand::SwitchToLucia),
            (Page::Character, 2) => self.commands.push(MenuCommand::SwitchToNpc(self.npc_idx)),
            (Page::Character, 3) => self.commands.push(MenuCommand::RestoreStoryChar),
            (Page::Character, 4) => {
                self.page = Page::Wardrobe;
                self.cursor = 0;
                self.scroll = 0;
                self.commands.push(MenuCommand::RefreshWardrobe);
            }
            (Page::Character, 5) => self.commands.push(MenuCommand::ForceSyncClothes),

            (Page::Wardrobe, 0) => self.commands.push(MenuCommand::RefreshWardrobe),
            (Page::Wardrobe, idx) => self.commands.push(MenuCommand::ToggleWardrobeItem(idx - 1)),

            (Page::VehicleStorage, 0) => self.commands.push(MenuCommand::SummonPersonalVehicle),
            (Page::VehicleStorage, 1) => self.commands.push(MenuCommand::SaveCurrentVehicle),
            (Page::VehicleStorage, 2) => {
                self.commands.push(MenuCommand::SelectPersonalVehicle(self.veh_idx))
            }
            (Page::VehicleStorage, 3) => {
                self.commands.push(MenuCommand::EquipWeaponLoadout(self.loadout_idx))
            }
            (Page::VehicleStorage, 4) => self.commands.push(MenuCommand::TeleportToPeer),

            (Page::MoneySave, 0) => {
                let amt = CASH_AMOUNTS[self.cash_idx % CASH_AMOUNTS.len()];
                self.commands.push(MenuCommand::SendCash(amt));
            }
            (Page::MoneySave, 4) => self.commands.push(MenuCommand::SavePeerNow),

            (Page::Network, 0) => self.commands.push(MenuCommand::ToggleDebugPanel),
            (Page::Network, 9) => self.commands.push(MenuCommand::ResyncPeer),
            (Page::Network, 10) => {
                if self.snap.net_active {
                    self.commands.push(MenuCommand::SetNetActive(false))
                }
            }
            (Page::Network, 11) => self.commands.push(MenuCommand::LogStatus),
            _ => {}
        }
    }

    fn on_back(&mut self) {
        match self.page {
            Page::Main => self.visible = false,
            Page::Wardrobe => {
                self.page = Page::Character;
                self.cursor = 4;
                self.scroll = 0;
            }
            other => {
                // Land back on the Main row that opened this page.
                self.cursor = match other {
                    Page::Character => 1,
                    Page::VehicleStorage => 2,
                    Page::MoneySave => 3,
                    Page::Network => 4,
                    _ => 0,
                };
                self.page = Page::Main;
                self.scroll = 0;
                self.clamp_cursor();
            }
        }
    }
}

fn to_wide(s: &str) -> Vec<u16> {
    let mut v: Vec<u16> = s.encode_utf16().collect();
    v.push(0);
    v
}

unsafe extern "system" fn enum_proc(hwnd: *mut c_void, lparam: isize) -> i32 {
    let target_pid = *(lparam as *const u32);
    let mut pid: u32 = 0;
    GetWindowThreadProcessId(hwnd, &mut pid);
    if pid == target_pid && IsWindowVisible(hwnd) != 0 {
        let mut r = Rect::default();
        if GetWindowRect(hwnd, &mut r) != 0 && (r.right - r.left) >= 640 && (r.bottom - r.top) >= 360 {
            let out_ptr = (lparam as *mut usize).add(1);
            *out_ptr = hwnd as usize;
            return 0;
        }
    }
    1
}

fn find_game_window_rect(overlay_hwnd: *mut c_void) -> Option<Rect> {
    let pid = unsafe { win32::GetCurrentProcessId() };
    let mut state: [usize; 2] = [pid as usize, 0];
    unsafe {
        EnumWindows(enum_proc, state.as_mut_ptr() as isize);
    }
    let game_hwnd = state[1] as *mut c_void;
    if game_hwnd.is_null() || game_hwnd == overlay_hwnd {
        return None;
    }
    let mut r = Rect::default();
    if unsafe { GetWindowRect(game_hwnd, &mut r) } != 0 {
        Some(r)
    } else {
        None
    }
}

unsafe extern "system" fn wnd_proc(
    hwnd: *mut c_void,
    msg: u32,
    w_param: usize,
    l_param: isize,
) -> isize {
    if msg == WM_PAINT {
        let mut ps: PaintStruct = std::mem::zeroed();
        let hdc = BeginPaint(hwnd, &mut ps);
        if !hdc.is_null() {
            let (is_menu, hud, dbg) = UI_STATE
                .lock()
                .ok()
                .and_then(|g| {
                    g.as_ref()
                        .map(|st| (st.visible, st.snap.show_hud_badge, st.snap.show_debug_panel))
                })
                .unwrap_or((false, false, false));
            if is_menu {
                paint_menu(hdc);
            } else {
                let mut y = 0;
                if hud {
                    paint_hud_badge(hdc, 0);
                    y = HUD_H;
                }
                if dbg {
                    paint_debug_panel(hdc, y);
                }
            }
        }
        EndPaint(hwnd, &mut ps);
        return 0;
    }
    DefWindowProcW(hwnd, msg, w_param, l_param)
}

/// Height of the compact (menu closed) window for the given toggles; 0 = nothing to show.
fn compact_height(hud: bool, debug: bool) -> i32 {
    (if hud { HUD_H } else { 0 }) + (if debug { DEBUG_H } else { 0 })
}

unsafe fn fill(hdc: *mut c_void, l: i32, t: i32, r: i32, b: i32, col: u32) {
    if r <= l || b <= t {
        return;
    }
    let br = CreateSolidBrush(col);
    let rc = Rect {
        left: l,
        top: t,
        right: r,
        bottom: b,
    };
    FillRect(hdc, &rc, br);
    DeleteObject(br);
}

// --- Vice City theme: the same palette as the launcher ---
const C_BG: u32 = rgb(18, 10, 32);
const C_CARD: u32 = rgb(30, 19, 50);
const C_ROW: u32 = rgb(27, 17, 46);
const C_EDGE: u32 = rgb(56, 36, 88);
const C_FOOT: u32 = rgb(12, 7, 22);
const C_PINK: u32 = rgb(255, 61, 154);
const C_ORANGE: u32 = rgb(255, 150, 64);
const C_CYAN: u32 = rgb(46, 226, 214);
const C_GREEN: u32 = rgb(52, 222, 140);
const C_AMBER: u32 = rgb(255, 190, 80);
const C_RED: u32 = rgb(255, 92, 120);
const C_TEXT: u32 = rgb(250, 242, 255);
const C_MUTED: u32 = rgb(172, 156, 200);
const C_DIM: u32 = rgb(118, 100, 150);
/// Sunset sky behind the menu header, top to bottom.
const SKY: [u32; 4] = [
    rgb(28, 11, 58),
    rgb(88, 24, 116),
    rgb(214, 54, 130),
    rgb(255, 146, 86),
];
/// Pink to orange, like the launcher's PLAY button.
const NEON: [u32; 2] = [C_PINK, C_ORANGE];

fn mix(a: u32, b: u32, t: f32) -> u32 {
    let t = t.clamp(0.0, 1.0);
    let mut out = 0u32;
    for shift in [0u32, 8, 16] {
        let x = ((a >> shift) & 0xFF) as f32;
        let y = ((b >> shift) & 0xFF) as f32;
        out |= ((x + (y - x) * t).round() as u32 & 0xFF) << shift;
    }
    out
}

/// Colour at `t` (0..1) along evenly spaced colour stops.
fn ramp(stops: &[u32], t: f32) -> u32 {
    if stops.len() < 2 {
        return stops.first().copied().unwrap_or(0);
    }
    let pos = t.clamp(0.0, 1.0) * (stops.len() - 1) as f32;
    let i = (pos.floor() as usize).min(stops.len() - 2);
    mix(stops[i], stops[i + 1], pos - i as f32)
}

/// Left-to-right gradient, drawn in 2 px columns.
unsafe fn grad_h(hdc: *mut c_void, l: i32, t: i32, r: i32, b: i32, stops: &[u32]) {
    let span = (r - l - 1).max(1) as f32;
    let mut x = l;
    while x < r {
        let x1 = (x + 2).min(r);
        fill(hdc, x, t, x1, b, ramp(stops, (x - l) as f32 / span));
        x = x1;
    }
}

/// Top-to-bottom gradient, drawn in 1 px rows.
unsafe fn grad_v(hdc: *mut c_void, l: i32, t: i32, r: i32, b: i32, stops: &[u32]) {
    let span = (b - t - 1).max(1) as f32;
    for y in t..b {
        fill(hdc, l, y, r, y + 1, ramp(stops, (y - t) as f32 / span));
    }
}

/// Paints `bg` over the corners of a rectangle so it reads as rounded (radius `rad`).
unsafe fn round_corners(hdc: *mut c_void, l: i32, t: i32, r: i32, b: i32, rad: i32, bg: u32) {
    for i in 0..rad {
        let d = (rad - i) as f32 - 0.5;
        let bite = (rad as f32 - ((rad * rad) as f32 - d * d).max(0.0).sqrt()).round() as i32;
        if bite <= 0 {
            continue;
        }
        fill(hdc, l, t + i, l + bite, t + i + 1, bg);
        fill(hdc, r - bite, t + i, r, t + i + 1, bg);
        fill(hdc, l, b - 1 - i, l + bite, b - i, bg);
        fill(hdc, r - bite, b - 1 - i, r, b - i, bg);
    }
}

/// Striped synthwave sun centred at (cx, cy); only the rows between `top` and `bottom` are drawn.
unsafe fn draw_sun(hdc: *mut c_void, cx: i32, cy: i32, rad: i32, top: i32, bottom: i32) {
    let y0 = (cy - rad).max(top);
    let y1 = (cy + rad).min(bottom);
    for y in y0..y1 {
        let rel = (y - (cy - rad)) as f32 / (2 * rad) as f32;
        // Gaps start a third of the way down and widen toward the horizon.
        if rel > 0.34 {
            let gap = 1 + ((rel - 0.34) * 9.0) as i32;
            if (y - cy + 2 * rad) % 7 < gap {
                continue;
            }
        }
        let dy = (y - cy) as f32 + 0.5;
        let hw = ((rad * rad) as f32 - dy * dy).max(0.0).sqrt() as i32;
        let col = ramp(&[rgb(255, 226, 120), C_ORANGE, C_PINK], rel * 1.6);
        fill(hdc, cx - hw, y, cx + hw, y + 1, col);
    }
}

/// "VICE CITY" -> "V I C E   C I T Y", the letter-spaced look of the launcher's labels.
fn spaced(s: &str) -> String {
    let mut out = String::with_capacity(s.len() * 2);
    for (i, ch) in s.chars().enumerate() {
        if i > 0 {
            out.push(' ');
        }
        out.push(ch);
    }
    out
}

/// Four rising bars like a phone signal meter.
unsafe fn draw_signal_bars(hdc: *mut c_void, x: i32, bottom: i32, bars: u8) {
    let on = match bars {
        4 => C_GREEN,
        3 => rgb(170, 230, 90),
        2 => C_AMBER,
        1 => C_RED,
        _ => C_DIM,
    };
    for i in 0..4i32 {
        let h = 5 + i * 4;
        let col = if (i as u8) < bars { on } else { rgb(62, 44, 88) };
        fill(hdc, x + i * 6, bottom - h, x + i * 6 + 4, bottom, col);
    }
}

/// Green/amber/red for a value where lower is better.
fn grade_col(v: f32, good: f32, ok: f32) -> u32 {
    if v <= good {
        C_GREEN
    } else if v <= ok {
        C_AMBER
    } else {
        C_RED
    }
}

unsafe fn paint_debug_panel(hdc: *mut c_void, y_off: i32) {
    let w = HUD_W;
    let h = DEBUG_H;
    let mem_dc = CreateCompatibleDC(hdc);
    let bmp = CreateCompatibleBitmap(hdc, w, h);
    let old_bmp = SelectObject(mem_dc, bmp);
    let face = to_wide("Segoe UI");
    let font_title = CreateFontW(13, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_lbl = CreateFontW(14, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_val = CreateFontW(15, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());

    fill(mem_dc, 0, 0, w, h, C_BG);
    grad_v(mem_dc, 0, 0, 4, h, &NEON);
    fill(mem_dc, 4, h - 1, w, h, C_EDGE);
    fill(mem_dc, w - 1, 0, w, h, C_EDGE);

    let snap = UI_STATE
        .lock()
        .ok()
        .and_then(|g| g.as_ref().map(|st| st.snap.clone()))
        .unwrap_or_default();
    let n = &snap.net;
    let live = snap.peer_connected;

    SetBkMode(mem_dc, TRANSPARENT_BK);
    let old_font = SelectObject(mem_dc, font_title);
    SetTextColor(mem_dc, C_PINK);
    draw_text_rect(mem_dc, &spaced("NETWORK"), 14, 4, 200, 24, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, font_lbl);
    SetTextColor(mem_dc, C_DIM);
    draw_text_rect(
        mem_dc,
        &format!("game {:.0} fps   [F9]", n.game_fps),
        200,
        4,
        w - 44,
        24,
        DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
    );
    draw_signal_bars(
        mem_dc,
        w - 36,
        22,
        signal_bars(snap.rtt_ms, n.jitter_ms, live),
    );

    // Two columns of label/value pairs.
    let dash = "---".to_string();
    let rtt = snap.rtt_ms.unwrap_or(0.0);
    let cells: [(&str, String, u32); 10] = [
        (
            "Ping",
            if live { fmt_opt_ms(snap.rtt_ms) } else { dash.clone() },
            if live { grade_col(rtt, 80.0, 160.0) } else { C_DIM },
        ),
        (
            "Jitter",
            if live { format!("{:.1} ms", n.jitter_ms) } else { dash.clone() },
            if live { grade_col(n.jitter_ms, 8.0, 20.0) } else { C_DIM },
        ),
        (
            "Delay",
            if live { format!("{} ms", n.delay_ms) } else { dash.clone() },
            if live { C_TEXT } else { C_DIM },
        ),
        (
            "Guessed",
            if live { format!("{:.1} %", n.ext_pct_recent) } else { dash.clone() },
            if live { grade_col(n.ext_pct_recent, 2.0, 10.0) } else { C_DIM },
        ),
        (
            "P2 send",
            if live && n.peer_send_ms > 0.0 {
                format!("{:.0} ms", n.peer_send_ms)
            } else {
                dash.clone()
            },
            if live { C_TEXT } else { C_DIM },
        ),
        (
            "Last pkt",
            match n.ms_since_rx.filter(|_| live) {
                Some(ms) => format!("{} ms ago", ms),
                None => dash.clone(),
            },
            match n.ms_since_rx.filter(|_| live) {
                Some(ms) => grade_col(ms as f32, 100.0, 500.0),
                None => C_DIM,
            },
        ),
        (
            "In / Out",
            if live {
                format!("{:.0}/s  {}/{}", n.rx_per_sec, n.rx_packets, n.tx_packets)
            } else {
                dash.clone()
            },
            if live { C_TEXT } else { C_DIM },
        ),
        (
            "P2 dist",
            n.p2_distance_m
                .filter(|_| live)
                .map(|d| format!("{:.1} m", d))
                .unwrap_or_else(|| dash.clone()),
            if live { C_TEXT } else { C_DIM },
        ),
        (
            // How often Player 2's puppet is actually moved; should track the game fps.
            "P2 moves",
            if live { format!("{:.0}/s", n.p2_moves_per_sec) } else { dash.clone() },
            if !live {
                C_DIM
            } else if n.p2_moves_per_sec >= 10.0 {
                C_GREEN
            } else {
                C_RED
            },
        ),
        (
            // Puppet delete/respawns this session: a climbing number means churn.
            "Rebuilds",
            if live { n.p2_rebuilds.to_string() } else { dash.clone() },
            if !live {
                C_DIM
            } else if n.p2_rebuilds <= 3 {
                C_TEXT
            } else {
                C_AMBER
            },
        ),
    ];
    let col_w = (w - 20) / 2;
    for (i, (lbl, val, col)) in cells.iter().enumerate() {
        let cx = 14 + (i as i32 % 2) * col_w;
        let cy = 28 + (i as i32 / 2) * 21;
        SelectObject(mem_dc, font_lbl);
        SetTextColor(mem_dc, C_MUTED);
        draw_text_rect(mem_dc, lbl, cx, cy, cx + 64, cy + 20, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(mem_dc, font_val);
        SetTextColor(mem_dc, *col);
        draw_text_rect(
            mem_dc,
            val,
            cx + 62,
            cy,
            cx + col_w - 8,
            cy + 20,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
        );
    }

    // Ping sparkline (last 60 s).
    let gx0 = 14;
    let gx1 = w - 14;
    let gy0 = 137;
    let gy1 = h - 10;
    fill(mem_dc, gx0, gy0, gx1, gy1, C_CARD);
    round_corners(mem_dc, gx0, gy0, gx1, gy1, 4, C_BG);
    if !n.ping_history.is_empty() {
        let peak = n.ping_history.iter().cloned().fold(50.0f32, f32::max);
        let span = (gy1 - gy0 - 2) as f32;
        let bar_w = ((gx1 - gx0) / PING_HISTORY as i32).max(1);
        let start = gx1 - bar_w * n.ping_history.len() as i32;
        for (i, v) in n.ping_history.iter().enumerate() {
            let bh = ((v / peak) * span).max(1.0) as i32;
            let x = start + i as i32 * bar_w;
            fill(mem_dc, x, gy1 - 1 - bh, x + bar_w - 1, gy1 - 1, grade_col(*v, 80.0, 160.0));
        }
        SelectObject(mem_dc, font_lbl);
        SetTextColor(mem_dc, C_MUTED);
        draw_text_rect(
            mem_dc,
            &format!("ping 60s  peak {:.0} ms", peak),
            gx0 + 6,
            gy0,
            gx1,
            gy0 + 16,
            DT_LEFT | DT_SINGLELINE,
        );
    } else {
        SelectObject(mem_dc, font_lbl);
        SetTextColor(mem_dc, C_DIM);
        draw_text_rect(
            mem_dc,
            if live { "collecting ping..." } else { "waiting for Player 2..." },
            gx0 + 8,
            gy0,
            gx1,
            gy1,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE,
        );
    }

    BitBlt(hdc, 0, y_off, w, h, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_font);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(font_title);
    DeleteObject(font_lbl);
    DeleteObject(font_val);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

unsafe fn paint_hud_badge(hdc: *mut c_void, y_off: i32) {
    let mem_dc = CreateCompatibleDC(hdc);
    let bmp = CreateCompatibleBitmap(hdc, HUD_W, HUD_H);
    let old_bmp = SelectObject(mem_dc, bmp);

    let face = to_wide("Segoe UI");
    let font_hud = CreateFontW(15, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());

    let snap = UI_STATE
        .lock()
        .ok()
        .and_then(|g| g.as_ref().map(|st| st.snap.clone()))
        .unwrap_or_default();

    // Left bar: red offline, green live, amber waiting. Neon line along the bottom.
    let accent_col = if !snap.net_active {
        C_RED
    } else if snap.peer_connected {
        C_GREEN
    } else {
        C_AMBER
    };
    fill(mem_dc, 0, 0, HUD_W, HUD_H, C_BG);
    fill(mem_dc, 0, 0, 4, HUD_H, accent_col);
    grad_h(mem_dc, 4, HUD_H - 2, HUD_W, HUD_H, &NEON);
    fill(mem_dc, HUD_W - 1, 0, HUD_W, HUD_H - 2, C_EDGE);

    SetBkMode(mem_dc, TRANSPARENT_BK);
    let old_font = SelectObject(mem_dc, font_hud);

    let my_name = if snap.local_player_name.is_empty() {
        "Player"
    } else {
        snap.local_player_name.as_str()
    };
    let toast_active = snap
        .toast_until
        .map(|t| Instant::now() < t)
        .unwrap_or(false)
        && !snap.toast.is_empty();

    if toast_active {
        SetTextColor(mem_dc, C_AMBER);
        draw_text_rect(
            mem_dc,
            &snap.toast,
            14,
            0,
            HUD_W - 50,
            HUD_H - 2,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
        );
    } else {
        let label = if !snap.net_active {
            format!("CO-OP OFFLINE  |  {}", my_name)
        } else if snap.peer_connected {
            let rtt = snap
                .rtt_ms
                .map(|r| format!(" ({:.0}ms)", r))
                .unwrap_or_default();
            format!("LIVE  |  {} & {}{}", my_name, snap.peer_name, rtt)
        } else if snap.role == Role::Host {
            format!("HOST  |  {}  (Waiting for P2)", my_name)
        } else {
            format!("JOIN  |  {} -> {}", my_name, snap.host_addr)
        };
        SetTextColor(mem_dc, C_TEXT);
        draw_text_rect(
            mem_dc,
            &label,
            14,
            0,
            HUD_W - 50,
            HUD_H - 2,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
        );
    }

    SetTextColor(mem_dc, C_CYAN);
    draw_text_rect(
        mem_dc,
        "[F5]",
        HUD_W - 48,
        0,
        HUD_W - 10,
        HUD_H - 2,
        DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
    );

    BitBlt(hdc, 0, y_off, HUD_W, HUD_H, mem_dc, 0, 0, SRCCOPY);

    SelectObject(mem_dc, old_font);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(font_hud);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

unsafe fn paint_menu(hdc: *mut c_void) {
    let mem_dc = CreateCompatibleDC(hdc);
    let bmp = CreateCompatibleBitmap(hdc, MENU_W, MENU_H);
    let old_bmp = SelectObject(mem_dc, bmp);

    let face = to_wide("Segoe UI");
    let font_kicker = CreateFontW(12, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_title = CreateFontW(27, 0, 0, 0, 700, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_sub = CreateFontW(15, 0, 0, 0, 600, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_row = CreateFontW(17, 0, 0, 0, 600, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());
    let font_small = CreateFontW(14, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 4, 0, face.as_ptr());

    fill(mem_dc, 0, 0, MENU_W, MENU_H, C_BG);

    // Header: sunset sky with a striped sun sinking into a teal horizon.
    const HDR_B: i32 = 60;
    grad_v(mem_dc, 0, 0, MENU_W, HDR_B, &SKY);
    draw_sun(mem_dc, MENU_W - 74, HDR_B - 4, 40, 0, HDR_B);
    fill(mem_dc, 0, HDR_B, MENU_W, HDR_B + 2, C_CYAN);

    // Snapshot UI state for rendering
    let render_data = UI_STATE.lock().ok().and_then(|g| {
        g.as_ref().map(|st| {
            let (_, rows) = st.rows();
            (st.page, rows, st.cursor, st.scroll, st.snap.clone())
        })
    });

    SetBkMode(mem_dc, TRANSPARENT_BK);
    let kicker = match render_data.as_ref().map(|(_, _, _, _, s)| s.local_player_name.trim()) {
        Some(name) if !name.is_empty() => {
            let short: String = name.chars().take(14).collect();
            format!("VICE CITY · {}", short.to_uppercase())
        }
        _ => "VICE CITY · LEONIDA".to_string(),
    };
    let old_font = SelectObject(mem_dc, font_kicker);
    SetTextColor(mem_dc, C_CYAN);
    draw_text_rect(
        mem_dc,
        &spaced(&kicker),
        16,
        6,
        MENU_W - 118,
        22,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
    );
    SelectObject(mem_dc, font_title);
    SetTextColor(mem_dc, rgb(255, 255, 255));
    draw_text_rect(mem_dc, "Co-op Menu", 15, 20, MENU_W - 118, HDR_B - 1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, font_small);
    SetTextColor(mem_dc, rgb(255, 232, 246));
    draw_text_rect(mem_dc, "[F5]", MENU_W - 52, 3, MENU_W - 10, 19, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    if let Some((page, rows, cursor, scroll, snap)) = render_data {
        // Subheader: breadcrumb on the left, link status + signal meter on the right.
        let sub_t = HDR_B + 2;
        let sub_b = sub_t + 30;
        fill(mem_dc, 0, sub_t, MENU_W, sub_b, C_CARD);
        fill(mem_dc, 0, sub_b - 1, MENU_W, sub_b, C_EDGE);
        let status_txt = if !snap.net_active {
            "OFFLINE".to_string()
        } else if snap.peer_connected {
            format!("LIVE: {}", snap.peer_name)
        } else if snap.role == Role::Host {
            format!("HOSTING :{}", snap.listen_port)
        } else {
            "JOINING...".to_string()
        };
        let status_col = if !snap.net_active {
            C_RED
        } else if snap.peer_connected {
            C_GREEN
        } else {
            C_AMBER
        };

        SelectObject(mem_dc, font_small);
        SetTextColor(mem_dc, C_MUTED);
        draw_text_rect(mem_dc, page.crumb(), 16, sub_t, 230, sub_b, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(mem_dc, font_sub);
        SetTextColor(mem_dc, status_col);
        draw_text_rect(mem_dc, &status_txt, 230, sub_t, MENU_W - 46, sub_b, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_signal_bars(
            mem_dc,
            MENU_W - 38,
            sub_b - 7,
            signal_bars(snap.rtt_ms, snap.net.jitter_ms, snap.peer_connected),
        );

        // Rows: dark rounded cards, the selected one in the pink-to-orange neon.
        SelectObject(mem_dc, font_row);
        let row_h = 36;
        let top_y = sub_b + 8;
        let max_vis = MAX_VISIBLE_ROWS;
        let needs_scroll = rows.len() > max_vis;
        let row_right = if needs_scroll { MENU_W - 18 } else { MENU_W - 10 };
        for (slot, (idx, row)) in rows
            .iter()
            .enumerate()
            .skip(scroll)
            .take(max_vis)
            .enumerate()
        {
            let y0 = top_y + (slot as i32) * row_h;
            let y1 = y0 + row_h - 4;
            let selected = idx == cursor;
            if selected {
                grad_h(mem_dc, 10, y0, row_right, y1, &NEON);
                SetTextColor(mem_dc, rgb(255, 255, 255));
            } else {
                fill(mem_dc, 10, y0, row_right, y1, C_ROW);
                SetTextColor(mem_dc, C_TEXT);
            }
            round_corners(mem_dc, 10, y0, row_right, y1, 6, C_BG);
            draw_text_rect(
                mem_dc,
                &row.label,
                20,
                y0,
                row_right - 134,
                y1,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
            );
            if !selected {
                SetTextColor(mem_dc, value_col(&row.value));
            }
            draw_text_rect(
                mem_dc,
                &row.value,
                row_right - 150,
                y0,
                row_right - 12,
                y1,
                DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
            );
        }

        // Scrollbar
        if needs_scroll {
            let track_t = top_y;
            let track_b = top_y + max_vis as i32 * row_h - 4;
            fill(mem_dc, MENU_W - 12, track_t, MENU_W - 8, track_b, C_EDGE);
            let span = (track_b - track_t) as f32;
            let thumb_h = (span * max_vis as f32 / rows.len() as f32).max(18.0) as i32;
            let max_scroll = (rows.len() - max_vis) as f32;
            let thumb_t = track_t + ((span - thumb_h as f32) * scroll as f32 / max_scroll) as i32;
            grad_v(mem_dc, MENU_W - 12, thumb_t, MENU_W - 8, thumb_t + thumb_h, &NEON);
        }

        // Help line for the selected row + position counter
        let help_t = top_y + max_vis as i32 * row_h;
        SelectObject(mem_dc, font_small);
        SetTextColor(mem_dc, C_MUTED);
        draw_text_rect(
            mem_dc,
            row_help(page, cursor),
            16,
            help_t,
            MENU_W - 60,
            help_t + 30,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
        );
        SetTextColor(mem_dc, C_DIM);
        draw_text_rect(
            mem_dc,
            &format!("{}/{}", cursor + 1, rows.len()),
            MENU_W - 60,
            help_t,
            MENU_W - 14,
            help_t + 30,
            DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
        );

        // Toast + Footer
        fill(mem_dc, 0, MENU_H - 74, MENU_W, MENU_H - 40, C_CARD);
        grad_v(mem_dc, 0, MENU_H - 74, 4, MENU_H - 40, &NEON);
        SelectObject(mem_dc, font_sub);
        let toast_active = snap
            .toast_until
            .map(|t| Instant::now() < t)
            .unwrap_or(true);
        let toast_msg = if toast_active && !snap.toast.is_empty() {
            snap.toast.as_str()
        } else {
            "F6 Send $1k | F7 Car | F8 Log | F9 Debug Panel"
        };
        SetTextColor(mem_dc, C_AMBER);
        draw_text_rect(
            mem_dc,
            toast_msg,
            16,
            MENU_H - 74,
            MENU_W - 12,
            MENU_H - 40,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
        );

        fill(mem_dc, 0, MENU_H - 40, MENU_W, MENU_H, C_FOOT);
        fill(mem_dc, 0, MENU_H - 40, MENU_W, MENU_H - 39, C_EDGE);
        SelectObject(mem_dc, font_small);
        SetTextColor(mem_dc, C_MUTED);
        draw_text_rect(
            mem_dc,
            "UP/DN Move | LT/RT Value | ENTER Select | BKSP Back | F5 Hide",
            14,
            MENU_H - 40,
            MENU_W - 12,
            MENU_H,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE,
        );
    }

    // Thin frame below the header so the panel stands off the game picture.
    fill(mem_dc, 0, HDR_B + 2, 1, MENU_H, C_EDGE);
    fill(mem_dc, MENU_W - 1, HDR_B + 2, MENU_W, MENU_H, C_EDGE);
    fill(mem_dc, 0, MENU_H - 1, MENU_W, MENU_H, C_EDGE);

    BitBlt(hdc, 0, 0, MENU_W, MENU_H, mem_dc, 0, 0, SRCCOPY);

    SelectObject(mem_dc, old_font);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(font_kicker);
    DeleteObject(font_title);
    DeleteObject(font_sub);
    DeleteObject(font_row);
    DeleteObject(font_small);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
}

unsafe fn draw_text_rect(
    hdc: *mut c_void,
    text: &str,
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
    flags: u32,
) {
    let w = to_wide(text);
    let mut r = Rect {
        left,
        top,
        right,
        bottom,
    };
    // DT_NOPREFIX: draw "&" literally instead of as a keyboard-shortcut underline.
    DrawTextW(hdc, w.as_ptr(), (w.len() - 1) as i32, &mut r, flags | DT_NOPREFIX);
}

fn run_overlay_loop() {
    // CRITICAL: Wait until GTA VI has already created its own `Americas` window, bound its DXGI swapchain,
    // and started running live script frames before creating our overlay HWND inside the same process!
    // Creating a Win32 window earlier causes larp's swapchain init to grab our 410x34 overlay HWND.
    while !OVERLAY_STOP.load(Ordering::Acquire) {
        let ready = UI_STATE
            .lock()
            .ok()
            .and_then(|g| g.as_ref().map(|st| st.snap.engine_active))
            .unwrap_or(false);
        if ready {
            break;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
    if OVERLAY_STOP.load(Ordering::Acquire) {
        return;
    }

    let class_name = to_wide("LarpCoopOverlayMenuClass");
    let win_title = to_wide("Larp Co-op Menu");
    let hinst = unsafe { win32::GetModuleHandleW(ptr::null()) };

    let wc = WndClassExW {
        cb_size: std::mem::size_of::<WndClassExW>() as u32,
        style: 0,
        lpfn_wnd_proc: wnd_proc,
        cb_cls_extra: 0,
        cb_wnd_extra: 0,
        h_instance: hinst,
        h_icon: ptr::null_mut(),
        h_cursor: ptr::null_mut(),
        hbr_background: ptr::null_mut(),
        lpsz_menu_name: ptr::null(),
        lpsz_class_name: class_name.as_ptr(),
        h_icon_sm: ptr::null_mut(),
    };

    unsafe {
        let _ = RegisterClassExW(&wc);
    }

    let ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    let hwnd = unsafe {
        CreateWindowExW(
            ex_style,
            class_name.as_ptr(),
            win_title.as_ptr(),
            WS_POPUP,
            40,
            40,
            MENU_W,
            MENU_H,
            ptr::null_mut(),
            ptr::null_mut(),
            hinst,
            ptr::null_mut(),
        )
    };
    if hwnd.is_null() {
        return;
    }

    unsafe {
        SetLayeredWindowAttributes(hwnd, 0, 232, LWA_ALPHA);
        ShowWindow(hwnd, SW_HIDE);
    }

    let mut f5_down = false;
    let mut f9_down = false;
    let mut last_compact_h: i32 = 0;
    let mut up_down = false;
    let mut dn_down = false;
    let mut lt_down = false;
    let mut rt_down = false;
    let mut ok_down = false;
    let mut bk_down = false;
    let mut last_mode: u8 = 0; // 0=hidden, 1=hud badge and/or debug panel, 2=full menu
    let mut last_pos_check = Instant::now()
        .checked_sub(Duration::from_secs(1))
        .unwrap_or_else(Instant::now);
    let mut last_redraw = Instant::now();

    while !OVERLAY_STOP.load(Ordering::Acquire) {
        // Pump Win32 messages
        unsafe {
            let mut msg: Msg = std::mem::zeroed();
            while PeekMessageW(&mut msg, hwnd, 0, 0, PM_REMOVE) != 0 {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }

        let mut dirty = false;
        let f5 = win32::is_key_pressed_edge(win32::VK_F5, &mut f5_down);
        let f9 = win32::is_key_pressed_edge(win32::VK_F9, &mut f9_down);

        let (menu_visible, compact_h) = if let Ok(mut g) = UI_STATE.lock() {
            if let Some(st) = g.as_mut() {
                if f5 {
                    st.visible = !st.visible;
                    dirty = true;
                }
                if f9 {
                    st.commands.push(MenuCommand::ToggleDebugPanel);
                }
                if st.visible {
                    let up = win32::is_key_down(win32::VK_UP) || win32::is_key_down(win32::VK_NUMPAD8);
                    let dn = win32::is_key_down(win32::VK_DOWN) || win32::is_key_down(win32::VK_NUMPAD2);
                    let lt = win32::is_key_down(win32::VK_LEFT) || win32::is_key_down(win32::VK_NUMPAD4);
                    let rt = win32::is_key_down(win32::VK_RIGHT) || win32::is_key_down(win32::VK_NUMPAD6);
                    let ok = win32::is_key_down(win32::VK_RETURN) || win32::is_key_down(win32::VK_NUMPAD5);
                    let bk = win32::is_key_down(win32::VK_BACK) || win32::is_key_down(win32::VK_NUMPAD0);

                    if up && !up_down {
                        st.on_up();
                        dirty = true;
                    }
                    if dn && !dn_down {
                        st.on_down();
                        dirty = true;
                    }
                    if lt && !lt_down {
                        st.on_left_right(-1);
                        dirty = true;
                    }
                    if rt && !rt_down {
                        st.on_left_right(1);
                        dirty = true;
                    }
                    if ok && !ok_down {
                        st.on_select();
                        dirty = true;
                    }
                    if bk && !bk_down {
                        st.on_back();
                        dirty = true;
                    }
                    up_down = up;
                    dn_down = dn;
                    lt_down = lt;
                    rt_down = rt;
                    ok_down = ok;
                    bk_down = bk;
                }
                (st.visible, compact_height(st.snap.show_hud_badge, st.snap.show_debug_panel))
            } else {
                (false, 0)
            }
        } else {
            (false, 0)
        };

        let hud_enabled = compact_h > 0;
        let game_rect = if menu_visible || hud_enabled {
            if last_mode == 0 || last_pos_check.elapsed() >= Duration::from_millis(250) {
                last_pos_check = Instant::now();
                find_game_window_rect(hwnd)
            } else {
                None
            }
        } else {
            None
        };

        let desired_mode: u8 = if menu_visible {
            2
        } else if hud_enabled {
            if last_mode != 0 || game_rect.is_some() {
                1
            } else {
                0
            }
        } else {
            0
        };

        if desired_mode != last_mode {
            last_mode = desired_mode;
            match desired_mode {
                0 => unsafe {
                    ShowWindow(hwnd, SW_HIDE);
                },
                1 => {
                    let (x, y) = game_rect
                        .or_else(|| find_game_window_rect(hwnd))
                        .map(|gr| (gr.left + 16, gr.top + 42))
                        .unwrap_or((24, 48));
                    unsafe {
                        SetLayeredWindowAttributes(hwnd, 0, 214, LWA_ALPHA);
                        SetWindowPos(hwnd, HWND_TOPMOST, x, y, HUD_W, compact_h, SWP_NOACTIVATE);
                        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    }
                    dirty = true;
                }
                _ => {
                    let (x, y) = game_rect
                        .or_else(|| find_game_window_rect(hwnd))
                        .map(|gr| (gr.left + 24, gr.top + 44))
                        .unwrap_or((32, 48));
                    unsafe {
                        SetLayeredWindowAttributes(hwnd, 0, 234, LWA_ALPHA);
                        SetWindowPos(hwnd, HWND_TOPMOST, x, y, MENU_W, MENU_H, SWP_NOACTIVATE);
                        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    }
                    dirty = true;
                }
            }
        } else if desired_mode == 1 && compact_h != last_compact_h {
            // Debug panel or badge toggled while the menu is closed: resize in place.
            unsafe {
                SetWindowPos(
                    hwnd,
                    HWND_TOPMOST,
                    0,
                    0,
                    HUD_W,
                    compact_h,
                    SWP_NOMOVE | SWP_NOACTIVATE,
                );
            }
            dirty = true;
        } else if desired_mode != 0 {
            if let Some(gr) = game_rect {
                let (x, y) = if desired_mode == 2 {
                    (gr.left + 24, gr.top + 44)
                } else {
                    (gr.left + 16, gr.top + 42)
                };
                unsafe {
                    SetWindowPos(
                        hwnd,
                        HWND_TOPMOST,
                        x,
                        y,
                        0,
                        0,
                        SWP_NOSIZE | SWP_NOACTIVATE,
                    );
                }
            }
        }
        if desired_mode == 1 {
            last_compact_h = compact_h;
        }

        if desired_mode != 0 {
            let interval = if desired_mode == 2 { 180 } else { 350 };
            if dirty || last_redraw.elapsed() >= Duration::from_millis(interval) {
                last_redraw = Instant::now();
                unsafe {
                    InvalidateRect(hwnd, ptr::null(), 0);
                }
            }
        }

        std::thread::sleep(Duration::from_millis(16));
    }

    unsafe {
        DestroyWindow(hwnd);
    }
}

/// Colour for a row value: green for on/active, grey for off/unavailable, red for stop.
fn value_col(v: &str) -> u32 {
    let u = v.to_ascii_uppercase();
    if u.contains("STOP") {
        C_RED
    } else if u.contains("< ON >") || u.contains("[ACTIVE]") || u.contains("[WORN]") || u.starts_with("LIVE") || u == "ACTIVE" {
        C_GREEN
    } else if u.contains("< OFF >") || u == "OFF" || u == "OFFLINE" || u == "---" || u == "HOST ONLY" {
        C_DIM
    } else {
        C_CYAN
    }
}

#[cfg(test)]
mod preview {
    //! Renders the overlay into off-screen bitmaps so the layout can be checked without the game:
    //! `set COOP_OVERLAY_PREVIEW_DIR=...` then `cargo test -p coop-mod -- --ignored overlay_preview`.
    use super::*;

    #[repr(C)]
    struct BitmapInfoHeader {
        size: u32,
        width: i32,
        height: i32,
        planes: u16,
        bit_count: u16,
        compression: u32,
        size_image: u32,
        x_ppm: i32,
        y_ppm: i32,
        clr_used: u32,
        clr_important: u32,
    }

    #[link(name = "user32")]
    extern "system" {
        fn GetDC(hwnd: *mut c_void) -> *mut c_void;
        fn ReleaseDC(hwnd: *mut c_void, hdc: *mut c_void) -> i32;
    }
    #[link(name = "gdi32")]
    extern "system" {
        fn GetDIBits(
            hdc: *mut c_void,
            hbm: *mut c_void,
            start: u32,
            lines: u32,
            bits: *mut u8,
            bmi: *mut BitmapInfoHeader,
            usage: u32,
        ) -> i32;
    }

    unsafe fn render(path: &std::path::Path, w: i32, h: i32, paint: impl Fn(*mut c_void)) {
        let screen = GetDC(ptr::null_mut());
        let dc = CreateCompatibleDC(screen);
        let bmp = CreateCompatibleBitmap(screen, w, h);
        let old = SelectObject(dc, bmp);
        paint(dc);
        SelectObject(dc, old);
        let mut hdr = BitmapInfoHeader {
            size: std::mem::size_of::<BitmapInfoHeader>() as u32,
            width: w,
            height: h,
            planes: 1,
            bit_count: 32,
            compression: 0,
            size_image: 0,
            x_ppm: 0,
            y_ppm: 0,
            clr_used: 0,
            clr_important: 0,
        };
        let mut px = vec![0u8; (w * h * 4) as usize];
        GetDIBits(dc, bmp, 0, h as u32, px.as_mut_ptr(), &mut hdr, 0);
        DeleteObject(bmp);
        DeleteDC(dc);
        ReleaseDC(ptr::null_mut(), screen);

        let mut f = Vec::new();
        let file_size = 14 + 40 + px.len() as u32;
        f.extend_from_slice(b"BM");
        f.extend_from_slice(&file_size.to_le_bytes());
        f.extend_from_slice(&0u32.to_le_bytes());
        f.extend_from_slice(&54u32.to_le_bytes());
        f.extend_from_slice(&40u32.to_le_bytes());
        f.extend_from_slice(&w.to_le_bytes());
        f.extend_from_slice(&h.to_le_bytes());
        f.extend_from_slice(&1u16.to_le_bytes());
        f.extend_from_slice(&32u16.to_le_bytes());
        f.extend_from_slice(&[0u8; 24]);
        f.extend_from_slice(&px);
        std::fs::write(path, f).unwrap();
    }

    fn set_state(page: Page, cursor: usize) {
        let mut net = NetDebug {
            jitter_ms: 4.2,
            delay_ms: 52,
            peer_send_ms: 16.7,
            ext_pct_recent: 1.3,
            dropped_stale: 3,
            tx_packets: 18234,
            rx_packets: 18102,
            rx_per_sec: 62.0,
            ms_since_rx: Some(14),
            p2_distance_m: Some(12.4),
            game_fps: 58.0,
            p2_moves_per_sec: 57.0,
            p2_rebuilds: 1,
            ping_history: Default::default(),
        };
        for i in 0..60 {
            net.ping_history
                .push_back(38.0 + ((i * 7) % 23) as f32 + if i == 41 { 120.0 } else { 0.0 });
        }
        let snap = MenuSnapshot {
            engine_active: true,
            peer_connected: true,
            peer_name: "Showid".into(),
            local_player_name: "Melleboi".into(),
            role: Role::Join,
            rtt_ms: Some(46.0),
            show_debug_panel: true,
            p1_wallet: 1200,
            p1_bank: 54000,
            toast_until: Some(Instant::now()),
            net,
            ..MenuSnapshot::default()
        };
        let mut g = UI_STATE.lock().unwrap();
        *g = Some(MenuUiState {
            visible: true,
            page,
            cursor,
            scroll: 0,
            npc_idx: 0,
            veh_idx: 0,
            loadout_idx: 0,
            cash_idx: 1,
            snap,
            commands: Vec::new(),
        });
        g.as_mut().unwrap().clamp_cursor();
    }

    #[test]
    #[ignore]
    fn overlay_preview() {
        let dir = std::path::PathBuf::from(
            std::env::var("COOP_OVERLAY_PREVIEW_DIR").unwrap_or_else(|_| ".".into()),
        );
        unsafe {
            set_state(Page::Main, 4);
            render(&dir.join("menu-main.bmp"), MENU_W, MENU_H, |dc| paint_menu(dc));
            set_state(Page::Network, 11);
            render(&dir.join("menu-network.bmp"), MENU_W, MENU_H, |dc| paint_menu(dc));
            for (name, page) in [
                ("connection", Page::Connection),
                ("character", Page::Character),
                ("wardrobe", Page::Wardrobe),
                ("vehicle", Page::VehicleStorage),
                ("money", Page::MoneySave),
            ] {
                set_state(page, 1);
                render(&dir.join(format!("menu-{}.bmp", name)), MENU_W, MENU_H, |dc| paint_menu(dc));
            }
            render(&dir.join("hud-debug.bmp"), HUD_W, HUD_H + DEBUG_H, |dc| {
                paint_hud_badge(dc, 0);
                paint_debug_panel(dc, HUD_H);
            });
        }
    }
}
