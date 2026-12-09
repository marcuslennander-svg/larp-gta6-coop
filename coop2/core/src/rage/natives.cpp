#include "rage/natives.h"

#include <algorithm>
#include <cmath>

#include "proto/hash.h"
#include "rage/seh.h"

namespace rage {
namespace {

inline uint32_t rd32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
inline uint16_t rd16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

inline bool b8(const std::optional<Ret>& r) { return r && ((*r)[0] & 0xFF) != 0; }
inline Entity ent(const std::optional<Ret>& r) { return r ? Entity{(*r)[0], (*r)[1]} : kNone; }
inline uint64_t u(int32_t v) { return static_cast<uint64_t>(static_cast<uint32_t>(v)); }

}  // namespace

NativeTable NativeTable::scan_image(uintptr_t base, size_t size) {
    NativeTable t;
    if (base == 0 || size < 0x1000) return t;
    const auto* img = reinterpret_cast<const uint8_t*>(base);
    if (img[0] != 'M' || img[1] != 'Z') return t;
    size_t e_lfanew = rd32(img + 0x3C);
    if (e_lfanew + 0x108 > size || std::memcmp(img + e_lfanew, "PE\0\0", 4) != 0) return t;

    size_t fh = e_lfanew + 4;
    size_t nsec = rd16(img + fh + 2);
    size_t opt_size = rd16(img + fh + 16);
    size_t opt = fh + 20;
    size_t dd_exc = opt + 0x88;  // DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION]
    if (dd_exc + 8 > size) return t;
    size_t pdata_rva = rd32(img + dd_exc);
    size_t pdata_size = rd32(img + dd_exc + 4);

    size_t text_start = 0, text_end = 0;
    size_t table = opt + opt_size;
    for (size_t i = 0; i < std::min<size_t>(nsec, 32); ++i) {
        size_t off = table + i * 40;
        if (off + 40 > size) break;
        if (std::memcmp(img + off, ".text", 5) == 0) {
            text_start = rd32(img + off + 12);
            text_end = std::min(size, text_start + rd32(img + off + 8));
            break;
        }
    }
    if (text_start == 0 || pdata_rva == 0 || pdata_rva + pdata_size > size) return t;

    std::unordered_map<uint64_t, uint32_t> seen;
    seen.reserve(8192);
    t.map_.reserve(8192);
    const size_t count = pdata_size / 12;  // RUNTIME_FUNCTION: begin, end, unwind (u32 each)
    for (size_t i = 0; i < count; ++i) {
        size_t entry = pdata_rva + i * 12;
        size_t begin = rd32(img + entry), end = rd32(img + entry + 4);
        if (begin < text_start || end > text_end || end <= begin || end - begin < 0x10) continue;
        const size_t fn_len = end - begin;
        const size_t scan_len = std::min<size_t>(fn_len, 0x50);
        const uint8_t* f = img + begin;
        for (size_t o = 0; o + 4 <= scan_len; ++o) {
            // cmp dword ptr [rcx+10h], 0  ->  83 79 10 00
            if (f[o] != 0x83 || f[o + 1] != 0x79 || f[o + 2] != 0x10 || f[o + 3] != 0x00) continue;
            std::optional<size_t> target;
            size_t k_max = std::min(o + 16, fn_len >= 6 ? fn_len - 6 : 0);
            for (size_t k = o + 4; k < k_max; ++k) {
                if (f[k] == 0x78) {  // js rel8
                    auto tgt = static_cast<ptrdiff_t>(begin + k + 2) + static_cast<int8_t>(f[k + 1]);
                    if (tgt >= static_cast<ptrdiff_t>(text_start)) target = static_cast<size_t>(tgt);
                    break;
                }
                if (f[k] == 0x0F && f[k + 1] == 0x88) {  // js rel32
                    auto tgt = static_cast<ptrdiff_t>(begin + k + 6) +
                               static_cast<int32_t>(rd32(f + k + 2));
                    if (tgt >= static_cast<ptrdiff_t>(text_start)) target = static_cast<size_t>(tgt);
                    break;
                }
            }
            if (target && *target >= text_start && *target + 24 <= text_end) {
                const uint8_t* cold = img + *target;
                for (size_t k = 0; k < 14; ++k) {
                    // mov r64, imm64 (REX.W B8+r): the native's id
                    if ((cold[k] == 0x48 || cold[k] == 0x49) && cold[k + 1] >= 0xB8 &&
                        cold[k + 1] <= 0xBF) {
                        uint64_t nid;
                        std::memcpy(&nid, cold + k + 2, 8);
                        if (++seen[nid] == 1) t.map_[nid] = base + begin;
                        else t.map_.erase(nid);  // ambiguous: drop it
                        break;
                    }
                }
            }
            break;
        }
    }
    return t;
}

std::optional<uintptr_t> NativeTable::get(uint64_t native_id) const {
    auto it = map_.find(native_id);
    if (it == map_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::pair<uint64_t, uintptr_t>> NativeTable::entries() const {
    return {map_.begin(), map_.end()};
}

std::optional<Ret> NativeTable::call(uint64_t native_id, const uint64_t* args, size_t argc) const {
    auto h = get(native_id);
    if (!h) return std::nullopt;
    uint64_t buf[32] = {};
    argc = std::min<size_t>(argc, 32);
    if (argc) std::memcpy(buf, args, argc * 8);
    Ret ret{};
    NativeContext ctx{argc ? buf : nullptr, ret.data(), static_cast<int32_t>(argc), 4};
    if (seh_call_native(reinterpret_cast<void*>(*h), &ctx) != 0) return std::nullopt;
    return ret;
}

std::optional<Ret> NativeTable::call(uint64_t native_id, std::initializer_list<uint64_t> args) const {
    return call(native_id, args.begin(), args.size());
}

// --- player & frame ---

Entity NativeTable::player_ped_id() const { return ent(call(id::PLAYER_PED_ID, {})); }

int32_t NativeTable::get_player_index() const {
    auto r = call(id::GET_PLAYER_INDEX, {});
    return r ? static_cast<int32_t>((*r)[0]) : 0;
}

bool NativeTable::change_player_ped(Entity ped) const {
    if (!ped.valid()) return false;
    uint64_t pidx = u(get_player_index());
    return b8(call(id::CHANGE_PLAYER_PED, {pidx, ped.a, ped.b, 1, 0, 0}));
}

int64_t NativeTable::get_frame_count() const {
    auto r = call(id::GET_FRAME_COUNT, {});
    return r ? static_cast<int32_t>((*r)[0]) : -1;
}

int64_t NativeTable::get_id_of_this_thread() const {
    auto r = call(id::GET_ID_OF_THIS_THREAD, {});
    return r ? static_cast<int32_t>((*r)[0]) : -1;
}

// --- persistent characters ---

Entity NativeTable::create_persistent_character(uint32_t char_hash) const {
    return ent(call(id::CREATE_PERSISTENT_CHARACTER, {char_hash}));
}

bool NativeTable::is_persistent_character_valid(Entity pc) const {
    return pc.valid() && b8(call(id::IS_PERSISTENT_CHARACTER_VALID, {pc.a, pc.b}));
}

Entity NativeTable::get_perschar_ped_index(Entity pc) const {
    return pc.valid() ? ent(call(id::GET_PERSCHAR_PED_INDEX, {pc.a, pc.b})) : kNone;
}

Entity NativeTable::force_spawn_perschar(Entity pc) const {
    return pc.valid() ? ent(call(id::FORCE_SPAWN_PERSCHAR, {pc.a, pc.b})) : kNone;
}

void NativeTable::force_despawn_perschar(Entity pc) const {
    if (pc.valid()) call(id::FORCE_DESPAWN_PERSCHAR, {pc.a, pc.b});
}

uint32_t NativeTable::get_perschar_outfit(uint32_t char_hash) const {
    auto r = call(id::GET_PERSCHAR_OUTFIT, {char_hash});
    return r ? static_cast<uint32_t>((*r)[0]) : 0;
}

void NativeTable::set_perschar_outfit(uint32_t char_hash, uint32_t outfit_hash) const {
    call(id::SET_PERSCHAR_OUTFIT, {char_hash, outfit_hash});
}

// --- entity ---

bool NativeTable::does_entity_exist(Entity e) const {
    return e.valid() && b8(call(id::DOES_ENTITY_EXIST, {e.a, e.b}));
}

std::optional<Vec3> NativeTable::get_entity_coords(Entity e) const {
    auto r = call(id::GET_ENTITY_COORDS, {e.a, e.b, 0});
    if (!r) return std::nullopt;
    return Vec3::from_cells(r->data());
}

void NativeTable::set_entity_coords_no_offset(Entity e, Vec3 pos) const {
    auto p = pos.cells();
    call(id::SET_ENTITY_COORDS_NO_OFFSET, {e.a, e.b, p[0], p[1], 1, 1, 0, f2u(-1.0f)});
}

float NativeTable::get_entity_heading(Entity e) const {
    auto r = call(id::GET_ENTITY_HEADING, {e.a, e.b});
    return r ? u2f(static_cast<uint32_t>((*r)[0])) : 0.0f;
}

void NativeTable::set_entity_heading(Entity e, float heading_rad) const {
    call(id::SET_ENTITY_HEADING, {e.a, e.b, f2u(heading_rad)});
}

float NativeTable::get_entity_speed(Entity e) const {
    auto r = call(id::GET_ENTITY_SPEED, {e.a, e.b});
    return r ? u2f(static_cast<uint32_t>((*r)[0])) : 0.0f;
}

void NativeTable::set_entity_velocity(Entity e, Vec3 vel) const {
    auto v = vel.cells();
    call(id::SET_ENTITY_VELOCITY, {e.a, e.b, v[0], v[1]});
}

uint64_t NativeTable::get_entity_model(Entity e) const {
    auto r = call(id::GET_ENTITY_MODEL, {e.a, e.b});
    return r ? (*r)[0] : 0;
}

void NativeTable::set_entity_visible(Entity e, bool visible) const {
    call(id::SET_ENTITY_VISIBLE, {e.a, e.b, uint64_t(visible)});
}

void NativeTable::set_entity_as_mission_entity(Entity e) const {
    call(id::SET_ENTITY_AS_MISSION_ENTITY, {e.a, e.b, 1, 1});
}

void NativeTable::set_entity_invincible(Entity e, bool on) const {
    call(id::SET_ENTITY_INVINCIBLE, {e.a, e.b, uint64_t(on)});
}

void NativeTable::freeze_entity_position(Entity e, bool freeze) const {
    call(id::FREEZE_ENTITY_POSITION, {e.a, e.b, uint64_t(freeze)});
}

void NativeTable::set_entity_collision(Entity e, bool on) const {
    call(id::SET_ENTITY_COLLISION, {e.a, e.b, uint64_t(on), uint64_t(on), 0});
}

void NativeTable::delete_ped(Entity e) const {
    if (!e.valid()) return;
    set_entity_as_mission_entity(e);
    Entity cell = e;  // the native takes a pointer to the handle and clears it
    call(id::DELETE_PED, {reinterpret_cast<uint64_t>(&cell)});
}

void NativeTable::delete_vehicle(Entity e) const {
    if (!e.valid()) return;
    set_entity_as_mission_entity(e);
    Entity cell = e;
    call(id::DELETE_VEHICLE, {reinterpret_cast<uint64_t>(&cell)});
}

void NativeTable::suppress_ambient_population_this_frame() const {
    const uint64_t zero = f2u(0.0f);
    for (uint64_t nid : {id::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME, id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_A_THIS_FRAME,
                         id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_B_THIS_FRAME, id::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME,
                         id::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME,
                         id::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME})
        call(nid, {zero});
}

// --- streaming ---

void NativeTable::request_model(uint64_t model_key) const { call(id::REQUEST_MODEL, {model_key, 0}); }

bool NativeTable::has_model_loaded(uint64_t model_key) const {
    return b8(call(id::HAS_MODEL_LOADED, {model_key}));
}

void NativeTable::set_model_as_no_longer_needed(uint64_t model_key) const {
    call(id::SET_MODEL_AS_NO_LONGER_NEEDED, {model_key});
}

// --- peds & tasks ---

void NativeTable::harden_puppet_ped(Entity ped) const {
    set_entity_visible(ped, true);
    set_entity_as_mission_entity(ped);
    set_entity_invincible(ped, true);
    call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, {ped.a, ped.b, 1});
    call(id::SET_PED_KEEP_TASK, {ped.a, ped.b, 1});
    call(id::SET_PED_FLEE_ATTRIBUTES, {ped.a, ped.b, 0, 0});
    call(id::CLEAR_PED_TASKS_IMMEDIATELY, {ped.a, ped.b, 1, 1});
}

void NativeTable::reassert_puppet_control(Entity ped) const {
    call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, {ped.a, ped.b, 1});
    call(id::SET_PED_KEEP_TASK, {ped.a, ped.b, 1});
}

void NativeTable::give_weapon_loadout_by_idx(Entity ped, size_t idx) const {
    auto lo = coop::weapon_loadouts();
    const auto& p = idx < lo.size() ? lo[idx] : lo[0];
    uint64_t coll = coop::joaat(p.name);
    uint64_t kind = coop::joaat("loadout");
    call(id::GIVE_WEAPON_COLLECTION_TO_PED, {ped.a, ped.b, coll, kind});
}

uint32_t NativeTable::get_current_ped_weapon(Entity ped) const {
    uint64_t out = 0;
    bool ok = b8(call(id::GET_CURRENT_PED_WEAPON, {ped.a, ped.b, reinterpret_cast<uint64_t>(&out), 0, 0}));
    return ok ? static_cast<uint32_t>(out) : 0;
}

void NativeTable::set_current_ped_weapon(Entity ped, uint32_t weapon_hash) const {
    if (weapon_hash == 0) return;
    call(id::SET_CURRENT_PED_WEAPON, {ped.a, ped.b, weapon_hash, 1, 0, 0, 0, 0});
}

void NativeTable::task_go_straight_to_coord(Entity ped, Vec3 pos, float speed_blend,
                                            float heading_rad) const {
    // Layout verified from v1.0.2.1 RVA 0x44C5BE0 / 0x44E7260:
    //   [0x00..0x10] ped, [0x10..0x20] target pos,
    //   [0x20] f32 moveBlendRatio | i32 timeout_ms << 32,
    //   [0x28] u8 slide flag | f32 targetRadius << 32, [0x30] f32 desiredHeading.
    auto p = pos.cells();
    uint64_t speed_and_timeout = f2u(std::clamp(speed_blend, 0.5f, 3.0f)) | (uint64_t(20000) << 32);
    uint64_t flag_and_radius = uint64_t(f2u(0.45f)) << 32;
    call(id::TASK_GO_STRAIGHT_TO_COORD,
         {ped.a, ped.b, p[0], p[1], speed_and_timeout, flag_and_radius, f2u(heading_rad), 0, 0, 0, 0, 0});
}

void NativeTable::clear_ped_tasks_immediately(Entity ped) const {
    call(id::CLEAR_PED_TASKS_IMMEDIATELY, {ped.a, ped.b, 1, 1});
}

// --- vehicles ---

bool NativeTable::is_ped_in_any_vehicle(Entity ped) const {
    return b8(call(id::IS_PED_IN_ANY_VEHICLE, {ped.a, ped.b, 0, 0, 0}));
}

Entity NativeTable::get_vehicle_ped_is_using(Entity ped) const {
    return ent(call(id::GET_VEHICLE_PED_IS_USING, {ped.a, ped.b, 0}));
}

Entity NativeTable::get_ped_in_vehicle_seat(Entity veh, int32_t seat) const {
    return ent(call(id::GET_PED_IN_VEHICLE_SEAT, {veh.a, veh.b, u(seat)}));
}

void NativeTable::set_ped_into_vehicle(Entity ped, Entity veh, int32_t seat) const {
    call(id::SET_PED_INTO_VEHICLE, {ped.a, ped.b, veh.a, veh.b, u(seat)});
}

void NativeTable::task_leave_any_vehicle(Entity ped) const {
    call(id::TASK_LEAVE_ANY_VEHICLE, {ped.a, ped.b, 0, 0});
}

void NativeTable::setup_vehicle(Entity veh) const {
    set_entity_visible(veh, true);
    set_entity_as_mission_entity(veh);
    call(id::SET_VEHICLE_ON_GROUND_PROPERLY, {veh.a, veh.b, 1, 0, 0});
    call(id::SET_VEHICLE_ENGINE_ON, {veh.a, veh.b, 1, 1, 0});
    call(id::SET_VEHICLE_DOORS_LOCKED, {veh.a, veh.b, 1});  // 1 = unlocked: players can share rides
}

void NativeTable::set_vehicle_steer_bias(Entity veh, float steer) const {
    call(id::SET_VEHICLE_STEER_BIAS, {veh.a, veh.b, f2u(steer)});
}

// --- world ---

std::tuple<uint8_t, uint8_t, uint8_t> NativeTable::get_clock_hms() const {
    auto h = call(id::GET_CLOCK_HOURS, {});
    auto m = call(id::GET_CLOCK_MINUTES, {});
    auto s = call(id::GET_CLOCK_SECONDS, {});
    return {h ? uint8_t((*h)[0]) : uint8_t(12), m ? uint8_t((*m)[0]) : uint8_t(0),
            s ? uint8_t((*s)[0]) : uint8_t(0)};
}

void NativeTable::set_clock_time(uint8_t h, uint8_t m, uint8_t s) const {
    call(id::SET_CLOCK_TIME, {h, m, s, 0});
}

std::optional<NativeTable::Date> NativeTable::get_clock_date() const {
    auto d = call(id::GET_CLOCK_DAY_OF_MONTH, {});
    auto m = call(id::GET_CLOCK_MONTH, {});
    auto y = call(id::GET_CLOCK_YEAR, {});
    if (!d || !m || !y) return std::nullopt;
    uint32_t dd = uint32_t((*d)[0]), mm = uint32_t((*m)[0]), yy = uint32_t((*y)[0]);
    if (dd > 31 || mm > 12 || yy > 9999) return std::nullopt;
    return Date{uint8_t(dd), uint8_t(mm), uint16_t(yy)};
}

void NativeTable::set_clock_date(uint8_t day, uint8_t month, uint16_t year) const {
    call(id::SET_CLOCK_DATE, {day, month, year});
}

std::optional<std::pair<uint32_t, uint32_t>> NativeTable::get_season() const {
    auto s = call(id::GET_SEASON, {});
    auto sub = call(id::GET_SEASON_SUB, {});
    if (!s || !sub || uint32_t((*s)[0]) == 0) return std::nullopt;
    return std::pair{uint32_t((*s)[0]), uint32_t((*sub)[0])};
}

void NativeTable::set_season(uint32_t season, uint32_t sub) const { call(id::SET_SEASON, {season, sub}); }

std::optional<NativeTable::Weather> NativeTable::get_weather() const {
    auto prev = call(id::GET_PREV_WEATHER_TYPE, {});
    auto next = call(id::GET_NEXT_WEATHER_TYPE, {});
    if (!prev || !next) return std::nullopt;
    uint64_t a = 0, b = 0, blend = 0;
    if (!call(id::GET_WEATHER_TRANSITION, {reinterpret_cast<uint64_t>(&a), reinterpret_cast<uint64_t>(&b),
                                           reinterpret_cast<uint64_t>(&blend)}))
        return std::nullopt;
    float bl = u2f(uint32_t(blend));
    uint32_t p = uint32_t((*prev)[0]), n = uint32_t((*next)[0]);
    if (p == 0 || n == 0 || !std::isfinite(bl)) return std::nullopt;
    return Weather{p, n, std::clamp(bl, 0.0f, 1.0f)};
}

void NativeTable::set_weather_transition(uint32_t prev, uint32_t next, float blend) const {
    // Only pass hashes the game's own weather getters returned.
    call(id::SET_WEATHER_TRANSITION, {prev, next, f2u(std::clamp(blend, 0.0f, 1.0f)), 0});
}

std::optional<std::pair<int32_t, int32_t>> NativeTable::get_entity_health(Entity e) const {
    if (!e.valid()) return std::nullopt;
    auto h = call(id::GET_ENTITY_HEALTH, {e.a, e.b});
    auto m = call(id::GET_ENTITY_MAX_HEALTH, {e.a, e.b});
    if (!h || !m) return std::nullopt;
    return std::pair{int32_t((*h)[0]), int32_t((*m)[0])};
}

void NativeTable::set_entity_health(Entity e, int32_t health) const {
    if (e.valid()) call(id::SET_ENTITY_HEALTH, {e.a, e.b, uint64_t(std::max(health, 0)), 0});
}

// --- blips ---

int32_t NativeTable::blip_add_for_coords(uint32_t style, Vec3 pos) const {
    auto p = pos.cells();
    auto r = call(id::BLIP_ADD_FOR_COORDS, {style, p[0], p[1]});
    return r ? int32_t((*r)[0]) : 0;
}

int32_t NativeTable::blip_attach_to_entity(int32_t blip, Entity e) const {
    if (blip == 0 || !e.valid()) return blip;
    auto r = call(id::BLIP_SET_ATTACHED_ENTITY, {u(blip), e.a, e.b, 0x48C76438, 0, 1});
    int32_t got = r ? int32_t((*r)[0]) : blip;
    return (got != 0 && got != -1) ? got : blip;
}

void NativeTable::blip_set_sprite(int32_t blip, uint32_t icon) const {
    if (blip != 0 && icon != 0) call(id::SET_BLIP_SPRITE, {u(blip), icon, 0});
}

void NativeTable::blip_set_scale(int32_t blip, float scale) const {
    if (blip != 0) call(id::SET_BLIP_SCALE, {u(blip), f2u(scale)});
}

void NativeTable::blip_add_modifier(int32_t blip, uint32_t modifier) const {
    if (blip != 0 && modifier != 0) call(id::BLIP_ADD_MODIFIER, {u(blip), modifier});
}

void NativeTable::blip_set_coords(int32_t blip, Vec3 pos) const {
    if (blip == 0) return;
    auto p = pos.cells();
    call(id::SET_BLIP_COORDS, {u(blip), p[0], p[1]});
}

bool NativeTable::does_blip_exist(int32_t blip) const {
    return blip != 0 && b8(call(id::DOES_BLIP_EXIST, {u(blip)}));
}

void NativeTable::remove_blip(int32_t& blip) const {
    if (blip == 0) return;
    alignas(16) uint64_t cell[2] = {u(blip), 0};
    call(id::REMOVE_BLIP, {reinterpret_cast<uint64_t>(cell)});
    blip = 0;
}

}  // namespace rage
