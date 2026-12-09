#include "net/session.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace coop::net {
namespace {

std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

bool far_enough(const Vec3f& a, const Vec3f& b, float m) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz > m * m;
}

}  // namespace

Session::Session(SessionConfig cfg, SendFn send, const PeerStore* host_store, const PeerStore* joiner_backup)
    : cfg_(std::move(cfg)), send_(std::move(send)), host_store_(host_store), joiner_backup_(joiner_backup) {}

std::vector<Event> Session::drain_events() {
    std::vector<Event> out;
    out.swap(events_);
    return out;
}

std::optional<PlayerState> Session::sample_player(uint64_t now_ms) { return player_buf_.sample(now_ms); }

std::optional<VehicleState> Session::sample_vehicle(uint64_t now_ms) {
    auto v = vehicle_buf_.sample(now_ms);
    if (!v && peer_) return peer_->last_vehicle;
    return v;
}

void Session::resync() {
    player_buf_.clear();
    vehicle_buf_.clear();
    log(LogLevel::Info, "Resync: remote playout buffers cleared");
}

// ---------------------------------------------------------------------------------------
// sending

void Session::send_raw(const Packet& p, const Addr& to) {
    auto bytes = encode(p);
    if (send_(bytes, to) && peer_ && peer_->addr == to) ++peer_->tx;
}

void Session::send_event(const Packet& p) {
    if (!peer_) return;
    if (peer_->reliable())
        peer_->rel.send(encode(p));  // goes out on the next tick
    else
        send_raw(p, peer_->addr);
}

void Session::send_state(const PlayerState& ps, const std::optional<VehicleState>& vs, uint32_t seq) {
    send_raw(ps, peer_->addr);
    if (vs && (vs->occupied || seq % 20 == 0)) send_raw(*vs, peer_->addr);
}

void Session::send_cash(uint32_t id, int64_t amount, std::string memo) {
    if (!peer_) return;
    send_event(pkt::CashTransfer{id, amount, std::move(memo)});
    // The host also credits its record of the joiner straight away.
    if (cfg_.role == Role::Host) {
        peer_->host_save.wallet_cash += amount;
        peer_->host_save_dirty = true;
    }
}

void Session::set_player_name(std::string name) {
    cfg_.player_name = std::move(name);
    if (peer_) send_event(pkt::NameUpdate{cfg_.player_name});
}

// ---------------------------------------------------------------------------------------
// peer lifetime

void Session::flush_host_save(const char* why) {
    if (cfg_.role != Role::Host || !peer_ || !host_store_) return;
    if (auto err = host_store_->save(peer_->name, peer_->host_save)) {
        log(LogLevel::Warn, fmt("Could not save '%s' (%s): %s", peer_->name.c_str(), why, err->c_str()));
        return;
    }
    peer_->host_save_dirty = false;
    peer_->flushed_pos = peer_->host_save.last_pos;
}

void Session::drop_peer(const std::string& reason) {
    if (!peer_) return;
    flush_host_save(reason.c_str());
    events_.push_back(ev::Disconnected{peer_->name, reason});
    peer_.reset();
    player_buf_.clear();
    vehicle_buf_.clear();
    last_sent_.reset();
}

void Session::disconnect(const std::string& reason) {
    closed_ = true;  // no more Hellos or packets: the transport is going away
    if (!peer_) return;
    send_raw(pkt::Disconnect{reason}, peer_->addr);
    drop_peer(reason);
}

bool Session::save_peer_now() {
    if (cfg_.role != Role::Host || !peer_ || !host_store_) return false;
    flush_host_save("manual");
    return !peer_->host_save_dirty;
}

// ---------------------------------------------------------------------------------------
// receiving

void Session::on_datagram(std::span<const uint8_t> data, const Addr& src, uint64_t now_us) {
    if (closed_) return;
    const uint64_t now_ms = now_us / 1000;
    uint8_t kind = packet_kind(data);
    if (kind == kKindReliable || kind == kKindAck) {
        if (!peer_ || peer_->addr != src || !peer_->reliable()) return;
        peer_->last_rx_ms = now_ms;
        ++peer_->rx;
        for (auto& inner : peer_->rel.on_receive(data, now_ms)) {
            auto r = decode(inner);
            if (r.packet) handle(std::move(*r.packet), src, now_ms, now_us);
            if (!peer_) return;  // a Disconnect inside dropped the peer
        }
        return;
    }
    auto r = decode(data);
    if (!r.packet) {
        log(LogLevel::Debug, fmt("Ignored invalid UDP from %s (error %d)", src.str().c_str(), int(r.error)));
        return;
    }
    handle(std::move(*r.packet), src, now_ms, now_us);
}

void Session::on_hello(pkt::Hello&& h, const Addr& src, uint64_t now_ms) {
    if (cfg_.role != Role::Host) return;
    auto reject = [&](std::string why) {
        send_raw(pkt::Welcome{false, cfg_.game_hash, cfg_.player_name, why, kOurCaps}, src);
        log(LogLevel::Warn, fmt("Rejected %s: %s", src.str().c_str(), why.c_str()));
    };
    if (h.protocol != kProtocolVersion) {
        reject(fmt("protocol mismatch (host=v%u, peer=v%u)", kProtocolVersion, h.protocol));
        return;
    }
    if (h.token != cfg_.token) {
        reject("invalid session token");
        return;
    }
    send_raw(pkt::Welcome{true, cfg_.game_hash, cfg_.player_name, "ok", kOurCaps}, src);

    const bool is_new = !peer_ || peer_->addr != src;
    if (!is_new) {
        peer_->last_rx_ms = now_ms;
        ++peer_->rx;
        // The joiner only says Hello while it has no session. Long after we connected that
        // means it restarted: its reliable channel starts over, so ours must too.
        if (now_ms - peer_->connected_ms >= kRehelloResetMs) {
            peer_->rel.reset();
            peer_->connected_ms = now_ms;
            peer_->caps = h.caps & kOurCaps;
            send_event(PeerSaveRestore(peer_->host_save));
            log(LogLevel::Info, fmt("'%s' said Hello again - session restarted", peer_->name.c_str()));
        }
        return;
    }
    if (peer_) drop_peer("replaced by " + src.str());

    player_buf_.clear();
    vehicle_buf_.clear();
    Peer p;
    p.addr = src;
    p.name = sanitize_player_name(h.player_name);
    p.game_hash = h.game_hash;
    p.caps = h.caps & kOurCaps;
    p.last_rx_ms = p.connected_ms = p.last_flush_ms = now_ms;
    p.rx = 1;
    std::optional<PeerSaveRestore> saved = host_store_ ? host_store_->load(p.name) : std::nullopt;
    if (saved) {
        p.host_save = *saved;
        p.last_char_hash = saved->char_hash;
        p.flushed_pos = saved->last_pos;
    }
    peer_ = std::move(p);
    log(LogLevel::Info, fmt("PEER CONNECTED: '%s' from %s (peer_hash=%s, local_hash=%s, caps=0x%X%s)",
                            peer_->name.c_str(), src.str().c_str(), peer_->game_hash.c_str(),
                            cfg_.game_hash.c_str(), peer_->caps, peer_->reliable() ? " reliable" : " v3"));
    if (saved) {
        log(LogLevel::Info, fmt("HOST SAVE FOUND for '%s': wallet=$%lld bank=$%lld car='%s' -> sending PeerSaveRestore",
                                peer_->name.c_str(), static_cast<long long>(saved->wallet_cash),
                                static_cast<long long>(saved->bank_cash), saved->personal_vehicle_name.c_str()));
        send_event(PeerSaveRestore(*saved));
    }
    events_.push_back(ev::Connected{peer_->name, src, peer_->caps, saved.has_value()});
}

void Session::on_welcome(pkt::Welcome&& w, const Addr& src, uint64_t now_ms) {
    if (cfg_.role != Role::Join) return;
    if (!w.accepted) {
        log(LogLevel::Error, fmt("Host %s rejected: %s", src.str().c_str(), w.reason.c_str()));
        events_.push_back(ev::Rejected{w.reason});
        return;
    }
    if (peer_) return;
    player_buf_.clear();
    vehicle_buf_.clear();
    Peer p;
    p.addr = src;
    p.name = sanitize_player_name(w.peer_name);
    p.game_hash = w.game_hash;
    p.caps = w.caps & kOurCaps;
    p.last_rx_ms = p.connected_ms = p.last_flush_ms = now_ms;
    p.rx = 1;
    peer_ = std::move(p);
    log(LogLevel::Info, fmt("CONNECTED TO HOST '%s' at %s (hash=%s, caps=0x%X%s)", peer_->name.c_str(),
                            src.str().c_str(), peer_->game_hash.c_str(), peer_->caps,
                            peer_->reliable() ? " reliable" : " v3"));
    events_.push_back(ev::Connected{peer_->name, src, peer_->caps, false});
}

void Session::handle(Packet&& pk, const Addr& src, uint64_t now_ms, uint64_t now_us) {
    if (auto* h = std::get_if<pkt::Hello>(&pk)) return on_hello(std::move(*h), src, now_ms);
    if (auto* w = std::get_if<pkt::Welcome>(&pk)) return on_welcome(std::move(*w), src, now_ms);
    if (!peer_ || peer_->addr != src) return;  // everything else only from our peer
    Peer& p = *peer_;
    p.last_rx_ms = now_ms;
    ++p.rx;
    const bool host = cfg_.role == Role::Host;

    std::visit(
        [&](auto&& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, pkt::Ping>) {
                send_raw(pkt::Pong{m.seq, m.sent_us}, src);
            } else if constexpr (std::is_same_v<T, pkt::Pong>) {
                if (now_us >= m.sent_us) p.rtt_ms = float(now_us - m.sent_us) / 1000.0f;
            } else if constexpr (std::is_same_v<T, PlayerState>) {
                p.last_char_hash = m.char_hash;
                if (host && (std::fabs(m.pos[0]) > 0.1f || std::fabs(m.pos[1]) > 0.1f)) {
                    auto& s = p.host_save;
                    s.char_hash = m.char_hash;
                    if (m.model_key) s.model_key = m.model_key;
                    s.has_last_pos = true;
                    s.last_pos = m.pos;
                    s.last_heading = m.heading;
                    if (m.weapon_hash && m.weapon_hash != s.weapon_hash) {
                        s.weapon_hash = m.weapon_hash;
                        p.host_save_dirty = true;
                    }
                    if (far_enough(m.pos, p.flushed_pos, kHostSaveMoveM)) p.host_save_dirty = true;
                }
                player_buf_.push(now_ms, m);
            } else if constexpr (std::is_same_v<T, VehicleState>) {
                if (host && m.occupied && m.model_key && m.model_key != p.host_save.last_vehicle_key) {
                    p.host_save.last_vehicle_key = m.model_key;
                    p.host_save_dirty = true;
                }
                vehicle_buf_.push(now_ms, m);
                p.last_vehicle = m;
            } else if constexpr (std::is_same_v<T, WorldEntities>) {
                if (!host && p.world_sync()) events_.push_back(ev::WorldEntitiesIn{std::move(m)});
            } else if constexpr (std::is_same_v<T, WorldState>) {
                if (!host) events_.push_back(ev::World{m});
            } else if constexpr (std::is_same_v<T, ProfileSync>) {
                if (host) {
                    auto& s = p.host_save;
                    bool changed = s.wallet_cash != m.wallet_cash || s.bank_cash != m.bank_cash ||
                                   s.stash_cash != m.stash_cash || s.personal_vehicle_key != m.personal_vehicle_key ||
                                   s.weapon_loadout_idx != m.weapon_loadout_idx;
                    s.wallet_cash = m.wallet_cash;
                    s.bank_cash = m.bank_cash;
                    s.stash_cash = m.stash_cash;
                    s.personal_vehicle_key = m.personal_vehicle_key;
                    s.personal_vehicle_name = m.personal_vehicle_name;
                    s.weapon_loadout_idx = m.weapon_loadout_idx;
                    s.storage_summary = m.storage_summary;
                    // Saved on bigger health changes only, so regeneration doesn't rewrite the file.
                    bool health_changed = m.health > 0 && std::abs(int(m.health) - int(s.health)) >= 10;
                    if (health_changed) s.health = m.health;
                    if (changed || health_changed) p.host_save_dirty = true;
                }
                p.last_profile = m;
            } else if constexpr (std::is_same_v<T, OutfitSync>) {
                if (host) {
                    auto& s = p.host_save;
                    bool changed = s.char_hash != m.char_hash || s.model_key != m.model_key ||
                                   s.outfit_hash != m.outfit_hash || s.worn_items != m.worn_items;
                    s.char_hash = m.char_hash;
                    s.model_key = m.model_key;
                    s.outfit_hash = m.outfit_hash;
                    s.worn_items = m.worn_items;
                    if (changed) p.host_save_dirty = true;  // Rust rewrote on every heartbeat
                }
                p.last_outfit = m;
            } else if constexpr (std::is_same_v<T, PeerSaveRestore>) {
                if (!host) {
                    log(LogLevel::Info, fmt("Received PeerSaveRestore from Host: wallet=$%lld bank=$%lld car='%s'",
                                            static_cast<long long>(m.wallet_cash), static_cast<long long>(m.bank_cash),
                                            m.personal_vehicle_name.c_str()));
                    p.restore_received = true;
                    events_.push_back(ev::Restore{m, false});
                }
            } else if constexpr (std::is_same_v<T, pkt::CashTransfer>) {
                bool fresh = p.seen_transfers.insert(m.transfer_id).second;
                bool ok = fresh && m.amount > 0;
                send_event(pkt::CashTransferAck{m.transfer_id, ok});
                if (ok) events_.push_back(ev::CashIn{m.transfer_id, m.amount, m.memo});
            } else if constexpr (std::is_same_v<T, pkt::CashTransferAck>) {
                log(LogLevel::Info, fmt("Peer '%s' acked cash transfer #%u (accepted=%d)", p.name.c_str(),
                                        m.transfer_id, int(m.accepted)));
                if (host && m.accepted) flush_host_save("cash acked");
                events_.push_back(ev::CashAcked{m.transfer_id, m.accepted});
            } else if constexpr (std::is_same_v<T, pkt::Disconnect>) {
                log(LogLevel::Info, fmt("Peer '%s' disconnected (%s)", p.name.c_str(), m.reason.c_str()));
                drop_peer("left: " + m.reason);
            } else if constexpr (std::is_same_v<T, pkt::NameUpdate>) {
                std::string clean = sanitize_player_name(m.player_name);
                if (clean != p.name) {
                    std::string old = p.name;
                    p.name = clean;
                    flush_host_save("rename");
                    log(LogLevel::Info, fmt("Peer '%s' renamed to '%s'", old.c_str(), clean.c_str()));
                    events_.push_back(ev::Renamed{old, clean});
                }
            } else {
                // Save-sync packets are for the launchers; Hello/Welcome handled above.
            }
        },
        std::move(pk));
}

// ---------------------------------------------------------------------------------------
// periodic work

void Session::tick(uint64_t now_us, LocalTick& in) {
    if (closed_) return;
    const uint64_t now_ms = now_us / 1000;
    const bool host = cfg_.role == Role::Host;

    // Joiner: say Hello until the host answers.
    if (!host && !peer_ && cfg_.join_target &&
        (!sent_hello_ || now_ms - last_hello_ms_ >= kHelloIntervalMs)) {
        sent_hello_ = true;
        last_hello_ms_ = now_ms;
        send_raw(pkt::Hello{kProtocolVersion, cfg_.game_hash, cfg_.token, cfg_.player_name, kOurCaps},
                 *cfg_.join_target);
    }

    if (peer_ && now_ms - peer_->last_rx_ms >= kPeerTimeoutMs) {
        log(LogLevel::Warn, fmt("Peer '%s' (%s) timed out", peer_->name.c_str(), peer_->addr.str().c_str()));
        drop_peer("timeout");
    }
    if (peer_ && peer_->reliable() && peer_->rel.failed()) {
        log(LogLevel::Warn, fmt("Reliable link to '%s' gave up after repeated resends", peer_->name.c_str()));
        drop_peer("link failed");
    }
    if (!peer_) return;
    Peer& p = *peer_;

    // State: one packet per frame the game captured (never re-stamped duplicates).
    bool sent_state = false;
    for (auto& f : in.frames) {
        ++state_seq_;
        uint32_t tick = static_cast<uint32_t>(f.capture_ms);
        PlayerState ps = f.player;
        ps.seq = state_seq_;
        ps.tick_ms = tick;
        std::optional<VehicleState> vs = f.vehicle;
        if (vs) {
            vs->seq = state_seq_;
            vs->tick_ms = tick;
        }
        send_state(ps, vs, state_seq_);
        last_sent_ = std::pair{ps, vs};
        sent_state = true;
    }
    if (!sent_state && now_ms - last_state_ms_ >= kKeepAliveMs) {
        // Keep-alive while our game is paused or loading: the same snapshot (same seq), so
        // the peer doesn't see it as movement.
        if (last_sent_) {
            send_state(last_sent_->first, last_sent_->second, last_sent_->first.seq);
        } else {
            PlayerState ps = in.idle;
            ps.seq = ++state_seq_;
            send_state(ps, std::nullopt, state_seq_);
        }
        sent_state = true;
    }
    if (sent_state) last_state_ms_ = now_ms;

    // A joiner's cash/clothes only become its own once its saved data is applied; sending
    // them earlier made the host save its OWN money and outfit as the joiner's.
    const bool profile_ok = host || in.restore_settled;
    if (in.outfit && (in.outfit_dirty || now_ms - last_outfit_ms_ >= kOutfitHeartbeatMs)) {
        last_outfit_ms_ = now_ms;
        if (profile_ok) send_raw(*in.outfit, p.addr);
    }
    if (now_ms - last_profile_ms_ >= kProfileIntervalMs) {
        last_profile_ms_ = now_ms;
        if (profile_ok) send_raw(in.profile, p.addr);
    }
    if (host && in.game_live && in.world && now_ms - last_world_ms_ >= kWorldIntervalMs) {
        last_world_ms_ = now_ms;
        send_raw(*in.world, p.addr);
    }
    // Traffic and pedestrians: only to a Co-op 2.0 joiner that agreed on world sync.
    if (host && in.game_live && p.world_sync())
        for (const auto& w : in.world_entities) send_raw(w, p.addr);
    in.world_entities.clear();
    if (now_ms - last_ping_ms_ >= kPingIntervalMs) {
        last_ping_ms_ = now_ms;
        send_raw(pkt::Ping{++ping_seq_, now_us}, p.addr);
    }

    if (host && p.host_save_dirty && now_ms - p.last_flush_ms >= kHostSaveFlushMs) {
        p.last_flush_ms = now_ms;
        flush_host_save("auto");
    }

    if (!host && !p.restore_received && !p.restore_fallback_done && !in.restore_settled &&
        now_ms - p.connected_ms >= kRestoreFallbackMs) {
        p.restore_fallback_done = true;
        std::optional<PeerSaveRestore> b = joiner_backup_ ? joiner_backup_->load(p.name) : std::nullopt;
        if (b) {
            log(LogLevel::Info, fmt("No saved data from host '%s' after %llu s - using local backup (wallet=$%lld bank=$%lld)",
                                    p.name.c_str(), static_cast<unsigned long long>(kRestoreFallbackMs / 1000),
                                    static_cast<long long>(b->wallet_cash), static_cast<long long>(b->bank_cash)));
            events_.push_back(ev::Restore{*b, true});
        } else {
            log(LogLevel::Info, fmt("No saved data from host '%s' and no local backup - starting fresh", p.name.c_str()));
            events_.push_back(ev::StartFresh{});
        }
    }
    if (!host && in.restore_settled && in.game_live && in.own_backup && joiner_backup_ &&
        now_ms - last_backup_ms_ >= kJoinerBackupMs) {
        last_backup_ms_ = now_ms;
        if (auto err = joiner_backup_->save(p.name, *in.own_backup))
            log(LogLevel::Warn, "Could not write local save backup: " + *err);
    }

    if (p.reliable()) {
        for (auto& dg : p.rel.poll(now_ms, p.rtt_ms.value_or(100.0f)))
            if (send_(dg, p.addr)) ++p.tx;
    }
}

}  // namespace coop::net
