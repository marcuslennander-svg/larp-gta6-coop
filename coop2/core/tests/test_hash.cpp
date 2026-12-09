#include <string>

#include "proto/hash.h"
#include "test.h"

using namespace coop;

TEST(matches_verified_protagonist_model_key) {
    CHECK_EQ(model_key("player_story000_00"), 0x6B13B6B43F959856ULL);
    CHECK_EQ(model_key("PLAYER_STORY000_00"), 0x6B13B6B43F959856ULL);
}

TEST(matches_verified_joaat_hashes) {
    CHECK_EQ(joaat("currency_cash"), 0x7C407083u);
    CHECK_EQ(joaat("CURRENCY_CASH"), 0x7C407083u);
}

TEST(model_key_covers_every_tail_length) {
    // Must not crash or read past the end for any length 0..40; distinct inputs differ.
    std::string s;
    uint64_t prev = model_key(s);
    for (int i = 0; i < 40; ++i) {
        s.push_back(static_cast<char>('a' + i % 26));
        uint64_t k = model_key(s);
        CHECK(k != prev);
        prev = k;
    }
}
