#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint64_t* args;
    uint64_t* ret;
    int32_t argc;
    int32_t retc;
} NativeContextC;

typedef void (*NativeHandlerFn)(NativeContextC*);

static int is_readable(uint64_t p, size_t n) {
    MEMORY_BASIC_INFORMATION mi;
    if (p < 0x10000ULL || p + n < p) return 0;
    for (uint64_t q = p & ~0xFFFULL; q < p + n; q += 0x1000ULL) {
        if (!VirtualQuery((LPCVOID)q, &mi, sizeof(mi)) ||
            mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
            !(mi.Protect & 0xEE)) {
            return 0;
        }
    }
    return 1;
}

uint32_t seh_call_native(void* handler, NativeContextC* ctx) {
    if (!handler || !ctx) return 0xC0000005u;
    __try {
        ((NativeHandlerFn)handler)(ctx);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

int32_t seh_read_mem(uint64_t addr, void* out, size_t len) {
    if (!out || len == 0 || !is_readable(addr, len)) return 0;
    __try {
        memcpy(out, (const void*)addr, len);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int32_t seh_is_readable(uint64_t addr, size_t len) {
    return is_readable(addr, len);
}

uint64_t seh_read_gs_qword(uint32_t offset) {
    return __readgsqword(offset);
}

uint32_t seh_call_u64_fn1(void* fn_ptr, uint64_t a, uint64_t* out_ret) {
    if (!fn_ptr || !out_ret) return 0xC0000005u;
    *out_ret = 0;
    __try {
        typedef uint64_t (*Fn1)(uint64_t);
        *out_ret = ((Fn1)fn_ptr)(a);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_ret = 0;
        return GetExceptionCode();
    }
}

uint32_t seh_call_void_fn2(void* fn_ptr, void* a, void* b) {
    if (!fn_ptr) return 0xC0000005u;
    __try {
        typedef void (*Fn2)(void*, void*);
        ((Fn2)fn_ptr)(a, b);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

int32_t seh_wallet_read_i64(void* fn_ptr, int64_t* out_val) {
    if (!fn_ptr || !out_val) return 0;
    *out_val = 0;
    __try {
        typedef int64_t (*BalFn)(void);
        *out_val = ((BalFn)fn_ptr)();
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_val = 0;
        return 0;
    }
}

typedef uint64_t (*ItemLookupFn)(uint64_t, uint16_t, uint32_t, uint32_t);
typedef uint64_t (*EntityFromHandleFn)(uint32_t);
typedef uint32_t (*ReadyFn)(uint32_t, uint64_t);
typedef void* (*CurrencyDefFn)(uint32_t);
typedef void (*ForEachFn)(uint64_t, void*, void*);
typedef void (*HudFn)(int64_t, int64_t, int64_t, int64_t);

typedef struct {
    ItemLookupFn lookup;
    uint32_t count;
    uint64_t items[8];
} WalletScan;

typedef struct __declspec(align(16)) {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
} WalletCallback;

static uint32_t __fastcall wallet_collect_cb(void* payload, uint64_t element, uint32_t variant) {
    WalletScan* scan = *(WalletScan**)payload;
    uint64_t list = *(const uint64_t*)(element + 0x08);
    uint16_t count = *(const uint16_t*)(element + 0x10);
    uint64_t item = scan->lookup(list, count, 0x7C407083u, variant);
    if (item && scan->count < 8) {
        scan->items[scan->count++] = item;
    }
    return 1;
}

int32_t seh_wallet_set_bucket(uint64_t base, uint32_t bucket_hash, int64_t target_qty, int32_t is_wallet) {
    if (!base || target_qty < 1) return 0;
    __try {
        uint64_t info = *(const uint64_t*)(base + 0x0AB56E38ULL);
        if (!info) return 0;
        uint32_t handle = *(const uint32_t*)(info + 0x9C);
        if (!handle) return 0;
        uint64_t ped = ((EntityFromHandleFn)(base + 0x050AB0D0ULL))(handle);
        if (!ped) return 0;

        uint32_t id = *(const uint32_t*)(ped + 0x0C);
        uint64_t storage = *(const uint64_t*)(ped + 0x10);
        if (!((ReadyFn)(base + 0x00129270ULL))(id, storage)) return 0;

        void* def = ((CurrencyDefFn)(base + 0x03338D40ULL))(bucket_hash);
        if (!def) return 0;

        WalletScan scan;
        memset(&scan, 0, sizeof(scan));
        scan.lookup = (ItemLookupFn)(base + 0x02EB6CA0ULL);

        WalletCallback cb;
        memset(&cb, 0, sizeof(cb));
        cb.payload[0] = &scan;
        cb.invoke = (void*)&wallet_collect_cb;
        cb.copy = (void*)(base + 0x008D04C0ULL);
        cb.destroy = (void*)(base + 0x00004380ULL);

        ((ForEachFn)(base + 0x02EB7360ULL))(ped, def, &cb);
        if (scan.count == 0) return 0;

        int32_t updated = 0;
        for (uint32_t i = 0; i < scan.count; i++) {
            uint64_t item = scan.items[i];
            uint64_t idef = *(const uint64_t*)(item + 0x38);
            if (!idef) continue;
            uint32_t dhash = *(const uint32_t*)(idef + 0x08);
            if (dhash == 0x7C407083u) {
                *(int64_t*)(item + 0x18) = target_qty;
                updated = 1;
            }
        }
        if (updated && is_wallet) {
            int64_t cash = ((int64_t(*)(void))(base + 0x00B7C9E0ULL))();
            int64_t bank = ((int64_t(*)(void))(base + 0x00B7C910ULL))();
            int64_t stash = ((int64_t(*)(void))(base + 0x00B7C990ULL))();
            int64_t total = ((int64_t(*)(void))(base + 0x00B7CA30ULL))();
            ((HudFn)(base + 0x00B7CA60ULL))(total, cash, stash, bank);
        }
        return updated;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

/* =========================================================================
 * Direct RAGE 9 Spatial-Grid Enumerators (GTA VI Xbox v1.0.2.1, 0x6AF783D4)
 * ========================================================================= */

#define EXPECTED_PE_TIMESTAMP 0x6AF783D4u

typedef struct {
    uint64_t a;
    uint64_t b;
} EntityC;

typedef struct {
    uint64_t node_ptr;
    float dist_sq;
    uint32_t pad;
} SpatialResultC;

typedef struct __declspec(align(16)) {
    float x, y, z, w;
} RageVec4C;

typedef int32_t (*QuerySpatialArrayFn)(void* grid, const RageVec4C* pos, float radius, SpatialResultC* out, int32_t max_n, uint8_t flag);
typedef uint64_t (*VehResolveFn)(uint64_t raw);
typedef void (*EntityMakeHandleFn)(uint64_t ent_ptr, EntityC* out_handle, int32_t mode);

uint32_t seh_get_pe_timestamp(uint64_t base) {
    if (!base || !is_readable(base, 0x200)) return 0;
    __try {
        const uint8_t* p = (const uint8_t*)base;
        if (p[0] != 'M' || p[1] != 'Z') return 0;
        uint32_t e_lfanew = *(const uint32_t*)(p + 0x3C);
        if (e_lfanew > 0x4000 || !is_readable(base + e_lfanew, 24)) return 0;
        const uint8_t* pe = p + e_lfanew;
        if (pe[0] != 'P' || pe[1] != 'E' || pe[2] != 0 || pe[3] != 0) return 0;
        return *(const uint32_t*)(pe + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void partial_sort_spatial(SpatialResultC* arr, int32_t n, int32_t k) {
    if (k > n) k = n;
    for (int32_t i = 0; i < k; i++) {
        int32_t best = i;
        for (int32_t j = i + 1; j < n; j++) {
            if (arr[j].dist_sq < arr[best].dist_sq) {
                best = j;
            }
        }
        if (best != i) {
            SpatialResultC tmp = arr[i];
            arr[i] = arr[best];
            arr[best] = tmp;
        }
    }
}

static int entity_list_contains(const EntityC* arr, int32_t count, EntityC e) {
    for (int32_t i = 0; i < count; i++) {
        if (arr[i].a == e.a && arr[i].b == e.b) return 1;
    }
    return 0;
}

int32_t seh_enum_vehicles_in_radius(
    uint64_t base,
    float x,
    float y,
    float z,
    float radius,
    EntityC* out,
    int32_t max_out
) {
    if (!base || !out || max_out <= 0 || radius <= 0.0f) return -1;
    if (seh_get_pe_timestamp(base) != EXPECTED_PE_TIMESTAMP) return -1;
    if (max_out > 64) max_out = 64;
    __try {
        if (!is_readable(base + 0x0A9EC940ULL, 8)) return -1;
        void* grid = *(void* const*)(base + 0x0A9EC940ULL);
        if (!grid || !is_readable((uint64_t)grid, 0x40)) return -1;

        RageVec4C pos = { x, y, z, 0.0f };
        SpatialResultC raw[128];
        QuerySpatialArrayFn query_fn = (QuerySpatialArrayFn)(base + 0x04F8D270ULL);
        int32_t found = query_fn(grid, &pos, radius, raw, 128, 0);
        if (found <= 0) return 0;
        if (found > 128) found = 128;

        /* Sort nearest entries first BEFORE allocating/resolving script handles */
        int32_t inspect = max_out + 8;
        if (inspect > found) inspect = found;
        partial_sort_spatial(raw, found, inspect);

        VehResolveFn resolve_veh = (VehResolveFn)(base + 0x05310CD0ULL);
        EntityMakeHandleFn make_handle = (EntityMakeHandleFn)(base + 0x01FBBAC0ULL);

        float r2 = radius * radius;
        int32_t written = 0;
        for (int32_t i = 0; i < inspect && written < max_out; i++) {
            if (raw[i].dist_sq > r2) continue;
            uint64_t node = raw[i].node_ptr;
            if (node < 0x10000ULL + 0x6F4ULL) continue;
            if (!is_readable(node - 0x6F4ULL, 8)) continue;
            uint64_t raw_ptr = *(const uint64_t*)(node - 0x6F4ULL);
            if (!raw_ptr) continue;
            uint64_t veh = resolve_veh(raw_ptr);
            if (veh < 0x10000ULL) continue;
            EntityC ent = { 0, 0 };
            make_handle(veh, &ent, 2);
            if ((ent.a != 0 || ent.b != 0) && !entity_list_contains(out, written, ent)) {
                out[written++] = ent;
            }
        }
        return written;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

int32_t seh_enum_peds_in_radius(
    uint64_t base,
    float x,
    float y,
    float z,
    float radius,
    EntityC* out,
    int32_t max_out
) {
    if (!base || !out || max_out <= 0 || radius <= 0.0f) return -1;
    if (seh_get_pe_timestamp(base) != EXPECTED_PE_TIMESTAMP) return -1;
    if (max_out > 64) max_out = 64;
    __try {
        if (!is_readable(base + 0x0AB72E08ULL, 8)) return -1;
        void* grid = *(void* const*)(base + 0x0AB72E08ULL);
        if (!grid || !is_readable((uint64_t)grid, 0x40)) return -1;

        RageVec4C pos = { x, y, z, 0.0f };
        SpatialResultC raw[128];
        QuerySpatialArrayFn query_fn = (QuerySpatialArrayFn)(base + 0x04F8D270ULL);
        int32_t found = query_fn(grid, &pos, radius, raw, 128, 0);
        if (found <= 0) return 0;
        if (found > 128) found = 128;

        int32_t inspect = max_out + 12;
        if (inspect > found) inspect = found;
        partial_sort_spatial(raw, found, inspect);

        EntityMakeHandleFn make_handle = (EntityMakeHandleFn)(base + 0x002A6520ULL);

        float r2 = radius * radius;
        int32_t written = 0;
        for (int32_t i = 0; i < inspect && written < max_out; i++) {
            if (raw[i].dist_sq > r2) continue;
            uint64_t node = raw[i].node_ptr;
            if (node < 0x10000ULL + 0x20ULL) continue;
            if (!is_readable(node - 0x20ULL, 8)) continue;
            uint64_t ped = (*(const uint64_t*)(node - 0x20ULL)) & ~0xFULL;
            if (ped < 0x10000ULL || !is_readable(ped + 0x30ULL, 1)) continue;
            if (*(const uint8_t*)(ped + 0x30ULL) != 3) continue;
            EntityC ent = { 0, 0 };
            make_handle(ped, &ent, 2);
            if ((ent.a != 0 || ent.b != 0) && !entity_list_contains(out, written, ent)) {
                out[written++] = ent;
            }
        }
        return written;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
