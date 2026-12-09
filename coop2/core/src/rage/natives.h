#pragma once
// RAGE 9 native table and typed wrappers (port of coop-mod natives.rs).
// Every id here was verified on GTA VI Xbox Series 1.0.2.1 (PE TimeDateStamp 0x6AF783D4);
// never add a guessed id. tools\check-native-ids.ps1 compares this list with natives.rs.
#include <array>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rage {

// 16-byte entity handle (two 64-bit cells). All-zero = none.
struct Entity {
    uint64_t a = 0, b = 0;
    bool valid() const { return a != 0 || b != 0; }
    bool operator==(const Entity&) const = default;
};
constexpr Entity kNone{};

inline uint32_t f2u(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
inline float u2f(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// 16-byte vector cell layout (x, y, z, w).
struct Vec3 {
    float x = 0, y = 0, z = 0, w = 0;
    static Vec3 of(const std::array<float, 3>& a) { return {a[0], a[1], a[2], 0}; }
    std::array<float, 3> arr() const { return {x, y, z}; }
    std::array<uint64_t, 2> cells() const {
        return {uint64_t(f2u(x)) | (uint64_t(f2u(y)) << 32), uint64_t(f2u(z))};
    }
    static Vec3 from_cells(const uint64_t* r) {
        return {u2f(uint32_t(r[0])), u2f(uint32_t(r[0] >> 32)), u2f(uint32_t(r[1])), 0};
    }
};

namespace id {
// clang-format off
constexpr uint64_t PLAYER_PED_ID                       = 0x6471F11FF69D8A77;
constexpr uint64_t GET_PLAYER_INDEX                    = 0x26A8372BB81C7A4F;
constexpr uint64_t CHANGE_PLAYER_PED                   = 0x0AB768C90340657C;
constexpr uint64_t GET_FRAME_COUNT                     = 0x030EFF3E882056A7;
constexpr uint64_t GET_ID_OF_THIS_THREAD               = 0x9410969FAAADA3CB;

// Persistent story characters (Jason 0x072B3FF4, Lucia 0xD058819F)
constexpr uint64_t CREATE_PERSISTENT_CHARACTER         = 0x9A7C26AEB0891C98;
constexpr uint64_t IS_PERSISTENT_CHARACTER_VALID       = 0x6ECCAA0C7FF20C03;
constexpr uint64_t GET_PERSCHAR_PED_INDEX              = 0x9351E011CE38F58E;
constexpr uint64_t FORCE_SPAWN_PERSCHAR                = 0x88668B8DF3523C56;
constexpr uint64_t FORCE_DESPAWN_PERSCHAR              = 0x093C2D7884DFB077;
constexpr uint64_t GET_PERSCHAR_OUTFIT                 = 0x8213FCAC2369AA2B;
constexpr uint64_t SET_PERSCHAR_OUTFIT                 = 0x12E2F421D207632D;
constexpr uint64_t IS_PED_READY_TO_RENDER              = 0x273014C35F437051;

// Wardrobe & inventory (clothes sync)
constexpr uint64_t INVENTORY_GET_INVENTORY_ID_FROM_PED = 0x5C09919CEC2DCB5D;
constexpr uint64_t INVENTORY_GET_GUID_FROM_ITEMID      = 0xE7A37576779202C1;
constexpr uint64_t INVENTORY_GET_INVENTORY_ITEM        = 0x3B546F7668FF1710;
constexpr uint64_t INVENTORY_GET_INVENTORY_ITEM_CHILD  = 0xD4C7C4BB3265B7A0;
constexpr uint64_t INVENTORY_EQUIP_ITEM_WITH_GUID      = 0x7AD89F2F8CBCEE1D;
constexpr uint64_t VI_GIVE_ITEM_TO_PED_ASYNC           = 0xF6B90B9A3B4F8493;

// Entity
constexpr uint64_t GET_ENTITY_COORDS                   = 0x6C660BB25792A0F9;
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET         = 0x53E25C7ADC65CCAE;
constexpr uint64_t GET_ENTITY_HEADING                  = 0x91D0AAF83DCF226A;
constexpr uint64_t SET_ENTITY_HEADING                  = 0xBA3B9AE430D463F9;
constexpr uint64_t GET_ENTITY_SPEED                    = 0x5ACC207E04945AEF;
constexpr uint64_t SET_ENTITY_VELOCITY                 = 0x91692E90E3664484;
constexpr uint64_t GET_ENTITY_MODEL                    = 0x6DEF2C9A2589560C;
constexpr uint64_t DOES_ENTITY_EXIST                   = 0xD1F0E9882BD42914;
constexpr uint64_t DELETE_ENTITY                       = 0x42E65B68B32C7387;
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY        = 0xF7D1A79123E63D77;
constexpr uint64_t SET_ENTITY_INVINCIBLE               = 0x3BD903475A3C78C9;
constexpr uint64_t FREEZE_ENTITY_POSITION              = 0x294E68AB82610485;
constexpr uint64_t SET_ENTITY_COLLISION                = 0xF6BAC47309907DF6;
constexpr uint64_t SET_ENTITY_VISIBLE                  = 0x37B27ED0E86B4B03;

// Streaming & async create
constexpr uint64_t REQUEST_MODEL                       = 0x9DB903CF05D701C5;
constexpr uint64_t HAS_MODEL_LOADED                    = 0x622A2E49ED7C4747;
constexpr uint64_t SET_MODEL_AS_NO_LONGER_NEEDED       = 0xD742B065B5269106;
constexpr uint64_t VI_CREATE_PED_ASYNC                 = 0x84FAC91ED5FE7B56;
constexpr uint64_t VI_CREATE_VEHICLE_ASYNC             = 0xE964952958DEF7B3;

// Ped, tasks, weapons
constexpr uint64_t DELETE_PED                          = 0x066C9A3A33F10EBF;
constexpr uint64_t SET_BLOCKING_OF_NON_TEMPORARY_EVENTS = 0x9268240B607556B2;
constexpr uint64_t SET_PED_KEEP_TASK                   = 0xF043FD1068E2C789;
constexpr uint64_t SET_PED_FLEE_ATTRIBUTES             = 0x837128368F5D2EEC;
constexpr uint64_t TASK_GO_STRAIGHT_TO_COORD           = 0xB0E190742894A84B;
constexpr uint64_t CLEAR_PED_TASKS_IMMEDIATELY         = 0x834CDF67555CB075;
constexpr uint64_t GIVE_WEAPON_COLLECTION_TO_PED       = 0x338DA2FB7665FB50;
constexpr uint64_t SET_CURRENT_PED_WEAPON              = 0xAB6883F352096D4D;
constexpr uint64_t GET_CURRENT_PED_WEAPON              = 0x465FE2ABC5781BB4;

// Vehicles
constexpr uint64_t IS_PED_IN_ANY_VEHICLE               = 0xE2DA35F466854298;
constexpr uint64_t GET_VEHICLE_PED_IS_USING            = 0xE5D157829F6B52FE;
constexpr uint64_t DELETE_VEHICLE                      = 0x73B58F071DF56F62;
constexpr uint64_t SET_PED_INTO_VEHICLE                = 0x61E3F9C208A4F29D;
constexpr uint64_t GET_PED_IN_VEHICLE_SEAT             = 0x8F49AC9944BF22DD;
constexpr uint64_t SET_VEHICLE_ON_GROUND_PROPERLY      = 0xFE1F80AD8D9CCCDA;
constexpr uint64_t SET_VEHICLE_ENGINE_ON               = 0x3465D18749B305EB;
constexpr uint64_t SET_VEHICLE_DOORS_LOCKED            = 0xF8A2AA2669087595;
constexpr uint64_t SET_VEHICLE_STEER_BIAS              = 0x1611B03C7B2551EE;
constexpr uint64_t TASK_LEAVE_ANY_VEHICLE              = 0xC090DDB8AFB2AB20;

// Map blips
constexpr uint64_t BLIP_ADD_FOR_COORDS                 = 0x09692FFDAAB262AC;
constexpr uint64_t BLIP_SET_ATTACHED_ENTITY            = 0x62918CED7CBC0752;
constexpr uint64_t REMOVE_BLIP                         = 0xB8555AB50D3C3625;
constexpr uint64_t DOES_BLIP_EXIST                     = 0xBF7F4C4E327D05E8;
constexpr uint64_t SET_BLIP_COORDS                     = 0x1DC2B631B0098B0A;
constexpr uint64_t SET_BLIP_SPRITE                     = 0xF812ADA38B08B2CD;
constexpr uint64_t SET_BLIP_SCALE                      = 0x84D05DA82C78BBE9;
constexpr uint64_t BLIP_ADD_MODIFIER                   = 0x40E921D099D2C9B5;

// World clock, date, season, weather, health (verified in game 2026-12-07)
constexpr uint64_t GET_CLOCK_HOURS                     = 0x3D4E6E6637D30DF7;
constexpr uint64_t GET_CLOCK_MINUTES                   = 0x47DC2440B1E9DDCE;
constexpr uint64_t GET_CLOCK_SECONDS                   = 0x9D4A0F7F49EFE541;
constexpr uint64_t SET_CLOCK_TIME                      = 0x04D21127C5AD3A60;
constexpr uint64_t GET_CLOCK_DAY_OF_MONTH              = 0x3ABB7F5A20D02869;
constexpr uint64_t GET_CLOCK_MONTH                     = 0x86154E53D2BB1703;
constexpr uint64_t GET_CLOCK_YEAR                      = 0x73B5B7451EC9235D;
constexpr uint64_t SET_CLOCK_DATE                      = 0xA9D6BE1DFD52CF6D;
constexpr uint64_t GET_ENTITY_HEALTH                   = 0x158C3F087DC97878;
constexpr uint64_t GET_ENTITY_MAX_HEALTH               = 0x92E8F3C3EA28A89F;
constexpr uint64_t SET_ENTITY_HEALTH                   = 0x742054EA53D89812;
constexpr uint64_t GET_SEASON                          = 0xA8DEA12430B4DBDA;
constexpr uint64_t GET_SEASON_SUB                      = 0x3F3ACBCC0677FAF4;
constexpr uint64_t SET_SEASON                          = 0xA1AFF1EBFAAD1345;
constexpr uint64_t GET_PREV_WEATHER_TYPE               = 0x4358CD16B414BD51;
constexpr uint64_t GET_NEXT_WEATHER_TYPE               = 0x09D5557CAEFDE2C9;
constexpr uint64_t GET_WEATHER_TRANSITION              = 0xCBD0EB0DF539864D;
constexpr uint64_t SET_WEATHER_TRANSITION              = 0x5E2192A205C1C357;
// Ambient population, "this frame" multipliers. Not in natives.rs: verified for the C++ core
// by disassembly of 1.0.2.1 (each handler reads one float and only stores it, or the smaller
// of it and the stored value, in a global the population code reads; nothing else) and in
// game (world-sync census on the joiner). tools\check-native-ids.ps1 lists them separately.
constexpr uint64_t SET_PED_DENSITY_MULTIPLIER_THIS_FRAME            = 0x20E10293D13ADD21;
constexpr uint64_t SET_SCENARIO_PED_DENSITY_MULTIPLIER_A_THIS_FRAME = 0x1DF591DA54F2AAC0;
constexpr uint64_t SET_SCENARIO_PED_DENSITY_MULTIPLIER_B_THIS_FRAME = 0x5E3FC76785AA9EBC;
constexpr uint64_t SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME        = 0x03D84ECC9F9C8B14;
constexpr uint64_t SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME = 0x6F1E15F3E06E2BBB;
constexpr uint64_t SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME = 0xC729E2B501205689;
// clang-format on
}  // namespace id

using Ret = std::array<uint64_t, 4>;

class NativeTable {
public:
    // Walks .pdata of the mapped larp image and reads each native handler's 64-bit id from
    // its `argc < 0` cold path (same scan the Rust mod verified: ~6820 handlers).
    static NativeTable scan_image(uintptr_t base, size_t size);

    size_t size() const { return map_.size(); }
    std::optional<uintptr_t> get(uint64_t native_id) const;
    std::vector<std::pair<uint64_t, uintptr_t>> entries() const;
    // Points a native at another handler (our own PLAYER_PED_ID calls use the trampoline).
    void override_handler(uint64_t native_id, uintptr_t addr) { map_[native_id] = addr; }

    // Calls a native on the current (game script) thread, guarded by SEH.
    std::optional<Ret> call(uint64_t native_id, std::initializer_list<uint64_t> args) const;
    std::optional<Ret> call(uint64_t native_id, const uint64_t* args, size_t argc) const;

    // --- typed wrappers: only call these on the game script thread ---
    Entity player_ped_id() const;
    int32_t get_player_index() const;
    bool change_player_ped(Entity ped) const;
    int64_t get_frame_count() const;
    int64_t get_id_of_this_thread() const;

    Entity create_persistent_character(uint32_t char_hash) const;
    bool is_persistent_character_valid(Entity pc) const;
    Entity get_perschar_ped_index(Entity pc) const;
    Entity force_spawn_perschar(Entity pc) const;
    void force_despawn_perschar(Entity pc) const;
    uint32_t get_perschar_outfit(uint32_t char_hash) const;
    void set_perschar_outfit(uint32_t char_hash, uint32_t outfit_hash) const;

    bool does_entity_exist(Entity e) const;
    std::optional<Vec3> get_entity_coords(Entity e) const;
    void set_entity_coords_no_offset(Entity e, Vec3 pos) const;
    float get_entity_heading(Entity e) const;
    void set_entity_heading(Entity e, float heading_rad) const;
    float get_entity_speed(Entity e) const;
    void set_entity_velocity(Entity e, Vec3 vel) const;
    uint64_t get_entity_model(Entity e) const;
    void set_entity_visible(Entity e, bool visible) const;
    void set_entity_as_mission_entity(Entity e) const;
    void set_entity_invincible(Entity e, bool on) const;
    void freeze_entity_position(Entity e, bool freeze) const;
    void set_entity_collision(Entity e, bool on) const;
    // Marks the entity as ours first, then deletes. The rebuild blueprint's disassembly says
    // DELETE_PED/DELETE_VEHICLE silently skip entities the calling script doesn't own; for
    // our own spawned entities the extra call changes nothing. Not yet verified in game on
    // ambient entities.
    void delete_ped(Entity e) const;
    void delete_vehicle(Entity e) const;
    // Joiner: no ambient cars or people spawn this frame (call every frame).
    void suppress_ambient_population_this_frame() const;

    void request_model(uint64_t model_key) const;
    bool has_model_loaded(uint64_t model_key) const;
    void set_model_as_no_longer_needed(uint64_t model_key) const;

    void harden_puppet_ped(Entity ped) const;
    void reassert_puppet_control(Entity ped) const;
    void give_weapon_loadout_by_idx(Entity ped, size_t idx) const;
    uint32_t get_current_ped_weapon(Entity ped) const;
    void set_current_ped_weapon(Entity ped, uint32_t weapon_hash) const;
    void task_go_straight_to_coord(Entity ped, Vec3 pos, float speed_blend, float heading_rad) const;
    void clear_ped_tasks_immediately(Entity ped) const;

    bool is_ped_in_any_vehicle(Entity ped) const;
    Entity get_vehicle_ped_is_using(Entity ped) const;
    Entity get_ped_in_vehicle_seat(Entity veh, int32_t seat) const;
    void set_ped_into_vehicle(Entity ped, Entity veh, int32_t seat) const;
    void task_leave_any_vehicle(Entity ped) const;
    void setup_vehicle(Entity veh) const;
    void set_vehicle_steer_bias(Entity veh, float steer) const;

    std::tuple<uint8_t, uint8_t, uint8_t> get_clock_hms() const;
    void set_clock_time(uint8_t h, uint8_t m, uint8_t s) const;
    struct Date { uint8_t day, month; uint16_t year; };
    std::optional<Date> get_clock_date() const;
    void set_clock_date(uint8_t day, uint8_t month, uint16_t year) const;
    std::optional<std::pair<uint32_t, uint32_t>> get_season() const;
    void set_season(uint32_t season, uint32_t sub) const;
    struct Weather { uint32_t prev, next; float blend; };
    std::optional<Weather> get_weather() const;
    void set_weather_transition(uint32_t prev, uint32_t next, float blend) const;
    std::optional<std::pair<int32_t, int32_t>> get_entity_health(Entity e) const;
    void set_entity_health(Entity e, int32_t health) const;

    int32_t blip_add_for_coords(uint32_t style, Vec3 pos) const;
    int32_t blip_attach_to_entity(int32_t blip, Entity e) const;
    void blip_set_sprite(int32_t blip, uint32_t icon) const;
    void blip_set_scale(int32_t blip, float scale) const;
    void blip_add_modifier(int32_t blip, uint32_t modifier) const;
    void blip_set_coords(int32_t blip, Vec3 pos) const;
    bool does_blip_exist(int32_t blip) const;
    void remove_blip(int32_t& blip) const;

private:
    std::unordered_map<uint64_t, uintptr_t> map_;
};

}  // namespace rage
