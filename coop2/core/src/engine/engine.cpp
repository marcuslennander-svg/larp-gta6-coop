#include "engine/engine.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "engine/player2.h"
#include "engine/world_sync.h"
#include "engine/spawner.h"
#include "proto/hash.h"
#include "proto/local_profile.h"
#include "proto/rules.h"
#include "proto/world.h"
#include "rage/natives.h"
#include "rage/seh.h"
#include "rage/wallet.h"
#include "rage/wardrobe.h"
#include "util/log.h"

namespace coop::engine {
namespace {

using rage::Entity;
using rage::NativeContext;
using rage::NativeTable;

constexpr int64_t kElectFrames = 60;
constexpr int64_t kLostFrames = 90;

struct SeenThread {
    int64_t id, frames, last;
};

// How long received saved data may wait for the host's character to be known (frames).
constexpr uint64_t kRestoreWaitFrames = 150;
// Joiner on the host's protagonist: how often to retry moving off it (frames).
constexpr uint64_t kCharLockRetryFrames = 300;
// Restored health / cash wait this long for the restore's character switch (frames).
constexpr uint64_t kPendingApplyFrames = 400;
// Cash the game would not take is tried again this often (frames).
constexpr uint64_t kCashRetryFrames = 300;
// After a switch, keep the new player ped at the switch spot this long (frames).
constexpr uint32_t kPlaceFrames = 90;
// ...but only put them back this many times: more means the story itself holds them.
constexpr uint32_t kPlaceMaxMoves = 3;

// Our own character change in progress (port of engine.rs LocalCharJob).
struct CharJob {
    enum class Kind { Story, Npc, Clothes } kind = Kind::Story;
    uint32_t char_hash = 0;
    Entity pc{};
    std::array<float, 3> pos{};
    float heading = 0;
    Entity temp{};  // Clothes: stand-in ped we play while the story ped is rebuilt
    int stage = 0;  // Clothes: 0 spawning stand-in, 1 waiting despawn, 2 waiting respawn
    uint32_t frames = 0;
    std::string label;  // Npc
};

struct PendingRestore {
    PeerSaveRestore data;
    bool from_backup = false;
    uint64_t received_frame = 0;
};

class Runtime {
public:
    Runtime(NativeTable natives, Role role, uintptr_t base, size_t size, std::string player_name,
            std::filesystem::path data_dir)
        : natives_(std::move(natives)),
          role_(role),
          base_(base),
          spawn_ctx_(base, size),
          p2_(natives_, spawn_ctx_),
          world_host_(natives_, base),
          world_mirror_(natives_, spawn_ctx_, base),
          player_name_(player_name),
          data_dir_(data_dir) {
        // A car of the host's traffic that Player 2 gets into is the one car both games know.
        if (role_ == Role::Host)
            p2_.set_world_car_lookup([this](uint16_t id) { return world_host_.claim(id); });
        else
            p2_.set_world_car_lookup([this](uint16_t id) { return world_mirror_.claim(id); });
        profile_.load_or_create(data_dir, player_name);
        pending_events_.push_back(log::format("Co-op profile %s: Wallet=$%lld Bank=$%lld Car='%s'",
                                              profile_.path().string().c_str(),
                                              static_cast<long long>(profile_.get().last_wallet_cash),
                                              static_cast<long long>(profile_.get().last_bank_cash),
                                              profile_.get().personal_vehicle_name.c_str()));
    }

    void on_hook_entry();

private:
    bool elect(int64_t frame, int64_t thread);
    void on_elected_frame();
    uint32_t detect_story_char(Entity ped) const;
    void run_player2(Entity me, bool live, uint64_t capture_ms);
    // Shared traffic and pedestrians (host scans, joiner shows the host's).
    void run_world_sync(Entity me, bool live, bool in_vehicle, const std::array<float, 3>& pos, uint64_t now);
    // Saved data and cash from the other player (port of engine.rs steps 3 and 4).
    struct Local;
    void run_saves(const Local& l, std::optional<std::pair<PeerSaveRestore, bool>> restore,
                   std::vector<InboundCash> cash, bool start_fresh);
    void apply_restore(const PeerSaveRestore& r, bool from_backup, const Local& l);
    void apply_saved_health(Entity ped, uint16_t saved);
    void toast(std::string msg);
    // F5 menu / hotkey commands that act on the game (port of engine.rs handle_engine_cmd).
    struct Local {
        Entity me;
        bool live = false, in_vehicle = false;
        std::array<float, 3> pos{};
        float heading = 0;
        uint64_t model_key = 0;
    };
    void run_command(const ui::MenuCommand& c, const Local& l);
    void summon_personal_vehicle(const Local& l);
    void tick_personal_vehicle(const Local& l);
    // Character switch, character lock and clothes (port of engine.rs).
    std::string host_label() const;
    bool story_char_taken_by_host(uint32_t char_hash) const;
    void start_switch_story(uint32_t char_hash, const std::array<float, 3>& pos, float heading);
    void start_switch_npc(size_t idx, const Local& l);
    void start_clothes_rebuild(uint32_t char_hash, const std::array<float, 3>& pos, float heading);
    void restore_story_char(const Local& l);
    void toggle_wardrobe_item(size_t idx, const Local& l);
    bool tick_char_job(const Local& l);  // true when our look changed (send it now)
    void run_pending_apply();
    void run_char_lock(const Local& l);
    void run_place();
    void run_world();  // joiner: the host's clock, date, season and weather
    void place_at(const std::array<float, 3>& pos, float heading) { place_ = Place{pos, heading, kPlaceFrames, 0}; }
    void warn_unset_balances(const std::array<int64_t, 3>& want, const rage::WalletBalances& got);
    void set_wardrobe(int32_t inv, std::vector<WardrobeEntry> entries);
    void capture_outfit(Entity ped, uint64_t model_key, bool log_change);

    NativeTable natives_;
    Role role_;
    uintptr_t base_;
    SpawnContext spawn_ctx_;
    Player2 p2_;
    WorldHost world_host_;
    WorldMirror world_mirror_;
    bool world_sync_enabled_ = true;
    std::vector<WorldEntities> world_in_;
    std::optional<std::vector<WorldEntities>> world_out_;
    LocalProfileFile profile_;
    std::optional<PendingRestore> pending_restore_;
    std::optional<std::string> restore_applied_for_;  // host whose save we applied this session
    bool restore_settled_ = false;
    std::optional<std::string> pending_toast_;
    std::vector<InboundCash> waiting_cash_;
    std::string player_name_;
    std::filesystem::path data_dir_;
    std::vector<OutboundCash> outbound_cash_;
    uint32_t next_transfer_id_ = 1;
    Entity personal_veh_{};
    int32_t personal_veh_blip_ = 0;
    AsyncSpawnJob personal_veh_spawner_;
    RemoteView remote_;                   // last copy from the net thread
    std::vector<std::string> pending_events_;
    int64_t last_frame_ = -1;
    int64_t elect_start_ = -1;
    int64_t chosen_thread_ = -1;
    int64_t chosen_seen_ = -1;
    std::vector<SeenThread> seen_;
    bool elected_logged_ = false;
    bool first_hook_logged_ = false;
    uint64_t frames_run_ = 0;
    // local capture (port of engine.rs step 1)
    std::optional<std::array<float, 3>> prev_pos_;
    std::optional<double> prev_time_s_;
    std::array<float, 3> smooth_vel_{};
    std::optional<float> prev_veh_heading_;
    uint32_t char_hash_ = 0;
    WorldState world_{};
    bool have_world_ = false;
    // character & clothes
    std::optional<CharJob> char_job_;
    Entity saved_story_ped_{};    // our story ped, parked while we play an NPC
    Entity borrowed_npc_ped_{};   // the NPC we play
    AsyncSpawnJob local_npc_spawner_;
    int32_t wardrobe_inv_ = 0;
    std::vector<WardrobeEntry> wardrobe_;
    bool wardrobe_changed_ = false;
    std::optional<OutfitSync> last_outfit_;
    bool outfit_dirty_ = false;
    std::optional<uint32_t> wardrobe_diag_for_;  // character whose empty wardrobe we explained
    struct PendingApply {
        uint32_t char_hash = 0;
        uint64_t at = 0;
    };
    std::optional<std::pair<uint16_t, PendingApply>> pending_health_;
    std::optional<std::pair<std::array<int64_t, 3>, PendingApply>> pending_balances_;
    std::optional<uint64_t> char_lock_last_frame_;
    struct Place {
        std::array<float, 3> pos{};
        float heading = 0;
        uint32_t frames = 0, moves = 0;
    };
    std::optional<Place> place_;
    uint64_t cash_retry_frame_ = 0;
    uint32_t cash_retry_char_ = 0;
    // host world (joiner)
    uint32_t last_host_world_seq_ = 0;
    bool clock_synced_once_ = false;
    uint64_t last_date_set_frame_ = 0, last_season_set_frame_ = 0, last_weather_set_frame_ = 0;
    std::pair<uint32_t, uint32_t> weather_miss_pair_{};
    int weather_miss_count_ = 0;
    std::pair<uint32_t, uint32_t> weather_logged_{};
};

double now_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

uint64_t now_ms() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

constexpr float kPi = 3.14159265358979f;
constexpr float kTau = 6.28318530717959f;

Shared g_shared;
std::atomic<bool> g_ticking{false};
std::atomic<uintptr_t> g_orig_player_ped_id{0};
std::atomic<uintptr_t> g_hook_target{0};
std::mutex g_runtime_mu;
std::unique_ptr<Runtime> g_runtime;
std::atomic<void (*)()> g_frame_listener{nullptr};

void hk_player_ped_id(NativeContext* ctx) {
    bool expected = false;
    if (ctx && ctx->argc >= 0 && g_ticking.compare_exchange_strong(expected, true)) {
        if (g_runtime_mu.try_lock()) {
            if (g_runtime) g_runtime->on_hook_entry();
            g_runtime_mu.unlock();
        }
        g_ticking.store(false);
    }
    if (auto orig = g_orig_player_ped_id.load()) reinterpret_cast<rage::NativeHandler>(orig)(ctx);
}

void Runtime::on_hook_entry() {
    int64_t frame = natives_.get_frame_count();
    if (frame <= 0 || frame == last_frame_) return;
    if (!first_hook_logged_) {
        std::unique_lock lk(g_shared.mu, std::try_to_lock);
        if (lk) {
            first_hook_logged_ = true;
            g_shared.push_event(log::format(
                "Game scripts started (game frame %lld). Picking the script thread to run co-op on...",
                static_cast<long long>(frame)));
        }
    }
    int64_t thread = natives_.get_id_of_this_thread();
    if (thread <= 0 || !elect(frame, thread)) return;
    last_frame_ = frame;
    ++frames_run_;
    on_elected_frame();
}

bool Runtime::elect(int64_t frame, int64_t thread) {
    if (chosen_thread_ >= 0) {
        if (thread == chosen_thread_) {
            chosen_seen_ = frame;
            return true;
        }
        if (frame - chosen_seen_ < kLostFrames) return false;
        chosen_thread_ = -1;
        elect_start_ = -1;
        elected_logged_ = false;
    }
    if (elect_start_ < 0) {
        elect_start_ = frame;
        seen_.clear();
    }
    auto it = std::find_if(seen_.begin(), seen_.end(), [&](const SeenThread& s) { return s.id == thread; });
    if (it != seen_.end()) {
        if (it->last != frame) {
            ++it->frames;
            it->last = frame;
        }
    } else {
        seen_.push_back({thread, 1, frame});
    }
    if (frame - elect_start_ < kElectFrames || seen_.empty()) return false;
    // Most frames wins; ties go to the lower id (same rule as the Rust mod).
    const SeenThread* best = &seen_[0];
    for (const auto& s : seen_)
        if (s.frames > best->frames || (s.frames == best->frames && s.id < best->id)) best = &s;
    chosen_thread_ = best->id;
    chosen_seen_ = frame;
    return chosen_thread_ == thread;
}

uint32_t Runtime::detect_story_char(Entity ped) const { return rage::detect_story_char(natives_, ped); }

void Runtime::on_elected_frame() {
    const uint64_t capture_ms = now_ms();
    Entity me = natives_.player_ped_id();
    GameSnapshot snap;
    snap.hook_installed = true;
    snap.natives_bound = natives_.size();
    snap.elected_thread = chosen_thread_;
    snap.frames_run = frames_run_;
    std::optional<net::LocalFrame> frame;

    if (me.valid() && natives_.does_entity_exist(me)) {
        if (auto p = natives_.get_entity_coords(me)) {
            snap.has_live_player = true;
            snap.local_pos = p->arr();
            snap.local_heading = natives_.get_entity_heading(me);
            snap.local_speed = natives_.get_entity_speed(me);
            snap.local_model_key = natives_.get_entity_model(me);
            snap.local_in_vehicle = natives_.is_ped_in_any_vehicle(me);
            snap.local_health = natives_.get_entity_health(me);
            if (frames_run_ % 60 == 1 || char_hash_ == 0) char_hash_ = detect_story_char(me);
            snap.local_char_hash = char_hash_;
            // Keep our parked story ped tucked underground while we play an NPC (not while
            // Player 2's puppet is wearing it).
            if (saved_story_ped_.valid() && saved_story_ped_ != me && saved_story_ped_ != p2_.ped() &&
                frames_run_ % 60 == 0 && natives_.does_entity_exist(saved_story_ped_))
                natives_.set_entity_coords_no_offset(
                    saved_story_ped_, rage::Vec3{snap.local_pos[0], snap.local_pos[1], snap.local_pos[2] - 25.0f, 0});
            const uint32_t weapon = natives_.get_current_ped_weapon(me);

            // Velocity from position deltas, smoothed like the Rust mod (there is no
            // verified GET_ENTITY_VELOCITY yet).
            const double t = now_s();
            const float dt = prev_time_s_ ? std::clamp(float(t - *prev_time_s_), 0.004f, 0.12f) : 1.0f / 60.0f;
            prev_time_s_ = t;
            std::array<float, 3> vel{};
            if (prev_pos_) {
                float dx = snap.local_pos[0] - (*prev_pos_)[0], dy = snap.local_pos[1] - (*prev_pos_)[1],
                      dz = snap.local_pos[2] - (*prev_pos_)[2];
                if (dx * dx + dy * dy + dz * dz < 64.0f) {
                    const float raw[3] = {dx / dt, dy / dt, dz / dt};
                    for (int i = 0; i < 3; ++i) smooth_vel_[i] = smooth_vel_[i] * 0.45f + raw[i] * 0.55f;
                    vel = smooth_vel_;
                } else {
                    smooth_vel_ = {};
                }
            }
            prev_pos_ = snap.local_pos;

            net::LocalFrame f;
            f.capture_ms = capture_ms;
            PlayerState& ps = f.player;
            ps.tick_ms = static_cast<uint32_t>(capture_ms);
            ps.pos = snap.local_pos;
            ps.vel = vel;
            ps.heading = snap.local_heading;
            ps.speed = snap.local_speed;
            ps.flags = snap.local_in_vehicle ? FLAG_IN_VEHICLE : FLAG_ON_FOOT;
            if (!snap.local_in_vehicle && snap.local_speed > 4.8f) ps.flags |= FLAG_SPRINTING;
            ps.weapon_hash = weapon;
            snap.local_weapon_hash = weapon;
            ps.model_key = snap.local_model_key;
            ps.char_hash = char_hash_;

            if (snap.local_in_vehicle) {
                Entity veh = natives_.get_vehicle_ped_is_using(me);
                if (veh.valid() && natives_.does_entity_exist(veh)) {
                    VehicleState vs;
                    auto vp = natives_.get_entity_coords(veh);
                    vs.pos = vp ? vp->arr() : snap.local_pos;
                    vs.heading = natives_.get_entity_heading(veh);
                    vs.speed = natives_.get_entity_speed(veh);
                    vs.model_key = natives_.get_entity_model(veh);
                    vs.vel = vel;
                    if (prev_veh_heading_) {
                        float dh = std::fmod(vs.heading - *prev_veh_heading_ + kPi, kTau);
                        if (dh < 0) dh += kTau;
                        dh -= kPi;
                        vs.steer = std::clamp(dh / dt * 0.45f, -1.0f, 1.0f);
                    }
                    prev_veh_heading_ = vs.heading;
                    for (int s = -1; s <= 6; ++s) {
                        if (natives_.get_ped_in_vehicle_seat(veh, s) == me) {
                            vs.seat_index = static_cast<int8_t>(s);
                            break;
                        }
                    }
                    // A shared traffic car keeps its host id on both sides (no second car).
                    if (role_ == Role::Host) {
                        if (auto w = world_host_.world_id_of(veh)) p2_.name_my_vehicle(veh, kVehIdWorldBase + *w);
                        vs.net_id = p2_.vehicle_net_id_for(veh);
                    } else if (auto w = world_mirror_.world_id_of(veh)) {
                        vs.net_id = kVehIdReceiverOwned | (kVehIdWorldBase + *w);
                    } else {
                        vs.net_id = p2_.vehicle_net_id_for(veh);
                    }
                    vs.occupied = true;
                    vs.tick_ms = ps.tick_ms;
                    f.vehicle = vs;
                    snap.local_vehicle = vs;
                }
            } else {
                prev_veh_heading_.reset();
                // On foot: tell the other player where our personal car is parked.
                if (personal_veh_.valid() && natives_.does_entity_exist(personal_veh_))
                    if (auto vp = natives_.get_entity_coords(personal_veh_)) {
                        VehicleState vs;
                        vs.net_id = p2_.vehicle_net_id_for(personal_veh_);
                        vs.model_key = natives_.get_entity_model(personal_veh_);
                        vs.pos = vp->arr();
                        vs.heading = natives_.get_entity_heading(personal_veh_);
                        vs.speed = natives_.get_entity_speed(personal_veh_);
                        vs.seat_index = -1;
                        vs.occupied = false;
                        vs.tick_ms = ps.tick_ms;
                        f.vehicle = vs;
                    }
            }
            frame = std::move(f);
        }
    }

    // World (host shares it; the joiner compares against it). The clock every frame: the game
    // runs ~30 game seconds per real second, so a second-old reading would already be off by
    // more than the joiner's tolerance. Date, season and weather once a second.
    {
        auto [h, m, s] = natives_.get_clock_hms();
        world_.hour = h;
        world_.minute = m;
        world_.second = s;
    }
    if (frames_run_ % 30 == 1) {
        if (auto d = natives_.get_clock_date()) {
            world_.day = d->day;
            world_.month = d->month;
            world_.year = d->year;
        }
        if (auto se = natives_.get_season()) {
            world_.season = se->first;
            world_.season_sub = se->second;
        }
        if (auto w = natives_.get_weather()) {
            world_.weather_hash = w->prev;
            world_.weather_next = w->next;
            world_.weather_blend = static_cast<uint16_t>(std::lround(std::clamp(w->blend, 0.0f, 1.0f) * 10000.0f));
        }
        have_world_ = true;
    }
    // Our wallet: the game keeps it, we mirror it into our profile every 2 s.
    if (frames_run_ % 60 == 1)
        if (auto bal = rage::read_live_wallet(base_)) profile_.update_balances(bal->wallet, bal->bank, bal->stash);
    snap.local_profile = profile_.get().to_sync();
    if (snap.local_health && snap.local_health->first >= 0 && snap.local_health->second > 0) {
        snap.local_profile.health = static_cast<uint16_t>(std::min(snap.local_health->first, 65535));
        snap.local_profile.max_health = static_cast<uint16_t>(std::min(snap.local_health->second, 65535));
    }
    snap.restore_settled = restore_settled_;
    // Our clothes, checked every 2 s (not while a character change is running).
    if (snap.has_live_player && !char_job_ && (!last_outfit_ || frames_run_ % 60 == 20))
        capture_outfit(me, snap.local_model_key, true);

    snap.local_world = world_;
    snap.have_world = have_world_;
    snap.p2_ped_spawned = p2_.ped_alive();
    snap.p2_veh_spawned = p2_.veh_alive();
    snap.p2_moves = p2_.moves();
    snap.p2_rebuilds = p2_.rebuilds();
    if (snap.p2_ped_spawned && snap.has_live_player)
        if (auto pp = p2_.ped_pos()) {
            float dx = pp->x - snap.local_pos[0], dy = pp->y - snap.local_pos[1], dz = pp->z - snap.local_pos[2];
            snap.p2_dist_m = std::sqrt(dx * dx + dy * dy + dz * dz);
        }

    snap.personal_veh_spawned = personal_veh_.valid() && natives_.does_entity_exist(personal_veh_);
    snap.world_sent = role_ == Role::Host ? world_host_.last_sent() : 0;
    snap.world_copies = world_mirror_.mirrors();
    snap.world_mirror_active = world_mirror_.active();
    std::optional<std::pair<PeerSaveRestore, bool>> restore_in;
    std::vector<InboundCash> cash_in;
    std::vector<ui::MenuCommand> cmds;
    bool start_fresh = false;
    {
        std::unique_lock lk(g_shared.mu, std::try_to_lock);
        if (!lk) {  // never block the game thread: Player 2 moves on the last copy
            run_player2(me, snap.has_live_player, capture_ms);
            run_world_sync(me, snap.has_live_player, snap.local_in_vehicle, snap.local_pos, capture_ms);
            return;
        }
        remote_ = g_shared.remote;
        restore_in = std::exchange(g_shared.pending_restore, std::nullopt);
        cash_in.swap(g_shared.inbound_cash);
        start_fresh = std::exchange(g_shared.start_fresh, false);
        cmds.swap(g_shared.engine_cmds);
        world_sync_enabled_ = g_shared.world_sync_enabled;
        for (auto& w : g_shared.world_in) world_in_.push_back(std::move(w));
        g_shared.world_in.clear();
        if (world_out_) {
            g_shared.world_out = std::move(*world_out_);
            world_out_.reset();
        }
        if (!g_shared.player_name.empty() && g_shared.player_name != player_name_) {
            player_name_ = g_shared.player_name;
            profile_.switch_player_name(data_dir_, player_name_);
        }
        for (auto& c : outbound_cash_) g_shared.outbound_cash.push_back(std::move(c));
        outbound_cash_.clear();
        for (auto& e : pending_events_) g_shared.push_event(std::move(e));
        pending_events_.clear();
        if (pending_toast_) g_shared.set_toast(std::move(*pending_toast_));
        pending_toast_.reset();
        if (last_outfit_) {
            g_shared.local_outfit = last_outfit_;
            if (std::exchange(outfit_dirty_, false)) g_shared.local_outfit_dirty = true;
        }
        if (std::exchange(wardrobe_changed_, false)) {
            g_shared.wardrobe_items.clear();
            for (const auto& e : wardrobe_) g_shared.wardrobe_items.push_back({e.item_id, e.slot, e.worn});
            ++g_shared.wardrobe_seq;
        }
        if (!elected_logged_) {
            elected_logged_ = true;
            g_shared.push_event(log::format(
                "ELECTED PRIMARY SCRIPT THREAD id=%lld - co-op 2.0 core running. Press F5 for Menu.",
                static_cast<long long>(chosen_thread_)));
        }
        g_shared.game = snap;
        if (frame) {
            if (g_shared.local_frames.size() >= 16) g_shared.local_frames.erase(g_shared.local_frames.begin());
            g_shared.local_frames.push_back(std::move(*frame));
        }
    }
    if (frame)
        if (auto fn = g_frame_listener.load()) fn();
    const Local l{me, snap.has_live_player, snap.local_in_vehicle, snap.local_pos, snap.local_heading,
                  snap.local_model_key};
    run_saves(l, std::move(restore_in), std::move(cash_in), start_fresh);
    for (const auto& c : cmds) run_command(c, l);
    if (tick_char_job(l)) outfit_dirty_ = true;
    run_place();
    run_world();
    run_pending_apply();
    run_char_lock(l);
    tick_personal_vehicle(l);
    run_player2(me, snap.has_live_player, capture_ms);
    run_world_sync(me, snap.has_live_player, snap.local_in_vehicle, snap.local_pos, capture_ms);
}

// ---------------------------------------------------------------------------------------
// character switch, character lock, clothes

std::string Runtime::host_label() const { return remote_.peer_name.empty() ? "The host" : remote_.peer_name; }

// Joiner only: the host is playing this protagonist right now, so we may not take it.
bool Runtime::story_char_taken_by_host(uint32_t char_hash) const {
    return role_ == Role::Join && remote_.peer_connected && remote_.player &&
           joiner_conflicts_with_host(remote_.player->char_hash, char_hash);
}

void Runtime::set_wardrobe(int32_t inv, std::vector<WardrobeEntry> entries) {
    wardrobe_inv_ = inv;
    wardrobe_ = std::move(entries);
    wardrobe_changed_ = true;
}

void Runtime::capture_outfit(Entity ped, uint64_t model_key, bool log_change) {
    OutfitSync o = rage::capture_outfit(natives_, ped, char_hash_, model_key);
    if (last_outfit_ == o) return;
    if (log_change) {
        pending_events_.push_back(log::format("Captured outfit (%s | preset=0x%08X | %zu worn items)",
                                              char_display_name(o.char_hash), o.outfit_hash, o.worn_items.size()));
        // Nothing to send so far: log where reading stops, once per character.
        if (o.worn_items.empty() && o.outfit_hash == 0 && wardrobe_diag_for_ != o.char_hash) {
            wardrobe_diag_for_ = o.char_hash;
            pending_events_.push_back(log::format("Clothes sync check (%s): %s", char_display_name(o.char_hash),
                                                  rage::diagnose_wardrobe(natives_, ped).c_str()));
        }
    }
    last_outfit_ = std::move(o);
    outfit_dirty_ = true;
}

void Runtime::start_switch_story(uint32_t char_hash, const std::array<float, 3>& pos, float heading) {
    Entity pc = natives_.create_persistent_character(char_hash);
    if (!natives_.is_persistent_character_valid(pc)) {
        toast(log::format("%s is not unlocked/available in this save yet!", char_display_name(char_hash)));
        return;
    }
    if (!natives_.does_entity_exist(natives_.get_perschar_ped_index(pc))) (void)natives_.force_spawn_perschar(pc);
    toast(log::format("Switching to %s...", char_display_name(char_hash)));
    CharJob j;
    j.kind = CharJob::Kind::Story;
    j.char_hash = char_hash;
    j.pc = pc;
    j.pos = pos;
    j.heading = heading;
    char_job_ = j;
}

void Runtime::start_switch_npc(size_t idx, const Local& l) {
    if (local_npc_spawner_.busy()) return;
    auto presets = npc_ped_presets();
    const Preset& p = idx < presets.size() ? presets[idx] : presets[0];
    if (!saved_story_ped_.valid()) saved_story_ped_ = l.me;
    local_npc_spawner_.start(natives_, SpawnKind::Ped, model_key(p.name), model_key(kDefaultP2PedModel),
                             rage::Vec3::of(l.pos), l.heading);
    CharJob j;
    j.kind = CharJob::Kind::Npc;
    j.label = p.label;
    char_job_ = j;
    pending_toast_ = std::string("Switching to ") + p.label + "...";
}

// New clothes only show on a rebuilt story ped: play a hidden stand-in, despawn and respawn
// the story ped, then play it again.
void Runtime::start_clothes_rebuild(uint32_t char_hash, const std::array<float, 3>& pos, float heading) {
    Entity pc = natives_.create_persistent_character(char_hash);
    if (!natives_.is_persistent_character_valid(pc) || local_npc_spawner_.busy()) return;
    const uint64_t stand_in = model_key(kDefaultP2PedModel);
    local_npc_spawner_.start(natives_, SpawnKind::Ped, stand_in, stand_in,
                             rage::Vec3{pos[0], pos[1], pos[2] - 10.0f, 0}, heading);
    CharJob j;
    j.kind = CharJob::Kind::Clothes;
    j.char_hash = char_hash;
    j.pc = pc;
    j.pos = pos;
    j.heading = heading;
    char_job_ = j;
    pending_events_.push_back(log::format("Rebuilding %s to apply new clothes...", char_display_name(char_hash)));
}

void Runtime::restore_story_char(const Local& l) {
    const uint32_t orig_char = saved_story_ped_.valid() ? detect_story_char(saved_story_ped_) : 0;
    if (story_char_taken_by_host(orig_char)) {
        toast(log::format("%s is playing %s - the host keeps their character", host_label().c_str(),
                          char_display_name(orig_char)));
        return;
    }
    if (!saved_story_ped_.valid() || !natives_.does_entity_exist(saved_story_ped_)) {
        toast("Already using story character");
        return;
    }
    const Entity orig = saved_story_ped_;
    p2_.set_parked_story_ped(saved_story_ped_);
    if (p2_.ped() == orig) {  // Player 2's puppet was wearing it: hand it back
        p2_.release_ped();
        natives_.clear_ped_tasks_immediately(orig);
    }
    // Parking it or a puppet made it invincible; we play it again.
    natives_.set_entity_invincible(orig, false);
    natives_.freeze_entity_position(orig, false);
    natives_.set_entity_collision(orig, true);
    natives_.set_entity_visible(orig, true);
    natives_.set_entity_coords_no_offset(orig, rage::Vec3::of(l.pos));
    natives_.set_entity_heading(orig, l.heading);
    natives_.change_player_ped(orig);
    if (borrowed_npc_ped_.valid() && natives_.does_entity_exist(borrowed_npc_ped_)) natives_.delete_ped(borrowed_npc_ped_);
    borrowed_npc_ped_ = {};
    saved_story_ped_ = {};
    p2_.set_parked_story_ped({});
    char_hash_ = detect_story_char(orig);
    toast(log::format("Restored %s", char_display_name(char_hash_)));
    place_at(l.pos, l.heading);
    capture_outfit(orig, natives_.get_entity_model(orig), false);
    outfit_dirty_ = true;
}

void Runtime::toggle_wardrobe_item(size_t idx, const Local& l) {
    if (idx >= wardrobe_.size()) return;
    WardrobeEntry& e = wardrobe_[idx];
    const bool now_worn = !e.worn;
    if (!rage::equip_guid(natives_, wardrobe_inv_, e.guid, now_worn)) return;
    e.worn = now_worn;
    const uint32_t item = e.item_id;
    if (char_hash_) {
        if (natives_.get_perschar_outfit(char_hash_) != 0) natives_.set_perschar_outfit(char_hash_, 0);
        start_clothes_rebuild(char_hash_, l.pos, l.heading);
    }
    wardrobe_changed_ = true;
    pending_toast_ = log::format("Clothing 0x%08X -> %s (applying & syncing)", item, now_worn ? "WORN" : "OFF");
}

// Advances our character change; true when our look changed and should be sent now.
bool Runtime::tick_char_job(const Local& l) {
    if (!char_job_) return false;
    CharJob j = std::move(*char_job_);
    char_job_.reset();
    switch (j.kind) {
        case CharJob::Kind::Story: {
            Entity target = natives_.get_perschar_ped_index(j.pc);
            if (natives_.does_entity_exist(target)) {
                p2_.set_parked_story_ped(saved_story_ped_);
                if (p2_.ped() == target) {  // Player 2's puppet was wearing it
                    p2_.release_ped();
                    natives_.clear_ped_tasks_immediately(target);
                }
                // Puppets and parked story peds are made invincible; we play this one.
                natives_.set_entity_invincible(target, false);
                natives_.freeze_entity_position(target, false);
                natives_.set_entity_collision(target, true);
                natives_.set_entity_visible(target, true);
                natives_.set_entity_coords_no_offset(target, rage::Vec3::of(j.pos));
                natives_.set_entity_heading(target, j.heading);
                natives_.change_player_ped(target);
                if (borrowed_npc_ped_.valid() && natives_.does_entity_exist(borrowed_npc_ped_))
                    natives_.delete_ped(borrowed_npc_ped_);
                borrowed_npc_ped_ = {};
                saved_story_ped_ = {};
                p2_.set_parked_story_ped({});
                char_hash_ = j.char_hash;
                auto [inv, entries] = rage::scan_wardrobe(natives_, target);
                set_wardrobe(inv, std::move(entries));
                last_outfit_ = rage::capture_outfit(natives_, target, j.char_hash, natives_.get_entity_model(target));
                toast(log::format("Switched to %s!", char_display_name(j.char_hash)));
                place_at(j.pos, j.heading);
                return true;
            }
            if (j.frames >= 180) {
                toast("Character switch timed out");
                return false;
            }
            if (j.frames % 45 == 0) (void)natives_.force_spawn_perschar(j.pc);
            ++j.frames;
            char_job_ = std::move(j);
            return false;
        }
        case CharJob::Kind::Npc: {
            auto out = local_npc_spawner_.tick(spawn_ctx_, natives_);
            if (out.state == SpawnOutcome::State::Pending) {
                char_job_ = std::move(j);
                return false;
            }
            if (out.state == SpawnOutcome::State::Failed) {
                toast("NPC switch failed");
                pending_events_.push_back("NPC switch failed: " + out.error);
                return false;
            }
            const Entity npc = out.entity;
            natives_.set_entity_visible(npc, true);
            natives_.set_entity_as_mission_entity(npc);
            natives_.set_entity_coords_no_offset(npc, rage::Vec3::of(l.pos));
            natives_.set_entity_heading(npc, l.heading);
            natives_.change_player_ped(npc);
            natives_.give_weapon_loadout_by_idx(npc, profile_.get().weapon_loadout_idx);
            if (borrowed_npc_ped_.valid() && borrowed_npc_ped_ != npc && natives_.does_entity_exist(borrowed_npc_ped_))
                natives_.delete_ped(borrowed_npc_ped_);
            borrowed_npc_ped_ = npc;
            // Park our story ped, unless Player 2's puppet is wearing it.
            if (saved_story_ped_.valid() && saved_story_ped_ != npc && saved_story_ped_ != p2_.ped()) {
                natives_.set_entity_visible(saved_story_ped_, false);
                natives_.set_entity_collision(saved_story_ped_, false);
                natives_.freeze_entity_position(saved_story_ped_, true);
                natives_.set_entity_invincible(saved_story_ped_, true);
            }
            p2_.set_parked_story_ped(saved_story_ped_);
            char_hash_ = 0;
            last_outfit_ = OutfitSync{0, out.model_key, 0, {}};
            set_wardrobe(0, {});
            pending_toast_ = "Switched to " + j.label + "!";
            pending_events_.push_back(log::format("Switched local player to NPC '%s' (0x%016llX)", j.label.c_str(),
                                                  static_cast<unsigned long long>(out.model_key)));
            return true;
        }
        case CharJob::Kind::Clothes: {
            if (j.stage == 0) {
                auto out = local_npc_spawner_.tick(spawn_ctx_, natives_);
                if (out.state == SpawnOutcome::State::Pending) {
                    ++j.frames;
                    char_job_ = std::move(j);
                } else if (out.state == SpawnOutcome::State::Ready) {
                    natives_.set_entity_visible(out.entity, false);
                    natives_.change_player_ped(out.entity);
                    natives_.force_despawn_perschar(j.pc);
                    j.temp = out.entity;
                    j.stage = 1;
                    j.frames = 0;
                    char_job_ = std::move(j);
                } else {
                    pending_events_.push_back("Clothes rebuild stand-in failed: " + out.error);
                }
                return false;
            }
            if (j.stage == 1) {
                if (!natives_.does_entity_exist(natives_.get_perschar_ped_index(j.pc)) || j.frames >= 45) {
                    (void)natives_.force_spawn_perschar(j.pc);
                    j.stage = 2;
                    j.frames = 0;
                } else {
                    ++j.frames;
                }
                char_job_ = std::move(j);
                return false;
            }
            Entity fresh = natives_.get_perschar_ped_index(j.pc);
            if (natives_.does_entity_exist(fresh)) {
                natives_.set_entity_visible(fresh, true);
                natives_.set_entity_coords_no_offset(fresh, rage::Vec3::of(j.pos));
                natives_.set_entity_heading(fresh, j.heading);
                natives_.change_player_ped(fresh);
                if (j.temp.valid() && natives_.does_entity_exist(j.temp)) natives_.delete_ped(j.temp);
                last_outfit_ = rage::capture_outfit(natives_, fresh, j.char_hash, natives_.get_entity_model(fresh));
                pending_toast_ = "Clothes updated & synced!";
                place_at(j.pos, j.heading);
                pending_events_.push_back(log::format("%s rebuilt with the new clothes (%zu worn items)",
                                                      char_display_name(j.char_hash), last_outfit_->worn_items.size()));
                return true;
            }
            if (j.frames >= 150) {
                if (j.temp.valid() && j.temp != l.me) natives_.delete_ped(j.temp);
                toast("Clothes rebuild timed out");
                return false;
            }
            ++j.frames;
            char_job_ = std::move(j);
            return false;
        }
    }
    return false;
}

// Restored health and cash go on the character the restore switched us to.
void Runtime::run_pending_apply() {
    auto ready = [&](const PendingApply& p) {
        return !char_job_ && (char_hash_ == p.char_hash || frames_run_ - p.at > kPendingApplyFrames);
    };
    if (pending_health_ && ready(pending_health_->second)) {
        const uint16_t h = pending_health_->first;
        pending_health_.reset();
        apply_saved_health(natives_.player_ped_id(), h);
    }
    if (pending_balances_ && ready(pending_balances_->second)) {
        const auto b = pending_balances_->first;
        pending_balances_.reset();
        if (auto bal = rage::set_exact_live_balances(base_, b[0], b[1], b[2])) {
            profile_.update_balances(bal->wallet, bal->bank, bal->stash);
            pending_events_.push_back(log::format("Restored cash applied to %s: Wallet=$%lld Bank=$%lld",
                                                  char_display_name(char_hash_), static_cast<long long>(bal->wallet),
                                                  static_cast<long long>(bal->bank)));
            warn_unset_balances(b, *bal);
        }
    }
}

// Joiner: both games load the same story save, so each world has one Jason and one Lucia.
// The host keeps the protagonist it plays; if we are on it, we move to the other one (or to
// an NPC when the other isn't unlocked).
void Runtime::run_char_lock(const Local& l) {
    if (role_ != Role::Join || !remote_.peer_connected || !l.live || !p2_.ident_stable() || char_job_ ||
        pending_restore_ || local_npc_spawner_.busy() || !remote_.player)
        return;
    const bool due = !char_lock_last_frame_ || frames_run_ - *char_lock_last_frame_ >= kCharLockRetryFrames;
    const uint32_t host_char = remote_.player->char_hash;
    if (!due || !joiner_conflicts_with_host(host_char, char_hash_)) return;
    char_lock_last_frame_ = frames_run_;
    const uint32_t other = other_story_char(host_char);
    Entity pc = natives_.create_persistent_character(other);
    if (natives_.is_persistent_character_valid(pc)) {
        toast(log::format("%s is playing %s - switching you to %s", host_label().c_str(), char_display_name(host_char),
                          char_display_name(other)));
        start_switch_story(other, l.pos, l.heading);
    } else {
        toast(log::format("%s is playing %s and %s isn't unlocked in this save - switching you to an NPC",
                          host_label().c_str(), char_display_name(host_char), char_display_name(other)));
        start_switch_npc(0, l);
    }
}

void Runtime::run_command(const ui::MenuCommand& c, const Local& l) {
    using ui::Cmd;
    if (!l.live) return;
    const std::string peer = remote_.peer_name.empty() ? "Player 2" : remote_.peer_name;
    switch (c.cmd) {
        case Cmd::SendCash: {
            if (!remote_.peer_connected) {
                toast("No Player 2 connected to send cash!");
                break;
            }
            std::string err;
            if (auto bal = rage::adjust_live_cash(base_, -c.arg, &err)) {
                profile_.update_balances(bal->wallet, bal->bank, bal->stash);
                const uint32_t id = next_transfer_id_++;
                outbound_cash_.push_back({id, c.arg, "From " + player_name_});
                toast(log::format("Sent $%lld to %s!", static_cast<long long>(c.arg), peer.c_str()));
                pending_events_.push_back(log::format("(tx#%u) -> wallet=$%lld, bank=$%lld", id,
                                                      static_cast<long long>(bal->wallet),
                                                      static_cast<long long>(bal->bank)));
            } else {
                toast("Cash send failed: " + err);
            }
            break;
        }
        case Cmd::TeleportToPeer: {
            const auto& rp = remote_.player;
            if (!remote_.peer_connected || !rp) {
                toast("No Player 2 connected");
                break;
            }
            const auto& p = rp->pos;
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) ||
                (std::fabs(p[0]) <= 0.01f && std::fabs(p[1]) <= 0.01f && std::fabs(p[2]) <= 0.01f)) {
                toast("Player 2 position not ready yet");
                break;
            }
            const rage::Vec3 dst{p[0] + 2.5f, p[1] + 2.5f, p[2] + 0.5f, 0};
            Entity target = l.me;
            if (l.in_vehicle) target = natives_.get_vehicle_ped_is_using(l.me);
            if (target.valid()) natives_.set_entity_coords_no_offset(target, dst);
            toast("Teleported to " + peer + "!");
            break;
        }
        case Cmd::EquipWeaponLoadout: {
            auto los = weapon_loadouts();
            const size_t idx = size_t(std::max<int64_t>(c.arg, 0));
            profile_.set_weapon_loadout(static_cast<uint8_t>(idx));
            natives_.give_weapon_loadout_by_idx(l.me, idx);
            toast(std::string("Equipped weapon storage: ") + (idx < los.size() ? los[idx].label : "Basic"));
            break;
        }
        case Cmd::SaveCurrentVehicle: {
            if (!l.in_vehicle) {
                toast("Get inside a car first to save it!");
                break;
            }
            Entity veh = natives_.get_vehicle_ped_is_using(l.me);
            if (!veh.valid()) break;
            if (veh == p2_.vehicle()) {  // our copy of Player 2's car; their game moves it
                toast("This is Player 2's car - get in your own car to save it");
                break;
            }
            const uint64_t key = natives_.get_entity_model(veh);
            profile_.set_personal_vehicle(key, log::format("car_0x%08X", static_cast<uint32_t>(key)));
            personal_veh_ = veh;
            natives_.set_entity_as_mission_entity(veh);
            attach_blip(natives_, personal_veh_blip_, veh, rage::Vec3::of(l.pos), "blip_style_companion", "blip_car",
                        false);
            toast("Saved current car as Personal Vehicle!");
            pending_events_.push_back(log::format("Saved personal vehicle 0x%016llX", static_cast<unsigned long long>(key)));
            break;
        }
        case Cmd::SelectPersonalVehicle: {
            auto vehs = vehicle_presets();
            const size_t idx = size_t(std::max<int64_t>(c.arg, 0));
            const auto& pr = idx < vehs.size() ? vehs[idx] : vehs[0];
            profile_.set_personal_vehicle(model_key(pr.name), pr.name);
            toast(std::string("Summoning ") + pr.label + "...");
            summon_personal_vehicle(l);
            break;
        }
        case Cmd::SummonPersonalVehicle: summon_personal_vehicle(l); break;
        case Cmd::SwitchToJason:
        case Cmd::SwitchToLucia: {
            const uint32_t target = c.cmd == Cmd::SwitchToJason ? kCharJason : kCharLucia;
            if (char_job_) toast("Wait - a character change is still running");
            else if (story_char_taken_by_host(target))
                toast(log::format("%s is playing %s - the host keeps their character", host_label().c_str(),
                                  char_display_name(target)));
            else start_switch_story(target, l.pos, l.heading);
            break;
        }
        case Cmd::SwitchToNpc:
            if (char_job_) toast("Wait - a character change is still running");
            else start_switch_npc(size_t(std::max<int64_t>(c.arg, 0)), l);
            break;
        case Cmd::RestoreStoryChar:
            if (char_job_) toast("Wait - a character change is still running");
            else restore_story_char(l);
            break;
        case Cmd::RefreshWardrobe: {
            auto [inv, entries] = rage::scan_wardrobe(natives_, l.me);
            set_wardrobe(inv, std::move(entries));
            pending_toast_ = log::format("Loaded %zu wardrobe items", wardrobe_.size());
            break;
        }
        case Cmd::ToggleWardrobeItem:
            if (char_job_) toast("Wait - a character change is still running");
            else toggle_wardrobe_item(size_t(std::max<int64_t>(c.arg, 0)), l);
            break;
        case Cmd::ForceSyncClothes: {
            last_outfit_ = rage::capture_outfit(natives_, l.me, char_hash_, l.model_key);
            outfit_dirty_ = true;
            toast(log::format("Synced %zu clothing items to %s!", last_outfit_->worn_items.size(), peer.c_str()));
            break;
        }
        default: break;
    }
}

void Runtime::summon_personal_vehicle(const Local& l) {
    if (personal_veh_spawner_.busy()) return;
    if (personal_veh_.valid() && natives_.does_entity_exist(personal_veh_)) {
        natives_.remove_blip(personal_veh_blip_);
        natives_.delete_vehicle(personal_veh_);
        personal_veh_ = {};
    }
    const rage::Vec3 ahead{l.pos[0] - std::sin(l.heading) * 5.0f, l.pos[1] + std::cos(l.heading) * 5.0f,
                           l.pos[2] + 0.5f, 0};
    const auto& p = profile_.get();
    personal_veh_spawner_.start(natives_, SpawnKind::Vehicle, p.personal_vehicle_key, model_key(kDefaultP2VehicleModel),
                                ahead, l.heading);
    natives_.give_weapon_loadout_by_idx(l.me, p.weapon_loadout_idx);
    pending_events_.push_back(log::format("Summoning personal vehicle '%s' (0x%016llX)...", p.personal_vehicle_name.c_str(),
                                          static_cast<unsigned long long>(p.personal_vehicle_key)));
}

void Runtime::tick_personal_vehicle(const Local& l) {
    auto out = personal_veh_spawner_.tick(spawn_ctx_, natives_);
    if (out.state == SpawnOutcome::State::Ready) {
        natives_.setup_vehicle(out.entity);
        personal_veh_ = out.entity;
        auto vp = natives_.get_entity_coords(out.entity);
        attach_blip(natives_, personal_veh_blip_, out.entity, vp ? *vp : rage::Vec3::of(l.pos), "blip_style_companion",
                    "blip_car", false);
        toast("Personal vehicle '" + profile_.get().personal_vehicle_name + "' ready!");
    } else if (out.state == SpawnOutcome::State::Failed) {
        toast("Personal vehicle spawn failed");
        pending_events_.push_back("Personal vehicle spawn failed: " + out.error);
    }
}

void Runtime::toast(std::string msg) {
    pending_events_.push_back(msg);
    pending_toast_ = std::move(msg);
}

// Joiner: the host's save for us is applied ONCE per game session (re-applying it on every
// reconnect reset cash earned since). It waits until our player exists and the host's
// character is known, so it never puts us on the protagonist the host is playing.
void Runtime::run_saves(const Local& l, std::optional<std::pair<PeerSaveRestore, bool>> restore,
                        std::vector<InboundCash> cash, bool start_fresh) {
    const bool live = l.live;
    const std::string& host = remote_.peer_name;
    auto already = [&] { return !host.empty() && restore_applied_for_ == host; };
    if (start_fresh) restore_settled_ = true;
    if (restore) {
        if (already())
            pending_events_.push_back(
                log::format("Ignored a repeated save restore from '%s' (already applied this game session)", host.c_str()));
        else
            pending_restore_ = PendingRestore{std::move(restore->first), restore->second, frames_run_};
    }
    if (!remote_.peer_connected) pending_restore_.reset();  // the host sends it again on reconnect
    if (pending_restore_ && live && !char_job_ &&
        (remote_.player || frames_run_ - pending_restore_->received_frame >= kRestoreWaitFrames)) {
        PendingRestore pr = std::move(*pending_restore_);
        pending_restore_.reset();
        if (already())
            pending_events_.push_back(
                log::format("Ignored a repeated save restore from '%s' (already applied this game session)", host.c_str()));
        else
            apply_restore(pr.data, pr.from_backup, l);
        restore_settled_ = true;
    }

    // Cash that arrives while we are loading waits for our player (the wallet isn't there yet).
    // Cash the game won't take (this character has no wallet in the save, or a character
    // change is running) is kept and tried again every 10 s and after each character change:
    // the other player was already told it arrived, so dropping it would lose it.
    for (auto& c : cash) waiting_cash_.push_back(std::move(c));
    if (!live || waiting_cash_.empty() || char_job_) return;
    if (frames_run_ < cash_retry_frame_ && char_hash_ == cash_retry_char_) return;
    cash = std::exchange(waiting_cash_, {});
    for (auto& c : cash) {
        if (c.amount <= 0) continue;
        std::string err;
        if (auto bal = rage::adjust_live_cash(base_, c.amount, &err)) {
            profile_.update_balances(bal->wallet, bal->bank, bal->stash);
            auto msg = log::format("Received +$%lld (%s)! Cash=$%lld Bank=$%lld", static_cast<long long>(c.amount),
                                   c.memo.c_str(), static_cast<long long>(bal->wallet),
                                   static_cast<long long>(bal->bank));
            pending_toast_ = msg;
            pending_events_.push_back(log::format("%s (tx#%u)", msg.c_str(), c.id));
        } else {
            if (c.tries++ == 0) {
                pending_events_.push_back(log::format("Cash receive #%u failed: %s - kept, will retry", c.id, err.c_str()));
                pending_toast_ = log::format("Couldn't add $%lld to %s's wallet yet - kept, will retry",
                                             static_cast<long long>(c.amount), char_display_name(char_hash_));
            }
            waiting_cash_.push_back(std::move(c));
        }
    }
    cash_retry_frame_ = frames_run_ + kCashRetryFrames;
    cash_retry_char_ = char_hash_;
}

// A balance the game has no account for (e.g. a bank never used, or a character with no
// wallet in this save) can't be set; say so, since the host will save what we really have.
void Runtime::warn_unset_balances(const std::array<int64_t, 3>& want, const rage::WalletBalances& got) {
    auto check = [&](const char* what, int64_t w, int64_t cap, int64_t g) {
        if (w >= 1 && std::min(w, cap) != g)
            pending_events_.push_back(log::format("WARNING: saved %s $%lld could not be set on %s (the game has $%lld)",
                                                  what, static_cast<long long>(w), char_display_name(char_hash_),
                                                  static_cast<long long>(g)));
    };
    check("wallet cash", want[0], rage::kWalletCap, got.wallet);
    check("bank", want[1], rage::kBankCap, got.bank);
    check("stash", want[2], rage::kBankCap, got.stash);
}

// Joiner: the host's world wins. Each WorldState is checked once, right after it arrives.
// Port of engine.rs step 7 (v4.1.4).
void Runtime::run_world() {
    if (role_ != Role::Join || !remote_.peer_connected || !remote_.host_world) return;
    if (remote_.host_world_seq == last_host_world_seq_) return;
    last_host_world_seq_ = remote_.host_world_seq;
    const WorldState& w = *remote_.host_world;

    // Clock: set when more than kClockToleranceSecs game seconds apart.
    auto [lh, lm, ls] = natives_.get_clock_hms();
    const bool valid = w.hour < 24 && w.minute < 60 && w.second < 60;
    const int diff = clock_diff_secs(lh, lm, ls, w.hour, w.minute, w.second);
    if (valid && std::abs(diff) > kClockToleranceSecs) {
        natives_.set_clock_time(w.hour, w.minute, w.second);
        if (!clock_synced_once_ || std::abs(diff) > 10 * 60)
            pending_events_.push_back(log::format("World clock set to the host's time %02u:%02u:%02u (we were %d s %s)",
                                                  w.hour, w.minute, w.second, std::abs(diff), diff > 0 ? "ahead" : "behind"));
        clock_synced_once_ = true;
    }

    // Date (newer hosts only). Around midnight the games turn the day at slightly different
    // moments, so leave it alone 23:55-00:05; at most once per ~10 s.
    if (w.year != 0)
        if (auto ld = natives_.get_clock_date()) {
            const bool dvalid = w.day >= 1 && w.day <= 31 && w.month <= 12;
            const bool near_midnight = (w.hour == 23 && w.minute >= 55) || (w.hour == 0 && w.minute < 5);
            const bool differs = ld->day != w.day || ld->month != w.month || ld->year != w.year;
            if (dvalid && !near_midnight && differs && frames_run_ - last_date_set_frame_ > 300) {
                last_date_set_frame_ = frames_run_;
                natives_.set_clock_date(w.day, w.month, w.year);
                pending_events_.push_back(log::format("World date set to the host's %u/%u/%u (was %u/%u/%u)", w.day, w.month,
                                                      w.year, ld->day, ld->month, ld->year));
            }
        }

    // Season (newer hosts only): only the game's four seasons, at most once per ~10 s.
    if (w.season != 0 && w.season_sub != 0 && season_name(w.season))
        if (auto lsea = natives_.get_season()) {
            if ((lsea->first != w.season || lsea->second != w.season_sub) && frames_run_ - last_season_set_frame_ > 300) {
                last_season_set_frame_ = frames_run_;
                natives_.set_season(w.season, w.season_sub);
                auto now = natives_.get_season();
                const bool took = now && now->first == w.season && now->second == w.season_sub;
                const char* was = season_name(lsea->first);
                pending_events_.push_back(log::format("Season set to the host's %s (was %s)%s", season_name(w.season),
                                                      was ? was : "?", took ? "" : " - the game did not take it"));
            }
        }

    // Weather (newer hosts only). The game keeps cycling its own, so set it whenever it looks
    // different; a pair the game won't take 3 times running is skipped until the host's
    // weather changes (a type this build doesn't have).
    if (w.weather_hash != 0 && w.weather_next != 0)
        if (auto lw = natives_.get_weather()) {
            const WeatherMix host{w.weather_hash, w.weather_next, std::min<uint16_t>(w.weather_blend, 10000) / 10000.0f};
            const WeatherMix mine{lw->prev, lw->next, lw->blend};
            const std::pair<uint32_t, uint32_t> pair{host.prev, host.next};
            if (weather_miss_pair_ != pair) {
                weather_miss_pair_ = pair;
                weather_miss_count_ = 0;
            }
            if (!weather_looks_same(host, mine) && weather_miss_count_ < 3 && frames_run_ - last_weather_set_frame_ > 20) {
                last_weather_set_frame_ = frames_run_;
                natives_.set_weather_transition(host.prev, host.next, host.blend);
                auto now = natives_.get_weather();
                if (now && now->prev == host.prev && now->next == host.next) {
                    weather_miss_count_ = 0;
                    if (weather_logged_ != pair) {  // one line per weather change of the host
                        weather_logged_ = pair;
                        pending_events_.push_back(log::format(
                            "Weather set to the host's %s -> %s (%.0f%%) (was %s -> %s)", weather_name(host.prev).c_str(),
                            weather_name(host.next).c_str(), host.blend * 100.0f, weather_name(mine.prev).c_str(),
                            weather_name(mine.next).c_str()));
                    }
                } else if (++weather_miss_count_ == 3) {
                    pending_events_.push_back(log::format(
                        "The game did not take the host's weather %s -> %s - skipped until the host's weather changes",
                        weather_name(host.prev).c_str(), weather_name(host.next).c_str()));
                }
            }
        }
}

// After a character switch or rebuild the game may move the new player ped to its own story
// spot a few frames later; keep it where the switch happened for a short while.
void Runtime::run_place() {
    if (!place_) return;
    Entity ped = natives_.player_ped_id();
    if (ped.valid() && natives_.does_entity_exist(ped))
        if (auto p = natives_.get_entity_coords(ped)) {
            const float dx = p->x - place_->pos[0], dy = p->y - place_->pos[1], dz = p->z - place_->pos[2];
            if (dx * dx + dy * dy + dz * dz > 9.0f) {
                if (place_->moves >= kPlaceMaxMoves) {
                    // The story keeps them there (seen with Lucia held at her mission spot);
                    // fighting it only makes the player flicker between the two places.
                    pending_events_.push_back(log::format(
                        "The game keeps moving %s to (%.0f, %.0f, %.0f) - leaving them there (the story holds them)",
                        char_display_name(char_hash_), p->x, p->y, p->z));
                    toast(log::format("The story keeps %s at their own spot", char_display_name(char_hash_)));
                    place_.reset();
                    return;
                }
                natives_.set_entity_coords_no_offset(ped, rage::Vec3::of(place_->pos));
                natives_.set_entity_heading(ped, place_->heading);
                if (place_->moves++ == 0)
                    pending_events_.push_back(log::format("The game moved %s to (%.0f, %.0f, %.0f); putting them back",
                                                          char_display_name(char_hash_), p->x, p->y, p->z));
            }
        }
    if (--place_->frames == 0) {
        if (place_->moves)
            pending_events_.push_back(log::format("Kept %s at the switch spot (moved back %u times)",
                                                  char_display_name(char_hash_), place_->moves));
        place_.reset();
    }
}

// Saved health, but never below a quarter of max health, so a save taken mid-fight can't
// drop us into the world nearly dead.
void Runtime::apply_saved_health(Entity ped, uint16_t saved) {
    auto h = natives_.get_entity_health(ped);
    if (!h || h->second <= 0 || h->first <= 0) return;
    const int32_t want = std::clamp<int32_t>(saved, h->second / 4, h->second);
    if (want != h->first) {
        natives_.set_entity_health(ped, want);
        pending_events_.push_back(log::format("Restored health: %d of %d (was %d)", want, h->second, h->first));
    }
}

// Applies what the host saved for us (cash, car, weapons, health, character, clothes).
// Position is saved but not restored: in co-op you usually want to be near the host.
void Runtime::apply_restore(const PeerSaveRestore& r, bool from_backup, const Local& l) {
    const Entity me = l.me;
    const uint32_t host_char = remote_.player ? remote_.player->char_hash : 0;
    // The game keeps a wallet (and health) per protagonist: when this restore switches us,
    // they go on the new character once the switch is done.
    const bool switching =
        is_story_char(r.char_hash) && r.char_hash != char_hash_ && !joiner_conflicts_with_host(host_char, r.char_hash);
    if (r.health > 0) {
        if (switching) pending_health_ = {r.health, PendingApply{r.char_hash, frames_run_}};
        else apply_saved_health(me, r.health);
    }
    if (switching) {
        pending_balances_ = {{r.wallet_cash, r.bank_cash, r.stash_cash}, PendingApply{r.char_hash, frames_run_}};
    } else if (auto bal = rage::set_exact_live_balances(base_, r.wallet_cash, r.bank_cash, r.stash_cash)) {
        profile_.update_balances(bal->wallet, bal->bank, bal->stash);
        warn_unset_balances({r.wallet_cash, r.bank_cash, r.stash_cash}, *bal);
    }
    if (r.personal_vehicle_key) {
        std::string name = r.personal_vehicle_name.empty()
                               ? log::format("0x%016llX", static_cast<unsigned long long>(r.personal_vehicle_key))
                               : r.personal_vehicle_name;
        profile_.set_personal_vehicle(r.personal_vehicle_key, std::move(name));
    }
    profile_.set_weapon_loadout(r.weapon_loadout_idx);
    natives_.give_weapon_loadout_by_idx(me, r.weapon_loadout_idx);
    if (r.weapon_hash) natives_.set_current_ped_weapon(me, r.weapon_hash);

    // Character: the saved protagonist, unless the host is playing it right now (then the
    // character lock puts us on the other one). Otherwise the saved clothes go on.
    if (is_story_char(r.char_hash) && r.char_hash != char_hash_) {
        if (joiner_conflicts_with_host(host_char, r.char_hash))
            pending_events_.push_back(log::format("Your saved character %s is being played by the host - keeping you off it",
                                                  char_display_name(r.char_hash)));
        else
            start_switch_story(r.char_hash, l.pos, l.heading);
    } else if (!r.worn_items.empty() && char_hash_) {
        OutfitSync o{char_hash_, r.model_key, r.outfit_hash, r.worn_items};
        auto res = rage::apply_outfit_to_inventory(natives_, me, char_hash_, o);
        pending_events_.push_back(log::format("Saved outfit for %s: matched %zu/%zu worn items (rebuild=%s)",
                                              char_display_name(char_hash_), res.matched, res.requested,
                                              res.changed ? "true" : "false"));
        if (res.changed) start_clothes_rebuild(char_hash_, l.pos, l.heading);
    }

    restore_applied_for_ = remote_.peer_name;
    if (from_backup)
        toast(log::format("Host had no save for you - restored your local backup (Wallet=$%lld Bank=$%lld)",
                          static_cast<long long>(r.wallet_cash), static_cast<long long>(r.bank_cash)));
    else
        toast(log::format("Host restored your save! Wallet=$%lld Bank=$%lld Car='%s'",
                          static_cast<long long>(r.wallet_cash), static_cast<long long>(r.bank_cash),
                          profile_.get().personal_vehicle_name.c_str()));
}

// Player 2 for this exact frame: the net thread's sample is up to a few ms old, so carry
// it forward along its velocity (capped at 50 ms) before using it.
void Runtime::run_world_sync(Entity me, bool live, bool in_vehicle, const std::array<float, 3>& pos, uint64_t now) {
    const bool on = world_sync_enabled_ && remote_.peer_connected;
    const Entity my_veh = live && in_vehicle ? natives_.get_vehicle_ped_is_using(me) : Entity{};
    if (role_ == Role::Host) {
        world_in_.clear();
        if (!on) world_host_.reset();
        if (!on || !live) return;
        std::vector<WorldPlayer> players{{pos, in_vehicle}};
        if (remote_.player) players.push_back({remote_.player->pos, (remote_.player->flags & FLAG_IN_VEHICLE) != 0});
        // Our own ped first (the census checks whether scan handles compare equal to it).
        std::vector<Entity> ex{me, my_veh, p2_.ped(), p2_.vehicle(), personal_veh_, saved_story_ped_, borrowed_npc_ped_};
        for (Entity v : p2_.my_vehicles()) ex.push_back(v);  // cars Player 2 knows by id (shared ones they took)
        if (auto out = world_host_.tick(now, players, ex, pending_events_)) world_out_ = std::move(*out);
        return;
    }
    if (!on) {
        world_in_.clear();
        world_mirror_.despawn_all(pending_events_);
        return;
    }
    for (const auto& w : world_in_) world_mirror_.on_packet(w, now);
    world_in_.clear();
    if (!live) return;
    const std::vector<Entity> ex{me, p2_.ped(), p2_.vehicle(), personal_veh_, saved_story_ped_, borrowed_npc_ped_};
    world_mirror_.tick(frames_run_, now, me, pos, my_veh, ex, pending_events_);
}

void Runtime::run_player2(Entity me, bool live, uint64_t capture_ms) {
    if (!remote_.peer_connected) {
        p2_.despawn(pending_events_);
        return;
    }
    if (!live) return;
    std::optional<PlayerState> rp = remote_.player;
    std::optional<VehicleState> rv = remote_.vehicle;
    const float dt = std::clamp(float(int64_t(capture_ms) - int64_t(remote_.sample_ms)), 0.0f, 50.0f) / 1000.0f;
    if (rp)
        for (int i = 0; i < 3; ++i) rp->pos[i] += rp->vel[i] * dt;
    if (rv && rv->occupied)
        for (int i = 0; i < 3; ++i) rv->pos[i] += rv->vel[i] * dt;
    p2_.set_parked_story_ped(saved_story_ped_);
    p2_.update(me, char_hash_, frames_run_, rp ? &*rp : nullptr, rv ? &*rv : nullptr,
               remote_.outfit ? &*remote_.outfit : nullptr, pending_events_);
    if (frames_run_ % 120 == 0) p2_.prune_my_vehicle_ids();
    if (pending_events_.size() > 64) pending_events_.erase(pending_events_.begin(), pending_events_.end() - 64);
}

}  // namespace

Shared& shared() { return g_shared; }

InstallResult install(const rage::GameImage& img, Role role, const std::string& player_name,
                      const std::filesystem::path& data_dir) {
    InstallResult res;
    auto natives = NativeTable::scan_image(img.base, img.size);
    res.natives = natives.size();
    if (natives.size() < 1000) {
        res.error = log::format("native scan only found %zu handlers (expected ~6820 on 1.0.2.1)", natives.size());
        return res;
    }
    auto ped_addr = natives.get(rage::id::PLAYER_PED_ID);
    if (!ped_addr) {
        res.error = "PLAYER_PED_ID native not found";
        return res;
    }
    if (!natives.get(rage::id::GET_FRAME_COUNT) || !natives.get(rage::id::GET_ID_OF_THIS_THREAD)) {
        res.error = "GET_FRAME_COUNT or GET_ID_OF_THIS_THREAD native not found";
        return res;
    }

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        res.error = log::format("MH_Initialize failed (%d)", static_cast<int>(st));
        return res;
    }
    void* orig = nullptr;
    st = MH_CreateHook(reinterpret_cast<void*>(*ped_addr), reinterpret_cast<void*>(&hk_player_ped_id), &orig);
    if (st != MH_OK) {
        res.error = log::format("MH_CreateHook(PLAYER_PED_ID) failed (%d)", static_cast<int>(st));
        return res;
    }
    g_orig_player_ped_id.store(reinterpret_cast<uintptr_t>(orig));
    g_hook_target.store(*ped_addr);
    // Our own PLAYER_PED_ID calls go straight to the original, not through the detour.
    natives.override_handler(rage::id::PLAYER_PED_ID, reinterpret_cast<uintptr_t>(orig));

    {
        std::lock_guard lk(g_runtime_mu);
        g_runtime = std::make_unique<Runtime>(std::move(natives), role, img.base, img.size, player_name, data_dir);
    }
    {
        std::lock_guard lk(g_shared.mu);
        g_shared.game.hook_installed = true;
        g_shared.game.natives_bound = res.natives;
    }
    st = MH_EnableHook(reinterpret_cast<void*>(*ped_addr));
    if (st != MH_OK) {
        res.error = log::format("MH_EnableHook(PLAYER_PED_ID) failed (%d)", static_cast<int>(st));
        return res;
    }
    res.ok = true;
    return res;
}

void set_frame_listener(void (*fn)()) { g_frame_listener.store(fn); }

void uninstall() {
    g_frame_listener.store(nullptr);
    if (auto target = g_hook_target.exchange(0)) {
        MH_DisableHook(reinterpret_cast<void*>(target));
    }
}

}  // namespace coop::engine
