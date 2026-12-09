#pragma once
// Player 2 in our world: their body (their Jason/Lucia when free in our save, else a ped of
// their model), their car, and moving both along the played-out remote state.
// Port of engine.rs sync_player2 / despawn_player2 and helpers (v4.1.4), with their clothes
// (wardrobe sync) put on their story character.
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "engine/spawner.h"
#include "proto/packet.h"
#include "proto/rules.h"
#include "rage/natives.h"

namespace coop::engine {

// A map blip of `style`/`icon` that follows `e` (replaces the one in `slot`).
void attach_blip(const rage::NativeTable& n, int32_t& slot, rage::Entity e, rage::Vec3 pos, const char* style,
                 const char* icon, bool pulse);

class Player2 {
public:
    Player2(const rage::NativeTable& n, SpawnContext& ctx) : n_(n), ctx_(ctx) {}

    // Once per elected game frame while a peer is connected and we have a live player.
    // `outfit` is their latest clothes, if known.
    void update(rage::Entity me, uint32_t local_char_hash, uint64_t frame, const PlayerState* rp,
                const VehicleState* rv, const OutfitSync* outfit, std::vector<std::string>& events);
    // Peer gone: remove what we spawned (never the car we are sitting in).
    void despawn(std::vector<std::string>& events);
    // Lets go of the puppet: deletes a spawned ped, re-parks our own story ped if the puppet
    // was wearing it, and leaves a story protagonist to the game.
    void release_ped();
    // Our story ped while we play an NPC (parked, hidden); the puppet may wear it.
    void set_parked_story_ped(rage::Entity e) { parked_story_ = e; }

    // The id to send for the car we sit in (our copy of P2's car names THEIR car).
    uint32_t vehicle_net_id_for(rage::Entity veh);
    // Gives one of our cars a fixed id (a shared traffic car: kVehIdWorldBase + world id).
    void name_my_vehicle(rage::Entity veh, uint32_t id);
    // Our cars Player 2 knows by id (kept out of the traffic stream).
    std::vector<rage::Entity> my_vehicles() const;
    // Finds the car behind a shared traffic id (host: the real car; joiner: our copy, handed
    // over to Player 2). Unset: shared cars are spawned like any other.
    using WorldCarLookup = std::function<std::optional<rage::Entity>(uint16_t world_id)>;
    void set_world_car_lookup(WorldCarLookup f) { world_car_lookup_ = std::move(f); }
    void prune_my_vehicle_ids();

    bool ped_alive() const;
    bool veh_alive() const;
    rage::Entity vehicle() const { return veh_; }  // our copy of Player 2's car
    rage::Entity ped() const { return ped_; }
    // Their character / model has held long enough to act on (last frame's update).
    bool ident_stable() const { return ident_stable_; }
    uint64_t rebuilds() const { return rebuilds_; }
    uint64_t moves() const { return moves_; }
    std::optional<rage::Vec3> ped_pos() const;

private:
    struct Body {
        bool perschar = false;
        uint32_t char_hash = 0;
        uint64_t model = 0;
        bool operator==(const Body&) const = default;
        std::string describe() const;
    };
    struct PerscharJob {
        uint32_t char_hash = 0;
        rage::Entity pc{};
        uint32_t frames = 0;
        // Claiming them, or rebuilding them so new clothes show (despawn, then respawn).
        enum class Stage { Claim, WaitDespawn, WaitRespawn } stage = Stage::Claim;
    };

    Body current_body() const;
    Body desired_body(const PlayerState& rp, uint32_t local_char_hash, uint64_t frame);
    void tick_perschar_job(rage::Entity me, const PlayerState* rp, std::vector<std::string>& events);
    void apply_outfit(const OutfitSync& o, std::vector<std::string>& events);
    void set_pinned(bool pin);
    std::optional<int> pick_seat(rage::Entity veh, int wanted) const;
    void drive_toward(rage::Entity veh, const VehicleState& rv) const;
    void adopt_ped(rage::Entity ped, const PlayerState* rp);
    uint32_t my_vehicle_id(rage::Entity veh);
    std::optional<rage::Entity> my_vehicle_by_id(uint32_t id);
    void attach_blip(int32_t& slot, rage::Entity e, rage::Vec3 pos, const char* style, const char* icon,
                     bool pulse) const;
    void move_on_foot(const PlayerState& rp, uint64_t frame);

    const rage::NativeTable& n_;
    SpawnContext& ctx_;

    // body
    rage::Entity ped_{};
    int32_t ped_blip_ = 0;
    bool is_perschar_ = false;
    uint32_t perschar_hash_ = 0;
    uint64_t requested_model_ = 0;
    std::optional<PerscharJob> perschar_job_;
    AsyncSpawnJob ped_spawner_;
    uint32_t ped_spawn_cooldown_ = 0;
    std::optional<std::pair<uint32_t, uint64_t>> perschar_unavail_;  // (char, frame)
    bool same_char_notified_ = false;
    Debounce<std::pair<uint32_t, uint64_t>> ident_;
    bool ident_stable_ = false;
    rage::Entity parked_story_{};
    std::optional<OutfitSync> last_applied_outfit_;

    // movement
    uint32_t last_weapon_ = 0;
    bool last_moving_ = false;
    std::optional<std::array<float, 3>> last_task_target_;
    uint64_t last_task_frame_ = 0;
    float last_blend_ = 0;
    bool pinned_ = false;
    std::optional<uint64_t> exit_frame_;

    // car
    rage::Entity veh_{};
    int32_t veh_blip_ = 0;
    uint64_t veh_model_ = 0;
    uint32_t veh_remote_id_ = 0, veh_pending_id_ = 0;
    uint64_t veh_pending_model_ = 0;
    AsyncSpawnJob veh_spawner_;
    uint32_t veh_spawn_cooldown_ = 0;

    // our own cars' ids
    std::vector<std::pair<rage::Entity, uint32_t>> my_veh_ids_;
    uint32_t next_my_veh_id_ = kVehIdFirst;
    WorldCarLookup world_car_lookup_;

    uint64_t rebuilds_ = 0, moves_ = 0;
};

}  // namespace coop::engine
