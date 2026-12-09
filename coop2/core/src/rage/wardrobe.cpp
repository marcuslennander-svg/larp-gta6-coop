#include "rage/wardrobe.h"

#include <cstring>

#include "proto/hash.h"
#include "util/log.h"

namespace rage {
using namespace coop;
namespace {

// Verified GTA VI 1.0.2.1 wardrobe inventory tree hashes (same as wardrobe.rs).
constexpr uint32_t kCharacterItem = 0x4F31C2D3;
constexpr uint32_t kWardrobeItem = 0x350BCC77;
constexpr uint32_t kWardrobeSlot = 0x3DABBFA7;

struct alignas(16) GuidBuf {
    uint64_t v[4] = {};
};

struct alignas(16) InvRec {
    uint8_t b[128] = {};
    template <class T>
    T at(size_t off) const {
        T x;
        std::memcpy(&x, b + off, sizeof x);
        return x;
    }
    std::array<uint64_t, 2> guid() const { return {at<uint64_t>(0), at<uint64_t>(8)}; }
    uint32_t item_id() const { return at<uint32_t>(0x10); }
    uint32_t slot() const { return at<uint32_t>(0x24); }
    bool worn() const { return b[0x28] != 0; }
    uint32_t child_count() const { return at<uint32_t>(0x38); }
};

uint64_t ptr(const void* p) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p)); }
uint64_t inv_arg(int32_t inv) { return static_cast<uint64_t>(static_cast<uint32_t>(inv)); }
bool ok(const std::optional<Ret>& r) { return r && ((*r)[0] & 0xFF) != 0; }

std::optional<int32_t> inventory_of(const NativeTable& n, Entity ped) {
    auto r = n.call(id::INVENTORY_GET_INVENTORY_ID_FROM_PED, {ped.a, ped.b});
    if (!r) return std::nullopt;
    return static_cast<int32_t>(static_cast<uint32_t>((*r)[0]));
}

// The character item, then the wardrobe under it. Returns the wardrobe GUID or why not.
bool wardrobe_root(const NativeTable& n, int32_t inv, GuidBuf& ward, std::string* why) {
    const GuidBuf zero;
    GuidBuf chr;
    if (!ok(n.call(id::INVENTORY_GET_GUID_FROM_ITEMID, {inv_arg(inv), ptr(&zero), kCharacterItem, 0, ptr(&chr)}))) {
        if (why) *why = log::format("inventory %d has no character item", inv);
        return false;
    }
    if (!ok(n.call(id::INVENTORY_GET_GUID_FROM_ITEMID,
                   {inv_arg(inv), ptr(&chr), kWardrobeItem, kWardrobeSlot, ptr(&ward)}))) {
        if (why) *why = log::format("inventory %d has no wardrobe under the character item", inv);
        return false;
    }
    return true;
}

}  // namespace

uint32_t detect_story_char(const NativeTable& n, Entity ped) {
    if (!ped.valid()) return 0;
    for (uint32_t ch : {kCharJason, kCharLucia}) {
        Entity pc = n.create_persistent_character(ch);
        if (n.is_persistent_character_valid(pc) && n.get_perschar_ped_index(pc) == ped) return ch;
    }
    return 0;
}

std::pair<int32_t, std::vector<WardrobeEntry>> scan_wardrobe(const NativeTable& n, Entity ped) {
    std::vector<WardrobeEntry> entries;
    if (!ped.valid()) return {0, entries};
    const int32_t inv = inventory_of(n, ped).value_or(-1);
    if (!is_valid_inv_id(inv)) return {0, entries};
    GuidBuf ward;
    if (!wardrobe_root(n, inv, ward, nullptr)) return {inv, entries};

    struct Node {
        std::array<uint64_t, 2> g;
        uint8_t depth;
    };
    std::vector<Node> stack{{{ward.v[0], ward.v[1]}, 0}};
    size_t visited = 0;
    while (!stack.empty()) {
        Node node = stack.back();
        stack.pop_back();
        if (visited >= 2048 || node.depth > 6) break;
        ++visited;
        GuidBuf g;
        g.v[0] = node.g[0];
        g.v[1] = node.g[1];
        InvRec rec;
        if (!ok(n.call(id::INVENTORY_GET_INVENTORY_ITEM, {inv_arg(inv), ptr(&g), ptr(&rec), 0}))) continue;
        const uint32_t cc = std::min<uint32_t>(rec.child_count(), 256);
        if (node.depth > 0 && cc == 0 && rec.item_id() != 0) {
            entries.push_back({rec.item_id(), rec.slot(), rec.guid(), rec.worn()});
            continue;
        }
        for (uint32_t i = 0; i < cc; ++i) {
            InvRec child;
            if (!ok(n.call(id::INVENTORY_GET_INVENTORY_ITEM_CHILD, {inv_arg(inv), ptr(&g), i, ptr(&child)}))) continue;
            const auto cg = child.guid();
            if (cg[0] == 0 && cg[1] == 0) continue;
            if (child.child_count() > 0 && node.depth < 5)
                stack.push_back({cg, static_cast<uint8_t>(node.depth + 1)});
            else if (child.item_id() != 0)
                entries.push_back({child.item_id(), child.slot(), cg, child.worn()});
        }
    }
    sort_wardrobe(entries);
    return {inv, entries};
}

std::string diagnose_wardrobe(const NativeTable& n, Entity ped) {
    if (!ped.valid()) return "no ped";
    auto inv = inventory_of(n, ped);
    if (!inv) return "inventory native missing from this game build";
    if (!is_valid_inv_id(*inv)) return log::format("ped has no inventory (id=%d)", *inv);
    GuidBuf ward;
    std::string why;
    if (!wardrobe_root(n, *inv, ward, &why)) return why;
    auto [_, entries] = scan_wardrobe(n, ped);
    size_t worn = 0;
    for (const auto& e : entries) worn += e.worn;
    return log::format("inventory 0x%08X wardrobe ok: %zu items, %zu marked worn", static_cast<uint32_t>(*inv),
                       entries.size(), worn);
}

bool equip_guid(const NativeTable& n, int32_t inv, const std::array<uint64_t, 2>& guid, bool on) {
    if (!is_valid_inv_id(inv)) return false;
    GuidBuf g;
    g.v[0] = guid[0];
    g.v[1] = guid[1];
    return n.call(id::INVENTORY_EQUIP_ITEM_WITH_GUID, {inv_arg(inv), ptr(&g), on ? 1ull : 0ull, 0}).has_value();
}

OutfitSync capture_outfit(const NativeTable& n, Entity ped, uint32_t char_hash, uint64_t model_key) {
    OutfitSync o;
    o.char_hash = char_hash;
    o.model_key = model_key;
    o.outfit_hash = char_hash ? n.get_perschar_outfit(char_hash) : 0;
    o.worn_items = worn_item_ids(scan_wardrobe(n, ped).second);
    return o;
}

OutfitApply apply_outfit_to_inventory(const NativeTable& n, Entity ped, uint32_t char_hash, const OutfitSync& o) {
    OutfitApply res;
    res.requested = o.worn_items.size();
    if (!char_hash || !ped.valid()) return res;
    if (!o.worn_items.empty()) {
        auto [inv, entries] = scan_wardrobe(n, ped);
        if (is_valid_inv_id(inv)) {
            OutfitPlan plan = plan_outfit(entries, o.worn_items);
            if (plan.matched > 0) {
                res.matched = plan.matched;
                // Custom items replace the preset outfit.
                if (n.get_perschar_outfit(char_hash) != 0) {
                    n.set_perschar_outfit(char_hash, 0);
                    res.changed = true;
                }
                for (size_t i : plan.toggle)
                    if (equip_guid(n, inv, entries[i].guid, !entries[i].worn)) res.changed = true;
                return res;
            }
        }
    }
    // No worn items, or none owned here: fall back to the preset outfit.
    if (o.outfit_hash && n.get_perschar_outfit(char_hash) != o.outfit_hash) {
        n.set_perschar_outfit(char_hash, o.outfit_hash);
        res.changed = true;
    }
    return res;
}

}  // namespace rage
