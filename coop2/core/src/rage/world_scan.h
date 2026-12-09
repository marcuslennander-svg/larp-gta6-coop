#pragma once
// Finds the cars and people near a point straight from the game's spatial grids: the same
// query, offsets and handle makers the game's own GET_CLOSEST_VEHICLE / GET_CLOSEST_PED
// natives use (disassembly of GTA VI Xbox Series 1.0.2.1, PE TimeDateStamp 0x6AF783D4; the
// same route v4.2.0's seh_enum_*_in_radius took), but returning every hit instead of the
// nearest one. Only call on the game script thread, and only on that build.
#include <cstdint>

#include "rage/natives.h"

namespace rage {

struct ScanHit {
    Entity handle;       // script handle (made the way the game's natives make it)
    uint64_t ptr = 0;    // the entity in game memory (stable while it lives)
    float dist2 = 0;     // squared distance to the query point
    uint32_t flags_e8 = 0;  // dword at entity+0xE8 (population type in bits 18..21)
    uint8_t type = 0;    // byte at entity+0x30 (3 = ped)
};

// Fills `out` with up to `max_out` hits within `radius`, nearest first. Returns the count, or
// -1 when the grid or the game code isn't there (wrong build, still loading) or it faulted.
int scan_entities(uintptr_t base, bool vehicles, const Vec3& pos, float radius, ScanHit* out, int max_out);

// Reads a float from the game image (base + rva); NaN if unreadable. For read-back checks.
// Where scan time goes (since the last call).
struct ScanStats {
    double query_ms = 0, loop_ms = 0;
    uint64_t calls = 0, raw = 0;
};
ScanStats scan_stats_take();
float read_image_float(uintptr_t base, uint32_t rva);

}  // namespace rage
