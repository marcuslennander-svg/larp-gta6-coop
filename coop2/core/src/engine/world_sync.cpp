#include "engine/world_sync.h"

#include <algorithm>
#include <cmath>

#include "proto/playout.h"
#include "rage/world_scan.h"
#include "util/log.h"

namespace coop::engine {
namespace {

using rage::Entity;
using rage::ScanHit;
using rage::Vec3;

constexpr int kScanMax = 64;               // per kind and centre
constexpr float kMirrorRangeM = 220.0f;    // joiner: copies only this close to us
constexpr float kCullRadiusM = 220.0f;     // joiner: our own ambient entities removed this close
constexpr int kCullPerPass = 10;
constexpr uint64_t kCullEveryFrames = 10;     // alternating cars and people
constexpr uint64_t kUpkeepEveryFrames = 15;   // gone/too-far check of our copies
constexpr uint64_t kSettledFrames = 20;       // a parked copy that sits right is left alone this long
constexpr uint64_t kLiveMs = 3000;         // joiner: host stream counts as live this long
constexpr uint64_t kCensusMs = 10000;
constexpr uint64_t kRetryMs = 5000;
// Density globals the THIS_FRAME natives write (read-back in the census).
constexpr uint32_t kPedDensityRva = 0x06DD5880, kScenarioARva = 0x06DD5888, kScenarioBRva = 0x06DD588C,
                   kRandomVehRva = 0x0A4A7D14, kParkedVehRva = 0x0A4A7D20;

ScanHit g_hits[kScanMax];

float dist3(const Vec3f& a, const Vec3f& b) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool contains(const std::vector<Entity>& v, const Entity& e) {
    return std::find(v.begin(), v.end(), e) != v.end();
}

std::string pop_histogram(const std::array<int, 16>& h) {
    std::string s;
    for (int i = 0; i < 16; ++i)
        if (h[size_t(i)]) s += log::format("%s%d:%d", s.empty() ? "" : " ", i, h[size_t(i)]);
    return s.empty() ? "-" : s;
}

using PClock = std::chrono::steady_clock;
double ms_since(PClock::time_point t0) {
    return std::chrono::duration<double, std::milli>(PClock::now() - t0).count();
}

std::string prof_text(const char* name, WorldProf& p) {
    std::string s = log::format("%s avg=%.2f max=%.2f", name, p.avg(), p.max_ms);
    p.clear();
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------
// host

void WorldHost::reset() {
    ids_ = world::IdMap{};
    vel_ = world::VelocityTracker{};
    last_sent_ = 0;
    sent_ptrs_.clear();
    sent_cars_.clear();
}

std::optional<uint16_t> WorldHost::world_id_of(Entity veh) const {
    if (!veh.valid()) return std::nullopt;
    for (const auto& [id, c] : sent_cars_)
        if (c.handle == veh) return id;
    return std::nullopt;
}

std::optional<Entity> WorldHost::claim(uint16_t id) {
    auto it = sent_cars_.find(id);
    if (it == sent_cars_.end() || !n_.does_entity_exist(it->second.handle)) return std::nullopt;
    const Entity car = it->second.handle;
    sent_cars_.erase(it);
    ++claims_;
    n_.set_entity_as_mission_entity(car);  // Player 2 drives it now: the game must not remove it
    const Entity driver = n_.get_ped_in_vehicle_seat(car, -1);
    if (driver.valid() && driver != n_.player_ped_id()) n_.delete_ped(driver);
    return car;
}

std::optional<std::vector<WorldEntities>> WorldHost::tick(uint64_t now_ms, const std::vector<WorldPlayer>& players,
                                                          const std::vector<Entity>& exclude,
                                                          std::vector<std::string>& events) {
    if (players.empty() || now_ms - last_scan_ms_ < world::kScanIntervalMs) return std::nullopt;
    last_scan_ms_ = now_ms;
    const auto t0 = PClock::now();

    // Scan around us, and around Player 2 too when they are far enough away to need it.
    std::vector<Vec3f> centres{players[0].pos};
    for (size_t i = 1; i < players.size(); ++i)
        if (dist3(players[i].pos, players[0].pos) > world::kSecondScanM) centres.push_back(players[i].pos);

    struct Found {
        ScanHit hit;
        uint8_t kind;
    };
    std::vector<Found> found;
    std::array<int, 16> pops{};
    int scanned = 0;
    bool failed = false;
    for (const auto& c : centres) {
        for (bool vehicles : {true, false}) {
            int n = rage::scan_entities(base_, vehicles, Vec3::of(c), world::kBubbleRadiusM, g_hits, kScanMax);
            if (n < 0) {
                failed = true;
                continue;
            }
            for (int i = 0; i < n; ++i) {
                const ScanHit& h = g_hits[i];
                ++pops[world::pop_type_from_flags(h.flags_e8)];
                ++scanned;
                bool dup = false;
                for (const auto& f : found) dup = dup || f.hit.ptr == h.ptr;
                if (!dup) found.push_back({h, vehicles ? kWorldVehicle : kWorldPed});
            }
        }
    }
    if (failed && !scan_failed_logged_) {
        scan_failed_logged_ = true;
        events.push_back("WORLD host: the game's entity grid could not be read - traffic is not shared");
    }

    // Ambient only, nothing of ours or a player's, no dead people. People sitting in cars
    // aren't sent on their own: they ride along as their car's driver (GET_PED_IN_VEHICLE_SEAT
    // -1 found almost no ambient drivers in game, so the car is found from the person).
    prof_grid_.add(ms_since(t0));
    const auto t_filter = PClock::now();
    std::vector<world::Candidate> cands;
    std::vector<const Found*> cand_src;
    std::vector<Vec3f> cand_vel;
    std::vector<std::pair<Entity, uint64_t>> drivers;  // car -> model of a person in it
    for (const auto& f : found) {
        if (!world::is_ambient_pop(world::pop_type_from_flags(f.hit.flags_e8))) continue;
        if (contains(exclude, f.hit.handle)) continue;
        if (f.kind == kWorldPed && n_.is_ped_in_any_vehicle(f.hit.handle)) {
            Entity car = n_.get_vehicle_ped_is_using(f.hit.handle);
            if (car.valid())
                if (uint64_t m = n_.get_entity_model(f.hit.handle)) drivers.push_back({car, m});
            continue;
        }
        auto p = n_.get_entity_coords(f.hit.handle);
        if (!p) continue;
        Vec3f pos = p->arr();
        bool near_player_car = false;
        for (const auto& pl : players)
            if (f.kind == kWorldVehicle && pl.in_vehicle && dist3(pos, pl.pos) < 3.0f) near_player_car = true;
        if (near_player_car) continue;  // a player's own car (sent as their vehicle already)
        if (f.kind == kWorldPed) {
            auto hp = n_.get_entity_health(f.hit.handle);
            if (hp && hp->first <= 0) continue;
        }
        Vec3f vel = vel_.update(f.hit.ptr, pos, now_ms);
        world::Candidate c{f.hit.ptr, f.kind, pos};
        if (f.kind == kWorldVehicle && std::sqrt(vel[0] * vel[0] + vel[1] * vel[1]) > world::kMovingSpeed)
            c.weight = world::kMovingWeight;
        if (std::find(sent_ptrs_.begin(), sent_ptrs_.end(), f.hit.ptr) != sent_ptrs_.end()) c.weight *= world::kStickyWeight;
        cands.push_back(c);
        cand_src.push_back(&f);
        cand_vel.push_back(vel);
    }
    std::vector<Vec3f> player_pos;
    for (const auto& pl : players) player_pos.push_back(pl.pos);
    auto picked = world::pick_nearest(cands, player_pos, world::kBubbleRadiusM, world::kMaxVehicles, world::kMaxPeds);

    prof_filter_.add(ms_since(t_filter));
    const auto t_pick = PClock::now();
    std::vector<WorldEntity> ents;
    std::vector<uint64_t> sent_now;
    int moving = 0;
    for (size_t i : picked) {
        const Found& f = *cand_src[i];
        WorldEntity e;
        e.kind = f.kind;
        e.model_key = n_.get_entity_model(f.hit.handle);
        if (!e.model_key) continue;
        auto id = ids_.id_for(f.hit.ptr, e.model_key, now_ms);
        if (!id) continue;
        e.id = *id;
        e.pos = cands[i].pos;
        e.vel = cand_vel[i];
        e.heading = n_.get_entity_heading(f.hit.handle);
        if (f.kind == kWorldVehicle) {
            moving += cands[i].weight < world::kStickyWeight;
            for (const auto& [car, model] : drivers)
                if (car == f.hit.handle) {
                    e.flags |= kWorldHasDriver;
                    e.driver_model = model;
                    break;
                }
        }
        if (f.kind == kWorldVehicle) sent_cars_[e.id] = {f.hit.handle, now_ms};
        ents.push_back(e);
        sent_now.push_back(f.hit.ptr);
    }
    // A moving car whose driver we couldn't find still gets someone at the wheel on the
    // joiner: a person model the host's game has streamed here (one of the people sent).
    uint64_t stand_in = 0;
    for (const auto& e : ents)
        if (e.kind == kWorldPed) {
            stand_in = e.model_key;
            break;
        }
    int stand_ins = 0;
    for (auto& e : ents)
        if (e.kind == kWorldVehicle && !(e.flags & kWorldHasDriver) && stand_in &&
            std::sqrt(e.vel[0] * e.vel[0] + e.vel[1] * e.vel[1]) > world::kMovingSpeed) {
            e.flags |= kWorldHasDriver;
            e.driver_model = stand_in;
            ++stand_ins;
        }
    prof_pick_.add(ms_since(t_pick));
    sent_ptrs_ = std::move(sent_now);
    ids_.forget_unseen(now_ms);
    std::erase_if(sent_cars_, [&](const auto& p) { return now_ms - p.second.seen_ms > 5000; });
    vel_.forget_older_than(now_ms, 5000);
    last_sent_ = ents.size();
    prof_.add(ms_since(t0));

    if (now_ms - last_census_ms_ >= kCensusMs) {
        last_census_ms_ = now_ms;
        int veh = 0, with_driver = 0;
        for (const auto& e : ents) {
            veh += e.kind == kWorldVehicle;
            with_driver += (e.flags & kWorldHasDriver) != 0;
        }
        // Is our own ped among the hits (handles comparable), and what population type is it?
        // Which seats of a moving car answer GET_PED_IN_VEHICLE_SEAT (seat -1 found almost no
        // ambient drivers): research for the driver lookup.
        std::string seats = "-";
        for (size_t i : picked) {
            const Found& f = *cand_src[i];
            if (f.kind != kWorldVehicle || cands[i].weight >= world::kStickyWeight) continue;
            seats.clear();
            for (int s = -2; s <= 3; ++s) {
                Entity p = n_.get_ped_in_vehicle_seat(f.hit.handle, s);
                seats += log::format("%s%d:%s", seats.empty() ? "" : " ", s, p.valid() ? "ped" : "-");
            }
            break;
        }
        std::string self = "no";
        for (const auto& f : found)
            if (!exclude.empty() && f.hit.handle == exclude[0])
                self = log::format("yes pop=%u type=%u", world::pop_type_from_flags(f.hit.flags_e8), f.hit.type);
        events.push_back(log::format(
            "WORLD host: scan centres=%zu hits=%d unique=%zu ambient=%zu riding=%zu sent=%zu (cars=%d moving=%d with driver=%d, people=%zu) "
            "stand_in_drivers=%d moving_car_seats=[%s] ids=%zu pops=[%s] self_hit=%s p2_took=%llu",
            centres.size(), scanned, found.size(), cands.size(), drivers.size(), ents.size(), veh, moving, with_driver,
            ents.size() - size_t(veh), stand_ins, seats.c_str(),
            ids_.size(), pop_histogram(pops).c_str(), self.c_str(), (unsigned long long)claims_));
        const unsigned long long scans = prof_.n;
        const std::string scan = prof_text("scan", prof_) + " | " + prof_text("grid", prof_grid_) + " | " +
                                 prof_text("filter", prof_filter_) + " | " + prof_text("pick", prof_pick_);
        events.push_back(log::format("WORLD host perf (ms per scan, %llu scans): %s", scans, scan.c_str()));
        const rage::ScanStats st = rage::scan_stats_take();
        events.push_back(log::format("WORLD grid calls=%llu query=%.1f ms (%.2f each) after=%.1f ms (%.2f each) raw_hits=%.0f each",
                                     (unsigned long long)st.calls, st.query_ms, st.calls ? st.query_ms / double(st.calls) : 0.0,
                                     st.loop_ms, st.calls ? st.loop_ms / double(st.calls) : 0.0,
                                     st.calls ? double(st.raw) / double(st.calls) : 0.0));
    }
    return world::split_scan(ents, ++seq_, static_cast<uint32_t>(now_ms));
}

// ---------------------------------------------------------------------------------------
// joiner

bool WorldMirror::is_ours(const Entity& e) const {
    for (const auto& [id, m] : mirrors_)
        if (m.ent == e || m.driver == e) return true;
    for (const auto& o : orphans_)
        if (o.m.ent == e || o.m.driver == e) return true;
    return false;
}

std::optional<Entity> WorldMirror::claim(uint16_t id) {
    auto it = mirrors_.find(id);
    if (it == mirrors_.end() || it->second.kind != kWorldVehicle || it->second.taken) return std::nullopt;
    if (!n_.does_entity_exist(it->second.ent)) return std::nullopt;
    Mirror& m = it->second;
    if (m.driver.valid() && n_.does_entity_exist(m.driver)) n_.delete_ped(m.driver);  // the host drives it now
    const Entity car = m.ent;
    mirrors_.erase(it);
    claimed_.push_back(id);
    ++claimed_count_;
    return car;
}

std::optional<uint16_t> WorldMirror::world_id_of(Entity veh) const {
    if (!veh.valid()) return std::nullopt;
    for (const auto& [e, id] : taken_)
        if (e == veh) return id;
    for (const auto& [id, m] : mirrors_)
        if (m.ent == veh) return id;
    return std::nullopt;
}

void WorldMirror::delete_mirror(Mirror& m) {
    if (m.driver.valid() && n_.does_entity_exist(m.driver)) n_.delete_ped(m.driver);
    if (!m.taken && m.ent.valid() && n_.does_entity_exist(m.ent)) {
        if (m.kind == kWorldVehicle) n_.delete_vehicle(m.ent);
        else n_.delete_ped(m.ent);
    }
    m = Mirror{};
}

void WorldMirror::despawn_all(std::vector<std::string>& events) {
    if (!active_ && mirrors_.empty()) return;
    size_t n = mirrors_.size() + orphans_.size();
    for (auto& [id, m] : mirrors_) delete_mirror(m);
    mirrors_.clear();
    for (auto& o : orphans_) delete_mirror(o.m);
    orphans_.clear();
    tracks_.clear();
    claimed_.clear();
    retry_after_ms_.clear();
    if (active_) events.push_back(log::format("WORLD join: host traffic stream ended - removed %zu copies, own traffic back on", n));
    active_ = false;
}

void WorldMirror::cull_ambient(const Vec3f& my_pos, Entity me_vehicle, bool in_vehicle, bool vehicles, const std::vector<Entity>& exclude,
                               std::vector<std::string>& events) {
    int deleted = 0;
    {
        int n = rage::scan_entities(base_, vehicles, Vec3::of(my_pos), kCullRadiusM, g_hits, kScanMax);
        for (int i = n - 1; i >= 0 && deleted < kCullPerPass; --i) {  // furthest first: less pop-in near us
            const ScanHit& h = g_hits[i];
            if (!world::is_ambient_pop(world::pop_type_from_flags(h.flags_e8))) continue;
            if (h.handle == me_vehicle || contains(exclude, h.handle) || is_ours(h.handle)) continue;
            if (vehicles && in_vehicle && h.dist2 < 4.0f * 4.0f) continue;  // the car we sit in
            if (vehicles) n_.delete_vehicle(h.handle);
            else n_.delete_ped(h.handle);
            ++deleted;
        }
    }
    culled_ += uint64_t(deleted);
    (void)events;
}

void WorldMirror::start_spawns(const Vec3f& my_pos) {
    // A new id for a car or person we still have a copy of (same model, same spot): take the
    // copy over instead of spawning another.
    for (const auto& [id, t] : tracks_.tracks()) {
        if (mirrors_.count(id) || orphans_.empty()) continue;
        for (auto o = orphans_.begin(); o != orphans_.end(); ++o) {
            if (o->m.kind != t.e.kind || o->m.model != t.e.model_key) continue;
            auto c = n_.get_entity_coords(o->m.ent);
            if (!c || dist3(c->arr(), t.e.pos) > (t.e.kind == kWorldVehicle ? 3.0f : 2.0f)) continue;
            mirrors_.emplace(id, o->m);
            orphans_.erase(o);
            ++adopted_;
            break;
        }
    }
    // Nearest missing ones first.
    std::vector<std::pair<float, uint16_t>> want;
    for (const auto& [id, t] : tracks_.tracks()) {
        if (mirrors_.count(id) || std::find(claimed_.begin(), claimed_.end(), id) != claimed_.end()) continue;
        float d = dist3(t.e.pos, my_pos);
        if (d > kMirrorRangeM) continue;
        bool busy = false;
        for (const auto& j : jobs_) busy = busy || (j.job.busy() && j.id == id);
        if (busy) continue;
        want.push_back({d, id});
    }
    // Drivers for copies that have their car.
    std::vector<uint16_t> want_driver;
    for (const auto& [id, m] : mirrors_)
        if (m.kind == kWorldVehicle && !m.taken && m.driver_model && !m.driver.valid()) {
            bool busy = false;
            for (const auto& j : jobs_) busy = busy || (j.job.busy() && j.id == id && j.driver);
            if (!busy) want_driver.push_back(id);
        }
    std::sort(want.begin(), want.end());
    size_t wi = 0, di = 0;
    for (auto& j : jobs_) {
        if (j.job.busy()) continue;
        // Alternate: a missing car or person, then a missing driver.
        if (di < want_driver.size() && (wi >= want.size() || di < wi)) {
            uint16_t id = want_driver[di++];
            const auto& m = mirrors_.at(id);
            auto vp = n_.get_entity_coords(m.ent);
            if (!vp) continue;
            j.id = id;
            j.driver = true;
            j.kind = kWorldPed;
            j.job.start(n_, SpawnKind::Ped, m.driver_model, 0, Vec3{vp->x, vp->y, vp->z + 2.0f, 0}, 0);
        } else if (wi < want.size()) {
            uint16_t id = want[wi++].second;
            auto r = retry_after_ms_.find(id);
            const auto& t = tracks_.tracks().at(id);
            if (r != retry_after_ms_.end() && t.recv_ms < r->second) continue;
            j.id = id;
            j.driver = false;
            j.kind = t.e.kind;
            j.job.start(n_, t.e.kind == kWorldVehicle ? SpawnKind::Vehicle : SpawnKind::Ped, t.e.model_key, 0,
                        Vec3::of(t.e.pos), t.e.heading);
        }
    }
}

void WorldMirror::tick_jobs(std::vector<std::string>& events) {
    for (auto& j : jobs_) {
        if (!j.job.busy()) continue;
        SpawnOutcome o = j.job.tick(ctx_, n_);
        if (o.state == SpawnOutcome::State::Pending) continue;
        if (o.state == SpawnOutcome::State::Failed) {
            ++spawn_failed_;
            retry_after_ms_[j.id] = last_packet_ms_ + kRetryMs;
            if (spawn_failed_ <= 5)
                events.push_back(log::format("WORLD join: copy #%u (%s) failed: %s", j.id, j.driver ? "driver" : "entity",
                                             o.error.c_str()));
            continue;
        }
        ++spawned_;
        const Entity e = o.entity;
        auto t = tracks_.tracks().find(j.id);
        if (j.driver) {
            auto m = mirrors_.find(j.id);
            if (m == mirrors_.end() || t == tracks_.tracks().end() || m->second.driver.valid()) {
                n_.delete_ped(e);  // its car went away meanwhile
                continue;
            }
            n_.harden_puppet_ped(e);
            n_.set_ped_into_vehicle(e, m->second.ent, -1);
            m->second.driver = e;
            continue;
        }
        if (t == tracks_.tracks().end() || mirrors_.count(j.id)) {
            // The host's entity is gone already (or a copy exists): remove this one.
            if (j.kind == kWorldVehicle) n_.delete_vehicle(e);
            else n_.delete_ped(e);
            continue;
        }
        Mirror m;
        m.ent = e;
        m.kind = t->second.e.kind;
        m.model = o.model_key;
        if (m.kind == kWorldVehicle) {
            n_.setup_vehicle(e);
            if (t->second.e.flags & kWorldHasDriver) m.driver_model = t->second.e.driver_model;
        } else {
            n_.harden_puppet_ped(e);
        }
        n_.set_entity_coords_no_offset(e, Vec3::of(world::predict(t->second, last_packet_ms_)));
        n_.set_entity_heading(e, t->second.e.heading);
        mirrors_.emplace(j.id, m);
    }
}

void WorldMirror::move_vehicle(Mirror& m, const world::Track& t, uint64_t now_ms, uint64_t frame) {
    const Vec3f target = world::predict(t, now_ms);
    auto c = n_.get_entity_coords(m.ent);
    if (!c) return;
    const Vec3f cur = c->arr();
    const auto& v = t.e.vel;
    const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1]);
    const float dist = dist3(cur, target);
    if (dist > std::min(10.0f + speed * 0.25f, 25.0f)) {
        n_.set_entity_coords_no_offset(m.ent, Vec3::of(target));
        n_.set_entity_heading(m.ent, t.e.heading);
        n_.set_entity_velocity(m.ent, Vec3::of(v));
    } else if (speed < 0.3f && dist < 1.0f) {
        n_.set_entity_velocity(m.ent, Vec3{});
        n_.set_entity_heading(m.ent, lerp_angle_rad(n_.get_entity_heading(m.ent), t.e.heading, 0.3f));
        m.next_check_frame = frame + kSettledFrames;
    } else {
        // The host's velocity plus a pull toward where it is (as Player 2's car).
        float corr[3] = {(target[0] - cur[0]) * 2.5f, (target[1] - cur[1]) * 2.5f,
                         std::clamp(target[2] - cur[2], -2.0f, 2.0f) * 1.5f};
        float cxy = std::sqrt(corr[0] * corr[0] + corr[1] * corr[1]);
        if (cxy > 6.0f) {
            corr[0] *= 6.0f / cxy;
            corr[1] *= 6.0f / cxy;
        }
        n_.set_entity_velocity(m.ent, Vec3::of({v[0] + corr[0], v[1] + corr[1], v[2] + corr[2]}));
        n_.set_entity_heading(m.ent, lerp_angle_rad(n_.get_entity_heading(m.ent), t.e.heading, 0.4f));
    }
}

void WorldMirror::move_ped(Mirror& m, const world::Track& t, uint64_t now_ms, uint64_t frame) {
    const Vec3f target = world::predict(t, now_ms);
    auto c = n_.get_entity_coords(m.ent);
    if (!c) return;
    const Vec3f cur = c->arr();
    const float dx = target[0] - cur[0], dy = target[1] - cur[1], dz = target[2] - cur[2];
    const float dist_xy = std::sqrt(dx * dx + dy * dy);
    const auto& v = t.e.vel;
    const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1]);
    if (dist_xy > 8.0f || std::fabs(dz) > 3.0f) {
        n_.clear_ped_tasks_immediately(m.ent);
        n_.set_entity_coords_no_offset(m.ent, Vec3::of(target));
        n_.set_entity_heading(m.ent, t.e.heading);
        m.moving = false;
    } else if (speed > 0.25f || dist_xy > 0.6f) {
        // Walk (or run) toward a point a little ahead of the host's ped.
        float dirx = speed > 0.25f ? v[0] / speed : dx / std::max(dist_xy, 0.01f);
        float diry = speed > 0.25f ? v[1] / speed : dy / std::max(dist_xy, 0.01f);
        float lead = std::clamp(speed * 0.5f + 1.0f, 1.0f, 3.0f);
        Vec3f look{target[0] + dirx * lead, target[1] + diry * lead, target[2]};
        float blend = speed > 4.4f ? 3.0f : speed > 2.2f ? 2.0f : 1.0f;
        if (dist_xy > 2.5f) blend = std::max(blend, 2.0f);
        if (!m.moving || (frame - m.last_task_frame >= 10 && dist3(look, m.last_target) > 0.5f)) {
            n_.task_go_straight_to_coord(m.ent, Vec3::of(look), blend, t.e.heading);
            m.moving = true;
            m.last_task_frame = frame;
            m.last_target = look;
        }
        if (dist_xy > 1.2f) n_.set_entity_velocity(m.ent, Vec3::of({v[0] + dx * 1.5f, v[1] + dy * 1.5f, 0.0f}));
    } else if (m.moving) {
        n_.clear_ped_tasks_immediately(m.ent);
        m.moving = false;
        n_.set_entity_heading(m.ent, t.e.heading);
    } else {
        m.next_check_frame = frame + 10;  // standing where the host's is: look again later
    }
}

void WorldMirror::tick(uint64_t frame, uint64_t now_ms, Entity me, const Vec3f& my_pos, Entity me_vehicle,
                       const std::vector<Entity>& exclude, std::vector<std::string>& events) {
    const bool live = last_packet_ms_ && now_ms - last_packet_ms_ < kLiveMs;
    if (!live) {
        if (active_) despawn_all(events);
        return;
    }
    if (!active_) {
        active_ = true;
        events.push_back("WORLD join: host traffic stream live - own ambient traffic off, showing the host's");
    }
    // Census read-back first: what the density globals hold before we set them this frame.
    if (now_ms - last_census_ms_ >= kCensusMs) {
        last_census_ms_ = now_ms;
        int veh = 0, ped = 0, drivers = 0, taken = 0;
        for (const auto& [id, m] : mirrors_) {
            veh += m.kind == kWorldVehicle;
            ped += m.kind == kWorldPed;
            drivers += m.driver.valid();
            taken += m.taken;
        }
        // Ambient ones of our own still around us.
        std::array<int, 16> pops{};
        int own = 0;
        for (bool vehicles : {true, false}) {
            int n = rage::scan_entities(base_, vehicles, Vec3::of(my_pos), kCullRadiusM, g_hits, kScanMax);
            for (int i = 0; i < n; ++i) {
                uint8_t p = world::pop_type_from_flags(g_hits[i].flags_e8);
                ++pops[p];
                own += world::is_ambient_pop(p) && !is_ours(g_hits[i].handle);
            }
        }
        events.push_back(log::format(
            "WORLD join: tracks=%zu copies=%zu (cars=%d drivers=%d people=%d taken=%d) spawned=%llu adopted=%llu p2_took=%llu failed=%llu culled=%llu "
            "own_ambient_left=%d pops=[%s] density=[ped %.2f scenA %.2f scenB %.2f randVeh %.2f parked %.2f] packets=%llu",
            tracks_.tracks().size(), mirrors_.size(), veh, drivers, ped, taken, (unsigned long long)spawned_,
            (unsigned long long)adopted_, (unsigned long long)claimed_count_,
            (unsigned long long)spawn_failed_, (unsigned long long)culled_, own, pop_histogram(pops).c_str(),
            rage::read_image_float(base_, kPedDensityRva), rage::read_image_float(base_, kScenarioARva),
            rage::read_image_float(base_, kScenarioBRva), rage::read_image_float(base_, kRandomVehRva),
            rage::read_image_float(base_, kParkedVehRva), (unsigned long long)tracks_.packets()));
        // How far each copy is from where the host says it is now (moving ones separately).
        float err_sum[2] = {0, 0}, err_max[2] = {0, 0};
        int err_n[2] = {0, 0}, mov_n = 0;
        float mov_sum = 0, mov_max = 0;
        for (const auto& [id, m] : mirrors_) {
            auto t = tracks_.tracks().find(id);
            if (m.taken || t == tracks_.tracks().end()) continue;
            auto c = n_.get_entity_coords(m.ent);
            if (!c) continue;
            const float d = dist3(c->arr(), world::predict(t->second, now_ms));
            const int k = m.kind == kWorldVehicle ? 0 : 1;
            err_sum[k] += d;
            err_max[k] = std::max(err_max[k], d);
            ++err_n[k];
            const Vec3f& v = t->second.e.vel;
            if (std::sqrt(v[0] * v[0] + v[1] * v[1]) > world::kMovingSpeed) {
                mov_sum += d;
                mov_max = std::max(mov_max, d);
                ++mov_n;
            }
        }
        auto avg = [](float s, int n) { return n ? s / float(n) : 0.0f; };
        events.push_back(log::format(
            "WORLD join: position error cars avg=%.2f max=%.2f m, people avg=%.2f max=%.2f m, moving (%d) avg=%.2f max=%.2f m",
            avg(err_sum[0], err_n[0]), err_max[0], avg(err_sum[1], err_n[1]), err_max[1], mov_n, avg(mov_sum, mov_n), mov_max));
        const unsigned long long frames = prof_total_.n;
        const std::string a = prof_text("total", prof_total_), b = prof_text("cull", prof_cull_),
                          c = prof_text("move", prof_move_), d = prof_text("spawn", prof_spawn_),
                          e = prof_text("upkeep", prof_upkeep_);
        events.push_back(log::format("WORLD join perf (ms per frame, %llu frames): %s | %s | %s | %s | %s", frames, a.c_str(),
                                     b.c_str(), c.c_str(), d.c_str(), e.c_str()));
    }
    const auto t_total = PClock::now();
    n_.suppress_ambient_population_this_frame();

    const bool in_vehicle = me_vehicle.valid();
    if (frame % kCullEveryFrames == 0) {
        const auto t = PClock::now();
        cull_ambient(my_pos, me_vehicle, in_vehicle, (frame / kCullEveryFrames) % 2 == 0, exclude, events);
        prof_cull_.add(ms_since(t));
    }

    const auto t_upkeep = PClock::now();
    for (uint16_t id : tracks_.expire(now_ms)) {
        std::erase(claimed_, id);
        auto it = mirrors_.find(id);
        if (it != mirrors_.end()) {
            if (it->second.taken) {
                mirrors_.erase(it);
            } else {
                orphans_.push_back({it->second, now_ms + 2500});
                mirrors_.erase(it);
            }
        }
        retry_after_ms_.erase(id);
    }
    for (auto o = orphans_.begin(); o != orphans_.end();) {
        if (now_ms >= o->until_ms) {
            delete_mirror(o->m);
            o = orphans_.erase(o);
        } else {
            ++o;
        }
    }
    // Copies we can no longer find (the game removed them) or too far from us now.
    for (auto it = mirrors_.begin(); frame % kUpkeepEveryFrames == 0 && it != mirrors_.end();) {
        auto t = tracks_.tracks().find(it->first);
        bool gone = !n_.does_entity_exist(it->second.ent);
        bool too_far = t != tracks_.tracks().end() && dist3(t->second.e.pos, my_pos) > kMirrorRangeM + 30.0f;
        if (gone || too_far) {
            if (gone) it->second.ent = Entity{};
            delete_mirror(it->second);
            it = mirrors_.erase(it);
        } else {
            ++it;
        }
    }

    prof_upkeep_.add(ms_since(t_upkeep));

    const auto t_spawn = PClock::now();
    tick_jobs(events);
    start_spawns(my_pos);
    prof_spawn_.add(ms_since(t_spawn));

    const auto t_move = PClock::now();
    for (auto& [id, m] : mirrors_) {
        if (m.taken) continue;
        if (frame < m.next_check_frame && m.kind == kWorldVehicle) {
            // A settled parked copy is left alone until the host's car moves.
            auto t = tracks_.tracks().find(id);
            if (t != tracks_.tracks().end() && !world::is_moving(t->second.e.vel)) continue;
        }
        if (m.kind == kWorldVehicle && in_vehicle && m.ent == me_vehicle) {
            // We got into the host's car: it is ours from now on.
            m.taken = true;
            taken_.push_back({m.ent, id});
            if (taken_.size() > 16) taken_.erase(taken_.begin());
            if (m.driver.valid() && n_.does_entity_exist(m.driver)) n_.delete_ped(m.driver);
            m.driver = Entity{};
            events.push_back(log::format("WORLD join: we took copy #%u - it stays with us", id));
            continue;
        }
        auto t = tracks_.tracks().find(id);
        if (t == tracks_.tracks().end()) continue;
        if (m.kind == kWorldVehicle) move_vehicle(m, t->second, now_ms, frame);
        else if ((frame + id) % 2 == 0 && (frame >= m.next_check_frame || world::is_moving(t->second.e.vel)))
            move_ped(m, t->second, now_ms, frame);
    }
    prof_move_.add(ms_since(t_move));
    prof_total_.add(ms_since(t_total));
    (void)me;
}

}  // namespace coop::engine
