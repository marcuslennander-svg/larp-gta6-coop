#pragma once
// Game-thread side of the mod: hooks a native the game's scripts call every frame,
// picks one script thread to run on, and runs the co-op frame there.
//
// Blueprint Part 1 wants our own dedicated script thread instead of riding along on a
// story script; until that is reverse-engineered and verified, this keeps the election
// the Rust mod proved in game (most-frequent caller of PLAYER_PED_ID over 60 frames).
#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "net/session.h"
#include "proto/config.h"
#include "rage/image.h"
#include "ui/menu.h"

namespace coop::engine {

// State the game thread publishes for the network thread and the overlay.
struct GameSnapshot {
    bool hook_installed = false;
    size_t natives_bound = 0;
    int64_t elected_thread = -1;
    uint64_t frames_run = 0;
    bool has_live_player = false;
    std::array<float, 3> local_pos{};
    float local_heading = 0;
    float local_speed = 0;
    uint64_t local_model_key = 0;
    bool local_in_vehicle = false;
    uint32_t local_char_hash = 0;  // Jason / Lucia when we are the story character
    std::optional<std::pair<int32_t, int32_t>> local_health;
    WorldState local_world;  // clock, date, season, weather as our game has them
    bool have_world = false;
    bool p2_ped_spawned = false, p2_veh_spawned = false;
    uint64_t p2_moves = 0, p2_rebuilds = 0;
    float p2_dist_m = -1;  // our player to Player 2's puppet
    bool personal_veh_spawned = false;
    uint32_t local_weapon_hash = 0;
    std::optional<VehicleState> local_vehicle;  // the car we sit in
    ProfileSync local_profile;  // our wallet, car and loadout (health filled in)
    // Joiner: our saved data is applied (or there was none), so our cash is our own now.
    bool restore_settled = false;
    // Shared traffic: host = entities in the last scan, joiner = copies shown (0 when off).
    size_t world_sent = 0, world_copies = 0;
    bool world_mirror_active = false;
};

struct InboundCash {
    uint32_t id = 0;
    int64_t amount = 0;
    std::string memo;
    uint32_t tries = 0;  // failed attempts to put it in our wallet
};
using OutboundCash = InboundCash;  // taken from our wallet, to send to the other player

// What the network thread hands the game thread (remote player, already played out).
struct RemoteView {
    bool peer_connected = false;
    std::string peer_name;
    std::optional<PlayerState> player;
    std::optional<VehicleState> vehicle;
    uint64_t sample_ms = 0;  // steady-clock ms when player/vehicle were played out
    std::optional<WorldState> host_world;  // joiner: host clock/weather to apply
    uint32_t host_world_seq = 0;
    std::optional<OutfitSync> outfit;  // their latest clothes
};

struct Shared {
    std::mutex mu;
    GameSnapshot game;
    RemoteView remote;
    std::vector<net::LocalFrame> local_frames;  // captured frames not yet sent (max 16)
    std::vector<std::string> events;  // log lines produced on the game thread
    // net -> game: saved data to apply (data, came from our local backup) and cash received
    std::optional<std::pair<PeerSaveRestore, bool>> pending_restore;
    std::vector<InboundCash> inbound_cash;
    bool start_fresh = false;  // joiner: the host has no save for us and we have no backup
    std::string toast;         // last short message for the overlay
    uint64_t toast_seq = 0;
    std::vector<ui::MenuCommand> engine_cmds;  // menu / hotkey commands for the game thread
    std::string player_name;                   // worker -> game: our name (profile file)
    std::vector<OutboundCash> outbound_cash;   // game -> net
    // game -> net: our clothes; dirty = send now instead of at the next heartbeat
    std::optional<OutfitSync> local_outfit;
    bool local_outfit_dirty = false;
    // game -> menu: our wardrobe (bumped seq = new list)
    std::vector<ui::WardrobeItem> wardrobe_items;
    uint64_t wardrobe_seq = 0;
    // Shared traffic and pedestrians
    bool world_sync_enabled = true;          // worker -> game (coop.ini world_sync)
    std::vector<WorldEntities> world_out;    // game -> net (host): the latest scan
    std::vector<WorldEntities> world_in;     // net -> game (joiner): received, not yet applied

    void push_event(std::string msg) {
        if (events.size() < 128) events.push_back(std::move(msg));
    }
    void set_toast(std::string msg) {
        toast = std::move(msg);
        ++toast_seq;
    }
};

Shared& shared();

// Scans natives and hooks PLAYER_PED_ID; returns the number of natives found, or an
// error message.
struct InstallResult {
    bool ok = false;
    size_t natives = 0;
    std::string error;
};
InstallResult install(const rage::GameImage& img, Role role, const std::string& player_name,
                      const std::filesystem::path& data_dir);
void uninstall();

// Called on the game thread after each captured frame (the net thread wakes and sends it).
void set_frame_listener(void (*fn)());

}  // namespace coop::engine
