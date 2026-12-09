// coop2_netprobe: runs the Co-op 2.0 network thread without the game, to test the C++
// session against the Rust tools (coop-bot --host-sim / --bot) or against itself.
//
//   coop2_netprobe --host [--port 27960] [--token T] [--name N] [--seconds 20] [--data-dir D]
//   coop2_netprobe --join 127.0.0.1:27960 [--token T] [--name N] [--seconds 20]
//   either side: [--cash 500 [--cash-after 2]] sends cash that many seconds after start
//   either side: [--outfit 0xID,0xID] [--outfit-preset 0xHASH] sends clothes for its character
//   (host Jason, joiner Lucia); clothes received from the peer are printed as [EVT ] outfit
//   either side: [--switch-char-after S] plays the other protagonist from S seconds on
//   host: [--weather rain,thunder,0.5 | 0xHASH,0xHASH,0.5] [--date 20,6,2026] adds weather / date to its world
//   joiner: [--record-world FILE] writes the host's traffic packets (WorldEntities) to FILE
//   host:   [--replay-world FILE] sends such a recording to the joiner, in a loop
//   coop2_netprobe --upnp-discover   only asks the LAN for a UPnP gateway and prints what answered
//   (read-only: no port is mapped and the external address is not asked for)
//   coop2_netprobe --upnp-test PORT   maps UDP PORT on the router (10 min lease), checks it is there,
//   removes it and checks it is gone; the external address is printed with its last two parts hidden
//
// A fake local player walks a 5 m circle at 30 frames/s. Once a second a [STAT] line shows
// the link; at the end a RESULT line sums it up (exit code 0 = connected and got states).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "net/net_thread.h"
#include "net/upnp.h"
#include "proto/hash.h"
#include "proto/rules.h"

using namespace coop;
using namespace coop::net;

namespace {

std::string opt(int argc, char** argv, const char* name, const char* def = "") {
    for (int i = 1; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], name)) return argv[i + 1];
    return def;
}
bool flag(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], name)) return true;
    return false;
}

struct Shared {
    std::mutex mu;
    uint64_t last_frame_ms = 0;
    // published by the net thread
    bool connected = false;
    std::string peer_name;
    float rtt = -1;
    uint64_t rx = 0, tx = 0, states = 0, states_max = 0;
    size_t buffered = 0;
    double delay = 0;
    std::optional<PlayerState> remote;
    std::optional<WorldState> world;
    std::optional<OutfitSync> outfit;  // the peer's latest clothes
    bool outfit_new = false;
    int cash_in = 0, cash_acked = 0, restores = 0, connects = 0, disconnects = 0;
};

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (flag(argc, argv, "--upnp-discover")) {
        std::string err;
        auto gw = upnp::discover_gateway({}, &err);
        if (!gw) {
            std::printf("UPNP none: %s\n", err.c_str());
            return 1;
        }
        std::printf("UPNP gateway: %s\n  service: %s\n  control: %s\n  this PC: %s\n", gw->location_url.c_str(),
                    gw->service_type.c_str(), gw->control_url.c_str(), gw->local_ip.c_str());
        return 0;
    }
    if (std::string p = opt(argc, argv, "--upnp-test"); !p.empty()) {
        // Step by step (not open_udp_port) so every answer of the router is shown.
        const auto port = static_cast<uint16_t>(std::stoi(p));
        std::string err;
        auto gw = upnp::discover_gateway({}, &err);
        if (!gw) {
            std::printf("UPNP none: %s\n", err.c_str());
            return 1;
        }
        std::printf("UPNP gateway %s (%s)\n", gw->control_url.c_str(), gw->service_type.c_str());
        auto lease = upnp::add_udp_mapping(*gw, port, gw->local_ip, port, 600, "larp-coop test", &err);
        if (lease) std::printf("UPNP add: ok, UDP %u -> %s:%u lease=%us\n", port, gw->local_ip.c_str(), port, *lease);
        else std::printf("UPNP add: %s\n", err.c_str());
        auto show_has = [&](const char* when) {
            std::string e;
            auto h = upnp::has_udp_mapping(*gw, port, &e);
            std::printf("UPNP %s: UDP %u is %s\n", when, port, h ? (*h ? "mapped" : "not mapped") : e.c_str());
            return h;
        };
        const auto after_add = show_has("after add");
        if (auto ext = upnp::get_external_ip(*gw, &err)) {
            std::string shown = *ext;
            for (int dots = 0, i = 0; i < static_cast<int>(shown.size()); ++i)
                if (shown[i] == '.' && ++dots == 2) shown = shown.substr(0, i) + ".x.x";
            std::printf("UPNP external: %s\n", shown.c_str());
            if (const char* w = upnp::cgnat_or_private_warning(*ext)) std::printf("UPNP warning: %s\n", w);
        } else {
            std::printf("UPNP external: %s\n", err.c_str());
        }
        Sleep(2000);
        const bool removed = upnp::remove_udp_mapping(*gw, port, &err);
        std::printf("UPNP remove: %s\n", removed ? "ok" : err.c_str());
        const auto after_remove = show_has("after remove");
        return lease && after_add == std::optional<bool>(true) && removed && after_remove == std::optional<bool>(false) ? 0 : 1;
    }    const bool host = flag(argc, argv, "--host");
    const std::string join = opt(argc, argv, "--join");
    if (!host && join.empty()) {
        std::puts("usage: coop2_netprobe --host [--port P] | --join HOST:PORT  [--token T] [--name N] [--seconds S]");
        return 2;
    }
    SessionConfig cfg;
    cfg.role = host ? Role::Host : Role::Join;
    cfg.token = opt(argc, argv, "--token", "coop-dev-1234");
    cfg.player_name = opt(argc, argv, "--name", host ? "ProbeHost" : "ProbeJoin");
    cfg.game_hash = kExpectedGameHashPrefix;
    uint16_t port = 0;
    if (host) {
        port = static_cast<uint16_t>(std::stoi(opt(argc, argv, "--port", "27960")));
    } else {
        cfg.join_target = resolve(join);
        if (!cfg.join_target) {
            std::printf("cannot resolve %s\n", join.c_str());
            return 2;
        }
    }
    const int seconds = std::stoi(opt(argc, argv, "--seconds", "20"));
    const int64_t cash = std::stoll(opt(argc, argv, "--cash", "0"));
    const int cash_after = std::stoi(opt(argc, argv, "--cash-after", "2"));  // seconds after start
    const std::string data_dir = opt(argc, argv, "--data-dir");
    std::optional<OutfitSync> my_outfit;
    if (std::string ids = opt(argc, argv, "--outfit"), preset = opt(argc, argv, "--outfit-preset");
        !ids.empty() || !preset.empty()) {
        OutfitSync o;
        o.char_hash = host ? 0x072B3FF4u : 0xD058819Fu;
        o.outfit_hash = preset.empty() ? 0u : static_cast<uint32_t>(std::stoul(preset, nullptr, 0));
        for (size_t at = 0; at < ids.size();) {
            size_t end = ids.find(',', at);
            if (end == std::string::npos) end = ids.size();
            if (end > at) o.worn_items.push_back(static_cast<uint32_t>(std::stoul(ids.substr(at, end - at), nullptr, 0)));
            at = end + 1;
        }
        my_outfit = o;
    }
    // host world extras: --weather PREV,NEXT,BLEND (weather names) and --date DAY,MONTH,YEAR
    auto split3 = [](const std::string& s) {
        std::vector<std::string> v;
        for (size_t at = 0; at <= s.size();) {
            size_t end = s.find(',', at);
            if (end == std::string::npos) end = s.size();
            v.push_back(s.substr(at, end - at));
            at = end + 1;
        }
        return v;
    };
    const auto weather = split3(opt(argc, argv, "--weather"));
    const auto date = split3(opt(argc, argv, "--date"));
    const int switch_after = std::stoi(opt(argc, argv, "--switch-char-after", "0"));
    std::atomic<uint32_t> my_char{host ? 0x072B3FF4u : 0xD058819Fu};
    // Shared traffic: a joiner can record the host's WorldEntities packets, a host can send a
    // recording again (in a loop), so each side can be tested against one real game.
    const std::string record_world = opt(argc, argv, "--record-world");
    const std::string replay_world = opt(argc, argv, "--replay-world");
    // Shared-car test: after N seconds the probe "sits" in the first car of the host's traffic
    // (by its world id), as a player who got into a shared car would.
    const int take_car_after = std::stoi(opt(argc, argv, "--take-world-car-after", "0"));
    struct TakenCar {
        uint16_t id = 0;
        uint64_t model = 0;
        Vec3f pos{};
        bool known = false, locked = false;
    } world_car;
    struct WorldRec {
        uint32_t ms;
        WorldEntities w;
    };
    std::vector<WorldRec> replay;
    if (!replay_world.empty()) {
        FILE* f = std::fopen(replay_world.c_str(), "rb");
        if (!f) {
            std::printf("cannot open %s\n", replay_world.c_str());
            return 2;
        }
        uint32_t ms = 0;
        uint16_t len = 0;
        std::vector<uint8_t> buf;
        while (std::fread(&ms, 4, 1, f) == 1 && std::fread(&len, 2, 1, f) == 1) {
            buf.resize(len);
            if (std::fread(buf.data(), 1, len, f) != len) break;
            auto d = decode(buf);
            if (d.packet && std::holds_alternative<WorldEntities>(*d.packet))
                replay.push_back({ms, std::get<WorldEntities>(*d.packet)});
        }
        std::fclose(f);
        std::printf("replaying %zu world packets (%.1f s) from %s\n", replay.size(),
                    replay.empty() ? 0.0 : replay.back().ms / 1000.0, replay_world.c_str());
    }
    FILE* rec = record_world.empty() ? nullptr : std::fopen(record_world.c_str(), "wb");
    uint64_t world_rx = 0, world_ents = 0, world_first_ms = 0;
    size_t replay_at = 0;
    uint32_t replay_seq_base = 0;
    uint64_t replay_t0 = 0;

    Shared sh;
    const uint64_t t0 = NetThread::now_us() / 1000;
    NetHooks hooks;
    hooks.gather = [&](LocalTick& in) {
        uint64_t now = NetThread::now_us() / 1000;
        std::lock_guard lk(sh.mu);
        in.game_live = true;
        in.restore_settled = true;
        in.profile.wallet_cash = 1234;
        in.profile.bank_cash = 5678;
        in.profile.personal_vehicle_name = "probecar";
        in.outfit = my_outfit;
        if (in.outfit) in.outfit->char_hash = my_char.load();
        if (host) {
            uint64_t mins = (now - t0) / 2000;  // a game minute per two real seconds
            WorldState w;
            w.hour = static_cast<uint8_t>((12 + mins / 60) % 24);
            w.minute = static_cast<uint8_t>(mins % 60);
            w.second = static_cast<uint8_t>(((now - t0) % 2000) * 60 / 2000);
            if (weather.size() == 3) {
                auto wh = [](const std::string& s) {  // a weather name, or its hash as 0x...
                    return s.rfind("0x", 0) == 0 ? static_cast<uint32_t>(std::stoul(s, nullptr, 16)) : joaat(s);
                };
                w.weather_hash = wh(weather[0]);
                w.weather_next = wh(weather[1]);
                w.weather_blend = static_cast<uint16_t>(std::stof(weather[2]) * 10000.0f);
            }
            if (date.size() == 3) {
                w.day = static_cast<uint8_t>(std::stoi(date[0]));
                w.month = static_cast<uint8_t>(std::stoi(date[1]));
                w.year = static_cast<uint16_t>(std::stoi(date[2]));
            }
            in.world = w;
        }
        if (host && !replay.empty() && sh.connected) {
            if (!replay_t0) replay_t0 = now;
            while (now - replay_t0 >= replay[replay_at].ms) {
                WorldEntities w = replay[replay_at].w;
                w.seq += replay_seq_base;
                w.tick_ms = static_cast<uint32_t>(now);
                if (take_car_after > 0 && !world_car.locked && w.part == 0)
                    for (const auto& e : w.entities)
                        if (e.kind == kWorldVehicle && !(e.flags & kWorldHasDriver)) {
                            world_car = {e.id, e.model_key, e.pos, true, false};
                            break;
                        }
                in.world_entities.push_back(std::move(w));
                if (++replay_at == replay.size()) {  // loop, with newer seqs
                    replay_at = 0;
                    replay_seq_base += replay.back().w.seq + 1;
                    replay_t0 = now;
                    break;
                }
            }
        }
        if (now - sh.last_frame_ms >= 33) {
            sh.last_frame_ms = now;
            double a = double(now - t0) / 1000.0 * 0.6;  // 3 m/s on a 5 m circle
            LocalFrame f;
            f.player.pos = {float(5 * std::cos(a)), float(5 * std::sin(a)), 30.0f};
            f.player.vel = {float(-3 * std::sin(a)), float(3 * std::cos(a)), 0.0f};
            f.player.heading = float(a + 1.5707963);
            f.player.speed = 3.0f;
            f.player.flags = FLAG_ON_FOOT;
            f.player.char_hash = my_char.load();
            if (take_car_after > 0 && now - t0 >= uint64_t(take_car_after) * 1000 && world_car.known) {
                world_car.locked = true;
                f.player.pos = world_car.pos;
                f.player.vel = {0, 0, 0};
                f.player.speed = 0;
                f.player.flags = FLAG_IN_VEHICLE;
                VehicleState v;
                // A joiner sits in its copy of the host's car (the host's own id); a host in
                // its own traffic car (the id the joiner's copy has).
                v.net_id = (host ? 0u : kVehIdReceiverOwned) | (kVehIdWorldBase + world_car.id);
                v.model_key = world_car.model;
                v.pos = world_car.pos;
                v.occupied = true;
                v.seat_index = -1;
                f.vehicle = v;
                static bool said = false;
                if (!said) {
                    said = true;
                    std::printf("[TEST] sitting in shared traffic car #%u (net id 0x%08X)\n", world_car.id, v.net_id);
                }
            }
            f.capture_ms = now;
            in.frames.push_back(f);
        }
    };
    hooks.publish = [&](Session& s, uint64_t now_ms) {
        auto rp = s.sample_player(now_ms);
        std::lock_guard lk(sh.mu);
        const Peer* p = s.peer();
        sh.connected = p != nullptr;
        if (p) {
            sh.peer_name = p->name;
            sh.rtt = p->rtt_ms.value_or(-1);
            sh.rx = p->rx;
            sh.tx = p->tx;
        }
        sh.states = s.player_playout().stats().received;
        sh.states_max = std::max(sh.states_max, sh.states);
        sh.buffered = s.player_playout().buffered();
        sh.delay = s.player_playout().target_delay_ms();
        if (rp) sh.remote = rp;
        if (p && p->last_outfit && p->last_outfit != sh.outfit) {
            sh.outfit = p->last_outfit;
            sh.outfit_new = true;
        }
    };
    hooks.on_event = [&](const Event& e) {
        std::lock_guard lk(sh.mu);
        std::visit(
            [&](auto&& m) {
                using T = std::decay_t<decltype(m)>;
                if constexpr (std::is_same_v<T, ev::Log>) {
                    std::printf("[LOG ] %s\n", m.text.c_str());
                } else if constexpr (std::is_same_v<T, ev::Connected>) {
                    ++sh.connects;
                    std::printf("[EVT ] connected '%s' %s caps=0x%X\n", m.name.c_str(), m.addr.str().c_str(), m.caps);
                } else if constexpr (std::is_same_v<T, ev::Disconnected>) {
                    ++sh.disconnects;
                    std::printf("[EVT ] disconnected '%s': %s\n", m.name.c_str(), m.reason.c_str());
                } else if constexpr (std::is_same_v<T, ev::Rejected>) {
                    std::printf("[EVT ] rejected: %s\n", m.reason.c_str());
                } else if constexpr (std::is_same_v<T, ev::CashIn>) {
                    ++sh.cash_in;
                    std::printf("[EVT ] cash in #%u $%lld '%s'\n", m.id, static_cast<long long>(m.amount), m.memo.c_str());
                } else if constexpr (std::is_same_v<T, ev::CashAcked>) {
                    ++sh.cash_acked;
                    std::printf("[EVT ] cash #%u acked accepted=%d\n", m.id, int(m.accepted));
                } else if constexpr (std::is_same_v<T, ev::Restore>) {
                    ++sh.restores;
                    std::printf("[EVT ] restore wallet=$%lld bank=$%lld health=%u backup=%d\n",
                                static_cast<long long>(m.data.wallet_cash), static_cast<long long>(m.data.bank_cash),
                                m.data.health, int(m.from_backup));
                } else if constexpr (std::is_same_v<T, ev::StartFresh>) {
                    std::printf("[EVT ] start fresh (no saved data)\n");
                } else if constexpr (std::is_same_v<T, ev::Renamed>) {
                    std::printf("[EVT ] renamed '%s' -> '%s'\n", m.old_name.c_str(), m.new_name.c_str());
                } else if constexpr (std::is_same_v<T, ev::WorldEntitiesIn>) {
                    uint64_t now = NetThread::now_us() / 1000;
                    if (!world_first_ms) world_first_ms = now;
                    ++world_rx;
                    world_ents += m.w.entities.size();
                    if (!world_car.locked && m.w.part == 0) {
                        world_car.known = false;
                        for (const auto& e : m.w.entities)
                            if (e.kind == kWorldVehicle && !(e.flags & kWorldHasDriver)) {
                                world_car = {e.id, e.model_key, e.pos, true, false};
                                break;
                            }
                    }
                    if (rec) {
                        auto bytes = encode(m.w);
                        uint32_t ms = static_cast<uint32_t>(now - world_first_ms);
                        uint16_t len = static_cast<uint16_t>(bytes.size());
                        std::fwrite(&ms, 4, 1, rec);
                        std::fwrite(&len, 2, 1, rec);
                        std::fwrite(bytes.data(), 1, bytes.size(), rec);
                    }
                    if (world_rx % 25 == 1) {
                        int cars = 0, drivers = 0;
                        for (const auto& e : m.w.entities) {
                            cars += e.kind == kWorldVehicle;
                            drivers += (e.flags & kWorldHasDriver) != 0;
                        }
                        std::printf("[WRLD] seq=%u part=%u/%u entities=%zu (cars=%d drivers=%d people=%zu)", m.w.seq,
                                    m.w.part + 1, m.w.parts, m.w.entities.size(), cars, drivers,
                                    m.w.entities.size() - size_t(cars));
                        if (!m.w.entities.empty()) {
                            const auto& e = m.w.entities[0];
                            std::printf(" first: #%u model=0x%016llX pos=(%.1f, %.1f, %.1f) vel=(%.1f, %.1f) h=%.2f", e.id,
                                        static_cast<unsigned long long>(e.model_key), e.pos[0], e.pos[1], e.pos[2],
                                        e.vel[0], e.vel[1], e.heading);
                        }
                        std::printf("\n");
                    }
                } else if constexpr (std::is_same_v<T, ev::World>) {
                    sh.world = m.w;
                }
            },
            e);
    };

    std::unique_ptr<PeerStore> store;
    if (host && !data_dir.empty()) store = std::make_unique<PeerStore>(std::filesystem::path(data_dir) / "peers");
    NetThread net;
    std::string err;
    // Loopback only unless --any: a new program listening on all interfaces makes Windows
    // ask about the firewall.
    const uint32_t bind_ip = flag(argc, argv, "--any") ? 0u : 0x0100007Fu;
    if (!net.start(cfg, port, hooks, std::move(store), nullptr, &err, bind_ip)) {
        std::printf("start failed: %s\n", err.c_str());
        return 2;
    }
    std::printf("=== coop2_netprobe %s on UDP %u (protocol v%u) ===\n", host ? "HOST" : "JOIN", net.local_port(),
                kProtocolVersion);

    bool cash_sent = false;
    for (int sec = 1; sec <= seconds; ++sec) {
        Sleep(1000);
        if (switch_after > 0 && sec == switch_after) {
            my_char = my_char.load() == 0x072B3FF4u ? 0xD058819Fu : 0x072B3FF4u;
            std::printf("[EVT ] now playing char=0x%08X\n", my_char.load());
        }
        std::lock_guard lk(sh.mu);
        if (sh.connected && cash > 0 && !cash_sent && sec >= cash_after) {
            cash_sent = true;
            net.post([cash](Session& s) { s.send_cash(4242, cash, "probe"); });
        }
        if (sh.outfit_new) {
            sh.outfit_new = false;
            std::string ids;
            for (uint32_t id : sh.outfit->worn_items) {
                char b[16];
                std::snprintf(b, sizeof b, "%s0x%08X", ids.empty() ? "" : ",", id);
                ids += b;
            }
            std::printf("[EVT ] outfit char=0x%08X preset=0x%08X items=%zu %s\n", sh.outfit->char_hash,
                        sh.outfit->outfit_hash, sh.outfit->worn_items.size(), ids.c_str());
        }
        char remote[96] = "-";
        if (sh.remote)
            std::snprintf(remote, sizeof remote, "(%.2f, %.2f, %.2f) char=0x%08X", sh.remote->pos[0], sh.remote->pos[1],
                          sh.remote->pos[2], sh.remote->char_hash);
        char world[32] = "-";
        if (sh.world) std::snprintf(world, sizeof world, "%02u:%02u", sh.world->hour, sh.world->minute);
        std::printf("[STAT] t=%2ds peer=%s rtt=%.1fms rx=%llu tx=%llu states=%llu buf=%zu delay=%.0fms remote=%s world=%s\n",
                    sec, sh.connected ? sh.peer_name.c_str() : "-", sh.rtt, static_cast<unsigned long long>(sh.rx),
                    static_cast<unsigned long long>(sh.tx), static_cast<unsigned long long>(sh.states), sh.buffered,
                    sh.delay, remote, world);
    }
    net.stop("probe finished");
    if (rec) std::fclose(rec);
    if (world_rx || !replay.empty())
        std::printf("WORLD packets_in=%llu entities_in=%llu replay_looped=%s\n", static_cast<unsigned long long>(world_rx),
                    static_cast<unsigned long long>(world_ents), replay_seq_base ? "yes" : "no");
    bool ok = sh.connects > 0 && sh.states_max > 0;
    std::printf("RESULT %s connects=%d disconnects=%d states=%llu cash_in=%d cash_acked=%d restores=%d\n",
                ok ? "OK" : "FAIL", sh.connects, sh.disconnects, static_cast<unsigned long long>(sh.states_max), sh.cash_in,
                sh.cash_acked, sh.restores);
    return ok ? 0 : 1;
}
