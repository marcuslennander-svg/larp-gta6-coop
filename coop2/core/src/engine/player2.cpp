#include "engine/player2.h"

#include <algorithm>
#include <cmath>

#include "proto/hash.h"
#include "proto/playout.h"
#include "rage/wardrobe.h"
#include "util/log.h"

namespace coop::engine {
namespace {

using rage::Entity;
using rage::Vec3;

constexpr uint64_t kIdentHoldFrames = 25;        // P2's character/model must hold this long
constexpr uint64_t kPerscharRecheckFrames = 300;  // re-check an unavailable protagonist
constexpr size_t kMaxMyVehIds = 32;
constexpr float kPi = 3.14159265358979f;
constexpr float kTau = 6.28318530717959f;

bool valid_world_pos(const Vec3f& p) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
           (std::fabs(p[0]) > 0.01f || std::fabs(p[1]) > 0.01f || std::fabs(p[2]) > 0.01f);
}

float dist3(const Vec3f& a, const Vec3f& b) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

uint64_t default_ped_model() {
    static const uint64_t k = model_key(kDefaultP2PedModel);
    return k;
}
uint64_t default_vehicle_model() {
    static const uint64_t k = model_key(kDefaultP2VehicleModel);
    return k;
}

std::string hex64(uint64_t v) { return log::format("0x%016llX", static_cast<unsigned long long>(v)); }

}  // namespace

std::string Player2::Body::describe() const {
    return perschar ? std::string(char_display_name(char_hash)) : "model " + hex64(model);
}

bool Player2::ped_alive() const { return ped_.valid() && n_.does_entity_exist(ped_); }
bool Player2::veh_alive() const { return veh_.valid() && n_.does_entity_exist(veh_); }
std::optional<Vec3> Player2::ped_pos() const { return ped_alive() ? n_.get_entity_coords(ped_) : std::nullopt; }

// ---------------------------------------------------------------------------------------
// our own vehicle ids

uint32_t Player2::my_vehicle_id(Entity veh) {
    for (auto& [e, id] : my_veh_ids_)
        if (e == veh) return id;
    uint32_t id = next_my_veh_id_;
    // Stay clear of the flag bit and of the legacy id when wrapping.
    // ... and below the shared traffic ids.
    uint32_t nx = next_my_veh_id_ + 1;
    next_my_veh_id_ = nx < kVehIdFirst || nx >= kVehIdWorldBase ? kVehIdFirst : nx;
    if (my_veh_ids_.size() >= kMaxMyVehIds) my_veh_ids_.erase(my_veh_ids_.begin());
    my_veh_ids_.push_back({veh, id});
    return id;
}

uint32_t Player2::vehicle_net_id_for(Entity veh) {
    if (veh == veh_ && veh_remote_id_ >= kVehIdFirst) return kVehIdReceiverOwned | veh_remote_id_;
    return my_vehicle_id(veh);
}

void Player2::name_my_vehicle(Entity veh, uint32_t id) {
    for (auto& [e, i] : my_veh_ids_)
        if (e == veh) return;  // keeps the id Player 2 already knows it by
    std::erase_if(my_veh_ids_, [&](auto& p) { return p.second == id; });
    if (my_veh_ids_.size() >= kMaxMyVehIds) my_veh_ids_.erase(my_veh_ids_.begin());
    my_veh_ids_.push_back({veh, id});
}

std::vector<Entity> Player2::my_vehicles() const {
    std::vector<Entity> v;
    for (auto& [e, i] : my_veh_ids_) v.push_back(e);
    return v;
}

std::optional<Entity> Player2::my_vehicle_by_id(uint32_t id) {
    for (auto& [e, i] : my_veh_ids_)
        if (i == id && n_.does_entity_exist(e)) return e;
    // One of our traffic cars they got into (host): the real car, ours from now on.
    if (auto w = world_vehicle_id(id); w && world_car_lookup_)
        if (auto e = world_car_lookup_(*w)) {
            name_my_vehicle(*e, id);
            return e;
        }
    return std::nullopt;
}

void Player2::prune_my_vehicle_ids() {
    std::erase_if(my_veh_ids_, [&](auto& p) { return !n_.does_entity_exist(p.first); });
}

// ---------------------------------------------------------------------------------------
// helpers

void attach_blip(const rage::NativeTable& n, int32_t& slot, Entity e, Vec3 pos, const char* style, const char* icon,
                 bool pulse) {
    if (slot) n.remove_blip(slot);
    int32_t b = n.blip_add_for_coords(joaat(style), pos);
    if (b) {
        n.blip_set_sprite(b, joaat(icon));
        b = n.blip_attach_to_entity(b, e);
        n.blip_set_scale(b, 1.0f);
        if (pulse) n.blip_add_modifier(b, joaat("blip_modifier_pulse_forever"));
        slot = b;
    }
}

void Player2::attach_blip(int32_t& slot, Entity e, Vec3 pos, const char* style, const char* icon, bool pulse) const {
    engine::attach_blip(n_, slot, e, pos, style, icon, pulse);
}

Player2::Body Player2::current_body() const {
    Body b;
    b.perschar = is_perschar_;
    if (is_perschar_) b.char_hash = perschar_hash_;
    else b.model = requested_model_;
    return b;
}

// Their protagonist when it is free in our world and unlocked in our save, else a ped of
// their model.
Player2::Body Player2::desired_body(const PlayerState& rp, uint32_t local_char_hash, uint64_t frame) {
    Body model;
    model.model = rp.model_key ? rp.model_key : default_ped_model();
    if (!is_story_char(rp.char_hash) || rp.char_hash == local_char_hash) return model;
    if (perschar_unavail_ && perschar_unavail_->first == rp.char_hash &&
        frame - perschar_unavail_->second < kPerscharRecheckFrames)
        return model;
    Entity pc = n_.create_persistent_character(rp.char_hash);
    if (n_.is_persistent_character_valid(pc)) {
        perschar_unavail_.reset();
        Body b;
        b.perschar = true;
        b.char_hash = rp.char_hash;
        return b;
    }
    perschar_unavail_ = std::pair{rp.char_hash, frame};
    return model;
}

void Player2::release_ped() {
    n_.remove_blip(ped_blip_);
    if (ped_alive()) {
        if (!is_perschar_) {
            n_.delete_ped(ped_);
        } else if (parked_story_.valid() && ped_ == parked_story_) {
            // It was wearing our own parked story ped: park it again.
            n_.clear_ped_tasks_immediately(ped_);
            n_.set_entity_visible(ped_, false);
            n_.set_entity_collision(ped_, false);
            n_.freeze_entity_position(ped_, true);
        } else if (pinned_) {
            n_.freeze_entity_position(ped_, false);  // hand Jason/Lucia back unfrozen
        }
    }
    ped_ = {};
    is_perschar_ = false;
    perschar_hash_ = 0;
    requested_model_ = 0;
    last_applied_outfit_.reset();
    last_task_target_.reset();
    last_moving_ = false;
    last_weapon_ = 0;
    pinned_ = false;
    exit_frame_.reset();
}

void Player2::set_pinned(bool pin) {
    if (pinned_ != pin) {
        n_.freeze_entity_position(ped_, pin);
        pinned_ = pin;
    }
}

std::optional<int> Player2::pick_seat(Entity veh, int wanted) const {
    auto free_for_p2 = [&](int seat) {
        Entity who = n_.get_ped_in_vehicle_seat(veh, seat);
        return who == ped_ || !who.valid() || !n_.does_entity_exist(who);
    };
    if (free_for_p2(wanted)) return wanted;
    for (int s : {-1, 0, 1, 2})
        if (s != wanted && free_for_p2(s)) return s;
    return std::nullopt;
}

// Moves a car along the path the other player drives it (or parks it where they left it).
void Player2::drive_toward(Entity veh, const VehicleState& rv) const {
    auto c = n_.get_entity_coords(veh);
    Vec3f cur = c ? c->arr() : rv.pos;
    if (rv.occupied) {
        float dist = dist3(cur, rv.pos);
        float snap_at = std::min(10.0f + rv.speed * 0.25f, 25.0f);  // fast cars move metres per snapshot
        if (dist > snap_at) {
            n_.set_entity_coords_no_offset(veh, Vec3::of(rv.pos));
            n_.set_entity_heading(veh, rv.heading);
            n_.set_entity_velocity(veh, Vec3::of(rv.vel));
        } else if (rv.speed < 0.25f && dist < 0.8f) {
            n_.set_entity_velocity(veh, Vec3{});
            n_.set_entity_heading(veh, lerp_angle_rad(n_.get_entity_heading(veh), rv.heading, 0.35f));
        } else {
            // Their velocity plus a pull toward where they are, capped at 6 m/s so a late
            // snapshot nudges the car instead of making it lurch.
            float corr[3] = {(rv.pos[0] - cur[0]) * 3.2f, (rv.pos[1] - cur[1]) * 3.2f,
                             std::clamp(rv.pos[2] - cur[2], -2.5f, 2.5f) * 1.8f};
            float cxy = std::sqrt(corr[0] * corr[0] + corr[1] * corr[1]);
            if (cxy > 6.0f) {
                corr[0] *= 6.0f / cxy;
                corr[1] *= 6.0f / cxy;
            }
            n_.set_entity_velocity(veh, Vec3::of({rv.vel[0] + corr[0], rv.vel[1] + corr[1], rv.vel[2] + corr[2]}));
            float cur_h = n_.get_entity_heading(veh);
            float diff = std::fmod(rv.heading - cur_h + kPi, kTau);
            if (diff < 0) diff += kTau;
            diff -= kPi;
            if (std::fabs(diff) > 0.006f)  // leave a car going straight to its own physics
                n_.set_entity_heading(veh, lerp_angle_rad(cur_h, rv.heading, std::fabs(diff) > 0.3f ? 0.6f : 0.42f));
            n_.set_vehicle_steer_bias(veh, rv.steer);
        }
    } else if (dist3(cur, rv.pos) > 12.0f) {
        n_.set_entity_coords_no_offset(veh, Vec3::of(rv.pos));
        n_.set_entity_heading(veh, rv.heading);
    }
}

// A freshly spawned / claimed ped becomes Player 2.
void Player2::adopt_ped(Entity ped, const PlayerState* rp) {
    n_.harden_puppet_ped(ped);
    n_.give_weapon_loadout_by_idx(ped, 0);
    if (rp && valid_world_pos(rp->pos)) {
        n_.set_entity_coords_no_offset(ped, Vec3::of(rp->pos));
        n_.set_entity_heading(ped, rp->heading);
    }
    ped_ = ped;
    last_weapon_ = 0;
    last_moving_ = false;
    last_task_target_.reset();
    pinned_ = false;
    exit_frame_.reset();
    auto pos = n_.get_entity_coords(ped);
    attach_blip(ped_blip_, ped, pos ? *pos : (rp ? Vec3::of(rp->pos) : Vec3{}), "blip_style_friendly",
                "blip_npc_large", true);
}

// Claiming their protagonist, or rebuilding it so new clothes show.
void Player2::tick_perschar_job(Entity me, const PlayerState* rp, std::vector<std::string>& events) {
    if (!perschar_job_) return;
    PerscharJob j = *perschar_job_;
    perschar_job_.reset();
    using S = PerscharJob::Stage;
    if (j.stage == S::WaitDespawn) {
        if (!n_.does_entity_exist(n_.get_perschar_ped_index(j.pc)) || j.frames >= 45) {
            (void)n_.force_spawn_perschar(j.pc);
            perschar_job_ = PerscharJob{j.char_hash, j.pc, 0, S::WaitRespawn};
        } else {
            ++j.frames;
            perschar_job_ = j;
        }
        return;
    }
    Entity ped = n_.get_perschar_ped_index(j.pc);
    if (n_.does_entity_exist(ped) && ped != me) {
        n_.freeze_entity_position(ped, false);  // it may be parked (frozen, no collision)
        n_.set_entity_collision(ped, true);
        adopt_ped(ped, rp);
        is_perschar_ = true;
        perschar_hash_ = j.char_hash;
        events.push_back(log::format(j.stage == S::Claim ? "PLAYER 2 (%s) VISIBLE IN WORLD"
                                                         : "Applied Player 2 synced clothes to %s!",
                                     char_display_name(j.char_hash)));
    } else if (j.frames >= 150) {
        if (j.stage == S::Claim) ped_spawn_cooldown_ = 120;
        else events.push_back(log::format("Player 2 %s did not come back after the clothes change; respawning",
                                          char_display_name(j.char_hash)));
    } else {
        ++j.frames;
        perschar_job_ = j;
    }
}

// Their outfit on their story character's wardrobe here; a change needs a rebuild to show.
void Player2::apply_outfit(const OutfitSync& o, std::vector<std::string>& events) {
    auto r = rage::apply_outfit_to_inventory(n_, ped_, perschar_hash_, o);
    last_applied_outfit_ = o;
    events.push_back(log::format("Wardrobe sync for %s: matched %zu/%zu worn items (preset=0x%08X, rebuild=%s)",
                                 char_display_name(perschar_hash_), r.matched, r.requested, o.outfit_hash,
                                 r.changed ? "true" : "false"));
    if (!r.changed) return;
    Entity pc = n_.create_persistent_character(perschar_hash_);
    if (!n_.is_persistent_character_valid(pc)) return;
    n_.force_despawn_perschar(pc);
    perschar_job_ = PerscharJob{perschar_hash_, pc, 0, PerscharJob::Stage::WaitDespawn};
}

// ---------------------------------------------------------------------------------------
// per frame

void Player2::update(Entity me, uint32_t local_char_hash, uint64_t frame, const PlayerState* rp,
                     const VehicleState* rv_in, const OutfitSync* outfit, std::vector<std::string>& events) {
    const bool ident_stable = rp ? ident_.update({rp->char_hash, rp->model_key}, frame, kIdentHoldFrames)
                                 : (ident_.reset(), false);
    ident_stable_ = ident_stable;

    // --- A. body ---
    const bool alive = ped_alive();
    if (!alive) {
        ped_ = {};
        is_perschar_ = false;
        perschar_hash_ = 0;
        n_.remove_blip(ped_blip_);
    }

    if (rp) {
        // Both on the same protagonist: the joiner's game moves the joiner off it. Until
        // then keep the puppet we have instead of rebuilding it.
        const bool same_story = is_story_char(rp->char_hash) && rp->char_hash == local_char_hash;
        if (same_story && ident_stable && !same_char_notified_) {
            same_char_notified_ = true;
            events.push_back(log::format("Both players are on %s (the host keeps it, the joiner moves to %s)",
                                         char_display_name(rp->char_hash),
                                         char_display_name(other_story_char(rp->char_hash))));
        } else if (!same_story) {
            same_char_notified_ = false;
        }

        if (alive && ident_stable && !same_story && !perschar_job_ && !ped_spawner_.busy()) {
            Body cur = current_body();
            Body still{true, rp->char_hash, 0};
            if (!(cur == still)) {
                Body want = desired_body(*rp, local_char_hash, frame);
                if (!(want == cur)) {
                    events.push_back("Rebuilding Player 2: " + cur.describe() + " -> " + want.describe());
                    release_ped();
                    ++rebuilds_;
                }
            }
        }

        if (!ped_alive() && !perschar_job_ && !ped_spawner_.busy()) {
            if (ped_spawn_cooldown_ > 0) {
                --ped_spawn_cooldown_;
            } else if (ident_stable && valid_world_pos(rp->pos)) {
                Body want = desired_body(*rp, local_char_hash, frame);
                if (want.perschar) {
                    Entity pc = n_.create_persistent_character(want.char_hash);
                    if (n_.is_persistent_character_valid(pc)) {
                        if (!n_.does_entity_exist(n_.get_perschar_ped_index(pc))) (void)n_.force_spawn_perschar(pc);
                        perschar_job_ = PerscharJob{want.char_hash, pc, 0};
                        events.push_back(log::format("Claiming persistent %s for Player 2...",
                                                     char_display_name(want.char_hash)));
                    } else {
                        ped_spawn_cooldown_ = 30;
                    }
                } else {
                    requested_model_ = want.model;
                    ped_spawner_.start(n_, SpawnKind::Ped, want.model, default_ped_model(), Vec3::of(rp->pos),
                                       rp->heading);
                    events.push_back("Spawning Player 2 ped (model=" + hex64(want.model) + ")...");
                }
            }
        }
    }

    tick_perschar_job(me, rp, events);

    // Plain ped spawner.
    auto ps = ped_spawner_.tick(ctx_, n_);
    if (ps.state == SpawnOutcome::State::Ready) {
        adopt_ped(ps.entity, rp);
        is_perschar_ = false;
        perschar_hash_ = 0;
        events.push_back(log::format("PLAYER 2 PED VISIBLE IN WORLD! (model=%s, blip=%d)", hex64(ps.model_key).c_str(),
                                     ped_blip_));
    } else if (ps.state == SpawnOutcome::State::Failed) {
        ped_spawn_cooldown_ = 120;
        events.push_back("Player 2 ped spawn failed (will retry): " + ps.error);
    }

    // Their clothes, when they are a story character (Jason / Lucia) here.
    if (outfit && is_perschar_ && perschar_hash_ && !perschar_job_ && ped_alive() && outfit->char_hash == perschar_hash_ &&
        last_applied_outfit_ != *outfit)
        apply_outfit(*outfit, events);

    // --- B. their car ---
    // The last car snapshot outlives the ride: once they are on foot, their car is parked,
    // and one of ours is left to our game.
    std::optional<VehicleState> parked;
    bool drop_ride = false;
    if (rp && rv_in && rv_in->occupied && !(rp->flags & FLAG_IN_VEHICLE)) {
        if (receiver_owned_vehicle_id(rv_in->net_id)) {
            drop_ride = true;
        } else {
            parked = *rv_in;
            parked->occupied = false;
            parked->vel = {};
            parked->speed = 0;
        }
    }
    const VehicleState* rv = drop_ride ? nullptr : parked ? &*parked : rv_in;

    // Sitting in one of OUR cars (they see a copy): use the real one, no second copy.
    std::optional<Entity> in_my_car;
    if (rv && rv->occupied)
        if (auto id = receiver_owned_vehicle_id(rv->net_id)) in_my_car = my_vehicle_by_id(*id);

    // Their car is one of the host's traffic cars we show a copy of (joiner): that copy
    // becomes Player 2's car, so no second car appears.
    if (!in_my_car && rv && world_car_lookup_ && !receiver_owned_vehicle_id(rv->net_id) && rv->net_id != veh_remote_id_)
        if (auto w = world_vehicle_id(rv->net_id))
            if (auto e = world_car_lookup_(*w)) {
                if (veh_.valid() && veh_ != *e && n_.does_entity_exist(veh_)) {
                    n_.remove_blip(veh_blip_);
                    if (!(n_.is_ped_in_any_vehicle(me) && n_.get_vehicle_ped_is_using(me) == veh_)) n_.delete_vehicle(veh_);
                }
                veh_spawner_.cancel(ctx_.base(), n_);
                veh_ = *e;
                veh_remote_id_ = rv->net_id;
                veh_model_ = rv->model_key;
                auto p = n_.get_entity_coords(veh_);
                attach_blip(veh_blip_, veh_, p ? *p : Vec3::of(rv->pos), "blip_style_personal_vehicle", "blip_car", false);
                events.push_back(log::format("PLAYER 2 took a shared traffic car (#%u) - no second car spawned", *w));
            }

    const bool v_alive = veh_alive();
    if (!v_alive) {
        veh_ = {};
        veh_model_ = 0;
        veh_remote_id_ = 0;
        n_.remove_blip(veh_blip_);
    }
    if (!in_my_car && rv && rv->model_key && valid_world_pos(rv->pos)) {
        uint32_t rid = receiver_owned_vehicle_id(rv->net_id) ? 0 : rv->net_id;
        bool model_changed = v_alive && veh_model_ != rv->model_key;
        // Older mods send id 1 for every car, so only ids we can tell apart count.
        bool car_changed = v_alive && rid >= kVehIdFirst && veh_remote_id_ >= kVehIdFirst && rid != veh_remote_id_;
        if ((!v_alive || model_changed || car_changed) && !veh_spawner_.busy() && veh_spawn_cooldown_ == 0) {
            if (v_alive) {
                n_.remove_blip(veh_blip_);
                if (n_.is_ped_in_any_vehicle(me) && n_.get_vehicle_ped_is_using(me) == veh_)
                    events.push_back("Player 2 changed cars - keeping the old one you are in");
                else
                    n_.delete_vehicle(veh_);
                veh_ = {};
                veh_model_ = 0;
                veh_remote_id_ = 0;
            }
            veh_pending_id_ = rid;
            veh_pending_model_ = rv->model_key;
            veh_spawner_.start(n_, SpawnKind::Vehicle, rv->model_key, default_vehicle_model(), Vec3::of(rv->pos),
                               rv->heading);
            events.push_back(log::format("Spawning Player 2 vehicle (model=%s, id=%u)...", hex64(rv->model_key).c_str(), rid));
        }
    }
    if (veh_spawn_cooldown_ > 0) --veh_spawn_cooldown_;

    auto vs = veh_spawner_.tick(ctx_, n_);
    if (vs.state == SpawnOutcome::State::Ready) {
        n_.setup_vehicle(vs.entity);
        veh_ = vs.entity;
        veh_remote_id_ = veh_pending_id_;
        // The model we ASKED for: comparing a fallback model would respawn the car forever.
        veh_model_ = veh_pending_model_;
        auto p = n_.get_entity_coords(veh_);
        attach_blip(veh_blip_, veh_, p ? *p : (rv ? Vec3::of(rv->pos) : Vec3{}), "blip_style_personal_vehicle",
                    "blip_car", false);
        events.push_back(log::format("PLAYER 2 VEHICLE VISIBLE IN WORLD! (model=%s, blip=%d)",
                                     hex64(vs.model_key).c_str(), veh_blip_));
    } else if (vs.state == SpawnOutcome::State::Failed) {
        veh_model_ = 0;
        veh_spawn_cooldown_ = 180;
        events.push_back("Player 2 vehicle spawn failed (will retry): " + vs.error);
    }

    // --- C. movement ---
    const bool p2_ok = ped_alive();
    const bool veh_ok = veh_alive();
    const bool p2_in_veh = (rp && (rp->flags & FLAG_IN_VEHICLE)) || (rv && rv->occupied);

    if (rv && valid_world_pos(rv->pos)) {
        if (in_my_car) {
            // They drive our car and we are not its driver: move it along their path.
            if (rv->seat_index == -1 && n_.get_ped_in_vehicle_seat(*in_my_car, -1) != me) drive_toward(*in_my_car, *rv);
        } else if (veh_ok) {
            if (n_.get_ped_in_vehicle_seat(veh_, -1) != me) drive_toward(veh_, *rv);
            if (veh_blip_ && n_.does_blip_exist(veh_blip_))
                if (auto c = n_.get_entity_coords(veh_)) n_.blip_set_coords(veh_blip_, *c);
        }
    }

    if (p2_ok && rp) {
        ++moves_;
        // The game's protagonist logic can hand Jason/Lucia their ambient behaviour back.
        if (is_perschar_ && frame % 60 == 0) n_.reassert_puppet_control(ped_);
        std::optional<Entity> seat_car = in_my_car ? in_my_car : (veh_ok ? std::optional<Entity>(veh_) : std::nullopt);
        if (p2_in_veh && seat_car) {
            set_pinned(false);
            exit_frame_.reset();
            last_task_target_.reset();
            last_moving_ = false;
            int wanted = rv ? rv->seat_index : -1;
            if (auto seat = pick_seat(*seat_car, wanted))
                if (n_.get_ped_in_vehicle_seat(*seat_car, *seat) != ped_) n_.set_ped_into_vehicle(ped_, *seat_car, *seat);
        } else if (valid_world_pos(rp->pos)) {
            if (n_.is_ped_in_any_vehicle(ped_)) {
                // Ask once and let the exit animation play; after ~2 s pull them out.
                set_pinned(false);
                if (!exit_frame_) {
                    n_.task_leave_any_vehicle(ped_);
                    exit_frame_ = frame;
                } else if (frame - *exit_frame_ > 120) {
                    n_.clear_ped_tasks_immediately(ped_);
                    n_.set_entity_coords_no_offset(ped_, Vec3::of(rp->pos));
                    n_.set_entity_heading(ped_, rp->heading);
                    exit_frame_.reset();
                }
                last_task_target_.reset();
            } else {
                exit_frame_.reset();
                move_on_foot(*rp, frame);
            }
            if (rp->weapon_hash && rp->weapon_hash != last_weapon_) {
                n_.set_current_ped_weapon(ped_, rp->weapon_hash);
                last_weapon_ = rp->weapon_hash;
            }
        }
        if (ped_blip_ && n_.does_blip_exist(ped_blip_))
            if (auto c = n_.get_entity_coords(ped_)) n_.blip_set_coords(ped_blip_, *c);
    }
}

void Player2::move_on_foot(const PlayerState& rp, uint64_t frame) {
    auto c = n_.get_entity_coords(ped_);
    Vec3f cur = c ? c->arr() : rp.pos;
    float dx = rp.pos[0] - cur[0], dy = rp.pos[1] - cur[1], dz = rp.pos[2] - cur[2];
    float dist_xy = std::sqrt(dx * dx + dy * dy);
    float dist_3d = std::sqrt(dx * dx + dy * dy + dz * dz);
    float vel_xy = std::sqrt(rp.vel[0] * rp.vel[0] + rp.vel[1] * rp.vel[1]);
    float eff_speed = std::max(rp.speed, vel_xy);

    if (dist_3d > 10.0f || std::fabs(dz) > 3.0f) {
        set_pinned(false);
        n_.clear_ped_tasks_immediately(ped_);
        n_.set_entity_coords_no_offset(ped_, Vec3::of(rp.pos));
        n_.set_entity_heading(ped_, rp.heading);
        last_task_target_.reset();
        last_moving_ = false;
    } else if (eff_speed > 0.18f || dist_xy > 0.30f) {
        set_pinned(false);
        // Continuous moveBlendRatio: 1 walk, 2 jog, 3 sprint.
        float blend = (rp.flags & FLAG_SPRINTING) || eff_speed > 4.4f ? 3.0f
                      : eff_speed > 2.2f ? 1.6f + std::clamp((eff_speed - 2.2f) / 2.2f, 0.0f, 1.0f) * 1.1f
                                         : 1.0f + std::clamp(eff_speed / 2.2f, 0.0f, 1.0f) * 0.6f;
        if (dist_xy > 2.4f) blend = 3.0f;
        else if (dist_xy > 1.2f) blend = std::max(blend, 2.1f);

        // A forward carrot so locomotion never stutters between updates.
        float dir_x, dir_y;
        if (vel_xy > 0.25f) {
            dir_x = rp.vel[0] / vel_xy;
            dir_y = rp.vel[1] / vel_xy;
        } else if (dist_xy > 0.05f) {
            dir_x = dx / dist_xy;
            dir_y = dy / dist_xy;
        } else {
            dir_x = -std::sin(rp.heading);
            dir_y = std::cos(rp.heading);
        }
        float lead = std::clamp(eff_speed * 0.45f + 0.85f, 0.85f, 3.0f);
        std::array<float, 3> look{rp.pos[0] + dir_x * lead, rp.pos[1] + dir_y * lead, rp.pos[2]};
        bool target_shifted = !last_task_target_ || dist3(*last_task_target_, look) > 0.35f;
        bool blend_changed = std::fabs(blend - last_blend_) > 0.35f;
        bool interval = frame - last_task_frame_ >= 6;
        if (!last_moving_ || blend_changed || (target_shifted && interval)) {
            last_task_frame_ = frame;
            last_task_target_ = look;
            last_moving_ = true;
            last_blend_ = blend;
            n_.task_go_straight_to_coord(ped_, Vec3::of(look), blend, rp.heading);
        }
        // Gentle velocity spring when lagging (keeps the ped glued without killing leg anims).
        if (dist_xy > 0.55f) {
            float vz = rp.vel[2] > 1.8f && dz > 0.35f ? rp.vel[2] : 0.0f;
            n_.set_entity_velocity(ped_, Vec3::of({rp.vel[0] + dx * 2.2f, rp.vel[1] + dy * 2.2f, vz}));
        } else if (rp.vel[2] > 2.2f && dz > 0.4f) {
            n_.set_entity_velocity(ped_, Vec3::of(rp.vel));
        }
    } else {
        // Stopped: idle stance, turn smoothly toward their heading.
        if (last_moving_) {
            n_.clear_ped_tasks_immediately(ped_);
            last_moving_ = false;
            last_task_target_.reset();
        }
        float ped_speed = n_.get_entity_speed(ped_);
        if (is_perschar_) {
            // An idle story character gets the game's own tasks: freeze it in place.
            if (!pinned_ && ped_speed < 0.6f) {
                n_.clear_ped_tasks_immediately(ped_);
                set_pinned(true);
            }
        } else if (ped_speed > 0.8f) {
            n_.clear_ped_tasks_immediately(ped_);  // something else walks our idle puppet
        }
        n_.set_entity_heading(ped_, lerp_angle_rad(n_.get_entity_heading(ped_), rp.heading, 0.32f));
    }
}

void Player2::despawn(std::vector<std::string>& events) {
    ped_spawner_.cancel(ctx_.base(), n_);
    veh_spawner_.cancel(ctx_.base(), n_);
    perschar_job_.reset();
    ident_.reset();
    ident_stable_ = false;
    last_applied_outfit_.reset();
    perschar_unavail_.reset();
    same_char_notified_ = false;
    bool removed = false;
    if (ped_.valid()) {
        removed |= !is_perschar_ && n_.does_entity_exist(ped_);
        release_ped();
    } else if (ped_blip_) {
        n_.remove_blip(ped_blip_);
    }
    if (veh_blip_) n_.remove_blip(veh_blip_);
    if (veh_.valid()) {
        if (n_.does_entity_exist(veh_)) {
            Entity me = n_.player_ped_id();
            bool inside = me.valid() && n_.is_ped_in_any_vehicle(me) && n_.get_vehicle_ped_is_using(me) == veh_;
            if (!inside) {  // leave the car to us if we sit in it
                n_.delete_vehicle(veh_);
                removed = true;
            }
        }
        veh_ = {};
        veh_model_ = 0;
    }
    veh_remote_id_ = 0;
    veh_pending_id_ = 0;
    if (removed) events.push_back("Peer disconnected - cleaned up Player 2 entities & blips.");
}

}  // namespace coop::engine
