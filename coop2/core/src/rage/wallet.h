#pragma once
// The live in-game wallet (cash, bank, stash). Port of profile.rs read_live_wallet /
// set_exact_live_balances / adjust_live_cash and the seh.c wallet helpers; same verified
// 1.0.2.1 addresses.
#include <cstdint>
#include <optional>
#include <string>

namespace rage {

struct WalletBalances {
    int64_t wallet = 0, bank = 0, stash = 0;
};

constexpr int64_t kWalletCap = 20'000;
constexpr int64_t kBankCap = 999'999'999;

std::optional<WalletBalances> read_live_wallet(uintptr_t base);
// Sets each balance that is >= 1 (wallet capped at $20,000); returns what the game then has.
std::optional<WalletBalances> set_exact_live_balances(uintptr_t base, int64_t wallet, int64_t bank, int64_t stash);
// Adds (delta > 0: to the wallet, or the bank when the wallet would pass its cap) or takes
// money (delta < 0: from the wallet, else the bank). Error text on failure.
std::optional<WalletBalances> adjust_live_cash(uintptr_t base, int64_t delta, std::string* error);

}  // namespace rage
