#include "proto/reliable.h"

#include <algorithm>
#include <cstring>

#include "proto/packet.h"

namespace coop {
namespace {

constexpr uint8_t kMagic[4] = {'L', 'R', 'P', 'C'};

void header(std::vector<uint8_t>& b, uint8_t kind) {
    b.insert(b.end(), kMagic, kMagic + 4);
    b.push_back(kProtocolVersion);
    b.push_back(kind);
}

template <class T>
void put(std::vector<uint8_t>& b, T v) {
    uint8_t tmp[sizeof(T)];
    std::memcpy(tmp, &v, sizeof(T));
    b.insert(b.end(), tmp, tmp + sizeof(T));
}

template <class T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

// seq a is newer than b (wrap-safe)
bool newer(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) > 0; }

}  // namespace

uint8_t packet_kind(std::span<const uint8_t> d) {
    if (d.size() < 6 || std::memcmp(d.data(), kMagic, 4) != 0 || d[4] != kProtocolVersion) return 0;
    return d[5];
}

std::vector<uint8_t> encode_reliable(const ReliableFrame& f) {
    std::vector<uint8_t> b;
    b.reserve(16 + f.inner.size());
    header(b, kKindReliable);
    put(b, f.seq);
    put(b, f.ack);
    put(b, static_cast<uint16_t>(f.inner.size()));
    b.insert(b.end(), f.inner.begin(), f.inner.end());
    return b;
}

std::vector<uint8_t> encode_ack(uint32_t ack) {
    std::vector<uint8_t> b;
    header(b, kKindAck);
    put(b, ack);
    return b;
}

std::optional<ReliableFrame> decode_reliable(std::span<const uint8_t> d) {
    if (packet_kind(d) != kKindReliable || d.size() < 6 + 10) return std::nullopt;
    ReliableFrame f;
    f.seq = get<uint32_t>(d.data() + 6);
    f.ack = get<uint32_t>(d.data() + 10);
    size_t len = get<uint16_t>(d.data() + 14);
    if (d.size() != 16 + len || len > 1400) return std::nullopt;
    f.inner.assign(d.begin() + 16, d.end());
    return f;
}

std::optional<uint32_t> decode_ack(std::span<const uint8_t> d) {
    if (packet_kind(d) != kKindAck || d.size() < 10) return std::nullopt;
    return get<uint32_t>(d.data() + 6);
}

void ReliableChannel::reset() { *this = ReliableChannel(); }

void ReliableChannel::send(std::vector<uint8_t> inner) { queue_.push_back(std::move(inner)); }

void ReliableChannel::on_ack(uint32_t ack) {
    while (!unacked_.empty() && !newer(unacked_.front().seq, ack)) unacked_.pop_front();
}

std::vector<std::vector<uint8_t>> ReliableChannel::poll(uint64_t now_ms, float rtt_ms) {
    std::vector<std::vector<uint8_t>> out;
    while (!queue_.empty() && unacked_.size() < kMaxInFlight) {
        unacked_.push_back(Pending{next_seq_++, std::move(queue_.front())});
        queue_.pop_front();
    }
    const uint64_t rto = std::clamp<uint64_t>(static_cast<uint64_t>(rtt_ms * 1.5f) + 20, kMinResendMs, kMaxResendMs);
    for (auto& p : unacked_) {
        if (p.sends == 0 || now_ms - p.last_sent >= rto * std::min<uint32_t>(p.sends, 4)) {
            if (p.sends > 0) ++resends_;
            if (++p.sends > kGiveUpAfter) failed_ = true;
            p.last_sent = now_ms;
            out.push_back(encode_reliable({p.seq, recv_contig_, p.inner}));
            ack_due_ = false;  // every frame carries our ack
        }
    }
    if (ack_due_) {
        out.push_back(encode_ack(recv_contig_));
        ack_due_ = false;
    }
    return out;
}

std::vector<std::vector<uint8_t>> ReliableChannel::on_receive(std::span<const uint8_t> data, uint64_t) {
    std::vector<std::vector<uint8_t>> deliver;
    if (auto a = decode_ack(data)) {
        on_ack(*a);
        return deliver;
    }
    auto f = decode_reliable(data);
    if (!f) return deliver;
    on_ack(f->ack);
    ack_due_ = true;  // always answer, even duplicates (our previous ack may have been lost)
    if (!newer(f->seq, recv_contig_)) return deliver;  // already delivered
    out_of_order_.emplace(f->seq, std::move(f->inner));
    if (out_of_order_.size() > kMaxInFlight * 2) out_of_order_.erase(std::prev(out_of_order_.end()));
    for (auto it = out_of_order_.find(recv_contig_ + 1); it != out_of_order_.end();
         it = out_of_order_.find(recv_contig_ + 1)) {
        deliver.push_back(std::move(it->second));
        out_of_order_.erase(it);
        ++recv_contig_;
    }
    return deliver;
}

}  // namespace coop
