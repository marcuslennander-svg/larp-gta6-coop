#include "engine/spawner.h"

#include <algorithm>
#include <cstring>

#include "rage/seh.h"
#include "util/log.h"

namespace coop::engine {
namespace {

// Verified GTA VI Xbox Series 1.0.2.1 (TimeDateStamp 1794606036) async spawn constants,
// unchanged from spawner.rs.
constexpr uintptr_t kPinRva = 0x0381A110;
constexpr uintptr_t kUnpinRva = 0x0205D410;
constexpr uint64_t kPedTaskType = 0x50C400F33D4A0D55ull;
constexpr uint64_t kVehicleTaskType = 0xB160382E3F59FF92ull;
constexpr uint32_t kMaxWaitFrames = 300;

template <class T>
bool rd(uint64_t addr, T& out) {
    return rage::read(addr, out);
}

void unpin(uintptr_t base, uint64_t* holder) {
    rage::seh_call_void_fn2(reinterpret_cast<void*>(base + kUnpinRva), holder, nullptr);
}

SpawnOutcome failed(std::string e) {
    SpawnOutcome o;
    o.state = SpawnOutcome::State::Failed;
    o.error = std::move(e);
    return o;
}

}  // namespace

// ---------------------------------------------------------------------------------------
// SpawnContext

std::optional<uint64_t> SpawnContext::block_at(int slot) const {
    uint64_t tls_arr = rage::read_gs_qword(0x58);
    uint64_t blk = 0;
    if (rd(tls_arr + uint64_t(slot) * 8, blk) && blk) return blk;
    return std::nullopt;
}

std::optional<uint64_t> SpawnContext::program_via(int slot) const {
    auto blk = block_at(slot);
    if (!blk) return std::nullopt;
    uint64_t ctx = 0, vt = 0, f4 = 0;
    if (!rd(*blk + 0x1478, ctx) || !ctx) return std::nullopt;
    if (!rd(ctx, vt) || !in_game(vt)) return std::nullopt;
    if (!rd(vt + 0x20, f4) || !in_game(f4)) return std::nullopt;
    uint64_t prog = 0;
    if (rage::seh_call_u64_fn1(reinterpret_cast<void*>(f4), ctx, &prog) != 0 || !prog) return std::nullopt;
    uint32_t count = 0;
    uint64_t tab = 0;
    if (!rd(prog + 0x144, count) || !count) return std::nullopt;
    if (!rd(prog + 0x148, tab) || !rage::seh_is_readable(tab, 24)) return std::nullopt;
    return prog;
}

std::optional<uint64_t> SpawnContext::script_program() {
    if (tls_slot_)
        if (auto p = program_via(*tls_slot_)) return p;
    for (int k = 0; k < 128; ++k) {
        if (auto p = program_via(k)) {
            tls_slot_ = k;
            return p;
        }
    }
    return std::nullopt;
}

std::optional<uint32_t> SpawnContext::token_for(uint64_t type_hash) {
    auto prog = script_program();
    if (!prog) return std::nullopt;
    const bool cacheable = type_hash == kPedTaskType || type_hash == kVehicleTaskType;
    auto& cache = type_hash == kPedTaskType ? ped_token_ : veh_token_;
    if (cacheable && cache && cache->first == *prog) return cache->second;

    uint64_t tab = 0;
    uint32_t count = 0;
    if (!rd(*prog + 0x148, tab) || !rd(*prog + 0x144, count)) return std::nullopt;

    struct TypeRange {
        uint64_t module, x;
        uint32_t base, end;
    };
    static_assert(sizeof(TypeRange) == 24);
    for (uint32_t i = 0; i < std::min<uint32_t>(count, 64); ++i) {
        TypeRange e{};
        uint64_t recs = 0;
        if (!rd(tab + uint64_t(i) * 24, e) || !rd(e.module + 0x30, recs)) continue;
        for (uint32_t first = e.base; first < e.end;) {
            uint32_t n = std::min<uint32_t>(e.end - first, 256);
            uint64_t addr = recs + uint64_t(first - e.base) * 136;
            if (!rage::seh_read(addr, scratch_.data(), size_t(n) * 136)) break;
            for (uint32_t k = 0; k < n; ++k) {
                uint64_t h = 0;
                std::memcpy(&h, scratch_.data() + size_t(k) * 136 + 0x10, 8);
                if (h == type_hash) {
                    uint32_t tok = first + k;
                    if (cacheable) cache = std::pair{*prog, tok};
                    return tok;
                }
            }
            first += n;
        }
    }
    return std::nullopt;
}

std::optional<uint64_t> SpawnContext::resolve_strong(uint32_t handle) {
    if (!tls_slot_ && !script_program()) return std::nullopt;
    if (!tls_slot_) return std::nullopt;
    auto blk = block_at(*tls_slot_);
    if (!blk) return std::nullopt;
    uint64_t ctx_ptr = 0, slots = 0;
    uint32_t stride = 0;
    if (!rd(*blk + 0x1470, ctx_ptr) || !ctx_ptr) return std::nullopt;
    if (!rd(ctx_ptr + 0x1610, slots) || !rd(ctx_ptr + 0x161C, stride)) return std::nullopt;
    uint64_t idx = (handle >> 4) & 0x00FFFFFF;
    uint64_t val = 0;
    if (!rd(slots + idx * stride, val)) return std::nullopt;
    uint64_t ptr = val & 0x00FFFFFFFFFFFFFFull;
    if (!ptr) return std::nullopt;
    return ptr;
}

// ---------------------------------------------------------------------------------------
// AsyncSpawnJob

void AsyncSpawnJob::start(const rage::NativeTable& n, SpawnKind kind, uint64_t model_key, uint64_t fallback_key,
                          rage::Vec3 pos, float heading) {
    kind_ = kind;
    model_ = model_key ? model_key : fallback_key;
    fallback_ = fallback_key;
    used_fallback_ = model_ == fallback_key;
    pos_ = pos;
    heading_ = heading;
    frames_ = 0;
    n.request_model(model_);
    phase_ = Phase::Loading;
}

void AsyncSpawnJob::cancel(uintptr_t base, const rage::NativeTable& n) {
    if (phase_ == Phase::Polling) unpin(base, holder_);
    if (phase_ != Phase::Idle) n.set_model_as_no_longer_needed(model_);
    phase_ = Phase::Idle;
}

SpawnOutcome AsyncSpawnJob::tick(SpawnContext& ctx, const rage::NativeTable& n) {
    SpawnOutcome pending;
    if (phase_ == Phase::Idle) return pending;

    if (phase_ == Phase::Loading) {
        if (n.has_model_loaded(model_)) {
            // Kick the async create with the script program's task token.
            const bool ped = kind_ == SpawnKind::Ped;
            auto token = ctx.token_for(ped ? kPedTaskType : kVehicleTaskType);
            if (!token) {
                n.set_model_as_no_longer_needed(model_);
                phase_ = Phase::Idle;
                return failed(ped ? "could not resolve ped task token in current script program"
                                  : "could not resolve vehicle task token in current script program");
            }
            auto pc = pos_.cells();
            uint64_t h_cell = 0;
            std::memcpy(&h_cell, &heading_, 4);
            uint64_t cells[14];
            if (ped) {
                const uint64_t c[14] = {model_, pc[0], pc[1], h_cell, 1, 0, 1, 0, 0,
                                        uint64_t(uint32_t(-15793149)), 1, 0, 0, uint64_t(*token)};
                std::memcpy(cells, c, sizeof c);
            } else {
                const uint64_t c[14] = {model_, 0, 0, 0xFFFFFFFF00000000ull, pc[0], pc[1], h_cell, 0x10100, 0, 0,
                                        0xBF80000000000000ull, 0, 0, uint64_t(*token)};
                std::memcpy(cells, c, sizeof c);
            }
            auto r = n.call(ped ? rage::id::VI_CREATE_PED_ASYNC : rage::id::VI_CREATE_VEHICLE_ASYNC, cells, 14);
            if (!r) {
                n.set_model_as_no_longer_needed(model_);
                phase_ = Phase::Idle;
                return failed(ped ? "VI_CREATE_PED_ASYNC call faulted" : "VI_CREATE_VEHICLE_ASYNC call faulted");
            }
            uint64_t task = (*r)[0];
            if (!task || !rage::seh_is_readable(task, 0x40)) {
                n.set_model_as_no_longer_needed(model_);
                phase_ = Phase::Idle;
                return failed(log::format("async create returned invalid task pointer 0x%llX",
                                          static_cast<unsigned long long>(task)));
            }
            std::memset(holder_, 0, sizeof holder_);
            uint32_t exc = rage::seh_call_void_fn2(reinterpret_cast<void*>(ctx.base() + kPinRva), holder_,
                                                   reinterpret_cast<void*>(task));
            if (exc || uint32_t(holder_[0]) == 0) {
                n.set_model_as_no_longer_needed(model_);
                phase_ = Phase::Idle;
                return failed(log::format("failed to pin async task (exc=0x%X)", exc));
            }
            phase_ = Phase::Polling;
            frames_ = 0;
            return pending;
        }
        if (frames_ >= kMaxWaitFrames) {
            n.set_model_as_no_longer_needed(model_);
            if (!used_fallback_ && fallback_ && fallback_ != model_) {
                model_ = fallback_;
                used_fallback_ = true;
                frames_ = 0;
                n.request_model(model_);
                return pending;
            }
            phase_ = Phase::Idle;
            return failed(log::format("model 0x%016llX timed out streaming after %u frames",
                                      static_cast<unsigned long long>(model_), frames_));
        }
        if (frames_ % 30 == 0) n.request_model(model_);
        ++frames_;
        return pending;
    }

    // Polling the pinned task.
    if (auto at = ctx.resolve_strong(uint32_t(holder_[0]))) {
        uint64_t q[8] = {};
        if (rage::seh_read(*at, q, sizeof q) && ((q[2] >> 16) & 0xFF) == 5) {
            unpin(ctx.base(), holder_);
            n.set_model_as_no_longer_needed(model_);
            phase_ = Phase::Idle;
            if (q[4])
                return failed(log::format("game refused async spawn for model 0x%016llX (error obj 0x%llX)",
                                          static_cast<unsigned long long>(model_),
                                          static_cast<unsigned long long>(q[4])));
            rage::Entity ent{q[5], q[6]};
            if (!ent.valid()) return failed("async spawn returned invalid Entity");
            n.set_entity_visible(ent, true);  // async-created entities start invisible
            SpawnOutcome o;
            o.state = SpawnOutcome::State::Ready;
            o.entity = ent;
            o.model_key = model_;
            return o;
        }
    }
    if (frames_ >= kMaxWaitFrames) {
        unpin(ctx.base(), holder_);
        n.set_model_as_no_longer_needed(model_);
        phase_ = Phase::Idle;
        return failed(log::format("async spawn task timed out after %u frames (model 0x%016llX)", frames_,
                                  static_cast<unsigned long long>(model_)));
    }
    ++frames_;
    return pending;
}

}  // namespace coop::engine
