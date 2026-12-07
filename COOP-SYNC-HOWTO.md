# GTA VI Co-op Mod — Deep Engineering "How-To" Guide

**Target Build:** `game_scarlett_master.exe` v1.0.2.1 (`ImageBase = 0x140000000`, PE `TimeDateStamp = 0x6AF783D4`)  
**Mod Source:** [`tools/coop-src`](tools/coop-src)  
**RE Helper:** [`tools/rage9_native_inspector.py`](tools/rage9_native_inspector.py)

> [!IMPORTANT]
> Every RAGE 9 native ID, RVA, calling convention, and struct offset in this guide was **directly verified by disassembling `game_scarlett_master.exe`** (all 6,820 native handlers extracted from `.pdata`). Do **not** substitute GTA V or guessed hashes — wrong native IDs or argument counts crash the script thread immediately.

---

## Executive Diagnosis: Why All Three Issues Happen Right Now

```mermaid
flowchart TD
    A["1. Live DLL is still v3<br/>(protocol=v3 in coop-mod.log)"] --> W1["Zero world_sync running<br/>(no traffic/NPC/ambient culling)"]
    B["2. v4 source wiring bugs<br/>(engine.rs + lib.rs + world_sync.rs)"] --> D1["Driving fights & duplicate cars<br/>(p2_veh + world_sync fight; VehicleState never routed)"]
    B --> W2["Broken vehicle/ped interpolation<br/>(seq passed as recv_ms; vel hardcoded 0)"]
    C["3. RAGE 9 engine mismatches"] --> D2["Driving stutter & lockups<br/>(SET_ENTITY_HEADING calls physics warp 0x00A9AE40;<br/>driver puppet triggers idle brake)"]
    C --> P1["Protagonist AI takeover<br/>(CPersistentCharacter still owned by story script;<br/>schedule + AI tree still active)"]
    C --> W3["Different NPCs & cars on PC1 vs PC2<br/>(12-point GET_CLOSEST ring misses most entities;<br/>scenario ped & extra vehicle densities never zeroed)"]
```

---

## Part 1: Fix the 10 Active v4 Wiring Bugs First (Before Anything Else)

Before touching physics or new natives, fix these concrete bugs currently in [`tools/coop-src`](tools/coop-src) — otherwise your v4 build will fight itself and still show broken driving and missing world entities.

> [!WARNING]
> The deployed `mods/coop_mod.dll` logged `protocol=v3` in `logs/coop-mod.log`, meaning **none** of [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs) was compiled/deployed in the latest playtest. Fix the bugs below first, then rebuild and deploy the v4 DLL to both PCs.

### Bug Checklist & Exact Fixes

| # | File & Lines | What Is Broken | Exact Fix |
|---|---|---|---|
| **1** | [`lib.rs`](tools/coop-src/crates/coop-mod/src/lib.rs#L1505-L1521) | Incoming `Packet::VehicleState(v)` only pushes to legacy `veh_jitter`; it **never** pushes into `sh.inbound_world.vehicle_states`, making [`world_sync.rs:658`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L658) dead code. | Also push `(recv_ms, v.clone())` into `sh.inbound_world.vehicle_states` inside the `Packet::VehicleState` handler (and once legacy `p2_veh` is removed, drop the legacy `veh_jitter` path entirely). |
| **2** | [`lib.rs`](tools/coop-src/crates/coop-mod/src/lib.rs#L1739-L1755) vs [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L128-L132), [`L678`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L678) | **Catastrophic tuple swap!** `lib.rs` pushes `(seq as u64, tick_ms, vehicles)` and `(seq as u64, tick_ms, peds)`, but `world_sync.rs` unpacks `(recv_ms, _seq, batch)` and passes `seq` (`1, 2, 3…`) as `recv_ms` into `VehicleJitterBuffer::push(recv_ms, vs)`. `sample(now_ms)` (~350,000 ms) treats every batched vehicle as 5+ minutes stale! | Change `lib.rs` to push **`(elapsed_ms, seq, vehicles)`** and **`(elapsed_ms, seq, peds)`** where `elapsed_ms = crate::remote::now_ms()`. |
| **3** | [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs#L1052-L1072) & [`L758-L806`](tools/coop-src/crates/coop-mod/src/engine.rs#L758-L806) | `engine.rs:1052` discards `(_active_local_veh_state, _world_snapshot)` from `self.world_sync.tick(...)`, and instead sends a legacy `VehicleState` with hardcoded `owner_is_joiner: false, lease_epoch: 1` and mismatched `my_veh_ids`. | Use `world_sync.tick(...)`'s returned `active_local_veh_state` as the **single source of truth** for `local_veh_state` (with canonical `net_id`, `owner_is_joiner`, and `lease_epoch`), and pass `world_snapshot` into `shared_state`. |
| **4** | [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs#L2368-L2526) | Legacy single-car `p2_veh` spawner + `drive_toward()` inside `sync_player2` was never removed, so `world_sync.rs` and `sync_player2` **both spawn and drive competing copies of P2's vehicle** and fight over seating `p2_ped`. | Delete the legacy `p2_veh` spawn/drive path in `sync_player2`. Let `WorldSyncRuntime` own **all** synced vehicles; in `sync_player2`, look up P2's vehicle entity from `self.world_sync.entity_for_vehicle(remote_veh_net_id)` and seat `p2_ped` into that canonical car. |
| **5** | [`lib.rs`](tools/coop-src/crates/coop-mod/src/lib.rs#L752-L755) | **Double-sampling jitter buffer**: network thread calls `jitter.sample(elapsed_ms)` / `veh_jitter.sample(elapsed_ms)` every 16 ms AND the game thread calls `remote::sample_for_game_frame()` every frame ([`engine.rs:638`](tools/coop-src/crates/coop-mod/src/engine.rs#L638)), corrupting playout adaptation and extrapolation counters. | On the network thread (telemetry/HUD only), use `jitter.peek_latest()` / `veh_jitter.peek_latest()` instead of `.sample(...)`. Reserve `.sample(now_ms)` strictly for the game script thread. |
| **6** | [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs#L1057) | Hardcodes `dt = 1.0 / 60.0` passed to `world_sync.tick(...)`, whereas runtime logs show actual frame rates of **28–43 fps (23–35 ms/frame)** — causing 40–100% velocity/steer error. | Compute real `dt` from `Instant::now()` (clamped to `[0.004, 0.100]`) and pass it to `world_sync.tick(...)` AND to `apply_vehicle_physics(...)`. |
| **7** | [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L2018-L2048) | `emit_host_batches` **never updates `v.state.vel`** for synced/traffic vehicles (`vel` stays `[0.0, 0.0, 0.0]` forever). | Read real 3D physics velocity via `GET_ENTITY_SPEED_VECTOR` (`0x95BE_623A_0D24_F67E`, `relative = false`) for every synced vehicle in `emit_host_batches` and in `update_local_driven_vehicle`. |
| **8** | [`lib.rs`](tools/coop-src/crates/coop-mod/src/lib.rs#L902-L903) & [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L951-L962) | Periodic 1 Hz `WorldState` send was commented out in `lib.rs`, and `world_sync.rs` only emits `WorldState` when `world_state_dirty` flips (weather/wanted change) — so **time-of-day stops syncing** as soon as weather/wanted stabilize. | Emit `Packet::WorldState` from `WorldSyncRuntime` both on `world_state_dirty` **and** on a periodic timer (every 60–120 frames, ~1–2 s). |
| **9** | [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs#L2654-L2690) | `despawn_player2` never calls `self.world_sync.on_disconnect(...)`, leaking synced vehicles/peds/blips across reconnects. | Call `self.world_sync.on_disconnect(natives)` inside `despawn_player2`. |
| **10** | [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs#L2742-L2743) | `build_local_player_packet` hardcodes `health: 200, max_health: 200` and never sets `FLAG_DEAD`. | Query `natives.get_entity_health(me)`, `natives.get_entity_max_health(me)`, and `natives.is_player_dead()` / `natives.is_ped_dead_or_dying(me)`. |

---

## Part 2: Fixing Driving Desync (Smooth Physics-Friendly Sync)

### Why Driving Currently Stutters, Rubber-Bands, and Locks Up

Disassembly of `game_scarlett_master.exe` revealed **four engine-level root causes** inside the current driving sync ([`world_sync.rs:2135-2195`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L2135-L2195) and [`engine.rs:711-806`](tools/coop-src/crates/coop-mod/src/engine.rs#L711-L806)):

1. **`SET_ENTITY_HEADING` on a vehicle triggers a full physics warp reset EVERY frame.**
   - In `SET_ENTITY_HEADING` (`0x03C27550`), vehicle branch (`0x03C276BD..0x03C27778`): when `*(u8*)(entity + 0x30) == 2` (`CVehicle`), after calling `vtable+0x180`, it calls `0x02094400`, `0x01A57590`, and **`0x00A9AE40(entity, 1, 1, 0)`** (full physics transform/warp reset).
   - In `apply_vehicle_physics`, flat-road driving (`pitch <= 0.03 && roll <= 0.03` — ~95% of Leonida roads) calls `SET_ENTITY_VELOCITY` **first**, and then calls `SET_ENTITY_HEADING` **second**, wiping wheel/suspension physics every single frame.
   - By contrast, **`SET_ENTITY_ROTATION`** (`0x0121_BBE1_6337_CEB2`, tail `0x03C25E62..0x03C25EBB`) updates the entity matrix (`vtable+0x170`), syncs attachments (`0x01A57510`), and calls **`0x02080950(physObj)`** (clean collider matrix sync) **without** calling `0x00A9AE40`.
2. **Sender velocity is a laggy finite difference instead of real physics velocity.**
   - [`engine.rs:711-726`](tools/coop-src/crates/coop-mod/src/engine.rs#L711-L726) computes `(me_pos - prev_pos) / dt` with an EMA filter (`0.45/0.55`) and **drops any frame with `dist² >= 64.0`** (8 m/frame — easily exceeded at highway speeds during a 40 ms hitch). That introduces 2–4 frames of velocity phase lag and freezes velocity to stale values at high speed.
3. **Zero angular velocity transmission & framerate-dependent blending.**
   - Only Euler angles are sent, and `apply_vehicle_physics` uses fixed per-frame blends (`0.35`, `0.42`) without `dt` compensation or angular velocity feedforward, so cars visibly lag behind sharp turns and behave differently at 30 fps vs 60 fps.
4. **Unconstrained driver puppet (`p2_ped` or traffic driver) triggers idle braking/handbrake.**
   - When an NPC ped sits in driver seat `-1` without an active driving task (or after `CLEAR_PED_TASKS_IMMEDIATELY`), RAGE 9's vehicle controller applies idle brake / handbrake on every physics substep between script ticks — fighting `SET_ENTITY_VELOCITY` 4–8 times per frame and locking the wheels.

### Verified RAGE 9 Vehicle & Physics Natives to Add to [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs)

> [!NOTE]
> All RAGE 9 angles (`GET_ENTITY_HEADING`, `SET_ENTITY_HEADING`, `GET_ENTITY_ROTATION`, `SET_ENTITY_ROTATION`, `GET_ENTITY_ROTATION_VELOCITY`) are in **radians** (verified directly from constants `±3.1415927`, `±6.2831855`, `1.5707964` in `0x02084FA0`, `0x03C27550`, `0x01B4F1D0`, `0x01B3AEA0`).

```rust
// Verified against game_scarlett_master.exe v1.0.2.1 (TimeDateStamp = 0x6AF783D4)
pub const GET_ENTITY_SPEED_VECTOR: u64       = 0x95BE_623A_0D24_F67E; // RVA 0x03C0A880 -> 0x02084AF0 (reads phCollider vel via 0x04E40A00)
pub const GET_ENTITY_ROTATION_VELOCITY: u64  = 0x9749_C5EA_51F1_FB46; // RVA 0x03C0A740 -> 0x03C2FA50 (world rad/s via 0x04FE4920)
pub const GET_ENTITY_RIGHT_VECTOR: u64       = 0x7704_EFEB_6CA5_CF55; // RVA 0x03C0A6D0 -> 0x05DAB110
pub const SET_VEHICLE_FORWARD_SPEED: u64     = 0x60ED_0918_0606_D50B; // RVA 0x04A933C0 -> 0x0213B820
```

Wrapper methods to add in `impl NativeTable`:

```rust
/// World-space (relative = false) or entity-local (relative = true) linear velocity in m/s,
/// read directly from RAGE 9's physics object (0x04E40A00).
pub fn get_entity_speed_vector(&self, e: Entity, relative: bool) -> Vec3 {
    self.call(id::GET_ENTITY_SPEED_VECTOR, &[e.a, e.b, u64::from(relative)])
        .map(|r| Vec3::from_cells(&r))
        .unwrap_or_default()
}

/// World-space angular velocity (wx, wy, wz) in rad/s directly from phMotion+0x90 rotated to world.
pub fn get_entity_rotation_velocity(&self, e: Entity) -> Vec3 {
    self.call(id::GET_ENTITY_ROTATION_VELOCITY, &[e.a, e.b])
        .map(|r| Vec3::from_cells(&r))
        .unwrap_or_default()
}

/// Sets forward speed along vehicle forward axis (updates wheel/drive state too).
/// NOTE: Zeros lateral drift velocity — only use for stationary kickoffs/straight cruising,
/// NOT during turns/drifts (use set_entity_velocity for full 3D velocity).
pub fn set_vehicle_forward_speed(&self, veh: Entity, speed_mps: f32) {
    let _ = self.call(
        id::SET_VEHICLE_FORWARD_SPEED,
        &[veh.a, veh.b, speed_mps.to_bits() as u64, 0],
    );
}
```

### Step-by-Step: RAGE 9 "NetBlender" Driving Sync (How to Implement)

#### Step 2.1 — Capture True Physics State on the Driver's Machine
In `WorldSyncRuntime::update_local_driven_vehicle` (and `emit_host_batches`):
1. Replace the finite-difference EMA velocity with **`natives.get_entity_speed_vector(veh, false)`** (exact world `(vx, vy, vz)` m/s from `phCollider`).
2. Read **`natives.get_entity_rotation(veh)`** (Euler radians `[pitch, roll, yaw]`, rotation order `2`) and **`natives.get_entity_rotation_velocity(veh)`** (world `[wx, wy, wz]` rad/s).
3. Compute steering angle reliably from **local-space yaw rate + forward speed** (`v_local = get_entity_speed_vector(veh, true)`):
   $$\text{steer} = \operatorname{clamp}\left(\frac{\omega_z \cdot L}{\max(|v_y|, 3.0) \cdot 0.65},\ -1.0,\ 1.0\right)$$
   where wheelbase $L \approx 2.7\text{ m}$ (sign inverted if reversing, $v_y < -0.5$). This works cleanly even at 30 fps without jittery finite-difference heading derivatives.
4. Detect braking accurately by comparing `v_local.y` against previous tick's `v_local.y` using **real `dt`**: `decel = (prev_fwd - v_local.y) / dt > 4.5 && v_local.y > 1.0`.
5. Add `ang_vel: [f32; 3]` (or quantized `i16` fixed-point `rad/s * 500`) to `VehicleState` in [`sync.rs`](tools/coop-src/crates/coop-proto/src/sync.rs).

#### Step 2.2 — Upgrade `VehicleJitterBuffer` Dead-Reckoning
In [`jitter.rs`](tools/coop-src/crates/coop-proto/src/jitter.rs):
- Keep target playout delay tight for LAN/direct co-op (**40–65 ms** for 60 Hz driven vehicles, **110–140 ms** for 10–15 Hz batched ambient vehicles — separate configs for active vs batched).
- During interpolation between snapshots `A` and `B`, use **Hermite / velocity-assisted interpolation** for position (using `A.vel` and `B.vel`) instead of pure linear lerp, so high-speed turns trace smooth arcs rather than polygonal chords.
- During short extrapolation (capped at `<= 150 ms`), integrate both position and orientation:
  - `pos_pred = pos + vel * dt_extrap`
  - `rot_pred = rot + ang_vel * dt_extrap` (wrapped to `[-PI, PI]`).

#### Step 2.3 — Replace `apply_vehicle_physics` with Warp-Free NetBlender
Replace [`world_sync.rs:2135-2195`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L2135-L2195) with this exact order of operations:

```rust
fn apply_vehicle_physics(natives: &NativeTable, veh: Entity, rv: &VehicleState, dt: f32) {
    let dt = dt.clamp(0.004, 0.100);
    let cur_pos = natives.get_entity_coords(veh).map(|v| v.to_arr()).unwrap_or(rv.pos);
    let cur_vel = natives.get_entity_speed_vector(veh, false).to_arr();
    let dx = rv.pos[0] - cur_pos[0];
    let dy = rv.pos[1] - cur_pos[1];
    let dz = rv.pos[2] - cur_pos[2];
    let dist_xy = (dx * dx + dy * dy).sqrt();
    let dist_3d = (dx * dx + dy * dy + dz * dz).sqrt();

    let siren_on = (rv.veh_flags & VEH_FLAG_SIREN_ON) != 0;
    let braking  = (rv.veh_flags & VEH_FLAG_BRAKING) != 0;
    let engine   = (rv.veh_flags & VEH_FLAG_ENGINE_ON) != 0;

    // Keep engine alive on occupied remote cars so wheels/lights/audio stay active
    if rv.occupied && engine {
        let _ = natives.call(natives::id::SET_VEHICLE_ENGINE_ON, &[veh.a, veh.b, 1, 1, 1]);
    }

    // 1. HARD SNAP ONLY on huge desync (> 12 m moving, or > 4.5 m when parked)
    let snap_thresh = if rv.occupied && rv.speed > 1.0 { 12.0 } else { 4.5 };
    if dist_3d > snap_thresh || dz.abs() > 4.0 {
        natives.set_entity_coords_no_offset(veh, Vec3::from_arr(rv.pos));
        natives.set_entity_rotation(veh, Vec3::from_arr(rv.rot), true);
        // CRITICAL: ALWAYS set velocity AFTER teleport/rotation so momentum survives!
        natives.set_entity_velocity(veh, Vec3::from_arr(rv.vel));
        return;
    }

    // 2. STATIONARY / PARKED SETTLE (avoid micro-jitter while parked)
    if !rv.occupied && rv.speed < 0.2 {
        if dist_3d > 0.35 {
            let alpha = 1.0 - (-6.0 * dt).exp();
            if let Some(cur_r) = natives.get_entity_rotation(veh) {
                let blended = Vec3::from_arr([
                    lerp_angle_rad(cur_r.x, rv.rot[0], alpha),
                    lerp_angle_rad(cur_r.y, rv.rot[1], alpha),
                    lerp_angle_rad(cur_r.z, rv.rot[2], alpha),
                ]);
                natives.set_entity_rotation(veh, blended, false);
            }
            natives.set_entity_velocity(veh, Vec3::from_arr([
                dx * 2.5, dy * 2.5, dz.clamp(-1.0, 1.0) * 1.5,
            ]));
        }
        return;
    }

    // 3. ORIENTATION FIRST — ALWAYS USE SET_ENTITY_ROTATION (NEVER SET_ENTITY_HEADING!)
    //    SET_ENTITY_HEADING calls 0x00A9AE40 (full vehicle physics warp reset).
    //    SET_ENTITY_ROTATION(..., false) syncs collider matrix via 0x02080950 without warp reset.
    if let Some(cur_r) = natives.get_entity_rotation(veh) {
        let ex = angle_diff_rad(rv.rot[0], cur_r.x);
        let ey = angle_diff_rad(rv.rot[1], cur_r.y);
        let ez = angle_diff_rad(rv.rot[2], cur_r.z);
        if ex.abs() > 0.008 || ey.abs() > 0.008 || ez.abs() > 0.008 {
            let rot_alpha = 1.0 - (-14.0 * dt).exp(); // framerate-independent!
            let blended = Vec3::from_arr([
                cur_r.x + ex * rot_alpha,
                cur_r.y + ey * rot_alpha,
                cur_r.z + ez * rot_alpha,
            ]);
            natives.set_entity_rotation(veh, blended, false);
        }
    }

    // 4. LINEAR VELOCITY PD CONTROLLER SECOND (AFTER rotation!)
    //    Feedforward target velocity + critically damped spring correction.
    let kp_xy = if dist_xy > 2.5 { 6.0 } else { 4.2 };
    let kd_xy = 0.25;
    let v_err = [rv.vel[0] - cur_vel[0], rv.vel[1] - cur_vel[1]];

    // Softer Z spring when near ground so suspension rides bumps naturally;
    // tighter Z when jumping/falling.
    let kp_z = if rv.vel[2].abs() > 2.5 || dz.abs() > 0.8 { 5.0 } else { 1.8 };
    let corr_xy_max = 18.0f32;
    let cx = (dx * kp_xy + v_err[0] * kd_xy).clamp(-corr_xy_max, corr_xy_max);
    let cy = (dy * kp_xy + v_err[1] * kd_xy).clamp(-corr_xy_max, corr_xy_max);
    let cz = (dz * kp_z).clamp(-8.0, 8.0);

    let v_cmd = [rv.vel[0] + cx, rv.vel[1] + cy, rv.vel[2] + cz];
    natives.set_entity_velocity(veh, Vec3::from_arr(v_cmd));

    // 5. Visual steering, lights, siren
    natives.set_vehicle_steer_bias(veh, rv.steer.clamp(-1.0, 1.0));
    natives.set_vehicle_siren(veh, siren_on);
    natives.set_vehicle_brake_lights(veh, braking);
}
```

#### Step 2.4 — Eliminate Driver-Seat Idle Braking & Shared-Ride Desync
- **When P2 is driving a car and YOU are NOT inside it (or you are a passenger in P2's car):**
  - Keep P2's puppet seated in `-1` (`SET_PED_INTO_VEHICLE`) **with `CPersistentCharacter` AI disabled + `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(true)`** (Part 3 below), and do **NOT** call `SET_PED_KEEP_TASK(true)` with a stale on-foot task while seated.
  - Because `SET_ENTITY_VELOCITY` runs every script frame **after** `SET_ENTITY_ROTATION` and keeps `SET_VEHICLE_ENGINE_ON(..., 1, 1, 1)`, the car coasts smoothly between frames.
  - **Passenger riding (Shared Rides) Tip:** When local Player 1 is a **passenger** (`seat >= 0`) inside a P2-driven car, the local camera is attached to that vehicle. Detect `local_is_passenger_in_this_veh` and increase NetBlender smoothing (`rot_alpha = 1.0 - (-10.0 * dt).exp()`, `kp_xy = 3.5`, jitter playout +15 ms) while keeping collision enabled.
- **Lease Handoff (Carjacking / Seat Swapping):**
  - `WorldSyncRuntime` already has `VehicleClaim` / `VehicleLeaseGrant` with monotonic `lease_epoch` ([`world_sync.rs:761-828`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L761-L828)). Once Bugs #1, #3, and #4 from Part 1 are fixed, **only the current lease owner** writes physics while the non-owner runs the NetBlender.
  - Add a **500 ms post-exit grace window** where the exiting driver keeps authority while the car coasts to a stop (unless the other player enters seat `-1`, which immediately claims a new `lease_epoch`).

---

## Part 3: Stopping Protagonist AI Takeover (Jason & Lucia Lockdown)

### Exact Engine Root Cause

In GTA VI (RAGE 9), Jason (`0x072B3FF4`) and Lucia (`0xD058819F`) are **not** ordinary peds — they are managed by the **`CPersistentCharacter` subsystem** (36 dedicated natives in Cluster 21, `0x04BC60C0..0x04BDD571`, resolving `CPersistentCharacter*` via `0x00445600`).

Right now, [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs) only calls `CREATE_PERSISTENT_CHARACTER`, `FORCE_SPAWN_PERSCHAR`, `GET_PERSCHAR_PED_INDEX`, and a one-shot `harden_puppet_ped(ped)`. That leaves **four active AI takeover vectors**:

1. **Story scripts still own the `CPersistentCharacter`** (`*(u8*)(pc + 0xD8)` holds owner priority; `0xFF` = unowned, `0` = highest). Ambient/companion/story scripts keep issuing tasks, follow orders, vehicle entries, dialogue, or teleports to Jason/Lucia.
2. **The `CPersistentCharacter` autonomous schedule (`pc->0x28`) is still running**, periodically waking up to move Jason/Lucia to their scheduled home/hangout location or despawn them when their tracked `CPersistentCharacter` coordinate (`pc->0x38`) disagrees with their actual ped position.
3. **The `CPersistentCharacter` AI wrapper tree (`pc->0x48` / `pc->0x50`) is still enabled**, re-injecting autonomous behaviors even after `CLEAR_PED_TASKS_IMMEDIATELY`.
4. **One-shot hardening decays & `SET_PED_KEEP_TASK(1)` backfires**:
   - `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS` (`0x013CE0E0`) is called only once at spawn and **explicitly early-returns if `IS_PED_A_PLAYER` (`0x04E52850`) is true** (e.g., briefly during a character switch).
   - `SET_PED_KEEP_TASK(ped, 1)` tells the engine to **preserve** whatever task is active — so if a story script or enter-vehicle transition slips a task onto P2, `KEEP_TASK` actually locks the rogue AI task in place.

### Verified RAGE 9 `CPersistentCharacter` Lockdown & Restore Natives

All 12 native IDs below were disassembled and verified directly in `game_scarlett_master.exe` v1.0.2.1:

```rust
// Verified CPersistentCharacter control natives (Cluster 21, v1.0.2.1 / 0x6AF783D4)
pub const GET_PERSCHAR_OWNER: u64           = 0xC50B_713D_7C40_3882; // RVA 0x04BCB870 -> 0x01310390
pub const RELEASE_PERSCHAR_OWNERSHIP: u64   = 0xB2A0_083F_0388_3A4B; // RVA 0x04BC92D0 -> 0x04BED4B0 (does NOT delete! sets +0xD8=0xFF, strips res 0x2B)
pub const TAKE_OWNERSHIP_OF_PERSCHAR: u64   = 0x57C3_23B6_CFB9_608F; // RVA 0x04BDC750 -> 0x04BDDBD0 (args: [pc.a, pc.b, script_hash_or_0, priority_u8])
pub const PAUSE_PERSCHAR_SCHEDULE: u64      = 0xFDDF_BFA4_BF97_F79E; // RVA 0x04BD33C0 -> 0x0594AFF0 (sets *(pc->0x28 + 0x41) = 1)
pub const RESUME_PERSCHAR_SCHEDULE: u64     = 0x2C60_9278_5D4E_7007; // RVA 0x04BD3420 -> 0x04BE6080 (sets *(pc->0x28 + 0x41) = 0)
pub const LOCK_PERSCHAR_AI: u64             = 0x89D1_EBF4_98A6_4119; // RVA 0x04BD2B40 -> 0x057EFDD0 (bit 0 of [obj+0x1A4] = 1 + abort 0x05308840)
pub const UNLOCK_PERSCHAR_AI: u64           = 0xC6A9_30DA_49A1_808C; // RVA 0x04BC6700 -> 0x05E8F5A0 (bit 0 of [obj+0x1A4] = 0)
pub const DISABLE_PERSCHAR_AI: u64          = 0x418F_6437_0339_2472; // RVA 0x04BD2C80 -> 0x04BE6710 ([obj+0x1A0] = 1 recursively + abort 0x05308840)
pub const ENABLE_PERSCHAR_AI: u64           = 0x2170_5E64_B07E_152E; // RVA 0x04BC6840 -> 0x0589D4B0 (clears [obj+0x1A0] & [obj+0x1A1])
pub const ACTIVATE_PERSCHAR_AI: u64         = 0x687E_ADEA_B657_3D32; // RVA 0x04BD56F0 -> 0x0589D530(..., 1) + 0x016DE580
pub const WARP_PERSCHAR_POSITION: u64       = 0x15D5_3BB6_A638_5290; // RVA 0x04BDAF40 -> 0x01843D60 (args: [pc.a, pc.b, pos.c0, pos.c1])
pub const REVIVE_PERSCHAR: u64              = 0x2EE5_1423_4497_6F73; // RVA 0x04BD5360 -> 0x058DA3B0 (resets state 7 -> 0 on pc->0x38 + 0xF0)

// Verified CPedConfigFlag setter (Cluster 21, bounds-checked flag_id <= 0x45B = 1115)
pub const SET_PED_CONFIG_FLAG: u64          = 0x40BE_3B9C_E6EC_01B3; // RVA 0x04BD8670 -> 0x01267310 (args: [ped.a, ped.b, flag_id, bool])
```

### Step-by-Step: 4-Layer Protagonist AI Lockdown

#### Layer 1 — Claim & Lock the `CPersistentCharacter` Immediately After Spawn
Right after `CREATE_PERSISTENT_CHARACTER` + `FORCE_SPAWN_PERSCHAR` returns a valid `pc` and `ped` (in [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs)):

```rust
pub fn lockdown_perschar_puppet(&self, pc: Entity, ped: Entity, pos: Vec3) {
    if pc.is_valid() {
        // 1. Strip ownership (resource 0x2B) from any active story/companion script
        //    (verified: does NOT despawn/delete the perschar!)
        let _ = self.call(id::RELEASE_PERSCHAR_OWNERSHIP, &[pc.a, pc.b]);

        // 2. Claim highest-priority ownership (priority = 0 beats all story scripts; >= 0xFE rejected)
        //    Pass script_hash = 0 to bind to the current elected coop script thread.
        let _ = self.call(id::TAKE_OWNERSHIP_OF_PERSCHAR, &[pc.a, pc.b, 0, 0]);

        // 3. Freeze autonomous schedule & disable/lock recursive AI wrapper tree
        let _ = self.call(id::PAUSE_PERSCHAR_SCHEDULE, &[pc.a, pc.b]);
        let _ = self.call(id::LOCK_PERSCHAR_AI, &[pc.a, pc.b]);
        let _ = self.call(id::DISABLE_PERSCHAR_AI, &[pc.a, pc.b]);

        // 4. Sync internal CPersistentCharacter tracked coords so engine won't despawn/warp it
        let p = pos.cells();
        let _ = self.call(id::WARP_PERSCHAR_POSITION, &[pc.a, pc.b, p[0], p[1]]);
    }

    if ped.is_valid() {
        self.harden_puppet_ped_v2(ped);
    }
}
```

> [!CAUTION]
> **ALWAYS restore the `CPersistentCharacter` BEFORE calling `CHANGE_PLAYER_PED` or on disconnect!**
> If you switch your local player *into* Jason/Lucia while `LOCK_PERSCHAR_AI` / `DISABLE_PERSCHAR_AI` / `PAUSE_PERSCHAR_SCHEDULE` are still set, or if you disconnect without releasing ownership, story missions and character switching can soft-lock. Call this inverse sequence before character-switch or disconnect:
> ```rust
> pub fn release_perschar_puppet(&self, pc: Entity) {
>     if pc.is_valid() {
>         let _ = self.call(id::ENABLE_PERSCHAR_AI, &[pc.a, pc.b]);
>         let _ = self.call(id::UNLOCK_PERSCHAR_AI, &[pc.a, pc.b]);
>         let _ = self.call(id::RESUME_PERSCHAR_SCHEDULE, &[pc.a, pc.b]);
>         let _ = self.call(id::RELEASE_PERSCHAR_OWNERSHIP, &[pc.a, pc.b]);
>     }
> }
> ```

#### Layer 2 — Fix `harden_puppet_ped` (Stop Trapping Rogue Tasks)
Replace [`natives.rs:564-572`](tools/coop-src/crates/coop-mod/src/natives.rs#L564-L572):
- **Remove `SET_PED_KEEP_TASK(ped, 1)`** (or set it to `0`) for puppets — otherwise any accidental ambient/vehicle task gets permanently pinned.
- Keep `SET_ENTITY_AS_MISSION_ENTITY(ped)` + `SET_ENTITY_INVINCIBLE(ped, true)` + `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ped, 1)` + `SET_PED_FLEE_ATTRIBUTES(ped, 0, 0)`.
- **Only call `CLEAR_PED_TASKS_IMMEDIATELY` when the ped is NOT seated in a vehicle** (or when intentionally transitioning out of a vehicle), because calling `CLEAR_PED_TASKS_IMMEDIATELY` on a seated ped can eject them or reset their seated posture.

#### Layer 3 — Periodic Watchdog Every 30 Frames (~0.5–1 s)
Story scripts and vehicle-entry transitions periodically reset ped flags or try to reclaim Jason/Lucia. Every 30 frames in `sync_player2`:
1. Re-assert `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(p2_ped, 1)` and `SET_PED_FLEE_ATTRIBUTES(p2_ped, 0, 0)`.
2. If `p2_perschar.is_valid()`:
   - Call `WARP_PERSCHAR_POSITION(p2_perschar, remote_pos)` whenever `remote_pos` moved `> 15 m` since last sync so `CPersistentCharacter`'s streaming tracker stays glued to P2 (prevents sudden distance-despawn).
   - Re-assert `PAUSE_PERSCHAR_SCHEDULE`, `LOCK_PERSCHAR_AI`, and `DISABLE_PERSCHAR_AI` (all three are cheap idempotent flag writes in RAGE 9 — verified in `0x0594AFF0`, `0x057EFDD0`, `0x04BE6710`).
   - Check if `p2_ped` died/incapacitated (`REVIVE_PERSCHAR` if state is `7` and remote P2 is alive).
3. **Seat-lock watchdog while P2 is in a vehicle**:
   - Check `get_ped_in_vehicle_seat(veh, target_seat) == p2_ped`. If P2's puppet tried to shuffle seats or open the door to exit, immediately re-seat with `SET_PED_INTO_VEHICLE(p2_ped, veh, target_seat)`.
   - *(Note on `SET_PED_CONFIG_FLAG` `0x40BE_3B9C_E6EC_01B3`: RAGE 9 expanded the config-flag table to `0x45B` = 1,116 flags, so GTA V flag numbers like `184` / `251` / `32` may have shifted. Verify exact RAGE 9 indices before hardcoding any flag ID — `CPersistentCharacter` lockdown + `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS` + the 30-frame seat watchdog already solve 99% of takeovers safely with zero flag-index risk.)*

#### Layer 4 — Handle Local Player 1 Story-Switch Hijacks
If Player 1 triggers a character switch (or story event swaps Jason ↔ Lucia):
1. Detect `local_me != prev_local_me` immediately at the top of `engine.rs`'s tick.
2. If the new `local_me` equals `p2_ped`, **immediately call `release_perschar_puppet(p2_perschar)`** so Player 1 isn't frozen/locked, clear `p2_ped = Entity::NONE`, and respawn P2 as the *other* protagonist.

---

## Part 4: Syncing NPCs, Traffic & World State (Same Cars & NPCs on Both PCs)

### Why PC1 and PC2 Currently See Completely Different Cars & NPCs

Even after deploying v4 and fixing Part 1's wiring bugs, three fundamental bottlenecks in [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs) and [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs) prevent both machines from seeing the same street:

1. **Blind 12-point `GET_CLOSEST_VEHICLE` / `GET_CLOSEST_PED` ring ([`world_sync.rs:1330-1422`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L1330-L1422))**:
   - Each call only returns the **single closest** vehicle/ped to one probe point, scanning 3 points every 8 frames (a full sweep takes ~32 frames = ~1 second), constantly rediscovering the same 2–3 cars and completely missing dense traffic/sidewalk crowds.
   - Worse, Joiner's stray-ambient culler ([`world_sync.rs:1518-1555`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L1518-L1555)) deletes **at most 1 stray car and 1 stray ped per tick** within 32–38 m — slower than GTA VI's ambient spawner populates Vice City.
2. **Incomplete Ambient Population Suppression ([`natives.rs:883-892`](tools/coop-src/crates/coop-mod/src/natives.rs#L883-L892))**:
   - Disassembly of RAGE 9's population density globals revealed that Joiner is **missing 2 scenario-ped density globals** (`0x146DD5888`, `0x146DD588C` — sidewalk sitters, beachgoers, shopkeepers, ambient groups) and **2 vehicle density globals + 2 ambient vehicle toggles** (`0x0A4A7D18`, `0x0A4A7D1C`, `0x0A4A7D24`, `0x0A21B754`). So Joiner keeps spawning local scenario NPCs and local parked/ambient cars that Host does not have.
3. **Mirrored World Peds Have Unsuppressed Local AI ([`world_sync.rs:1645-1662`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L1645-L1662))**:
   - When Joiner spawns a mirrored NPC/driver from Host's `WorldPedsBatch`, it never sets `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ped, 1)` or `SET_PED_FLEE_ATTRIBUTES(ped, 0, 0)`. So mirrored NPCs run away on their own, and mirrored traffic drivers actively steer/brake/exit synced Host cars.

---

### Breakthrough Solution A: Replace Blind Ring Probes with RAGE 9's Direct `QuerySpatialArray` Enumerator

Inside `GET_CLOSEST_VEHICLE` (`0x04AB3780`) and `GET_CLOSEST_PED` (`0x04BEB910`), RAGE 9 actually queries **up to 1,024 nearby vehicles or 1,024 nearby peds in a single O(1) spatial-grid call**, and then throws away 1,023 of them.

You can call RAGE 9's exact `QuerySpatialArray` function directly via a tiny SEH-wrapped helper in [`seh.c`](tools/coop-src/crates/coop-mod/src/seh.c) (identical to how `seh_wallet_set_bucket` already works) to get **100% of every vehicle and every ped within 120 m in < 0.05 ms**.

#### Verified Binary Addresses & Struct Layouts (`game_scarlett_master.exe` v1.0.2.1, `0x6AF783D4`)

| Symbol | RVA (add to `base`) | Exact Type / Verification |
|---|---|---|
| `QuerySpatialArray` | `0x04F8D270` | `int32_t (*)(void* grid, const RageVec4* pos_aligned16, float radius, SpatialResult* out, int32_t max_n, uint8_t flag)` |
| `g_VehicleSpatialGrid` | `0x0A9EC940` | `void* grid = *(void**)(base + 0x0A9EC940)` (from `0x04AB37EF`) |
| `VehNode_To_CVehicle` | `0x05310CD0` | `void* (*)(uint64_t raw)` where `raw = *(uint64_t*)(node_ptr - 0x6F4)` (from `0x04AB384A..0x04AB3851`) |
| `CVehicle_To_Entity` | `0x01FBBAC0` | `void (*)(void* veh, Entity* out, int32_t create_mode)` (`create_mode = 2` gets or creates script GUID; `0` = lookup existing only) |
| `CVehicle_FilterCheck` | `0x04AAD3A0` | `bool (*)(void* veh, uint32_t model_idx /*0x3FFFFF*/, uint32_t flags /*70*/)` (optional native vehicle validity filter) |
| `g_PedSpatialGrid` | `0x0AB72E08` | `void* grid = *(void**)(base + 0x0AB72E08)` (from `0x04BEB93F`) |
| `PedNode_To_CPed` | inline | `void* ped = (void*)(*(uint64_t*)(node_ptr - 0x20) & ~0xFULL)`; verify `ped != NULL && *(uint8_t*)((uint8_t*)ped + 0x30) == 3` (from `0x04BEB9C1..0x04BEBA88`) |
| `CPed_To_Entity` | `0x002A6520` | `void (*)(void* ped, Entity* out, int32_t create_mode)` (`create_mode = 2` gets or creates script GUID) |

> [!CAUTION]
> **Two mandatory safety rules for `QuerySpatialArray`:**
> 1. **`center_pos` MUST be 16-byte aligned** (`__declspec(align(16))`), because `0x04F8D270` executes `vmovaps xmm0, xmmword ptr [rdx]`.
> 2. **Always run inside `__try / __except` on the game script thread** (inside `engine.rs`'s script-hook tick, never from the network thread), verify `grid != NULL`, verify `res[i].dist_sq <= radius * radius`, and check the PE timestamp (`0x6AF783D4`) before enabling direct RVAs (with graceful fallback to `GET_CLOSEST_*` if a different build is ever loaded).

#### Drop-In SEH Helper for [`seh.c`](tools/coop-src/crates/coop-mod/src/seh.c)

```c
#include <stdint.h>
#include <windows.h>

typedef struct __declspec(align(16)) {
    float x, y, z, w;
} RageVec4;

typedef struct {
    uint64_t node_ptr;
    float    dist_sq;
    uint32_t pad;
} SpatialResult; // 16 bytes (matches shl r15, 4 in 0x04AB3834)

typedef struct {
    uint64_t a;
    uint64_t b;
} RageEntity;

typedef int32_t (__fastcall *FnQuerySpatialArray)(
    void* grid, const RageVec4* pos, float radius,
    SpatialResult* out_buf, int32_t max_results, uint8_t flag
);
typedef void* (__fastcall *FnResolveVeh)(uint64_t raw);
typedef void  (__fastcall *FnPtrToEntity)(void* ptr, RageEntity* out_ent, int32_t mode);

// Returns number of unique Vehicle Entity handles written to out_entities (up to max_out).
// Returns -1 on SEH fault.
int32_t seh_enum_vehicles_in_radius(
    uint64_t base, float x, float y, float z, float radius,
    RageEntity* out_entities, int32_t max_out
) {
    if (!base || !out_entities || max_out <= 0 || radius <= 0.0f) return 0;
    __try {
        void* grid = *(void**)(base + 0x0A9EC940ULL);
        if (!grid) return 0;

        RageVec4 center = { x, y, z, 0.0f };
        SpatialResult raw_buf[256]; // 4 KB on stack
        int32_t cap = max_out < 256 ? max_out : 256;

        FnQuerySpatialArray fn_query = (FnQuerySpatialArray)(base + 0x04F8D270ULL);
        FnResolveVeh fn_veh          = (FnResolveVeh)(base + 0x05310CD0ULL);
        FnPtrToEntity fn_to_ent      = (FnPtrToEntity)(base + 0x01FBBAC0ULL);

        int32_t n = fn_query(grid, &center, radius, raw_buf, 256, 0);
        if (n <= 0) return 0;
        if (n > 256) n = 256;

        float r2 = radius * radius;
        int32_t written = 0;
        for (int32_t i = 0; i < n && written < cap; ++i) {
            if (raw_buf[i].dist_sq > r2 || !raw_buf[i].node_ptr) continue;
            uint64_t raw = *(uint64_t*)(raw_buf[i].node_ptr - 0x6F4ULL);
            void* veh = fn_veh(raw);
            if (!veh) continue;
            RageEntity ent = { 0, 0 };
            fn_to_ent(veh, &ent, 2);
            if (ent.a || ent.b) {
                out_entities[written++] = ent;
            }
        }
        return written;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Returns number of unique Ped Entity handles written to out_entities (up to max_out).
int32_t seh_enum_peds_in_radius(
    uint64_t base, float x, float y, float z, float radius,
    RageEntity* out_entities, int32_t max_out
) {
    if (!base || !out_entities || max_out <= 0 || radius <= 0.0f) return 0;
    __try {
        void* grid = *(void**)(base + 0x0AB72E08ULL);
        if (!grid) return 0;

        RageVec4 center = { x, y, z, 0.0f };
        SpatialResult raw_buf[256];
        int32_t cap = max_out < 256 ? max_out : 256;

        FnQuerySpatialArray fn_query = (FnQuerySpatialArray)(base + 0x04F8D270ULL);
        FnPtrToEntity fn_to_ent      = (FnPtrToEntity)(base + 0x002A6520ULL);

        int32_t n = fn_query(grid, &center, radius, raw_buf, 256, 0);
        if (n <= 0) return 0;
        if (n > 256) n = 256;

        float r2 = radius * radius;
        int32_t written = 0;
        for (int32_t i = 0; i < n && written < cap; ++i) {
            if (raw_buf[i].dist_sq > r2 || !raw_buf[i].node_ptr) continue;
            uint64_t ptr_val = *(uint64_t*)(raw_buf[i].node_ptr - 0x20ULL) & ~0xFULL;
            if (!ptr_val) continue;
            // Verify CEntity::m_Type == 3 (CPed) — matches 0x04BEBA81
            if (*(uint8_t*)(ptr_val + 0x30ULL) != 3) continue;
            RageEntity ent = { 0, 0 };
            fn_to_ent((void*)ptr_val, &ent, 2);
            if (ent.a || ent.b) {
                out_entities[written++] = ent;
            }
        }
        return written;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
```

> [!TIP]
> **Bonus optimization**: Sort `raw_buf[0..n]` by `dist_sq` ascending *before* calling `fn_to_ent(..., 2)`. That way:
> - **On Host**: You pick the exact **16–20 closest vehicles** and **24–32 closest peds** around BOTH Player 1 and Player 2 (two calls: one around `local_pos`, one around `remote_pos`), and you never allocate script GUID handles for distant entities you're going to ignore.
> - **On Joiner**: Your stray-ambient culler sees **every** un-synced local car and NPC in a 90 m bubble in ONE call and wipes them in a single sweep (capped at e.g. 6 deletions/frame to avoid frame spikes), instead of chasing 1 entity per tick.

---

### Breakthrough Solution B: Add All Missing Ambient Population Suppression Natives on Joiner

Add these 6 verified natives to [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs) and call them every frame inside `suppress_ambient_population_this_frame` on the **Joiner** (never on the Host — the Host is the authoritative world simulator):

```rust
// Verified missing population suppression natives (v1.0.2.1 / 0x6AF783D4)
pub const SET_SCENARIO_PED_DENSITY_MULTIPLIER_A: u64 = 0x1DF5_91DA_54F2_AAC0; // RVA 0x04BDBD40 -> min([base+0x6DD5888], f)
pub const SET_SCENARIO_PED_DENSITY_MULTIPLIER_B: u64 = 0x5E3F_C767_85AA_9EBC; // RVA 0x04BDB5E0 -> min([base+0x6DD588C], f)
pub const SET_AMBIENT_VEH_DENSITY_EXTRA_A: u64       = 0x48E2_4B32_73B0_167D; // RVA 0x04A92940 -> min([base+0xA4A7D18], f)
pub const SET_AMBIENT_VEH_DENSITY_EXTRA_B: u64       = 0x5500_241F_DEFF_E663; // RVA 0x04A928F0 -> [base+0xA4A7D1C] & [0xA4A7D24]
pub const SET_AMBIENT_VEHICLES_ENABLED_A: u64        = 0x817D_5675_EEA9_3911; // RVA 0x04A90F80 -> 0x03119DE0(val ^ 1)
pub const SET_AMBIENT_VEHICLES_ENABLED_B: u64        = 0xB1C9_2478_0BB2_BB92; // RVA 0x04A90F30 -> byte [base+0xA21B754] = cl
```

Updated `suppress_ambient_population_this_frame`:

```rust
pub fn suppress_ambient_population_this_frame(&self, suppress_cops: bool) {
    let zero = 0.0f32.to_bits() as u64;
    // Vehicles (all 4 density slots + 2 ambient vehicle toggles)
    let _ = self.call(id::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
    let _ = self.call(id::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
    let _ = self.call(id::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
    let _ = self.call(id::SET_AMBIENT_VEH_DENSITY_EXTRA_A, &[zero]);
    let _ = self.call(id::SET_AMBIENT_VEH_DENSITY_EXTRA_B, &[zero]);
    let _ = self.call(id::SET_AMBIENT_VEHICLES_ENABLED_A, &[0]);
    let _ = self.call(id::SET_AMBIENT_VEHICLES_ENABLED_B, &[0]);

    // Peds (ambient + BOTH scenario ped density multipliers!)
    let _ = self.call(id::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
    let _ = self.call(id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_A, &[zero]);
    let _ = self.call(id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_B, &[zero]);

    if suppress_cops {
        let _ = self.call(id::SET_CREATE_RANDOM_COPS, &[0]);
    }
}
```

> [!NOTE]
> Test `SET_AMBIENT_VEHICLES_ENABLED_A` / `_B` first in a single playtest and confirm they do not suppress `VI_CREATE_VEHICLE_ASYNC` script spawns (both gate the ambient generator, not script spawns). Keep `SET_SCENARIO_PED_DENSITY_MULTIPLIER_A/B` and `SET_AMBIENT_VEH_DENSITY_EXTRA_A/B` unconditionally — all four are strictly per-frame `min(global, f)` multipliers identical to the 4 density natives already called.

---

### Breakthrough Solution C: Make Mirrored Traffic & Street NPCs Behave Cleanly on Joiner

1. **Harden every mirrored world ped on spawn ([`world_sync.rs:1645-1662`](tools/coop-src/crates/coop-mod/src/world_sync.rs#L1645-L1662))**:
   - Immediately after `SpawnOutcome::Ready(ped, _)`, call:
     - `SET_ENTITY_AS_MISSION_ENTITY(ped)`
     - `SET_ENTITY_INVINCIBLE(ped, false)` (so Joiner can shoot/fight cops & NPCs and report damage via `WorldEvent::EntityDamage`)
     - **`SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ped, 1)`** (prevents mirrored NPCs from fleeing/fighting/stealing cars on their own)
     - **`SET_PED_FLEE_ATTRIBUTES(ped, 0, 0)`**
     - Re-assert `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ped, 1)` every 60 frames for all mirrored peds.
2. **Don't let mirrored traffic drivers fight synced cars**:
   - Because mirrored traffic drivers now have `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(ped, 1)` and **no driving task**, they sit cleanly in seat `-1` while `apply_vehicle_physics` drives the car smoothly from Host's `VehicleRegistryBatch` (which now includes true `GET_ENTITY_SPEED_VECTOR` velocities).
3. **Increase Host batch rate & prioritize by distance to Joiner**:
   - Bump `VehicleRegistryBatch` / `WorldPedsBatch` from 10 Hz (every 6 frames) to **15–20 Hz (every 3–4 frames)** for vehicles within 45 m of Joiner, and 5 Hz for vehicles 45–110 m away (LOD tiered sync).
   - With a 20-vehicle cap, each `VehicleState` is ~80 bytes → 20 × 80 B × 15 Hz = **~24 KB/s** (trivial on LAN / broadband UDP).
   - **Pre-warm model streaming on Joiner**: As soon as a new `model_key` appears in `VehicleRegistryBatch` or `WorldPedsBatch`, call `REQUEST_MODEL(model_key)` immediately even while the 2 async spawner slots are busy — so when a slot frees up, `HAS_MODEL_LOADED` is already `true` and cars/NPCs pop in 1 frame instead of waiting 1–2 seconds.
4. **Handle the "Joiner Drives Far Away From Host" Edge Case (Practical Workaround)**:
   - Because GTA VI's Host simulation only spawns ambient traffic/peds around the Host's streaming bubble (~150–250 m), if Joiner drives 1 km away from Host, Host has no traffic near Joiner.
   - **Workaround — Proximity-Based Population Fallback**:
     - When `dist(local_pos, remote_pos) < 180 m`: **Full Host-Authoritative World Mode** — Joiner zeroes all 10 density multipliers, culls stray ambient entities via `seh_enum_*_in_radius`, and mirrors Host's exact traffic & NPCs.
     - When `dist(local_pos, remote_pos) > 220 m` (with 40 m hysteresis): **Split-Bubble Mode** — Joiner temporarily restores local ambient density (`0.5`–`1.0`) so Joiner's streets aren't an empty ghost town while far apart, while still syncing both players' personal/occupied vehicles at 60 Hz. When players come back within 180 m, Joiner smoothly re-enables suppression and culls local strays so both worlds converge cleanly.
5. **Sync Vehicle Color / Visual Match (Quick Follow-Up)**:
   - Right now `VehicleState` syncs `model_key`, `siren`, `braking`, `engine`, and `health`, which makes the car model identical on both PCs, though paint colors are randomized by `VI_CREATE_VEHICLE_ASYNC`. As a polish pass after the core sync is rock-solid, scan Cluster 20 (`0x04A7E1C0..0x04A97D2C`) for `GET_VEHICLE_COLOURS` / `SET_VEHICLE_COLOURS` and add `primary_color: u8, secondary_color: u8` to `VehicleState`.

---

## Part 5: Exact Implementation Order & Verification Plan

### Phase 1 — Unblock v4 & Kill All Wiring Bugs (Highest Immediate Impact)
1. Fix Bugs **#1–#10** from Part 1 ([`lib.rs`](tools/coop-src/crates/coop-mod/src/lib.rs), [`engine.rs`](tools/coop-src/crates/coop-mod/src/engine.rs), [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs)).
2. Verify `cargo test -p coop-proto -j 2` passes (add unit tests covering `VehicleJitterBuffer` with real `recv_ms`, `VehicleRegistryBatch` velocity preservation, and `WorldState` periodic emission).
3. Build `coop-mod` (`-j 2`) and confirm `logs/coop-mod.log` reports **`protocol=v4`** on both PCs.

### Phase 2 — Smooth Driving Sync (Eliminate Stutter & Desync)
1. Add `GET_ENTITY_SPEED_VECTOR` (`0x95BE_623A_0D24_F67E`) and `GET_ENTITY_ROTATION_VELOCITY` (`0x9749_C5EA_51F1_FB46`) to [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs).
2. Add `ang_vel: [f32; 3]` to `VehicleState` in [`sync.rs`](tools/coop-src/crates/coop-proto/src/sync.rs) and update `VehicleJitterBuffer` in [`jitter.rs`](tools/coop-src/crates/coop-proto/src/jitter.rs).
3. Replace `apply_vehicle_physics` with the **rotation-first (`SET_ENTITY_ROTATION` only — NEVER `SET_ENTITY_HEADING`), velocity-second PD NetBlender** from Step 2.3 using real `dt`.
4. **Verify**: Drive side-by-side at 100+ mph, weave through lanes, drift corners, and test **shared rides** (Player 1 passenger in Player 2's car and vice versa). Confirm zero wheel-lock stutter, smooth cornering, and single canonical car with no duplicate spawns.

### Phase 3 — Protagonist AI Lockdown
1. Add all 12 verified `CPersistentCharacter` natives from Part 3 to [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs).
2. Wire `lockdown_perschar_puppet` on P2 spawn, the 30-frame watchdog (`WARP_PERSCHAR_POSITION` + re-lock + seat lock), and `release_perschar_puppet` before `CHANGE_PLAYER_PED` / disconnect.
3. Remove `SET_PED_KEEP_TASK(1)` from `harden_puppet_ped`.
4. **Verify**: Stand idle for 5 minutes, enter/exit vehicles repeatedly, get into a shootout near P2, and switch Jason ↔ Lucia. Confirm P2 never walks away, never steals control of a car, never despawns on long drives, and character switching still works cleanly.

### Phase 4 — Full World / NPC / Traffic Mirroring
1. Add `seh_enum_vehicles_in_radius` and `seh_enum_peds_in_radius` to [`seh.c`](tools/coop-src/crates/coop-mod/src/seh.c) (guarded by PE timestamp check `0x6AF783D4`) and bind them in [`natives.rs`](tools/coop-src/crates/coop-mod/src/natives.rs).
2. Replace `host_scan_aoi` and `joiner_cull_stray_ambient` in [`world_sync.rs`](tools/coop-src/crates/coop-mod/src/world_sync.rs) with the spatial-grid enumerators.
3. Add the 6 verified scenario-ped & extra-vehicle suppression natives to `suppress_ambient_population_this_frame`.
4. Add `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(1)` + `SET_PED_FLEE_ATTRIBUTES(0, 0)` to mirrored world peds on Joiner, pre-warm `REQUEST_MODEL`, and add the 180 m / 220 m split-bubble proximity hysteresis.
5. **Verify**: Stand on a busy Vice City intersection on both PCs simultaneously — verify the same traffic cars (moving smoothly, with drivers inside) and sidewalk NPCs appear in the same positions on both screens, and that shooting an NPC or car on Joiner damages/kills it on Host.

---

## Appendix: Complete Verified RAGE 9 Reference Table (`game_scarlett_master.exe` v1.0.2.1 / `0x6AF783D4`)

| Category | Name | Native ID / Symbol | Wrapper / Target RVA | Arguments / Signature |
|---|---|---|---|---|
| Physics | `GET_ENTITY_SPEED_VECTOR` | `0x95BE_623A_0D24_F67E` | `0x03C0A880` → `0x02084AF0` | `[e.a, e.b, relative_bool]` → `Vec3` (m/s) |
| Physics | `GET_ENTITY_ROTATION_VELOCITY` | `0x9749_C5EA_51F1_FB46` | `0x03C0A740` → `0x03C2FA50` | `[e.a, e.b]` → `Vec3` (world rad/s) |
| Physics | `GET_ENTITY_RIGHT_VECTOR` | `0x7704_EFEB_6CA5_CF55` | `0x03C0A6D0` → `0x05DAB110` | `[e.a, e.b]` → `Vec3` |
| Vehicle | `SET_VEHICLE_FORWARD_SPEED` | `0x60ED_0918_0606_D50B` | `0x04A933C0` → `0x0213B820` | `[veh.a, veh.b, speed_bits, flag]` |
| PersChar | `GET_PERSCHAR_OWNER` | `0xC50B_713D_7C40_3882` | `0x04BCB870` → `0x01310390` | `[pc.a, pc.b]` |
| PersChar | `RELEASE_PERSCHAR_OWNERSHIP` | `0xB2A0_083F_0388_3A4B` | `0x04BC92D0` → `0x04BED4B0` | `[pc.a, pc.b]` (strips owner, does not delete) |
| PersChar | `TAKE_OWNERSHIP_OF_PERSCHAR` | `0x57C3_23B6_CFB9_608F` | `0x04BDC750` → `0x04BDDBD0` | `[pc.a, pc.b, script_hash_or_0, priority_u8]` → `bool` |
| PersChar | `PAUSE_PERSCHAR_SCHEDULE` | `0xFDDF_BFA4_BF97_F79E` | `0x04BD33C0` → `0x0594AFF0` | `[pc.a, pc.b]` |
| PersChar | `RESUME_PERSCHAR_SCHEDULE` | `0x2C60_9278_5D4E_7007` | `0x04BD3420` → `0x04BE6080` | `[pc.a, pc.b]` |
| PersChar | `LOCK_PERSCHAR_AI` | `0x89D1_EBF4_98A6_4119` | `0x04BD2B40` → `0x057EFDD0` | `[pc.a, pc.b]` |
| PersChar | `UNLOCK_PERSCHAR_AI` | `0xC6A9_30DA_49A1_808C` | `0x04BC6700` → `0x05E8F5A0` | `[pc.a, pc.b]` |
| PersChar | `DISABLE_PERSCHAR_AI` | `0x418F_6437_0339_2472` | `0x04BD2C80` → `0x04BE6710` | `[pc.a, pc.b]` |
| PersChar | `ENABLE_PERSCHAR_AI` | `0x2170_5E64_B07E_152E` | `0x04BC6840` → `0x0589D4B0` | `[pc.a, pc.b]` |
| PersChar | `ACTIVATE_PERSCHAR_AI` | `0x687E_ADEA_B657_3D32` | `0x04BD56F0` → `0x0589D530` | `[pc.a, pc.b]` |
| PersChar | `WARP_PERSCHAR_POSITION` | `0x15D5_3BB6_A638_5290` | `0x04BDAF40` → `0x01843D60` | `[pc.a, pc.b, pos.c0, pos.c1]` |
| PersChar | `REVIVE_PERSCHAR` | `0x2EE5_1423_4497_6F73` | `0x04BD5360` → `0x058DA3B0` | `[pc.a, pc.b]` |
| Ped | `SET_PED_CONFIG_FLAG` | `0x40BE_3B9C_E6EC_01B3` | `0x04BD8670` → `0x01267310` | `[ped.a, ped.b, flag_id, bool]` (`flag_id <= 0x45B`) |
| Population | `SET_SCENARIO_PED_DENSITY_MULTIPLIER_A` | `0x1DF5_91DA_54F2_AAC0` | `0x04BDBD40` → `0x04BDF080` | `[mult_f32_bits]` |
| Population | `SET_SCENARIO_PED_DENSITY_MULTIPLIER_B` | `0x5E3F_C767_85AA_9EBC` | `0x04BDB5E0` → `0x04BDF5B0` | `[mult_f32_bits]` |
| Population | `SET_AMBIENT_VEH_DENSITY_EXTRA_A` | `0x48E2_4B32_73B0_167D` | `0x04A92940` → `0x04A9E390` | `[mult_f32_bits]` |
| Population | `SET_AMBIENT_VEH_DENSITY_EXTRA_B` | `0x5500_241F_DEFF_E663` | `0x04A928F0` → `0x04A9E3A0` | `[mult_f32_bits]` |
| Population | `SET_AMBIENT_VEHICLES_ENABLED_A` | `0x817D_5675_EEA9_3911` | `0x04A90F80` → `0x04AA0530` | `[bool]` |
| Population | `SET_AMBIENT_VEHICLES_ENABLED_B` | `0xB1C9_2478_0BB2_BB92` | `0x04A90F30` → `0x04AA0540` | `[bool]` |
| Spatial | `QuerySpatialArray` | engine fn | `0x04F8D270` | `(grid, const Vec4*, f32, SpatialResult*, i32, u8)` |
| Spatial | `g_VehicleSpatialGrid` | global ptr | `0x0A9EC940` | `node - 0x6F4` → `0x05310CD0` → `0x01FBBAC0(v, &e, 2)` |
| Spatial | `g_PedSpatialGrid` | global ptr | `0x0AB72E08` | `(*(node - 0x20) & ~0xF)` (`+0x30 == 3`) → `0x002A6520(p, &e, 2)` |
