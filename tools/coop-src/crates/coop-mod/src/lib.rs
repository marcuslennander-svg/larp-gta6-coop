mod engine;
mod game;
mod logger;
mod natives;
mod overlay;
mod profile;
mod remote;
mod spawner;
mod wardrobe;
mod win32;
mod world_sync;

use coop_proto::config::{sanitize_player_name, CoopConfig, LogLevel, Role};
use coop_proto::hash::char_display_name;
use coop_proto::packet::{
    OutfitSync, Packet, PeerSaveRestore, PlayerState, ProfileSync, VehicleState,
};
use coop_proto::savesync::{self, SaveServer};
use coop_proto::upnp::{self, MappingGuardInfo};
use coop_proto::{is_transient_udp_error, PROTOCOL_VERSION};
use engine::SHARED;
use game::GameImageDetector;
use logger::Logger;
use overlay::MenuCommand;
use profile::HostPeerStore;
use remote::{RemotePlayerBuf, RemoteVehicleBuf};
use std::collections::HashSet;
use std::ffi::c_void;
use std::net::{SocketAddr, ToSocketAddrs, UdpSocket};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

static SHUTDOWN_REQUESTED: AtomicBool = AtomicBool::new(false);
static HMODULE_ADDR: AtomicUsize = AtomicUsize::new(0);

const ENV_LARP_MOD_PROFILE: &[u16] = &[
    b'L' as u16,
    b'A' as u16,
    b'R' as u16,
    b'P' as u16,
    b'_' as u16,
    b'M' as u16,
    b'O' as u16,
    b'D' as u16,
    b'_' as u16,
    b'P' as u16,
    b'R' as u16,
    b'O' as u16,
    b'F' as u16,
    b'I' as u16,
    b'L' as u16,
    b'E' as u16,
    0,
];

#[no_mangle]
pub unsafe extern "system" fn DllMain(
    hinst_dll: *mut c_void,
    fdw_reason: u32,
    _lpv_reserved: *mut c_void,
) -> i32 {
    match fdw_reason {
        win32::DLL_PROCESS_ATTACH => {
            let _ = win32::DisableThreadLibraryCalls(hinst_dll);
            if !win32::has_non_empty_env_var(ENV_LARP_MOD_PROFILE) {
                return 1;
            }
            HMODULE_ADDR.store(hinst_dll as usize, Ordering::Release);
            let _ = win32::spawn_raw_thread(worker_entry, hinst_dll);
            1
        }
        win32::DLL_PROCESS_DETACH => {
            SHUTDOWN_REQUESTED.store(true, Ordering::Release);
            overlay::stop_overlay();
            1
        }
        _ => 1,
    }
}

unsafe extern "system" fn worker_entry(_param: *mut c_void) -> u32 {
    let _ = std::panic::catch_unwind(|| {
        run_worker();
    });
    0
}

struct PeerConnection {
    addr: SocketAddr,
    name: String,
    game_hash: String,
    last_rx: Instant,
    rtt_ms: Option<f32>,
    rx_packets: u64,
    tx_packets: u64,
    last_vehicle: Option<VehicleState>,
    last_profile: Option<ProfileSync>,
    last_outfit: Option<OutfitSync>,
    last_char_hash: u32,
    seen_transfer_ids: HashSet<u32>,
    /// Host-authoritative live record of this peer's progress, persisted to `data-coop\peers\<name>.ini`
    host_save: PeerSaveRestore,
    host_save_dirty: bool,
    last_host_save_flush: Instant,
    /// Host: position last written to the peer's save file (to save again after big moves).
    host_save_flushed_pos: [f32; 3],
    /// Joiner: when this connection was made, and whether the host sent our saved data.
    connected_at: Instant,
    restore_received: bool,
    /// Joiner: we already decided what to do when no saved data arrived.
    restore_fallback_done: bool,
}

/// Joiner: how long to wait for the host's saved data before using our local backup.
const RESTORE_FALLBACK_SECS: u64 = 8;
/// Joiner: how often our own state is written to the local backup of the host save.
const JOINER_BACKUP_SECS: u64 = 10;
/// Host: save the joiner's file again once they moved this far (metres) since the last write.
const HOST_SAVE_MOVE_M: f32 = 25.0;

struct ActiveTransport {
    sock: UdpSocket,
    upnp_mapping: Option<MappingGuardInfo>,
    last_upnp_renew: Instant,
    join_target: Option<SocketAddr>,
}

fn start_transport(cfg: &CoopConfig, log: &mut Logger) -> Option<ActiveTransport> {
    let bind_addr = match cfg.role {
        Role::Host => format!("0.0.0.0:{}", cfg.listen_port),
        Role::Join => "0.0.0.0:0".to_string(),
    };
    let sock = match UdpSocket::bind(&bind_addr) {
        Ok(s) => s,
        Err(e) => {
            log.error(&format!("Failed to bind UDP {}: {}", bind_addr, e));
            overlay::set_toast(format!("UDP bind failed: {}", e));
            return None;
        }
    };
    if let Err(e) = sock.set_nonblocking(true) {
        log.error(&format!("Failed to set UDP non-blocking: {}", e));
        return None;
    }
    log.info(&format!(
        "Transport STARTED ({:?}) on {}",
        cfg.role,
        sock.local_addr()
            .map(|a| a.to_string())
            .unwrap_or_else(|_| bind_addr.clone())
    ));

    let mut upnp_mapping = None;
    if cfg.role == Role::Host && cfg.upnp {
        log.info(&format!("Mapping UPnP UDP {}...", cfg.listen_port));
        match upnp::open_udp_port(cfg.listen_port, 3600, "larp-coop") {
            Ok(info) => {
                log.info(&format!(
                    "UPnP READY: {}:{} -> {}:{} (lease={}s)",
                    info.external_ip,
                    info.external_port,
                    info.gateway.local_ip,
                    cfg.listen_port,
                    info.effective_lease_secs
                ));
                log.info(&format!(
                    "SHARE WITH FRIEND -> host = {}:{} | token = {}",
                    info.external_ip, info.external_port, cfg.token
                ));
                if let Some(w) = upnp::cgnat_or_private_warning(info.external_ip) {
                    log.warn(w);
                }
                overlay::set_toast(format!(
                    "Hosting live! UPnP {}:{}",
                    info.external_ip, info.external_port
                ));
                upnp_mapping = Some(info);
            }
            Err(e) => {
                log.warn(&format!("UPnP failed: {} (LAN/Tailscale/bot still work)", e));
                overlay::set_toast(format!("Hosting locally on UDP {}", cfg.listen_port));
            }
        }
    } else if cfg.role == Role::Host {
        overlay::set_toast(format!("Hosting locally on UDP {}", cfg.listen_port));
    }

    let join_target = if cfg.role == Role::Join {
        match cfg.host.to_socket_addrs() {
            Ok(mut addrs) => match addrs.next() {
                Some(a) => {
                    log.info(&format!("Join target resolved: {}", a));
                    overlay::set_toast(format!("Connecting to {}...", a));
                    Some(a)
                }
                None => {
                    log.error(&format!("Host '{}' resolved to no addresses", cfg.host));
                    overlay::set_toast("Invalid host IP! Paste invite in F5 menu.");
                    None
                }
            },
            Err(e) => {
                log.error(&format!("Failed to resolve '{}': {}", cfg.host, e));
                overlay::set_toast("Set host IP via F5 -> Paste Invite!");
                None
            }
        }
    } else {
        None
    };

    Some(ActiveTransport {
        sock,
        upnp_mapping,
        last_upnp_renew: Instant::now(),
        join_target,
    })
}

fn stop_transport(
    transport: &mut Option<ActiveTransport>,
    peer: &mut Option<PeerConnection>,
    peer_store: &HostPeerStore,
    role: Role,
    jitter: &mut RemotePlayerBuf,
    veh_jitter: &mut RemoteVehicleBuf,
    log: &mut Logger,
) {
    if let Some(ref p) = peer {
        if role == Role::Host {
            if let Ok(path) = peer_store.save(&p.name, &p.host_save) {
                log.info(&format!(
                    "Saved Host-authoritative progress for '{}' to {}",
                    p.name,
                    path.display()
                ));
            }
        }
        if let Some(ref tr) = transport {
            let _ = tr.sock.send_to(
                &Packet::Disconnect {
                    reason: "disconnected by menu".to_string(),
                }
                .encode(),
                p.addr,
            );
        }
    }
    *peer = None;
    jitter.clear();
    veh_jitter.clear();
    if let Some(tr) = transport.take() {
        if let Some(ref info) = tr.upnp_mapping {
            let _ = info.gateway.remove_udp_mapping(info.external_port);
            log.info(&format!("Removed UPnP mapping on UDP {}", info.external_port));
        }
    }
    if let Ok(mut sh) = SHARED.lock() {
        sh.peer_connected = false;
        sh.remote_player = None;
        sh.remote_vehicle = None;
        sh.remote_profile = None;
        sh.remote_outfit = None;
        sh.inbound_world = Default::default();
        sh.outbound_world.clear();
    }
    log.info("Transport STOPPED (offline).");
}

fn resolve_paths() -> (PathBuf, PathBuf) {
    let hmod = HMODULE_ADDR.load(Ordering::Acquire);
    if let Some(dll_path) = win32::module_path(hmod) {
        if let Some(mods_dir) = dll_path.parent() {
            let root_dir = mods_dir
                .parent()
                .map(|p| p.to_path_buf())
                .unwrap_or_else(|| mods_dir.to_path_buf());
            return (root_dir, mods_dir.to_path_buf());
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    let mods_dir = cwd.join("mods");
    (cwd, mods_dir)
}

fn run_worker() {
    let (root_dir, mods_dir) = resolve_paths();
    let log_path = root_dir.join("logs").join("coop-mod.log");
    let mut log = Logger::open(&log_path, LogLevel::Info);

    let profile_slot = std::env::var("LARP_MOD_PROFILE").unwrap_or_else(|_| "coop".to_string());
    let data_dir = std::env::var("LARP_DATA_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|_| root_dir.join(format!("data-{}", profile_slot)));
    let peer_store = HostPeerStore::new(&data_dir);
    // Host: serves its current story save so joiners' launchers can start from it.
    let mut save_server = SaveServer::new(savesync::saves_dir(&data_dir));

    let ini_path = mods_dir.join("coop.ini");
    let status_json_path = root_dir.join("logs").join("coop-status.json");
    let cmd_file_path = root_dir.join("logs").join("coop-cmd.txt");
    let _ = std::fs::remove_file(&cmd_file_path);

    let mut cfg = if ini_path.exists() {
        match CoopConfig::load_file(&ini_path) {
            Ok(c) => {
                log.set_level(c.log_level);
                log.info(&format!("Loaded config from {}", ini_path.display()));
                c
            }
            Err(e) => {
                log.warn(&format!("{} — falling back to defaults", e));
                CoopConfig::default()
            }
        }
    } else {
        let def = CoopConfig::default();
        let _ = std::fs::create_dir_all(&mods_dir);
        let _ = std::fs::write(&ini_path, def.to_ini_string());
        def
    };
    if let Ok(env_name) = std::env::var("LARP_COOP_PLAYER_NAME") {
        let clean = sanitize_player_name(&env_name);
        if !clean.is_empty() && clean != "Player" {
            cfg.player_name = clean;
        }
    }
    let mut last_ini_mtime = file_mtime(&ini_path);
    if let Ok(mut sh) = SHARED.lock() {
        sh.role = cfg.role;
        sh.local_player_name = cfg.player_name.clone();
    }

    log.info(&format!(
        "Config: role={:?}, player='{}', port={}, host='{}', upnp={}, auto_connect={}, hud_badge={}, protocol=v{}",
        cfg.role, cfg.player_name, cfg.listen_port, cfg.host, cfg.upnp, cfg.auto_connect, cfg.show_hud_badge, PROTOCOL_VERSION
    ));
    log.info("Hotkeys: [F5] Co-op Menu | [F6] Send $1,000 | [F7] Personal Car | [F8] Log Snapshot | [F9] Network Debug Panel");

    // Launch native Win32 F5 overlay menu thread
    overlay::start_overlay_thread();
    overlay::update_snapshot(|ui| {
        ui.local_player_name = cfg.player_name.clone();
        ui.show_hud_badge = cfg.show_hud_badge;
        ui.show_debug_panel = cfg.debug_overlay;
        ui.role = cfg.role;
        ui.upnp_enabled = cfg.upnp;
        ui.host_addr = cfg.host.clone();
        ui.listen_port = cfg.listen_port;
        ui.token = cfg.token.clone();
    });

    let mut detector = GameImageDetector::new();
    let mut hook_attempted = false;
    let mut jitter = RemotePlayerBuf;
    let mut veh_jitter = RemoteVehicleBuf;
    let mut peer: Option<PeerConnection> = None;
    let mut transport: Option<ActiveTransport> = if cfg.auto_connect {
        start_transport(&cfg, &mut log)
    } else {
        None
    };

    let started = Instant::now();
    let mut last_image_poll = started
        .checked_sub(Duration::from_secs(1))
        .unwrap_or(started);
    let mut last_tick = started;
    let mut last_ping = started;
    let mut last_profile_sync = started;
    let mut last_outfit_heartbeat = started;
    let mut last_hello = started
        .checked_sub(Duration::from_secs(5))
        .unwrap_or(started);
    let mut last_status_log = started;
    let mut last_ui_sync = started;
    let mut _last_world_sync = started;
    let mut last_joiner_backup = started;
    // Joiner's own copy of what the host saves for it: data-<slot>\host-backups\<host>.ini
    let joiner_backup = HostPeerStore::in_dir(data_dir.join("host-backups"));
    let mut last_ipc_poll = started;
    let mut last_status_write = started
        .checked_sub(Duration::from_secs(1))
        .unwrap_or(started);

    let mut state_seq: u32 = 0;
    let mut last_state_send = started;
    let mut last_sent_state: Option<(PlayerState, Option<VehicleState>)> = None;
    let mut ping_seq: u32 = 0;
    let mut f6_down = false;
    let mut f7_down = false;
    let mut f8_down = false;
    // Network debug panel bookkeeping (per-second rates).
    let mut net_dbg = overlay::NetDebug::default();
    let mut dbg_last_sec = started;
    let mut dbg_prev_counts: (u64, u64, u64, u64, u64) = (0, 0, 0, 0, 0); // interp, extrap, rx, frames, p2 moves
    let mut recv_buf = [0u8; 4096];

    while !SHUTDOWN_REQUESTED.load(Ordering::Acquire) {
        let now = Instant::now();
        let elapsed_ms = remote::now_ms();

        // 1. Detect `larp-image-*.dll` and install RAGE 9 tick hook
        if detector.image.is_none()
            && now.duration_since(last_image_poll) >= Duration::from_millis(250)
        {
            last_image_poll = now;
            if let Some(info) = detector.poll() {
                log.info(&format!(
                    "DETECTED GAME IMAGE: {} @ 0x{:016X} (size={} MB, hash={}, v1.0.2.1={}, pe_ts=0x{:08X})",
                    info.module_name,
                    info.base,
                    info.size / (1024 * 1024),
                    info.hash_prefix,
                    info.matches_v1021,
                    info.pe_timestamp
                ));
                if !hook_attempted {
                    hook_attempted = true;
                    match engine::install_engine_hook(
                        info.base,
                        info.size,
                        cfg.role,
                        cfg.player_name.clone(),
                        data_dir.clone(),
                    ) {
                        Ok(n) => {
                            log.info(&format!(
                                "ENGINE HOOK READY: bound {} RAGE 9 natives, detoured PLAYER_PED_ID",
                                n
                            ));
                        }
                        Err(e) => {
                            log.error(&format!("Engine hook install failed: {}", e));
                        }
                    }
                }
            }
        }

        // 2. Process F5 Menu commands
        for cmd in overlay::drain_commands() {
            match cmd {
                MenuCommand::SetNetActive(enable) => {
                    if enable && transport.is_none() {
                        transport = start_transport(&cfg, &mut log);
                    } else if !enable && transport.is_some() {
                        stop_transport(
                            &mut transport,
                            &mut peer,
                            &peer_store,
                            cfg.role,
                            &mut jitter,
                            &mut veh_jitter,
                            &mut log,
                        );
                        overlay::set_toast("Disconnected from Co-op");
                    }
                }
                MenuCommand::SetRole(new_role) => {
                    if cfg.role != new_role {
                        let was_active = transport.is_some();
                        if was_active {
                            stop_transport(
                                &mut transport,
                                &mut peer,
                                &peer_store,
                                cfg.role,
                                &mut jitter,
                                &mut veh_jitter,
                                &mut log,
                            );
                        }
                        cfg.role = new_role;
                        if let Ok(mut sh) = SHARED.lock() {
                            sh.role = new_role;
                        }
                        if was_active {
                            transport = start_transport(&cfg, &mut log);
                        }
                        overlay::set_toast(format!("Role set to {:?}", new_role));
                    }
                }
                MenuCommand::ToggleUpnp => {
                    cfg.upnp = !cfg.upnp;
                    overlay::set_toast(format!(
                        "UPnP {} (reconnect to apply)",
                        if cfg.upnp { "ON" } else { "OFF" }
                    ));
                }
                MenuCommand::ToggleHudBadge => {
                    cfg.show_hud_badge = !cfg.show_hud_badge;
                    let _ = write_ini_and_track(&ini_path, &cfg, &mut last_ini_mtime);
                    overlay::set_toast(format!(
                        "Live Name HUD {}",
                        if cfg.show_hud_badge { "ON" } else { "OFF" }
                    ));
                }
                MenuCommand::PastePlayerName => {
                    if let Some(raw) = win32::clipboard_get_text() {
                        let clean = sanitize_player_name(&raw);
                        if !clean.is_empty() {
                            apply_local_name_change(
                                &mut cfg,
                                clean,
                                &ini_path,
                                &mut last_ini_mtime,
                                &transport,
                                &mut peer,
                                &mut log,
                            );
                        }
                    } else {
                        overlay::set_toast("Copy a name to clipboard first (or use Launcher)");
                    }
                }
                MenuCommand::ReloadConfig => {
                    reload_config_live(
                        &ini_path,
                        &mut last_ini_mtime,
                        &mut cfg,
                        &mut transport,
                        &mut peer,
                        &peer_store,
                        &mut jitter,
                        &mut veh_jitter,
                        &mut log,
                    );
                }
                MenuCommand::CopyInvite => {
                    let invite = build_invite_string(&cfg, &transport);
                    if win32::clipboard_set_text(&invite) {
                        overlay::set_toast(format!("Copied: {}", invite));
                        log.info(&format!("Copied invite to clipboard: {}", invite));
                    } else {
                        overlay::set_toast("Clipboard copy failed");
                    }
                }
                MenuCommand::PasteInvite => {
                    if let Some(raw) = win32::clipboard_get_text() {
                        let trimmed = raw.trim();
                        let (host_part, tok_part) = match trimmed.split_once('|') {
                            Some((h, t)) => (h.trim(), Some(t.trim())),
                            None => (trimmed, None),
                        };
                        if host_part.contains(':') && !host_part.contains(' ') {
                            cfg.host = host_part.to_string();
                            if let Some(t) = tok_part {
                                if !t.is_empty() {
                                    cfg.token = t.to_string();
                                }
                            }
                            cfg.role = Role::Join;
                            let _ = write_ini_and_track(&ini_path, &cfg, &mut last_ini_mtime);
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.role = Role::Join;
                            }
                            if transport.is_some() {
                                stop_transport(
                                    &mut transport,
                                    &mut peer,
                                    &peer_store,
                                    Role::Join,
                                    &mut jitter,
                                    &mut veh_jitter,
                                    &mut log,
                                );
                                transport = start_transport(&cfg, &mut log);
                            }
                            overlay::set_toast(format!("Host set: {}", cfg.host));
                            log.info(&format!("Pasted invite from clipboard: host={}", cfg.host));
                        } else {
                            overlay::set_toast("Clipboard has no valid IP:PORT");
                        }
                    } else {
                        overlay::set_toast("Clipboard is empty");
                    }
                }
                MenuCommand::SaveConfig => {
                    match write_ini_and_track(&ini_path, &cfg, &mut last_ini_mtime) {
                        Ok(()) => overlay::set_toast("Saved mods\\coop.ini!"),
                        Err(e) => overlay::set_toast(format!("Save failed: {}", e)),
                    }
                }
                MenuCommand::SavePeerNow => {
                    if cfg.role == Role::Host {
                        if let Some(ref mut p) = peer {
                            match peer_store.save(&p.name, &p.host_save) {
                                Ok(path) => {
                                    p.host_save_dirty = false;
                                    p.last_host_save_flush = Instant::now();
                                    overlay::set_toast(format!("Saved '{}' on Host!", p.name));
                                    log.info(&format!("Manually saved P2 to {}", path.display()));
                                }
                                Err(e) => overlay::set_toast(format!("Save error: {}", e)),
                            }
                        } else {
                            overlay::set_toast("No Player 2 connected to save");
                        }
                    } else {
                        overlay::set_toast("Host saves your data automatically!");
                    }
                }
                MenuCommand::ToggleDebugPanel => {
                    cfg.debug_overlay = !cfg.debug_overlay;
                    let _ = write_ini_and_track(&ini_path, &cfg, &mut last_ini_mtime);
                    overlay::update_snapshot(|ui| ui.show_debug_panel = cfg.debug_overlay);
                    overlay::set_toast(format!(
                        "Network debug panel {}",
                        if cfg.debug_overlay { "ON" } else { "OFF" }
                    ));
                }
                MenuCommand::ResyncPeer => {
                    resync_peer(&mut jitter, &mut veh_jitter, &mut log);
                }
                MenuCommand::LogStatus => {
                    log.info("--- [MENU STATUS SNAPSHOT] ---");
                    log_status_snapshot(&mut log, &cfg, &detector, &peer, &jitter, &transport);
                    overlay::set_toast("Status written to logs\\coop-mod.log");
                }
                engine_cmd => {
                    if let Ok(mut sh) = SHARED.lock() {
                        sh.engine_cmds.push(engine_cmd);
                    }
                }
            }
        }

        // 3. Drain engine events & outbound cash transfers
        let mut outbound_txs: Vec<(u32, i64, String)> = Vec::new();
        if let Ok(mut sh) = SHARED.lock() {
            for ev in sh.log_events.drain(..) {
                log.info(&format!("[ENGINE] {}", ev));
            }
            outbound_txs.extend(sh.outbound_transfers.drain(..));
        }
        if let (Some(ref tr), Some(ref mut p)) = (&transport, &mut peer) {
            for (transfer_id, amount, memo) in outbound_txs {
                let pkt = Packet::CashTransfer {
                    transfer_id,
                    amount,
                    memo,
                };
                if tr.sock.send_to(&pkt.encode(), p.addr).is_ok() {
                    p.tx_packets += 1;
                    // Immediately record pending host-side credit too if Host sent P2 cash
                    if cfg.role == Role::Host {
                        p.host_save.wallet_cash = p.host_save.wallet_cash.saturating_add(amount);
                        p.host_save_dirty = true;
                    }
                }
            }
        }

        // 4. Drain incoming UDP packets
        if let Some(ref tr) = transport {
            loop {
                match tr.sock.recv_from(&mut recv_buf) {
                    Ok((n, src)) => match Packet::decode(&recv_buf[..n]) {
                        Ok(pkt) if SaveServer::is_save_packet(&pkt) => {
                            if cfg.role == Role::Host {
                                let (reply, note) = save_server.handle(
                                    &pkt,
                                    &cfg.token,
                                    match detector.detected_hash_prefix() {
                                        "pending" => "",
                                        h => h,
                                    },
                                    now,
                                );
                                if let Some(r) = reply {
                                    let _ = tr.sock.send_to(&r.encode(), src);
                                }
                                if let Some(msg) = note {
                                    log.info(&format!("{} [{}]", msg, src));
                                    if msg.starts_with("Serving") {
                                        overlay::set_toast("Sending your story save to your friend...");
                                    }
                                }
                            }
                        }
                        Ok(pkt) => handle_packet(
                            pkt,
                            src,
                            &cfg,
                            &tr.sock,
                            &detector,
                            &peer_store,
                            &mut peer,
                            &mut jitter,
                            &mut veh_jitter,
                            &mut log,
                            started,
                            elapsed_ms,
                        ),
                        Err(e) => {
                            log.debug(&format!("Ignored invalid UDP from {}: {}", src, e));
                        }
                    },
                    Err(e) if is_transient_udp_error(&e) => break,
                    Err(e) => {
                        log.warn(&format!("UDP recv_from error: {}", e));
                        break;
                    }
                }
            }

            // Join periodic Hello
            if cfg.role == Role::Join && peer.is_none() {
                if let Some(target) = tr.join_target {
                    if now.duration_since(last_hello) >= Duration::from_millis(1500) {
                        last_hello = now;
                        let hello = Packet::Hello {
                            protocol: PROTOCOL_VERSION,
                            game_hash: detector.detected_hash_prefix().to_string(),
                            token: cfg.token.clone(),
                            player_name: cfg.player_name.clone(),
                        };
                        let _ = tr.sock.send_to(&hello.encode(), target);
                    }
                }
            }
        }

        // 5. Peer timeout (10s silence) -> flush Host P2 save before clearing!
        let timed_out = peer
            .as_ref()
            .filter(|p| now.duration_since(p.last_rx) >= Duration::from_secs(10))
            .map(|p| (p.name.clone(), p.addr));
        if let Some((pname, paddr)) = timed_out {
            if cfg.role == Role::Host {
                if let Some(ref p) = peer {
                    let _ = peer_store.save(&p.name, &p.host_save);
                }
            }
            log.warn(&format!("Peer '{}' ({}) timed out (save persisted).", pname, paddr));
            overlay::set_toast(format!("{} disconnected (progress saved)", pname));
            peer = None;
            jitter.clear();
            veh_jitter.clear();
            if let Ok(mut sh) = SHARED.lock() {
                sh.peer_connected = false;
                sh.remote_player = None;
                sh.remote_vehicle = None;
                sh.remote_profile = None;
                sh.remote_outfit = None;
                sh.inbound_world = Default::default();
            }
        }

        // 6. 60 Hz bidirectional state tick + adaptive interpolation + Host P2 auto-save flush
        if now.duration_since(last_tick) >= Duration::from_millis(16) {
            last_tick = now;
            // Read-only peek on net thread so ONLY the game script thread drives `sample_for_game_frame()`!
            let sampled_remote = jitter.peek_latest();
            let sampled_veh = veh_jitter
                .peek_latest()
                .or_else(|| peer.as_ref().and_then(|p| p.last_vehicle.clone()));
            let want_outfit_hb =
                peer.is_some() && now.duration_since(last_outfit_heartbeat) >= Duration::from_secs(3);

            let want_backup = cfg.role == Role::Join
                && peer.is_some()
                && now.duration_since(last_joiner_backup) >= Duration::from_secs(JOINER_BACKUP_SECS);
            let (
                fresh_frames,
                idle_p_pkt,
                _local_clock,
                local_profile,
                outfit_to_send,
                restore_settled,
                game_live,
                mut own_backup_snapshot,
            ) = if let Ok(mut sh) = SHARED.lock() {
                    sh.peer_connected = peer.is_some();
                    sh.peer_name = peer.as_ref().map(|p| p.name.clone()).unwrap_or_default();
                    sh.remote_player = sampled_remote;
                    sh.remote_vehicle = sampled_veh;
                    sh.remote_profile = peer.as_ref().and_then(|p| p.last_profile.clone());
                    sh.remote_outfit = peer.as_ref().and_then(|p| p.last_outfit.clone());

                    // Only frames the game actually captured since last tick. The old code
                    // re-sent the last stored position every tick under a new seq/time, so
                    // the peer saw Player 2 stop and go whenever our game ran slower than
                    // this loop (usually: ~17 game fps vs ~30-60 sends/s).
                    let frames = std::mem::take(&mut sh.local_frames);
                    let idle = engine::build_local_player_packet(0, elapsed_ms as u32, &sh);
                    let outfit = if sh.local_outfit_dirty {
                        sh.local_outfit_dirty = false;
                        sh.local_outfit.clone()
                    } else if want_outfit_hb {
                        sh.local_outfit.clone()
                    } else {
                        None
                    };
                    let backup = if want_backup && sh.has_live_player && sh.restore_settled {
                        Some(own_save_snapshot(&sh))
                    } else {
                        None
                    };
                    (
                        frames,
                        idle,
                        sh.local_clock,
                        sh.local_profile.clone(),
                        outfit,
                        sh.restore_settled,
                        sh.has_live_player,
                        backup,
                    )
                } else {
                    continue;
                };

            if let (Some(ref tr), Some(ref mut p)) = (&transport, &mut peer) {
                let send_state = |p: &mut PeerConnection,
                                  ps: &PlayerState,
                                  vs: &Option<VehicleState>,
                                  seq: u32| {
                    if tr
                        .sock
                        .send_to(&Packet::PlayerState(ps.clone()).encode(), p.addr)
                        .is_ok()
                    {
                        p.tx_packets += 1;
                    }
                    if let Some(v) = vs {
                        if v.occupied || (seq % 20 == 0) {
                            if tr
                                .sock
                                .send_to(&Packet::VehicleState(v.clone()).encode(), p.addr)
                                .is_ok()
                            {
                                p.tx_packets += 1;
                            }
                        }
                    }
                };

                let mut sent_state = false;
                for f in fresh_frames {
                    state_seq = state_seq.wrapping_add(1);
                    let tick = f.capture_ms as u32;
                    let mut ps = f.player;
                    ps.seq = state_seq;
                    ps.tick_ms = tick;
                    let vs = f.vehicle.map(|mut v| {
                        v.seq = state_seq;
                        v.tick_ms = tick;
                        v
                    });
                    send_state(p, &ps, &vs, state_seq);
                    last_sent_state = Some((ps, vs));
                    sent_state = true;
                }
                if !sent_state
                    && now.duration_since(last_state_send) >= Duration::from_millis(250)
                {
                    // Keep-alive while our game is paused or loading. Resending the last
                    // snapshot unchanged (same seq/time) keeps the link up without the peer
                    // treating it as new movement.
                    match &last_sent_state {
                        Some((ps, vs)) => send_state(p, ps, vs, ps.seq),
                        None => {
                            state_seq = state_seq.wrapping_add(1);
                            let mut ps = idle_p_pkt;
                            ps.seq = state_seq;
                            send_state(p, &ps, &None, state_seq);
                        }
                    }
                    sent_state = true;
                }
                if sent_state {
                    last_state_send = now;
                }
                // A joiner's live cash/clothes only become its own once the host's saved data
                // is applied (until then the game shows the host's story save). Sending them
                // earlier made the host save ITS OWN money and outfit as the joiner's.
                let profile_ok = cfg.role == Role::Host || restore_settled;
                if let Some(o) = outfit_to_send {
                    last_outfit_heartbeat = now;
                    if profile_ok && tr.sock.send_to(&Packet::OutfitSync(o).encode(), p.addr).is_ok() {
                        p.tx_packets += 1;
                    }
                }
                if now.duration_since(last_profile_sync) >= Duration::from_secs(2) {
                    last_profile_sync = now;
                    if profile_ok
                        && tr
                            .sock
                            .send_to(&Packet::ProfileSync(local_profile).encode(), p.addr)
                            .is_ok()
                    {
                        p.tx_packets += 1;
                    }
                }
                // Send outbound world packets (VehicleClaimAck, VehicleLeaseUpdate, WorldState, etc.)
                if let Ok(mut sh) = SHARED.lock() {
                    for pkt in sh.outbound_world.drain(..) {
                        if tr.sock.send_to(&pkt.encode(), p.addr).is_ok() {
                            p.tx_packets += 1;
                        }
                    }
                }
                // Host world sync (clock, weather, wanted) is now handled by engine thread via world_sync
                // and sent through outbound_world queue above.

                // Auto-flush Host-authoritative P2 save every 3 seconds when modified
                if cfg.role == Role::Host
                    && p.host_save_dirty
                    && now.duration_since(p.last_host_save_flush) >= Duration::from_secs(3)
                {
                    if peer_store.save(&p.name, &p.host_save).is_ok() {
                        p.host_save_dirty = false;
                        p.last_host_save_flush = now;
                        p.host_save_flushed_pos = p.host_save.last_pos;
                    }
                }

                // Joiner: if the host sent no saved data for us, use our own backup of it
                // (or, with no backup either, accept that this is our first session).
                if cfg.role == Role::Join
                    && !p.restore_received
                    && !p.restore_fallback_done
                    && !restore_settled
                    && now.duration_since(p.connected_at) >= Duration::from_secs(RESTORE_FALLBACK_SECS)
                {
                    p.restore_fallback_done = true;
                    match joiner_backup.load(&p.name) {
                        Some(b) => {
                            log.info(&format!(
                                "No saved data from host '{}' after {} s - using local backup {} (wallet=${} bank=${})",
                                p.name,
                                RESTORE_FALLBACK_SECS,
                                joiner_backup.peer_file(&p.name).display(),
                                b.wallet_cash,
                                b.bank_cash
                            ));
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.pending_peer_restore = Some(b);
                                sh.pending_restore_is_backup = true;
                            }
                        }
                        None => {
                            log.info(&format!(
                                "No saved data from host '{}' and no local backup - starting fresh",
                                p.name
                            ));
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.restore_settled = true;
                            }
                        }
                    }
                }

                // Joiner: keep a local copy of what the host saves for us, in case the host
                // loses its file.
                if cfg.role == Role::Join
                    && restore_settled
                    && game_live
                    && now.duration_since(last_joiner_backup) >= Duration::from_secs(JOINER_BACKUP_SECS)
                {
                    last_joiner_backup = now;
                    if let Some(snap) = own_backup_snapshot.take() {
                        if let Err(e) = joiner_backup.save(&p.name, &snap) {
                            log.warn(&format!("Could not write local save backup: {}", e));
                        }
                    }
                }
            }
        }

        // 7. 1 Hz Ping
        if now.duration_since(last_ping) >= Duration::from_secs(1) {
            last_ping = now;
            if let (Some(ref tr), Some(ref mut p)) = (&transport, &mut peer) {
                ping_seq = ping_seq.wrapping_add(1);
                let ping = Packet::Ping {
                    seq: ping_seq,
                    sent_us: started.elapsed().as_micros() as u64,
                };
                if tr.sock.send_to(&ping.encode(), p.addr).is_ok() {
                    p.tx_packets += 1;
                }
            }
        }

        // 8. Quick hotkeys F6 / F7 / F8 (still work even with menu closed!)
        if win32::is_key_pressed_edge(win32::VK_F6, &mut f6_down) {
            if let Ok(mut sh) = SHARED.lock() {
                sh.engine_cmds.push(MenuCommand::SendCash(1000));
            }
        }
        if win32::is_key_pressed_edge(win32::VK_F7, &mut f7_down) {
            if let Ok(mut sh) = SHARED.lock() {
                let cmd = if sh.local_in_vehicle {
                    MenuCommand::SaveCurrentVehicle
                } else {
                    MenuCommand::SummonPersonalVehicle
                };
                sh.engine_cmds.push(cmd);
            }
        }
        if win32::is_key_pressed_edge(win32::VK_F8, &mut f8_down) {
            log.info("--- [F8 STATUS SNAPSHOT] ---");
            log_status_snapshot(&mut log, &cfg, &detector, &peer, &jitter, &transport);
        }

        // 9. Refresh overlay UI snapshot every 200 ms
        if now.duration_since(last_ui_sync) >= Duration::from_millis(200) {
            last_ui_sync = now;
            if let Ok(sh) = SHARED.lock() {
                // Live numbers for the network debug panel.
                let st = jitter.stats();
                net_dbg.jitter_ms = st.jitter_ms;
                net_dbg.delay_ms = st.delay_ms;
                net_dbg.peer_send_ms = st.send_interval_ms;
                net_dbg.dropped_stale = st.dropped_stale;
                net_dbg.tx_packets = peer.as_ref().map(|p| p.tx_packets).unwrap_or(0);
                net_dbg.rx_packets = peer.as_ref().map(|p| p.rx_packets).unwrap_or(0);
                net_dbg.ms_since_rx = peer
                    .as_ref()
                    .map(|p| now.duration_since(p.last_rx).as_millis() as u64);
                net_dbg.p2_rebuilds = sh.p2_rebuilds;
                // World sync stats
                net_dbg.wanted_stars = sh.world_sync_wanted;
                net_dbg.synced_vehicles = sh.world_sync_vehicles;
                net_dbg.synced_peds = sh.world_sync_peds;
                net_dbg.weather_hash = sh.world_sync_weather;
                net_dbg.p2_distance_m = match (&sh.remote_player, sh.has_live_player) {
                    (Some(rp), true) => {
                        let d = [
                            rp.pos[0] - sh.local_pos[0],
                            rp.pos[1] - sh.local_pos[1],
                            rp.pos[2] - sh.local_pos[2],
                        ];
                        Some((d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt())
                    }
                    _ => None,
                };
                let sec = now.duration_since(dbg_last_sec).as_secs_f32();
                if sec >= 1.0 {
                    dbg_last_sec = now;
                    let counts = (
                        st.interpolated,
                        st.extrapolated,
                        net_dbg.rx_packets,
                        sh.frames_run,
                        sh.p2_moves,
                    );
                    let d_int = counts.0.saturating_sub(dbg_prev_counts.0);
                    let d_ext = counts.1.saturating_sub(dbg_prev_counts.1);
                    net_dbg.ext_pct_recent = if d_int + d_ext > 0 {
                        d_ext as f32 * 100.0 / (d_int + d_ext) as f32
                    } else {
                        0.0
                    };
                    net_dbg.rx_per_sec = counts.2.saturating_sub(dbg_prev_counts.2) as f32 / sec;
                    net_dbg.game_fps = counts.3.saturating_sub(dbg_prev_counts.3) as f32 / sec;
                    net_dbg.p2_moves_per_sec =
                        counts.4.saturating_sub(dbg_prev_counts.4) as f32 / sec;
                    dbg_prev_counts = counts;
                    match peer.as_ref().and_then(|p| p.rtt_ms) {
                        Some(r) => {
                            net_dbg.ping_history.push_back(r);
                            while net_dbg.ping_history.len() > 60 {
                                net_dbg.ping_history.pop_front();
                            }
                        }
                        None if peer.is_none() => net_dbg.ping_history.clear(),
                        None => {}
                    }
                }

                let upnp_ext = transport
                    .as_ref()
                    .and_then(|t| t.upnp_mapping.as_ref())
                    .map(|u| format!("{}:{}", u.external_ip, u.external_port));
                let net_on = transport.is_some();
                let p_connected = peer.is_some();
                let p_name = peer.as_ref().map(|p| p.name.clone()).unwrap_or_default();
                let p_rtt = peer.as_ref().and_then(|p| p.rtt_ms);
                let p2_char = peer.as_ref().map(|p| p.last_char_hash).unwrap_or(0);
                let (p2_w, p2_b, p2_car) = peer
                    .as_ref()
                    .and_then(|p| p.last_profile.as_ref())
                    .map(|pr| (pr.wallet_cash, pr.bank_cash, pr.personal_vehicle_name.clone()))
                    .unwrap_or((0, 0, String::new()));
                let p2_saved = peer
                    .as_ref()
                    .map(|p| peer_store.peer_file(&p.name).exists())
                    .unwrap_or(false);

                overlay::update_snapshot(|ui| {
                    ui.engine_active = sh.frames_run > 0;
                    ui.net_active = net_on;
                    ui.role = cfg.role;
                    ui.local_player_name = cfg.player_name.clone();
                    ui.show_hud_badge = cfg.show_hud_badge;
                    ui.show_debug_panel = cfg.debug_overlay;
                    ui.net = net_dbg.clone();
                    ui.upnp_enabled = cfg.upnp;
                    ui.host_addr = cfg.host.clone();
                    ui.listen_port = cfg.listen_port;
                    ui.token = cfg.token.clone();
                    ui.upnp_external = upnp_ext;
                    ui.peer_connected = p_connected;
                    ui.peer_name = p_name;
                    ui.rtt_ms = p_rtt;
                    ui.p1_char_hash = sh.local_char_hash;
                    ui.p1_wallet = sh.local_profile.wallet_cash;
                    ui.p1_bank = sh.local_profile.bank_cash;
                    ui.p1_car_name = sh.local_profile.personal_vehicle_name.clone();
                    ui.p1_loadout_idx = sh.local_profile.weapon_loadout_idx as usize;
                    ui.p2_char_hash = p2_char;
                    ui.p2_wallet = p2_w;
                    ui.p2_bank = p2_b;
                    ui.p2_car_name = p2_car;
                    ui.p2_save_active = p2_saved;
                    ui.natives_bound = sh.natives_bound;
                });
            }
        }

        // 9b. Poll Launcher IPC commands (logs\coop-cmd.txt) & hot-reload mods\coop.ini if edited
        if now.duration_since(last_ipc_poll) >= Duration::from_millis(250) {
            last_ipc_poll = now;
            if let Ok(cmd_text) = std::fs::read_to_string(&cmd_file_path) {
                let _ = std::fs::remove_file(&cmd_file_path);
                for raw_line in cmd_text.lines() {
                    let line = raw_line.trim();
                    if line.is_empty() {
                        continue;
                    }
                    let (verb, arg) = match line.split_once(' ') {
                        Some((v, a)) => (v.trim().to_ascii_lowercase(), a.trim()),
                        None => (line.to_ascii_lowercase(), ""),
                    };
                    match verb.as_str() {
                        "reload_config" => {
                            reload_config_live(
                                &ini_path,
                                &mut last_ini_mtime,
                                &mut cfg,
                                &mut transport,
                                &mut peer,
                                &peer_store,
                                &mut jitter,
                                &mut veh_jitter,
                                &mut log,
                            );
                        }
                        "connect" => {
                            if transport.is_none() {
                                transport = start_transport(&cfg, &mut log);
                            }
                        }
                        "disconnect" => {
                            if transport.is_some() {
                                stop_transport(
                                    &mut transport,
                                    &mut peer,
                                    &peer_store,
                                    cfg.role,
                                    &mut jitter,
                                    &mut veh_jitter,
                                    &mut log,
                                );
                                overlay::set_toast("Disconnected via Launcher");
                            }
                        }
                        "toggle_menu" => {
                            overlay::toggle_menu();
                        }
                        "resync_peer" => {
                            resync_peer(&mut jitter, &mut veh_jitter, &mut log);
                        }
                        "switch_jason" => {
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.engine_cmds.push(MenuCommand::SwitchToJason);
                            }
                        }
                        "switch_lucia" => {
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.engine_cmds.push(MenuCommand::SwitchToLucia);
                            }
                        }
                        "teleport_peer" => {
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.engine_cmds.push(MenuCommand::TeleportToPeer);
                            }
                        }
                        "send_cash" => {
                            let amt = arg.parse::<i64>().unwrap_or(1000).clamp(100, 100_000);
                            if let Ok(mut sh) = SHARED.lock() {
                                sh.engine_cmds.push(MenuCommand::SendCash(amt));
                            }
                        }
                        "save_peer" => {
                            if cfg.role == Role::Host {
                                if let Some(ref mut p) = peer {
                                    if peer_store.save(&p.name, &p.host_save).is_ok() {
                                        p.host_save_dirty = false;
                                        p.last_host_save_flush = Instant::now();
                                        overlay::set_toast(format!("Saved '{}' on Host!", p.name));
                                    }
                                }
                            }
                        }
                        "set_name" if !arg.is_empty() => {
                            let clean = sanitize_player_name(arg);
                            apply_local_name_change(
                                &mut cfg,
                                clean,
                                &ini_path,
                                &mut last_ini_mtime,
                                &transport,
                                &mut peer,
                                &mut log,
                            );
                        }
                        _ => {}
                    }
                }
            }
            let cur_mtime = file_mtime(&ini_path);
            if cur_mtime.is_some() && cur_mtime != last_ini_mtime {
                reload_config_live(
                    &ini_path,
                    &mut last_ini_mtime,
                    &mut cfg,
                    &mut transport,
                    &mut peer,
                    &peer_store,
                    &mut jitter,
                    &mut veh_jitter,
                    &mut log,
                );
            }
        }

        // 9c. Publish live status telemetry for the Launcher (logs\coop-status.json)
        if now.duration_since(last_status_write) >= Duration::from_millis(500) {
            last_status_write = now;
            write_launcher_status(&status_json_path, true, &cfg, &transport, &peer, &peer_store, Some(&net_dbg));
        }

        // 10. Periodic 5s log status while connected
        if peer.is_some() && now.duration_since(last_status_log) >= Duration::from_secs(5) {
            last_status_log = now;
            log_status_snapshot(&mut log, &cfg, &detector, &peer, &jitter, &transport);
        }

        // 11. UPnP lease renewal every 45 min
        if let Some(ref mut tr) = transport {
            if let Some(ref info) = tr.upnp_mapping {
                if info.effective_lease_secs > 0
                    && now.duration_since(tr.last_upnp_renew) >= Duration::from_secs(45 * 60)
                {
                    tr.last_upnp_renew = now;
                    let _ = info.gateway.add_udp_mapping(
                        info.external_port,
                        info.gateway.local_ip,
                        cfg.listen_port,
                        info.effective_lease_secs,
                        "larp-coop",
                    );
                }
            }
        }

        std::thread::sleep(Duration::from_millis(5));
    }

    stop_transport(
        &mut transport,
        &mut peer,
        &peer_store,
        cfg.role,
        &mut jitter,
        &mut veh_jitter,
        &mut log,
    );
    write_launcher_status(&status_json_path, false, &cfg, &transport, &peer, &peer_store, None);
    overlay::stop_overlay();
    log.info("=== coop_mod.dll shutdown complete ===");
}

#[allow(clippy::too_many_arguments)]
fn handle_packet(
    pkt: Packet,
    src: SocketAddr,
    cfg: &CoopConfig,
    sock: &UdpSocket,
    detector: &GameImageDetector,
    peer_store: &HostPeerStore,
    peer: &mut Option<PeerConnection>,
    jitter: &mut RemotePlayerBuf,
    veh_jitter: &mut RemoteVehicleBuf,
    log: &mut Logger,
    started: Instant,
    elapsed_ms: u64,
) {
    match pkt {
        Packet::Hello {
            protocol,
            game_hash,
            token,
            player_name,
        } => {
            if cfg.role != Role::Host {
                return;
            }
            if protocol != PROTOCOL_VERSION {
                let rej = Packet::Welcome {
                    accepted: false,
                    game_hash: detector.detected_hash_prefix().to_string(),
                    peer_name: cfg.player_name.clone(),
                    reason: format!(
                        "protocol mismatch (host=v{}, peer=v{})",
                        PROTOCOL_VERSION, protocol
                    ),
                };
                let _ = sock.send_to(&rej.encode(), src);
                return;
            }
            if token != cfg.token {
                let rej = Packet::Welcome {
                    accepted: false,
                    game_hash: detector.detected_hash_prefix().to_string(),
                    peer_name: cfg.player_name.clone(),
                    reason: "invalid session token".to_string(),
                };
                let _ = sock.send_to(&rej.encode(), src);
                return;
            }

            let local_hash = detector.detected_hash_prefix().to_string();
            let welcome = Packet::Welcome {
                accepted: true,
                game_hash: local_hash.clone(),
                peer_name: cfg.player_name.clone(),
                reason: "ok".to_string(),
            };
            let _ = sock.send_to(&welcome.encode(), src);

            let is_new = peer.as_ref().map(|p| p.addr != src).unwrap_or(true);
            if is_new {
                jitter.clear();
                veh_jitter.clear();
                // Check Host-Authoritative Save for this joining player!
                let existing_save = peer_store.load(&player_name);
                let host_save = if let Some(saved) = existing_save {
                    log.info(&format!(
                        "HOST SAVE FOUND for '{}': wallet=${} bank=${} car='{}' -> sending PeerSaveRestore!",
                        player_name, saved.wallet_cash, saved.bank_cash, saved.personal_vehicle_name
                    ));
                    overlay::set_toast(format!(
                        "{} joined! Restored their ${} save",
                        player_name,
                        saved.wallet_cash + saved.bank_cash
                    ));
                    let _ = sock.send_to(&Packet::PeerSaveRestore(saved.clone()).encode(), src);
                    saved
                } else {
                    overlay::set_toast(format!("{} joined! (New Host save created)", player_name));
                    PeerSaveRestore::default()
                };

                log.info(&format!(
                    "PEER CONNECTED: '{}' from {} (peer_hash={}, local_hash={})",
                    player_name, src, game_hash, local_hash
                ));

                // Also force our own outfit to sync to the newly connected peer!
                if let Ok(mut sh) = SHARED.lock() {
                    sh.local_outfit_dirty = true;
                }

                *peer = Some(PeerConnection {
                    addr: src,
                    name: player_name,
                    game_hash,
                    last_rx: Instant::now(),
                    rtt_ms: None,
                    rx_packets: 1,
                    tx_packets: 1,
                    last_vehicle: None,
                    last_profile: None,
                    last_outfit: None,
                    last_char_hash: host_save.char_hash,
                    seen_transfer_ids: HashSet::new(),
                    host_save_flushed_pos: host_save.last_pos,
                    host_save,
                    host_save_dirty: false,
                    last_host_save_flush: Instant::now(),
                    connected_at: Instant::now(),
                    restore_received: false,
                    restore_fallback_done: false,
                });
            } else if let Some(ref mut p) = peer {
                p.last_rx = Instant::now();
                p.rx_packets += 1;
            }
        }
        Packet::Welcome {
            accepted,
            game_hash,
            peer_name,
            reason,
        } => {
            if cfg.role != Role::Join {
                return;
            }
            if !accepted {
                log.error(&format!("Host {} rejected: {}", src, reason));
                overlay::set_toast(format!("Rejected: {}", reason));
                return;
            }
            if peer.is_none() {
                jitter.clear();
                veh_jitter.clear();
                log.info(&format!(
                    "CONNECTED TO HOST '{}' at {} (hash={})",
                    peer_name, src, game_hash
                ));
                overlay::set_toast(format!("Connected to {}!", peer_name));
                if let Ok(mut sh) = SHARED.lock() {
                    sh.local_outfit_dirty = true;
                }
                *peer = Some(PeerConnection {
                    addr: src,
                    name: peer_name,
                    game_hash,
                    last_rx: Instant::now(),
                    rtt_ms: None,
                    rx_packets: 1,
                    tx_packets: 0,
                    last_vehicle: None,
                    last_profile: None,
                    last_outfit: None,
                    last_char_hash: 0,
                    seen_transfer_ids: HashSet::new(),
                    host_save: PeerSaveRestore::default(),
                    host_save_dirty: false,
                    last_host_save_flush: Instant::now(),
                    host_save_flushed_pos: [0.0, 0.0, 0.0],
                    connected_at: Instant::now(),
                    restore_received: false,
                    restore_fallback_done: false,
                });
            }
        }
        Packet::Ping { seq, sent_us } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    let _ = sock.send_to(&Packet::Pong { seq, sent_us }.encode(), src);
                    p.tx_packets += 1;
                }
            }
        }
        Packet::Pong { seq: _, sent_us } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    let now_us = started.elapsed().as_micros() as u64;
                    p.rtt_ms = Some(now_us.saturating_sub(sent_us) as f32 / 1000.0);
                }
            }
        }
        Packet::PlayerState(state) => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    p.last_char_hash = state.char_hash;
                    if cfg.role == Role::Host
                        && (state.pos[0].abs() > 0.1 || state.pos[1].abs() > 0.1)
                    {
                        p.host_save.char_hash = state.char_hash;
                        if state.model_key != 0 {
                            p.host_save.model_key = state.model_key;
                        }
                        p.host_save.has_last_pos = true;
                        p.host_save.last_pos = state.pos;
                        p.host_save.last_heading = state.heading;
                        if state.weapon_hash != 0 && state.weapon_hash != p.host_save.weapon_hash {
                            p.host_save.weapon_hash = state.weapon_hash;
                            p.host_save_dirty = true;
                        }
                        // Position used to be written only on disconnect; a crash lost it.
                        let d = [
                            state.pos[0] - p.host_save_flushed_pos[0],
                            state.pos[1] - p.host_save_flushed_pos[1],
                            state.pos[2] - p.host_save_flushed_pos[2],
                        ];
                        if d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > HOST_SAVE_MOVE_M * HOST_SAVE_MOVE_M {
                            p.host_save_dirty = true;
                        }
                    }
                    jitter.push(elapsed_ms, state);
                }
            }
        }
        Packet::VehicleState(v) => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    if cfg.role == Role::Host
                        && v.occupied
                        && v.model_key != 0
                        && v.model_key != p.host_save.last_vehicle_key
                    {
                        p.host_save.last_vehicle_key = v.model_key;
                        p.host_save_dirty = true;
                    }
                    veh_jitter.push(elapsed_ms, v.clone());
                    if let Ok(mut sh) = SHARED.lock() {
                        if sh.inbound_world.vehicle_states.len() >= 64 {
                            sh.inbound_world.vehicle_states.remove(0);
                        }
                        sh.inbound_world.vehicle_states.push((elapsed_ms, v.clone()));
                    }
                    p.last_vehicle = Some(v);
                }
            }
        }
        Packet::WorldState(w) => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    if cfg.role == Role::Join {
                        if let Ok(mut sh) = SHARED.lock() {
                            sh.host_clock = Some((w.hour, w.minute, w.second));
                            sh.host_clock_seq = sh.host_clock_seq.wrapping_add(1);
                            // Also push full WorldState to inbound_world for weather/wanted sync
                            sh.inbound_world.world_states.push(w);
                        }
                    }
                }
            }
        }
        Packet::ProfileSync(prof) => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    if cfg.role == Role::Host {
                        let changed = p.host_save.wallet_cash != prof.wallet_cash
                            || p.host_save.bank_cash != prof.bank_cash
                            || p.host_save.stash_cash != prof.stash_cash
                            || p.host_save.personal_vehicle_key != prof.personal_vehicle_key
                            || p.host_save.weapon_loadout_idx != prof.weapon_loadout_idx;
                        p.host_save.wallet_cash = prof.wallet_cash;
                        p.host_save.bank_cash = prof.bank_cash;
                        p.host_save.stash_cash = prof.stash_cash;
                        p.host_save.personal_vehicle_key = prof.personal_vehicle_key;
                        p.host_save.personal_vehicle_name = prof.personal_vehicle_name.clone();
                        p.host_save.weapon_loadout_idx = prof.weapon_loadout_idx;
                        p.host_save.storage_summary = prof.storage_summary.clone();
                        if changed {
                            p.host_save_dirty = true;
                        }
                    }
                    p.last_profile = Some(prof);
                }
            }
        }
        Packet::OutfitSync(outfit) => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    if cfg.role == Role::Host {
                        p.host_save.char_hash = outfit.char_hash;
                        p.host_save.model_key = outfit.model_key;
                        p.host_save.outfit_hash = outfit.outfit_hash;
                        p.host_save.worn_items = outfit.worn_items.clone();
                        p.host_save_dirty = true;
                    }
                    p.last_outfit = Some(outfit);
                }
            }
        }
        Packet::PeerSaveRestore(restore) => {
            if cfg.role == Role::Join {
                if let Some(ref mut p) = peer {
                    if p.addr == src {
                        p.last_rx = Instant::now();
                        p.rx_packets += 1;
                        log.info(&format!(
                            "Received PeerSaveRestore from Host: wallet=${} bank=${} car='{}'",
                            restore.wallet_cash, restore.bank_cash, restore.personal_vehicle_name
                        ));
                        p.restore_received = true;
                        if let Ok(mut sh) = SHARED.lock() {
                            sh.pending_peer_restore = Some(restore);
                            sh.pending_restore_is_backup = false;
                        }
                    }
                }
            }
        }
        Packet::CashTransfer {
            transfer_id,
            amount,
            memo,
        } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    let fresh = p.seen_transfer_ids.insert(transfer_id);
                    let ack = Packet::CashTransferAck {
                        transfer_id,
                        accepted: fresh && amount > 0,
                    };
                    let _ = sock.send_to(&ack.encode(), src);
                    p.tx_packets += 1;
                    if fresh && amount > 0 {
                        if let Ok(mut sh) = SHARED.lock() {
                            sh.inbound_transfers.push((transfer_id, amount, memo));
                        }
                    }
                }
            }
        }
        Packet::CashTransferAck {
            transfer_id,
            accepted,
        } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    log.info(&format!(
                        "Peer '{}' acked cash transfer #{} (accepted={})",
                        p.name, transfer_id, accepted
                    ));
                    if cfg.role == Role::Host && accepted {
                        let _ = peer_store.save(&p.name, &p.host_save);
                        p.host_save_dirty = false;
                    }
                }
            }
        }
        Packet::Disconnect { reason } => {
            let disconnected = peer
                .as_ref()
                .filter(|p| p.addr == src)
                .map(|p| p.name.clone());
            if let Some(pname) = disconnected {
                if cfg.role == Role::Host {
                    if let Some(ref p) = peer {
                        let _ = peer_store.save(&p.name, &p.host_save);
                    }
                }
                log.info(&format!("Peer '{}' disconnected ({}) — save flushed.", pname, reason));
                overlay::set_toast(format!("{} left (progress saved)", pname));
                *peer = None;
                jitter.clear();
                veh_jitter.clear();
                if let Ok(mut sh) = SHARED.lock() {
                    sh.peer_connected = false;
                    sh.remote_player = None;
                    sh.remote_vehicle = None;
                    sh.remote_profile = None;
                    sh.remote_outfit = None;
                    sh.inbound_world = Default::default();
                }
            }
        }
        Packet::NameUpdate { player_name } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    let clean = sanitize_player_name(&player_name);
                    if clean != p.name {
                        let old = p.name.clone();
                        p.name = clean.clone();
                        if cfg.role == Role::Host {
                            let _ = peer_store.save(&p.name, &p.host_save);
                            p.host_save_dirty = false;
                        }
                        if let Ok(mut sh) = SHARED.lock() {
                            sh.peer_name = clean.clone();
                        }
                        log.info(&format!("Peer '{}' renamed to '{}'", old, clean));
                        overlay::set_toast(format!("{} is now {}", old, clean));
                    }
                }
            }
        }
        // New v4 world sync packets (routed to engine thread via SharedBridge)
        Packet::VehicleClaimRequest { .. }
        | Packet::VehicleClaimAck { .. }
        | Packet::VehicleLeaseUpdate { .. }
        | Packet::VehicleRegistryBatch { .. }
        | Packet::WorldPedsBatch { .. }
        | Packet::WorldEvent { .. } => {
            if let Some(ref mut p) = peer {
                if p.addr == src {
                    p.last_rx = Instant::now();
                    p.rx_packets += 1;
                    if let Ok(mut sh) = SHARED.lock() {
                        // Decode and route to appropriate inbound queue
                        // We need to re-decode since pkt was moved - but we can match on it
                        match pkt {
                            Packet::VehicleClaimRequest {
                                client_temp_id,
                                model_key,
                                pos,
                                rot,
                                heading,
                                seat_index,
                                is_personal,
                            } => {
                                sh.inbound_world.claim_requests.push((
                                    client_temp_id, model_key, pos, rot, heading, seat_index, is_personal
                                ));
                            }
                            Packet::VehicleClaimAck {
                                client_temp_id,
                                canonical_net_id,
                                owner_is_joiner,
                                lease_epoch,
                            } => {
                                sh.inbound_world.claim_acks.push((
                                    client_temp_id, canonical_net_id, owner_is_joiner, lease_epoch
                                ));
                            }
                            Packet::VehicleLeaseUpdate {
                                net_id,
                                request_driver,
                                seat_index,
                                owner_is_joiner,
                                lease_epoch,
                            } => {
                                sh.inbound_world.lease_updates.push((
                                    net_id, request_driver, seat_index, owner_is_joiner, lease_epoch
                                ));
                            }
                            Packet::VehicleRegistryBatch { seq, tick_ms, vehicles } => {
                                let _ = tick_ms;
                                if sh.inbound_world.vehicle_batches.len() >= 12 {
                                    sh.inbound_world.vehicle_batches.remove(0);
                                }
                                sh.inbound_world.vehicle_batches.push((
                                    elapsed_ms, seq, vehicles
                                ));
                            }
                            Packet::WorldPedsBatch { seq, tick_ms, peds } => {
                                let _ = tick_ms;
                                if sh.inbound_world.ped_batches.len() >= 12 {
                                    sh.inbound_world.ped_batches.remove(0);
                                }
                                sh.inbound_world.ped_batches.push((
                                    elapsed_ms, seq, peds
                                ));
                            }
                            Packet::WorldEvent(ev) => {
                                sh.inbound_world.world_events.push(ev);
                            }
                            _ => {}
                        }
                    }
                }
            }
        }
        // Save-sync requests are answered in the receive loop; a game never receives
        // SaveInfo/SaveChunk (only the joiner's launcher does).
        Packet::SaveRequest { .. }
        | Packet::SaveInfo { .. }
        | Packet::SaveChunkRequest { .. }
        | Packet::SaveChunk { .. } => {}
    }
}

/// The joiner's current state in the host-save format, for its local backup.
fn own_save_snapshot(sh: &engine::SharedBridge) -> PeerSaveRestore {
    let outfit = sh.local_outfit.as_ref();
    let pos_ok = sh.local_pos.iter().all(|v| v.is_finite())
        && (sh.local_pos[0].abs() > 0.1 || sh.local_pos[1].abs() > 0.1);
    PeerSaveRestore {
        wallet_cash: sh.local_profile.wallet_cash,
        bank_cash: sh.local_profile.bank_cash,
        stash_cash: sh.local_profile.stash_cash,
        char_hash: sh.local_char_hash,
        model_key: sh.local_model_key,
        outfit_hash: outfit.map(|o| o.outfit_hash).unwrap_or(0),
        worn_items: outfit.map(|o| o.worn_items.clone()).unwrap_or_default(),
        personal_vehicle_key: sh.local_profile.personal_vehicle_key,
        personal_vehicle_name: sh.local_profile.personal_vehicle_name.clone(),
        weapon_loadout_idx: sh.local_profile.weapon_loadout_idx,
        storage_summary: sh.local_profile.storage_summary.clone(),
        has_last_pos: pos_ok,
        last_pos: sh.local_pos,
        last_heading: sh.local_heading,
        weapon_hash: sh.local_weapon_hash,
        last_vehicle_key: sh
            .local_vehicle
            .as_ref()
            .filter(|v| v.occupied)
            .map(|v| v.model_key)
            .unwrap_or(0),
    }
}

fn file_mtime(path: &Path) -> Option<SystemTime> {
    std::fs::metadata(path).ok().and_then(|m| m.modified().ok())
}

fn write_ini_and_track(
    ini_path: &Path,
    cfg: &CoopConfig,
    last_mtime: &mut Option<SystemTime>,
) -> Result<(), std::io::Error> {
    std::fs::write(ini_path, cfg.to_ini_string())?;
    *last_mtime = file_mtime(ini_path);
    Ok(())
}

fn build_invite_string(cfg: &CoopConfig, transport: &Option<ActiveTransport>) -> String {
    let addr = transport
        .as_ref()
        .and_then(|t| t.upnp_mapping.as_ref())
        .map(|u| format!("{}:{}", u.external_ip, u.external_port))
        .or_else(|| {
            upnp::detect_local_ipv4()
                .ok()
                .map(|ip| format!("{}:{}", ip, cfg.listen_port))
        })
        .unwrap_or_else(|| format!("127.0.0.1:{}", cfg.listen_port));
    format!("{} | {}", addr, cfg.token)
}

fn apply_local_name_change(
    cfg: &mut CoopConfig,
    new_name: String,
    ini_path: &Path,
    last_ini_mtime: &mut Option<SystemTime>,
    transport: &Option<ActiveTransport>,
    peer: &mut Option<PeerConnection>,
    log: &mut Logger,
) {
    let clean = sanitize_player_name(&new_name);
    if clean == cfg.player_name {
        return;
    }
    let old = cfg.player_name.clone();
    cfg.player_name = clean.clone();
    let _ = write_ini_and_track(ini_path, cfg, last_ini_mtime);
    if let Ok(mut sh) = SHARED.lock() {
        sh.local_player_name = clean.clone();
    }
    if let (Some(ref tr), Some(ref mut p)) = (transport, peer) {
        let pkt = Packet::NameUpdate {
            player_name: clean.clone(),
        };
        if tr.sock.send_to(&pkt.encode(), p.addr).is_ok() {
            p.tx_packets += 1;
        }
    }
    log.info(&format!("Player name changed: '{}' -> '{}'", old, clean));
    overlay::set_toast(format!("Name updated: {}", clean));
}

#[allow(clippy::too_many_arguments)]
fn reload_config_live(
    ini_path: &Path,
    last_ini_mtime: &mut Option<SystemTime>,
    cfg: &mut CoopConfig,
    transport: &mut Option<ActiveTransport>,
    peer: &mut Option<PeerConnection>,
    peer_store: &HostPeerStore,
    jitter: &mut RemotePlayerBuf,
    veh_jitter: &mut RemoteVehicleBuf,
    log: &mut Logger,
) {
    *last_ini_mtime = file_mtime(ini_path);
    let Ok(new_cfg) = CoopConfig::load_file(ini_path) else {
        return;
    };

    let name_changed = new_cfg.player_name != cfg.player_name;
    let net_changed = new_cfg.role != cfg.role
        || new_cfg.host != cfg.host
        || new_cfg.listen_port != cfg.listen_port
        || new_cfg.upnp != cfg.upnp
        || new_cfg.token != cfg.token;
    let old_role = cfg.role;

    log.set_level(new_cfg.log_level);
    cfg.show_hud_badge = new_cfg.show_hud_badge;
    cfg.debug_overlay = new_cfg.debug_overlay;
    cfg.sync_host_save = new_cfg.sync_host_save;
    cfg.auto_connect = new_cfg.auto_connect;
    cfg.log_level = new_cfg.log_level;

    if name_changed {
        cfg.player_name = new_cfg.player_name.clone();
        if let Ok(mut sh) = SHARED.lock() {
            sh.local_player_name = cfg.player_name.clone();
        }
        if !net_changed {
            if let (Some(ref tr), Some(ref mut p)) = (&*transport, &mut *peer) {
                let pkt = Packet::NameUpdate {
                    player_name: cfg.player_name.clone(),
                };
                if tr.sock.send_to(&pkt.encode(), p.addr).is_ok() {
                    p.tx_packets += 1;
                }
            }
        }
        log.info(&format!(
            "Hot-reloaded player_name -> '{}'",
            cfg.player_name
        ));
    }

    if net_changed {
        let was_active = transport.is_some();
        if was_active {
            stop_transport(transport, peer, peer_store, old_role, jitter, veh_jitter, log);
        }
        cfg.role = new_cfg.role;
        cfg.host = new_cfg.host;
        cfg.listen_port = new_cfg.listen_port;
        cfg.upnp = new_cfg.upnp;
        cfg.token = new_cfg.token;
        if let Ok(mut sh) = SHARED.lock() {
            sh.role = cfg.role;
        }
        if was_active {
            *transport = start_transport(cfg, log);
        }
        log.info(&format!(
            "Hot-reloaded network settings: role={:?} host='{}' port={} upnp={}",
            cfg.role, cfg.host, cfg.listen_port, cfg.upnp
        ));
    }

    if name_changed {
        overlay::set_toast(format!("Launcher sync: Name = {}", cfg.player_name));
    } else {
        overlay::set_toast("Settings synced live from Launcher!");
    }
}

/// Fail-safe: drop Player 2's buffered movement so the next packets start a clean timeline.
/// Fixes a P2 that is stuck, sliding or rubber-banding after a hitch or clock jump.
fn resync_peer(jitter: &mut RemotePlayerBuf, veh_jitter: &mut RemoteVehicleBuf, log: &mut Logger) {
    jitter.clear();
    veh_jitter.clear();
    if let Ok(mut sh) = SHARED.lock() {
        sh.engine_cmds.push(MenuCommand::ResyncPeer);
    }
    log.info("Resync: cleared Player 2 & world vehicle playback buffers");
    overlay::set_toast("Player 2 & synced vehicles resynced");
}

fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for ch in s.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c.is_control() => {}
            c => out.push(c),
        }
    }
    out
}

fn write_launcher_status(
    path: &Path,
    running: bool,
    cfg: &CoopConfig,
    transport: &Option<ActiveTransport>,
    peer: &Option<PeerConnection>,
    peer_store: &HostPeerStore,
    net: Option<&overlay::NetDebug>,
) {
    let pid = unsafe { win32::GetCurrentProcessId() };
    let now_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis())
        .unwrap_or(0);
    let role_s = match cfg.role {
        Role::Host => "host",
        Role::Join => "join",
    };
    let upnp_ext = transport
        .as_ref()
        .and_then(|t| t.upnp_mapping.as_ref())
        .map(|u| format!("{}:{}", u.external_ip, u.external_port))
        .unwrap_or_default();
    let invite = build_invite_string(cfg, transport);
    let peer_connected = peer.is_some();
    let peer_name = peer.as_ref().map(|p| p.name.as_str()).unwrap_or("");
    let rtt_json = peer
        .as_ref()
        .and_then(|p| p.rtt_ms)
        .map(|r| format!("{:.1}", r))
        .unwrap_or_else(|| "null".to_string());
    let p2_char = peer
        .as_ref()
        .map(|p| char_display_name(p.last_char_hash))
        .unwrap_or("None");
    let (p2_wallet, p2_bank, p2_car) = peer
        .as_ref()
        .and_then(|p| p.last_profile.as_ref())
        .map(|pr| (pr.wallet_cash, pr.bank_cash, pr.personal_vehicle_name.as_str()))
        .unwrap_or((0, 0, ""));
    let p2_saved = peer
        .as_ref()
        .map(|p| peer_store.peer_file(&p.name).exists())
        .unwrap_or(false);

    let (p1_char, p1_wallet, p1_bank, p1_car, p2_ped, p2_veh, natives_bound) =
        if let Ok(sh) = SHARED.try_lock() {
            (
                char_display_name(sh.local_char_hash),
                sh.local_profile.wallet_cash,
                sh.local_profile.bank_cash,
                sh.local_profile.personal_vehicle_name.clone(),
                sh.p2_ped_spawned,
                sh.p2_veh_spawned,
                sh.natives_bound,
            )
        } else {
            ("Loading", 0, 0, String::new(), false, false, 0)
        };
    let toast = overlay::current_toast();
    let net_json = match net.filter(|_| peer_connected) {
        Some(n) => format!(
            "{{ \"jitter_ms\": {:.1}, \"delay_ms\": {}, \"peer_send_ms\": {:.0}, \"ext_pct\": {:.1}, \"stale\": {}, \"rx_per_sec\": {:.0}, \"p2_distance_m\": {}, \"p2_moves_per_sec\": {:.0}, \"p2_rebuilds\": {} }}",
            n.jitter_ms,
            n.delay_ms,
            n.peer_send_ms,
            n.ext_pct_recent,
            n.dropped_stale,
            n.rx_per_sec,
            n.p2_distance_m
                .map(|d| format!("{:.1}", d))
                .unwrap_or_else(|| "null".to_string()),
            n.p2_moves_per_sec,
            n.p2_rebuilds
        ),
        None => "null".to_string(),
    };

    let json = format!(
        "{{\r\n\
         \x20 \"running\": {},\r\n\
         \x20 \"pid\": {},\r\n\
         \x20 \"updated_epoch_ms\": {},\r\n\
         \x20 \"protocol_version\": {},\r\n\
         \x20 \"player_name\": \"{}\",\r\n\
         \x20 \"role\": \"{}\",\r\n\
         \x20 \"net_active\": {},\r\n\
         \x20 \"upnp_enabled\": {},\r\n\
         \x20 \"show_hud_badge\": {},\r\n\
         \x20 \"listen_port\": {},\r\n\
         \x20 \"host_addr\": \"{}\",\r\n\
         \x20 \"token\": \"{}\",\r\n\
         \x20 \"upnp_external\": \"{}\",\r\n\
         \x20 \"invite_string\": \"{}\",\r\n\
         \x20 \"peer_connected\": {},\r\n\
         \x20 \"peer_name\": \"{}\",\r\n\
         \x20 \"rtt_ms\": {},\r\n\
         \x20 \"p1_char\": \"{}\",\r\n\
         \x20 \"p1_wallet\": {},\r\n\
         \x20 \"p1_bank\": {},\r\n\
         \x20 \"p1_car\": \"{}\",\r\n\
         \x20 \"p2_char\": \"{}\",\r\n\
         \x20 \"p2_wallet\": {},\r\n\
         \x20 \"p2_bank\": {},\r\n\
         \x20 \"p2_car\": \"{}\",\r\n\
         \x20 \"p2_ped_spawned\": {},\r\n\
         \x20 \"p2_veh_spawned\": {},\r\n\
         \x20 \"p2_saved_on_host\": {},\r\n\
         \x20 \"natives_bound\": {},\r\n\
         \x20 \"debug_overlay\": {},\r\n\
         \x20 \"sync_host_save\": {},\r\n\
         \x20 \"net\": {},\r\n\
         \x20 \"toast\": \"{}\"\r\n\
         }}\r\n",
        running,
        pid,
        now_ms,
        PROTOCOL_VERSION,
        json_escape(&cfg.player_name),
        role_s,
        transport.is_some(),
        cfg.upnp,
        cfg.show_hud_badge,
        cfg.listen_port,
        json_escape(&cfg.host),
        json_escape(&cfg.token),
        json_escape(&upnp_ext),
        json_escape(&invite),
        peer_connected,
        json_escape(peer_name),
        rtt_json,
        json_escape(p1_char),
        p1_wallet,
        p1_bank,
        json_escape(&p1_car),
        json_escape(p2_char),
        p2_wallet,
        p2_bank,
        json_escape(p2_car),
        p2_ped,
        p2_veh,
        p2_saved,
        natives_bound,
        cfg.debug_overlay,
        cfg.sync_host_save,
        net_json,
        json_escape(&toast),
    );

    let tmp_path = path.with_extension("json.tmp");
    if std::fs::write(&tmp_path, &json).is_ok() {
        if std::fs::rename(&tmp_path, path).is_err() {
            let _ = std::fs::write(path, &json);
            let _ = std::fs::remove_file(&tmp_path);
        }
    } else {
        let _ = std::fs::write(path, &json);
    }
}

fn log_status_snapshot(
    log: &mut Logger,
    cfg: &CoopConfig,
    detector: &GameImageDetector,
    peer: &Option<PeerConnection>,
    jitter: &RemotePlayerBuf,
    transport: &Option<ActiveTransport>,
) {
    let sh = SHARED.lock().ok();
    let (hook_s, p1_s, p1_bal, p2_spawn_s) = match &sh {
        Some(s) => (
            format!(
                "natives={} thread={} frames={}",
                s.natives_bound, s.elected_thread, s.frames_run
            ),
            if s.has_live_player {
                format!(
                    "({:.1},{:.1},{:.1}) char=0x{:08X} veh={}",
                    s.local_pos[0], s.local_pos[1], s.local_pos[2], s.local_char_hash, s.local_in_vehicle
                )
            } else {
                "loading...".to_string()
            },
            format!(
                "wallet=${} bank=${} car='{}'",
                s.local_profile.wallet_cash,
                s.local_profile.bank_cash,
                s.local_profile.personal_vehicle_name
            ),
            format!(
                "ped={} veh={} rebuilds={} moved_frames={} save_applied={}",
                s.p2_ped_spawned, s.p2_veh_spawned, s.p2_rebuilds, s.p2_moves, s.restore_settled
            ),
        ),
        None => ("busy".into(), "busy".into(), "busy".into(), "busy".into()),
    };

    let upnp_s = transport
        .as_ref()
        .and_then(|t| t.upnp_mapping.as_ref())
        .map(|u| format!("{}:{}", u.external_ip, u.external_port))
        .unwrap_or_else(|| {
            if transport.is_some() {
                format!("local:{}", cfg.listen_port)
            } else {
                "offline".to_string()
            }
        });
    let img_s = detector
        .image
        .as_ref()
        .map(|i| format!("{}@0x{:X}", i.hash_prefix, i.base))
        .unwrap_or_else(|| "pending".to_string());

    match peer {
        Some(p) => {
            let rtt = p
                .rtt_ms
                .map(|r| format!("{:.2}ms", r))
                .unwrap_or_else(|| "...".to_string());
            let st = jitter.stats();
            let blended = st.interpolated + st.extrapolated;
            let ext_pct = if blended > 0 {
                st.extrapolated as f64 * 100.0 / blended as f64
            } else {
                0.0
            };
            log.info(&format!(
                "STATUS [CONNECTED '{}' {} hash={}] rtt={} jit={:.1}ms delay={}ms peer_send={:.0}ms ext={:.1}% stale={} tx={} rx={} | P1=[{} | {}] | P2=[{} | wallet=${} bank=${}] | engine=[{} {}] | upnp=[{}]",
                p.name,
                p.addr,
                p.game_hash,
                rtt,
                st.jitter_ms,
                st.delay_ms,
                st.send_interval_ms,
                ext_pct,
                st.dropped_stale,
                p.tx_packets,
                p.rx_packets,
                p1_s,
                p1_bal,
                p2_spawn_s,
                p.host_save.wallet_cash,
                p.host_save.bank_cash,
                img_s,
                hook_s,
                upnp_s
            ));
        }
        None => {
            log.info(&format!(
                "STATUS [WAITING {:?}] P1=[{} | {}] | engine=[{} {}] | upnp=[{}]",
                cfg.role, p1_s, p1_bal, img_s, hook_s, upnp_s
            ));
        }
    }
}
