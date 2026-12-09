#pragma once
// Shared traffic and pedestrians, the game side (rules in proto/world_sync.h).
//   Host:   WorldHost scans the game's spatial grids around both players 5 times a second and
//           hands the nearest ambient cars and people to the network thread.
//   Joiner: WorldMirror turns its own ambient spawning off while the host's stream is live,
//           removes its own ambient cars and people, and shows copies of the host's (cars
//           with a driver in the seat), moved along the host's positions.
// Everything here runs on the game script thread.
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "engine/spawner.h"
#include "proto/packet.h"
#include "proto/world_sync.h"
#include "rage/natives.h"

namespace coop::engine {

// Time spent in one part of the work, per call (logged with the census).
struct WorldProf {
    double sum_ms = 0, max_ms = 0;
    uint64_t n = 0;
    void add(double ms) {
        sum_ms += ms;
        max_ms = ms > max_ms ? ms : max_ms;
        ++n;
    }
    double avg() const { return n ? sum_ms / double(n) : 0.0; }
    void clear() { *this = WorldProf{}; }
};

// A player the host keeps traffic around (us, Player 2).
struct WorldPlayer {
    Vec3f pos{};
    bool in_vehicle = false;
};

class WorldHost {
public:
    WorldHost(const rage::NativeTable& n, uintptr_t base) : n_(n), base_(base) {}

    // Returns the packets of a new scan when it is time for one.
    std::optional<std::vector<WorldEntities>> tick(uint64_t now_ms, const std::vector<WorldPlayer>& players,
                                                   const std::vector<rage::Entity>& exclude,
                                                   std::vector<std::string>& events);
    void reset();
    size_t last_sent() const { return last_sent_; }
    // The world id a car was last sent under (a car we got into: the joiner has a copy).
    std::optional<uint16_t> world_id_of(rage::Entity veh) const;
    // Player 2 got into our traffic car `id`: the real car, kept by the game from now on
    // (its own driver gets out of the way).
    std::optional<rage::Entity> claim(uint16_t id);

private:
    const rage::NativeTable& n_;
    uintptr_t base_;
    world::IdMap ids_;
    world::VelocityTracker vel_;
    uint64_t last_scan_ms_ = 0, last_census_ms_ = 0;
    uint32_t seq_ = 0;
    std::vector<uint64_t> sent_ptrs_;  // entities in the last scan (kept steady)
    struct SentCar {
        rage::Entity handle{};
        uint64_t seen_ms = 0;
    };
    std::map<uint16_t, SentCar> sent_cars_;  // world id -> car, recently sent
    uint64_t claims_ = 0;
    size_t last_sent_ = 0;
    bool scan_failed_logged_ = false;
    WorldProf prof_, prof_grid_, prof_filter_, prof_pick_;
};

class WorldMirror {
public:
    WorldMirror(const rage::NativeTable& n, SpawnContext& ctx, uintptr_t base) : n_(n), ctx_(ctx), base_(base) {}

    void on_packet(const WorldEntities& p, uint64_t now_ms) { tracks_.apply(p, now_ms); last_packet_ms_ = now_ms; }
    // Every elected frame while connected to a host. `me_vehicle` is the car we sit in.
    void tick(uint64_t frame, uint64_t now_ms, rage::Entity me, const Vec3f& my_pos, rage::Entity me_vehicle,
              const std::vector<rage::Entity>& exclude, std::vector<std::string>& events);
    // Host gone / sync off: remove every copy (our own ambient population comes back by itself).
    void despawn_all(std::vector<std::string>& events);
    bool active() const { return active_; }
    size_t mirrors() const { return mirrors_.size(); }
    // Player 2 (the host) drives our copy of their traffic car `id`: it becomes Player 2's car.
    std::optional<rage::Entity> claim(uint16_t id);
    // The host's id for a copy we sit in, or got into before.
    std::optional<uint16_t> world_id_of(rage::Entity veh) const;

private:
    struct Mirror {
        rage::Entity ent{};
        uint8_t kind = kWorldVehicle;
        uint64_t model = 0;
        rage::Entity driver{};
        uint64_t driver_model = 0;
        bool taken = false;  // we got into it: it is ours now, not moved any more
        // walking
        bool moving = false;
        uint64_t last_task_frame = 0;
        Vec3f last_target{};
        uint64_t next_check_frame = 0;  // settled: left alone until this frame
    };
    struct Job {
        AsyncSpawnJob job;
        uint16_t id = 0;
        bool driver = false;
        uint8_t kind = kWorldVehicle;
    };

    void cull_ambient(const Vec3f& my_pos, rage::Entity me_vehicle, bool in_vehicle, bool vehicles,
                      const std::vector<rage::Entity>& exclude, std::vector<std::string>& events);
    void start_spawns(const Vec3f& my_pos);
    void tick_jobs(std::vector<std::string>& events);
    void move_vehicle(Mirror& m, const world::Track& t, uint64_t now_ms, uint64_t frame);
    void move_ped(Mirror& m, const world::Track& t, uint64_t now_ms, uint64_t frame);
    void delete_mirror(Mirror& m);
    bool is_ours(const rage::Entity& e) const;

    const rage::NativeTable& n_;
    SpawnContext& ctx_;
    uintptr_t base_;
    world::TrackTable tracks_;
    std::map<uint16_t, Mirror> mirrors_;
    std::array<Job, 3> jobs_{};
    std::map<uint16_t, uint64_t> retry_after_ms_;  // ids whose spawn failed
    // Copies whose host id went away, kept briefly: the host gives a re-created parked car a
    // new id, and the new id takes the copy over instead of a delete and a fresh spawn.
    struct Orphan {
        Mirror m;
        uint64_t until_ms = 0;
    };
    std::vector<Orphan> orphans_;
    uint64_t adopted_ = 0;
    std::vector<std::pair<rage::Entity, uint16_t>> taken_;  // copies we got into, by host id
    std::vector<uint16_t> claimed_;                          // ids handed to Player 2 (no new copy)
    uint64_t claimed_count_ = 0;
    uint64_t last_packet_ms_ = 0, last_census_ms_ = 0;
    bool active_ = false;
    uint64_t culled_ = 0, spawned_ = 0, spawn_failed_ = 0;
    WorldProf prof_total_, prof_cull_, prof_move_, prof_spawn_, prof_upkeep_;
};

}  // namespace coop::engine
