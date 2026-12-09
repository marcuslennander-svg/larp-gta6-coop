// Shared traffic and pedestrians: selection, ids, velocity, packets, joiner tracks.
#include <cmath>

#include "proto/packet.h"
#include "proto/world_sync.h"
#include "test.h"

using namespace coop;
using namespace coop::world;

namespace {

Candidate cand(uint64_t key, uint8_t kind, float x, float y = 0) { return Candidate{key, kind, {x, y, 0}}; }

bool has(const std::vector<size_t>& v, size_t i) {
    for (size_t x : v)
        if (x == i) return true;
    return false;
}

}  // namespace

TEST(pick_nearest_respects_radius_budget_and_kind) {
    std::vector<Candidate> c{cand(1, kWorldVehicle, 10), cand(2, kWorldVehicle, 50), cand(3, kWorldVehicle, 200),
                             cand(4, kWorldPed, 5), cand(5, kWorldPed, 30), cand(6, kWorldVehicle, 20)};
    auto p = pick_nearest(c, {{0, 0, 0}}, 150, 2, 5);
    CHECK_EQ(p.size(), 4u);  // two nearest cars (10 m, 20 m) and both people
    CHECK(has(p, 0) && has(p, 5) && !has(p, 1) && !has(p, 2));
    CHECK(has(p, 3) && has(p, 4));
    CHECK(pick_nearest(c, {}, 150, 9, 9).empty());
}

TEST(pick_nearest_takes_turns_between_far_apart_players) {
    // Ten cars around player A, three around player B 1 km away; budget 6.
    std::vector<Candidate> c;
    for (int i = 0; i < 10; ++i) c.push_back(cand(100 + i, kWorldVehicle, float(i * 5)));
    for (int i = 0; i < 3; ++i) c.push_back(cand(200 + i, kWorldVehicle, 1000.0f + float(i * 5)));
    auto p = pick_nearest(c, {{0, 0, 0}, {1000, 0, 0}}, 150, 6, 0);
    CHECK_EQ(p.size(), 6u);
    int near_b = 0;
    for (size_t i : p) near_b += c[i].pos[0] >= 1000.0f;
    CHECK_EQ(near_b, 3);  // B's three cars are not starved by A's ten
    // Close together: one entity is picked once even though both players see it.
    auto q = pick_nearest(c, {{0, 0, 0}, {1, 0, 0}}, 150, 20, 0);
    CHECK_EQ(q.size(), 10u);
}

TEST(id_map_keeps_ids_and_delays_reuse) {
    IdMap m;
    auto a = m.id_for(0xA, 1, 0), b = m.id_for(0xB, 1, 0);
    CHECK(a && b && *a != *b && *a >= kFirstHostId && *b <= kLastHostId);
    CHECK(m.id_for(0xA, 1, 100) == a);  // same entity, same id
    auto a2 = m.id_for(0xA, 2, 200);    // same address, new model: a new entity
    CHECK(a2 && *a2 != *a);
    // B unseen for 2 s is forgotten; its id is not handed out again for kIdReuseMs.
    m.id_for(0xA, 2, 2100);
    auto gone = m.forget_unseen(2200, 2000);
    CHECK(gone.size() == 1 && gone[0] == *b);
    for (int i = 0; i < 50; ++i) {
        auto x = m.id_for(0x1000 + i, 1, 2300);
        CHECK(x && *x != *b && *x != *a);
    }
}

TEST(id_map_wraps_and_reuses_after_the_wait) {
    IdMap m;
    uint64_t t = 0;
    // Fill every id, release them all, wait, and they come back.
    for (uint32_t i = 0; i < kLastHostId; ++i) CHECK(m.id_for(i, 1, t).has_value());
    CHECK(!m.id_for(0xFFFFFF, 1, t).has_value());  // full
    m.forget_unseen(t + 2000, 2000);
    CHECK(!m.id_for(0xFFFFFF, 1, t + 2001).has_value());  // still cooling down
    CHECK(m.id_for(0xFFFFFF, 1, t + 2000 + kIdReuseMs).has_value());
}

TEST(velocity_tracker_smooths_and_resets_on_teleport) {
    VelocityTracker v;
    CHECK(v.update(1, {0, 0, 0}, 1000) == Vec3f{});
    Vec3f a{};
    for (int i = 1; i <= 10; ++i) a = v.update(1, {float(i) * 2.0f, 0, 0}, 1000 + uint64_t(i) * 200);  // 10 m/s
    CHECK(std::fabs(a[0] - 10.0f) < 0.2f && std::fabs(a[1]) < 0.01f);
    auto t = v.update(1, {5000, 0, 0}, 3200);  // 2.5 km in 200 ms: a teleport
    CHECK(t == Vec3f{});
    v.forget_older_than(10000, 1000);
    CHECK(v.update(1, {0, 0, 0}, 10000) == Vec3f{});  // forgotten: starts again
}

TEST(world_entities_round_trip_and_split) {
    std::vector<WorldEntity> ents;
    for (uint16_t i = 1; i <= 60; ++i) {
        WorldEntity e;
        e.id = i;
        e.kind = i % 2 ? kWorldVehicle : kWorldPed;
        e.model_key = 0xABCDEF0000000000ull + i;
        e.pos = {float(i), -float(i), 12.5f};
        e.vel = {1, 2, 3};
        e.heading = 1.25f;
        if (i % 3 == 0 && e.kind == kWorldVehicle) {
            e.flags = kWorldHasDriver;
            e.driver_model = 0x5555;
        }
        ents.push_back(e);
    }
    auto parts = split_scan(ents, 9, 1234);
    CHECK_EQ(parts.size(), 3u);  // 26 + 26 + 8
    size_t total = 0;
    for (const auto& p : parts) {
        auto bytes = encode(p);
        CHECK(bytes.size() <= 1300);
        CHECK_EQ(bytes[5], 21);  // kind byte
        auto back = decode(bytes);
        CHECK(back.packet && std::get<WorldEntities>(*back.packet) == p);
        CHECK(p.parts == 3 && p.seq == 9);
        total += p.entities.size();
    }
    CHECK_EQ(total, 60u);
    CHECK_EQ(split_scan({}, 1, 1).size(), 1u);  // an empty scan still says "nothing here"
    // A forged count over the cap is refused.
    auto bytes = encode(parts[0]);
    bytes[6 + 10] = 200;
    CHECK(!decode(bytes).packet);
}

TEST(track_table_ignores_older_scans_and_expires) {
    TrackTable t;
    WorldEntity e;
    e.id = 5;
    e.pos = {1, 0, 0};
    t.apply(WorldEntities{10, 0, 0, 1, {e}}, 1000);
    e.pos = {2, 0, 0};
    t.apply(WorldEntities{9, 0, 0, 1, {e}}, 1100);  // older scan arrives late
    CHECK(t.tracks().at(5).e.pos[0] == 1.0f && t.tracks().at(5).seq == 10);
    e.pos = {3, 0, 0};
    t.apply(WorldEntities{11, 0, 0, 1, {e}}, 1200);
    CHECK(t.tracks().at(5).e.pos[0] == 3.0f);
    WorldEntity bad;
    bad.id = 0x8000;  // joiner range: never from the host
    t.apply(WorldEntities{12, 0, 0, 1, {bad}}, 1300);
    CHECK_EQ(t.tracks().size(), 1u);
    CHECK(t.expire(2600).empty());
    auto gone = t.expire(2700);
    CHECK(gone.size() == 1 && gone[0] == 5 && t.tracks().empty());
}

TEST(predict_moves_along_velocity_with_a_cap) {
    Track t;
    t.e.pos = {0, 0, 0};
    t.e.vel = {10, 0, 0};
    t.recv_ms = 1000;
    CHECK(std::fabs(predict(t, 1100)[0] - 1.0f) < 1e-4f);
    CHECK(std::fabs(predict(t, 5000)[0] - 4.0f) < 1e-4f);  // capped at 400 ms
    t.e.vel = {0.01f, 0, 0};
    CHECK(predict(t, 1500)[0] == 0.0f);  // parked stays put
}

TEST(pop_type_bits) {
    CHECK_EQ(pop_type_from_flags(5u << 18), 5);
    CHECK_EQ(pop_type_from_flags(0xFFC3FFFFu | (7u << 18)), 7);
    CHECK(is_ambient_pop(1) && is_ambient_pop(5) && !is_ambient_pop(0) && !is_ambient_pop(6) && !is_ambient_pop(7));
}

TEST(moving_cars_rank_before_nearer_parked_ones) {
    // Five parked cars at 10..50 m, one moving car at 80 m (ranks like 28 m); budget 3.
    std::vector<Candidate> c;
    for (int i = 0; i < 5; ++i) c.push_back(cand(i, kWorldVehicle, 10.0f + float(i) * 10.0f));
    Candidate moving = cand(99, kWorldVehicle, 80.0f);
    moving.weight = kMovingWeight;
    c.push_back(moving);
    auto p = pick_nearest(c, {{0, 0, 0}}, 150, 3, 0);
    CHECK_EQ(p.size(), 3u);
    CHECK(has(p, 0) && has(p, 1) && has(p, 5) && !has(p, 2));
    // The radius still counts real distance.
    c[5].pos = {160, 0, 0};
    auto q = pick_nearest(c, {{0, 0, 0}}, 150, 3, 0);
    CHECK(!has(q, 5));
}
