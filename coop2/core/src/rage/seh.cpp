// SEH helpers. Functions here hold no C++ objects with destructors, so __try/__except is
// allowed under /EHsc.
#include "rage/seh.h"

#include <windows.h>
#include <intrin.h>

#include <cstring>

namespace rage {
namespace {

// Touches one byte per page under SEH. (VirtualQuery was used before: on the game's huge
// image and heap regions it took ~2 ms a call in game and halved the frame rate.)
bool readable_pages(uint64_t p, size_t n) {
    if (p < 0x10000ULL || p + n < p || p + n > 0x00007FFFFFFFFFFFULL) return false;
    __try {
        for (uint64_t q = p; q < p + n; q = (q & ~0xFFFULL) + 0x1000ULL) (void)*reinterpret_cast<const volatile uint8_t*>(q);
        if (n) (void)*reinterpret_cast<const volatile uint8_t*>(p + n - 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

uint32_t seh_call_native(void* handler, NativeContext* ctx) {
    if (!handler || !ctx) return 0xC0000005u;
    __try {
        reinterpret_cast<NativeHandler>(handler)(ctx);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

bool seh_read(uint64_t addr, void* out, size_t len) {
    if (!out || len == 0 || !readable_pages(addr, len)) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_is_readable(uint64_t addr, size_t len) { return readable_pages(addr, len); }

uint64_t read_gs_qword(uint32_t offset) { return __readgsqword(offset); }

uint32_t seh_call_u64_fn1(void* fn, uint64_t a, uint64_t* out_ret) {
    if (!fn || !out_ret) return 0xC0000005u;
    *out_ret = 0;
    __try {
        *out_ret = reinterpret_cast<uint64_t (*)(uint64_t)>(fn)(a);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out_ret = 0;
        return GetExceptionCode();
    }
}

uint32_t seh_call_void_fn2(void* fn, void* a, void* b) {
    if (!fn) return 0xC0000005u;
    __try {
        reinterpret_cast<void (*)(void*, void*)>(fn)(a, b);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GetExceptionCode();
    }
}

}  // namespace rage
