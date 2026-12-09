#pragma once
// Everything that touches game code or game memory goes through these SEH-guarded calls,
// so a bad pointer or a native that faults returns an error instead of crashing the game.
#include <cstddef>
#include <cstdint>

namespace rage {

// The game's native call frame (same layout the Rust mod used and verified).
struct NativeContext {
    uint64_t* args;
    uint64_t* ret;
    int32_t argc;
    int32_t retc;
};

using NativeHandler = void (*)(NativeContext*);

// Returns 0 on success, otherwise the exception code.
uint32_t seh_call_native(void* handler, NativeContext* ctx);
// Copies `len` bytes from game memory; false if the memory isn't readable.
bool seh_read(uint64_t addr, void* out, size_t len);
bool seh_is_readable(uint64_t addr, size_t len);
uint64_t read_gs_qword(uint32_t offset);
uint32_t seh_call_u64_fn1(void* fn, uint64_t a, uint64_t* out_ret);
uint32_t seh_call_void_fn2(void* fn, void* a, void* b);

template <class T>
bool read(uint64_t addr, T& out) {
    return seh_read(addr, &out, sizeof(T));
}

}  // namespace rage
