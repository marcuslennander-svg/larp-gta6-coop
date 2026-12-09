// SEH-guarded like seh.cpp: no C++ objects with destructors inside the __try functions.
#include "rage/world_scan.h"

#include <windows.h>

#include <cmath>
#include <cstring>

#include "rage/seh.h"

namespace rage {
namespace {

// RVAs on 1.0.2.1 (see world_scan.h).
constexpr uint64_t kVehicleGridRva = 0x0A9EC940;  // GET_CLOSEST_VEHICLE: mov rcx, [rip+..]
constexpr uint64_t kPedGridRva = 0x0AB72E08;      // GET_CLOSEST_PED
constexpr uint64_t kQueryRva = 0x04F8D270;        // (grid, &pos, radius, out, max, flag) -> count
constexpr uint64_t kVehResolveRva = 0x05310CD0;   // raw node owner -> vehicle
constexpr uint64_t kVehHandleRva = 0x01FBBAC0;    // (vehicle, &handle, 2)
constexpr uint64_t kPedHandleRva = 0x002A6520;    // (ped, &handle, 2)
constexpr uint64_t kVehNodeBack = 0x6F4;          // [node - 0x6F4] = raw owner
constexpr uint64_t kPedNodeBack = 0x20;           // [node - 0x20] & ~0xF = ped
constexpr int kRawMax = 1024;                     // what the game's natives ask for

struct alignas(16) Vec4 {
    float x, y, z, w;
};
struct RawHit {
    uint64_t node;
    float dist2;
    uint32_t pad;
};
static_assert(sizeof(RawHit) == 16);

using QueryFn = int32_t (*)(void* grid, const Vec4* pos, float radius, RawHit* out, int32_t max_n, uint8_t flag);
using ResolveFn = uint64_t (*)(uint64_t raw);
using HandleFn = void (*)(uint64_t ent, Entity* out, int32_t mode);

RawHit g_raw[kRawMax];  // game thread only

int scan_guarded(uintptr_t base, bool vehicles, float x, float y, float z, float radius, ScanHit* out, int max_out) {
    __try {
        uint64_t grid = 0;
        if (!seh_read(base + (vehicles ? kVehicleGridRva : kPedGridRva), &grid, 8) || !seh_is_readable(grid, 0x40))
            return -1;
        Vec4 pos{x, y, z, 0.0f};
        int32_t found = reinterpret_cast<QueryFn>(base + kQueryRva)(reinterpret_cast<void*>(grid), &pos, radius,
                                                                     g_raw, kRawMax, 0);
        if (found <= 0) return 0;
        if (found > kRawMax) found = kRawMax;
        const float r2 = radius * radius;
        int written = 0;
        // Nearest first: pick the smallest remaining each round (max_out is small).
        while (written < max_out) {
            int best = -1;
            for (int i = 0; i < found; ++i)
                if (g_raw[i].node && g_raw[i].dist2 <= r2 && (best < 0 || g_raw[i].dist2 < g_raw[best].dist2)) best = i;
            if (best < 0) break;
            const RawHit hit = g_raw[best];
            g_raw[best].node = 0;
            uint64_t ent = 0;
            if (vehicles) {
                uint64_t raw = 0;
                if (hit.node < 0x10000 + kVehNodeBack || !seh_read(hit.node - kVehNodeBack, &raw, 8) || !raw) continue;
                ent = reinterpret_cast<ResolveFn>(base + kVehResolveRva)(raw);
            } else {
                if (hit.node < 0x10000 + kPedNodeBack || !seh_read(hit.node - kPedNodeBack, &ent, 8)) continue;
                ent &= ~0xFull;
            }
            if (ent < 0x10000 || !seh_is_readable(ent, 0xF0)) continue;
            uint8_t type = 0;
            uint32_t flags = 0;
            seh_read(ent + 0x30, &type, 1);
            seh_read(ent + 0xE8, &flags, 4);
            if (!vehicles && type != 3) continue;  // what GET_CLOSEST_PED checks too
            Entity h{};
            reinterpret_cast<HandleFn>(base + (vehicles ? kVehHandleRva : kPedHandleRva))(ent, &h, 2);
            if (!h.valid()) continue;
            bool dup = false;
            for (int k = 0; k < written; ++k) dup = dup || out[k].ptr == ent;
            if (dup) continue;
            out[written].handle = h;
            out[written].ptr = ent;
            out[written].dist2 = hit.dist2;
            out[written].flags_e8 = flags;
            out[written].type = type;
            ++written;
        }
        return written;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

}  // namespace

int scan_entities(uintptr_t base, bool vehicles, const Vec3& pos, float radius, ScanHit* out, int max_out) {
    if (!base || !out || max_out <= 0 || !(radius > 0.0f)) return -1;
    return scan_guarded(base, vehicles, pos.x, pos.y, pos.z, radius, out, max_out);
}

float read_image_float(uintptr_t base, uint32_t rva) {
    float f = NAN;
    if (!seh_read(base + rva, &f, 4)) return NAN;
    return f;
}

}  // namespace rage
