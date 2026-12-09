#include "proto/packet.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace coop {
namespace {

constexpr uint8_t kMagic[4] = {'L', 'R', 'P', 'C'};

class Writer {
public:
    std::vector<uint8_t> buf;
    Writer() { buf.reserve(256); }
    void u8(uint8_t v) { buf.push_back(v); }
    template <class T>
    void le(T v) {
        static_assert(std::is_trivially_copyable_v<T>);
        uint8_t b[sizeof(T)];
        std::memcpy(b, &v, sizeof(T));  // x64 is little-endian, same as the wire
        buf.insert(buf.end(), b, b + sizeof(T));
    }
    void f3(const Vec3f& v) {
        for (float f : v) le(f);
    }
    void str(const std::string& s) {
        size_t end = std::min(s.size(), kMaxStringBytes);
        // never cut a UTF-8 sequence in half (same as Rust's char-boundary walk)
        while (end > 0 && end < s.size() && (static_cast<uint8_t>(s[end]) & 0xC0) == 0x80) --end;
        le(static_cast<uint16_t>(end));
        buf.insert(buf.end(), s.begin(), s.begin() + static_cast<ptrdiff_t>(end));
    }
    void u32vec(const std::vector<uint32_t>& items) {
        size_t n = std::min(items.size(), kMaxWornItems);
        u8(static_cast<uint8_t>(n));
        for (size_t i = 0; i < n; ++i) le(items[i]);
    }
};

struct DecodeFail {
    DecodeError e;
    uint8_t detail = 0;
};

bool valid_utf8(const uint8_t* p, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > n) return false;
        uint32_t cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        // reject overlong forms, surrogates and out-of-range (Rust's from_utf8 does too)
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
            (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF)
            return false;
        i += len;
    }
    return true;
}

class Reader {
public:
    explicit Reader(std::span<const uint8_t> b) : b_(b) {}
    size_t remaining() const { return b_.size() - pos_; }
    const uint8_t* take(size_t n) {
        if (pos_ + n > b_.size()) throw DecodeFail{DecodeError::TooShort};
        const uint8_t* p = b_.data() + pos_;
        pos_ += n;
        return p;
    }
    uint8_t u8() { return *take(1); }
    template <class T>
    T le() {
        T v;
        std::memcpy(&v, take(sizeof(T)), sizeof(T));
        return v;
    }
    Vec3f f3() { return {le<float>(), le<float>(), le<float>()}; }
    std::string str() {
        size_t len = le<uint16_t>();
        if (len > kMaxStringBytes) throw DecodeFail{DecodeError::StringTooLong};
        const uint8_t* p = take(len);
        if (!valid_utf8(p, len)) throw DecodeFail{DecodeError::InvalidUtf8};
        return std::string(reinterpret_cast<const char*>(p), len);
    }
    std::vector<uint32_t> u32vec() {
        size_t n = u8();
        if (n > kMaxWornItems) throw DecodeFail{DecodeError::TooManyItems};
        std::vector<uint32_t> out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) out.push_back(le<uint32_t>());
        return out;
    }

private:
    std::span<const uint8_t> b_;
    size_t pos_ = 0;
};

void write_caps(Writer& w, uint32_t caps) {
    if (caps) { w.le(pkt::kCapsTag); w.le(caps); }
}
void write_body(Writer& w, const pkt::Hello& p) { w.u8(p.protocol); w.str(p.game_hash); w.str(p.token); w.str(p.player_name); write_caps(w, p.caps); }
void write_body(Writer& w, const pkt::Welcome& p) { w.u8(p.accepted); w.str(p.game_hash); w.str(p.peer_name); w.str(p.reason); write_caps(w, p.caps); }
void write_body(Writer& w, const pkt::Ping& p) { w.le(p.seq); w.le(p.sent_us); }
void write_body(Writer& w, const pkt::Pong& p) { w.le(p.seq); w.le(p.sent_us); }
void write_body(Writer& w, const PlayerState& s) {
    w.le(s.seq); w.le(s.tick_ms); w.f3(s.pos); w.f3(s.vel); w.le(s.heading); w.le(s.speed);
    w.le(s.flags); w.le(s.weapon_hash); w.le(s.model_key); w.le(s.char_hash);
}
void write_body(Writer& w, const VehicleState& v) {
    w.le(v.seq); w.le(v.tick_ms); w.le(v.net_id); w.le(v.model_key); w.f3(v.pos); w.f3(v.vel);
    w.le(v.heading); w.le(v.speed); w.le(v.steer); w.u8(static_cast<uint8_t>(v.seat_index)); w.u8(v.occupied);
}
void write_body(Writer& w, const WorldState& s) {
    w.u8(s.hour); w.u8(s.minute); w.u8(s.second); w.le(s.weather_hash);
    w.u8(s.day); w.u8(s.month); w.le(s.year);
    w.le(s.season); w.le(s.season_sub);
    w.le(s.weather_next); w.le(s.weather_blend);
}
void write_body(Writer& w, const pkt::Disconnect& p) { w.str(p.reason); }
void write_body(Writer& w, const ProfileSync& p) {
    w.le(p.wallet_cash); w.le(p.bank_cash); w.le(p.stash_cash); w.le(p.personal_vehicle_key);
    w.str(p.personal_vehicle_name); w.u8(p.weapon_loadout_idx); w.le(p.storage_items_count);
    w.str(p.storage_summary); w.le(p.health); w.le(p.max_health);
}
void write_body(Writer& w, const pkt::CashTransfer& p) { w.le(p.transfer_id); w.le(p.amount); w.str(p.memo); }
void write_body(Writer& w, const pkt::CashTransferAck& p) { w.le(p.transfer_id); w.u8(p.accepted); }
void write_body(Writer& w, const OutfitSync& o) { w.le(o.char_hash); w.le(o.model_key); w.le(o.outfit_hash); w.u32vec(o.worn_items); }
void write_body(Writer& w, const PeerSaveRestore& r) {
    w.le(r.wallet_cash); w.le(r.bank_cash); w.le(r.stash_cash); w.le(r.char_hash); w.le(r.model_key);
    w.le(r.outfit_hash); w.u32vec(r.worn_items); w.le(r.personal_vehicle_key); w.str(r.personal_vehicle_name);
    w.u8(r.weapon_loadout_idx); w.str(r.storage_summary); w.u8(r.has_last_pos); w.f3(r.last_pos);
    w.le(r.last_heading); w.le(r.weapon_hash); w.le(r.last_vehicle_key); w.le(r.health);
}
void write_body(Writer& w, const pkt::NameUpdate& p) { w.str(p.player_name); }
void write_body(Writer& w, const pkt::SaveRequest& p) { w.u8(p.protocol); w.str(p.game_hash); w.str(p.token); }
void write_body(Writer& w, const pkt::SaveInfo& p) { w.u8(p.accepted); w.le(p.snapshot_id); w.le(p.total_len); w.le(p.blob_hash); w.str(p.reason); }
void write_body(Writer& w, const pkt::SaveChunkRequest& p) { w.le(p.snapshot_id); w.le(p.offset); }
void write_body(Writer& w, const pkt::SaveChunk& p) {
    w.le(p.snapshot_id); w.le(p.offset);
    size_t n = std::min(p.data.size(), kMaxSaveChunk);
    w.le(static_cast<uint16_t>(n));
    w.buf.insert(w.buf.end(), p.data.begin(), p.data.begin() + static_cast<ptrdiff_t>(n));
}
void write_body(Writer&, const pkt::ReservedReliable&) {}
void write_body(Writer&, const pkt::ReservedAck&) {}
void write_body(Writer& w, const WorldEntities& p) {
    w.le(p.seq); w.le(p.tick_ms); w.u8(p.part); w.u8(p.parts);
    size_t n = std::min(p.entities.size(), kMaxWorldEntities);
    w.u8(static_cast<uint8_t>(n));
    for (size_t i = 0; i < n; ++i) {
        const WorldEntity& e = p.entities[i];
        w.le(e.id); w.u8(e.kind); w.u8(e.flags); w.le(e.model_key); w.f3(e.pos); w.f3(e.vel); w.le(e.heading);
        if (e.flags & kWorldHasDriver) w.le(e.driver_model);
    }
}

uint32_t read_caps(Reader& r) {
    if (r.remaining() < 8) return 0;
    if (r.le<uint32_t>() != pkt::kCapsTag) return 0;
    return r.le<uint32_t>();
}

Packet read_body(uint8_t kind, Reader& r) {
    switch (kind) {
        case 1: { pkt::Hello p; p.protocol = r.u8(); p.game_hash = r.str(); p.token = r.str(); p.player_name = r.str(); p.caps = read_caps(r); return p; }
        case 2: { pkt::Welcome p; p.accepted = r.u8() != 0; p.game_hash = r.str(); p.peer_name = r.str(); p.reason = r.str(); p.caps = read_caps(r); return p; }
        case 3: { pkt::Ping p; p.seq = r.le<uint32_t>(); p.sent_us = r.le<uint64_t>(); return p; }
        case 4: { pkt::Pong p; p.seq = r.le<uint32_t>(); p.sent_us = r.le<uint64_t>(); return p; }
        case 5: {
            PlayerState s;
            s.seq = r.le<uint32_t>(); s.tick_ms = r.le<uint32_t>(); s.pos = r.f3(); s.vel = r.f3();
            s.heading = r.le<float>(); s.speed = r.le<float>(); s.flags = r.le<uint32_t>();
            s.weapon_hash = r.le<uint32_t>(); s.model_key = r.le<uint64_t>(); s.char_hash = r.le<uint32_t>();
            return s;
        }
        case 6: {
            VehicleState v;
            v.seq = r.le<uint32_t>(); v.tick_ms = r.le<uint32_t>(); v.net_id = r.le<uint32_t>();
            v.model_key = r.le<uint64_t>(); v.pos = r.f3(); v.vel = r.f3(); v.heading = r.le<float>();
            v.speed = r.le<float>(); v.steer = r.le<float>(); v.seat_index = static_cast<int8_t>(r.u8());
            v.occupied = r.u8() != 0;
            return v;
        }
        case 7: {
            WorldState w;
            w.hour = r.u8(); w.minute = r.u8(); w.second = r.u8(); w.weather_hash = r.le<uint32_t>();
            if (r.remaining() >= 4) { w.day = r.u8(); w.month = r.u8(); w.year = r.le<uint16_t>(); }
            if (r.remaining() >= 8) { w.season = r.le<uint32_t>(); w.season_sub = r.le<uint32_t>(); }
            if (r.remaining() >= 6) { w.weather_next = r.le<uint32_t>(); w.weather_blend = r.le<uint16_t>(); }
            return w;
        }
        case 8: { pkt::Disconnect p; p.reason = r.str(); return p; }
        case 9: {
            ProfileSync p;
            p.wallet_cash = r.le<int64_t>(); p.bank_cash = r.le<int64_t>(); p.stash_cash = r.le<int64_t>();
            p.personal_vehicle_key = r.le<uint64_t>(); p.personal_vehicle_name = r.str();
            p.weapon_loadout_idx = r.u8(); p.storage_items_count = r.le<uint32_t>(); p.storage_summary = r.str();
            if (r.remaining() >= 4) { p.health = r.le<uint16_t>(); p.max_health = r.le<uint16_t>(); }
            return p;
        }
        case 10: { pkt::CashTransfer p; p.transfer_id = r.le<uint32_t>(); p.amount = r.le<int64_t>(); p.memo = r.str(); return p; }
        case 11: { pkt::CashTransferAck p; p.transfer_id = r.le<uint32_t>(); p.accepted = r.u8() != 0; return p; }
        case 12: { OutfitSync o; o.char_hash = r.le<uint32_t>(); o.model_key = r.le<uint64_t>(); o.outfit_hash = r.le<uint32_t>(); o.worn_items = r.u32vec(); return o; }
        case 13: {
            PeerSaveRestore s;
            s.wallet_cash = r.le<int64_t>(); s.bank_cash = r.le<int64_t>(); s.stash_cash = r.le<int64_t>();
            s.char_hash = r.le<uint32_t>(); s.model_key = r.le<uint64_t>(); s.outfit_hash = r.le<uint32_t>();
            s.worn_items = r.u32vec(); s.personal_vehicle_key = r.le<uint64_t>(); s.personal_vehicle_name = r.str();
            s.weapon_loadout_idx = r.u8(); s.storage_summary = r.str(); s.has_last_pos = r.u8() != 0;
            s.last_pos = r.f3(); s.last_heading = r.le<float>();
            if (r.remaining() >= 12) {
                s.weapon_hash = r.le<uint32_t>();
                s.last_vehicle_key = r.le<uint64_t>();
                if (r.remaining() >= 2) s.health = r.le<uint16_t>();
            }
            return s;
        }
        case 14: { pkt::NameUpdate p; p.player_name = r.str(); return p; }
        case 15: { pkt::SaveRequest p; p.protocol = r.u8(); p.game_hash = r.str(); p.token = r.str(); return p; }
        case 16: { pkt::SaveInfo p; p.accepted = r.u8() != 0; p.snapshot_id = r.le<uint64_t>(); p.total_len = r.le<uint32_t>(); p.blob_hash = r.le<uint64_t>(); p.reason = r.str(); return p; }
        case 17: { pkt::SaveChunkRequest p; p.snapshot_id = r.le<uint64_t>(); p.offset = r.le<uint32_t>(); return p; }
        case 18: {
            pkt::SaveChunk p;
            p.snapshot_id = r.le<uint64_t>(); p.offset = r.le<uint32_t>();
            size_t n = r.le<uint16_t>();
            if (n > kMaxSaveChunk) throw DecodeFail{DecodeError::TooManyItems};
            const uint8_t* d = r.take(n);
            p.data.assign(d, d + n);
            return p;
        }
        case 21: {
            WorldEntities p;
            p.seq = r.le<uint32_t>(); p.tick_ms = r.le<uint32_t>(); p.part = r.u8(); p.parts = r.u8();
            size_t n = r.u8();
            if (n > kMaxWorldEntities) throw DecodeFail{DecodeError::TooManyItems};
            p.entities.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                WorldEntity e;
                e.id = r.le<uint16_t>(); e.kind = r.u8(); e.flags = r.u8(); e.model_key = r.le<uint64_t>();
                e.pos = r.f3(); e.vel = r.f3(); e.heading = r.le<float>();
                if (e.flags & kWorldHasDriver) e.driver_model = r.le<uint64_t>();
                p.entities.push_back(e);
            }
            return p;
        }
        default: throw DecodeFail{DecodeError::UnknownKind, kind};
    }
}

}  // namespace

const char* describe(DecodeError e) {
    switch (e) {
        case DecodeError::TooShort: return "packet truncated";
        case DecodeError::BadMagic: return "invalid packet magic";
        case DecodeError::UnsupportedVersion: return "unsupported protocol version";
        case DecodeError::UnknownKind: return "unknown packet kind";
        case DecodeError::StringTooLong: return "string too long";
        case DecodeError::TooManyItems: return "too many items";
        case DecodeError::InvalidUtf8: return "invalid UTF-8 in packet string";
    }
    return "?";
}

std::vector<uint8_t> encode(const Packet& p) {
    Writer w;
    w.buf.insert(w.buf.end(), kMagic, kMagic + 4);
    w.u8(kProtocolVersion);
    w.u8(static_cast<uint8_t>(p.index() + 1));
    std::visit([&](const auto& body) { write_body(w, body); }, p);
    return std::move(w.buf);
}

DecodeResult decode(std::span<const uint8_t> data) {
    DecodeResult res;
    if (data.size() < 6) { res.error = DecodeError::TooShort; return res; }
    if (std::memcmp(data.data(), kMagic, 4) != 0) { res.error = DecodeError::BadMagic; return res; }
    if (data[4] != kProtocolVersion) {
        res.error = DecodeError::UnsupportedVersion;
        res.detail = data[4];
        return res;
    }
    Reader r(data.subspan(6));
    try {
        res.packet = read_body(data[5], r);
    } catch (const DecodeFail& f) {
        res.error = f.e;
        res.detail = f.detail;
    }
    return res;
}

}  // namespace coop
