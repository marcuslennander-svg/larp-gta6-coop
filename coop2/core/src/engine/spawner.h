#pragma once
// Frame-driven async ped / vehicle spawner (port of coop-mod spawner.rs, verified on
// GTA VI Xbox Series 1.0.2.1, PE TimeDateStamp 0x6AF783D4). Runs on the game script thread:
// request the model, kick VI_CREATE_*_ASYNC with the script program's task token, pin the
// task, poll it each frame until it reports done, then unpin.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "rage/natives.h"

namespace coop::engine {

enum class SpawnKind { Ped, Vehicle };

struct SpawnOutcome {
    enum class State { Pending, Ready, Failed } state = State::Pending;
    rage::Entity entity{};
    uint64_t model_key = 0;  // the model that actually spawned (may be the fallback)
    std::string error;
};

// Resolves the script program, its task-type tokens and strong handles (TLS walk).
class SpawnContext {
public:
    SpawnContext(uintptr_t base, size_t size) : base_(base), size_(size), scratch_(136 * 256) {}
    uintptr_t base() const { return base_; }
    std::optional<uint64_t> script_program();
    std::optional<uint32_t> token_for(uint64_t type_hash);
    std::optional<uint64_t> resolve_strong(uint32_t handle);

private:
    bool in_game(uint64_t p) const { return p >= base_ && p < base_ + size_; }
    std::optional<uint64_t> block_at(int slot) const;
    std::optional<uint64_t> program_via(int slot) const;

    uintptr_t base_;
    size_t size_;
    std::optional<int> tls_slot_;
    std::optional<std::pair<uint64_t, uint32_t>> ped_token_, veh_token_;
    std::vector<uint8_t> scratch_;
};

class AsyncSpawnJob {
public:
    bool busy() const { return phase_ != Phase::Idle; }
    void start(const rage::NativeTable& n, SpawnKind kind, uint64_t model_key, uint64_t fallback_key,
               rage::Vec3 pos, float heading);
    SpawnOutcome tick(SpawnContext& ctx, const rage::NativeTable& n);
    void cancel(uintptr_t base, const rage::NativeTable& n);

private:
    enum class Phase { Idle, Loading, Polling } phase_ = Phase::Idle;
    SpawnKind kind_ = SpawnKind::Ped;
    uint64_t model_ = 0, fallback_ = 0;
    bool used_fallback_ = false;
    rage::Vec3 pos_{};
    float heading_ = 0;
    uint32_t frames_ = 0;
    uint64_t holder_[4] = {};
};

}  // namespace coop::engine
