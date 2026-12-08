# GTA VI (`larp`) Co-op Mod — Forensic Root-Cause Audit & Ground-Up Rebuild Blueprint

**Target Binary:** `game_scarlett_master.exe` Xbox Series `v1.0.2.1` (`ImageBase = 0x140000000`, PE `TimeDateStamp = 0x6AF783D4`, BLAKE3 `b99f876b74d4a77f...`)  
**Hard Runtime Constraint:** Official `larp` build (`bin\larp.exe`, currently `LarpCity v1.2.4`) **remains mandatory** to translate, map, and launch the Xbox Scarlett binary on Windows.  
**Audited Baseline:** `coop-mod` / `coop-proto` / `coop-launcher` v4.2.0 (commit `3251b77`), live playtest telemetry (`logs\coop-mod.log`, `logs\coop-status.json`, `logs\play.log`), and direct x64 disassembly of `game_scarlett_master.exe`.

---

## Executive Summary

Your live playtest symptoms—broken protagonist sync, choppy movement, horrendous vehicle sync that only spawns a car after someone enters it, non-syncing NPCs, and missing shooting/cops/fighting—are **not** minor tuning issues. Direct code inspection, log forensics, and binary disassembly of `game_scarlett_master.exe` prove they stem from **two layers of failure**:

1. **Concrete, catastrophic bugs inside the current v4.2.0 implementation** (including binary-verified engine misuse that turns stray-car/ped deletion into a 100% no-op, corrupts protagonist state every 0.8 seconds, starves vehicle/NPC discovery after 14 cars / 16 peds, never sets the cop flag, drops critical events over unreliable UDP, and injects 8–14 ms of self-inflicted sleep jitter).
2. **A fundamental architectural ceiling**: the mod tries to bolt multiplayer onto a single-player engine by hijacking a random story script thread (`PLAYER_PED_ID` detour on `thread id=7`), puppeting live story `CPersistentCharacter` singletons, polling coarse native getters/setters once per rendered frame, and pushing raw unencrypted UDP packets without reliability, NAT traversal, or engine-level event hooks.

### Crucial Binary Verdict: Can We Enable Hidden GTA Online / RAGE 9 Multiplayer Code?

**No.** Direct analysis of all 120 MB of `game_scarlett_master.exe` v1.0.2.1 confirms **RAGE 9's built-in multiplayer replication engine (`CNetworkObjectMgr`, `CNetObjPed`, `CNetObjVehicle`, `netSyncTree`, `netGameEvent`, and the `NETWORK_*` script native namespace) is completely compiled out** of this shipping single-player executable:
- Zero `CNetworkObjectMgr` / `CNetObj*` / `netSyncTree` strings or RTTI anywhere in the binary.
- Core entity natives (`DELETE_ENTITY`, `DELETE_VEHICLE`, `DELETE_PED`) have zero `IsClone()` / `m_pNetObject` branches—they check only local script-handler ownership and call local deletion directly.
- All 7 typed RAGE 9 script-handle cast resolvers (`0x004372D0`) are strictly local world classes (`CPed`, `CVehicle`, `CEntity`, `CDynamicEntity`, `CObject`, `fwEntity`, `CPersistentCharacter`).
- All 25 `WS2_32.dll` imports inside the game binary are isolated to Rockstar Online Services HTTP/presence/telemetry (`0x041D0000..0x041FA000`) and dev VFS (`fiDeviceTcpIp`), and `larp`'s HLE (`larp_hle::modules::net`) strictly sandboxes title networking to `127.0.0.1`.

**What *does* work cleanly with `larp`:** `larp.exe`'s native mod loader (`larp::mods`) loads any DLL placed in `mods\` directly with the **host Windows loader** (`LoadLibraryW`) into the same process address space as the rebased game image (`cache\images\larp-image-<hash>.dll`). That gives our mod DLL **unrestricted host Win32/Winsock/TLS/QUIC networking** AND **full in-process read/write/hook access** to all 6,820 RAGE 9 natives, entity pools, spatial grids, physics colliders, weapons, and damage systems.

```mermaid
flowchart TB
    subgraph Current["Current Mod (v4.2.0) — Why It Breaks"]
        C1["Hijacks random story thread (id=7)<br/>via PLAYER_PED_ID detour"]
        C2["Puppets real story Jason/Lucia<br/>(WARP_PERSCHAR_POSITION sets state=7 every 0.8s)"]
        C3["Raw unreliable UDP + UPnP-only<br/>(5ms sleep jitter, blocking SaveServer)"]
        C4["Hard 14-car / 16-ped AOI cap<br/>+ NO-OP DELETE_VEHICLE/DELETE_PED culler"]
        C5["Script-thread Euler+Vel hacks<br/>+ Zero melee/bullet/cop/ragdoll replication"]
        C1 --> C2 --> C4 --> C5
        C3 --> C5
    end

    subgraph Rebuild["Rebuilt Mod (Co-op 2.0) — Target Architecture"]
        R1["C++20 Core DLL inside larp mods\<br/>Dedicated script hook + SafetyHook engine detours"]
        R2["Detached Protagonist Clones<br/>(Story PersChar paused; wardrobe/mesh cloned)"]
        R3["GameNetworkingSockets / EOS / iroh<br/>Reliable+Unreliable lanes, Lobby Codes, NAT punch+Relay"]
        R4["Dynamic Priority AOI (32-48 cars & peds)<br/>Fixed mission-entity culling + 6-8 async spawn slots"]
        R5["Physics NetBlender (Quat SLERP + Hermite + Inputs)<br/>+ Event-driven Weapon/Melee/Explosion/Cop hooks"]
        R1 --> R2 --> R4 --> R5
        R3 --> R5
    end
```

---

## Part I — Forensic Root-Cause Analysis (Every Symptom Explained)

Every item below was verified against the live v4.2.0 source (`tools\coop-src\`), real playtest logs (`logs\coop-mod.log`), and disassembly of `game_scarlett_master.exe` v1.0.2.1.

### 1. Why Sync Breaks When Playing as Protagonists (Jason & Lucia)

| # | Root Cause | Concrete Evidence (Code / Binary / Log) | Visible In-Game Effect |
|---|---|---|---|
| **P1** | **`WARP_PERSCHAR_POSITION` corrupts the protagonist every 30 frames (~0.8 s)** | `engine.rs:2417-2419` calls `warp_perschar_position(pc, rp.pos)` every 30 frames whenever `p2_is_perschar` is true. Disassembly of `WARP_PERSCHAR_POSITION` (`0x01843D60` → `0x005798F0` → `0x007DDC40`) proves it: (a) strips flag `0x20` and resets the linked seat/scenario pool handle at `pc->0x38 + 0xF4` to `0x1FFFF` (`NONE`), (b) overwrites heading at `pc->0x38 + 0xE0` with `0.0` (North), and (c) writes **`state = 7`** to `pc->0x38 + 0xF0`—the exact error/relocate state that `REVIVE_PERSCHAR` (`0x058DA3B0`) exists to clear! | Every ~0.8 s, Jason/Lucia breaks out of seats/tasks, snaps heading, freezes, or gets relocated/reset by the persistent-character manager. Switching to generic NPCs (`p2_is_perschar == false`) skips this path, which is why players in `logs\coop-mod.log:79-84` abandoned protagonists for generic NPCs. |
| **P2** | **30-frame ownership churn on a hijacked story script thread (`id=7`)** | `engine.rs:2417` calls `lockdown_perschar(pc)` every 30 frames. `natives.rs:562-571` calls `RELEASE_PERSCHAR_OWNERSHIP` (`0x04BED4B0`, removing resource `0x2B` from the script handler), immediately re-calls `TAKE_OWNERSHIP_OF_PERSCHAR(pc, 0, 0)` on hijacked story thread `id=7`, then calls `LOCK_PERSCHAR_AI` + `DISABLE_PERSCHAR_AI` (triggering AI abort `0x05308840`). | Story/companion scripts regain windows to reclaim Jason/Lucia; aborting the AI tree every 0.8 s kills active locomotion/gun tasks and fights `TASK_GO_STRAIGHT_TO_COORD`. |
| **P3** | **Singleton protagonist collision in shared story saves** | Both worlds load the same story save containing one Jason (`0x072B3FF4`) and one Lucia (`0xD058819F`). When Host switches to Jason (`coop-mod.log:58-65`), the mod first spawns a generic clone ped, waits for Joiner's character-lock retry, then tears down and re-claims persistent Lucia. | Body swapping, duplicate Jasons during transitions, `p2_rebuilds` churn, and parked-ped invisibility/collision glitches when switching back and forth. |
| **P4** | **Story scripts and companion schedules remain active** | Running inside a hijacked story thread (`id=7`) means ambient story scripts, safehouse managers, and switch-wheel controllers still treat Jason/Lucia as single-player actors. | Protagonist puppet randomly stops obeying sync, vanishes, or soft-locks character switching if disconnected mid-lockdown. |

---

### 2. Why Sync Is Choppy (Even on Other Player's Movement)

| # | Root Cause | Concrete Evidence (Code / Binary / Log) | Visible In-Game Effect |
|---|---|---|---|
| **M1** | **Self-inflicted 8–14 ms worker-thread quantization jitter** | `engine.rs:682,1139` stamps `capture_ms` on the game thread and queues `LocalFrame` in `SharedBridge`. `lib.rs:753,1273` drains and sends only on a `>= 16 ms` tick inside a loop calling `thread::sleep(5 ms)` (which sleeps **15.6 ms** at Windows' default timer resolution without `timeBeginPeriod(1)`). In `coop-mod.log`, jitter sits at `1.5–3.4 ms` during loading (when idle packets bypass `engine.rs`), then instantly jumps to **`8.0–14.2 ms`** the moment gameplay starts (line 49) despite steady 16 ms RTT. | Adds 20–35 ms of unnecessary playout delay (`jitter_ms * 2.5`) and makes smooth movement arrive in uneven bursts. |
| **M2** | **Broken jitter buffer math, 75% fake extrapolation, and 154 ms playout spikes** | (a) During loading (`t=36.9s..172.8s`), `lib.rs:863-871` emits fresh `state_seq`/`tick_ms` idle packets every `250 ms` (`> MAX_LEARNED_INTERVAL_MS = 200 ms`), leaving `delay=68 ms` while game frames sample at 37 FPS → **75.6% extrapolation** (~3,787 poisoned extrapolations). (b) `PlayoutBuffer::clear()` (`jitter.rs:117-127`) never resets counters (`coop-mod.log:125` shows `ext=34.2%` on `rx=1` after reconnect!). (c) `effective_delay_ms()` (`jitter.rs:106-110`) jumps discontinuously to **154 ms** (`coop-mod.log:53`) because `peak_interval_ms` attacks at 45% and decays at 4% when Joiner's emulated FPS dips to 15–20 FPS (`peer_send=67ms`). (d) Instant downward `offset_ms` ratchet (`jitter.rs:188`) snaps the playout clock forward on any fast packet, immediately starving the buffer. (e) `measured_velocity()` (`jitter.rs:298-310`) overwrites RAGE's true physics velocity with uncapped finite differences (up to 7,250 m/s!). | P2 alternates between lagging behind, rubber-banding forward during sudden delay jumps, and extrapolating wildly during frame hitches. |
| **M3** | **`TASK_GO_STRAIGHT_TO_COORD` fighting `SET_ENTITY_VELOCITY`** | `engine.rs:2631-2710` re-issues `TASK_GO_STRAIGHT_TO_COORD` every 6 frames (~160 ms) to a projected carrot AND simultaneously calls `SET_ENTITY_VELOCITY` whenever `dist_xy > 0.55 m`. On stop (`engine.rs:2713`), it calls `CLEAR_PED_TASKS_IMMEDIATELY` (hard pop to idle) and uses a non-`dt`-scaled fixed heading lerp (`0.28`). | Ice-skating feet, stuttery stride restarts every 6 frames, harsh snap-to-idle pops, and framerate-dependent turn speed. |
| **M4** | **Host `SaveServer` freezes the live gameplay network thread** | `lib.rs:663` runs `SaveServer::handle()` synchronously inside the UDP receive loop; `savesync.rs:144-158` reads the save directory at least twice with `thread::sleep(150 ms)` between reads (150–600+ ms freeze). UPnP setup/renewal (`lib.rs:157,1256`) also blocks the same thread for 1.6–3.0 s. | Multi-hundred-millisecond network stalls whenever a peer probes or UPnP renews. |
| **M5** | **Missing 2D movement & animation state** | Only scalar `speed`, `heading`, and coarse flags are replicated. No 2D strafing velocity, no climb/vault/ladder/cover/swim/enter-vehicle animations, and `FLAG_RAGDOLL` (`engine.rs:788`) is captured but **never read anywhere on the receiver**. | P2 slides sideways without strafe animations, pops in/out of cars, and stays standing upright while ragdolled on their own screen. |

---

### 3. Why Vehicle Sync Is Horrendous & Only Spawns a Car After Someone Enters It

| # | Root Cause | Concrete Evidence (Code / Binary / Log) | Visible In-Game Effect |
|---|---|---|---|
| **V1** | **Joiner stray-ambient culler is a 100% NO-OP (binary proof!)** | Disassembly of `DELETE_VEHICLE` (`0x01D291E0`) and `DELETE_PED` (`0x01A232E0`) proves both natives verify that the entity has a `CScriptEntityExtension` (`0x04E8F430`) whose owning script handler equals the current thread's `CGameScriptHandler` (`0x00A54D90`). If not, **they silently return without deleting anything**. `world_sync.rs:1875,1894` calls `delete_vehicle`/`delete_ped` **without** calling `SET_ENTITY_AS_MISSION_ENTITY` first! | Joiner **never deletes a single local ambient car or NPC**. Both clients keep completely different streets full of un-synced local cars. |
| **V2** | **Hard 14-vehicle cap + AOI scan starvation** | `world_sync.rs:1579` runs `enum_vehicles_in_radius` **only when `self.vehicles.len() < 14`**, while eviction (`world_sync.rs:2351`) waits until cars exceed **`185 m`**. Once any 14 parked/passing cars fill the registry, Host stops scanning forever—ignoring cars 5 meters in front of both players! Only when a player physically gets into a car (`ensure_local_vehicle_registered`, `world_sync.rs:1306`) does it force-register, send `VehicleClaimRequest` / 60 Hz `VehicleState`, and get prioritized by the other client's spawner (`world_sync.rs:1965`). | **Directly explains the exact reported symptom:** players do not see the same car on the street until one player climbs into a car, which forces the other client to spawn a brand-new copy on top of the street! |
| **V3** | **Split vehicle jitter buffers fighting each other** | `lib.rs:1522-1528` pushes incoming `Packet::VehicleState` into **both** legacy `veh_jitter` (sampled by `engine.rs:646` for `sync_player2` seating) and `inbound_world.vehicle_states` (sampled by `world_sync.rs:2098` via a separate per-vehicle `VehicleJitterBuffer`). | P2's seating/visibility logic and the car's actual physics position run on two desynchronized timelines. |
| **V4** | **Script-thread Euler + Velocity PD fighting multi-substep `CVehicle` physics** | `apply_vehicle_physics` (`world_sync.rs:2607-2720`) runs once per rendered frame (28–45 Hz) against multi-substep `phCollider` physics, uses Euler angle lerp (gimbal artifacts) instead of quaternion SLERP, uses linear jitter-buffer interpolation instead of Cubic Hermite, transmits **zero** throttle/brake/handbrake/RPM/wheel/door/color/damage state, and lets seated NPC puppets trigger idle braking between ticks. | Violent jitter, bouncy suspension, sliding/stuttering corners, mismatched paint colors, missing door animations, and camera shake when riding as passenger. |
| **V5** | **Unreliable lease handoff & instant exit drop** | `VehicleClaimRequest` / `VehicleLeaseUpdate` use fire-and-forget UDP with 30–45 frame (0.8–1.5 s) retries. Stepping out of a car drops the driver lease on frame 0 (`world_sync.rs:1205-1220`) with zero coast-down grace window. | Entering/stealing cars lags or fights ownership; exiting a rolling car causes it to snap backward to Host's stale position. |
| **V6** | **2-slot async vehicle spawner bottleneck** | `world_sync.rs:166` allows only 2 concurrent async vehicle spawns (`VI_CREATE_VEHICLE_ASYNC`). At highway speeds, model streaming + 2-slot queuing falls seconds behind traffic. | Traffic cars pop in late or never spawn before moving out of range. |

---

### 4. Why NPCs Do Not Sync

1. **Same `DELETE_PED` mission-entity NO-OP (`0x01A232E0`)**: `joiner_cull_stray_ambient` (`world_sync.rs:1894`) never deletes Joiner's local street NPCs because it never calls `SET_ENTITY_AS_MISSION_ENTITY` first.
2. **16-ped hard cap starved by vehicle drivers**: `MAX_SYNCED_PEDS = 16` (`world_sync.rs:34`) stops scanning once full (`world_sync.rs:1598`) until peds drift `> 125 m`. Because `world_sync.rs:1664-1688` registers drivers of the 14 synced cars into the same 16-ped pool, almost zero slots remain for sidewalk pedestrians or cops.
3. **Zero interpolation / jitter buffer on `SyncedPed`**: `world_sync.rs:1005-1009, 2141-2315` overwrites `p.state` directly on every batch arrival (no ring buffer, no velocity blending) and nudges peds every 10 frames via `TASK_GO_STRAIGHT_TO_COORD`.
4. **No appearance/variation or scenario sync**: Mirrored NPCs spawn with random clothing/faces and no scenario posture (sitting, leaning, talking, fleeing, ragdolling).

---

### 5. Why Shooting, Cops, and Fighting Do Not Sync

#### Shooting
- **Missing weapon grant before equip**: P2 only receives `give_basic_weapon_loadout` (loadout 0) at spawn (`engine.rs:2176`). Whenever P1 switches to any other firearm, `SET_CURRENT_PED_WEAPON(p2_ped, rp.weapon_hash)` silently fails because the puppet doesn't own the gun.
- **Broken `TASK_GUN_AT_COORD` puppet firing**: `engine.rs:2593` calls `TASK_GUN_AT_COORD` with `gun_flags = 0` and hardcoded `firingPattern = -1` (`0x044E94A0`) on a ped locked down by `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(1)` + `LOCK_PERSCHAR_AI` + `DISABLE_PERSCHAR_AI`.
- **40 m camera-ray parallax & missing drive-by shooting**: `compute_camera_aim_target(40.0)` (`natives.rs:902`) projects 40 m without a raycast hit check (so aiming at anything 3–15 m away points wildly off-target from the gun muzzle). When `p2_in_veh == true` (`engine.rs:2467-2517`), aiming and firing are **skipped entirely**.
- **Zero bullet/projectile/explosion/PvP replication**: No shots, tracers, projectiles, throwables, fire, or explosions are sent as reliable events. `p2_ped` is permanently `SET_ENTITY_INVINCIBLE(true)` (`engine.rs:2414`). NPC/vehicle damage is detected only by polling `cur_hp + 25 < last_reported_health` (`world_sync.rs:2166`) and sent as a **single unreliable `WorldEvent::EntityDamage`** that merely calls `SET_ENTITY_HEALTH` on Host—producing zero bullet impacts, zero ragdoll force, zero headshots, and dropped kills on UDP packet loss.

#### Cops & Wanted Level
- **`PED_FLAG_COP` is literally dead code**: Imported at `world_sync.rs:23` and checked for spawner priority at `world_sync.rs:2041`, **Host never sets `PED_FLAG_COP` anywhere in the codebase** (`world_sync.rs:1818, 2509-2560`).
- **Starved cop units + disabled Joiner dispatch**: Joiner calls `SET_CREATE_RANDOM_COPS(0)` every frame (`world_sync.rs:453`), preventing local police spawns, while Host's 14-car / 16-ped budget is already full of stale ambient traffic/drivers so Host's pursuing police cruisers, officers, SWAT, and choppers never replicate!
- **Fake cop targeting & broken Joiner crimes**: Even when a cop mirrors onto Joiner, `harden_mirrored_world_ped` disables its AI and `world_sync.rs:2538-2551` blindly aims at whichever player is closer. Meanwhile, Joiner's wanted escalation (`world_sync.rs:1115`) waits for Joiner's *own* local wanted level to rise—which rarely happens when local witnesses/cops are suppressed.

#### Fighting / Melee
- **0% implemented**: Zero melee flags in `PlayerState` or `NetPedState`, zero melee/combat natives in `natives.rs`, zero melee animation/swing/grapple/block/dodge/tackle sync. When unarmed (`WEAPON_UNARMED = 0xA2719263`), `engine.rs:2595` literally just calls `task_turn_ped_to_face_coord`. `FLAG_RAGDOLL` is never applied on the remote client.

---

### 6. Why Session Joining & Launcher Integration Are Fragile

- **Zero reliable transport channel**: `PeerSaveRestore` is sent **once** on the first `Hello` while Joiner is still on the loading screen (`lib.rs:1348-1365`)—if dropped, Joiner times out after 8 s and overwrites Host's save. `CashTransfer` has an ACK handler (`lib.rs:1634`) but **zero retransmission**. `WorldEvent`, `NameUpdate`, and `Disconnect` are fire-and-forget. `packet.rs:679` forgets to exempt `Welcome`/`SaveInfo` from strict version checks, breaking version-mismatch error reporting.
- **No NAT traversal beyond fragile UPnP**: Zero STUN, zero ICE/UDP hole-punching, zero relay fallback. Fails completely on CGNAT (`100.64.0.0/10`), double NAT, VPN default routes (`detect_local_ipv4` picks the VPN adapter), or routers with UPnP disabled. Weak hardcoded default token `coop-dev-1234` and unconditional `SocketAddr` overwrite on `Hello` (`lib.rs:1348`).
- **Split-brain, broken launcher**:
  - The deployed 904 KB `GTA6-Coop-Launcher.exe` is an old PowerShell stub; the new 18 MB Rust `egui` `coop-launcher` (`tools\coop-src\crates\coop-launcher\src\main.rs`) calls non-existent flags (`-Mode`, `-FixAll`, `-UpdateLarp`) on `bin\gta6-launcher.ps1` (which was deleted in commit `b8ac8aa`).
  - `coop-launcher` hardcodes `"YOUR_EXTERNAL_IP:27960|token"` in `copy_invite()` (`main.rs:1930`), sends unhandled IPC verbs (`set_net_active`, `log_status`) to `coop-cmd.txt` with clobbering `fs::write`, runs non-elevated firewall commands, runs local `clone-save.ps1` on the `"Use Host Save"` button, and writes extra keys to `options.ini` that break Singleplayer `bin\launch.ps1`.
  - Host-first timing deadlock: Host must boot the entire game before getting an invite IP, and Joiner connects immediately on boot (~135 s before entering the world).

---

## Part II — Language & Tech Stack Evaluation (Should We Switch Languages?)

### Honest Assessment: Why Pure Rust Hurts Inside the Game DLL

Rust was a great choice for memory-safe packet parsing and a standalone launcher, **but inside an injected RAGE 9 reverse-engineering DLL it introduces heavy friction**:
- You already had to drop into **`seh.c` (350 lines of raw C)** just to get MSVC `__try / __except` SEH, 16-byte aligned `RageVec4C`, raw pointer arithmetic, and `__fastcall` vtable invocations.
- Overcoming the sync ceiling requires **direct C++ engine integration**: mapping RAGE 9 classes (`CEntity`, `CPed`, `CVehicle`, `phCollider`, `fwPool<T>`, `scrThread`, `CTaskTree`, `CWeaponManager`), installing inline and mid-function hooks (SafetyHook), hooking physics substeps and combat/damage events, and rendering a real in-process DX12/host Dear ImGui overlay instead of a laggy Win32 GDI topmost popup.

### Stack Comparison Matrix

| Criterion | Pure Rust (Current) | **Pure C++20/23 (Recommended for 1-Language Simplicity)** | **Hybrid: C++20 Core DLL + Rust Launcher/Relay (Recommended Best-of-Both)** | C# / .NET |
|---|---|---|---|---|
| **MSVC SEH (`__try/__except`)** | Requires separate `.c` FFI files (`seh.c`) | **Native inline everywhere** | **Native inline in DLL** | Poor / unsafe for engine crashes |
| **RAGE 9 Structs, Vtables & `offsetof` Layouts** | Painful (`#[repr(C)]`, raw ptrs, manual padding) | **1:1 match with Rockstar's C++ engine** | **1:1 match in DLL** | Unsuitable (marshaling overhead) |
| **Inline / Mid-Function Engine Hooking** | Minimal (`minhook-sys` only) | **Best-in-class (`SafetyHook` + `Zydis`)** | **Best-in-class (`SafetyHook` + `Zydis`)** | Cannot cleanly hook hot C++ paths |
| **Networking (NAT Punch + Relay + Reliable/Unreliable)** | Excellent (`iroh`, `quinn`, `tokio`) | **Excellent (`Valve GameNetworkingSockets` or `EOS SDK`)** | **Excellent (`GNS`/`EOS` in DLL OR `iroh` staticlib)** | Good, but adds CLR bloat |
| **In-Game Overlay UI** | Hand-rolled Win32 GDI (`overlay.rs`, 2,000 lines) | **Dear ImGui (DX12 / Win32)** | **Dear ImGui in DLL; `egui`/Tauri in Launcher** | Heavy |
| **Incremental Rebuild Speed (RE Iteration)** | Slow (LTO / crate graph rebuilds) | **Fast (2–5 s MSVC / Clang-CL)** | **Fast (2–5 s DLL rebuilds)** | Fast, but CLR unload issues inside `larp` |
| **Compatibility with `larp.exe`** | Works (`LoadLibraryW`) | **Works natively (`LoadLibraryW`, zero runtime deps with `/MT`)** | **Works natively** | High risk of TLS/GC conflict with `larp` HLE |

### Concrete Stack Recommendation

**Recommended Architecture: Hybrid C++20 Core DLL + Rust Launcher/Tooling** *(or **Pure C++20** if you want a single CMake toolchain)*:

1. **In-Game Engine DLL (`mods\gta6coop.dll`) — C++20 (MSVC v143 / Clang-CL, statically linked `/MT`)**:
   - **Hooking:** [`SafetyHook`](https://github.com/cursey/safetyhook) (thread-safe inline + mid-function hooks with Zydis disassembler; vastly safer than raw MinHook when hooking hot RAGE 9 functions).
   - **Networking (inside DLL):** [`Valve GameNetworkingSockets`](https://github.com/ValveSoftware/GameNetworkingSockets) *(BSD-3, C++, gives reliable + unreliable lanes, fragmentation, congestion control, AES-GCM encryption, ICE/STUN/TURN)* **OR** **Epic Online Services (EOS) SDK P2P** *(free zero-server-cost NAT punchthrough + global relays + lobby codes)*.
   - **Overlay UI:** **Dear ImGui** (clean menu, live netgraph, entity inspector, developer RE console—either hooked into `larp-gpu`'s host DXGI swapchain `Present` or rendered via a lightweight DirectComposition/DX11 overlay window with zero GDI flicker).
   - **Serialization:** Compact hand-written bit-packed binary codec (with explicit bounds checking & NaN/Inf rejection—quantized ints/smallest-three quaternions cut bandwidth by 60–75%).
2. **Standalone Launcher (`GTA6-Coop-Launcher.exe`) + Optional Relay — Rust (`eframe`/`egui` or Tauri)**:
   - Launches `bin\larp.exe` **directly** (zero PowerShell scripts!).
   - Talks to `gta6coop.dll` over a **Windows Named Pipe (`\\.\pipe\gta6coop_v2`)** with length-prefixed JSON/binary RPC (zero `coop-cmd.txt` race conditions!).
   - Handles compressed delta save sync (`zstd`), lobby creation/joining *before* game boot, `larp` auto-updates, and isolated `coop-options.ini` (never corrupting Singleplayer `options.ini`!).

---

## Part III — Better Session Joining & Networking Integration

### 1. Kill Manual `IP:PORT | token` & Fragile UPnP Forever

Replace raw IPv4 UDP + manual UPnP with a **Lobby-Code Join Flow** (e.g., Host clicks **Create Lobby** → gets short code **`VICE-4829`** → Friend pastes **`VICE-4829`** → instant connection regardless of CGNAT, double NAT, VPNs, or Windows Firewall):

| Approach | How It Works | Pros | Cons / Trade-offs |
|---|---|---|---|
| **Option A: Epic Online Services (EOS) P2P + Lobbies** *(Best UX, \$0 Cost)* | Free EOS Developer App (no Epic Store/launcher required; anonymous DeviceID login or Epic login). EOS provides Lobby discovery by 6-char code, ICE/STUN UDP hole punching, and **free global relay servers** when direct P2P fails. | Zero port forwarding, zero firewall headaches, zero hosting cost, works behind CGNAT/double-NAT, supports 2–16 players & join-in-progress natively. | External dependency on EOS SDK + Developer Portal app ID (must follow EOS terms). |
| **Option B: Valve GameNetworkingSockets (GNS) + Tiny Self-Hosted Signaling/TURN** *(Best Independence)* | GNS handles reliable/unreliable lanes, encryption, congestion, and ICE. A tiny ~200-line Rust WebSocket signaling server (e.g., on Fly.io / Railway / VPS, \$0–\$5/mo) maps `VICE-4829` → ICE SDP candidates + optional `coturn` / DERP relay fallback; plus **LAN UDP broadcast** for zero-internet local co-op. | 100% open-source & self-owned, zero third-party account/SDK lock-in, works offline on LAN, direct P2P whenever possible with automatic relay fallback. | Requires running a tiny signaling/relay server for WAN CGNAT fallback. |
| **Option C: Rust `iroh` (QUIC + Magic Relays) linked as static lib** | Embed `iroh` inside a Rust `coop_net.lib` linked into the C++20 DLL. Peer IDs / short tickets connect over QUIC + automatic hole-punching + public/self-hosted DERP relays. | Zero NAT config, TLS 1.3 encrypted, built-in multistream (control stream + save stream + unreliable datagrams for 60 Hz state!). | Requires C↔Rust FFI boundary inside DLL; QUIC datagrams have slightly higher header overhead than GNS. |

**Recommendation:** **Option B (GNS + tiny self-hosted Rust signaling/TURN + LAN auto-discovery)** for full independence and native C++ integration, OR **Option A (EOS P2P)** if you want zero infrastructure maintenance and instant global relays out of the box.

### 2. Dual-Channel Transport Design (Mandatory)

Never mix state snapshots and critical events on one fire-and-forget UDP path:

| Channel | Delivery Mode | Used For |
|---|---|---|
| **Ch 0 — Control & Lifecycle** | Reliable Ordered | Handshake, version + binary hash verification, player join/leave, character slot assignment, kick/disconnect, ping/clock sync. |
| **Ch 1 — World Events & Authority** | Reliable Ordered | `VehicleClaim` / `VehicleLeaseGrant` / `VehicleSeatChange`, `WeaponFireEvent`, `MeleeSwingEvent`, `ExplosionEvent`, `EntityDamageEvent`, `CrimeEvent`, `WantedStateUpdate`, `WardrobeSync`, `CashTransfer`, `PeerSaveRestore`. |
| **Ch 2 — Fast State (60 Hz)** | Unreliable Unsequenced (drop-older) | Local player movement/aim/animation state, locally-driven vehicle physics + inputs. |
| **Ch 3 — World AOI Batches (10–20 Hz)** | Unreliable Delta-Compressed | Host-authoritative dynamic vehicle & ped batches (tiered by distance & priority). |
| **Ch 4 — Bulk Transfer** | Reliable Stream (rate-limited) | `zstd`-compressed Host story-save delta sync (runs on a dedicated background worker—**never blocks gameplay packets**!). |

### 3. Seamless Join-In-Progress & Pre-Launch Flow

```mermaid
sequenceDiagram
    participant HL as Host Launcher
    participant HG as Host Game (larp + gta6coop.dll)
    participant SIG as Lobby Broker / Signaling (or EOS)
    participant JL as Joiner Launcher
    participant JG as Joiner Game (larp + gta6coop.dll)

    HL->>SIG: Create Lobby (save_hash, build_ts=0x6AF783D4, protocol=v5)
    SIG-->>HL: Lobby Code "VICE-4829"
    HL->>HG: Launch bin\larp.exe directly (env: LARP_DATA_DIR=data-coop, pipe ready)
    HG-->>HL: Named Pipe: WorldReady(pos, char, save_hash)

    Note over JL: Friend enters "VICE-4829" in Joiner Launcher
    JL->>SIG: Join Lobby "VICE-4829"
    SIG-->>JL: ICE Candidates / Relay Ticket + Host save_hash
    alt Joiner save_hash != Host save_hash
        JL->>HG: Ch 4 Background Stream: Request zstd Save Delta
        HG-->>JL: Streamed Save Archive (async thread, 0ms game stutter)
        JL->>JL: Atomic install into data-coop\ (keeping local Settings)
    end
    JL->>JG: Launch bin\larp.exe directly with lobby ticket in env/pipe
    Note over JG: Loads into Vice City silently (NO premature connect spam!)
    JG->>JG: Wait until WorldReady (player ped valid + camera faded in)
    JG->>HG: Ch 0 Reliable Hello (verified build hash, name)
    HG-->>JG: Ch 1 Reliable WorldBootstrap (PeerSaveRestore, Clock, Weather, Wanted, Active Vehicles/Peds, Assigned Avatar)
    Note over HG,JG: Live 60Hz Co-op Active — Instant Spawn, Zero Loading Extrapolation!
```

---

## Part IV — Ground-Up Engine Rebuild Architecture (Overcoming Every Sync Hurdle)

### 1. Execution & Hooking Architecture (Escape the Hijacked Thread Trap)

**What to tear out:** Detouring `PLAYER_PED_ID` and piggybacking on whichever random story script thread (`id=7`) happened to call it most during the first 60 frames.

**How to rebuild it:**
1. **Dedicated Script Execution Context**:
   - Reverse-engineer RAGE 9's script thread scheduler (`scrThread::UpdateAll` / `GtaThread::Run` — discoverable directly from `GET_ID_OF_THIS_THREAD` `0x9410_969F_AAAD_A3CB` and `0x04F61F30` thread-lookup callers) and either:
     - **Spawn/register our own permanent lightweight `GtaThread`** (with its own `CGameScriptHandler` so all entities/blips/resources created by our mod are owned strictly by `gta6coop`, never colliding with story scripts!), **OR**
     - Hook the main per-frame script tick dispatch (`scrThread::UpdateAll` epilogue on the main game thread) while temporarily binding a dedicated `CGameScriptHandler` / TLS script context for our native calls.
2. **Event-Driven Engine Hooks (via `SafetyHook`)**:
   - **Network Thread (`timeBeginPeriod(1)`)**: Driven by an OS event/condition variable signaled immediately when the game thread commits a local frame (eliminates the 5–16 ms sleep quantization jitter completely!).
   - **Weapon Fire & Projectile Hook**: Detour RAGE 9's weapon firing / `Wpn_LOC_Projectile` (`0x05B20870`) / bullet trace dispatch so every shot emits a reliable `WeaponFireEvent` on the exact frame it fires.
   - **Damage & Hit-Reaction Hook**: Detour `CPed::ApplyDamage` / `ExplosionPedDamageBuffer` (`0x02511AB0`) so bullets, melee hits, vehicle rams, and explosions capture `{ attacker, victim, bone, damage, weapon_hash, force_vec, fatal }` immediately—zero HP polling!
   - **Melee Hook**: Detour `WpnMelee` (`0x02635A40`) / melee strike trigger to capture punches, kicks, grapples, blocks, and melee swings in real time.
   - **Population / Dispatch Gate Hook**: Hook ambient population & police dispatch spawn gates (`Dispatch` `0x01ACD010`/`0x0243A460`) on the Joiner so non-authoritative ambient traffic/peds/cops are cleanly blocked at creation instead of spawning and failing to delete.
   - **Physics Pre-Step Hook (Stretch/Phase 4 Upgrade)**: Hook `CVehicle` / `phCollider` pre-step so vehicle NetBlender runs at full physics rate instead of 30 Hz script rate.

---

### 2. Protagonist & Player Avatar Sync (Zero AI Takeover, Zero State-7 Corruption)

**Core Architectural Shift — Detached Protagonist Clones (The FiveM / RAGE:MP Pattern):**
Stop trying to puppet the single-player story's live `CPersistentCharacter` object for Player 2.

1. **Local Player (P1):** Plays normally as their chosen protagonist (Jason or Lucia) or custom ped.
2. **Unused Story Protagonist Suppression:** On session start, pause the *other* story `CPersistentCharacter`'s autonomous schedule (`PAUSE_PERSCHAR_SCHEDULE`) and cleanly despawn it once (`FORCE_DESPAWN_PERSCHAR`) so the AI story partner doesn't wander around Vice City creating a duplicate Jason/Lucia. **NEVER call `WARP_PERSCHAR_POSITION` in a loop!**
3. **Remote Player(s) (P2..PN) as Dedicated Clone Peds:**
   - Spawn P2 via `VI_CREATE_PED_ASYNC` using Jason's or Lucia's actual ped model hash (or whatever custom NPC model P2 is using), owned by our mod's script handler.
   - **Appearance & Wardrobe Replication:** Replicate P2's exact appearance onto the clone ped by reading P1's live ped component variations / wardrobe drawables & textures (or cloning equipped wardrobe GUID items into the clone ped's ped variation/inventory table) instead of relying on `CPersistentCharacter` rebuild cycles.
   - **Hardening the Clone Ped:** Because it is NOT a `CPersistentCharacter`, zero story scripts, zero safehouse schedules, and zero switch-wheel controllers know it exists! Standard `SET_ENTITY_AS_MISSION_ENTITY` + `SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(1)` + `SET_PED_FLEE_ATTRIBUTES(0,0)` + `SET_PED_CONFIG_FLAG` completely locks it down with zero fighting.
   - **Huge Bonus:** Works seamlessly even if **both players want to play Jason** (or Lucia), never triggers `p2_rebuilds` ping-pong, never soft-locks story character switching, and scales cleanly to **4–8+ players**.

*(Fallback note: If clothing mesh data on Jason/Lucia proves strictly coupled to `CPersistentCharacter` inventory in RAGE 9 and cannot be copied onto a normal ped initially, keep `CPersistentCharacter` ONLY as an interim Phase 3 option—with `WARP_PERSCHAR_POSITION` removed from the 30-frame loop, `RELEASE_PERSCHAR_OWNERSHIP` removed from the watchdog, and a direct SafetyHook on `CPersistentCharacter::UpdateSchedule` to keep it permanently passive.)*

---

### 3. Smooth Player Movement, Playout Clock & Animation Sync

#### A. Next-Gen Playout Buffer (`NetClock` + Hermite + Quaternion SLERP)
- **Continuous Clock-Skew Filter (No Downward Ratchet):** Maintain `clock_offset_ms` with a symmetric slow EWMA (`alpha = 0.005`, deadband `±2 ms`) after an initial 5-sample median lock.
- **Smooth Time-Warping Playout Delay:** Target delay = `clamp(p95_send_interval * 1.15 + jitter_ewma * 2.0, 35 ms, 120 ms)`. Never snap `playout_time` discontinuously—slew `playout_rate` gently between `0.97×` and `1.03×` so changes in latency are completely invisible!
- **Cubic Hermite Spline Interpolation:** Interpolate position with cubic Hermite curves using RAGE's exact `GET_ENTITY_SPEED_VECTOR` velocity tangents (`p0, v0, p1, v1, dt`)—never overwrite physics velocity with noisy finite differences!
- **Quaternion Orientation (Smallest-Three 6-Byte Packing):** Read rotation directly from `CEntity+0x40..0x6F` (verified in `GET_ENTITY_ROTATION` `0x01B4F0E1`) as a unit quaternion, pack to 6 bytes, and **SLERP** on the receiver.
- **Zero Loading-Screen Poisoning:** Do not stream `PlayerState` until `WorldReady == true`; reset all buffer counters cleanly in `clear()`.

#### B. Full Ped Locomotion & Animation State Machine
Replace scalar `speed` + fighting `SET_ENTITY_VELOCITY` with structured locomotion replication:
- **Packet Payload (`PlayerFastState`, ~46 bytes quantized):**
  - `pos[3]` (`f32`), `vel[3]` (`i16` cm/s), `quat` (`6 B` smallest-three), `local_move_xy[2]` (`i8` normalized strafe/forward), `aim_pitch`/`aim_yaw` (`i16`), `aim_hit_pos[3]` (quantized delta or `f32`), `posture_state` (`u8`: Idle, Walk, Jog, Sprint, Crouch, Cover, Jump, Fall, Climb, Vault, Swim, Ragdoll, EnteringVeh, Seated, ExitingVeh, Melee, Dead), `action_flags` (`u16`: aiming, firing, reloading, sprinting, stealth, driveby), `weapon_hash` (`u32`), `veh_net_id` (`u16`), `seat_idx` (`i8`).
- **Root-Motion-Friendly On-Foot Driver:**
  - **Normal Movement:** Drive ped via `TASK_GO_STRAIGHT_TO_COORD` (or RAGE 9's direct `CPedMotionData` desired move-blend vector `(x, y)`!) with **smooth error correction** (`<= 1.5 m/s` gentle spring only when drift `> 0.35 m`, NEVER overwriting the ped's full velocity vector every frame while walking!).
  - **Smooth Idle Transition:** Switch to `TASK_STAND_STILL` + `dt`-scaled heading blend instead of `CLEAR_PED_TASKS_IMMEDIATELY` (eliminates harsh snap-to-idle pops).
  - **Airborne / Ragdoll:** When `posture == Ragdoll`, actually invoke RAGE 9's `SET_PED_TO_RAGDOLL` + sync root velocity/pelvis position! When jumping/falling/climbing/vaulting, replicate the actual action trigger/anim clip!
  - **Vehicle Enter/Exit Animations:** Send reliable `VehicleEnterEvent(veh_net_id, seat, door)` → trigger `TASK_ENTER_VEHICLE` on remote so you watch your friend open the door and get in, only falling back to `SET_PED_INTO_VEHICLE` if the animation doesn't complete within 2.5 s.

---

### 4. Rock-Solid Vehicle Sync (Same Street Cars, Smooth Driving & Shared Rides)

1. **Fix Stray Ambient Culling & Population Gating (Eliminating "Spawn on Enter"):**
   - **Immediate engine fix:** Always call `SET_ENTITY_AS_MISSION_ENTITY(e, 1, 1)` **before** calling `DELETE_VEHICLE` / `DELETE_PED` (verified mandatory in `0x01D291E0` and `0x01A232E0`), AND hook Joiner's ambient vehicle/ped generator so stray entities don't spawn in the first place inside the shared bubble.
2. **Priority-Ranked Dynamic AOI (32–48 Vehicles, Never Starved!):**
   - On every scan (via `QuerySpatialArray` `0x04F8D270` around **all** players), score every discovered vehicle:
     $$\text{Score} = W_{\text{player\_occ}} + W_{\text{police}} + W_{\text{personal}} + \frac{1000}{1 + d_{\min}(\text{players})}$$
   - **Dynamically evict** the lowest-score far vehicle whenever a higher-priority closer vehicle enters the AOI—the 14-vehicle deadlock disappears completely!
   - **Pre-Spawn Before Players Arrive:** Expand async vehicle spawner pool from `2` to **`6–8` concurrent slots** and call `REQUEST_MODEL` the moment a vehicle enters the `140 m` outer ring.
   - **Visual Fidelity on Spawn (Reliable `VehicleCreate` Event):** Send `{ net_id, model_key, primary_color, secondary_color, pearl_color, livery, plate_text, door_flags, window_flags, siren, lights, health }` once reliably on creation so the car parked on the street looks **identical** on both PCs before anyone touches the door!
3. **Single Unified Vehicle Registry + Reliable Lease State Machine:**
   - Delete legacy `veh_jitter` completely—`WorldRegistry` is the **sole owner** of every vehicle and its single `VehiclePlayoutBuffer`.
   - Driver leases transition via **Ch 1 Reliable** messages (`LeaseRequest` → `LeaseGrant(epoch)` → `LeaseRelease`), with a **600 ms post-exit coast-down grace window** so exiting a moving car never snaps it backward.
4. **Physics-Grade Vehicle NetBlender (Driving + Shared Rides):**
   - **Compact 60 Hz Driven Packet (~38 bytes):** `net_id`, `epoch`, `pos[3]`, `vel[3]` (`GET_ENTITY_SPEED_VECTOR`), `quat` (6 B smallest-three), `ang_vel[3]` (`GET_ENTITY_ROTATION_VELOCITY`, `i16`), **`inputs` (`throttle: i8`, `brake: u8`, `handbrake: bool`, `steer: i8`, `gear: u8`, `rpm: u8`)**, `flags` (engine/siren/lights/horn/burnout/dead).
   - **Receiver Physics Integration:**
     1. Sample target `(pos, vel, quat, ang_vel, inputs)` via **Cubic Hermite + Quaternion SLERP**.
     2. Write orientation via quaternion matrix + collider matrix sync (`0x02080950` / `SET_ENTITY_ROTATION(..., false)` — **NEVER `SET_ENTITY_HEADING`**!).
     3. Apply critically-damped PD linear velocity (`SET_ENTITY_VELOCITY`) + angular velocity (direct `phCollider` write!) while applying `steer_bias`, `throttle/brake` lights, siren, and **suppressing idle handbrake** on puppet drivers.
     4. **Passenger Camera Smoothing Mode:** When local player is seated as passenger (`seat >= 0`), use wider soft spring gains + smooth camera-relative blending (and disable hard teleport snaps unless `> 25 m` desync).

---

### 5. World NPC & Traffic Sync + Seamless Split-Bubble Authority

1. **Dynamic Priority Ped AOI (`32–48` Peds, Tiered LOD Rates):**
   - Tier 0 (20 Hz): Peds within 35 m of any player, cops in pursuit, or NPCs actively in combat.
   - Tier 1 (10 Hz): Peds at 35–75 m.
   - Tier 2 (3 Hz): Distant peds at 75–115 m.
   - **Seated Traffic Drivers = 4 Bytes Only:** Drivers/passengers inside synced vehicles do NOT need separate position/velocity updates—just `{ ped_net_id, model_key, variation_seed, veh_net_id, seat_idx, health, flags }`!
2. **Per-Ped Playout Buffer:** Every mirrored ped gets a lightweight 4-snapshot interpolation ring buffer (position Hermite + heading lerp), eliminating teleporting/jittery NPCs.
3. **Appearance & Reaction Sync:** Sync a compact ped variation seed/component table on reliable `PedCreate` + sync ragdoll, fleeing, hands-up, and combat states.
4. **Nearest-Player / Split-Bubble Authority (When Players Drive Apart):**
   - **Merged Bubble (`dist(P1, P2) < 180 m`):** Host simulates ambient traffic/peds around both players; Joiner suppresses local ambient spawns and mirrors Host cleanly.
   - **Split Bubble (`dist(P1, P2) > 220 m`, 40 m hysteresis):** Instead of leaving Joiner in a ghost town, Joiner temporarily takes authority over entities spawned in Joiner's own bubble (allocating IDs from Joiner's disjoint ID range, e.g., `0x8000..0xFFFF`). When players drive back within 180 m, Host seamlessly absorbs or cleanly fades out non-player-touched Joiner ambient entities—just like GTA Online / FiveM OneSync entity migration!

---

### 6. Event-Driven Shooting, Fighting (Melee), Explosions & Damage

| Combat Pillar | Current Broken Approach | Rebuilt Co-op 2.0 Approach |
|---|---|---|
| **Weapon Sync** | Only gives loadout 0; `SET_CURRENT_PED_WEAPON` fails on other guns. | Reliable `WeaponEquipEvent { weapon_hash, components[], ammo }`: automatically grants missing weapon via `GIVE_WEAPON_*` before equipping; supports weapon wheel + pickups. |
| **Aiming & Drive-By** | 40 m blind camera ray (huge parallax); skipped inside vehicles. | Local physics raycast from camera crosshair → exact 3D `aim_hit_pos`; replicated both **on-foot and inside vehicles (drive-by)**! |
| **Shooting & Bullets** | Polls `IS_PED_SHOOTING`, calls `TASK_GUN_AT_COORD(..., flags=0, pattern=-1)` on AI-locked ped. | **Hook `CWeapon::Fire` / `Wpn_LOC_Projectile` (`0x05B20870`)** → emit **Ch 1 Reliable `WeaponFireEvent { shooter_id, weapon_hash, muzzle_pos, hit_pos, hit_entity_id, bone, dmg, force }`**. Remote plays muzzle/audio/recoil + fires visual tracer (`SHOOT_SINGLE_BULLET_BETWEEN_COORDS` with zero local double-damage) and applies authoritative damage/ragdoll impulse to the victim! |
| **Melee & Fighting** | Completely unimplemented (`task_turn_ped_to_face_coord`). | **Hook `WpnMelee` (`0x02635A40`) / `CTaskMelee`** → emit **Ch 1 Reliable `MeleeActionEvent { attacker_id, target_id, move_hash, weapon_hash, hit_pos, bone, dmg, knockback }`**. Remote plays synced melee anim/combat strike + applies stagger/ragdoll impulse to victim! |
| **Explosions, Fire & Throwables** | Completely unimplemented. | **Hook Explosion Manager (`0x02511AB0` / `0x07645488`)** → emit **Ch 1 Reliable `ExplosionEvent { owner_id, type, pos, radius, camera_shake }`** → spawn matching native explosion (`0x03C0E9D0`) on remote; sync throwables (grenades/molotovs) as short-lived synced projectiles. |
| **PvP & Player Damage** | `p2_ped` permanently invincible (`SET_ENTITY_INVINCIBLE(true)`). | Configurable Friendly-Fire toggle: when PvP is ON, damage hits on P2's clone ped emit `PlayerDamageEvent` → P2's own machine applies real health/armour loss + blood/flinch/ragdoll + death/respawn sync! |

---

### 7. Synchronized Cops, Dispatch & Shared Wanted System

1. **Real Cop Identification & Top AOI Priority:**
   - Reverse-engineer `CPed`'s police/law flag or relationship group hash (Cluster 14 & Cluster 21, e.g., around `GET_PED_WANTED_LEVEL` `0x03E885A0` and `Dispatch` `0x01ACD010`) so Host accurately sets **`PED_FLAG_COP`** and **`VEH_FLAG_POLICE`** on every officer, cruiser, SWAT van, and helicopter.
   - Give active police units **Tier-0 AOI priority** (right below player vehicles) so they are never evicted by parked civilian cars.
2. **Suppress Local Joiner Dispatch Without Hiding Wanted Stars:**
   - On Joiner, hook/gate the police **dispatch spawner** (`0x01ACD010`/`0x0243A460`) + keep `SET_CREATE_RANDOM_COPS(0)` so Joiner **never spawns ghost local cops** while still displaying Host's exact synced wanted stars on the HUD (`SET_PED_WANTED_LEVEL`) and radar flashing!
3. **Host Simulates Police Against *Both* Players:**
   - Hook/feed Joiner's crimes (`CrimeEvent`: shooting, killing peds/cops, carjacking, explosions) directly into Host's crime/wanted system (`CrimeReport` `0x03422B70` / `SET_PED_WANTED_LEVEL`) at Joiner's coordinates.
   - Ensure Host's police AI treats P2's clone ped as a valid hostile target (matching Host's wanted faction / hate relationship group!) so Host's cops actively chase, flank, ram, and shoot at **both** P1 and P2—and those exact cops, sirens, bullets, and vehicle chases stream live at 20 Hz to Joiner!

---

## Part V — Step-by-Step Rebuild Plan ("Parts to Do")

Execute these **8 sequential Parts** in order. Every Part has concrete deliverables and a hard verification gate—**do not start the next Part until the current Part's gate passes**.

---

### Part 0 — Clean Repo Scaffolding, Build System & `larp` Launch Contract
**Goal:** Establish a clean, fast-building repository without the split-brain PowerShell/Rust mess, preserving 100% compatibility with official `larp.exe`.

- **Tasks:**
  1. Create a clean workspace layout (e.g., `coop2/`):
     - `coop2/core/` — C++20 CMake project (`gta6coop.dll`, statically linked `/MT`, MSVC v143 / Clang-CL) with `SafetyHook`, `Valve GameNetworkingSockets` (or `EOS SDK`), and `Dear ImGui`.
     - `coop2/launcher/` — Clean standalone Rust `eframe`/`egui` launcher (`GTA6-Coop-Launcher.exe`) that invokes `bin\larp.exe` **directly** (no PowerShell scripts!).
     - `coop2/relay/` — Tiny ~200-line Rust signaling/lobby-code broker (+ LAN mDNS/broadcast discovery).
     - `coop2/tools/` — Keep & extend `rage9_native_inspector.py` for automated binary signature/RVA verification against PE `TimeDateStamp = 0x6AF783D4`.
  2. Enforce `larp` isolation contract in the launcher:
     - Store co-op launcher settings in `mods\coop-launcher.toml` and `mods\coop-options.ini`—**never write unknown keys into Singleplayer `options.ini`** (fixes SP `bin\launch.ps1` crash).
     - Launch `bin\larp.exe run "<game_dir>\game_scarlett_master.exe" --execute -- -skipToIIS` with `LARP_DATA_DIR=data-coop`, `LARP_CACHE_DIR=cache`, `LARP_MOD_PROFILE=coop`.
     - Add explicit Safe Mode toggle (`LARP_NO_MODS=1`) and keep `DllMain` dormant whenever `LARP_MOD_PROFILE` is unset so Singleplayer never activates co-op.
  3. Implement **Named Pipe IPC (`\\.\pipe\gta6coop_v2`)** between `GTA6-Coop-Launcher.exe` and `gta6coop.dll` (bi-directional live status, commands, lobby state, PID liveness—deleting `coop-cmd.txt` and `coop-status.json` polling).
- **Done Gate:** Launching via the new Launcher boots GTA VI through `larp.exe`, loads `mods\gta6coop.dll`, logs PE verification (`0x6AF783D4`), connects the Named Pipe, and shows live FPS/status in the Launcher UI while Singleplayer `launch.ps1` remains 100% untouched.

---

### Part 1 — RAGE 9 Engine SDK, Dedicated Script Context & Reverse-Engineering Layer
**Goal:** Build a rock-solid C++20 RAGE 9 abstraction layer with SEH, dedicated script execution, and verified native/struct tables—replacing the fragile `PLAYER_PED_ID` thread hijack.

- **Tasks:**
  1. Port `.pdata` native scanner + SEH invoker into C++20 (`Rage::NativeTable`), verifying all 6,820 handlers and asserting `TimeDateStamp == 0x6AF783D4` with clean fallback guards.
  2. **Replace random thread hijack (`id=7`):** Disassemble `GET_ID_OF_THIS_THREAD` (`0x9410_969F_AAAD_A3CB`) and thread lookup (`0x04F61F30`) to locate `scrThread::UpdateAll` / `GtaThread::Tick`. Hook it via `SafetyHook` and bind/create a **dedicated `gta6coop` script thread/handler** so all spawned entities belong strictly to our mod.
  3. Define verified C++20 RAGE 9 engine structs (`static_assert` on verified offsets):
     - `Rage::EntityHandle` (16 B), `Rage::CEntity` (`+0x30` type, `+0x40..0x7F` 4×4 matrix w/ 32 m sector encoding, `+0x9C` pool handle), `Rage::CPed`, `Rage::CVehicle`, `Rage::CPersistentCharacter` (`+0x28` schedule, `+0x38` tracker, `+0x48/+0x50` AI tree, `+0xD8` owner priority).
     - `Rage::SpatialGrid` wrapper (`QuerySpatialArray` `0x04F8D270`, `g_VehicleSpatialGrid` `0x0A9EC940`, `g_PedSpatialGrid` `0x0AB72E08`) returning nearest-sorted entity pointers + handles cleanly in C++ with inline `__try / __except`.
  4. Port & upgrade the async spawner (`Rage::AsyncSpawner`) from 2 slots to a **configurable pool (8 vehicle slots + 8 ped slots)** with model pre-warming and reference counting.
  5. **Dedicated RE Sprint (using `rage9_native_inspector.py` on `game_scarlett_master.exe`):** Locate and verify exact native IDs / engine RVAs needed for Parts 3–7:
     - **Ped/Anim/Ragdoll (Cluster 17 & 21):** `SET_PED_TO_RAGDOLL`, `TASK_PLAY_ANIM` / `REQUEST_ANIM_DICT`, `TASK_ENTER_VEHICLE`, `SET_PED_COMPONENT_VARIATION` (or `CPed` variation struct), `IS_PED_POLICE` / relationship group getters & setters.
     - **Vehicle (Cluster 20):** `GET_VEHICLE_COLOURS` / `SET_VEHICLE_COLOURS`, door open/shut/break, `SET_VEHICLE_DOOR_CONTROL`, `CVehicle` throttle/brake/steer/RPM/gear offsets.
     - **Combat/Weapons/World (Cluster 11, 17, 20):** `GIVE_WEAPON_TO_PED`, `SHOOT_SINGLE_BULLET_BETWEEN_COORDS`, raycast shape-test (`START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE`), `ADD_EXPLOSION` (around `0x03C0E9D0`), `Wpn_LOC_Projectile` (`0x05B20870`), `WpnMelee` (`0x02635A40`), `ExplosionPedDamageBuffer` (`0x02511AB0`), `CPed::ApplyDamage`, `Dispatch` (`0x01ACD010`/`0x0243A460`).
  6. Integrate **Dear ImGui** overlay (F5 menu, F9 live telemetry/netgraph, developer entity & native inspector).
- **Done Gate:** In-game debug panel shows our own dedicated script thread ticking every frame, live spatial-grid counts of all nearby vehicles & peds within 120 m, 8-slot async spawn stress-test (spawning & cleanly deleting 16 cars/peds with zero crashes or leaks), and Dear ImGui F5/F9 overlay working cleanly.

---

### Part 2 — Modern Networking, Zero-Config Session Joining & Background Save Sync
**Goal:** Replace raw UDP + UPnP-only + blocking save sync with encrypted, reliable+unreliable transport, Lobby Codes (`VICE-XXXX`), automatic NAT punchthrough/relay, and non-blocking delta save sync.

- **Tasks:**
  1. Integrate **Valve GameNetworkingSockets (GNS)** (or **EOS SDK P2P**) inside `gta6coop.dll` on a dedicated high-priority network thread (`timeBeginPeriod(1)`, condition-variable wake on game frame commit—0 ms sleep quantization!).
  2. Implement the **5-channel protocol (`v5`)** with bit-packed, bounds-checked, NaN-safe binary serialization and explicit `ProtocolVersion + PeTimestamp + GameHash` negotiation on **Ch 0 Reliable**.
  3. Build **Lobby Code Integration** (Signaling/ICE/TURN or EOS Lobbies + LAN auto-discovery):
     - Host creates a lobby code in the Launcher *before* booting the game.
     - Joiner pastes the code → Launcher syncs Host story save via **Ch 4 async `zstd`-compressed delta transfer** (skipping download completely if BLAKE3 hash already matches!) → launches `larp.exe`.
  4. **World-Ready Gated Handshake:** Do **not** stream gameplay packets or send `PeerSaveRestore` until Joiner reports `WorldReady == true` (player ped spawned & fade-in complete). Deliver `PeerSaveRestore`, `CashTransfer`, and `WorldBootstrap` over **Ch 1 Reliable** (zero lost saves/cash!).
  5. Remove all blocking network/UPnP/disk I/O from the gameplay tick thread; add automated multi-peer loopback & packet-loss/jitter simulation tests (5% loss, 40 ms jitter, NAT port rebind).
- **Done Gate:** Two PCs behind different NATs/CGNAT join purely by typing a 6-character code (`VICE-XXXX`), sync story save only when changed in `< 1 s` without stalling Host, survive artificial 5% packet loss + 50 ms jitter with zero lost saves/events, and reconnect cleanly without corrupting stats.

---

### Part 3 — Detached Protagonist Clones, Smooth Movement & Animation Sync
**Goal:** Make on-foot player sync (including Jason & Lucia) buttery smooth at 60 Hz with zero protagonist AI takeovers or choppy movement.

- **Tasks:**
  1. **Detached Protagonist Clone System:**
     - Pause & despawn the unused story `CPersistentCharacter` once on session join (`PAUSE_PERSCHAR_SCHEDULE` + `FORCE_DESPAWN_PERSCHAR`; **permanently ban `WARP_PERSCHAR_POSITION` from any loop!**).
     - Spawn remote player(s) as story-detached clone peds using Jason/Lucia's model + sync their exact wardrobe/variation drawables & textures (Ch 1 Reliable). Support 2–8 players and identical or distinct protagonists.
  2. **Rebuild Playout Engine (`NetClock` + Hermite + Quat SLERP):**
     - Symmetric clock-skew tracker (no downward ratchet), smooth `0.97×..1.03×` playout time-warping (no discontinuous 154 ms spikes), Cubic Hermite position using true `GET_ENTITY_SPEED_VECTOR`, smallest-three Quaternion SLERP, clean stat resets on reconnect.
  3. **Root-Motion-Friendly Locomotion & Posture Sync:**
     - Sync 2D local velocity `(vx, vy)` (walk/jog/sprint/strafe), crouch, jump, fall, climb/vault, swim, ragdoll (`SET_PED_TO_RAGDOLL` + root velocity!), and death/revive.
     - Drive on-foot clones cleanly without fighting root motion (`SET_ENTITY_VELOCITY` used only as a tiny drift bias when airborne/strafing, never overriding walking strides; smooth idle blend-out instead of `CLEAR_PED_TASKS_IMMEDIATELY`).
     - Sync vehicle enter/exit animations via reliable `VehicleEnterEvent` (`TASK_ENTER_VEHICLE` with seat/door index).
- **Done Gate:** Both players play as Jason & Lucia (and test both as Jason!) for 15+ minutes—running, strafing, jumping off ledges, ragdolling, switching outfits, and switching characters—with smooth 60 Hz visual playback (`< 2%` extrapolation on steady connections), zero AI wandering, zero heading snaps, and zero body-swap rebuilds.

---

### Part 4 — World-First Vehicle Sync, Dynamic AOI & Physics NetBlender
**Goal:** Both players see the **exact same cars on the street before anyone enters one**, and driving/riding together feels smooth at 100+ mph.

- **Tasks:**
  1. **Fix Joiner Ambient Suppression & Culling:**
     - Call `SET_ENTITY_AS_MISSION_ENTITY` **before** `DELETE_VEHICLE` for any pre-existing stray car, AND install a SafetyHook on Joiner's ambient vehicle generator so stray cars never spawn inside the shared bubble.
  2. **Dynamic Priority Vehicle AOI (`MAX_VEHICLES = 32..48`):**
     - On every `QuerySpatialArray` (`0x04F8D270`) sweep around all players, rank vehicles by `(player_occupied > police > personal > proximity)` and dynamically evict the lowest-priority far vehicle whenever a closer car enters the bubble.
     - Pre-request models at 140 m and spawn using the 8-slot async spawner so street cars materialize *before* players walk up to them.
     - Send Ch 1 Reliable `VehicleCreate` with exact **paint colors, livery, plate, doors, windows, siren, lights, and health**.
  3. **Single Unified Registry + Reliable Lease State Machine:**
     - One canonical `NetVehicle` table + one `VehiclePlayoutBuffer` per car.
     - Ch 1 Reliable `LeaseRequest` / `LeaseGrant(epoch)` / `LeaseRelease` with a **600 ms post-exit coast-down grace window**.
  4. **Physics-Grade Vehicle NetBlender:**
     - Stream 60 Hz driven cars with quantized `pos`, `vel` (`GET_ENTITY_SPEED_VECTOR`), `quat`, `ang_vel` (`GET_ENTITY_ROTATION_VELOCITY`), and **driver inputs (`throttle`, `brake`, `handbrake`, `steer`, `gear`, `rpm`)**.
     - Apply Cubic Hermite + Quaternion SLERP (`SET_ENTITY_ROTATION(..., false)` / direct collider matrix `0x02080950` — never `SET_ENTITY_HEADING`), critically-damped PD velocity + angular velocity, wheel steering, brake lights, siren, idle-brake suppression on puppet drivers, and dedicated **Passenger Camera Smoothing Mode** when `local_is_passenger`.
- **Done Gate:** Both players walk down a busy Vice City street and point at the exact same parked and moving cars (matching models & colors) *before* entering any of them; either player can enter any street car with zero duplicate spawns; both ride together as driver + passenger at 100+ mph through sharp corners and jumps with smooth camera, wheels, and handoffs.

---

### Part 5 — World NPC & Traffic Population Sync + Split-Bubble Authority
**Goal:** Street crowds, traffic drivers, and pedestrians match on both screens and move smoothly, without leaving distant players in a ghost town.

- **Tasks:**
  1. **Fix Joiner Ambient Ped Culling & Generation:** Call `SET_ENTITY_AS_MISSION_ENTITY` before `DELETE_PED` on stray peds and hook Joiner's ambient/scenario ped spawner inside the merged bubble.
  2. **Dynamic Priority Ped AOI (`MAX_PEDS = 32..48`, Tiered 20/10/3 Hz LOD):**
     - Separate seated vehicle occupants (4-byte attachment `{ veh_net_id, seat_idx }` with zero redundant position bytes) from on-foot peds so traffic drivers never starve sidewalk NPCs or cops!
     - Replicate ped appearance variation seeds on `PedCreate` so NPCs wear matching clothes.
  3. **Per-Ped Playout Buffer:** Attach a lightweight 4-snapshot interpolation buffer to every mirrored ped for smooth walking, running, fleeing, and ragdoll playback.
  4. **Split-Bubble Ownership (`180 m` merge / `220 m` split):** When players drive far apart, allow Joiner to spawn & own local ambient entities under Joiner's disjoint net-ID block (`0x8000..0xFFFF`), cleanly merging back under Host authority when players reunite.
- **Done Gate:** Both players stand on a crowded Vice City sidewalk and see the same pedestrians, traffic drivers, and scenarios moving smoothly in sync; driving 1 km apart keeps both cities populated, and driving back together converges cleanly to one shared world.

---

### Part 6 — Event-Driven Combat: Shooting, Melee Fighting, Explosions & Damage/PvP
**Goal:** Every gunshot, bullet impact, fistfight, grapple, ragdoll, and explosion syncs reliably with real visual/audio/physics feedback.

- **Tasks:**
  1. **Weapon Ownership & Drive-By Aiming:**
     - Sync full weapon changes over Ch 1 Reliable (`GIVE_WEAPON_*` before `SET_CURRENT_PED_WEAPON` + weapon attachments).
     - Replace the 40 m blind camera ray with a real **camera-crosshair LOS raycast** (`aim_hit_pos`) active both **on-foot and during vehicle drive-bys**.
  2. **Hook Weapon Fire & Projectiles (`CWeapon::Fire` / `Wpn_LOC_Projectile` `0x05B20870`):**
     - Emit Ch 1 Reliable `WeaponFireEvent { shooter_id, weapon_hash, muzzle_pos, hit_pos, hit_entity_id, bone, dmg, force }`.
     - Remote triggers real visual muzzle flash, firing animation/task (with verified non-zero `gun_flags` & firing pattern), audio, and visual bullet tracer (`SHOOT_SINGLE_BULLET_BETWEEN_COORDS` with 0 local double-damage).
  3. **Hook Melee & Fighting (`WpnMelee` `0x02635A40` / `CTaskMelee`):**
     - Emit Ch 1 Reliable `MeleeEvent { attacker_id, target_id, move_hash, weapon_hash, hit_pos, bone, dmg, knockback }`.
     - Remote plays matching melee swing/block/dodge anim/task + hit reaction/ragdoll impulse on contact.
  4. **Hook Explosions & Authoritative Damage (`0x02511AB0` / `0x07645488` / `CPed::ApplyDamage`):**
     - Emit Ch 1 Reliable `ExplosionEvent` and `EntityDamageEvent` (replacing unreliable HP polling!).
     - Apply exact bone/headshot damage, knockback/ragdoll impulses, vehicle tire pops/window shatters/explosions, and **toggleable PvP** (mortal P2 clone forwarding hits to P2's client for real HP/armour loss & death/respawn).
- **Done Gate:** Players can have a fistfight, shoot targets side-by-side (on foot and drive-by), blow up cars with grenades/rockets, and watch NPCs ragdoll/die identically on both screens with zero ghost kills or missed shots.

---

### Part 7 — Unified Police, Shared Wanted System, Persistence & Polish
**Goal:** Full shared police chases where cops hunt both players identically, plus reliable persistence and multi-player polish.

- **Tasks:**
  1. **Real Cop Tagging & Tier-0 Priority:** Verify `CPed` police flag/relationship group in `game_scarlett_master.exe` so Host sets `PED_FLAG_COP` & `VEH_FLAG_POLICE` on every officer, cruiser, SWAT unit, and chopper, guaranteeing Tier-0 AOI budget.
  2. **Unified Host-Simulated Police Pursuit:**
     - Block Joiner's local police dispatch spawner (`0x01ACD010`/`0x0243A460`) while keeping Joiner's wanted-star HUD synced from Host (`SET_PED_WANTED_LEVEL`).
     - Route Joiner's `CrimeEvent`s (hooked from `CrimeReport` `0x03422B70` + `EntityDamageEvent`) into Host's wanted engine at Joiner's world position.
     - Register P2's clone ped as a valid wanted/hostile target on Host so Host's police actively pursue, roadblock, and shoot at **both** players, streaming all police units + shots live to Joiner.
  3. **Complete Host-Authoritative Saves & World State:**
     - Reliably persist Joiner's health, armour, full weapon inventory + ammo, cash/bank/stash, wardrobe, personal vehicle, and position on Host + encrypted local Joiner backup.
     - Verify & enable Host-authoritative **Weather** (`GET/SET_WEATHER_TYPE_TRANSITION`) and **Clock** sync over Ch 1 Reliable.
  4. **4–8 Player Scaling & Polish:** Generalize `peer: Option<PeerConnection>` to `std::unordered_map<PeerId, RemotePeer>` (already natural once detached clones & dynamic AOI are in place!), add in-game Dear ImGui lobby browser / player list / blips / voice-or-text chat, and build automated release packaging.
- **Done Gate:** Trigger a 3–5 star police chase initiated by Joiner (shooting a cop or carjacking) → Host escalates wanted level, police cruisers & helicopters swarm and shoot at both P1 and P2 identically on both screens, both can shoot out cop tires/drivers, evade together, and reconnect with 100% of cash, weapons, clothes, health, and cars intact.

---

## Appendix A — Verified `game_scarlett_master.exe` v1.0.2.1 Binary Reference

All addresses below are RVAs relative to mapped `larp-image-b99f876b74d4a77f.dll` base (`ImageBase = 0x140000000`, `TimeDateStamp = 0x6AF783D4`, **6,820** native handlers).

### Key Engine Internals & Globals

| Subsystem | Symbol / Role | Verified RVA / ID | Critical Behavior / Notes |
|---|---|---|---|
| **Script Lock** | Global script spinlock + acquire/release | `0x0AAD44E0` / `0x00004B40` / `0x04D9DAB0` | Acquired by almost all native handlers; TLS thread ID at `gs:[0x58][0]+0x1454`. |
| **Script Ownership** | `GetCurrentScriptHandler` / `GetEntityScriptExt` | `0x00A54D90` / `0x04E8F430` | Checked by `DELETE_VEHICLE` (`0x01D291E0`) & `DELETE_PED` (`0x01A232E0`) — **must own entity (`SET_ENTITY_AS_MISSION_ENTITY`) before deleting!** |
| **Type Resolvers** | `CPed` / `CVehicle` / `CEntity` / `CDynamicEntity` / `CObject` / `fwEntity` / `CPersChar` | `0x0526E340` / `0x00D35050` / `0x00350170` / `0x007BA630` / `0x0133BBD0` / `0x00C51680` / `0x00445600` | JOAAT type hashes via `0x004372D0`: `0x94821659`, `0xF820AAA9`, `0xB1389614`, `0x291DD2F1`, `0x9CEC50B6`, `0x9423CDDB`, `0x830B8272`. |
| **Spatial Grid** | `QuerySpatialArray` | `0x04F8D270` | `(grid, const RageVec4* align16, float r, SpatialResult* out, i32 max_n, u8 flag)` — returns up to 1,024 nearby entities in `< 0.05 ms`. |
| **Vehicle Grid** | `g_VehicleSpatialGrid` → `ResolveVeh` → `ToEntity` | `0x0A9EC940` → `node-0x6F4` → `0x05310CD0` → `0x01FBBAC0(..., 2)` | Verified from `GET_CLOSEST_VEHICLE` (`0x04AB3780`). |
| **Ped Grid** | `g_PedSpatialGrid` → `CPed*` → `ToEntity` | `0x0AB72E08` → `(*(node-0x20)&~0xF)` (`+0x30==3`) → `0x002A6520(..., 2)` | Verified from `GET_CLOSEST_PED` (`0x04BEB910`). |
| **Entity Transform** | `CEntity` 4×4 matrix + collider matrix sync | `CEntity+0x40..0x7F` / `0x02080950` | Radians everywhere; `SET_ENTITY_ROTATION` (`0x03C25B40`) syncs collider without physics warp (`0x00A9AE40`), unlike `SET_ENTITY_HEADING` (`0x03C27550`). |
| **Async Spawning** | Pin / Unpin / Task Type Hashes | `0x0381A110` / `0x0205D410` / Ped `0x50C400F33D4A0D55` / Veh `0xB160382E3F59FF92` | Async entities spawn invisible (`SET_ENTITY_VISIBLE(true)` required). |
| **PersChar Bug** | `WARP_PERSCHAR_POSITION` | `0x01843D60` → `0x005798F0` → `0x007DDC40` | **WARNING:** Clears linked handle `+0xF4`, sets heading `0.0`, and writes `state = 7` to `pc->0x38 + 0xF0`. Never call on an active spawned puppet! |
| **Combat / Damage** | `CTaskGun::SetWeaponControllerType` / `Wpn_LOC_Projectile` / `WpnMelee` / `ExplosionDamage` | `0x00D16EE0` / `0x05B20870` / `0x02635A40` / `0x02511AB0` (`0x07645488`) | Primary SafetyHook targets for Part 6 event-driven shooting, melee, and explosion sync. |
| **Police / Crime** | `Dispatch` / `CrimeReport` / `GET/SET_PED_WANTED_LEVEL` | `0x01ACD010`, `0x0243A460` / `0x03422B70` / `0x0053C100`, `0x03E952C0` | Primary SafetyHook & native targets for Part 7 unified police pursuit & Joiner dispatch gating. |

### Native Cluster Map (Where to Search During Part 1 RE Sprint)

| Cluster | RVA Range | Count | Contents |
|---|---|---:|---|
| `[11]` | `0x03C04080..0x03C1B5D9` | 925 | `ENTITY`, `OBJECT`, `EXPLOSION` (`0x03C0E9D0`), Physics velocity/rotation |
| `[12]` | `0x03CCD530..0x03CDA834` | 558 | `CAM`, `CLOCK`, UI/Scaleform |
| `[14]` | `0x03E82440..0x03E936CB` | 682 | `WANTED`/`POLICE` (18 law natives), `WEATHER`, `INVENTORY`, `MISC` |
| `[16]` | `0x0445C500..0x0446A944` | 614 | `STREAMING`, `SCRIPT` |
| `[17]` | `0x044BBCB0..0x044CE6EB` | 674 | `TASK`, `AI`, `COMBAT`, `BLIP`, `HUD` (alphabetically sorted A–Z!) |
| `[18]` | `0x044FBA00..0x0450C13F` | 696 | `PLAYER`, `HUD`/`MAP` (`g_PlayerInfo = 0x0AB56E38`) |
| `[20]` | `0x04A7E1C0..0x04A97D2C` | 1,042 | `VEHICLE` (511 `CVehicle`), `WEAPON`, `ITEM`, `FIRE`/`EXPLOSION` |
| `[21]` | `0x04BC60C0..0x04BDD571` | 824 | `PED` (569 `CPed`), `PERSCHAR` (36), `POPULATION`, `CONFIG_FLAG` (`<= 0x45B`) |
| `[22]` | `0x04BF0670..0x04BFACBE` | 406 | `PED`/`VEHICLE` seating, localized text, radio |
| `[23]` | `0x04C12450..0x04C18411` | 254 | `OBJECT`, `PICKUP`, formatting |
