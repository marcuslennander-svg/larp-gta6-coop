use crate::natives::{id, Entity, NativeContext, NativeTable, Vec3, WCT_AIM, WCT_FIRE};
use crate::overlay::{self, MenuCommand, WardrobeMenuItem};
use crate::profile::{self, LocalCoopProfile};
use crate::spawner::{AsyncSpawnJob, SpawnContext, SpawnKind, SpawnOutcome};
use crate::wardrobe::{self, WardrobeEntry};
use crate::world_sync::{InboundWorldQueue, WorldSyncRuntime};
use coop_proto::config::Role;
use coop_proto::hash::{
    char_display_name, joaat, model_key, CHAR_JASON, CHAR_LUCIA, DEFAULT_P2_PED_MODEL,
    DEFAULT_P2_VEHICLE_MODEL, NPC_PED_PRESETS, VEHICLE_PRESETS, WEAPON_LOADOUTS,
};
use coop_proto::jitter::lerp_angle_rad;
use coop_proto::packet::{
    OutfitSync, Packet, PeerSaveRestore, PlayerState, ProfileSync, VehicleState,
    FLAG_AIMING, FLAG_CROUCHING, FLAG_DEAD, FLAG_FALLING, FLAG_FIRING, FLAG_IN_VEHICLE,
    FLAG_JUMPING, FLAG_ON_FOOT, FLAG_RAGDOLL, FLAG_SPRINTING, SEAT_NONE,
};
use coop_proto::sync::{self as rules, Debounce};
use std::f32::consts::{PI, TAU};
use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::Mutex;
use std::time::Instant;

const K_ELECT_FRAMES: i64 = 60;
const K_LOST_FRAMES: i64 = 90;

/// Frames (~1 s at the game's 25-30 fps) Player 2's character/model must stay the same
/// before the puppet is rebuilt. Stops the delete/respawn churn while they scroll models
/// or while a story switch is still in progress.
const P2_IDENT_HOLD_FRAMES: u64 = 25;
/// Joiner waits this long between automatic "host has this protagonist" switches.
const CHAR_LOCK_RETRY_FRAMES: u64 = 300;
/// How long a received save restore may wait for the host's character to be known.
const RESTORE_WAIT_FRAMES: u64 = 150;
/// Joiner snaps its clock to the host's when they differ by more than this (game seconds).
const CLOCK_TOLERANCE_SECS: i32 = 20;
/// JOAAT("weapon_unarmed") — unarmed fists should turn-to-face instead of firing `CTaskGun`.
const WEAPON_UNARMED: u32 = 0xA271_9263;

static TICKING: AtomicBool = AtomicBool::new(false);
static ORIG_PLAYER_PED_ID: AtomicUsize = AtomicUsize::new(0);
static ENGINE: Mutex<Option<EngineRuntime>> = Mutex::new(None);
pub static SHARED: Mutex<SharedBridge> = Mutex::new(SharedBridge::new_const());

pub struct SharedBridge {
    // Game -> Net
    pub hook_installed: bool,
    pub natives_bound: usize,
    pub elected_thread: i64,
    pub frames_run: u64,
    pub has_live_player: bool,
    pub local_pos: [f32; 3],
    pub local_vel: [f32; 3],
    pub local_heading: f32,
    pub local_speed: f32,
    pub local_model_key: u64,
    pub local_char_hash: u32,
    pub local_weapon_hash: u32,
    pub local_health: u16,
    pub local_max_health: u16,
    pub local_flags: u32,
    pub local_aim_target: [f32; 3],
    pub local_shot_seq: u16,
    pub local_veh_net_id: u32,
    pub local_seat_index: i8,
    pub local_in_vehicle: bool,
    pub local_vehicle: Option<VehicleState>,
    pub local_clock: (u8, u8, u8),
    pub local_profile: ProfileSync,
    pub local_outfit: Option<OutfitSync>,
    pub local_outfit_dirty: bool,
    /// Every frame the game captured since the network thread last sent (oldest first).
    pub local_frames: Vec<LocalFrame>,
    pub p2_ped_spawned: bool,
    pub p2_veh_spawned: bool,
    /// Times the Player 2 puppet was deleted and rebuilt (debug panel / status).
    pub p2_rebuilds: u64,
    /// Game frames in which the Player 2 puppet was moved toward the received position.
    pub p2_moves: u64,
    /// Joiner: the host's saved data was applied this game session (or there was none), so
    /// our live cash/character are really ours and safe to report and back up.
    pub restore_settled: bool,
    /// World sync stats (from WorldSyncRuntime)
    pub world_sync_vehicles: u16,
    pub world_sync_peds: u16,
    pub world_sync_wanted: u8,
    pub world_sync_weather: u32,
    pub log_events: Vec<String>,
    pub outbound_transfers: Vec<(u32, i64, String)>,

    // Net -> Game
    pub role: Role,
    pub local_player_name: String,
    pub peer_connected: bool,
    pub peer_name: String,
    pub remote_player: Option<PlayerState>,
    pub remote_vehicle: Option<VehicleState>,
    pub remote_profile: Option<ProfileSync>,
    pub remote_outfit: Option<OutfitSync>,
    pub pending_peer_restore: Option<PeerSaveRestore>,
    /// The pending restore came from our own local backup, not from the host.
    pub pending_restore_is_backup: bool,
    pub host_clock: Option<(u8, u8, u8)>,
    /// Bumped on every WorldState from the host, so each one is applied exactly once.
    pub host_clock_seq: u32,
    pub inbound_transfers: Vec<(u32, i64, String)>,
    pub inbound_world: InboundWorldQueue,
    pub outbound_world: Vec<Packet>,
    pub engine_cmds: Vec<MenuCommand>,
}

impl SharedBridge {
    pub const fn new_const() -> Self {
        Self {
            hook_installed: false,
            natives_bound: 0,
            elected_thread: -1,
            frames_run: 0,
            has_live_player: false,
            local_pos: [0.0, 0.0, 0.0],
            local_vel: [0.0, 0.0, 0.0],
            local_heading: 0.0,
            local_speed: 0.0,
            local_model_key: 0,
            local_char_hash: 0,
            local_weapon_hash: 0,
            local_health: 200,
            local_max_health: 200,
            local_flags: FLAG_ON_FOOT,
            local_aim_target: [0.0, 0.0, 0.0],
            local_shot_seq: 0,
            local_veh_net_id: 0,
            local_seat_index: SEAT_NONE,
            local_in_vehicle: false,
            local_vehicle: None,
            local_clock: (12, 0, 0),
            local_profile: ProfileSync {
                wallet_cash: 0,
                bank_cash: 0,
                stash_cash: 0,
                personal_vehicle_key: 0,
                personal_vehicle_name: String::new(),
                weapon_loadout_idx: 0,
                storage_items_count: 0,
                storage_summary: String::new(),
            },
            local_outfit: None,
            local_outfit_dirty: false,
            local_frames: Vec::new(),
            p2_ped_spawned: false,
            p2_veh_spawned: false,
            p2_rebuilds: 0,
            p2_moves: 0,
            restore_settled: false,
            world_sync_vehicles: 0,
            world_sync_peds: 0,
            world_sync_wanted: 0,
            world_sync_weather: 0,
            log_events: Vec::new(),
            outbound_transfers: Vec::new(),

            role: Role::Host,
            local_player_name: String::new(),
            peer_connected: false,
            peer_name: String::new(),
            remote_player: None,
            remote_vehicle: None,
            remote_profile: None,
            remote_outfit: None,
            pending_peer_restore: None,
            pending_restore_is_backup: false,
            host_clock: None,
            host_clock_seq: 0,
            inbound_transfers: Vec::new(),
            inbound_world: InboundWorldQueue::new(),
            outbound_world: Vec::new(),
            engine_cmds: Vec::new(),
        }
    }

    pub fn push_event(&mut self, msg: String) {
        if self.log_events.len() < 128 {
            self.log_events.push(msg);
        }
    }
}

/// One captured game frame of the local player, stamped with the time the game read it.
#[derive(Debug, Clone)]
pub struct LocalFrame {
    pub capture_ms: u64,
    pub player: PlayerState,
    pub vehicle: Option<VehicleState>,
}

struct SeenThread {
    id: i64,
    frames: i64,
    last: i64,
}

enum LocalCharJob {
    /// Switching local player to persistent Jason (`0x072B3FF4`) or Lucia (`0xD058819F`).
    SwitchStory {
        char_hash: u32,
        pc: Entity,
        saved_pos: [f32; 3],
        saved_heading: f32,
        frames: u32,
    },
    /// Spawning an NPC model to take control of.
    SwitchNpc {
        label: String,
    },
    /// Rebuilding local story character after toggling wardrobe clothes so changes render live.
    RebuildClothes {
        char_hash: u32,
        pc: Entity,
        saved_pos: [f32; 3],
        saved_heading: f32,
        temp_ped: Entity,
        stage: u8, // 0=spawning temp, 1=waiting despawn, 2=waiting respawn
        frames: u32,
    },
}

enum P2PerscharJob {
    Spawning {
        char_hash: u32,
        pc: Entity,
        frames: u32,
    },
    RebuildingClothes {
        char_hash: u32,
        pc: Entity,
        stage: u8, // 0=waiting despawn, 1=waiting respawn
        frames: u32,
    },
}

/// What Player 2's puppet is (or should be): their story protagonist, or a plain ped model.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum PuppetBody {
    Perschar(u32),
    Model(u64),
}

impl PuppetBody {
    fn describe(self) -> String {
        match self {
            PuppetBody::Perschar(h) => char_display_name(h).to_string(),
            PuppetBody::Model(k) => format!("model 0x{:016X}", k),
        }
    }
}

/// Re-check a locked protagonist this often (frames) instead of every frame.
const PERSCHAR_RECHECK_FRAMES: u64 = 300;

struct EngineRuntime {
    base: usize,
    role: Role,
    player_name: String,
    data_dir: PathBuf,
    natives: NativeTable,
    spawn_ctx: SpawnContext,
    profile: LocalCoopProfile,

    // Script thread election
    last_frame: i64,
    elect_start: i64,
    chosen_thread: i64,
    chosen_seen: i64,
    seen_threads: Vec<SeenThread>,
    elected_logged: bool,
    frames_run: u64,
    /// When the game first ran a script that called the hooked native (diagnoses slow starts).
    first_hook_logged: bool,
    /// Character whose empty wardrobe we already explained in the log.
    wardrobe_diag_for: Option<u32>,

    // Local Player 1 state
    prev_local_pos: Option<[f32; 3]>,
    prev_local_time: Option<Instant>,
    smooth_local_vel: [f32; 3],
    local_was_shooting: bool,
    local_shot_seq: u16,
    local_char_hash: u32,
    saved_story_ped: Entity,
    borrowed_npc_ped: Entity,
    local_npc_spawner: AsyncSpawnJob,
    local_char_job: Option<LocalCharJob>,
    local_wardrobe_inv: i32,
    local_wardrobe: Vec<WardrobeEntry>,
    last_local_outfit: Option<OutfitSync>,

    my_personal_veh: Entity,
    my_personal_veh_blip: i32,
    my_veh_spawner: AsyncSpawnJob,
    next_transfer_id: u32,
    last_host_clock_seq: u32,
    clock_synced_once: bool,

    // Host save restore (joiner): applied once per game session, after the host's
    // character is known so it never puts us on the protagonist the host is playing.
    pending_restore: Option<(PeerSaveRestore, bool, u64)>, // (data, from_backup, frame received)
    restore_applied_for: Option<String>,
    /// A restore was applied this session (published to SharedBridge every frame, so a
    /// busy lock on one frame can't lose it).
    restore_settled: bool,
    char_lock_last_frame: Option<u64>,

    // Remote Player 2 state
    p2_ped: Entity,
    p2_ped_model_key: u64,
    /// Model we asked for when spawning a non-story puppet (the spawner may fall back to
    /// another model; comparing against that would rebuild the puppet forever).
    p2_requested_model: u64,
    /// Player 2's (character, model), so changes are only acted on once they hold.
    p2_ident: Debounce<(u32, u64)>,
    /// (story char, frame): that protagonist isn't unlocked in our save; don't re-check
    /// every frame.
    p2_perschar_unavail: Option<(u32, u64)>,
    /// Active persistent protagonist locked down for Player 2 (must be unlocked on switch/disconnect).
    p2_locked_perschar: Option<(u32, Entity)>,
    p2_rebuilds: u64,
    p2_moves: u64,
    p2_is_perschar: bool,
    p2_perschar_hash: u32,
    p2_perschar_job: Option<P2PerscharJob>,
    p2_last_applied_outfit: Option<OutfitSync>,
    p2_ped_blip: i32,
    p2_ped_spawner: AsyncSpawnJob,
    p2_ped_spawn_cooldown: u32,
    p2_last_task_frame: u64,
    p2_last_task_target: Option<[f32; 3]>,
    p2_last_moving: bool,
    p2_last_blend: f32,
    p2_same_char_notified: bool,
    p2_last_weapon: u32,
    p2_last_crouched: bool,
    p2_last_dead: bool,
    p2_combat_mode: u8, // 0=none, 1=aim, 2=fire
    p2_last_combat_frame: u64,
    p2_last_aim_target: [f32; 3],
    p2_last_shot_seq: u16,
    p2_last_idle_turn_frame: u64,

    /// World sync runtime (vehicles, wanted, weather, clock, ambient traffic/peds)
    world_sync: WorldSyncRuntime,
}

pub fn install_engine_hook(
    base: usize,
    size: usize,
    role: Role,
    player_name: String,
    data_dir: PathBuf,
) -> Result<usize, String> {
    let mut natives = NativeTable::scan_image(base, size);
    let count = natives.len();
    if count < 1000 {
        return Err(format!(
            "native scan only found {} handlers (expected ~6820 on build 1.0.2.1)",
            count
        ));
    }

    let ped_addr = natives
        .get(id::PLAYER_PED_ID)
        .ok_or_else(|| "PLAYER_PED_ID native not found".to_string())?;
    if natives.get(id::GET_FRAME_COUNT).is_none() || natives.get(id::GET_ID_OF_THIS_THREAD).is_none()
    {
        return Err("GET_FRAME_COUNT or GET_ID_OF_THIS_THREAD native not found".to_string());
    }

    unsafe {
        let st_init = minhook_sys::MH_Initialize();
        if st_init != minhook_sys::MH_OK && st_init != minhook_sys::MH_ERROR_ALREADY_INITIALIZED {
            return Err(format!("MH_Initialize failed (status={})", st_init));
        }

        let mut orig: *mut c_void = std::ptr::null_mut();
        let st_create = minhook_sys::MH_CreateHook(
            ped_addr as *mut c_void as _,
            hk_player_ped_id as *const () as usize as *mut c_void as _,
            (&mut orig as *mut *mut c_void).cast(),
        );
        if st_create != minhook_sys::MH_OK {
            return Err(format!(
                "MH_CreateHook(PLAYER_PED_ID) failed (status={})",
                st_create
            ));
        }

        ORIG_PLAYER_PED_ID.store(orig as usize, Ordering::Release);
        natives.override_handler(id::PLAYER_PED_ID, orig as usize);

        let local_profile = LocalCoopProfile::load_or_create(&data_dir, &player_name);
        let init_profile_sync = local_profile.to_sync();
        let init_player_name = player_name.clone();

        let runtime = EngineRuntime {
            base,
            role,
            player_name,
            data_dir,
            natives,
            spawn_ctx: SpawnContext::new(base, size),
            profile: local_profile,
            last_frame: -1,
            elect_start: -1,
            chosen_thread: -1,
            chosen_seen: -1,
            seen_threads: Vec::with_capacity(16),
            elected_logged: false,
            frames_run: 0,
            first_hook_logged: false,
            wardrobe_diag_for: None,
            prev_local_pos: None,
            prev_local_time: None,
            smooth_local_vel: [0.0, 0.0, 0.0],
            local_was_shooting: false,
            local_shot_seq: 0,
            local_char_hash: 0,
            saved_story_ped: Entity::NONE,
            borrowed_npc_ped: Entity::NONE,
            local_npc_spawner: AsyncSpawnJob::new(),
            local_char_job: None,
            local_wardrobe_inv: 0,
            local_wardrobe: Vec::new(),
            last_local_outfit: None,
            my_personal_veh: Entity::NONE,
            my_personal_veh_blip: 0,
            my_veh_spawner: AsyncSpawnJob::new(),
            next_transfer_id: 1,
            last_host_clock_seq: 0,
            clock_synced_once: false,
            pending_restore: None,
            restore_applied_for: None,
            restore_settled: false,
            char_lock_last_frame: None,
            p2_ped: Entity::NONE,
            p2_ped_model_key: 0,
            p2_requested_model: 0,
            p2_ident: Debounce::new(),
            p2_perschar_unavail: None,
            p2_locked_perschar: None,
            p2_rebuilds: 0,
            p2_moves: 0,
            p2_is_perschar: false,
            p2_perschar_hash: 0,
            p2_perschar_job: None,
            p2_last_applied_outfit: None,
            p2_ped_blip: 0,
            p2_ped_spawner: AsyncSpawnJob::new(),
            p2_ped_spawn_cooldown: 0,
            p2_last_task_frame: 0,
            p2_last_task_target: None,
            p2_last_moving: false,
            p2_last_blend: 0.0,
            p2_same_char_notified: false,
            p2_last_weapon: 0,
            p2_last_crouched: false,
            p2_last_dead: false,
            p2_combat_mode: 0,
            p2_last_combat_frame: 0,
            p2_last_aim_target: [0.0, 0.0, 0.0],
            p2_last_shot_seq: 0,
            p2_last_idle_turn_frame: 0,
            world_sync: WorldSyncRuntime::new(),
        };

        if let Ok(mut guard) = ENGINE.lock() {
            *guard = Some(runtime);
        }
        if let Ok(mut sh) = SHARED.lock() {
            sh.hook_installed = true;
            sh.natives_bound = count;
            sh.role = role;
            sh.local_player_name = init_player_name;
            sh.local_profile = init_profile_sync;
        }

        let st_en = minhook_sys::MH_EnableHook(ped_addr as *mut c_void as _);
        if st_en != minhook_sys::MH_OK {
            return Err(format!(
                "MH_EnableHook(PLAYER_PED_ID) failed (status={})",
                st_en
            ));
        }
    }

    Ok(count)
}

unsafe extern "C" fn hk_player_ped_id(ctx: *mut NativeContext) {
    let orig_addr = ORIG_PLAYER_PED_ID.load(Ordering::Acquire);
    if !ctx.is_null()
        && (*ctx).argc >= 0
        && TICKING
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_ok()
    {
        let _ = std::panic::catch_unwind(|| {
            if let Ok(mut guard) = ENGINE.try_lock() {
                if let Some(rt) = guard.as_mut() {
                    rt.on_hook_entry();
                }
            }
        });
        TICKING.store(false, Ordering::Release);
    }

    if orig_addr != 0 {
        let orig_fn: unsafe extern "C" fn(*mut NativeContext) = std::mem::transmute(orig_addr);
        orig_fn(ctx);
    }
}

impl EngineRuntime {
    fn on_hook_entry(&mut self) {
        let frame = self.natives.get_frame_count();
        if frame <= 0 || frame == self.last_frame {
            return;
        }
        if !self.first_hook_logged {
            // Until the game runs a script that asks for the player ped, co-op cannot start.
            // Logging this moment shows whether a slow start is the game still loading.
            if let Ok(mut sh) = SHARED.try_lock() {
                self.first_hook_logged = true;
                sh.push_event(format!(
                    "Game scripts started (game frame {}). Picking the script thread to run co-op on...",
                    frame
                ));
            }
        }
        let thread = self.natives.get_id_of_this_thread();
        if thread <= 0 || !self.elect_thread(frame, thread) {
            return;
        }
        self.last_frame = frame;
        self.frames_run += 1;
        self.on_elected_frame();
    }

    fn elect_thread(&mut self, frame: i64, thread: i64) -> bool {
        if self.chosen_thread >= 0 {
            if thread == self.chosen_thread {
                self.chosen_seen = frame;
                return true;
            }
            if frame - self.chosen_seen < K_LOST_FRAMES {
                return false;
            }
            self.chosen_thread = -1;
            self.elect_start = -1;
            self.elected_logged = false;
        }

        if self.elect_start < 0 {
            self.elect_start = frame;
            self.seen_threads.clear();
        }
        if let Some(s) = self.seen_threads.iter_mut().find(|x| x.id == thread) {
            if s.last != frame {
                s.frames += 1;
                s.last = frame;
            }
        } else {
            self.seen_threads.push(SeenThread {
                id: thread,
                frames: 1,
                last: frame,
            });
        }

        if frame - self.elect_start < K_ELECT_FRAMES || self.seen_threads.is_empty() {
            return false;
        }

        if let Some(best) = self.seen_threads.iter().max_by(|a, b| {
            a.frames.cmp(&b.frames).then_with(|| b.id.cmp(&a.id))
        }) {
            self.chosen_thread = best.id;
            self.chosen_seen = frame;
        }
        self.chosen_thread == thread
    }

    fn on_elected_frame(&mut self) {
        let (
            cur_role,
            cur_player_name,
            peer_connected,
            peer_name,
            remote_player,
            remote_vehicle,
            remote_outfit,
            pending_restore,
            host_clock,
            host_clock_seq,
            inbound_transfers,
            inbound_world,
            cmds,
        ) = match SHARED.try_lock() {
            Ok(mut sh) => {
                if !self.elected_logged {
                    self.elected_logged = true;
                    sh.elected_thread = self.chosen_thread;
                    sh.push_event(format!(
                        "ELECTED PRIMARY SCRIPT THREAD id={} — live in-world co-op v4 ACTIVE! Press F5 for Menu.",
                        self.chosen_thread
                    ));
                    overlay::set_toast("Co-op Ready! Press F5 to open Co-op Menu");
                }
                let txs = std::mem::take(&mut sh.inbound_transfers);
                let inbound_world = std::mem::take(&mut sh.inbound_world);
                let cmds = std::mem::take(&mut sh.engine_cmds);
                let restore = sh
                    .pending_peer_restore
                    .take()
                    .map(|r| (r, std::mem::take(&mut sh.pending_restore_is_backup)));
                (
                    sh.role,
                    sh.local_player_name.clone(),
                    sh.peer_connected,
                    sh.peer_name.clone(),
                    sh.remote_player.clone(),
                    sh.remote_vehicle.clone(),
                    sh.remote_outfit.clone(),
                    restore,
                    sh.host_clock,
                    sh.host_clock_seq,
                    txs,
                    inbound_world,
                    cmds,
                )
            }
            Err(_) => return,
        };
        // Blend Player 2 for this exact game frame instead of using the copy the network
        // thread made up to one tick ago. Falls back to that copy if the buffer is busy.
        let (remote_player, remote_vehicle) = match crate::remote::sample_for_game_frame() {
            Some((p, v)) => (p.or(remote_player), v.or(remote_vehicle)),
            None => (remote_player, remote_vehicle),
        };
        // Has Player 2's character/model stayed the same long enough to act on?
        let p2_ident_stable = match remote_player.as_ref() {
            Some(rp) => self.p2_ident.update(
                (rp.char_hash, rp.model_key),
                self.frames_run,
                P2_IDENT_HOLD_FRAMES,
            ),
            None => {
                self.p2_ident.reset();
                false
            }
        };
        self.role = cur_role;
        if !cur_player_name.is_empty() && cur_player_name != self.player_name {
            self.player_name = cur_player_name;
            self.profile.switch_player_name(&self.data_dir, &self.player_name);
        }

        let mut events: Vec<String> = Vec::new();
        let mut outbound_transfers: Vec<(u32, i64, String)> = Vec::new();
        let mut outbound_world_packets: Vec<Packet> = Vec::new();
        let mut outfit_dirty = false;

        // 1. Read local Player 1 (physics velocity, health, posture, aiming, shooting)
        let now_inst = Instant::now();
        let frame_dt = self
            .prev_local_time
            .map(|t| now_inst.duration_since(t).as_secs_f32().clamp(0.004, 0.10))
            .unwrap_or(1.0 / 60.0);
        self.prev_local_time = Some(now_inst);

        let me = self.natives.player_ped_id();
        let capture_ms = crate::remote::now_ms();
        let mut has_live_player = false;
        let mut local_pos = [0.0f32; 3];
        let mut local_vel = [0.0f32; 3];
        let mut local_heading = 0.0f32;
        let mut local_speed = 0.0f32;
        let mut local_model_key = 0u64;
        let mut local_weapon_hash = 0u32;
        let mut local_health: u16 = 200;
        let mut local_max_health: u16 = 200;
        let mut local_flags: u32 = FLAG_ON_FOOT;
        let mut local_aim_target = [0.0f32; 3];
        let mut local_in_veh = false;

        if me.is_valid() && self.natives.does_entity_exist(me) {
            if let Some(pos_v) = self.natives.get_entity_coords(me) {
                has_live_player = true;
                local_pos = pos_v.to_arr();
                local_heading = self.natives.get_entity_heading(me);
                local_speed = self.natives.get_entity_speed(me);
                local_model_key = self.natives.get_entity_model(me);
                local_weapon_hash = self.natives.get_current_ped_weapon(me);
                local_health = self
                    .natives
                    .get_entity_health(me)
                    .clamp(0, u16::MAX as i32) as u16;
                local_max_health = self
                    .natives
                    .get_entity_max_health(me)
                    .clamp(1, u16::MAX as i32) as u16;

                if self.frames_run % 60 == 1 || self.local_char_hash == 0 {
                    self.local_char_hash = wardrobe::detect_story_char(&self.natives, me);
                }

                // Keep parked original story ped tucked underground while borrowing an NPC model
                // (Not while Player 2's puppet is using that story ped as their body.)
                if self.saved_story_ped.is_valid()
                    && self.saved_story_ped != me
                    && self.saved_story_ped != self.p2_ped
                    && self.frames_run % 60 == 0
                    && self.natives.does_entity_exist(self.saved_story_ped)
                {
                    let hidden = Vec3::from_arr([local_pos[0], local_pos[1], local_pos[2] - 25.0]);
                    self.natives
                        .set_entity_coords_no_offset(self.saved_story_ped, hidden);
                }

                // Prefer true RAGE 9 physics velocity vector; fall back to smoothed finite-diff only if unavailable.
                if let Some(sv) = self.natives.get_entity_speed_vector(me, false) {
                    let raw = sv.to_arr();
                    if raw[0].is_finite() && raw[1].is_finite() && raw[2].is_finite() {
                        self.smooth_local_vel = raw;
                        local_vel = raw;
                    }
                } else if let Some(prev) = self.prev_local_pos {
                    let dx = local_pos[0] - prev[0];
                    let dy = local_pos[1] - prev[1];
                    let dz = local_pos[2] - prev[2];
                    if dx * dx + dy * dy + dz * dz < 64.0 {
                        let raw_v = [dx / frame_dt, dy / frame_dt, dz / frame_dt];
                        for i in 0..3 {
                            self.smooth_local_vel[i] =
                                self.smooth_local_vel[i] * 0.45 + raw_v[i] * 0.55;
                        }
                        local_vel = self.smooth_local_vel;
                    } else {
                        self.smooth_local_vel = [0.0, 0.0, 0.0];
                    }
                }
                self.prev_local_pos = Some(local_pos);

                local_in_veh = self.natives.is_ped_in_any_vehicle(me);
                let is_dead =
                    self.natives.is_ped_dead_or_dying(me) || self.natives.is_player_dead();
                let is_shooting = !is_dead && self.natives.is_ped_shooting(me);
                let is_aiming = !is_dead
                    && (is_shooting
                        || self.natives.is_player_free_aiming()
                        || self.natives.is_player_targetting_anything()
                        || self.natives.is_ped_using_gun_task(me));
                let is_crouching = !is_dead && !local_in_veh && self.natives.is_ped_crouched(me);
                let is_jumping = !is_dead && !local_in_veh && self.natives.is_ped_jumping(me);
                let is_falling = !is_dead && !local_in_veh && self.natives.is_ped_falling(me);
                let is_ragdoll = !is_dead && self.natives.is_ped_ragdoll(me);

                local_flags = if local_in_veh {
                    FLAG_IN_VEHICLE
                } else {
                    FLAG_ON_FOOT
                };
                if !local_in_veh && !is_crouching && local_speed > 4.6 {
                    local_flags |= FLAG_SPRINTING;
                }
                if is_dead {
                    local_flags |= FLAG_DEAD;
                }
                if is_crouching {
                    local_flags |= FLAG_CROUCHING;
                }
                if is_jumping {
                    local_flags |= FLAG_JUMPING;
                }
                if is_falling {
                    local_flags |= FLAG_FALLING;
                }
                if is_ragdoll {
                    local_flags |= FLAG_RAGDOLL;
                }
                if is_aiming {
                    local_flags |= FLAG_AIMING;
                }
                if is_shooting {
                    local_flags |= FLAG_FIRING;
                    if !self.local_was_shooting || self.frames_run % 6 == 0 {
                        self.local_shot_seq = self.local_shot_seq.wrapping_add(1).max(1);
                    }
                }
                self.local_was_shooting = is_shooting;

                if is_aiming || is_shooting {
                    local_aim_target = self
                        .natives
                        .compute_camera_aim_target(40.0)
                        .unwrap_or_else(|| {
                            let fwd = self
                                .natives
                                .get_entity_forward_vector(me)
                                .map(|v| v.to_arr())
                                .unwrap_or([-local_heading.sin(), local_heading.cos(), 0.0]);
                            [
                                local_pos[0] + fwd[0] * 30.0,
                                local_pos[1] + fwd[1] * 30.0,
                                local_pos[2] + fwd[2] * 30.0 + 0.65,
                            ]
                        });
                }
            }
        }

        // 2. Refresh live wallet balances & detect live clothing changes periodically
        let local_clock = self.natives.get_clock_hms();
        if self.frames_run % 60 == 1 {
            if let Some(bal) = profile::read_live_wallet(self.base) {
                self.profile.update_balances(&bal);
            }
        }
        if has_live_player
            && self.local_char_job.is_none()
            && (self.last_local_outfit.is_none() || self.frames_run % 60 == 20)
        {
            let captured =
                wardrobe::capture_outfit(&self.natives, me, self.local_char_hash, local_model_key);
            if self.last_local_outfit.as_ref() != Some(&captured) {
                events.push(format!(
                    "Captured outfit ({} | preset=0x{:08X} | {} worn items)",
                    char_display_name(captured.char_hash),
                    captured.outfit_hash,
                    captured.worn_items.len()
                ));
                // Clothes sync has found nothing to send so far: log where reading stops,
                // once per character, so the cause shows up in the next session's log.
                if captured.worn_items.is_empty()
                    && captured.outfit_hash == 0
                    && self.wardrobe_diag_for != Some(captured.char_hash)
                {
                    self.wardrobe_diag_for = Some(captured.char_hash);
                    events.push(format!(
                        "Clothes sync check ({}): {}",
                        char_display_name(captured.char_hash),
                        wardrobe::diagnose(&self.natives, me)
                    ));
                }
                self.last_local_outfit = Some(captured);
                outfit_dirty = true;
            }
        }

        // 3. Host save restore (joiner). Applied ONCE per game session: re-applying it on every
        //    reconnect switched our character back and forth and reset cash earned since.
        //    It waits until our player exists and the host's character is known, so it never
        //    puts us on the protagonist the host is playing.

        if let Some((restore, from_backup)) = pending_restore {
            let already = !peer_name.is_empty()
                && self.restore_applied_for.as_deref() == Some(peer_name.as_str());
            if already {
                events.push(format!(
                    "Ignored a repeated save restore from '{}' (already applied this game session)",
                    peer_name
                ));
            } else {
                self.pending_restore = Some((restore, from_backup, self.frames_run));
            }
        }
        if !peer_connected {
            // Dropped before it could be applied; the host sends it again on reconnect.
            self.pending_restore = None;
        }
        let restore_ready = match &self.pending_restore {
            Some((_, _, received)) => {
                has_live_player
                    && self.local_char_job.is_none()
                    && (remote_player.is_some()
                        || self.frames_run.saturating_sub(*received) >= RESTORE_WAIT_FRAMES)
            }
            None => false,
        };
        if restore_ready {
            if let Some((restore, from_backup, _)) = self.pending_restore.take() {
                // Checked again here: the host's name may not have been known yet when the
                // restore arrived.
                if !peer_name.is_empty()
                    && self.restore_applied_for.as_deref() == Some(peer_name.as_str())
                {
                    events.push(format!(
                        "Ignored a repeated save restore from '{}' (already applied this game session)",
                        peer_name
                    ));
                } else {
                    let host_char = remote_player.as_ref().map(|r| r.char_hash).unwrap_or(0);
                    self.apply_restore(
                        restore,
                        from_backup,
                        me,
                        local_pos,
                        local_heading,
                        host_char,
                        &peer_name,
                        &mut events,
                    );
                }
                self.restore_settled = true;
            }
        }

        // 4. Process inbound cash transfers
        for (tid, amount, memo) in inbound_transfers {
            if amount > 0 {
                match profile::adjust_live_cash(self.base, amount) {
                    Ok(bal) => {
                        self.profile.update_balances(&bal);
                        let msg = format!(
                            "Received +${} ({})! Cash=${} Bank=${}",
                            amount, memo, bal.wallet_cash, bal.bank_cash
                        );
                        overlay::set_toast(msg.clone());
                        events.push(format!("{} (tx#{})", msg, tid));
                    }
                    Err(e) => {
                        events.push(format!("Cash receive #{} failed: {}", tid, e));
                    }
                }
            }
        }

        // 5. Execute F5 Menu & Hotkey engine commands
        for cmd in cmds {
            self.handle_engine_cmd(
                cmd,
                me,
                has_live_player,
                local_pos,
                local_heading,
                local_in_veh,
                local_model_key,
                peer_connected,
                &peer_name,
                remote_player.as_ref(),
                &mut events,
                &mut outbound_transfers,
                &mut outfit_dirty,
            );
        }

        // 6. Advance active local character-switch / clothes-rebuild / personal-vehicle jobs
        if self.tick_local_char_job(me, local_pos, local_heading, &mut events) {
            outfit_dirty = true;
        }
        match self.my_veh_spawner.tick(&mut self.spawn_ctx, &self.natives) {
            SpawnOutcome::Pending => {}
            SpawnOutcome::Ready(veh, key) => {
                self.natives.setup_vehicle(veh);
                self.my_personal_veh = veh;
                let vpos = self
                    .natives
                    .get_entity_coords(veh)
                    .unwrap_or_else(|| Vec3::from_arr(local_pos));
                attach_blip(
                    &self.natives,
                    &mut self.my_personal_veh_blip,
                    veh,
                    vpos,
                    "blip_style_companion",
                    "blip_car",
                    false,
                );
                let msg = format!("Personal vehicle '{}' ready!", self.profile.personal_vehicle_name);
                overlay::set_toast(msg.clone());
                events.push(format!("{} (0x{:016X})", msg, key));
            }
            SpawnOutcome::Failed(e) => {
                overlay::set_toast("Personal vehicle spawn failed");
                events.push(format!("Personal vehicle spawn failed: {}", e));
            }
        }

        // 7. World clock: the host's time wins. Each WorldState is checked once, right after
        //    it arrives (so it is at most a frame or two old), and the joiner's clock is set
        //    to it whenever they are more than CLOCK_TOLERANCE_SECS game seconds apart.
        if self.role == Role::Join && peer_connected {
            if let Some(hc) = host_clock {
                if host_clock_seq != self.last_host_clock_seq {
                    self.last_host_clock_seq = host_clock_seq;
                    let valid = hc.0 < 24 && hc.1 < 60 && hc.2 < 60;
                    let diff = rules::clock_diff_secs(local_clock, hc);
                    if valid && diff.abs() > CLOCK_TOLERANCE_SECS {
                        self.natives.set_clock_time(hc.0, hc.1, hc.2);
                        if !self.clock_synced_once || diff.abs() > 10 * 60 {
                            events.push(format!(
                                "World clock set to the host's time {:02}:{:02}:{:02} (we were {} s {})",
                                hc.0,
                                hc.1,
                                hc.2,
                                diff.abs(),
                                if diff > 0 { "ahead" } else { "behind" }
                            ));
                        }
                        self.clock_synced_once = true;
                    }
                }
            }
        }

        // 7b. Character lock (joiner). Both games load the same story save, so each world has
        //     one Jason and one Lucia. The host keeps the protagonist it plays; if we are on
        //     the same one, we move to the other (or to an NPC if the other isn't unlocked).
        if self.role == Role::Join
            && peer_connected
            && has_live_player
            && p2_ident_stable
            && self.local_char_job.is_none()
            && self.pending_restore.is_none()
            && !self.local_npc_spawner.is_busy()
        {
            if let Some(rp) = remote_player.as_ref() {
                let due = self
                    .char_lock_last_frame
                    .map_or(true, |f| self.frames_run.saturating_sub(f) >= CHAR_LOCK_RETRY_FRAMES);
                if due && rules::joiner_conflicts_with_host(rp.char_hash, self.local_char_hash) {
                    self.char_lock_last_frame = Some(self.frames_run);
                    let host_lbl = if peer_name.is_empty() { "The host" } else { peer_name.as_str() };
                    let taken = char_display_name(rp.char_hash);
                    let other = rules::other_story_char(rp.char_hash);
                    let pc = self.natives.create_persistent_character(other);
                    if self.natives.is_persistent_character_valid(pc) {
                        let msg = format!(
                            "{} is playing {} - switching you to {}",
                            host_lbl,
                            taken,
                            char_display_name(other)
                        );
                        overlay::set_toast(msg.clone());
                        events.push(msg);
                        self.start_switch_story(other, local_pos, local_heading, &mut events);
                    } else {
                        let msg = format!(
                            "{} is playing {} and {} isn't unlocked in this save - switching you to an NPC",
                            host_lbl,
                            taken,
                            char_display_name(other)
                        );
                        overlay::set_toast(msg.clone());
                        events.push(msg);
                        self.start_switch_npc(0, me, local_pos, local_heading);
                    }
                }
            }
        }

        // 7c. World Sync: unified vehicles, wanted, weather, clock, ambient traffic/peds
        let (active_local_veh_state, _world_snapshot) = self.world_sync.tick(
            self.role,
            peer_connected,
            self.frames_run,
            capture_ms,
            frame_dt,
            me,
            local_pos,
            local_vel,
            local_clock,
            self.p2_ped,
            remote_player.as_ref().map(|rp| rp.pos),
            self.saved_story_ped,
            self.borrowed_npc_ped,
            self.my_personal_veh,
            &self.natives,
            &mut self.spawn_ctx,
            inbound_world,
            &mut outbound_world_packets,
            &mut events,
        );
        let (local_veh_net_id, local_seat_index) =
            self.world_sync.local_active_vehicle_info(&self.natives, me);

        // 8. Spawn & Sync Visible Player 2 Ped, Clothes, Seating, Combat & Animations
        if !peer_connected {
            self.despawn_player2(&mut events);
        } else if has_live_player {
            self.sync_player2(
                me,
                remote_player.as_ref(),
                remote_vehicle.as_ref(),
                remote_outfit.as_ref(),
                p2_ident_stable,
                &mut events,
            );
        }

        // 9. Push updated state back to SharedBridge
        let p2_ped_alive = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        let p2_veh_alive = self
            .world_sync
            .has_remote_vehicle_spawned(self.role, &self.natives);
        let prof_sync = self.profile.to_sync();

        if let Ok(mut sh) = SHARED.try_lock() {
            sh.frames_run = self.frames_run;
            sh.has_live_player = has_live_player;
            sh.local_pos = local_pos;
            sh.local_vel = local_vel;
            sh.local_heading = local_heading;
            sh.local_speed = local_speed;
            sh.local_model_key = local_model_key;
            sh.local_char_hash = self.local_char_hash;
            sh.local_weapon_hash = local_weapon_hash;
            sh.local_health = local_health;
            sh.local_max_health = local_max_health;
            sh.local_flags = local_flags;
            sh.local_aim_target = local_aim_target;
            sh.local_shot_seq = self.local_shot_seq;
            sh.local_veh_net_id = local_veh_net_id;
            sh.local_seat_index = local_seat_index;
            sh.local_in_vehicle = local_in_veh;
            sh.local_vehicle = active_local_veh_state;
            sh.local_clock = local_clock;
            sh.local_profile = prof_sync;
            // Queue this frame so the network thread sends every fresh capture exactly once,
            // stamped with the time the game actually read it (not when it was sent).
            let player = build_local_player_packet(0, capture_ms as u32, &sh);
            let vehicle = sh.local_vehicle.clone().map(|mut v| {
                v.tick_ms = capture_ms as u32;
                v
            });
            if sh.local_frames.len() >= 16 {
                sh.local_frames.remove(0);
            }
            sh.local_frames.push(LocalFrame {
                capture_ms,
                player,
                vehicle,
            });
            if outfit_dirty {
                if let Some(ref o) = self.last_local_outfit {
                    sh.local_outfit = Some(o.clone());
                    sh.local_outfit_dirty = true;
                }
            }
            sh.p2_ped_spawned = p2_ped_alive;
            sh.p2_veh_spawned = p2_veh_alive;
            sh.p2_rebuilds = self.p2_rebuilds;
            sh.p2_moves = self.p2_moves;
            if self.restore_settled {
                sh.restore_settled = true;
            }
            // Update world sync stats for debug panel
            let ws_stats = self.world_sync.stats();
            sh.world_sync_vehicles = ws_stats.synced_vehicles;
            sh.world_sync_peds = ws_stats.synced_peds;
            sh.world_sync_wanted = ws_stats.wanted_stars;
            sh.world_sync_weather = ws_stats.weather_hash;
            for ev in events {
                sh.push_event(ev);
            }
            for tx in outbound_transfers {
                sh.outbound_transfers.push(tx);
            }
            for pkt in outbound_world_packets.drain(..) {
                sh.outbound_world.push(pkt);
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn handle_engine_cmd(
        &mut self,
        cmd: MenuCommand,
        me: Entity,
        has_live_player: bool,
        local_pos: [f32; 3],
        local_heading: f32,
        local_in_veh: bool,
        local_model_key: u64,
        peer_connected: bool,
        peer_name: &str,
        remote_player: Option<&PlayerState>,
        events: &mut Vec<String>,
        outbound_transfers: &mut Vec<(u32, i64, String)>,
        outfit_dirty: &mut bool,
    ) {
        if !has_live_player {
            return;
        }
        match cmd {
            MenuCommand::SwitchToJason | MenuCommand::SwitchToLucia => {
                let target = if matches!(cmd, MenuCommand::SwitchToJason) {
                    CHAR_JASON
                } else {
                    CHAR_LUCIA
                };
                if self.story_char_taken_by_host(target, peer_connected, remote_player) {
                    overlay::set_toast(format!(
                        "{} is playing {} - the host keeps their character",
                        if peer_name.is_empty() { "The host" } else { peer_name },
                        char_display_name(target)
                    ));
                } else {
                    self.start_switch_story(target, local_pos, local_heading, events);
                }
            }
            MenuCommand::SwitchToNpc(idx) => {
                self.start_switch_npc(idx, me, local_pos, local_heading);
            }
            MenuCommand::RestoreStoryChar => {
                let orig_char = if self.saved_story_ped.is_valid() {
                    wardrobe::detect_story_char(&self.natives, self.saved_story_ped)
                } else {
                    0
                };
                if self.story_char_taken_by_host(orig_char, peer_connected, remote_player) {
                    overlay::set_toast(format!(
                        "{} is playing {} - the host keeps their character",
                        if peer_name.is_empty() { "The host" } else { peer_name },
                        char_display_name(orig_char)
                    ));
                } else if self.saved_story_ped.is_valid()
                    && self.natives.does_entity_exist(self.saved_story_ped)
                {
                    let orig = self.saved_story_ped;
                    if self.p2_ped == orig {
                        // Player 2's puppet was wearing our parked story ped: hand it back.
                        self.release_p2_ped();
                        self.natives.clear_ped_tasks_immediately(orig);
                    }
                    // Parking it (NPC switch) or a puppet made it invincible; we play it again.
                    self.natives.set_entity_invincible(orig, false);
                    self.natives.freeze_entity_position(orig, false);
                    self.natives.set_entity_collision(orig, true);
                    self.natives.set_entity_visible(orig, true);
                    self.natives
                        .set_entity_coords_no_offset(orig, Vec3::from_arr(local_pos));
                    self.natives.set_entity_heading(orig, local_heading);
                    self.natives.change_player_ped(orig);
                    if self.borrowed_npc_ped.is_valid()
                        && self.natives.does_entity_exist(self.borrowed_npc_ped)
                    {
                        self.natives.delete_ped(self.borrowed_npc_ped);
                    }
                    self.borrowed_npc_ped = Entity::NONE;
                    self.saved_story_ped = Entity::NONE;
                    self.local_char_hash = wardrobe::detect_story_char(&self.natives, orig);
                    overlay::set_toast(format!(
                        "Restored {}",
                        char_display_name(self.local_char_hash)
                    ));
                    *outfit_dirty = true;
                } else {
                    overlay::set_toast("Already using story character");
                }
            }
            MenuCommand::RefreshWardrobe => {
                let (inv, entries) = wardrobe::scan_wardrobe(&self.natives, me);
                self.local_wardrobe_inv = inv;
                let ui_list: Vec<WardrobeMenuItem> = entries
                    .iter()
                    .map(|e| WardrobeMenuItem {
                        item_id: e.item_id,
                        slot: e.slot,
                        worn: e.worn,
                    })
                    .collect();
                self.local_wardrobe = entries;
                overlay::update_snapshot(|s| s.wardrobe_items = ui_list);
                overlay::set_toast(format!(
                    "Loaded {} wardrobe items",
                    self.local_wardrobe.len()
                ));
            }
            MenuCommand::ToggleWardrobeItem(idx) => {
                if let Some(entry) = self.local_wardrobe.get_mut(idx) {
                    let new_worn = !entry.worn;
                    if wardrobe::equip_guid(
                        &self.natives,
                        self.local_wardrobe_inv,
                        entry.guid,
                        new_worn,
                    ) {
                        entry.worn = new_worn;
                        let item_id = entry.item_id;
                        if self.local_char_hash != 0 {
                            if self.natives.get_perschar_outfit(self.local_char_hash) != 0 {
                                self.natives.set_perschar_outfit(self.local_char_hash, 0);
                            }
                            self.start_local_clothes_rebuild(
                                self.local_char_hash,
                                local_pos,
                                local_heading,
                                events,
                            );
                        }
                        let ui_list: Vec<WardrobeMenuItem> = self
                            .local_wardrobe
                            .iter()
                            .map(|e| WardrobeMenuItem {
                                item_id: e.item_id,
                                slot: e.slot,
                                worn: e.worn,
                            })
                            .collect();
                        overlay::update_snapshot(|s| s.wardrobe_items = ui_list);
                        overlay::set_toast(format!(
                            "Clothing 0x{:08X} -> {} (applying & syncing)",
                            item_id,
                            if new_worn { "WORN" } else { "OFF" }
                        ));
                    }
                }
            }
            MenuCommand::ForceSyncClothes => {
                let captured =
                    wardrobe::capture_outfit(&self.natives, me, self.local_char_hash, local_model_key);
                let n = captured.worn_items.len();
                self.last_local_outfit = Some(captured);
                *outfit_dirty = true;
                let target_lbl = if peer_name.is_empty() { "Player 2" } else { peer_name };
                overlay::set_toast(format!("Synced {} clothing items to {}!", n, target_lbl));
            }
            MenuCommand::SaveCurrentVehicle => {
                if local_in_veh {
                    let veh = self.natives.get_vehicle_ped_is_using(me);
                    if veh.is_valid() && self.world_sync.is_remote_owned_vehicle(self.role, veh) {
                        // That car is our synced copy of Player 2's car; their game owns it.
                        overlay::set_toast("This is Player 2's car - get in your own car to save it");
                    } else if veh.is_valid() {
                        let key = self.natives.get_entity_model(veh);
                        self.profile
                            .set_personal_vehicle(key, format!("car_0x{:08X}", key as u32));
                        self.my_personal_veh = veh;
                        self.natives.set_entity_as_mission_entity(veh);
                        attach_blip(
                            &self.natives,
                            &mut self.my_personal_veh_blip,
                            veh,
                            Vec3::from_arr(local_pos),
                            "blip_style_companion",
                            "blip_car",
                            false,
                        );
                        overlay::set_toast("Saved current car as Personal Vehicle!");
                        events.push(format!("Saved personal vehicle 0x{:016X}", key));
                    }
                } else {
                    overlay::set_toast("Get inside a car first to save it!");
                }
            }
            MenuCommand::SelectPersonalVehicle(idx) => {
                let (label, model_name) = VEHICLE_PRESETS
                    .get(idx)
                    .copied()
                    .unwrap_or(VEHICLE_PRESETS[0]);
                let key = model_key(model_name);
                self.profile.set_personal_vehicle(key, model_name.to_string());
                overlay::set_toast(format!("Summoning {}...", label));
                self.summon_personal_vehicle(me, local_pos, local_heading, events);
            }
            MenuCommand::SummonPersonalVehicle => {
                self.summon_personal_vehicle(me, local_pos, local_heading, events);
            }
            MenuCommand::EquipWeaponLoadout(idx) => {
                self.profile.set_weapon_loadout(idx as u8);
                self.natives.give_weapon_loadout_by_idx(me, idx);
                let label = WEAPON_LOADOUTS.get(idx).map(|w| w.0).unwrap_or("Basic");
                overlay::set_toast(format!("Equipped weapon storage: {}", label));
            }
            MenuCommand::TeleportToPeer => {
                if let Some(rp) = remote_player {
                    if peer_connected && is_valid_world_pos(rp.pos) {
                        let dst = Vec3::from_arr([rp.pos[0] + 2.5, rp.pos[1] + 2.5, rp.pos[2] + 0.5]);
                        if local_in_veh {
                            let v = self.natives.get_vehicle_ped_is_using(me);
                            if v.is_valid() {
                                self.natives.set_entity_coords_no_offset(v, dst);
                            }
                        } else {
                            self.natives.set_entity_coords_no_offset(me, dst);
                        }
                        overlay::set_toast(format!("Teleported to {}!", peer_name));
                    } else {
                        overlay::set_toast("Player 2 position not ready yet");
                    }
                } else {
                    overlay::set_toast("No Player 2 connected");
                }
            }
            MenuCommand::SendCash(amount) => {
                if !peer_connected {
                    overlay::set_toast("No Player 2 connected to send cash!");
                } else {
                    match profile::adjust_live_cash(self.base, -amount) {
                        Ok(bal) => {
                            self.profile.update_balances(&bal);
                            let tid = self.next_transfer_id;
                            self.next_transfer_id = self.next_transfer_id.wrapping_add(1);
                            outbound_transfers.push((
                                tid,
                                amount,
                                format!("From {}", self.player_name),
                            ));
                            let msg = format!("Sent ${} to {}!", amount, peer_name);
                            overlay::set_toast(msg.clone());
                            events.push(format!(
                                "{} (tx#{}) -> wallet=${}, bank=${}",
                                msg, tid, bal.wallet_cash, bal.bank_cash
                            ));
                        }
                        Err(e) => {
                            overlay::set_toast(format!("Cash send failed: {}", e));
                            events.push(format!("Cash send failed: {}", e));
                        }
                    }
                }
            }
            MenuCommand::ResyncPeer => {
                self.world_sync.reset_playout_buffers();
                self.p2_perschar_unavail = None;
                self.reset_p2_anim_state();
                if self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped) {
                    self.natives.reassert_puppet_lockdown(self.p2_ped, true);
                    self.natives.clear_ped_tasks_immediately(self.p2_ped);
                    if let Some((_, pc)) = self.p2_locked_perschar {
                        self.natives.lockdown_perschar(pc);
                    }
                }
                events.push("Resynced Player 2 puppet & all world vehicle playout buffers.".to_string());
            }
            _ => {}
        }
    }

    fn summon_personal_vehicle(
        &mut self,
        me: Entity,
        local_pos: [f32; 3],
        local_heading: f32,
        events: &mut Vec<String>,
    ) {
        if self.my_veh_spawner.is_busy() {
            return;
        }
        if self.my_personal_veh.is_valid() && self.natives.does_entity_exist(self.my_personal_veh) {
            self.natives.remove_blip(&mut self.my_personal_veh_blip);
            self.natives.delete_vehicle(self.my_personal_veh);
            self.my_personal_veh = Entity::NONE;
        }
        let forward = [
            local_pos[0] - local_heading.sin() * 5.0,
            local_pos[1] + local_heading.cos() * 5.0,
            local_pos[2] + 0.5,
        ];
        let key = self.profile.personal_vehicle_key;
        self.my_veh_spawner.start(
            &self.natives,
            SpawnKind::Vehicle,
            key,
            model_key(DEFAULT_P2_VEHICLE_MODEL),
            Vec3::from_arr(forward),
            local_heading,
        );
        self.natives
            .give_weapon_loadout_by_idx(me, self.profile.weapon_loadout_idx as usize);
        events.push(format!(
            "Summoning personal vehicle '{}' (0x{:016X})...",
            self.profile.personal_vehicle_name, key
        ));
    }

    /// Starts switching the local player to NPC preset `idx` (parks our story ped).
    fn start_switch_npc(&mut self, idx: usize, me: Entity, local_pos: [f32; 3], local_heading: f32) {
        if self.local_npc_spawner.is_busy() {
            return;
        }
        let (label, model_name) = NPC_PED_PRESETS
            .get(idx)
            .copied()
            .unwrap_or(NPC_PED_PRESETS[0]);
        if !self.saved_story_ped.is_valid() {
            self.saved_story_ped = me;
        }
        let key = model_key(model_name);
        self.local_npc_spawner.start(
            &self.natives,
            SpawnKind::Ped,
            key,
            model_key(DEFAULT_P2_PED_MODEL),
            Vec3::from_arr(local_pos),
            local_heading,
        );
        self.local_char_job = Some(LocalCharJob::SwitchNpc {
            label: label.to_string(),
        });
        overlay::set_toast(format!("Switching to {}...", label));
    }

    /// Joiner only: the host is playing this protagonist right now, so we may not take it.
    fn story_char_taken_by_host(
        &self,
        char_hash: u32,
        peer_connected: bool,
        remote_player: Option<&PlayerState>,
    ) -> bool {
        self.role == Role::Join
            && peer_connected
            && remote_player.map_or(false, |rp| rules::joiner_conflicts_with_host(rp.char_hash, char_hash))
    }

    /// Applies what the host saved for us (cash, car, weapons, character, clothes). Position is
    /// saved by the host but not restored automatically: in co-op you usually want to be near
    /// the host, and jumping to an old spot can drop you somewhere the map isn't loaded yet.
    #[allow(clippy::too_many_arguments)]
    fn apply_restore(
        &mut self,
        restore: PeerSaveRestore,
        from_backup: bool,
        me: Entity,
        local_pos: [f32; 3],
        local_heading: f32,
        host_char: u32,
        host_name: &str,
        events: &mut Vec<String>,
    ) {
        if let Some(bal) = profile::set_exact_live_balances(
            self.base,
            restore.wallet_cash,
            restore.bank_cash,
            restore.stash_cash,
        ) {
            self.profile.update_balances(&bal);
        }
        if restore.personal_vehicle_key != 0 {
            let vname = if restore.personal_vehicle_name.is_empty() {
                format!("0x{:016X}", restore.personal_vehicle_key)
            } else {
                restore.personal_vehicle_name.clone()
            };
            self.profile
                .set_personal_vehicle(restore.personal_vehicle_key, vname);
        }
        self.profile.set_weapon_loadout(restore.weapon_loadout_idx);
        self.natives
            .give_weapon_loadout_by_idx(me, restore.weapon_loadout_idx as usize);
        if restore.weapon_hash != 0 {
            self.natives.set_current_ped_weapon(me, restore.weapon_hash);
        }

        // Character: the saved protagonist, unless the host is playing it right now
        // (then the character lock puts us on the other one).
        if rules::is_story_char(restore.char_hash) && restore.char_hash != self.local_char_hash {
            if rules::joiner_conflicts_with_host(host_char, restore.char_hash) {
                events.push(format!(
                    "Your saved character {} is being played by the host - keeping you off it",
                    char_display_name(restore.char_hash)
                ));
            } else {
                self.start_switch_story(restore.char_hash, local_pos, local_heading, events);
            }
        } else if !restore.worn_items.is_empty() && self.local_char_hash != 0 {
            let os = OutfitSync {
                char_hash: self.local_char_hash,
                model_key: restore.model_key,
                outfit_hash: restore.outfit_hash,
                worn_items: restore.worn_items.clone(),
            };
            let (applied, _, _) =
                wardrobe::apply_outfit_to_inventory(&self.natives, me, self.local_char_hash, &os);
            if applied {
                self.start_local_clothes_rebuild(self.local_char_hash, local_pos, local_heading, events);
            }
        }

        self.restore_applied_for = Some(host_name.to_string());
        let msg = if from_backup {
            format!(
                "Host had no save for you - restored your local backup (Wallet=${} Bank=${})",
                restore.wallet_cash, restore.bank_cash
            )
        } else {
            format!(
                "Host restored your save! Wallet=${} Bank=${} Car='{}'",
                restore.wallet_cash, restore.bank_cash, self.profile.personal_vehicle_name
            )
        };
        overlay::set_toast(msg.clone());
        events.push(msg);
    }

    /// Takes exclusive script ownership & pauses story schedule/AI on a persistent protagonist
    /// used as Player 2's puppet so single-player AI never takes over.
    fn lock_p2_perschar(&mut self, char_hash: u32, pc: Entity) {
        if let Some((_, old_pc)) = self.p2_locked_perschar {
            if old_pc != pc {
                self.natives.release_perschar_lockdown(old_pc);
            }
        }
        self.natives.lockdown_perschar(pc);
        self.p2_locked_perschar = Some((char_hash, pc));
    }

    /// Cleanly releases persistent protagonist lockdown (on disconnect, rebuild, or player switch).
    fn unlock_p2_perschar(&mut self) {
        if let Some((_, pc)) = self.p2_locked_perschar.take() {
            self.natives.release_perschar_lockdown(pc);
        }
    }

    fn reset_p2_anim_state(&mut self) {
        self.p2_last_task_frame = 0;
        self.p2_last_task_target = None;
        self.p2_last_moving = false;
        self.p2_last_blend = 0.0;
        self.p2_last_weapon = 0;
        self.p2_last_crouched = false;
        self.p2_last_dead = false;
        self.p2_combat_mode = 0;
        self.p2_last_combat_frame = 0;
        self.p2_last_aim_target = [0.0, 0.0, 0.0];
        self.p2_last_shot_seq = 0;
        self.p2_last_idle_turn_frame = 0;
    }

    /// Lets go of the puppet: unlocks protagonist AI if locked, deletes a spawned ped, re-parks
    /// our own story ped if the puppet was wearing it, and leaves a story protagonist to the game.
    fn release_p2_ped(&mut self) {
        self.unlock_p2_perschar();
        self.natives.remove_blip(&mut self.p2_ped_blip);
        if self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped) {
            if self.p2_last_crouched {
                self.natives.set_ped_crouch_movement(self.p2_ped, false, -1);
            }
            if !self.p2_is_perschar {
                self.natives.delete_ped(self.p2_ped);
            } else if self.p2_ped == self.saved_story_ped {
                self.natives.clear_ped_tasks_immediately(self.p2_ped);
                self.natives.set_entity_visible(self.p2_ped, false);
                self.natives.set_entity_collision(self.p2_ped, false);
                self.natives.freeze_entity_position(self.p2_ped, true);
            }
        }
        self.p2_ped = Entity::NONE;
        self.p2_is_perschar = false;
        self.p2_perschar_hash = 0;
        self.p2_ped_model_key = 0;
        self.p2_requested_model = 0;
        self.p2_last_applied_outfit = None;
        self.reset_p2_anim_state();
    }

    fn current_body(&self) -> PuppetBody {
        if self.p2_is_perschar {
            PuppetBody::Perschar(self.p2_perschar_hash)
        } else {
            PuppetBody::Model(self.p2_requested_model)
        }
    }

    /// What Player 2's puppet should be: their protagonist when it is free in our world and
    /// unlocked in our save, otherwise a plain ped of their model.
    fn desired_body(&mut self, rp: &PlayerState) -> PuppetBody {
        let model = if rp.model_key != 0 {
            rp.model_key
        } else {
            model_key(DEFAULT_P2_PED_MODEL)
        };
        if !rules::is_story_char(rp.char_hash) || rp.char_hash == self.local_char_hash {
            return PuppetBody::Model(model);
        }
        if let Some((h, f)) = self.p2_perschar_unavail {
            if h == rp.char_hash && self.frames_run.saturating_sub(f) < PERSCHAR_RECHECK_FRAMES {
                return PuppetBody::Model(model);
            }
        }
        let pc = self.natives.create_persistent_character(rp.char_hash);
        if self.natives.is_persistent_character_valid(pc) {
            self.p2_perschar_unavail = None;
            PuppetBody::Perschar(rp.char_hash)
        } else {
            self.p2_perschar_unavail = Some((rp.char_hash, self.frames_run));
            PuppetBody::Model(model)
        }
    }

    /// The seat to put Player 2 in: the one they use, or the first free one of the common
    /// seats if that is taken (never pulls the local player or anyone else out).
    fn pick_seat(&self, veh: Entity, wanted: i32) -> Option<i32> {
        let free_for_p2 = |seat: i32| {
            let who = self.natives.get_ped_in_vehicle_seat(veh, seat);
            who == self.p2_ped || !who.is_valid() || !self.natives.does_entity_exist(who)
        };
        if free_for_p2(wanted) {
            return Some(wanted);
        }
        [-1, 0, 1, 2].iter().copied().find(|&s| s != wanted && free_for_p2(s))
    }

    fn start_switch_story(
        &mut self,
        char_hash: u32,
        saved_pos: [f32; 3],
        saved_heading: f32,
        events: &mut Vec<String>,
    ) {
        let pc = self.natives.create_persistent_character(char_hash);
        if !self.natives.is_persistent_character_valid(pc) {
            let msg = format!(
                "{} is not unlocked/available in this save yet!",
                char_display_name(char_hash)
            );
            overlay::set_toast(msg.clone());
            events.push(msg);
            return;
        }
        let existing = self.natives.get_perschar_ped_index(pc);
        if !self.natives.does_entity_exist(existing) {
            let _ = self.natives.force_spawn_perschar(pc);
        }
        overlay::set_toast(format!("Switching to {}...", char_display_name(char_hash)));
        self.local_char_job = Some(LocalCharJob::SwitchStory {
            char_hash,
            pc,
            saved_pos,
            saved_heading,
            frames: 0,
        });
    }

    fn start_local_clothes_rebuild(
        &mut self,
        char_hash: u32,
        saved_pos: [f32; 3],
        saved_heading: f32,
        events: &mut Vec<String>,
    ) {
        let pc = self.natives.create_persistent_character(char_hash);
        if !self.natives.is_persistent_character_valid(pc) {
            return;
        }
        if self.local_npc_spawner.is_busy() {
            return;
        }
        self.local_npc_spawner.start(
            &self.natives,
            SpawnKind::Ped,
            model_key(DEFAULT_P2_PED_MODEL),
            model_key(DEFAULT_P2_PED_MODEL),
            Vec3::from_arr([saved_pos[0], saved_pos[1], saved_pos[2] - 10.0]),
            saved_heading,
        );
        self.local_char_job = Some(LocalCharJob::RebuildClothes {
            char_hash,
            pc,
            saved_pos,
            saved_heading,
            temp_ped: Entity::NONE,
            stage: 0,
            frames: 0,
        });
        events.push(format!(
            "Rebuilding {} to apply new clothes...",
            char_display_name(char_hash)
        ));
    }

    /// Returns `true` when an outfit/character change completed and should be synced immediately.
    fn tick_local_char_job(
        &mut self,
        me: Entity,
        local_pos: [f32; 3],
        local_heading: f32,
        events: &mut Vec<String>,
    ) -> bool {
        let Some(job) = self.local_char_job.take() else {
            return false;
        };
        match job {
            LocalCharJob::SwitchStory {
                char_hash,
                pc,
                saved_pos,
                saved_heading,
                frames,
            } => {
                let target = self.natives.get_perschar_ped_index(pc);
                if self.natives.does_entity_exist(target) {
                    // If P2 was currently borrowing/locking this protagonist, cleanly unlock & release first!
                    if self.p2_ped == target
                        || self.p2_locked_perschar.map(|(h, _)| h) == Some(char_hash)
                    {
                        self.release_p2_ped();
                        // It was a puppet: drop its scripted walk/aim before we play it.
                        self.natives.clear_ped_tasks_immediately(target);
                    }
                    self.natives.release_perschar_lockdown(pc);
                    // Puppets and parked story peds are made invincible; we play this one.
                    self.natives.reset_entity_alpha(target);
                    self.natives.set_entity_invincible(target, false);
                    self.natives.freeze_entity_position(target, false);
                    self.natives.set_entity_collision(target, true);
                    self.natives.set_entity_visible(target, true);
                    self.natives
                        .set_entity_coords_no_offset(target, Vec3::from_arr(saved_pos));
                    self.natives.set_entity_heading(target, saved_heading);
                    self.natives.change_player_ped(target);

                    if self.borrowed_npc_ped.is_valid()
                        && self.natives.does_entity_exist(self.borrowed_npc_ped)
                    {
                        self.natives.delete_ped(self.borrowed_npc_ped);
                    }
                    self.borrowed_npc_ped = Entity::NONE;
                    self.saved_story_ped = Entity::NONE;
                    self.local_char_hash = char_hash;

                    let (inv, entries) = wardrobe::scan_wardrobe(&self.natives, target);
                    self.local_wardrobe_inv = inv;
                    let ui_list: Vec<WardrobeMenuItem> = entries
                        .iter()
                        .map(|e| WardrobeMenuItem {
                            item_id: e.item_id,
                            slot: e.slot,
                            worn: e.worn,
                        })
                        .collect();
                    self.local_wardrobe = entries;
                    overlay::update_snapshot(|s| s.wardrobe_items = ui_list);

                    let mkey = self.natives.get_entity_model(target);
                    self.last_local_outfit =
                        Some(wardrobe::capture_outfit(&self.natives, target, char_hash, mkey));
                    let msg = format!("Switched to {}!", char_display_name(char_hash));
                    overlay::set_toast(msg.clone());
                    events.push(msg);
                    true
                } else if frames >= 180 {
                    overlay::set_toast("Character switch timed out");
                    false
                } else {
                    if frames % 45 == 0 {
                        let _ = self.natives.force_spawn_perschar(pc);
                    }
                    self.local_char_job = Some(LocalCharJob::SwitchStory {
                        char_hash,
                        pc,
                        saved_pos,
                        saved_heading,
                        frames: frames + 1,
                    });
                    false
                }
            }
            LocalCharJob::SwitchNpc { label } => {
                match self
                    .local_npc_spawner
                    .tick(&mut self.spawn_ctx, &self.natives)
                {
                    SpawnOutcome::Pending => {
                        self.local_char_job = Some(LocalCharJob::SwitchNpc { label });
                        false
                    }
                    SpawnOutcome::Ready(npc, key) => {
                        self.natives.set_entity_visible(npc, true);
                        self.natives.set_entity_as_mission_entity(npc);
                        self.natives
                            .set_entity_coords_no_offset(npc, Vec3::from_arr(local_pos));
                        self.natives.set_entity_heading(npc, local_heading);
                        self.natives.change_player_ped(npc);
                        self.natives.give_weapon_loadout_by_idx(
                            npc,
                            self.profile.weapon_loadout_idx as usize,
                        );

                        if self.borrowed_npc_ped.is_valid()
                            && self.borrowed_npc_ped != npc
                            && self.natives.does_entity_exist(self.borrowed_npc_ped)
                        {
                            self.natives.delete_ped(self.borrowed_npc_ped);
                        }
                        self.borrowed_npc_ped = npc;

                        // Park our story ped, unless Player 2's puppet is wearing it.
                        if self.saved_story_ped.is_valid()
                            && self.saved_story_ped != npc
                            && self.saved_story_ped != self.p2_ped
                        {
                            self.natives.set_entity_visible(self.saved_story_ped, false);
                            self.natives
                                .set_entity_collision(self.saved_story_ped, false);
                            self.natives
                                .freeze_entity_position(self.saved_story_ped, true);
                            self.natives
                                .set_entity_invincible(self.saved_story_ped, true);
                        }

                        self.local_char_hash = 0;
                        self.last_local_outfit = Some(OutfitSync {
                            char_hash: 0,
                            model_key: key,
                            outfit_hash: 0,
                            worn_items: Vec::new(),
                        });
                        overlay::set_toast(format!("Switched to {}!", label));
                        events.push(format!("Switched local player to NPC '{}' (0x{:016X})", label, key));
                        true
                    }
                    SpawnOutcome::Failed(e) => {
                        overlay::set_toast("NPC switch failed");
                        events.push(format!("NPC switch failed: {}", e));
                        false
                    }
                }
            }
            LocalCharJob::RebuildClothes {
                char_hash,
                pc,
                saved_pos,
                saved_heading,
                temp_ped,
                stage,
                frames,
            } => {
                match stage {
                    0 => match self
                        .local_npc_spawner
                        .tick(&mut self.spawn_ctx, &self.natives)
                    {
                        SpawnOutcome::Pending => {
                            self.local_char_job = Some(LocalCharJob::RebuildClothes {
                                char_hash,
                                pc,
                                saved_pos,
                                saved_heading,
                                temp_ped,
                                stage: 0,
                                frames: frames + 1,
                            });
                            false
                        }
                        SpawnOutcome::Ready(tmp, _) => {
                            self.natives.set_entity_visible(tmp, false);
                            self.natives.change_player_ped(tmp);
                            self.natives.force_despawn_perschar(pc);
                            self.local_char_job = Some(LocalCharJob::RebuildClothes {
                                char_hash,
                                pc,
                                saved_pos,
                                saved_heading,
                                temp_ped: tmp,
                                stage: 1,
                                frames: 0,
                            });
                            false
                        }
                        SpawnOutcome::Failed(e) => {
                            events.push(format!("Clothes rebuild stand-in failed: {}", e));
                            false
                        }
                    },
                    1 => {
                        let old = self.natives.get_perschar_ped_index(pc);
                        if !self.natives.does_entity_exist(old) || frames >= 45 {
                            let _ = self.natives.force_spawn_perschar(pc);
                            self.local_char_job = Some(LocalCharJob::RebuildClothes {
                                char_hash,
                                pc,
                                saved_pos,
                                saved_heading,
                                temp_ped,
                                stage: 2,
                                frames: 0,
                            });
                        } else {
                            self.local_char_job = Some(LocalCharJob::RebuildClothes {
                                char_hash,
                                pc,
                                saved_pos,
                                saved_heading,
                                temp_ped,
                                stage: 1,
                                frames: frames + 1,
                            });
                        }
                        false
                    }
                    _ => {
                        let new_ped = self.natives.get_perschar_ped_index(pc);
                        if self.natives.does_entity_exist(new_ped) {
                            self.natives.set_entity_visible(new_ped, true);
                            self.natives
                                .set_entity_coords_no_offset(new_ped, Vec3::from_arr(saved_pos));
                            self.natives.set_entity_heading(new_ped, saved_heading);
                            self.natives.change_player_ped(new_ped);
                            if temp_ped.is_valid() && self.natives.does_entity_exist(temp_ped) {
                                self.natives.delete_ped(temp_ped);
                            }
                            let mkey = self.natives.get_entity_model(new_ped);
                            self.last_local_outfit = Some(wardrobe::capture_outfit(
                                &self.natives,
                                new_ped,
                                char_hash,
                                mkey,
                            ));
                            overlay::set_toast("Clothes updated & synced!");
                            true
                        } else if frames >= 150 {
                            if temp_ped.is_valid() && temp_ped != me {
                                self.natives.delete_ped(temp_ped);
                            }
                            overlay::set_toast("Clothes rebuild timed out");
                            false
                        } else {
                            self.local_char_job = Some(LocalCharJob::RebuildClothes {
                                char_hash,
                                pc,
                                saved_pos,
                                saved_heading,
                                temp_ped,
                                stage: 2,
                                frames: frames + 1,
                            });
                            false
                        }
                    }
                }
            }
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn sync_player2(
        &mut self,
        local_me: Entity,
        remote_player: Option<&PlayerState>,
        remote_vehicle: Option<&VehicleState>,
        remote_outfit: Option<&OutfitSync>,
        ident_stable: bool,
        events: &mut Vec<String>,
    ) {
        // --- A. Player 2's body (puppet ped: their Jason/Lucia, or a ped of their model) ---
        if self.p2_ped.is_valid() && self.p2_ped == local_me {
            // Never puppet our own controlled protagonist ped!
            self.release_p2_ped();
        }
        let p2_alive = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        if !p2_alive {
            if self.p2_perschar_job.is_none() {
                self.unlock_p2_perschar();
            }
            self.p2_ped = Entity::NONE;
            self.p2_is_perschar = false;
            self.p2_perschar_hash = 0;
            self.natives.remove_blip(&mut self.p2_ped_blip);
            self.reset_p2_anim_state();
        }

        if let Some(rp) = remote_player {
            // Both on the same protagonist: the joiner's game moves the joiner off it (see the
            // character lock). Until then keep the puppet we have instead of rebuilding it.
            let same_story_char =
                rules::is_story_char(rp.char_hash) && rp.char_hash == self.local_char_hash;
            if same_story_char && ident_stable && !self.p2_same_char_notified {
                self.p2_same_char_notified = true;
                let other = char_display_name(rules::other_story_char(rp.char_hash));
                if self.role == Role::Host {
                    overlay::set_toast(format!(
                        "Player 2 is also on {} - their game moves them to {}",
                        char_display_name(rp.char_hash),
                        other
                    ));
                }
                events.push(format!(
                    "Both players are on {} (the host keeps it, the joiner moves to {})",
                    char_display_name(rp.char_hash),
                    other
                ));
            } else if !same_story_char {
                self.p2_same_char_notified = false;
            }

            // Rebuild only once their character/model has held for a moment.
            if p2_alive
                && ident_stable
                && !same_story_char
                && self.p2_perschar_job.is_none()
                && !self.p2_ped_spawner.is_busy()
            {
                let current = self.current_body();
                let still_right = current == PuppetBody::Perschar(rp.char_hash);
                if !still_right {
                    let want = self.desired_body(rp);
                    if want != current {
                        events.push(format!(
                            "Rebuilding Player 2: {} -> {}",
                            current.describe(),
                            want.describe()
                        ));
                        self.release_p2_ped();
                        self.p2_rebuilds += 1;
                    }
                }
            }

            let alive_now = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
            if !alive_now && self.p2_perschar_job.is_none() && !self.p2_ped_spawner.is_busy() {
                if self.p2_ped_spawn_cooldown > 0 {
                    self.p2_ped_spawn_cooldown -= 1;
                } else if ident_stable && is_valid_world_pos(rp.pos) {
                    match self.desired_body(rp) {
                        PuppetBody::Perschar(char_hash) => {
                            let pc = self.natives.create_persistent_character(char_hash);
                            if self.natives.is_persistent_character_valid(pc) {
                                // Pull the persistent protagonist's world anchor next to Player 2 BEFORE spawning
                                // so RAGE 9 streams them in locally instead of miles away at a story safehouse!
                                self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                                let existing = self.natives.get_perschar_ped_index(pc);
                                if !self.natives.does_entity_exist(existing) {
                                    let _ = self.natives.force_spawn_perschar(pc);
                                }
                                self.p2_perschar_job = Some(P2PerscharJob::Spawning {
                                    char_hash,
                                    pc,
                                    frames: 0,
                                });
                                events.push(format!(
                                    "Claiming persistent {} for Player 2...",
                                    char_display_name(char_hash)
                                ));
                            } else {
                                self.p2_perschar_unavail = Some((char_hash, self.frames_run));
                                self.p2_ped_spawn_cooldown = 15;
                            }
                        }
                        PuppetBody::Model(model) => {
                            self.p2_requested_model = model;
                            self.p2_ped_spawner.start(
                                &self.natives,
                                SpawnKind::Ped,
                                model,
                                model_key(DEFAULT_P2_PED_MODEL),
                                Vec3::from_arr(rp.pos),
                                rp.heading,
                            );
                            events.push(format!(
                                "Spawning Player 2 ped (model=0x{:016X})...",
                                model
                            ));
                        }
                    }
                }
            }
        }

        // Advance P2 persistent character spawn / clothes rebuild job
        if let Some(pjob) = self.p2_perschar_job.take() {
            match pjob {
                P2PerscharJob::Spawning {
                    char_hash,
                    pc,
                    frames,
                } => {
                    let ped = self.natives.get_perschar_ped_index(pc);
                    if self.natives.does_entity_exist(ped) && ped != local_me {
                        self.lock_p2_perschar(char_hash, pc);
                        self.natives.harden_puppet_ped(ped);
                        // It may be our own parked story ped (frozen, no collision).
                        self.natives.freeze_entity_position(ped, false);
                        self.natives.set_entity_collision(ped, true);
                        self.natives.give_basic_weapon_loadout(ped);
                        if let Some(rp) = remote_player {
                            if is_valid_world_pos(rp.pos) {
                                self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                                self.natives
                                    .set_entity_coords_no_offset(ped, Vec3::from_arr(rp.pos));
                                self.natives.set_entity_heading(ped, rp.heading);
                            }
                        }
                        self.p2_ped = ped;
                        self.p2_is_perschar = true;
                        self.p2_perschar_hash = char_hash;
                        self.p2_ped_model_key = self.natives.get_entity_model(ped);
                        self.reset_p2_anim_state();
                        let pos = self
                            .natives
                            .get_entity_coords(ped)
                            .unwrap_or_default();
                        attach_blip(
                            &self.natives,
                            &mut self.p2_ped_blip,
                            ped,
                            pos,
                            "blip_style_friendly",
                            "blip_npc_large",
                            true,
                        );
                        events.push(format!(
                            "PLAYER 2 ({}) VISIBLE IN WORLD (AI LOCKED + CLOTHES SYNC)!",
                            char_display_name(char_hash)
                        ));
                    } else if frames >= 120 {
                        // Fall back cleanly to a model ped so Player 2 is ALWAYS visible!
                        self.p2_perschar_unavail = Some((char_hash, self.frames_run));
                        self.p2_ped_spawn_cooldown = 15;
                        events.push(format!(
                            "Persistent {} did not materialize after 120 frames — falling back to ped model",
                            char_display_name(char_hash)
                        ));
                    } else {
                        if frames % 35 == 10 {
                            if let Some(rp) = remote_player {
                                if is_valid_world_pos(rp.pos) {
                                    self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                                }
                            }
                            let _ = self.natives.force_spawn_perschar(pc);
                        }
                        self.p2_perschar_job = Some(P2PerscharJob::Spawning {
                            char_hash,
                            pc,
                            frames: frames + 1,
                        });
                    }
                }
                P2PerscharJob::RebuildingClothes {
                    char_hash,
                    pc,
                    stage,
                    frames,
                } => {
                    if stage == 0 {
                        let old = self.natives.get_perschar_ped_index(pc);
                        if !self.natives.does_entity_exist(old) || frames >= 45 {
                            if let Some(rp) = remote_player {
                                if is_valid_world_pos(rp.pos) {
                                    self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                                }
                            }
                            let _ = self.natives.force_spawn_perschar(pc);
                            self.p2_perschar_job = Some(P2PerscharJob::RebuildingClothes {
                                char_hash,
                                pc,
                                stage: 1,
                                frames: 0,
                            });
                        } else {
                            self.p2_perschar_job = Some(P2PerscharJob::RebuildingClothes {
                                char_hash,
                                pc,
                                stage: 0,
                                frames: frames + 1,
                            });
                        }
                    } else {
                        let new_ped = self.natives.get_perschar_ped_index(pc);
                        if self.natives.does_entity_exist(new_ped) && new_ped != local_me {
                            self.lock_p2_perschar(char_hash, pc);
                            self.natives.harden_puppet_ped(new_ped);
                            self.natives.freeze_entity_position(new_ped, false);
                            self.natives.set_entity_collision(new_ped, true);
                            self.natives.give_basic_weapon_loadout(new_ped);
                            if let Some(rp) = remote_player {
                                if is_valid_world_pos(rp.pos) {
                                    self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                                    self.natives.set_entity_coords_no_offset(
                                        new_ped,
                                        Vec3::from_arr(rp.pos),
                                    );
                                    self.natives.set_entity_heading(new_ped, rp.heading);
                                }
                            }
                            self.p2_ped = new_ped;
                            self.p2_is_perschar = true;
                            self.p2_perschar_hash = char_hash;
                            self.reset_p2_anim_state();
                            let pos = self.natives.get_entity_coords(new_ped).unwrap_or_default();
                            attach_blip(
                                &self.natives,
                                &mut self.p2_ped_blip,
                                new_ped,
                                pos,
                                "blip_style_friendly",
                                "blip_npc_large",
                                true,
                            );
                            events.push(format!(
                                "Applied Player 2 synced clothes to {}!",
                                char_display_name(char_hash)
                            ));
                        } else if frames >= 120 {
                            self.p2_perschar_unavail = Some((char_hash, self.frames_run));
                            self.p2_ped_spawn_cooldown = 15;
                            events.push(format!(
                                "Clothes rebuild for {} timed out — falling back to ped model",
                                char_display_name(char_hash)
                            ));
                        } else {
                            if frames % 35 == 10 {
                                let _ = self.natives.force_spawn_perschar(pc);
                            }
                            self.p2_perschar_job = Some(P2PerscharJob::RebuildingClothes {
                                char_hash,
                                pc,
                                stage: 1,
                                frames: frames + 1,
                            });
                        }
                    }
                }
            }
        }

        // Advance async non-perschar P2 ped spawner
        match self.p2_ped_spawner.tick(&mut self.spawn_ctx, &self.natives) {
            SpawnOutcome::Pending => {}
            SpawnOutcome::Ready(ped, actual_key) => {
                self.natives.harden_puppet_ped(ped);
                self.natives.freeze_entity_position(ped, false);
                self.natives.set_entity_collision(ped, true);
                self.natives.give_basic_weapon_loadout(ped);
                self.p2_ped = ped;
                self.p2_ped_model_key = actual_key;
                self.p2_is_perschar = false;
                self.p2_perschar_hash = 0;
                self.reset_p2_anim_state();
                let pos = self
                    .natives
                    .get_entity_coords(ped)
                    .or_else(|| remote_player.map(|r| Vec3::from_arr(r.pos)))
                    .unwrap_or_default();
                attach_blip(
                    &self.natives,
                    &mut self.p2_ped_blip,
                    ped,
                    pos,
                    "blip_style_friendly",
                    "blip_npc_large",
                    true,
                );
                events.push(format!(
                    "PLAYER 2 PED VISIBLE IN WORLD! (model=0x{:016X}, blip={})",
                    actual_key, self.p2_ped_blip
                ));
            }
            SpawnOutcome::Failed(e) => {
                self.p2_ped_spawn_cooldown = 90;
                events.push(format!("Player 2 ped spawn failed (will retry): {}", e));
            }
        }

        // Apply synced clothes when Player 2 is a persistent story character (Jason / Lucia)
        if self.p2_is_perschar
            && self.p2_perschar_hash != 0
            && self.p2_perschar_job.is_none()
            && self.p2_ped.is_valid()
            && self.natives.does_entity_exist(self.p2_ped)
        {
            if let Some(ro) = remote_outfit {
                if ro.char_hash == self.p2_perschar_hash
                    && self.p2_last_applied_outfit.as_ref() != Some(ro)
                {
                    let (changed, matched, total) = wardrobe::apply_outfit_to_inventory(
                        &self.natives,
                        self.p2_ped,
                        self.p2_perschar_hash,
                        ro,
                    );
                    self.p2_last_applied_outfit = Some(ro.clone());
                    events.push(format!(
                        "Wardrobe sync for {}: matched {}/{} worn items (preset=0x{:08X}, rebuild={})",
                        char_display_name(self.p2_perschar_hash),
                        matched,
                        total,
                        ro.outfit_hash,
                        changed
                    ));
                    if changed {
                        let pc = self.natives.create_persistent_character(self.p2_perschar_hash);
                        if self.natives.is_persistent_character_valid(pc) {
                            self.unlock_p2_perschar();
                            self.natives.force_despawn_perschar(pc);
                            self.p2_perschar_job = Some(P2PerscharJob::RebuildingClothes {
                                char_hash: self.p2_perschar_hash,
                                pc,
                                stage: 0,
                                frames: 0,
                            });
                        }
                    }
                }
            }
        }

        // --- B. Unified seating, protagonist lockdown watchdog, animations, aiming & shooting ---
        let p2_ok = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        if !p2_ok {
            return;
        }
        let Some(rp) = remote_player else {
            return;
        };
        self.p2_moves += 1;

        let remote_dead = (rp.flags & FLAG_DEAD) != 0;

        // 1. Periodic visibility & protagonist AI lockdown watchdog (every 30 frames)
        if self.frames_run % 30 == 0 {
            self.natives.reassert_puppet_lockdown(self.p2_ped, !remote_dead);
            if self.p2_is_perschar {
                if let Some((_, pc)) = self.p2_locked_perschar {
                    self.natives.lockdown_perschar(pc);
                    if is_valid_world_pos(rp.pos) {
                        self.natives.warp_perschar_position(pc, Vec3::from_arr(rp.pos));
                    }
                }
            }
        }

        // 2. Death & revive synchronization
        if remote_dead {
            if !self.p2_last_dead {
                self.p2_last_dead = true;
                self.natives.set_entity_invincible(self.p2_ped, false);
                self.natives.set_entity_health(self.p2_ped, 0);
                self.p2_combat_mode = 0;
                self.p2_last_moving = false;
                self.p2_last_task_target = None;
            }
            if self.p2_ped_blip != 0 && self.natives.does_blip_exist(self.p2_ped_blip) {
                if let Some(c) = self.natives.get_entity_coords(self.p2_ped) {
                    self.natives.blip_set_coords(self.p2_ped_blip, c);
                }
            }
            return;
        } else if self.p2_last_dead || self.natives.is_ped_dead_or_dying(self.p2_ped) {
            self.p2_last_dead = false;
            if let Some((_, pc)) = self.p2_locked_perschar {
                self.natives.revive_perschar(pc);
            }
            let target_hp = (rp.max_health as i32).max(200);
            self.natives.set_entity_health(self.p2_ped, target_hp);
            self.natives.set_entity_invincible(self.p2_ped, true);
            self.natives.clear_ped_tasks_immediately(self.p2_ped);
            self.p2_combat_mode = 0;
            self.p2_last_moving = false;
            self.p2_last_task_target = None;
        }

        // 3. Weapon sync (keep ammo infinite so CTaskGun always produces live tracers & recoil)
        if rp.weapon_hash != 0 && rp.weapon_hash != self.p2_last_weapon {
            self.natives.set_ped_infinite_ammo_all(self.p2_ped, true);
            self.natives.set_ped_infinite_ammo_clip(self.p2_ped, true);
            self.natives.set_current_ped_weapon(self.p2_ped, rp.weapon_hash);
            self.p2_last_weapon = rp.weapon_hash;
        }

        // 4. Shared-ride vehicle seating (resolved through unified WorldSyncRuntime — ZERO duplicate cars!)
        let p2_in_veh = (rp.flags & FLAG_IN_VEHICLE) != 0
            || remote_vehicle.map(|v| v.occupied).unwrap_or(false);

        if p2_in_veh {
            let veh_net_id = if rp.veh_net_id != 0 {
                rp.veh_net_id
            } else {
                remote_vehicle.map(|v| v.net_id).unwrap_or(0)
            };
            let veh_pos_hint = remote_vehicle.map(|v| v.pos).unwrap_or(rp.pos);
            let veh_model_hint = remote_vehicle.map(|v| v.model_key).unwrap_or(0);
            let seat_car = self.world_sync.find_vehicle_for_remote(
                &self.natives,
                veh_net_id,
                veh_pos_hint,
                veh_model_hint,
            );

            if let Some(car) = seat_car {
                self.p2_last_task_target = None;
                self.p2_last_moving = false;
                self.p2_combat_mode = 0;
                if self.p2_last_crouched {
                    self.natives.set_ped_crouch_movement(self.p2_ped, false, -1);
                    self.p2_last_crouched = false;
                }
                let wanted = if rp.seat_index != SEAT_NONE {
                    rp.seat_index as i32
                } else {
                    remote_vehicle.map(|v| v.seat_index as i32).unwrap_or(-1)
                };
                if let Some(seat) = self.pick_seat(car, wanted) {
                    if self.natives.get_ped_in_vehicle_seat(car, seat) != self.p2_ped {
                        self.natives.set_ped_into_vehicle(self.p2_ped, car, seat);
                    }
                }
            } else if is_valid_world_pos(rp.pos) {
                // Vehicle is still streaming in: hold P2 cleanly at vehicle coordinates without
                // kicking them out of an existing car or making them sprint down the highway on foot!
                if !self.natives.is_ped_in_any_vehicle(self.p2_ped) {
                    let cur = self
                        .natives
                        .get_entity_coords(self.p2_ped)
                        .map(|v| v.to_arr())
                        .unwrap_or(rp.pos);
                    if dist3(cur, rp.pos) > 3.5 {
                        self.natives
                            .set_entity_coords_no_offset(self.p2_ped, Vec3::from_arr(rp.pos));
                        self.natives.set_entity_heading(self.p2_ped, rp.heading);
                    }
                    self.natives
                        .set_entity_velocity(self.p2_ped, Vec3::from_arr(rp.vel));
                }
            }
        } else if is_valid_world_pos(rp.pos) {
            // 5. On-foot locomotion, crouch, jumping/falling, aiming & shooting
            if self.natives.is_ped_in_any_vehicle(self.p2_ped) {
                self.natives.task_leave_any_vehicle(self.p2_ped);
                self.p2_last_task_target = None;
                self.p2_last_moving = false;
                self.p2_combat_mode = 0;
            } else {
                let want_crouch = (rp.flags & FLAG_CROUCHING) != 0;
                if want_crouch != self.p2_last_crouched {
                    self.natives
                        .set_ped_crouch_movement(self.p2_ped, want_crouch, -1);
                    self.p2_last_crouched = want_crouch;
                }

                let cur = self
                    .natives
                    .get_entity_coords(self.p2_ped)
                    .map(|v| v.to_arr())
                    .unwrap_or(rp.pos);
                let dx = rp.pos[0] - cur[0];
                let dy = rp.pos[1] - cur[1];
                let dz = rp.pos[2] - cur[2];
                let dist_xy = (dx * dx + dy * dy).sqrt();
                let dist_3d = (dx * dx + dy * dy + dz * dz).sqrt();
                let vel_xy = (rp.vel[0] * rp.vel[0] + rp.vel[1] * rp.vel[1]).sqrt();
                let eff_speed = rp.speed.max(vel_xy);
                let is_airborne = (rp.flags & (FLAG_JUMPING | FLAG_FALLING)) != 0;

                let shot_bumped = rp.shot_seq != 0 && rp.shot_seq != self.p2_last_shot_seq;
                if shot_bumped {
                    self.p2_last_shot_seq = rp.shot_seq;
                }
                let want_fire = (rp.flags & FLAG_FIRING) != 0 || shot_bumped;
                let want_aim = want_fire || (rp.flags & FLAG_AIMING) != 0;
                let want_combat: u8 = if want_fire {
                    2
                } else if want_aim {
                    1
                } else {
                    0
                };
                let aim_pt = if is_valid_world_pos(rp.aim_target) {
                    rp.aim_target
                } else {
                    [
                        rp.pos[0] - rp.heading.sin() * 25.0,
                        rp.pos[1] + rp.heading.cos() * 25.0,
                        rp.pos[2] + 0.65,
                    ]
                };

                if dist_3d > 10.0 || (!is_airborne && dz.abs() > 3.2) {
                    self.natives.clear_ped_tasks_immediately(self.p2_ped);
                    self.natives
                        .set_entity_coords_no_offset(self.p2_ped, Vec3::from_arr(rp.pos));
                    self.natives.set_entity_heading(self.p2_ped, rp.heading);
                    self.p2_last_task_target = None;
                    self.p2_last_moving = false;
                    self.p2_combat_mode = 0;
                } else if want_combat != 0 {
                    // Aiming or Shooting via binary-verified RAGE 9 CTaskGun (WCT_AIM=5, WCT_FIRE=8)
                    let mode_changed = want_combat != self.p2_combat_mode;
                    let aim_shifted = dist3(self.p2_last_aim_target, aim_pt) > 0.65;
                    let interval = self.frames_run.saturating_sub(self.p2_last_combat_frame) >= 6;
                    if mode_changed || shot_bumped || (aim_shifted && interval) {
                        self.p2_combat_mode = want_combat;
                        self.p2_last_combat_frame = self.frames_run;
                        self.p2_last_aim_target = aim_pt;
                        self.p2_last_moving = false;
                        self.p2_last_task_target = None;
                        let armed = rp.weapon_hash != 0 && rp.weapon_hash != WEAPON_UNARMED;
                        if armed {
                            let wct = if want_combat == 2 { WCT_FIRE } else { WCT_AIM };
                            self.natives
                                .task_gun_at_coord(self.p2_ped, Vec3::from_arr(aim_pt), wct, 0);
                        } else {
                            self.natives.task_turn_ped_to_face_coord(
                                self.p2_ped,
                                Vec3::from_arr(aim_pt),
                                500,
                            );
                        }
                    }
                    // Allow strafing / combat movement while aiming WITHOUT clearing CTaskGun!
                    if eff_speed > 0.15 || dist_xy > 0.35 {
                        let vz = if is_airborne { rp.vel[2] } else { 0.0 };
                        let v_corr = [
                            (rp.vel[0] + dx * 2.6).clamp(-8.0, 8.0),
                            (rp.vel[1] + dy * 2.6).clamp(-8.0, 8.0),
                            vz,
                        ];
                        self.natives
                            .set_entity_velocity(self.p2_ped, Vec3::from_arr(v_corr));
                    }
                } else if is_airborne {
                    // Jump / vault / fall: track full 3D velocity & heading cleanly
                    if self.p2_combat_mode != 0 {
                        self.natives.clear_ped_tasks_immediately(self.p2_ped);
                        self.p2_combat_mode = 0;
                    }
                    let v_air = [
                        (rp.vel[0] + dx * 2.2).clamp(-12.0, 12.0),
                        (rp.vel[1] + dy * 2.2).clamp(-12.0, 12.0),
                        (rp.vel[2] + dz * 1.5).clamp(-18.0, 14.0),
                    ];
                    self.natives
                        .set_entity_velocity(self.p2_ped, Vec3::from_arr(v_air));
                    let cur_h = self.natives.get_entity_heading(self.p2_ped);
                    self.natives
                        .set_entity_heading(self.p2_ped, lerp_angle_rad(cur_h, rp.heading, 0.35));
                    self.p2_last_moving = false;
                    self.p2_last_task_target = None;
                } else if eff_speed > 0.18 || dist_xy > 0.30 {
                    // Continuous RAGE 9 moveBlendRatio: 1.0 = walk, 2.0 = jog, 3.0 = sprint
                    if self.p2_combat_mode != 0 {
                        self.p2_combat_mode = 0;
                        self.p2_last_moving = false;
                    }
                    let mut blend = if want_crouch {
                        1.0 + (eff_speed / 2.2).clamp(0.0, 1.0) * 0.45
                    } else if (rp.flags & FLAG_SPRINTING) != 0 || eff_speed > 4.4 {
                        3.0
                    } else if eff_speed > 2.2 {
                        1.6 + ((eff_speed - 2.2) / 2.2).clamp(0.0, 1.0) * 1.1
                    } else {
                        1.0 + (eff_speed / 2.2).clamp(0.0, 1.0) * 0.6
                    };
                    if dist_xy > 2.4 {
                        blend = 3.0;
                    } else if dist_xy > 1.2 {
                        blend = blend.max(2.1);
                    }

                    // Project a continuous forward carrot so RAGE locomotion never stutters between updates
                    let (dir_x, dir_y) = if vel_xy > 0.25 {
                        (rp.vel[0] / vel_xy, rp.vel[1] / vel_xy)
                    } else if dist_xy > 0.05 {
                        (dx / dist_xy, dy / dist_xy)
                    } else {
                        (-rp.heading.sin(), rp.heading.cos())
                    };
                    let lead = (eff_speed * 0.45 + 0.85).clamp(0.85, 3.0);
                    let lookahead = [
                        rp.pos[0] + dir_x * lead,
                        rp.pos[1] + dir_y * lead,
                        rp.pos[2],
                    ];

                    let target_shifted = self
                        .p2_last_task_target
                        .map(|prev| dist3(prev, lookahead) > 0.35)
                        .unwrap_or(true);
                    let blend_changed = (blend - self.p2_last_blend).abs() > 0.35;
                    let interval_elapsed =
                        self.frames_run.saturating_sub(self.p2_last_task_frame) >= 6;

                    if !self.p2_last_moving
                        || blend_changed
                        || (target_shifted && interval_elapsed)
                    {
                        self.p2_last_task_frame = self.frames_run;
                        self.p2_last_task_target = Some(lookahead);
                        self.p2_last_moving = true;
                        self.p2_last_blend = blend;
                        self.natives.task_go_straight_to_coord(
                            self.p2_ped,
                            Vec3::from_arr(lookahead),
                            blend,
                            rp.heading,
                        );
                    }

                    // Gentle velocity spring when lagging > 0.55m (keeps ped glued without killing leg anims!)
                    if dist_xy > 0.55 {
                        let vz = if rp.vel[2] > 1.8 && dz > 0.35 {
                            rp.vel[2]
                        } else {
                            0.0
                        };
                        let v_corr = [
                            (rp.vel[0] + dx * 2.2).clamp(-10.0, 10.0),
                            (rp.vel[1] + dy * 2.2).clamp(-10.0, 10.0),
                            vz,
                        ];
                        self.natives
                            .set_entity_velocity(self.p2_ped, Vec3::from_arr(v_corr));
                    } else if rp.vel[2] > 2.2 && dz > 0.4 {
                        self.natives.set_entity_velocity(
                            self.p2_ped,
                            Vec3::from_arr([rp.vel[0], rp.vel[1], rp.vel[2]]),
                        );
                    }
                } else {
                    // Peer stopped -> cleanly transition to natural idle stance + foot-pivot turning!
                    if self.p2_last_moving || self.p2_combat_mode != 0 {
                        self.natives.clear_ped_tasks_immediately(self.p2_ped);
                        self.p2_last_moving = false;
                        self.p2_combat_mode = 0;
                        self.p2_last_task_target = None;
                    }
                    let cur_h = self.natives.get_entity_heading(self.p2_ped);
                    let dh = ((rp.heading - cur_h + PI).rem_euclid(TAU) - PI).abs();
                    if dh > 0.50
                        && self.frames_run.saturating_sub(self.p2_last_idle_turn_frame) >= 18
                    {
                        self.p2_last_idle_turn_frame = self.frames_run;
                        self.natives
                            .task_achieve_heading(self.p2_ped, rp.heading, 650);
                    }
                    let next_h = lerp_angle_rad(cur_h, rp.heading, 0.28);
                    self.natives.set_entity_heading(self.p2_ped, next_h);
                }
            }
        }

        if self.p2_ped_blip != 0 && self.natives.does_blip_exist(self.p2_ped_blip) {
            if let Some(c) = self.natives.get_entity_coords(self.p2_ped) {
                self.natives.blip_set_coords(self.p2_ped_blip, c);
            }
        }
    }

    fn despawn_player2(&mut self, events: &mut Vec<String>) {
        self.p2_ped_spawner.cancel(self.base, &self.natives);
        self.p2_perschar_job = None;
        self.p2_ident.reset();
        self.p2_perschar_unavail = None;
        self.p2_same_char_notified = false;
        let mut removed = false;
        if self.p2_ped.is_valid() {
            removed |= !self.p2_is_perschar && self.natives.does_entity_exist(self.p2_ped);
            self.release_p2_ped();
        } else {
            self.unlock_p2_perschar();
            self.p2_last_applied_outfit = None;
            if self.p2_ped_blip != 0 {
                self.natives.remove_blip(&mut self.p2_ped_blip);
            }
            self.reset_p2_anim_state();
        }
        let me = self.natives.player_ped_id();
        let had_world = self.world_sync.stats().synced_vehicles > 0
            || self.world_sync.stats().synced_peds > 0;
        self.world_sync.on_disconnect(self.base, &self.natives, me);
        if removed || had_world {
            events.push("Peer disconnected — cleaned up Player 2 & synced world entities.".to_string());
        }
    }
}

fn attach_blip(
    natives: &NativeTable,
    slot: &mut i32,
    entity: Entity,
    pos: Vec3,
    style_name: &str,
    icon_name: &str,
    pulse: bool,
) {
    if *slot != 0 {
        natives.remove_blip(slot);
    }
    let mut b = natives.blip_add_for_coords(joaat(style_name), pos);
    if b != 0 {
        natives.blip_set_sprite(b, joaat(icon_name));
        b = natives.blip_attach_to_entity(b, entity);
        natives.blip_set_scale(b, 1.0);
        if pulse {
            natives.blip_add_modifier(b, joaat("blip_modifier_pulse_forever"));
        }
        *slot = b;
    }
}

pub fn build_local_player_packet(seq: u32, tick_ms: u32, sh: &SharedBridge) -> PlayerState {
    if sh.has_live_player {
        PlayerState {
            seq,
            tick_ms,
            pos: sh.local_pos,
            vel: sh.local_vel,
            heading: sh.local_heading,
            speed: sh.local_speed,
            flags: sh.local_flags,
            weapon_hash: sh.local_weapon_hash,
            model_key: sh.local_model_key,
            char_hash: sh.local_char_hash,
            health: sh.local_health,
            max_health: sh.local_max_health,
            aim_target: sh.local_aim_target,
            shot_seq: sh.local_shot_seq,
            veh_net_id: sh.local_veh_net_id,
            seat_index: sh.local_seat_index,
        }
    } else {
        PlayerState {
            seq,
            tick_ms,
            health: 200,
            max_health: 200,
            ..PlayerState::default()
        }
    }
}

fn is_valid_world_pos(p: [f32; 3]) -> bool {
    p[0].is_finite()
        && p[1].is_finite()
        && p[2].is_finite()
        && (p[0].abs() > 0.01 || p[1].abs() > 0.01 || p[2].abs() > 0.01)
}

fn dist3(a: [f32; 3], b: [f32; 3]) -> f32 {
    let dx = a[0] - b[0];
    let dy = a[1] - b[1];
    let dz = a[2] - b[2];
    (dx * dx + dy * dy + dz * dz).sqrt()
}
