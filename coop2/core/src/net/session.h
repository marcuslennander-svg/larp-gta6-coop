#pragma once
// Co-op session: handshake, ping, state streaming, timeouts and host-side saves for one
// peer. Port of the Rust worker loop (coop-mod lib.rs) with the blueprint's changes:
//   - events (cash, save restore, renames) go over the reliable channel when both
//     sides are Co-op 2.0 (kCapReliable); v3 Rust peers get the old unreliable packets;
//   - remote state goes through the adaptive PlayoutBuffer.
// No sockets, threads or game calls in here: the caller passes datagrams in, gives a
// send function, and calls tick(). That keeps all of it unit-testable.
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "net/addr.h"
#include "proto/config.h"
#include "proto/packet.h"
#include "proto/peer_store.h"
#include "proto/playout.h"
#include "proto/reliable.h"

namespace coop::net {

using SendFn = std::function<bool(std::span<const uint8_t>, const Addr&)>;

constexpr uint32_t kOurCaps = kCapReliable | kCapWorldSync;
constexpr uint64_t kHelloIntervalMs = 1500;
constexpr uint64_t kPingIntervalMs = 1000;
constexpr uint64_t kPeerTimeoutMs = 10000;
constexpr uint64_t kKeepAliveMs = 250;
constexpr uint64_t kProfileIntervalMs = 2000;
constexpr uint64_t kOutfitHeartbeatMs = 3000;
constexpr uint64_t kWorldIntervalMs = 1000;
constexpr uint64_t kHostSaveFlushMs = 3000;
constexpr uint64_t kRestoreFallbackMs = 8000;
constexpr uint64_t kJoinerBackupMs = 10000;
// A Hello from the connected peer this long after connecting means it restarted.
constexpr uint64_t kRehelloResetMs = 3000;
constexpr float kHostSaveMoveM = 25.0f;

struct SessionConfig {
    Role role = Role::Host;
    std::string token;
    std::string player_name;
    std::string game_hash = "pending";
    std::optional<Addr> join_target;  // joiner only
};

struct LocalFrame {
    PlayerState player;
    std::optional<VehicleState> vehicle;
    uint64_t capture_ms = 0;
};

// What the game side handed over since the last tick.
struct LocalTick {
    std::vector<LocalFrame> frames;           // only frames the game actually captured
    PlayerState idle;                         // sent before the first real frame
    ProfileSync profile;
    std::optional<OutfitSync> outfit;         // current outfit, if known
    bool outfit_dirty = false;
    bool game_live = false;                   // a live local player exists
    bool restore_settled = false;             // joiner: our saved data is applied (or none)
    std::optional<WorldState> world;          // host: clock / date / weather to share
    std::optional<PeerSaveRestore> own_backup;  // joiner: our state in host-save form
    std::vector<WorldEntities> world_entities;  // host: the latest traffic/pedestrian scan
};

namespace ev {
struct Connected { std::string name; Addr addr; uint32_t caps = 0; bool restored = false; };
struct Disconnected { std::string name; std::string reason; };
struct Rejected { std::string reason; };
struct CashIn { uint32_t id = 0; int64_t amount = 0; std::string memo; };
struct CashAcked { uint32_t id = 0; bool accepted = false; };
struct Restore { PeerSaveRestore data; bool from_backup = false; };
struct StartFresh {};
struct Renamed { std::string old_name, new_name; };
struct World { WorldState w; };
struct WorldEntitiesIn { WorldEntities w; };
struct Log { LogLevel level = LogLevel::Info; std::string text; };
}  // namespace ev

using Event = std::variant<ev::Connected, ev::Disconnected, ev::Rejected, ev::CashIn, ev::CashAcked,
                           ev::Restore, ev::StartFresh, ev::Renamed, ev::World, ev::WorldEntitiesIn, ev::Log>;

struct Peer {
    Addr addr;
    std::string name, game_hash;
    uint32_t caps = 0;  // agreed (ours & theirs)
    uint64_t last_rx_ms = 0, connected_ms = 0;
    std::optional<float> rtt_ms;
    uint64_t rx = 0, tx = 0;
    std::optional<VehicleState> last_vehicle;
    std::optional<ProfileSync> last_profile;
    std::optional<OutfitSync> last_outfit;
    uint32_t last_char_hash = 0;
    std::set<uint32_t> seen_transfers;
    // host: live record of this peer's progress (peers\<name>.ini)
    PeerSaveRestore host_save;
    bool host_save_dirty = false;
    uint64_t last_flush_ms = 0;
    Vec3f flushed_pos{};
    // joiner
    bool restore_received = false, restore_fallback_done = false;
    ReliableChannel rel;
    bool reliable() const { return (caps & kCapReliable) != 0; }
    bool world_sync() const { return (caps & kCapWorldSync) != 0; }
};

class Session {
public:
    Session(SessionConfig cfg, SendFn send, const PeerStore* host_store = nullptr,
            const PeerStore* joiner_backup = nullptr);

    void on_datagram(std::span<const uint8_t> data, const Addr& src, uint64_t now_us);
    void tick(uint64_t now_us, LocalTick& in);

    void send_cash(uint32_t id, int64_t amount, std::string memo);
    void set_player_name(std::string name);
    void disconnect(const std::string& reason);  // tells the peer, flushes the save, closes
    void resync();                               // drop buffered remote state
    bool save_peer_now();

    std::vector<Event> drain_events();
    std::optional<PlayerState> sample_player(uint64_t now_ms);
    std::optional<VehicleState> sample_vehicle(uint64_t now_ms);

    const Peer* peer() const { return peer_ ? &*peer_ : nullptr; }
    const PlayerPlayout& player_playout() const { return player_buf_; }
    const VehiclePlayout& vehicle_playout() const { return vehicle_buf_; }
    const SessionConfig& config() const { return cfg_; }
    void set_game_hash(std::string h) { cfg_.game_hash = std::move(h); }

private:
    void handle(Packet&& p, const Addr& src, uint64_t now_ms, uint64_t now_us);
    void on_hello(pkt::Hello&& h, const Addr& src, uint64_t now_ms);
    void on_welcome(pkt::Welcome&& w, const Addr& src, uint64_t now_ms);
    void send_raw(const Packet& p, const Addr& to);
    void send_event(const Packet& p);  // reliable when the peer supports it
    void send_state(const PlayerState& ps, const std::optional<VehicleState>& vs, uint32_t seq);
    void flush_host_save(const char* why);
    void drop_peer(const std::string& reason);
    void log(LogLevel l, std::string s) { events_.push_back(ev::Log{l, std::move(s)}); }

    SessionConfig cfg_;
    SendFn send_;
    const PeerStore* host_store_;
    const PeerStore* joiner_backup_;
    std::optional<Peer> peer_;
    PlayerPlayout player_buf_;
    VehiclePlayout vehicle_buf_;
    std::vector<Event> events_;

    uint64_t last_hello_ms_ = 0, last_ping_ms_ = 0, last_state_ms_ = 0, last_profile_ms_ = 0,
             last_outfit_ms_ = 0, last_world_ms_ = 0, last_backup_ms_ = 0;
    bool sent_hello_ = false, closed_ = false;
    uint32_t state_seq_ = 0, ping_seq_ = 0;
    std::optional<std::pair<PlayerState, std::optional<VehicleState>>> last_sent_;
};

}  // namespace coop::net
