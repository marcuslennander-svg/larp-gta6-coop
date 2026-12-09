// The SEH helpers at the top hold no C++ objects with destructors, so __try/__except is
// allowed under /EHsc.
#include "rage/wallet.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace rage {
namespace {

// Verified GTA VI Xbox Series 1.0.2.1 wallet RVAs and currency bucket hashes
// (unchanged from profile.rs / seh.c).
constexpr uintptr_t kBankRva = 0x00B7C910;
constexpr uintptr_t kStashRva = 0x00B7C990;
constexpr uintptr_t kCashRva = 0x00B7C9E0;
constexpr uintptr_t kTotalRva = 0x00B7CA30;
constexpr uintptr_t kHudRva = 0x00B7CA60;
constexpr uintptr_t kPlayerInfoRva = 0x0AB56E38;
constexpr uintptr_t kEntityFromHandleRva = 0x050AB0D0;
constexpr uintptr_t kStorageReadyRva = 0x00129270;
constexpr uintptr_t kCurrencyDefRva = 0x03338D40;
constexpr uintptr_t kItemLookupRva = 0x02EB6CA0;
constexpr uintptr_t kForEachRva = 0x02EB7360;
constexpr uintptr_t kCbCopyRva = 0x008D04C0;
constexpr uintptr_t kCbDestroyRva = 0x00004380;
constexpr uint32_t kCurrencyItem = 0x7C407083u;
constexpr uint32_t kBucketWallet = 0x96F2DE61u;
constexpr uint32_t kBucketBank = 0x545AA73Au;
constexpr uint32_t kBucketStash = 0xA1768710u;

using BalFn = int64_t (*)();
using ItemLookupFn = uint64_t (*)(uint64_t, uint16_t, uint32_t, uint32_t);
using EntityFromHandleFn = uint64_t (*)(uint32_t);
using ReadyFn = uint32_t (*)(uint32_t, uint64_t);
using CurrencyDefFn = void* (*)(uint32_t);
using ForEachFn = void (*)(uint64_t, void*, void*);
using HudFn = void (*)(int64_t, int64_t, int64_t, int64_t);

struct WalletScan {
    ItemLookupFn lookup;
    uint32_t count;
    uint64_t items[8];
};

struct alignas(16) WalletCallback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};

bool seh_read_balance(uintptr_t fn, int64_t* out) {
    *out = 0;
    __try {
        *out = reinterpret_cast<BalFn>(fn)();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

uint32_t wallet_collect_cb(void* payload, uint64_t element, uint32_t variant) {
    WalletScan* scan = *static_cast<WalletScan**>(payload);
    uint64_t list = *reinterpret_cast<const uint64_t*>(element + 0x08);
    uint16_t count = *reinterpret_cast<const uint16_t*>(element + 0x10);
    uint64_t item = scan->lookup(list, count, kCurrencyItem, variant);
    if (item && scan->count < 8) scan->items[scan->count++] = item;
    return 1;
}

bool seh_set_bucket(uintptr_t base, uint32_t bucket, int64_t qty, bool is_wallet) {
    if (!base || qty < 1) return false;
    __try {
        uint64_t info = *reinterpret_cast<const uint64_t*>(base + kPlayerInfoRva);
        if (!info) return false;
        uint32_t handle = *reinterpret_cast<const uint32_t*>(info + 0x9C);
        if (!handle) return false;
        uint64_t ped = reinterpret_cast<EntityFromHandleFn>(base + kEntityFromHandleRva)(handle);
        if (!ped) return false;
        uint32_t id = *reinterpret_cast<const uint32_t*>(ped + 0x0C);
        uint64_t storage = *reinterpret_cast<const uint64_t*>(ped + 0x10);
        if (!reinterpret_cast<ReadyFn>(base + kStorageReadyRva)(id, storage)) return false;
        void* def = reinterpret_cast<CurrencyDefFn>(base + kCurrencyDefRva)(bucket);
        if (!def) return false;

        WalletScan scan;
        std::memset(&scan, 0, sizeof scan);
        scan.lookup = reinterpret_cast<ItemLookupFn>(base + kItemLookupRva);
        WalletCallback cb;
        std::memset(&cb, 0, sizeof cb);
        cb.payload[0] = &scan;
        cb.invoke = reinterpret_cast<void*>(&wallet_collect_cb);
        cb.copy = reinterpret_cast<void*>(base + kCbCopyRva);
        cb.destroy = reinterpret_cast<void*>(base + kCbDestroyRva);
        reinterpret_cast<ForEachFn>(base + kForEachRva)(ped, def, &cb);
        if (scan.count == 0) return false;

        bool updated = false;
        for (uint32_t i = 0; i < scan.count; ++i) {
            uint64_t item = scan.items[i];
            uint64_t idef = *reinterpret_cast<const uint64_t*>(item + 0x38);
            if (!idef) continue;
            if (*reinterpret_cast<const uint32_t*>(idef + 0x08) == kCurrencyItem) {
                *reinterpret_cast<int64_t*>(item + 0x18) = qty;
                updated = true;
            }
        }
        if (updated && is_wallet) {
            int64_t cash = reinterpret_cast<BalFn>(base + kCashRva)();
            int64_t bank = reinterpret_cast<BalFn>(base + kBankRva)();
            int64_t stash = reinterpret_cast<BalFn>(base + kStashRva)();
            int64_t total = reinterpret_cast<BalFn>(base + kTotalRva)();
            reinterpret_cast<HudFn>(base + kHudRva)(total, cash, stash, bank);
        }
        return updated;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

std::optional<WalletBalances> read_live_wallet(uintptr_t base) {
    if (!base) return std::nullopt;
    int64_t w = 0, b = 0, s = 0;
    bool ok1 = seh_read_balance(base + kCashRva, &w);
    bool ok2 = seh_read_balance(base + kBankRva, &b);
    bool ok3 = seh_read_balance(base + kStashRva, &s);
    if (!ok1 && !ok2 && !ok3) return std::nullopt;
    return WalletBalances{std::max<int64_t>(w, 0), std::max<int64_t>(b, 0), std::max<int64_t>(s, 0)};
}

std::optional<WalletBalances> set_exact_live_balances(uintptr_t base, int64_t wallet, int64_t bank, int64_t stash) {
    if (!base) return std::nullopt;
    if (wallet >= 1) (void)seh_set_bucket(base, kBucketWallet, std::min(wallet, kWalletCap), true);
    if (bank >= 1) (void)seh_set_bucket(base, kBucketBank, std::min(bank, kBankCap), false);
    if (stash >= 1) (void)seh_set_bucket(base, kBucketStash, std::min(stash, kBankCap), false);
    return read_live_wallet(base);
}

std::optional<WalletBalances> adjust_live_cash(uintptr_t base, int64_t delta, std::string* error) {
    auto fail = [&](std::string e) -> std::optional<WalletBalances> {
        if (error) *error = std::move(e);
        return std::nullopt;
    };
    auto cur = read_live_wallet(base);
    if (!cur) return fail("live wallet not ready yet");
    if (delta < 0) {
        const int64_t need = -delta;
        if (cur->wallet >= need + 1) {
            if (!seh_set_bucket(base, kBucketWallet, std::max<int64_t>(cur->wallet - need, 1), true))
                return fail("failed to update in-game wallet bucket");
        } else if (cur->bank >= need + 1) {
            if (!seh_set_bucket(base, kBucketBank, std::max<int64_t>(cur->bank - need, 1), false))
                return fail("failed to update in-game bank bucket");
        } else {
            return fail("insufficient funds (wallet=$" + std::to_string(cur->wallet) + ", bank=$" +
                        std::to_string(cur->bank) + ", need=$" + std::to_string(need) + ")");
        }
    } else if (delta > 0) {
        const int64_t new_wallet = cur->wallet > INT64_MAX - delta ? INT64_MAX : cur->wallet + delta;
        if (new_wallet <= kWalletCap) {
            if (!seh_set_bucket(base, kBucketWallet, new_wallet, true))
                return fail("failed to credit in-game wallet bucket");
        } else {
            const int64_t new_bank =
                std::min(cur->bank > INT64_MAX - delta ? INT64_MAX : cur->bank + delta, kBankCap);
            if (!seh_set_bucket(base, kBucketBank, new_bank, false)) return fail("failed to credit in-game bank bucket");
        }
    }
    auto after = read_live_wallet(base);
    return after ? after : cur;
}

}  // namespace rage
