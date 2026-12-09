#pragma once
// Wire protocol v3, byte-for-byte compatible with the Rust mod (coop-proto packet.rs), so the
// C++ core can play with v4.1.x mods and be tested against coop-bot. New data only ever goes
// in optional tails or new packet kinds that older peers ignore.
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace coop {

constexpr uint8_t kProtocolVersion = 3;
constexpr const char* kExpectedGameHashPrefix = "b99f876b74d4a77f";
constexpr size_t kMaxStringBytes = 160;
constexpr size_t kMaxWornItems = 48;
constexpr size_t kMaxSaveChunk = 1024;

constexpr uint32_t FLAG_ON_FOOT = 1u << 0;
constexpr uint32_t FLAG_IN_VEHICLE = 1u << 1;
constexpr uint32_t FLAG_AIMING = 1u << 2;
constexpr uint32_t FLAG_FIRING = 1u << 3;
constexpr uint32_t FLAG_SPRINTING = 1u << 4;
constexpr uint32_t FLAG_CROUCHING = 1u << 5;
constexpr uint32_t FLAG_SIMULATED = 1u << 31;

using Vec3f = std::array<float, 3>;

struct PlayerState {
    uint32_t seq = 0, tick_ms = 0;
    Vec3f pos{}, vel{};
    float heading = 0, speed = 0;
    uint32_t flags = FLAG_ON_FOOT | FLAG_SIMULATED;
    uint32_t weapon_hash = 0;
    uint64_t model_key = 0;
    uint32_t char_hash = 0;  // Jason 0x072B3FF4, Lucia 0xD058819F, 0 = NPC/custom
    bool operator==(const PlayerState&) const = default;
};

struct VehicleState {
    uint32_t seq = 0, tick_ms = 0;
    uint32_t net_id = 1;
    uint64_t model_key = 0;
    Vec3f pos{}, vel{};
    float heading = 0, speed = 0, steer = 0;
    int8_t seat_index = -1;
    bool occupied = false;
    bool operator==(const VehicleState&) const = default;
};

struct WorldState {
    uint8_t hour = 0, minute = 0, second = 0;
    uint32_t weather_hash = 0;
    uint8_t day = 0, month = 0;  // optional tail; year 0 = not sent
    uint16_t year = 0;
    uint32_t season = 0, season_sub = 0;  // optional tail; 0 = not sent
    uint32_t weather_next = 0;            // optional tail; 0 = not sent
    uint16_t weather_blend = 0;           // 0..10000 = 0..1
    bool operator==(const WorldState&) const = default;
};

struct ProfileSync {
    int64_t wallet_cash = 0, bank_cash = 0, stash_cash = 0;
    uint64_t personal_vehicle_key = 0;
    std::string personal_vehicle_name;
    uint8_t weapon_loadout_idx = 0;
    uint32_t storage_items_count = 0;
    std::string storage_summary;
    uint16_t health = 0, max_health = 0;  // optional tail
    bool operator==(const ProfileSync&) const = default;
};

struct OutfitSync {
    uint32_t char_hash = 0;
    uint64_t model_key = 0;
    uint32_t outfit_hash = 0;
    std::vector<uint32_t> worn_items;
    bool operator==(const OutfitSync&) const = default;
};

struct PeerSaveRestore {
    int64_t wallet_cash = 0, bank_cash = 0, stash_cash = 0;
    uint32_t char_hash = 0;
    uint64_t model_key = 0;
    uint32_t outfit_hash = 0;
    std::vector<uint32_t> worn_items;
    uint64_t personal_vehicle_key = 0;
    std::string personal_vehicle_name;
    uint8_t weapon_loadout_idx = 0;
    std::string storage_summary;
    bool has_last_pos = false;
    Vec3f last_pos{};
    float last_heading = 0;
    uint32_t weapon_hash = 0;       // optional tail
    uint64_t last_vehicle_key = 0;  // optional tail
    uint16_t health = 0;            // optional tail
    bool operator==(const PeerSaveRestore&) const = default;
};

namespace pkt {
// caps: Co-op 2.0 capability bits, sent as an optional tagged tail (kCapsTag + u32) that
// v3 Rust peers skip. 0 = no tail, so the bytes match the Rust encoder exactly.
constexpr uint32_t kCapsTag = 0x50433243;  // "C2CP"
struct Hello { uint8_t protocol = kProtocolVersion; std::string game_hash, token, player_name; uint32_t caps = 0; bool operator==(const Hello&) const = default; };
struct Welcome { bool accepted = false; std::string game_hash, peer_name, reason; uint32_t caps = 0; bool operator==(const Welcome&) const = default; };
struct Ping { uint32_t seq = 0; uint64_t sent_us = 0; bool operator==(const Ping&) const = default; };
struct Pong { uint32_t seq = 0; uint64_t sent_us = 0; bool operator==(const Pong&) const = default; };
struct Disconnect { std::string reason; bool operator==(const Disconnect&) const = default; };
struct CashTransfer { uint32_t transfer_id = 0; int64_t amount = 0; std::string memo; bool operator==(const CashTransfer&) const = default; };
struct CashTransferAck { uint32_t transfer_id = 0; bool accepted = false; bool operator==(const CashTransferAck&) const = default; };
struct NameUpdate { std::string player_name; bool operator==(const NameUpdate&) const = default; };
struct SaveRequest { uint8_t protocol = kProtocolVersion; std::string game_hash, token; bool operator==(const SaveRequest&) const = default; };
struct SaveInfo { bool accepted = false; uint64_t snapshot_id = 0; uint32_t total_len = 0; uint64_t blob_hash = 0; std::string reason; bool operator==(const SaveInfo&) const = default; };
struct SaveChunkRequest { uint64_t snapshot_id = 0; uint32_t offset = 0; bool operator==(const SaveChunkRequest&) const = default; };
struct SaveChunk { uint64_t snapshot_id = 0; uint32_t offset = 0; std::vector<uint8_t> data; bool operator==(const SaveChunk&) const = default; };
// Placeholders for kinds 19/20 (reliable frame, ack): keep the variant index = kind - 1.
struct ReservedReliable { bool operator==(const ReservedReliable&) const = default; };
struct ReservedAck { bool operator==(const ReservedAck&) const = default; };
}  // namespace pkt

// Shared traffic and pedestrians (Co-op 2.0 only, kCapWorldSync): the host's ambient cars and
// people near either player. Sent unreliably several times a second; an entity missing from
// the host's updates for a while is gone. Kind 21, which v3 Rust peers never get.
constexpr uint32_t kCapWorldSync = 1u << 1;
constexpr size_t kMaxWorldEntities = 26;  // per packet: keeps it under ~1200 bytes
constexpr uint8_t kWorldVehicle = 0, kWorldPed = 1;
constexpr uint8_t kWorldHasDriver = 1u << 0;  // vehicle: driver_model is set

struct WorldEntity {
    uint16_t id = 0;  // host-assigned, 1..0x7FFF (0x8000.. kept for joiner-owned entities)
    uint8_t kind = kWorldVehicle;
    uint8_t flags = 0;
    uint64_t model_key = 0;
    Vec3f pos{}, vel{};
    float heading = 0;
    uint64_t driver_model = 0;  // only on the wire when kWorldHasDriver
    bool operator==(const WorldEntity&) const = default;
};

struct WorldEntities {
    uint32_t seq = 0, tick_ms = 0;  // one scan = one seq, split into parts
    uint8_t part = 0, parts = 1;
    std::vector<WorldEntity> entities;
    bool operator==(const WorldEntities&) const = default;
};

// Kind byte on the wire = variant index + 1 (Hello = 1 ... SaveChunk = 18, WorldEntities = 21).
// 19 and 20 are the reliable channel's frames (proto/reliable.h), never encoded from here.
using Packet = std::variant<pkt::Hello, pkt::Welcome, pkt::Ping, pkt::Pong, PlayerState, VehicleState,
                            WorldState, pkt::Disconnect, ProfileSync, pkt::CashTransfer,
                            pkt::CashTransferAck, OutfitSync, PeerSaveRestore, pkt::NameUpdate,
                            pkt::SaveRequest, pkt::SaveInfo, pkt::SaveChunkRequest, pkt::SaveChunk,
                            pkt::ReservedReliable, pkt::ReservedAck, WorldEntities>;

enum class DecodeError { TooShort, BadMagic, UnsupportedVersion, UnknownKind, StringTooLong, TooManyItems, InvalidUtf8 };
const char* describe(DecodeError e);

struct DecodeResult {
    std::optional<Packet> packet;
    DecodeError error = DecodeError::TooShort;
    uint8_t detail = 0;  // version or kind byte for the matching errors
    explicit operator bool() const { return packet.has_value(); }
};

std::vector<uint8_t> encode(const Packet& p);
DecodeResult decode(std::span<const uint8_t> data);

}  // namespace coop
