// Reliable channel under loss, duplication and reordering.
#include <random>

#include "proto/packet.h"
#include "proto/reliable.h"
#include "test.h"

using namespace coop;

namespace {

std::vector<uint8_t> ev(uint32_t id) { return encode(pkt::CashTransfer{id, int64_t(id) * 10, "x"}); }

uint32_t id_of(const std::vector<uint8_t>& inner) {
    auto r = decode(inner);
    auto* c = r.packet ? std::get_if<pkt::CashTransfer>(&*r.packet) : nullptr;
    return c ? c->transfer_id : 0;
}

// Two channels talking through a lossy, reordering, duplicating link for `ms` milliseconds.
struct Link {
    ReliableChannel a, b;
    std::mt19937 rng{12345};
    double loss = 0, dup = 0;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> to_a, to_b;  // (arrival, datagram)
    std::vector<uint32_t> got_b;

    void ship(std::vector<std::vector<uint8_t>> dgs, uint64_t now, bool towards_b) {
        std::uniform_real_distribution<double> u(0, 1);
        std::uniform_int_distribution<int> lat(10, 60);
        for (auto& d : dgs) {
            if (u(rng) < loss) continue;
            int copies = u(rng) < dup ? 2 : 1;
            for (int c = 0; c < copies; ++c) (towards_b ? to_b : to_a).push_back({now + uint64_t(lat(rng)), d});
        }
    }
    void run(uint64_t from, uint64_t to) {
        for (uint64_t now = from; now < to; now += 5) {
            ship(a.poll(now, 40), now, true);
            ship(b.poll(now, 40), now, false);
            for (auto* q : {&to_a, &to_b}) {
                bool to_b_q = q == &to_b;
                for (size_t i = 0; i < q->size();) {
                    if ((*q)[i].first <= now) {
                        auto dg = std::move((*q)[i].second);
                        q->erase(q->begin() + static_cast<ptrdiff_t>(i));
                        auto out = (to_b_q ? b : a).on_receive(dg, now);
                        if (to_b_q)
                            for (auto& inner : out) got_b.push_back(id_of(inner));
                    } else {
                        ++i;
                    }
                }
            }
        }
    }
};

}  // namespace

TEST(reliable_frames_roundtrip) {
    auto bytes = encode_reliable({7, 3, ev(5)});
    CHECK_EQ(packet_kind(bytes), kKindReliable);
    auto f = decode_reliable(bytes);
    CHECK(f && f->seq == 7 && f->ack == 3 && id_of(f->inner) == 5);
    auto a = decode_ack(encode_ack(42));
    CHECK(a && *a == 42);
    // A v3 decoder (the Rust mod) sees an unknown kind and ignores it.
    CHECK(decode(bytes).error == DecodeError::UnknownKind);
    // truncated
    bytes.pop_back();
    CHECK(!decode_reliable(bytes));
}

TEST(delivers_everything_in_order_on_a_clean_link) {
    Link l;
    for (uint32_t i = 1; i <= 50; ++i) l.a.send(ev(i));
    l.run(0, 2000);
    CHECK_EQ(l.got_b.size(), 50u);
    bool ordered = true;
    for (size_t i = 0; i < l.got_b.size(); ++i) ordered &= l.got_b[i] == i + 1;
    CHECK(ordered);
    CHECK_EQ(l.a.in_flight(), 0u);
}

TEST(survives_30_percent_loss_with_duplicates_and_reordering) {
    Link l;
    l.loss = 0.30;
    l.dup = 0.10;
    for (uint32_t i = 1; i <= 200; ++i) l.a.send(ev(i));
    l.run(0, 20000);
    CHECK_EQ(l.got_b.size(), 200u);  // each exactly once
    bool ordered = true;
    for (size_t i = 0; i < l.got_b.size(); ++i) ordered &= l.got_b[i] == i + 1;
    CHECK(ordered);
    CHECK_EQ(l.a.in_flight(), 0u);
    CHECK(!l.a.failed());
    CHECK(l.a.resends() > 0);
}

TEST(reports_a_dead_link) {
    ReliableChannel c;
    c.send(ev(1));
    for (uint64_t now = 0; now < 120000; now += 10) c.poll(now, 40);
    CHECK(c.failed());
}

TEST(acks_duplicates_so_the_sender_stops) {
    ReliableChannel a, b;
    a.send(ev(1));
    auto first = a.poll(0, 40);
    CHECK_EQ(first.size(), 1u);
    CHECK_EQ(b.on_receive(first[0], 10).size(), 1u);
    CHECK_EQ(b.on_receive(first[0], 20).size(), 0u);  // duplicate: not delivered twice
    auto acks = b.poll(30, 40);
    CHECK_EQ(acks.size(), 1u);
    a.on_receive(acks[0], 40);
    CHECK_EQ(a.in_flight(), 0u);
}
