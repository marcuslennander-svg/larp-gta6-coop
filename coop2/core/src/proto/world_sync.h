#pragma once
// Shared traffic and pedestrians: the pure rules (no game calls), so they are unit-tested.
//
// Authority: the host's game owns every ambient car and person. Each scan the host picks the
// ones nearest to either player (round-robin, so one player far away doesn't starve the
// other), gives each a stable id and sends them in WorldEntities packets. The joiner turns
// its own ambient spawning off, removes its own ambient cars and people, and shows copies of
// the host's, moved along the host's positions. An id the host stops sending is removed
// after kTrackExpireMs.
#include <cstdint>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "proto/packet.h"

namespace coop::world {

constexpr float kBubbleRadiusM = 150.0f;   // host: around each player
constexpr float kSecondScanM = 90.0f;      // host: players further apart get a scan each
constexpr size_t kMaxVehicles = 24;
constexpr float kMovingWeight = 0.35f;   // a moving car 100 m away ranks like a parked one 35 m away
constexpr float kMovingSpeed = 1.0f;     // m/s
constexpr float kStickyWeight = 0.8f;    // already sent last scan: keeps the selection steady
constexpr uint64_t kForgetMs = 5000;     // host: an entity unseen this long loses its id
constexpr size_t kMaxPeds = 24;
constexpr uint64_t kScanIntervalMs = 200;  // host scans and sends 5 times a second
constexpr uint64_t kTrackExpireMs = 1500;  // joiner: unseen this long = gone
constexpr uint64_t kMaxExtrapolateMs = 400;
constexpr uint64_t kIdReuseMs = 10000;     // host: a released id waits this long
constexpr uint16_t kFirstHostId = 1, kLastHostId = 0x7FFF;

// Population type: bits 18..21 of the dword at entity+0xE8 (read by the game's own
// SET_ENTITY_AS_MISSION_ENTITY). 1..5 are the game's random/ambient types, 6 permanent,
// 7 mission (script-owned, like everything this mod spawns).
inline uint8_t pop_type_from_flags(uint32_t dword_e8) { return static_cast<uint8_t>((dword_e8 >> 18) & 0xF); }
inline bool is_ambient_pop(uint8_t pop) { return pop >= 1 && pop <= 5; }
// Moving enough that a copy has to follow it every frame.
inline bool is_moving(const Vec3f& v, float min_speed = 0.3f) { return v[0] * v[0] + v[1] * v[1] > min_speed * min_speed; }

// A car or person the host found, before it has an id.
struct Candidate {
    uint64_t key = 0;  // stable while the entity lives (its address in the game)
    uint8_t kind = kWorldVehicle;
    Vec3f pos{};
    // Distance multiplier: moving cars count as nearer (kMovingWeight) so parked ones
    // don't take the whole budget.
    float weight = 1.0f;
};

// Picks up to max_veh cars and max_ped people within `radius` of any player, nearest
// first, taking turns between the players. Returns indexes into `cands`.
std::vector<size_t> pick_nearest(const std::vector<Candidate>& cands, const std::vector<Vec3f>& players,
                                 float radius, size_t max_veh, size_t max_ped);

// Host: entity key -> id. Ids stay while the entity is sent; a key unseen for `forget_ms`
// loses its id, which is reused only after kIdReuseMs (so the joiner never confuses two
// entities). The same key with a different model is a new entity.
class IdMap {
public:
    std::optional<uint16_t> id_for(uint64_t key, uint64_t model, uint64_t now_ms);
    // Returns the ids released (the joiner removes them by timeout anyway).
    std::vector<uint16_t> forget_unseen(uint64_t now_ms, uint64_t forget_ms = kForgetMs);
    size_t size() const { return by_key_.size(); }

private:
    struct Slot {
        uint16_t id = 0;
        uint64_t model = 0;
        uint64_t seen_ms = 0;
    };
    std::optional<uint16_t> alloc(uint64_t now_ms);
    std::unordered_map<uint64_t, Slot> by_key_;
    std::vector<std::pair<uint16_t, uint64_t>> released_;  // id, released at
    std::vector<bool> used_ = std::vector<bool>(kLastHostId + 1, false);
    uint16_t next_ = kFirstHostId;
};

// Host: velocity from successive positions of the same key (there is no verified
// GET_ENTITY_VELOCITY). Smoothed; a jump over 60 m/s is a teleport and resets.
class VelocityTracker {
public:
    Vec3f update(uint64_t key, const Vec3f& pos, uint64_t now_ms);
    void forget_older_than(uint64_t now_ms, uint64_t age_ms);

private:
    struct Prev {
        Vec3f pos{}, vel{};
        uint64_t ms = 0;
    };
    std::unordered_map<uint64_t, Prev> prev_;
};

// Splits one scan into packets of at most kMaxWorldEntities each.
std::vector<WorldEntities> split_scan(const std::vector<WorldEntity>& ents, uint32_t seq, uint32_t tick_ms);

// Joiner: the host's entities as last heard.
struct Track {
    WorldEntity e;
    uint32_t seq = 0;
    uint64_t recv_ms = 0;
};

class TrackTable {
public:
    // Older scans than the newest seen for an id are ignored (UDP may reorder).
    void apply(const WorldEntities& p, uint64_t now_ms);
    // Removes and returns ids not heard of for kTrackExpireMs.
    std::vector<uint16_t> expire(uint64_t now_ms, uint64_t after_ms = kTrackExpireMs);
    void clear() { tracks_.clear(); }
    const std::map<uint16_t, Track>& tracks() const { return tracks_; }
    uint64_t packets() const { return packets_; }

private:
    std::map<uint16_t, Track> tracks_;
    uint64_t packets_ = 0;
};

// Where the host's entity is now: its last position moved on by its velocity for up to
// kMaxExtrapolateMs (a parked or slow entity stays put).
Vec3f predict(const Track& t, uint64_t now_ms);

}  // namespace coop::world
