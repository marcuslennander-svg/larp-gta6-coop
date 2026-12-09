// Wire compatibility with the Rust mod: decode Rust-written packets (tests/golden, written by
// tools/coop-src/crates/coop-proto/tests/golden.rs) and re-encode them byte for byte; plus the
// Rust packet tests ported one to one.
#include <filesystem>
#include <fstream>
#include <iterator>

#include "proto/hash.h"
#include "proto/packet.h"
#include "test.h"

using namespace coop;

namespace {

std::vector<uint8_t> read_golden(const char* name) {
    auto path = std::filesystem::path(COOP_GOLDEN_DIR) / (std::string(name) + ".bin");
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

template <class T>
const T* as(const DecodeResult& r) {
    return r.packet ? std::get_if<T>(&*r.packet) : nullptr;
}

std::vector<uint8_t> cut(const std::vector<uint8_t>& b, size_t drop) {
    return {b.begin(), b.end() - static_cast<ptrdiff_t>(drop)};
}

}  // namespace

TEST(golden_packets_from_rust_roundtrip_byte_for_byte) {
    const char* names[] = {"hello", "welcome", "ping", "player_state", "vehicle_state", "world_state",
                           "profile_sync", "outfit_sync", "peer_save_restore", "disconnect",
                           "cash_transfer", "save_chunk"};
    for (const char* n : names) {
        auto bytes = read_golden(n);
        CHECK(!bytes.empty());
        auto r = decode(bytes);
        if (!r) {
            std::printf("  %s: decode failed: %s\n", n, describe(r.error));
            CHECK(false);
            continue;
        }
        auto again = encode(*r.packet);
        if (again != bytes) std::printf("  %s: re-encoded bytes differ\n", n);
        CHECK(again == bytes);
    }
}

TEST(golden_values_decode_to_the_rust_fields) {
    auto ps = decode(read_golden("player_state"));
    auto* p = as<PlayerState>(ps);
    CHECK(p != nullptr);
    if (p) {
        CHECK_EQ(p->seq, 1234u);
        CHECK_EQ(p->pos[1], -5167.25f);
        CHECK_EQ(p->char_hash, kCharLucia);
        CHECK_EQ(p->model_key, model_key("player_story000_00"));
        CHECK_EQ(p->flags, FLAG_ON_FOOT | FLAG_SPRINTING);
    }
    auto hs = decode(read_golden("hello"));
    auto* h = as<pkt::Hello>(hs);
    CHECK(h && h->player_name == "Åsa Öberg");
    auto vs = decode(read_golden("vehicle_state"));
    auto* v = as<VehicleState>(vs);
    CHECK(v && v->seat_index == -1 && v->occupied && v->net_id == 0x80000001u);
    auto cs = decode(read_golden("cash_transfer"));
    auto* c = as<pkt::CashTransfer>(cs);
    CHECK(c && c->amount == -1000);
}

TEST(roundtrip_outfit_and_peer_save_restore) {
    std::vector<Packet> cases;
    cases.push_back(OutfitSync{kCharLucia, model_key("player_story000_00"), 0, {0x1A6C4856, 0x3FC7A60F, 0xCD71CB0D}});
    PeerSaveRestore r;
    r.wallet_cash = 7500; r.bank_cash = 45000; r.stash_cash = 2500; r.char_hash = kCharJason;
    r.model_key = model_key("player_story000_00"); r.worn_items = {0x1A6C4856, 0x3FC7A60F};
    r.personal_vehicle_key = model_key("comet7"); r.personal_vehicle_name = "comet7";
    r.weapon_loadout_idx = 2; r.storage_summary = "Heavy Weapons, Personal Stash"; r.has_last_pos = true;
    r.last_pos = {-2134.5f, -5544.0f, 5.3f}; r.last_heading = 1.25f; r.weapon_hash = 0x1B06D571;
    r.last_vehicle_key = model_key("comet7"); r.health = 150;
    cases.push_back(r);
    cases.push_back(pkt::NameUpdate{"ViceBoss"});
    cases.push_back(pkt::SaveRequest{3, "b99f876b74d4a77f", "coop-dev-1234"});
    cases.push_back(pkt::SaveInfo{true, 0xDEADBEEF01234567ULL, 1300000, 42, "ok"});
    cases.push_back(pkt::SaveChunkRequest{7, 4096});
    for (const auto& p : cases) {
        auto bytes = encode(p);
        CHECK(bytes.size() < 1024);
        auto d = decode(bytes);
        CHECK(d && *d.packet == p);
    }
    pkt::SaveChunk chunk{7, 2048, {}};
    for (size_t i = 0; i < kMaxSaveChunk; ++i) chunk.data.push_back(static_cast<uint8_t>(i));
    auto bytes = encode(chunk);
    CHECK(bytes.size() <= 1100);
    auto d = decode(bytes);
    CHECK(d && *d.packet == Packet(chunk));
}

TEST(peer_save_restore_tail_is_optional_both_ways) {
    PeerSaveRestore full;
    full.wallet_cash = 10; full.bank_cash = 20; full.char_hash = kCharLucia;
    full.personal_vehicle_name = "comet7"; full.has_last_pos = true; full.last_pos = {1, 2, 3};
    full.weapon_hash = 0xAABBCCDD; full.last_vehicle_key = 0x1122334455667788ULL; full.health = 140;
    auto bytes = encode(full);
    auto old = decode(cut(bytes, 14));
    auto* o = as<PeerSaveRestore>(old);
    CHECK(o && o->weapon_hash == 0 && o->last_vehicle_key == 0 && o->wallet_cash == 10 && o->last_pos[2] == 3.0f);
    auto v41 = decode(cut(bytes, 2));
    auto* m = as<PeerSaveRestore>(v41);
    CHECK(m && m->weapon_hash == 0xAABBCCDD && m->health == 0);
    auto now = decode(bytes);
    CHECK(now && *now.packet == Packet(full));
}

TEST(world_state_and_profile_tails_are_optional) {
    WorldState w{21, 5, 9, 0, 15, 5, 2026, 0x3EAC282A, 0xD74C17E3, 0x065B91AE, 5000};
    auto bytes = encode(w);
    auto d = decode(bytes);
    CHECK(d && *d.packet == Packet(w));
    auto no_weather = decode(cut(bytes, 6));
    auto* a = as<WorldState>(no_weather);
    CHECK(a && a->season == 0x3EAC282A && a->weather_next == 0 && a->weather_blend == 0);
    auto no_season = decode(cut(bytes, 14));
    auto* b = as<WorldState>(no_season);
    CHECK(b && b->day == 15 && b->month == 5 && b->year == 2026 && b->season == 0);
    auto no_date = decode(cut(bytes, 18));
    auto* c = as<WorldState>(no_date);
    CHECK(c && c->hour == 21 && c->minute == 5 && c->second == 9 && c->year == 0);

    ProfileSync p;
    p.wallet_cash = 5; p.storage_summary = "x"; p.health = 120; p.max_health = 170;
    auto pb = encode(p);
    auto pd = decode(pb);
    CHECK(pd && *pd.packet == Packet(p));
    auto old = decode(cut(pb, 4));
    auto* q = as<ProfileSync>(old);
    CHECK(q && q->wallet_cash == 5 && q->health == 0 && q->max_health == 0);
}

TEST(rejects_bad_input) {
    auto bytes = encode(pkt::SaveChunk{1, 0, {0, 0, 0, 0}});
    uint16_t big = 5000;
    std::memcpy(bytes.data() + 6 + 8 + 4, &big, 2);
    CHECK(!decode(bytes));
    CHECK(decode(std::vector<uint8_t>{'L', 'R', 'P'}).error == DecodeError::TooShort);
    auto ver = encode(pkt::Ping{1, 2});
    ver[4] = 4;
    auto vr = decode(ver);
    CHECK(!vr && vr.error == DecodeError::UnsupportedVersion && vr.detail == 4);
    auto kind = encode(pkt::Ping{1, 2});
    kind[5] = 99;
    CHECK(decode(kind).error == DecodeError::UnknownKind);
    // invalid UTF-8 in a string
    auto s = encode(pkt::Disconnect{"ab"});
    s[s.size() - 1] = 0xFF;
    CHECK(decode(s).error == DecodeError::InvalidUtf8);
    // truncated PlayerState
    auto ps = encode(PlayerState{});
    CHECK(decode(cut(ps, 1)).error == DecodeError::TooShort);
}

TEST(long_strings_are_cut_on_a_utf8_boundary) {
    std::string name(159, 'a');
    name += "Ö";  // 2 bytes straddling the 160-byte limit
    auto d = decode(encode(pkt::NameUpdate{name}));
    auto* n = as<pkt::NameUpdate>(d);
    CHECK(n && n->player_name == std::string(159, 'a'));
}
