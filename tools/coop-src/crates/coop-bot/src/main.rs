use coop_proto::hash::{
    model_key, CHAR_JASON, CHAR_LUCIA, DEFAULT_P2_PED_MODEL, DEFAULT_P2_VEHICLE_MODEL,
};
use coop_proto::jitter::JitterBuffer;
use coop_proto::packet::{
    Packet, PlayerState, ProfileSync, VehicleState, FLAG_IN_VEHICLE,
    FLAG_ON_FOOT, FLAG_SIMULATED, SEAT_NONE, VEH_FLAG_ENGINE_ON,
};
use coop_proto::upnp;
use coop_proto::{
    is_transient_udp_error, DEFAULT_PORT, EXPECTED_GAME_HASH_PREFIX, PROTOCOL_VERSION,
};
use std::collections::{HashSet, VecDeque};
use std::env;
use std::net::{SocketAddr, ToSocketAddrs, UdpSocket};
use std::process;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum BotMode {
    Showcase,
    Follow,
    Orbit,
    Walk,
    Drive,
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || args.iter().any(|a| a == "-h" || a == "--help") {
        print_usage();
        return;
    }

    let code = match args[0].as_str() {
        "--test-upnp" => cmd_test_upnp(&args[1..]),
        "--ping" => cmd_ping(&args[1..]),
        "--bot" => cmd_bot(&args[1..]),
        "--serve-echo" => cmd_serve_echo(&args[1..]),
        "--fetch-host-save" => cmd_fetch_host_save(&args[1..]),
        "--serve-save" => cmd_serve_save(&args[1..]),
        other => {
            eprintln!("Unknown command: {}", other);
            print_usage();
            2
        }
    };
    if code != 0 {
        process::exit(code);
    }
}

fn print_usage() {
    println!(
        "larp coop-bot (v2 live in-world Player 2 bot & UPnP tester)\n\
         \n\
         USAGE:\n\
         \x20 coop-bot.exe --test-upnp [--port 27960]\n\
         \x20 coop-bot.exe --ping <IP:PORT> [--token coop-dev-1234] [--count 5]\n\
         \x20 coop-bot.exe --bot --target <IP:PORT> [--token coop-dev-1234]\n\
         \x20              [--mode showcase|follow|orbit|walk|drive]\n\
         \x20              [--ped <model>] [--car <model>] [--name BotP2]\n\
         \x20              [--latency <ms>] [--jitter <ms>] [--loss <pct>]\n\
         \x20 coop-bot.exe --serve-echo [--port 27960] [--token coop-dev-1234] [--upnp]\n\
         \x20 coop-bot.exe --fetch-host-save --target <IP:PORT> --data-dir <data-coop>\n\
         \x20              [--token T] [--backup-dir DIR] [--keep-backups 5] [--wait 90]\n\
         \x20 coop-bot.exe --serve-save --data-dir <data-coop> [--port 27960] [--token T]\n"
    );
}

fn get_opt(args: &[String], flag: &str) -> Option<String> {
    args.windows(2)
        .find(|w| w[0] == flag)
        .map(|w| w[1].clone())
}

fn has_flag(args: &[String], flag: &str) -> bool {
    args.iter().any(|a| a == flag)
}

fn cmd_test_upnp(args: &[String]) -> i32 {
    let port: u16 = get_opt(args, "--port")
        .and_then(|s| s.parse().ok())
        .unwrap_or(DEFAULT_PORT);

    println!("=== larp co-op UPnP IGD Diagnostic (UDP port {}) ===", port);
    match upnp::detect_local_ipv4() {
        Ok(ip) => println!("[1/4] Local LAN IPv4:  {}", ip),
        Err(e) => {
            eprintln!("[FAIL] Could not detect local LAN IPv4: {}", e);
            return 1;
        }
    }

    println!("[2/4] Searching LAN for UPnP Internet Gateway Device (2.5s timeout)...");
    let gw = match upnp::discover_gateway(Duration::from_millis(2500)) {
        Ok(g) => {
            println!("      Found gateway:   {}", g.location_url);
            println!("      Control URL:     {}", g.control_url);
            println!("      Service type:    {}", g.service_type);
            g
        }
        Err(e) => {
            eprintln!("[FAIL] {}", e);
            return 1;
        }
    };

    println!(
        "[3/4] Adding temporary UDP {} -> {}:{} port mapping...",
        port, gw.local_ip, port
    );
    match gw.add_udp_mapping(port, gw.local_ip, port, 300, "larp-coop-test") {
        Ok(l) => println!("      Mapping added! (effective lease: {}s)", l),
        Err(e) => {
            eprintln!("[FAIL] {}", e);
            return 1;
        }
    }

    println!("[4/4] Querying router External IP...");
    let ext_result = gw.get_external_ip();
    match gw.remove_udp_mapping(port) {
        Ok(()) => println!("      Cleaned up temporary test mapping on UDP {}.", port),
        Err(e) => eprintln!("      Note: cleanup DeletePortMapping returned: {}", e),
    }

    match ext_result {
        Ok(ext_ip) => {
            println!("\n=== SUCCESS ===");
            println!("Router External IP: {}", ext_ip);
            if let Some(warn) = upnp::cgnat_or_private_warning(ext_ip) {
                println!("\n[WARNING] {}", warn);
            } else {
                println!("IP looks publicly routable! Give your friend:");
                println!("  host = {}:{}", ext_ip, port);
            }
            0
        }
        Err(e) => {
            eprintln!("[FAIL] {}", e);
            1
        }
    }
}

fn cmd_ping(args: &[String]) -> i32 {
    if args.is_empty() || args[0].starts_with("--") {
        eprintln!("Usage: coop-bot.exe --ping <IP:PORT> [--token coop-dev-1234] [--count 5]");
        return 2;
    }
    let target_str = &args[0];
    let rest = &args[1..];
    let token = get_opt(rest, "--token").unwrap_or_else(|| "coop-dev-1234".to_string());
    let count: u32 = get_opt(rest, "--count")
        .and_then(|s| s.parse().ok())
        .unwrap_or(5);

    let target: SocketAddr = match target_str.to_socket_addrs().ok().and_then(|mut it| it.next()) {
        Some(a) => a,
        None => {
            eprintln!("Failed to resolve target '{}'", target_str);
            return 1;
        }
    };

    let sock = match UdpSocket::bind("0.0.0.0:0") {
        Ok(s) => s,
        Err(e) => {
            eprintln!("UDP bind failed: {}", e);
            return 1;
        }
    };
    let _ = sock.set_read_timeout(Some(Duration::from_millis(2000)));

    println!("Pinging larp co-op host {} (v{}, token='{}')...", target, PROTOCOL_VERSION, token);
    let hello = Packet::Hello {
        protocol: PROTOCOL_VERSION,
        game_hash: EXPECTED_GAME_HASH_PREFIX.to_string(),
        token,
        player_name: "PingProbe".to_string(),
    };

    let mut buf = [0u8; 2048];
    let mut connected = false;
    for attempt in 1..=3 {
        let _ = sock.send_to(&hello.encode(), target);
        match sock.recv_from(&mut buf) {
            Ok((n, _)) => {
                if let Ok(Packet::Welcome {
                    accepted,
                    game_hash,
                    peer_name,
                    reason,
                }) = Packet::decode(&buf[..n])
                {
                    if !accepted {
                        eprintln!("[REJECTED] Host '{}': {}", peer_name, reason);
                        return 1;
                    }
                    println!(
                        "[OK] Connected to host '{}' (host_game_hash={})",
                        peer_name, game_hash
                    );
                    connected = true;
                    break;
                }
            }
            Err(e) if is_transient_udp_error(&e) => println!("  attempt {}/3 timed out...", attempt),
            Err(e) => {
                eprintln!("UDP recv error: {}", e);
                return 1;
            }
        }
    }

    if !connected {
        eprintln!("\n[FAIL] No response from {}.", target);
        return 1;
    }

    let start = Instant::now();
    let mut rtts: Vec<f64> = Vec::new();
    for seq in 1..=count {
        let sent_us = start.elapsed().as_micros() as u64;
        let _ = sock.send_to(&Packet::Ping { seq, sent_us }.encode(), target);

        let deadline = Instant::now() + Duration::from_millis(1500);
        let mut got_pong = false;
        while Instant::now() < deadline {
            match sock.recv_from(&mut buf) {
                Ok((n, _)) => {
                    if let Ok(Packet::Pong {
                        seq: rseq,
                        sent_us: rsent,
                    }) = Packet::decode(&buf[..n])
                    {
                        if rseq == seq {
                            let rtt_ms = (start.elapsed().as_micros() as u64)
                                .saturating_sub(rsent) as f64
                                / 1000.0;
                            println!("  pong seq={}: rtt={:.2} ms", seq, rtt_ms);
                            rtts.push(rtt_ms);
                            got_pong = true;
                            break;
                        }
                    }
                }
                Err(e) if is_transient_udp_error(&e) => continue,
                Err(_) => break,
            }
        }
        if !got_pong {
            println!("  ping seq={}: timeout", seq);
        }
        std::thread::sleep(Duration::from_millis(250));
    }

    let _ = sock.send_to(
        &Packet::Disconnect {
            reason: "ping complete".to_string(),
        }
        .encode(),
        target,
    );

    if rtts.is_empty() {
        return 1;
    }
    let min = rtts.iter().cloned().fold(f64::INFINITY, f64::min);
    let max = rtts.iter().cloned().fold(0.0_f64, f64::max);
    let avg = rtts.iter().sum::<f64>() / rtts.len() as f64;
    println!(
        "\nSummary: {}/{} received | min={:.2} ms  avg={:.2} ms  max={:.2} ms",
        rtts.len(),
        count,
        min,
        avg,
        max
    );
    0
}

struct NetSim {
    latency_ms: u64,
    jitter_ms: u64,
    loss_pct: u32,
    rng: u64,
    queue: VecDeque<(Instant, Vec<u8>)>,
}

impl NetSim {
    fn new(latency_ms: u64, jitter_ms: u64, loss_pct: u32) -> Self {
        Self {
            latency_ms,
            jitter_ms,
            loss_pct: loss_pct.min(100),
            rng: 0x9E37_79B9_7F4A_7C15,
            queue: VecDeque::new(),
        }
    }

    fn next_u64(&mut self) -> u64 {
        let mut x = self.rng;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.rng = x;
        x
    }

    fn send(&mut self, sock: &UdpSocket, target: SocketAddr, bytes: Vec<u8>, now: Instant) -> bool {
        if self.loss_pct > 0 && (self.next_u64() % 100) < self.loss_pct as u64 {
            return false;
        }
        if self.latency_ms == 0 && self.jitter_ms == 0 {
            return sock.send_to(&bytes, target).is_ok();
        }
        let jitter = if self.jitter_ms > 0 {
            self.next_u64() % (self.jitter_ms + 1)
        } else {
            0
        };
        let release = now + Duration::from_millis(self.latency_ms + jitter);
        self.queue.push_back((release, bytes));
        true
    }

    fn flush(&mut self, sock: &UdpSocket, target: SocketAddr, now: Instant) -> u64 {
        let mut sent = 0;
        let mut i = 0;
        while i < self.queue.len() {
            if self.queue[i].0 <= now {
                if let Some((_, bytes)) = self.queue.remove(i) {
                    if sock.send_to(&bytes, target).is_ok() {
                        sent += 1;
                    }
                }
            } else {
                i += 1;
            }
        }
        sent
    }
}

fn cmd_bot(args: &[String]) -> i32 {
    let target_str =
        get_opt(args, "--target").unwrap_or_else(|| format!("127.0.0.1:{}", DEFAULT_PORT));
    let token = get_opt(args, "--token").unwrap_or_else(|| "coop-dev-1234".to_string());
    let name = get_opt(args, "--name").unwrap_or_else(|| "BotP2".to_string());
    let ped_name = get_opt(args, "--ped").unwrap_or_else(|| DEFAULT_P2_PED_MODEL.to_string());
    let car_name = get_opt(args, "--car").unwrap_or_else(|| DEFAULT_P2_VEHICLE_MODEL.to_string());
    let char_hash: u32 = match get_opt(args, "--char").as_deref() {
        Some("jason") | Some("Jason") => CHAR_JASON,
        Some("lucia") | Some("Lucia") => CHAR_LUCIA,
        _ => 0,
    };
    let ped_key = model_key(&ped_name);
    let car_key = model_key(&car_name);

    let mode = match get_opt(args, "--mode").as_deref() {
        Some("showcase") => BotMode::Showcase,
        Some("orbit") => BotMode::Orbit,
        Some("walk") => BotMode::Walk,
        Some("drive") => BotMode::Drive,
        _ => BotMode::Follow,
    };
    let latency_ms: u64 = get_opt(args, "--latency")
        .and_then(|s| s.parse().ok())
        .unwrap_or(0);
    let jitter_ms: u64 = get_opt(args, "--jitter")
        .and_then(|s| s.parse().ok())
        .unwrap_or(0);
    let loss_pct: u32 = get_opt(args, "--loss")
        .and_then(|s| s.parse().ok())
        .unwrap_or(0);

    let target: SocketAddr = match target_str.to_socket_addrs().ok().and_then(|mut it| it.next()) {
        Some(a) => a,
        None => {
            eprintln!("Failed to resolve target '{}'", target_str);
            return 1;
        }
    };

    let sock = match UdpSocket::bind("0.0.0.0:0") {
        Ok(s) => s,
        Err(e) => {
            eprintln!("UDP bind failed: {}", e);
            return 1;
        }
    };
    let _ = sock.set_nonblocking(true);

    println!("=== larp Live In-World Player 2 Bot (v2) ===");
    println!(
        "Target: {} | name='{}' | mode={:?} | ped='{}' | car='{}'",
        target, name, mode, ped_name, car_name
    );
    println!("Bot has its own independent wallet ($15,000 cash / $120,000 bank), car, & storage!");
    println!("Press F6 in-game to send $1,000 to BotP2 | F7 to save/summon YOUR personal car | F8 for status.\n");

    let mut bot_profile = ProfileSync {
        wallet_cash: 15_000,
        bank_cash: 120_000,
        stash_cash: 5_000,
        personal_vehicle_key: car_key,
        personal_vehicle_name: car_name.clone(),
        weapon_loadout_idx: 0,
        storage_items_count: 4,
        storage_summary: "Basic Weapon Loadout, Personal Trunk Stash, Gold Watch, Medkit".to_string(),
    };

    let mut sim = NetSim::new(latency_ms, jitter_ms, loss_pct);
    let mut jitter_buf = JitterBuffer::new(100);
    let started = Instant::now();
    let mut last_hello = started
        .checked_sub(Duration::from_secs(5))
        .unwrap_or(started);
    let mut last_tick = started;
    let mut last_ping = started;
    let mut last_prof = started;
    let mut last_print = started;

    let mut connected = false;
    let mut host_name = String::new();
    let mut host_hash = String::new();
    let mut host_profile: Option<ProfileSync> = None;
    let mut last_rx = started;
    let mut rtt_ms: Option<f32> = None;
    let mut tx_total: u64 = 0;
    let mut rx_total: u64 = 0;
    let mut state_seq: u32 = 0;
    let mut ping_seq: u32 = 0;
    let mut seen_transfers: HashSet<u32> = HashSet::new();

    // Live world anchor locked to Player 1's REAL GTA VI position once in-world!
    let mut anchor_pos: Option<[f32; 3]> = None;
    let mut anchor_heading: f32 = 0.0;
    let mut host_live_pos: Option<[f32; 3]> = None;
    let mut host_live_heading: f32 = 0.0;
    let mut bot_follow_pos: Option<[f32; 3]> = None;
    let mut last_bot_pos = [0.0f32; 3];
    let mut last_phase_label = "waiting for you to load into Vice City...";
    let mut buf = [0u8; 2048];

    loop {
        let now = Instant::now();
        let elapsed_ms = started.elapsed().as_millis() as u64;

        tx_total += sim.flush(&sock, target, now);

        loop {
            match sock.recv_from(&mut buf) {
                Ok((n, _src)) => match Packet::decode(&buf[..n]) {
                    Ok(Packet::Welcome {
                        accepted,
                        game_hash,
                        peer_name,
                        reason,
                    }) => {
                        if !accepted {
                            eprintln!("[REJECTED] Host '{}': {}", peer_name, reason);
                            return 1;
                        }
                        if !connected {
                            connected = true;
                            host_name = peer_name;
                            host_hash = game_hash;
                            last_rx = now;
                            jitter_buf.clear();
                            println!(
                                "[CONNECTED] Handshake accepted by '{}' (host_game_hash={})",
                                host_name, host_hash
                            );
                        }
                    }
                    Ok(Packet::Ping { seq, sent_us }) => {
                        last_rx = now;
                        rx_total += 1;
                        let _ = sock.send_to(&Packet::Pong { seq, sent_us }.encode(), target);
                    }
                    Ok(Packet::Pong { seq: _, sent_us }) => {
                        last_rx = now;
                        rx_total += 1;
                        let now_us = started.elapsed().as_micros() as u64;
                        rtt_ms = Some(now_us.saturating_sub(sent_us) as f32 / 1000.0);
                    }
                    Ok(Packet::PlayerState(st)) => {
                        last_rx = now;
                        rx_total += 1;
                        let is_real = (st.flags & FLAG_SIMULATED) == 0
                            && (st.pos[0].abs() > 0.1 || st.pos[1].abs() > 0.1 || st.pos[2].abs() > 0.1);
                        if is_real {
                            host_live_pos = Some(st.pos);
                            host_live_heading = st.heading;
                            let reanchor = match anchor_pos {
                                None => true,
                                Some(a) => dist3(a, st.pos) > 45.0,
                            };
                            if reanchor {
                                anchor_pos = Some(st.pos);
                                anchor_heading = st.heading;
                                println!(
                                    "[ANCHOR] Locked onto your live Vice City coords ({:.1}, {:.1}, {:.1})! Spawning {} + '{}' right beside you...",
                                    st.pos[0], st.pos[1], st.pos[2], name, car_name
                                );
                            }
                        }
                        jitter_buf.push(elapsed_ms, st);
                    }
                    Ok(Packet::ProfileSync(pr)) => {
                        last_rx = now;
                        rx_total += 1;
                        host_profile = Some(pr);
                    }
                    Ok(Packet::PeerSaveRestore(saved)) => {
                        last_rx = now;
                        rx_total += 1;
                        bot_profile.wallet_cash = saved.wallet_cash;
                        bot_profile.bank_cash = saved.bank_cash;
                        bot_profile.stash_cash = saved.stash_cash;
                        if !saved.personal_vehicle_name.is_empty() {
                            bot_profile.personal_vehicle_name = saved.personal_vehicle_name.clone();
                        }
                        println!(
                            "[HOST SAVE RESTORED] wallet=${} bank=${} stash=${} car='{}'",
                            bot_profile.wallet_cash,
                            bot_profile.bank_cash,
                            bot_profile.stash_cash,
                            bot_profile.personal_vehicle_name
                        );
                    }
                    Ok(Packet::CashTransfer {
                        transfer_id,
                        amount,
                        memo,
                    }) => {
                        last_rx = now;
                        rx_total += 1;
                        let fresh = seen_transfers.insert(transfer_id);
                        let _ = sock.send_to(
                            &Packet::CashTransferAck {
                                transfer_id,
                                accepted: fresh && amount > 0,
                            }
                            .encode(),
                            target,
                        );
                        if fresh && amount > 0 {
                            bot_profile.wallet_cash = bot_profile.wallet_cash.saturating_add(amount);
                            println!(
                                "[CASH] Received +${} ({}, tx#{})! BotP2 wallet is now ${} (bank=${})",
                                amount, memo, transfer_id, bot_profile.wallet_cash, bot_profile.bank_cash
                            );
                        }
                    }
                    Ok(Packet::Disconnect { reason }) => {
                        println!("[DISCONNECTED] Host closed ({}). Reconnecting...", reason);
                        connected = false;
                        anchor_pos = None;
                        rtt_ms = None;
                    }
                    Ok(Packet::NameUpdate { player_name }) => {
                        last_rx = now;
                        rx_total += 1;
                        println!("[RENAME] Host '{}' is now '{}'", host_name, player_name);
                        host_name = player_name;
                    }
                    Ok(Packet::WorldState(ws)) => {
                        last_rx = now;
                        rx_total += 1;
                        println!(
                            "[WORLD STATE] Time: {:02}:{:02}:{:02} Weather: 0x{:08X}->0x{:08X} ({:.0}%) Wanted: {} stars",
                            ws.hour, ws.minute, ws.second, ws.weather_hash, ws.weather_next_hash, ws.weather_blend * 100.0, ws.wanted_stars
                        );
                    }
                    Ok(Packet::VehicleClaimAck {
                        client_temp_id,
                        canonical_net_id,
                        owner_is_joiner,
                        lease_epoch,
                    }) => {
                        last_rx = now;
                        rx_total += 1;
                        println!(
                            "[VEHICLE CLAIM ACK] temp=0x{:08X} -> net_id={} lease={} epoch={}",
                            client_temp_id, canonical_net_id, owner_is_joiner, lease_epoch
                        );
                    }
                    Ok(Packet::VehicleLeaseUpdate {
                        net_id,
                        request_driver,
                        seat_index,
                        owner_is_joiner,
                        lease_epoch,
                    }) => {
                        last_rx = now;
                        rx_total += 1;
                        println!(
                            "[VEHICLE LEASE UPDATE] net_id={} req_driver={} seat={} owner_joiner={} epoch={}",
                            net_id, request_driver, seat_index, owner_is_joiner, lease_epoch
                        );
                    }
                    Ok(Packet::VehicleRegistryBatch { seq, tick_ms, vehicles }) => {
                        last_rx = now;
                        rx_total += 1;
                        println!(
                            "[VEHICLE BATCH] seq={} tick={} count={}",
                            seq, tick_ms, vehicles.len()
                        );
                        for v in &vehicles {
                            println!(
                                "  net_id={} model=0x{:016X} pos=({:.1},{:.1},{:.1}) occupied={} owner_joiner={} health={}",
                                v.net_id, v.model_key, v.pos[0], v.pos[1], v.pos[2], v.occupied, v.owner_is_joiner, v.health
                            );
                        }
                    }
                    Ok(Packet::WorldPedsBatch { seq, tick_ms, peds }) => {
                        last_rx = now;
                        rx_total += 1;
                        println!(
                            "[PED BATCH] seq={} tick={} count={}",
                            seq, tick_ms, peds.len()
                        );
                        for p in &peds {
                            println!(
                                "  net_id={} model=0x{:016X} pos=({:.1},{:.1},{:.1}) health={} weapon=0x{:08X} flags={:02X}",
                                p.net_id, p.model_key, p.pos[0], p.pos[1], p.pos[2], p.health, p.weapon_hash, p.ped_flags
                            );
                        }
                    }
                    Ok(Packet::WorldEvent(ev)) => {
                        last_rx = now;
                        rx_total += 1;
                        match ev {
                            coop_proto::packet::WorldEvent::CrimeReport { wanted_stars, pos } => {
                                println!(
                                    "[WORLD EVENT] CrimeReport: {} stars at ({:.1},{:.1},{:.1})",
                                    wanted_stars, pos[0], pos[1], pos[2]
                                );
                            }
                            coop_proto::packet::WorldEvent::EntityDamage { is_vehicle, net_id, new_health, fatal } => {
                                println!(
                                    "[WORLD EVENT] EntityDamage: {} net_id={} health={} fatal={}",
                                    if is_vehicle { "vehicle" } else { "ped" }, net_id, new_health, fatal
                                );
                            }
                        }
                    }
                    _ => {}
                },
                Err(e) if is_transient_udp_error(&e) => break,
                Err(_) => break,
            }
        }

        if !connected {
            if now.duration_since(last_hello) >= Duration::from_millis(1500) {
                last_hello = now;
                let hello = Packet::Hello {
                    protocol: PROTOCOL_VERSION,
                    game_hash: EXPECTED_GAME_HASH_PREFIX.to_string(),
                    token: token.clone(),
                    player_name: name.clone(),
                };
                let _ = sock.send_to(&hello.encode(), target);
            }
        } else {
            if now.duration_since(last_rx) >= Duration::from_secs(8) {
                println!("[TIMEOUT] Lost connection to '{}'. Retrying...", host_name);
                connected = false;
                anchor_pos = None;
                rtt_ms = None;
            }

            // 30 Hz live motion relative to Player 1's actual Vice City street coords!
            if now.duration_since(last_tick) >= Duration::from_millis(33) {
                last_tick = now;
                if let Some(anchor) = anchor_pos {
                    state_seq = state_seq.wrapping_add(1);
                    let t = elapsed_ms as f32 * 0.001;
                    let (mut pstate, vstate, phase_lbl) = synthesize_anchored_state(
                        mode,
                        state_seq,
                        elapsed_ms as u32,
                        t,
                        anchor,
                        anchor_heading,
                        host_live_pos.unwrap_or(anchor),
                        host_live_heading,
                        &mut bot_follow_pos,
                        ped_key,
                        car_key,
                    );
                    pstate.char_hash = char_hash;
                    last_bot_pos = pstate.pos;
                    last_phase_label = phase_lbl;

                    if sim.send(&sock, target, Packet::PlayerState(pstate).encode(), now)
                        && latency_ms == 0
                        && jitter_ms == 0
                    {
                        tx_total += 1;
                    }
                    if let Some(vs) = vstate {
                        if sim.send(&sock, target, Packet::VehicleState(vs).encode(), now)
                            && latency_ms == 0
                            && jitter_ms == 0
                        {
                            tx_total += 1;
                        }
                    }
                }
            }

            // 0.5 Hz ProfileSync (BotP2 wallet, personal car, & storage)
            if now.duration_since(last_prof) >= Duration::from_secs(2) {
                last_prof = now;
                let _ = sock.send_to(&Packet::ProfileSync(bot_profile.clone()).encode(), target);
            }

            // 1 Hz RTT ping
            if now.duration_since(last_ping) >= Duration::from_secs(1) {
                last_ping = now;
                ping_seq = ping_seq.wrapping_add(1);
                let _ = sock.send_to(
                    &Packet::Ping {
                        seq: ping_seq,
                        sent_us: started.elapsed().as_micros() as u64,
                    }
                    .encode(),
                    target,
                );
            }

            // 1 Hz telemetry console output
            if now.duration_since(last_print) >= Duration::from_secs(1) {
                last_print = now;
                let rtt_s = rtt_ms
                    .map(|r| format!("{:.2}ms", r))
                    .unwrap_or_else(|| "...".to_string());
                let p1_pos = host_live_pos
                    .map(|p| format!("({:.1},{:.1},{:.1})", p[0], p[1], p[2]))
                    .unwrap_or_else(|| "(loading)".to_string());
                let p1_cash = host_profile
                    .as_ref()
                    .map(|pr| format!("${}", pr.wallet_cash))
                    .unwrap_or_else(|| "...".to_string());
                println!(
                    "[LIVE '{}' {}] rtt={} tx={} rx={} | P1={} wallet={} | BotP2=({:.1},{:.1},{:.1}) wallet=${} car='{}' | {}",
                    host_name,
                    host_hash,
                    rtt_s,
                    tx_total,
                    rx_total,
                    p1_pos,
                    p1_cash,
                    last_bot_pos[0],
                    last_bot_pos[1],
                    last_bot_pos[2],
                    bot_profile.wallet_cash,
                    bot_profile.personal_vehicle_name,
                    last_phase_label
                );
            }
        }

        std::thread::sleep(Duration::from_millis(5));
    }
}

#[allow(clippy::too_many_arguments)]
fn synthesize_anchored_state(
    mode: BotMode,
    seq: u32,
    tick_ms: u32,
    t: f32,
    anchor: [f32; 3],
    anchor_heading: f32,
    host_live_pos: [f32; 3],
    host_live_heading: f32,
    follow_pos: &mut Option<[f32; 3]>,
    ped_key: u64,
    car_key: u64,
) -> (PlayerState, Option<VehicleState>, &'static str) {
    // Parked spot for BotP2's own personal vehicle: 9m to the right/front of anchor
    let fwd_x = -anchor_heading.sin();
    let fwd_y = anchor_heading.cos();
    let right_x = anchor_heading.cos();
    let right_y = anchor_heading.sin();
    let car_home = [
        anchor[0] + right_x * 7.5 + fwd_x * 4.5,
        anchor[1] + right_y * 7.5 + fwd_y * 4.5,
        anchor[2] + 0.35,
    ];

    match mode {
        BotMode::Showcase => {
            // Smooth continuous cycle with ZERO position teleports:
            //  0..12s: Walk smoothly back and forth near you, ending beside car door
            // 12..18s: Walk smoothly straight to the parked car's driver door
            // 18..32s: Get in & drive smoothly out and back along a continuous figure-O anchored at car_home
            // 32..38s: Step out beside car_home and pause calmly
            let door_pos = [
                car_home[0] - right_x * 1.8,
                car_home[1] - right_y * 1.8,
                anchor[2],
            ];
            let front_pos = [
                anchor[0] + fwd_x * 4.0,
                anchor[1] + fwd_y * 4.0,
                anchor[2],
            ];
            let cycle = t % 38.0;
            if cycle < 12.0 {
                let u = cycle / 12.0; // 0 -> 1 smooth walk from door_pos -> front_pos -> front_pos+3m -> front_pos
                let s = (u * std::f32::consts::TAU).sin();
                let ds = (u * std::f32::consts::TAU).cos() * (std::f32::consts::TAU / 12.0);
                let pos = [
                    front_pos[0] + right_x * (s * 2.5),
                    front_pos[1] + right_y * (s * 2.5),
                    anchor[2],
                ];
                let vel = [right_x * (ds * 2.5), right_y * (ds * 2.5), 0.0];
                let p = PlayerState {
                    seq,
                    tick_ms,
                    pos,
                    vel,
                    heading: gta_heading_from_vel(vel),
                    speed: (vel[0] * vel[0] + vel[1] * vel[1]).sqrt(),
                    flags: FLAG_ON_FOOT,
                    weapon_hash: 0,
                    model_key: ped_key,
                    char_hash: 0,
                    health: 200,
                    max_health: 200,
                    ..PlayerState::default()
                };
                let v = VehicleState {
                    seq,
                    tick_ms,
                    net_id: 2,
                    owner_is_joiner: true,
                    lease_epoch: 1,
                    model_key: car_key,
                    pos: car_home,
                    vel: [0.0, 0.0, 0.0],
                    rot: [0.0, 0.0, anchor_heading],
                    heading: anchor_heading,
                    speed: 0.0,
                    steer: 0.0,
                    seat_index: SEAT_NONE,
                    occupied: false,
                    veh_flags: VEH_FLAG_ENGINE_ON,
                    health: 1000,
                    ..VehicleState::default()
                };
                (p, Some(v), "walking on foot (car parked nearby)")
            } else if cycle < 18.0 {
                let u = (cycle - 12.0) / 6.0;
                let pos = [
                    front_pos[0] + (door_pos[0] - front_pos[0]) * u,
                    front_pos[1] + (door_pos[1] - front_pos[1]) * u,
                    anchor[2],
                ];
                let vel = [
                    (door_pos[0] - front_pos[0]) / 6.0,
                    (door_pos[1] - front_pos[1]) / 6.0,
                    0.0,
                ];
                let p = PlayerState {
                    seq,
                    tick_ms,
                    pos,
                    vel,
                    heading: gta_heading_from_vel(vel),
                    speed: (vel[0] * vel[0] + vel[1] * vel[1]).sqrt(),
                    flags: FLAG_ON_FOOT,
                    weapon_hash: 0,
                    model_key: ped_key,
                    char_hash: 0,
                    health: 200,
                    max_health: 200,
                    ..PlayerState::default()
                };
                let v = VehicleState {
                    seq,
                    tick_ms,
                    net_id: 2,
                    owner_is_joiner: true,
                    lease_epoch: 1,
                    model_key: car_key,
                    pos: car_home,
                    vel: [0.0, 0.0, 0.0],
                    rot: [0.0, 0.0, anchor_heading],
                    heading: anchor_heading,
                    speed: 0.0,
                    steer: 0.0,
                    seat_index: SEAT_NONE,
                    occupied: false,
                    veh_flags: VEH_FLAG_ENGINE_ON,
                    health: 1000,
                    ..VehicleState::default()
                };
                (p, Some(v), "walking over to personal car")
            } else if cycle < 32.0 {
                // Continuous closed loop starting and ending smoothly at car_home!
                let u = (cycle - 18.0) / 14.0;
                let a = u * std::f32::consts::TAU;
                let da = std::f32::consts::TAU / 14.0;
                let r = 8.0f32;
                // Circle tangent to car_home at a = 0 and a = TAU -> zero jump on start & stop!
                let cx = car_home[0] - right_x * r;
                let cy = car_home[1] - right_y * r;
                let cos_a = a.cos();
                let sin_a = a.sin();
                let pos = [
                    cx + right_x * (r * cos_a) + fwd_x * (r * sin_a),
                    cy + right_y * (r * cos_a) + fwd_y * (r * sin_a),
                    car_home[2],
                ];
                let vel = [
                    (-right_x * sin_a + fwd_x * cos_a) * (r * da),
                    (-right_y * sin_a + fwd_y * cos_a) * (r * da),
                    0.0,
                ];
                let speed = (vel[0] * vel[0] + vel[1] * vel[1]).sqrt();
                let heading = gta_heading_from_vel(vel);
                let p = PlayerState {
                    seq,
                    tick_ms,
                    pos,
                    vel,
                    heading,
                    speed,
                    flags: FLAG_IN_VEHICLE,
                    weapon_hash: 0,
                    model_key: ped_key,
                    char_hash: 0,
                    health: 200,
                    max_health: 200,
                    veh_net_id: 2,
                    seat_index: -1,
                    ..PlayerState::default()
                };
                let v = VehicleState {
                    seq,
                    tick_ms,
                    net_id: 2,
                    owner_is_joiner: true,
                    lease_epoch: 1,
                    model_key: car_key,
                    pos,
                    vel,
                    rot: [0.0, 0.0, heading],
                    ang_vel: [0.0, 0.0, da],
                    heading,
                    speed,
                    steer: 0.30,
                    seat_index: -1,
                    occupied: true,
                    veh_flags: VEH_FLAG_ENGINE_ON,
                    health: 1000,
                };
                (p, Some(v), "driving personal car loop")
            } else {
                // Smoothly walk from door_pos back to front_pos so next cycle starts with zero jump!
                let u = (cycle - 32.0) / 6.0;
                let pos = [
                    door_pos[0] + (front_pos[0] - door_pos[0]) * u,
                    door_pos[1] + (front_pos[1] - door_pos[1]) * u,
                    anchor[2],
                ];
                let vel = [
                    (front_pos[0] - door_pos[0]) / 6.0,
                    (front_pos[1] - door_pos[1]) / 6.0,
                    0.0,
                ];
                let p = PlayerState {
                    seq,
                    tick_ms,
                    pos,
                    vel,
                    heading: gta_heading_from_vel(vel),
                    speed: (vel[0] * vel[0] + vel[1] * vel[1]).sqrt(),
                    flags: FLAG_ON_FOOT,
                    weapon_hash: 0,
                    model_key: ped_key,
                    char_hash: 0,
                    health: 200,
                    max_health: 200,
                    ..PlayerState::default()
                };
                let v = VehicleState {
                    seq,
                    tick_ms,
                    net_id: 2,
                    owner_is_joiner: true,
                    lease_epoch: 1,
                    model_key: car_key,
                    pos: car_home,
                    vel: [0.0, 0.0, 0.0],
                    rot: [0.0, 0.0, anchor_heading],
                    heading: anchor_heading,
                    speed: 0.0,
                    steer: 0.0,
                    seat_index: SEAT_NONE,
                    occupied: false,
                    veh_flags: VEH_FLAG_ENGINE_ON,
                    health: 1000,
                    ..VehicleState::default()
                };
                (p, Some(v), "parked & walking back to you")
            }
        }
        BotMode::Follow => {
            // Follows 3.5m behind your live position wherever you walk/run!
            let behind = [
                host_live_pos[0] + host_live_heading.sin() * 3.5,
                host_live_pos[1] - host_live_heading.cos() * 3.5,
                host_live_pos[2],
            ];
            let cur = follow_pos.get_or_insert(behind);
            let dx = behind[0] - cur[0];
            let dy = behind[1] - cur[1];
            let dz = behind[2] - cur[2];
            let d = (dx * dx + dy * dy + dz * dz).sqrt();
            let mut vel = [0.0f32; 3];
            let mut heading = host_live_heading;
            if d > 25.0 {
                *cur = behind;
            } else if d > 0.4 {
                let move_speed: f32 = if d > 6.0 { 5.8 } else if d > 2.5 { 3.5 } else { 1.8 };
                let step = (move_speed * 0.033_f32).min(d);
                cur[0] += (dx / d) * step;
                cur[1] += (dy / d) * step;
                cur[2] += (dz / d) * step;
                vel = [(dx / d) * move_speed, (dy / d) * move_speed, 0.0];
                heading = gta_heading_from_vel(vel);
            }
            let speed = (vel[0] * vel[0] + vel[1] * vel[1]).sqrt();
            let p = PlayerState {
                seq,
                tick_ms,
                pos: *cur,
                vel,
                heading,
                speed,
                flags: FLAG_ON_FOOT,
                weapon_hash: 0,
                model_key: ped_key,
                char_hash: 0,
                health: 200,
                max_health: 200,
                ..PlayerState::default()
            };
            let v = VehicleState {
                seq,
                tick_ms,
                net_id: 2,
                owner_is_joiner: true,
                lease_epoch: 1,
                model_key: car_key,
                pos: car_home,
                vel: [0.0, 0.0, 0.0],
                rot: [0.0, 0.0, anchor_heading],
                heading: anchor_heading,
                speed: 0.0,
                steer: 0.0,
                seat_index: SEAT_NONE,
                occupied: false,
                veh_flags: VEH_FLAG_ENGINE_ON,
                health: 1000,
                ..VehicleState::default()
            };
            (p, Some(v), "following behind you (car parked)")
        }
        BotMode::Orbit => {
            let r = 5.0f32;
            let omega = 0.65f32;
            let a = t * omega;
            let pos = [anchor[0] + r * a.cos(), anchor[1] + r * a.sin(), anchor[2]];
            let vel = [-r * omega * a.sin(), r * omega * a.cos(), 0.0];
            let p = PlayerState {
                seq,
                tick_ms,
                pos,
                vel,
                heading: gta_heading_from_vel(vel),
                speed: (vel[0] * vel[0] + vel[1] * vel[1]).sqrt(),
                flags: FLAG_ON_FOOT,
                weapon_hash: 0,
                model_key: ped_key,
                char_hash: 0,
                health: 200,
                max_health: 200,
                ..PlayerState::default()
            };
            let v = VehicleState {
                seq,
                tick_ms,
                net_id: 2,
                owner_is_joiner: true,
                lease_epoch: 1,
                model_key: car_key,
                pos: car_home,
                vel: [0.0, 0.0, 0.0],
                rot: [0.0, 0.0, anchor_heading],
                heading: anchor_heading,
                speed: 0.0,
                steer: 0.0,
                seat_index: SEAT_NONE,
                occupied: false,
                veh_flags: VEH_FLAG_ENGINE_ON,
                health: 1000,
                ..VehicleState::default()
            };
            (p, Some(v), "orbiting on foot (car parked)")
        }
        BotMode::Walk => {
            let phase = (t * 0.45).sin();
            let dphase = 0.45 * (t * 0.45).cos();
            let offset = phase * 7.0;
            let pos = [
                anchor[0] + fwd_x * 4.0 + right_x * offset,
                anchor[1] + fwd_y * 4.0 + right_y * offset,
                anchor[2],
            ];
            let vel = [right_x * dphase * 7.0, right_y * dphase * 7.0, 0.0];
            let p = PlayerState {
                seq,
                tick_ms,
                pos,
                vel,
                heading: gta_heading_from_vel(vel),
                speed: (vel[0] * vel[0] + vel[1] * vel[1]).sqrt(),
                flags: FLAG_ON_FOOT,
                weapon_hash: 0,
                model_key: ped_key,
                char_hash: 0,
                health: 200,
                max_health: 200,
                ..PlayerState::default()
            };
            let v = VehicleState {
                seq,
                tick_ms,
                net_id: 2,
                owner_is_joiner: true,
                lease_epoch: 1,
                model_key: car_key,
                pos: car_home,
                vel: [0.0, 0.0, 0.0],
                rot: [0.0, 0.0, anchor_heading],
                heading: anchor_heading,
                speed: 0.0,
                steer: 0.0,
                seat_index: SEAT_NONE,
                occupied: false,
                veh_flags: VEH_FLAG_ENGINE_ON,
                health: 1000,
                ..VehicleState::default()
            };
            (p, Some(v), "walking sidewalk (car parked)")
        }
        BotMode::Drive => {
            let r = 15.0f32;
            let omega = 0.72f32;
            let a = t * omega;
            let pos = [
                anchor[0] + r * a.cos(),
                anchor[1] + r * a.sin(),
                anchor[2] + 0.35,
            ];
            let vel = [-r * omega * a.sin(), r * omega * a.cos(), 0.0];
            let speed = (vel[0] * vel[0] + vel[1] * vel[1]).sqrt();
            let heading = gta_heading_from_vel(vel);
            let p = PlayerState {
                seq,
                tick_ms,
                pos,
                vel,
                heading,
                speed,
                flags: FLAG_IN_VEHICLE,
                weapon_hash: 0,
                model_key: ped_key,
                char_hash: 0,
                health: 200,
                max_health: 200,
                veh_net_id: 2,
                seat_index: -1,
                ..PlayerState::default()
            };
            let v = VehicleState {
                seq,
                tick_ms,
                net_id: 2,
                owner_is_joiner: true,
                lease_epoch: 1,
                model_key: car_key,
                pos,
                vel,
                rot: [0.0, 0.0, heading],
                ang_vel: [0.0, 0.0, omega],
                heading,
                speed,
                steer: 0.35,
                seat_index: -1,
                occupied: true,
                veh_flags: VEH_FLAG_ENGINE_ON,
                health: 1000,
            };
            (p, Some(v), "driving personal car")
        }
    }
}

/// RAGE heading convention: 0 = +Y (North), PI/2 = -X (West) -> atan2(-vx, vy)
fn gta_heading_from_vel(vel: [f32; 3]) -> f32 {
    (-vel[0]).atan2(vel[1]).rem_euclid(std::f32::consts::TAU)
}

fn dist3(a: [f32; 3], b: [f32; 3]) -> f32 {
    let dx = a[0] - b[0];
    let dy = a[1] - b[1];
    let dz = a[2] - b[2];
    (dx * dx + dy * dy + dz * dz).sqrt()
}

fn cmd_serve_echo(args: &[String]) -> i32 {
    let port: u16 = get_opt(args, "--port")
        .and_then(|s| s.parse().ok())
        .unwrap_or(DEFAULT_PORT);
    let token = get_opt(args, "--token").unwrap_or_else(|| "coop-dev-1234".to_string());
    let use_upnp = has_flag(args, "--upnp");

    let sock = match UdpSocket::bind(format!("0.0.0.0:{}", port)) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Failed to bind UDP 0.0.0.0:{}: {}", port, e);
            return 1;
        }
    };
    let _ = sock.set_nonblocking(true);
    println!("=== larp Co-op Standalone Echo Host (UDP {}, v{}) ===", port, PROTOCOL_VERSION);

    if use_upnp {
        match upnp::open_udp_port(port, 3600, "larp-coop-echo") {
            Ok(info) => {
                println!("UPnP READY -> share: {}:{}", info.external_ip, info.external_port);
            }
            Err(e) => eprintln!("UPnP failed: {}", e),
        }
    }

    let mut peer: Option<(SocketAddr, String)> = None;
    let mut buf = [0u8; 2048];
    loop {
        loop {
            match sock.recv_from(&mut buf) {
                Ok((n, src)) => match Packet::decode(&buf[..n]) {
                    Ok(Packet::Hello {
                        protocol,
                        game_hash,
                        token: ptok,
                        player_name,
                    }) => {
                        let accepted = protocol == PROTOCOL_VERSION && ptok == token;
                        let welcome = Packet::Welcome {
                            accepted,
                            game_hash: EXPECTED_GAME_HASH_PREFIX.to_string(),
                            peer_name: "EchoHost".to_string(),
                            reason: if accepted { "ok" } else { "rejected" }.to_string(),
                        };
                        let _ = sock.send_to(&welcome.encode(), src);
                        if accepted {
                            println!("[ACCEPTED] '{}' from {} (hash={})", player_name, src, game_hash);
                            peer = Some((src, player_name));
                        }
                    }
                    Ok(Packet::Ping { seq, sent_us }) => {
                        let _ = sock.send_to(&Packet::Pong { seq, sent_us }.encode(), src);
                    }
                    Ok(Packet::Disconnect { reason }) => {
                        println!("[DISCONNECT] {} ({})", src, reason);
                        if peer.as_ref().map(|p| p.0 == src).unwrap_or(false) {
                            peer = None;
                        }
                    }
                    Ok(Packet::VehicleClaimRequest { client_temp_id, model_key, pos, .. }) => {
                        println!("[ECHO] VehicleClaimRequest: temp_id=0x{:08X} model=0x{:016X} pos=({:.1},{:.1},{:.1})",
                            client_temp_id, model_key, pos[0], pos[1], pos[2]);
                        // Send a claim ack
                        let ack = Packet::VehicleClaimAck {
                            client_temp_id,
                            canonical_net_id: 10,
                            owner_is_joiner: true,
                            lease_epoch: 1,
                        };
                        let _ = sock.send_to(&ack.encode(), src);
                    }
                    Ok(Packet::VehicleLeaseUpdate { net_id, request_driver, seat_index, owner_is_joiner, lease_epoch }) => {
                        println!("[ECHO] VehicleLeaseUpdate: net_id={} req_driver={} seat={} owner_joiner={} epoch={}",
                            net_id, request_driver, seat_index, owner_is_joiner, lease_epoch);
                    }
                    Ok(Packet::WorldState(ws)) => {
                        println!("[ECHO] WorldState: time={:02}:{:02}:{:02} weather=0x{:08X} wanted={}",
                            ws.hour, ws.minute, ws.second, ws.weather_hash, ws.wanted_stars);
                    }
                    Ok(Packet::WorldEvent(ev)) => {
                        println!("[ECHO] WorldEvent: {:?}", ev);
                    }
                    _ => {}
                },
                Err(e) if is_transient_udp_error(&e) => break,
                Err(_) => break,
            }
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// Joiner launcher step: download the Host's current story save and install it into the
/// co-op profile before the game starts.
/// Exit codes: 0 ok, 2 usage, 3 host did not answer, 4 host refused, 5 download failed,
/// 6 could not install.
fn cmd_fetch_host_save(args: &[String]) -> i32 {
    let Some(target_s) = get_opt(args, "--target") else {
        eprintln!("--fetch-host-save needs --target <HOST_IP:PORT>");
        return 2;
    };
    let Some(data_dir) = get_opt(args, "--data-dir").map(std::path::PathBuf::from) else {
        eprintln!("--fetch-host-save needs --data-dir <path to data-coop>");
        return 2;
    };
    let token = get_opt(args, "--token").unwrap_or_else(|| "coop-dev-1234".to_string());
    let backup_dir = get_opt(args, "--backup-dir")
        .map(std::path::PathBuf::from)
        .unwrap_or_else(|| data_dir.join("..").join("backups"));
    let keep: usize = get_opt(args, "--keep-backups")
        .and_then(|v| v.parse().ok())
        .unwrap_or(5);
    let wait_secs: u64 = get_opt(args, "--wait")
        .and_then(|v| v.parse().ok())
        .unwrap_or(90);

    let target = match target_s.to_socket_addrs().ok().and_then(|mut a| a.next()) {
        Some(a) => a,
        None => {
            eprintln!("Could not resolve Host address '{}'", target_s);
            return 3;
        }
    };
    let sock = match UdpSocket::bind("0.0.0.0:0") {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Could not open a UDP socket: {}", e);
            return 5;
        }
    };

    println!("Asking Host {} for their story save...", target);
    let mut on_event = |ev: coop_proto::savesync::FetchEvent| match ev {
        coop_proto::savesync::FetchEvent::WaitingForHost { waited_secs } if waited_secs > 0 => {
            println!(
                "  Waiting for the Host's game ({}s / {}s) - the Host must be in-game first...",
                waited_secs, wait_secs
            );
        }
        coop_proto::savesync::FetchEvent::WaitingForHost { .. } => {}
        coop_proto::savesync::FetchEvent::Started { total } => {
            println!("  Host answered. Downloading {} KB...", total / 1024);
        }
        coop_proto::savesync::FetchEvent::Progress { received, total } => {
            println!("  {:>3}%", (received as u64 * 100 / total.max(1) as u64));
        }
    };
    let blob = match coop_proto::savesync::fetch_host_save(
        &sock,
        target,
        &token,
        EXPECTED_GAME_HASH_PREFIX,
        Duration::from_secs(wait_secs),
        &mut on_event,
    ) {
        Ok(b) => b,
        Err(e) => {
            eprintln!("Could not get the Host's save: {}", e);
            return match e {
                coop_proto::savesync::FetchError::HostUnreachable => 3,
                coop_proto::savesync::FetchError::Rejected(_) => 4,
                _ => 5,
            };
        }
    };

    match coop_proto::savesync::install_host_saves(&blob, &data_dir, &backup_dir, keep) {
        Ok(rep) => {
            println!(
                "Installed the Host's story save ({} files, {} KB).",
                rep.files,
                rep.bytes / 1024
            );
            if let Some(b) = rep.backup {
                println!("Your previous co-op saves were backed up to {}", b.display());
            }
            0
        }
        Err(e) => {
            eprintln!("Could not install the Host's save: {}", e);
            6
        }
    }
}

/// Serves a story save without the game running (testing, or a Host sharing their save
/// while their game is closed). Must not run while the Host's game uses the same port.
fn cmd_serve_save(args: &[String]) -> i32 {
    let Some(data_dir) = get_opt(args, "--data-dir").map(std::path::PathBuf::from) else {
        eprintln!("--serve-save needs --data-dir <path to data-coop>");
        return 2;
    };
    let port: u16 = get_opt(args, "--port")
        .and_then(|v| v.parse().ok())
        .unwrap_or(DEFAULT_PORT);
    let token = get_opt(args, "--token").unwrap_or_else(|| "coop-dev-1234".to_string());
    let bind = get_opt(args, "--bind").unwrap_or_else(|| "0.0.0.0".to_string());
    let sock = match UdpSocket::bind(format!("{}:{}", bind, port)) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Could not bind UDP {}:{} ({}). Is the game already hosting on it?", bind, port, e);
            return 3;
        }
    };
    let _ = sock.set_read_timeout(Some(Duration::from_millis(200)));
    let saves = coop_proto::savesync::saves_dir(&data_dir);
    println!("Serving story save from {} on UDP {}:{} (Ctrl+C to stop)", saves.display(), bind, port);
    let mut srv = coop_proto::savesync::SaveServer::new(saves);
    let mut buf = [0u8; 2048];
    loop {
        if let Ok((n, src)) = sock.recv_from(&mut buf) {
            if let Ok(pkt) = Packet::decode(&buf[..n]) {
                let (reply, note) = srv.handle(&pkt, &token, EXPECTED_GAME_HASH_PREFIX, Instant::now());
                if let Some(r) = reply {
                    let _ = sock.send_to(&r.encode(), src);
                }
                if let Some(msg) = note {
                    println!("{} [{}]", msg, src);
                }
            }
        }
    }
}
