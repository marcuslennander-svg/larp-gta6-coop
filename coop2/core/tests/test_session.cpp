// Session: handshake, v3 compatibility, state flow, timeouts, saves, reliable events.
#include <filesystem>
#include <random>

#include "net/session.h"
#include "proto/peer_store.h"
#include "test.h"

using namespace coop;
using namespace coop::net;

namespace {

const Addr kHostAddr{0x0100007F, 27960};
const Addr kJoinAddr{0x0100007F, 50000};

// Two sessions joined by an in-memory link with optional loss and fixed latency.
struct Net {
    struct Dg {
        uint64_t at_us;
        std::vector<uint8_t> data;
        Addr from, to;
    };
    std::vector<Dg> wire;
    std::mt19937 rng{7};
    double loss = 0;
    uint64_t latency_us = 20000;
    uint64_t now_us = 1'000'000;
    bool cut = false;
    std::vector<std::vector<uint8_t>> sent_by_host, sent_by_join;

    SendFn sender(Addr from, std::vector<std::vector<uint8_t>>* log) {
        return [this, from, log](std::span<const uint8_t> d, const Addr& to) {
            log->emplace_back(d.begin(), d.end());
            std::uniform_real_distribution<double> u(0, 1);
            if (cut || u(rng) < loss) return true;  // UDP: lost silently
            wire.push_back({now_us + latency_us, {d.begin(), d.end()}, from, to});
            return true;
        };
    }
};

struct Pair {
    Net net;
    std::filesystem::path dir;
    PeerStore host_store, backup_store;
    Session host, join;
    LocalTick host_in, join_in;
    std::vector<Event> host_ev, join_ev;

    explicit Pair(std::string join_token = "tok", std::string tag = "a")
        : dir(std::filesystem::temp_directory_path() / ("coop2-session-test-" + tag)),
          host_store(dir / "peers"),
          backup_store(dir / "host-backups"),
          host(SessionConfig{Role::Host, "tok", "Hosty", "b99f876b74d4a77f", std::nullopt},
               net.sender(kHostAddr, &net.sent_by_host), &host_store),
          join(SessionConfig{Role::Join, join_token, "Joiny", "b99f876b74d4a77f", kHostAddr},
               net.sender(kJoinAddr, &net.sent_by_join), nullptr, &backup_store) {}
    ~Pair() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // Runs both sides for `ms`, 5 ms steps.
    void run(uint64_t ms) {
        for (uint64_t end = net.now_us + ms * 1000; net.now_us < end; net.now_us += 5000) {
            for (size_t i = 0; i < net.wire.size();) {
                if (net.wire[i].at_us <= net.now_us) {
                    auto dg = std::move(net.wire[i]);
                    net.wire.erase(net.wire.begin() + static_cast<ptrdiff_t>(i));
                    (dg.to == kHostAddr ? host : join).on_datagram(dg.data, dg.from, net.now_us);
                } else {
                    ++i;
                }
            }
            host.tick(net.now_us, host_in);
            join.tick(net.now_us, join_in);
            host_in.frames.clear();
            join_in.frames.clear();
            for (auto& e : host.drain_events()) host_ev.push_back(std::move(e));
            for (auto& e : join.drain_events()) join_ev.push_back(std::move(e));
        }
    }

    template <class E>
    static int count(const std::vector<Event>& evs) {
        int n = 0;
        for (auto& e : evs) n += std::holds_alternative<E>(e);
        return n;
    }
    template <class E>
    static const E* last(const std::vector<Event>& evs) {
        for (auto it = evs.rbegin(); it != evs.rend(); ++it)
            if (auto* e = std::get_if<E>(&*it)) return e;
        return nullptr;
    }
};

LocalFrame frame(float x, uint64_t ms) {
    LocalFrame f;
    f.player.pos = {x, 10.0f, 5.0f};
    f.player.flags = FLAG_ON_FOOT;
    f.capture_ms = ms;
    return f;
}

}  // namespace

TEST(hello_caps_tail_is_optional_and_tagged) {
    pkt::Hello plain{kProtocolVersion, "h", "t", "n", 0};
    pkt::Hello capped = plain;
    capped.caps = kCapReliable;
    auto a = encode(plain), b = encode(capped);
    CHECK_EQ(b.size(), a.size() + 8);  // tag + caps, nothing when 0
    auto back = decode(b);
    CHECK(back.packet && std::get<pkt::Hello>(*back.packet).caps == kCapReliable);
    // Junk after a v3 Hello (no tag) is not mistaken for capabilities.
    auto junk = a;
    for (int i = 0; i < 8; ++i) junk.push_back(0xAB);
    auto j = decode(junk);
    CHECK(j.packet && std::get<pkt::Hello>(*j.packet).caps == 0);
}

TEST(handshake_connects_both_sides_with_reliable_caps) {
    Pair s("tok", "hs");
    s.run(200);
    CHECK(s.host.peer() && s.join.peer());
    CHECK(s.host.peer()->reliable() && s.join.peer()->reliable());
    CHECK_EQ(s.host.peer()->name, std::string("Joiny"));
    CHECK_EQ(s.join.peer()->name, std::string("Hosty"));
    CHECK_EQ(Pair::count<ev::Connected>(s.host_ev), 1);
    CHECK_EQ(Pair::count<ev::Connected>(s.join_ev), 1);
    s.run(1500);
    CHECK(s.join.peer()->rtt_ms && *s.join.peer()->rtt_ms > 30 && *s.join.peer()->rtt_ms < 60);
}

TEST(wrong_token_is_rejected) {
    Pair s("nope", "tok");
    s.run(200);
    CHECK(!s.host.peer() && !s.join.peer());
    auto* r = Pair::last<ev::Rejected>(s.join_ev);
    CHECK(r && r->reason == "invalid session token");
}

TEST(hello_is_retried_until_the_host_answers) {
    Pair s("tok", "retry");
    s.net.cut = true;
    s.run(3200);  // t=0, 1.5, 3.0 s
    CHECK(!s.join.peer());
    CHECK_EQ(s.net.sent_by_join.size(), 3u);
    s.net.cut = false;
    s.run(1600);
    CHECK(s.join.peer() && s.host.peer());
}

TEST(v3_peer_gets_plain_packets) {
    // A Rust v4.1.x joiner: Hello without the caps tail.
    Net net;
    std::vector<std::vector<uint8_t>> out;
    Session host(SessionConfig{Role::Host, "tok", "Hosty", "x", std::nullopt}, net.sender(kHostAddr, &out));
    auto hello = encode(pkt::Hello{kProtocolVersion, "x", "tok", "Rusty", 0});
    host.on_datagram(hello, kJoinAddr, 1'000'000);
    CHECK(host.peer() && !host.peer()->reliable());
    CHECK(!out.empty());
    auto w = decode(out.back());
    CHECK(w.packet && std::get<pkt::Welcome>(*w.packet).accepted);
    out.clear();
    host.send_cash(9, 500, "hi");
    CHECK_EQ(out.size(), 1u);
    auto c = decode(out[0]);  // what a v3 decoder sees
    CHECK(c.packet && std::get<pkt::CashTransfer>(*c.packet).amount == 500);
}

TEST(state_flows_and_peer_times_out) {
    Pair s("tok", "state");
    s.run(200);
    for (int i = 0; i < 60; ++i) {
        s.join_in.frames.push_back(frame(float(i) * 0.1f, 1000 + uint64_t(i) * 33));
        s.run(33);
    }
    auto* p = s.host.player_playout().peek_latest() ? &s.host.player_playout() : nullptr;
    CHECK(p != nullptr);
    auto sample = s.host.sample_player(s.net.now_us / 1000);
    // last frame x=5.9; just after it the playout extrapolates a little (capped)
    CHECK(sample && sample->pos[0] > 5.0f && sample->pos[0] < 6.5f);
    // Keep-alive: silence from the game is not silence on the wire.
    s.run(3000);
    CHECK(s.host.peer());
    s.net.cut = true;
    s.run(10500);
    CHECK(!s.host.peer() && !s.join.peer());
    auto* d = Pair::last<ev::Disconnected>(s.host_ev);
    CHECK(d && d->reason == "timeout");
}

TEST(cash_transfer_is_delivered_once_over_a_lossy_link) {
    Pair s("tok", "cash");
    s.run(300);
    s.net.loss = 0.4;
    for (uint32_t i = 1; i <= 10; ++i) s.host.send_cash(i, 100 * i, "gift");
    s.run(8000);
    CHECK_EQ(Pair::count<ev::CashIn>(s.join_ev), 10);
    int64_t total = 0;
    for (auto& e : s.join_ev)
        if (auto* c = std::get_if<ev::CashIn>(&e)) total += c->amount;
    CHECK_EQ(total, 5500);
    CHECK_EQ(Pair::count<ev::CashAcked>(s.host_ev), 10);
    CHECK_EQ(s.host.peer()->host_save.wallet_cash, 5500);  // host credits its record of P2
}

TEST(host_saves_the_joiner_and_restores_on_rejoin) {
    Pair s("tok", "save");
    s.run(200);
    s.join_in.restore_settled = true;  // nothing to restore the first time
    s.join_in.profile.wallet_cash = 777;
    s.join_in.profile.bank_cash = 1000;
    s.join_in.profile.personal_vehicle_name = "comet7";
    s.run(5000);
    auto saved = s.host_store.load("Joiny");
    CHECK(saved && saved->wallet_cash == 777 && saved->personal_vehicle_name == "comet7");
    s.join.disconnect("bye");
    s.run(100);
    CHECK(!s.host.peer());
    // A new joiner session with the same name.
    std::vector<std::vector<uint8_t>> out2;
    Session j2(SessionConfig{Role::Join, "tok", "Joiny", "x", kHostAddr}, s.net.sender(kJoinAddr, &out2));
    LocalTick in2;
    s.net.wire.clear();
    for (int i = 0; i < 40; ++i) {
        for (size_t k = 0; k < s.net.wire.size();) {
            if (s.net.wire[k].at_us <= s.net.now_us) {
                auto dg = std::move(s.net.wire[k]);
                s.net.wire.erase(s.net.wire.begin() + static_cast<ptrdiff_t>(k));
                (dg.to == kHostAddr ? s.host : j2).on_datagram(dg.data, dg.from, s.net.now_us);
            } else {
                ++k;
            }
        }
        s.host.tick(s.net.now_us, s.host_in);
        j2.tick(s.net.now_us, in2);
        for (auto& e : j2.drain_events()) s.join_ev.push_back(std::move(e));
        s.net.now_us += 5000;
    }
    auto* r = Pair::last<ev::Restore>(s.join_ev);
    CHECK(r && !r->from_backup && r->data.wallet_cash == 777 && r->data.bank_cash == 1000);
}

TEST(joiner_falls_back_to_its_backup_or_starts_fresh) {
    Pair s("tok", "fallback");
    s.run(200);
    s.run(8500);
    CHECK_EQ(Pair::count<ev::StartFresh>(s.join_ev), 1);
    CHECK_EQ(Pair::count<ev::Restore>(s.join_ev), 0);
}

TEST(peer_save_file_keeps_every_field) {
    PeerSaveRestore d;
    d.wallet_cash = 1234;
    d.bank_cash = 56789;
    d.stash_cash = 42;
    d.char_hash = 0xD058819F;
    d.model_key = 0x0123456789ABCDEFull;
    d.outfit_hash = 0xDEADBEEF;
    d.worn_items = {0x1A6C4856, 0x3FC7A60F};
    d.personal_vehicle_key = 0x1111222233334444ull;
    d.personal_vehicle_name = "comet7";
    d.weapon_loadout_idx = 2;
    d.storage_summary = "Heavy Weapons";
    d.has_last_pos = true;
    d.last_pos = {-2134.5f, -5544.0f, 5.25f};
    d.last_heading = 1.25f;
    d.weapon_hash = 0x1B06D571;
    d.last_vehicle_key = 0x5555666677778888ull;
    d.health = 140;
    CHECK(peer_save_from_ini(peer_save_to_ini("Show id!", d)) == d);
    CHECK_EQ(peer_file_stem("Show id!"), std::string("Show_id_"));
    CHECK_EQ(peer_file_stem(""), std::string("Player2"));
    CHECK_EQ(peer_file_stem("Åsa"), std::string("_sa"));
}

TEST(old_peer_save_file_still_loads) {
    auto r = peer_save_from_ini("[peer_save]\r\nwallet_cash = 10\r\nbank_cash = 20\r\nchar_hash = 0x072B3FF4\r\n");
    CHECK_EQ(r.wallet_cash, 10);
    CHECK_EQ(r.bank_cash, 20);
    CHECK_EQ(r.char_hash, 0x072B3FF4u);
    CHECK_EQ(r.weapon_hash, 0u);
    CHECK(!r.has_last_pos);
}

TEST(world_entities_reach_a_coop2_joiner_only) {
    Pair s("tok", "world");
    s.host_in.game_live = true;
    s.run(200);
    CHECK(s.host.peer() && s.host.peer()->world_sync() && s.join.peer()->world_sync());
    WorldEntity car;
    car.id = 7;
    car.kind = kWorldVehicle;
    car.flags = kWorldHasDriver;
    car.model_key = 0x1122334455667788ull;
    car.driver_model = 0x99;
    car.pos = {100, 200, 30};
    s.host_in.world_entities.push_back(WorldEntities{42, 1000, 0, 1, {car}});
    s.run(100);
    CHECK(s.host_in.world_entities.empty());  // sent once, not again every tick
    auto* w = Pair::last<ev::WorldEntitiesIn>(s.join_ev);
    CHECK(w && w->w.seq == 42 && w->w.entities.size() == 1 && w->w.entities[0] == car);
    CHECK_EQ(Pair::count<ev::WorldEntitiesIn>(s.join_ev), 1);
    CHECK_EQ(Pair::count<ev::WorldEntitiesIn>(s.host_ev), 0);

    // A v3 Rust joiner never gets them (it would not know kind 19).
    Net net;
    std::vector<std::vector<uint8_t>> out;
    Session host(SessionConfig{Role::Host, "tok", "Hosty", "x", std::nullopt}, net.sender(kHostAddr, &out));
    host.on_datagram(encode(pkt::Hello{kProtocolVersion, "x", "tok", "Rusty", 0}), kJoinAddr, 1'000'000);
    CHECK(host.peer() && !host.peer()->world_sync());
    out.clear();
    LocalTick in;
    in.game_live = true;
    in.world_entities.push_back(WorldEntities{1, 1, 0, 1, {car}});
    host.tick(1'100'000, in);
    for (const auto& d : out) {
        auto pk = decode(d);
        CHECK(pk.packet && !std::holds_alternative<WorldEntities>(*pk.packet));
    }
}
