#pragma once
// Reliable, ordered delivery for events over UDP (blueprint Part 2 "Ch 1"): cash transfers,
// save restores, name updates, disconnects. Pure logic (no sockets) so it is unit-tested
// with simulated loss.
//
// Wire: new packet kinds that v4.1.x Rust mods don't know (they log and ignore them), and
// only used after both sides said so in the Hello/Welcome capability tail:
//   kind 19 Reliable: u32 seq, u32 ack, u16 len, <len bytes: a complete encoded v3 packet>
//   kind 20 Ack:      u32 ack
// `ack` = highest seq received with nothing missing before it (cumulative).
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace coop {

constexpr uint8_t kKindReliable = 19;
constexpr uint8_t kKindAck = 20;
constexpr uint32_t kCapReliable = 1u << 0;  // capability bit in the Hello/Welcome tail

struct ReliableFrame {
    uint32_t seq = 0, ack = 0;
    std::vector<uint8_t> inner;  // encoded packet
};

std::vector<uint8_t> encode_reliable(const ReliableFrame& f);
std::vector<uint8_t> encode_ack(uint32_t ack);
// nullopt if `data` is not a well-formed kind 19 frame.
std::optional<ReliableFrame> decode_reliable(std::span<const uint8_t> data);
std::optional<uint32_t> decode_ack(std::span<const uint8_t> data);
uint8_t packet_kind(std::span<const uint8_t> data);  // 0 if not one of ours

class ReliableChannel {
public:
    static constexpr size_t kMaxInFlight = 256;
    static constexpr uint64_t kMinResendMs = 60;
    static constexpr uint64_t kMaxResendMs = 1000;
    static constexpr uint32_t kGiveUpAfter = 40;  // resends; then the link counts as dead

    // Queue an encoded packet; it is sent by the next poll().
    void send(std::vector<uint8_t> inner);
    // Datagrams to put on the wire now (new sends, resends, pure acks).
    std::vector<std::vector<uint8_t>> poll(uint64_t now_ms, float rtt_ms);
    // Feed a received kind 19/20 datagram; returns inner packets now deliverable, in order.
    std::vector<std::vector<uint8_t>> on_receive(std::span<const uint8_t> data, uint64_t now_ms);

    void reset();
    size_t in_flight() const { return unacked_.size(); }
    bool failed() const { return failed_; }
    uint64_t resends() const { return resends_; }

private:
    struct Pending {
        uint32_t seq;
        std::vector<uint8_t> inner;
        uint64_t last_sent = 0;
        uint32_t sends = 0;
    };
    void on_ack(uint32_t ack);

    uint32_t next_seq_ = 1;
    std::deque<Pending> unacked_;          // oldest first
    std::deque<std::vector<uint8_t>> queue_;  // waiting for room
    uint32_t recv_contig_ = 0;             // highest in-order seq delivered
    std::map<uint32_t, std::vector<uint8_t>> out_of_order_;
    bool ack_due_ = false;
    bool failed_ = false;
    uint64_t resends_ = 0;
};

}  // namespace coop
