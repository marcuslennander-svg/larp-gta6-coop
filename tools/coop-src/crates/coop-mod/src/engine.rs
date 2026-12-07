use crate::natives::{id, Entity, NativeContext, NativeTable, Vec3};
use crate::overlay::{self, MenuCommand, WardrobeMenuItem};
use crate::profile::{self, LocalCoopProfile};
use crate::spawner::{AsyncSpawnJob, SpawnContext, SpawnKind, SpawnOutcome};
use crate::wardrobe::{self, WardrobeEntry};
use coop_proto::config::Role;
use coop_proto::hash::{
    char_display_name, joaat, model_key, CHAR_JASON, CHAR_LUCIA, DEFAULT_P2_PED_MODEL,
    DEFAULT_P2_VEHICLE_MODEL, NPC_PED_PRESETS, VEHICLE_PRESETS, WEAPON_LOADOUTS,
};
use coop_proto::jitter::lerp_angle_rad;
use coop_proto::packet::{
    OutfitSync, PeerSaveRestore, PlayerState, ProfileSync, VehicleState, FLAG_IN_VEHICLE,
    FLAG_ON_FOOT, FLAG_SPRINTING,
};
use coop_proto::sync::{self as rules, Debounce, VEH_ID_FIRST, VEH_ID_RECEIVER_OWNED};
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
/// Most of our own vehicles we keep ids for (oldest dropped first).
const MAX_MY_VEH_IDS: usize = 32;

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
    /// Our game's calendar date (day, month, year), read every few seconds.
    pub local_date: Option<(u8, u8, u16)>,
    pub local_season: Option<(u32, u32)>,
    pub local_weather: Option<(u32, u32, f32)>,
    pub host_weather: Option<(u32, u32, f32)>,
    pub host_season: Option<(u32, u32)>,
    /// The host's date from its last WorldState (None: an older host that sends none).
    pub host_date: Option<(u8, u8, u16)>,
    pub inbound_transfers: Vec<(u32, i64, String)>,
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
                health: 0,
                max_health: 0,
            },
            local_outfit: None,
            local_outfit_dirty: false,
            local_frames: Vec::new(),
            p2_ped_spawned: false,
            p2_veh_spawned: false,
            p2_rebuilds: 0,
            p2_moves: 0,
            restore_settled: false,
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
            local_date: None,
            local_season: None,
            local_weather: None,
            host_weather: None,
            host_season: None,
            host_date: None,
            inbound_transfers: Vec::new(),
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
    prev_local_veh_heading: Option<f32>,
    smooth_local_vel: [f32; 3],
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
    /// Restored cash waiting for the restore's character switch: ((wallet, bank, stash),
    /// character, frame the restore was applied).
    pending_balances: Option<((i64, i64, i64), u32, u64)>,
    /// Restored health waiting the same way: (health, character, frame).
    pending_health: Option<(u16, u32, u64)>,
    /// Our character's (health, max health), read every 30 frames (0 = unknown).
    local_health: (u16, u16),
    local_date: Option<(u8, u8, u16)>,
    local_season: Option<(u32, u32)>,
    last_season_set_frame: u64,
    local_weather: Option<(u32, u32, f32)>,
    last_weather_set_frame: u64,
    weather_miss: ((u32, u32), u8),
    weather_logged: (u32, u32),
    last_date_set_frame: u64,

    // Ids for our own vehicles, so the other player can say "I'm in YOUR car".
    my_veh_ids: Vec<(Entity, u32)>,
    next_my_veh_id: u32,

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
    /// Player 2's Jason/Lucia is frozen in place while they stand still: the game's own
    /// protagonist logic walks a story character off the moment our task ends.
    p2_pinned: bool,
    /// Frame we asked Player 2's puppet to climb out of its car (None = not leaving).
    p2_exit_frame: Option<u64>,
    p2_same_char_notified: bool,
    p2_last_weapon: u32,

    p2_veh: Entity,
    p2_veh_model_key: u64,
    /// The other player's id for the car our copy (`p2_veh`) stands for (0 = unknown).
    p2_veh_remote_id: u32,
    /// Id of the car the vehicle spawner is currently creating a copy of.
    p2_veh_pending_id: u32,
    /// Model the vehicle spawner was asked for (kept until the spawn finishes).
    p2_veh_pending_model: u64,
    p2_veh_blip: i32,
    p2_veh_spawner: AsyncSpawnJob,
    p2_veh_spawn_cooldown: u32,

    /// Research mode only: natives called from `logs\coop-probe.txt`.
    probes: Option<crate::trace::Probes>,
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

        // Research mode only (COOP_NATIVE_TRACE=1): count and sample every native the game calls.
        let mut trace_note: Option<String> = None;
        let mut probes: Option<crate::trace::Probes> = None;
        if crate::trace::requested() {
            let logs = data_dir
                .parent()
                .map(|p| p.join("logs"))
                .unwrap_or_else(|| PathBuf::from("logs"));
            trace_note = Some(
                match crate::trace::install(
                    &mut natives,
                    base,
                    &[id::PLAYER_PED_ID],
                    logs.join("native-trace.tsv"),
                ) {
                    Ok(n) => format!(
                        "NATIVE TRACE ON: {} natives hooked -> logs\\native-trace.tsv; probes from logs\\coop-probe.txt",
                        n
                    ),
                    Err(e) => format!("NATIVE TRACE failed: {}", e),
                },
            );
            probes = Some(crate::trace::Probes::new(logs.join("coop-probe.txt")));
        }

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
            prev_local_veh_heading: None,
            smooth_local_vel: [0.0, 0.0, 0.0],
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
            pending_balances: None,
            pending_health: None,
            local_health: (0, 0),
            local_date: None,
            local_season: None,
            local_weather: None,
            last_date_set_frame: 0,
            last_season_set_frame: 0,
            weather_miss: ((0, 0), 0),
            weather_logged: (0, 0),
            last_weather_set_frame: 0,
            my_veh_ids: Vec::new(),
            next_my_veh_id: VEH_ID_FIRST,
            p2_ped: Entity::NONE,
            p2_ped_model_key: 0,
            p2_requested_model: 0,
            p2_ident: Debounce::new(),
            p2_perschar_unavail: None,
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
            p2_pinned: false,
            p2_exit_frame: None,
            p2_same_char_notified: false,
            p2_last_weapon: 0,
            p2_veh: Entity::NONE,
            p2_veh_model_key: 0,
            p2_veh_remote_id: 0,
            p2_veh_pending_id: 0,
            p2_veh_pending_model: 0,
            p2_veh_blip: 0,
            p2_veh_spawner: AsyncSpawnJob::new(),
            p2_veh_spawn_cooldown: 0,
            probes,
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
            if let Some(note) = trace_note {
                sh.push_event(note);
            }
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
            cmds,
        ) = match SHARED.try_lock() {
            Ok(mut sh) => {
                if !self.elected_logged {
                    self.elected_logged = true;
                    sh.elected_thread = self.chosen_thread;
                    sh.push_event(format!(
                        "ELECTED PRIMARY SCRIPT THREAD id={} — live in-world co-op v3 ACTIVE! Press F5 for Menu.",
                        self.chosen_thread
                    ));
                    overlay::set_toast("Co-op Ready! Press F5 to open Co-op Menu");
                }
                let txs = std::mem::take(&mut sh.inbound_transfers);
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
        let mut outfit_dirty = false;

        // 1. Read local Player 1
        let me = self.natives.player_ped_id();
        let capture_ms = crate::remote::now_ms();
        let mut has_live_player = false;
        let mut local_pos = [0.0f32; 3];
        let mut local_vel = [0.0f32; 3];
        let mut local_heading = 0.0f32;
        let mut local_speed = 0.0f32;
        let mut local_model_key = 0u64;
        let mut local_weapon_hash = 0u32;
        let mut local_in_veh = false;
        let mut local_veh_state: Option<VehicleState> = None;

        if me.is_valid() && self.natives.does_entity_exist(me) {
            if let Some(pos_v) = self.natives.get_entity_coords(me) {
                has_live_player = true;
                local_pos = pos_v.to_arr();
                local_heading = self.natives.get_entity_heading(me);
                local_speed = self.natives.get_entity_speed(me);
                local_model_key = self.natives.get_entity_model(me);
                local_weapon_hash = self.natives.get_current_ped_weapon(me);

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

                let now_inst = Instant::now();
                let dt = self
                    .prev_local_time
                    .map(|t| now_inst.duration_since(t).as_secs_f32().clamp(0.004, 0.12))
                    .unwrap_or(1.0 / 60.0);
                self.prev_local_time = Some(now_inst);

                if let Some(prev) = self.prev_local_pos {
                    let dx = local_pos[0] - prev[0];
                    let dy = local_pos[1] - prev[1];
                    let dz = local_pos[2] - prev[2];
                    if dx * dx + dy * dy + dz * dz < 64.0 {
                        let raw_v = [dx / dt, dy / dt, dz / dt];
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
                if local_in_veh {
                    let veh = self.natives.get_vehicle_ped_is_using(me);
                    if veh.is_valid() && self.natives.does_entity_exist(veh) {
                        let vpos = self
                            .natives
                            .get_entity_coords(veh)
                            .map(|v| v.to_arr())
                            .unwrap_or(local_pos);
                        let vhead = self.natives.get_entity_heading(veh);
                        let vspeed = self.natives.get_entity_speed(veh);
                        let vmodel = self.natives.get_entity_model(veh);
                        let steer_est = self
                            .prev_local_veh_heading
                            .map(|ph| {
                                let dh = (vhead - ph + PI).rem_euclid(TAU) - PI;
                                ((dh / dt) * 0.45).clamp(-1.0, 1.0)
                            })
                            .unwrap_or(0.0);
                        self.prev_local_veh_heading = Some(vhead);
                        let mut seat: i8 = -1;
                        for s in -1..=6 {
                            if self.natives.get_ped_in_vehicle_seat(veh, s) == me {
                                seat = s as i8;
                                break;
                            }
                        }
                        let net_id = self.vehicle_net_id_for(veh);
                        local_veh_state = Some(VehicleState {
                            seq: self.frames_run as u32,
                            tick_ms: 0,
                            net_id,
                            model_key: vmodel,
                            pos: vpos,
                            vel: local_vel,
                            heading: vhead,
                            speed: vspeed,
                            steer: steer_est,
                            seat_index: seat,
                            occupied: true,
                        });
                    }
                } else {
                    self.prev_local_veh_heading = None;
                    if self.my_personal_veh.is_valid()
                        && self.natives.does_entity_exist(self.my_personal_veh)
                    {
                        if let Some(vpos) = self.natives.get_entity_coords(self.my_personal_veh) {
                            let net_id = self.my_vehicle_id(self.my_personal_veh);
                            local_veh_state = Some(VehicleState {
                                seq: self.frames_run as u32,
                                tick_ms: 0,
                                net_id,
                                model_key: self.natives.get_entity_model(self.my_personal_veh),
                                pos: vpos.to_arr(),
                                vel: [0.0, 0.0, 0.0],
                                heading: self.natives.get_entity_heading(self.my_personal_veh),
                                speed: self.natives.get_entity_speed(self.my_personal_veh),
                                steer: 0.0,
                                seat_index: -1,
                                occupied: false,
                            });
                        }
                    }
                }
            }
        }

        // 1b. Research mode: run probe lines from logs\coop-probe.txt.
        if let Some(mut probes) = self.probes.take() {
            let veh = if local_in_veh {
                self.natives.get_vehicle_ped_is_using(me)
            } else {
                Entity::NONE
            };
            probes.tick(&self.natives, me, veh, &mut events);
            self.probes = Some(probes);
        }

        // 2. Refresh live wallet balances & detect live clothing changes periodically
        let local_clock = self.natives.get_clock_hms();
        if self.frames_run % 150 == 3 {
            self.local_date = self.natives.get_clock_date();
            self.local_season = self.natives.get_season();
        }
        if self.frames_run % 30 == 11 {
            self.local_weather = self.natives.get_weather();
        }
        if self.frames_run % 30 == 7 {
            self.local_health = match self.natives.get_entity_health(me) {
                Some((h, m)) if h >= 0 && m > 0 => (h.min(u16::MAX as i32) as u16, m.min(u16::MAX as i32) as u16),
                _ => (0, 0),
            };
        }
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
        // Restored health likewise goes on the character the restore switched us to.
        if let Some((health, char_hash, at)) = self.pending_health {
            let switched = self.local_char_job.is_none() && self.local_char_hash == char_hash;
            let gave_up = self.local_char_job.is_none() && self.frames_run.saturating_sub(at) > 400;
            if switched || gave_up {
                self.pending_health = None;
                let ped = self.natives.player_ped_id();
                self.apply_saved_health(ped, health, &mut events);
            }
        }
        // Restored cash goes on once the restore's character switch is done (or gave up).
        if let Some(((w, b, s), char_hash, at)) = self.pending_balances {
            let switched = self.local_char_job.is_none() && self.local_char_hash == char_hash;
            let gave_up = self.local_char_job.is_none() && self.frames_run.saturating_sub(at) > 400;
            if switched || gave_up {
                self.pending_balances = None;
                if let Some(bal) = profile::set_exact_live_balances(self.base, w, b, s) {
                    self.profile.update_balances(&bal);
                    events.push(format!(
                        "Restored cash applied to {}: Wallet=${} Bank=${}",
                        char_display_name(self.local_char_hash),
                        bal.wallet_cash,
                        bal.bank_cash
                    ));
                }
            }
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
                    // The host's calendar date too (newer hosts only; checked with each
                    // WorldState, set only when it differs).
                    let host_date = SHARED.try_lock().ok().and_then(|s| s.host_date);
                    if let (Some(hd), Some(ld)) = (host_date, self.local_date) {
                        let valid = (1..=31).contains(&hd.0) && hd.1 <= 12 && hd.2 > 0;
                        // Around midnight the two games turn the day at slightly different
                        // moments: leave the date alone from 23:55 to 00:05.
                        let near_midnight = (hc.0 == 23 && hc.1 >= 55) || (hc.0 == 0 && hc.1 < 5);
                        // At most once per ~10 s, so a game that keeps its own date can't
                        // make us set it (and log it) every second.
                        if valid && !near_midnight && hd != ld && self.frames_run.saturating_sub(self.last_date_set_frame) > 300 {
                            self.last_date_set_frame = self.frames_run;
                            self.natives.set_clock_date(hd.0, hd.1, hd.2);
                            self.local_date = self.natives.get_clock_date();
                            events.push(format!(
                                "World date set to the host's {}/{}/{} (was {}/{}/{})",
                                hd.0, hd.1, hd.2, ld.0, ld.1, ld.2
                            ));
                        }
                    }
                    // The host's season (newer hosts only). Only the four seasons the game
                    // has are passed on, and at most once per ~10 s.
                    let host_season = SHARED.try_lock().ok().and_then(|s| s.host_season);
                    if let (Some(hs), Some(ls)) = (host_season, self.local_season) {
                        if season_name(hs.0).is_some()
                            && hs.1 != 0
                            && hs != ls
                            && self.frames_run.saturating_sub(self.last_season_set_frame) > 300
                        {
                            self.last_season_set_frame = self.frames_run;
                            self.natives.set_season(hs.0, hs.1);
                            self.local_season = self.natives.get_season();
                            events.push(format!(
                                "Season set to the host's {} (was {}){}",
                                season_name(hs.0).unwrap_or("?"),
                                season_name(ls.0).unwrap_or("?"),
                                if self.local_season == Some(hs) { "" } else { " - the game did not take it" }
                            ));
                        }
                    }
                    // The host's weather (newer hosts only). The game keeps cycling its own
                    // weather, so this is checked with every WorldState: set whenever we are on
                    // other weather types or more than 5% apart in the blend between them.
                    // If the game doesn't take a pair 3 times running (a type this game build
                    // doesn't have), that pair is skipped until the host's weather changes.
                    let host_weather = SHARED.try_lock().ok().and_then(|s| s.host_weather);
                    if let (Some(hw), Some(lw)) = (host_weather, self.local_weather) {
                        if self.weather_miss.0 != (hw.0, hw.1) {
                            self.weather_miss = ((hw.0, hw.1), 0);
                        }
                        if !weather_looks_same(hw, lw)
                            && self.weather_miss.1 < 3
                            && self.frames_run.saturating_sub(self.last_weather_set_frame) > 20
                        {
                            self.last_weather_set_frame = self.frames_run;
                            self.natives.set_weather_transition(hw.0, hw.1, hw.2);
                            self.local_weather = self.natives.get_weather();
                            let took = matches!(self.local_weather, Some(n) if n.0 == hw.0 && n.1 == hw.1);
                            if took {
                                self.weather_miss.1 = 0;
                                // One line per weather change of the host, not per correction.
                                if self.weather_logged != (hw.0, hw.1) {
                                    self.weather_logged = (hw.0, hw.1);
                                    events.push(format!(
                                        "Weather set to the host's {} -> {} ({:.0}%) (was {} -> {})",
                                        weather_name(hw.0),
                                        weather_name(hw.1),
                                        hw.2 * 100.0,
                                        weather_name(lw.0),
                                        weather_name(lw.1)
                                    ));
                                }
                            } else {
                                self.weather_miss.1 += 1;
                                if self.weather_miss.1 == 3 {
                                    events.push(format!(
                                        "The game did not take the host's weather {} -> {} - skipped until the host's weather changes",
                                        weather_name(hw.0),
                                        weather_name(hw.1)
                                    ));
                                }
                            }
                        }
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

        // 8. Spawn & Sync Visible Player 2 Ped, Clothes, and Personal Vehicle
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
        if self.frames_run % 120 == 0 {
            self.prune_my_vehicle_ids();
        }

        // 9. Push updated state back to SharedBridge
        let p2_ped_alive = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        let p2_veh_alive = self.p2_veh.is_valid() && self.natives.does_entity_exist(self.p2_veh);
        let mut prof_sync = self.profile.to_sync();
        prof_sync.health = self.local_health.0;
        prof_sync.max_health = self.local_health.1;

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
            sh.local_in_vehicle = local_in_veh;
            sh.local_vehicle = local_veh_state;
            sh.local_clock = local_clock;
            sh.local_date = self.local_date;
            sh.local_season = self.local_season;
            sh.local_weather = self.local_weather;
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
            // Not while restored cash still waits for a character switch: until then our
            // live wallet is the wrong character's and must not be saved as ours.
            if self.restore_settled && self.pending_balances.is_none() {
                sh.restore_settled = true;
            }
            for ev in events {
                sh.push_event(ev);
            }
            for tx in outbound_transfers {
                sh.outbound_transfers.push(tx);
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
                    if veh.is_valid() && veh == self.p2_veh {
                        // That car is our copy of Player 2's car; their game moves it.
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

    /// Puts the health the host saved for us back on `ped`. Never below a quarter of full
    /// health, so a save taken mid-fight can't drop us into the world nearly dead.
    fn apply_saved_health(&self, ped: Entity, saved: u16, events: &mut Vec<String>) {
        let Some((now, max)) = self.natives.get_entity_health(ped) else { return };
        if max <= 0 || now <= 0 {
            return;
        }
        let want = (saved as i32).clamp(max / 4, max);
        if want != now {
            self.natives.set_entity_health(ped, want);
            events.push(format!("Restored health: {} of {} (was {})", want, max, now));
        }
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
        // The game keeps a wallet per protagonist. If this restore switches us to another
        // one, the cash must go on that character's wallet, so it waits for the switch
        // (setting it first put the host's saved $1099 on Lucia, then Jason showed his own $99).
        let switching = rules::is_story_char(restore.char_hash)
            && restore.char_hash != self.local_char_hash
            && !rules::joiner_conflicts_with_host(host_char, restore.char_hash);
        let balances = (restore.wallet_cash, restore.bank_cash, restore.stash_cash);
        if restore.health > 0 {
            if switching {
                self.pending_health = Some((restore.health, restore.char_hash, self.frames_run));
            } else {
                self.apply_saved_health(me, restore.health, events);
            }
        }
        if switching {
            self.pending_balances = Some((balances, restore.char_hash, self.frames_run));
        } else if let Some(bal) =
            profile::set_exact_live_balances(self.base, balances.0, balances.1, balances.2)
        {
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

    /// Our own id for one of our vehicles (handed out on first use).
    fn my_vehicle_id(&mut self, veh: Entity) -> u32 {
        if let Some(&(_, id)) = self.my_veh_ids.iter().find(|(e, _)| *e == veh) {
            return id;
        }
        let id = self.next_my_veh_id;
        // Stay clear of the flag bit and of the legacy id (1) when wrapping.
        self.next_my_veh_id = match self.next_my_veh_id.wrapping_add(1) & !VEH_ID_RECEIVER_OWNED {
            n if n < VEH_ID_FIRST => VEH_ID_FIRST,
            n => n,
        };
        if self.my_veh_ids.len() >= MAX_MY_VEH_IDS {
            self.my_veh_ids.remove(0);
        }
        self.my_veh_ids.push((veh, id));
        id
    }

    /// The id to send for the vehicle we are sitting in: if it is our copy of Player 2's car,
    /// name THEIR car (so their game seats us in the real one instead of making a copy).
    fn vehicle_net_id_for(&mut self, veh: Entity) -> u32 {
        if veh == self.p2_veh && self.p2_veh_remote_id >= VEH_ID_FIRST {
            VEH_ID_RECEIVER_OWNED | self.p2_veh_remote_id
        } else {
            self.my_vehicle_id(veh)
        }
    }

    /// One of our own vehicles by the id we gave it, if it still exists.
    fn my_vehicle_by_id(&self, id: u32) -> Option<Entity> {
        self.my_veh_ids
            .iter()
            .find(|(_, i)| *i == id)
            .map(|(e, _)| *e)
            .filter(|e| self.natives.does_entity_exist(*e))
    }

    fn prune_my_vehicle_ids(&mut self) {
        let natives = &self.natives;
        self.my_veh_ids.retain(|(e, _)| natives.does_entity_exist(*e));
    }

    /// Lets go of the puppet: deletes a spawned ped, re-parks our own story ped if the puppet
    /// was wearing it, and leaves a story protagonist to the game.
    fn release_p2_ped(&mut self) {
        self.natives.remove_blip(&mut self.p2_ped_blip);
        if self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped) {
            if !self.p2_is_perschar {
                self.natives.delete_ped(self.p2_ped);
            } else if self.p2_ped != self.saved_story_ped && self.p2_pinned {
                // Handing Jason/Lucia back to the game: don't leave them frozen.
                self.natives.freeze_entity_position(self.p2_ped, false);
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
        self.p2_last_task_target = None;
        self.p2_last_moving = false;
        self.p2_last_weapon = 0;
        self.p2_pinned = false;
        self.p2_exit_frame = None;
    }

    /// Freezes or frees Player 2's puppet in place (only calls the game when it changes).
    fn set_p2_pinned(&mut self, pin: bool) {
        if self.p2_pinned != pin {
            self.natives.freeze_entity_position(self.p2_ped, pin);
            self.p2_pinned = pin;
        }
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

    /// Moves a vehicle along the path the other player is driving it (or parks it where they
    /// left it). Used for our copy of their car, and for our car while they drive it.
    fn drive_toward(&self, veh: Entity, rv: &VehicleState) {
        let cur = self
            .natives
            .get_entity_coords(veh)
            .map(|v| v.to_arr())
            .unwrap_or(rv.pos);
        if rv.occupied {
            let dist = dist3(cur, rv.pos);
            // A fast car moves several metres between snapshots: allow more before snapping.
            let snap_at = (10.0 + rv.speed * 0.25).min(25.0);
            if dist > snap_at {
                self.natives
                    .set_entity_coords_no_offset(veh, Vec3::from_arr(rv.pos));
                self.natives.set_entity_heading(veh, rv.heading);
                self.natives.set_entity_velocity(veh, Vec3::from_arr(rv.vel));
            } else if rv.speed < 0.25 && dist < 0.8 {
                self.natives
                    .set_entity_velocity(veh, Vec3::from_arr([0.0, 0.0, 0.0]));
                let cur_h = self.natives.get_entity_heading(veh);
                self.natives
                    .set_entity_heading(veh, lerp_angle_rad(cur_h, rv.heading, 0.35));
            } else {
                // Their velocity plus a pull toward where they are. The pull closes a gap in
                // about a third of a second but never shoves harder than 6 m/s, so a late
                // snapshot nudges the car instead of making it lurch.
                let mut corr = [
                    (rv.pos[0] - cur[0]) * 3.2,
                    (rv.pos[1] - cur[1]) * 3.2,
                    (rv.pos[2] - cur[2]).clamp(-2.5, 2.5) * 1.8,
                ];
                let corr_xy = (corr[0] * corr[0] + corr[1] * corr[1]).sqrt();
                if corr_xy > 6.0 {
                    corr[0] *= 6.0 / corr_xy;
                    corr[1] *= 6.0 / corr_xy;
                }
                let v_cmd = [rv.vel[0] + corr[0], rv.vel[1] + corr[1], rv.vel[2] + corr[2]];
                self.natives.set_entity_velocity(veh, Vec3::from_arr(v_cmd));
                // Turn toward their heading; skip tiny corrections so a car going straight is
                // left to its own physics.
                let cur_h = self.natives.get_entity_heading(veh);
                let diff = (rv.heading - cur_h + std::f32::consts::PI)
                    .rem_euclid(std::f32::consts::TAU)
                    - std::f32::consts::PI;
                if diff.abs() > 0.006 {
                    let rate = if diff.abs() > 0.3 { 0.6 } else { 0.42 };
                    self.natives
                        .set_entity_heading(veh, lerp_angle_rad(cur_h, rv.heading, rate));
                }
                self.natives.set_vehicle_steer_bias(veh, rv.steer);
            }
        } else if dist3(cur, rv.pos) > 12.0 {
            self.natives
                .set_entity_coords_no_offset(veh, Vec3::from_arr(rv.pos));
            self.natives.set_entity_heading(veh, rv.heading);
        }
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
                    // If P2 was currently borrowing this protagonist, release P2's handle first
                    if self.p2_ped == target {
                        self.release_p2_ped();
                        // It was a puppet: drop its scripted walk before we play it.
                        self.natives.clear_ped_tasks_immediately(target);
                    }
                    // Puppets and parked story peds are made invincible; we play this one.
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
        let p2_alive = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        if !p2_alive {
            self.p2_ped = Entity::NONE;
            self.p2_is_perschar = false;
            self.p2_perschar_hash = 0;
            self.natives.remove_blip(&mut self.p2_ped_blip);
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
                                self.p2_ped_spawn_cooldown = 30;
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
                        self.natives.harden_puppet_ped(ped);
                        // It may be our own parked story ped (frozen, no collision).
                        self.natives.freeze_entity_position(ped, false);
                        self.natives.set_entity_collision(ped, true);
                        self.natives.give_basic_weapon_loadout(ped);
                        if let Some(rp) = remote_player {
                            if is_valid_world_pos(rp.pos) {
                                self.natives
                                    .set_entity_coords_no_offset(ped, Vec3::from_arr(rp.pos));
                                self.natives.set_entity_heading(ped, rp.heading);
                            }
                        }
                        self.p2_ped = ped;
                        self.p2_is_perschar = true;
                        self.p2_perschar_hash = char_hash;
                        self.p2_ped_model_key = self.natives.get_entity_model(ped);
                        self.p2_last_weapon = 0;
                        self.p2_last_moving = false;
                        self.p2_last_task_target = None;
                        self.p2_pinned = false;
                        self.p2_exit_frame = None;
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
                            "PLAYER 2 ({}) VISIBLE IN WORLD WITH CLOTHES SYNC!",
                            char_display_name(char_hash)
                        ));
                    } else if frames >= 150 {
                        self.p2_ped_spawn_cooldown = 120;
                    } else {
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
                            self.natives.harden_puppet_ped(new_ped);
                            self.natives.freeze_entity_position(new_ped, false);
                            self.natives.set_entity_collision(new_ped, true);
                            self.natives.give_basic_weapon_loadout(new_ped);
                            if let Some(rp) = remote_player {
                                if is_valid_world_pos(rp.pos) {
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
                            self.p2_last_moving = false;
                            self.p2_last_task_target = None;
                            self.p2_pinned = false;
                            self.p2_exit_frame = None;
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
                        } else if frames < 150 {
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
                self.natives.give_basic_weapon_loadout(ped);
                self.p2_ped = ped;
                self.p2_ped_model_key = actual_key;
                self.p2_is_perschar = false;
                self.p2_perschar_hash = 0;
                self.p2_last_weapon = 0;
                self.p2_last_moving = false;
                self.p2_last_task_target = None;
                self.p2_pinned = false;
                self.p2_exit_frame = None;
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
                self.p2_ped_spawn_cooldown = 120;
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

        // --- B. Player 2's vehicle ---
        // The last car snapshot outlives the ride: after they step out of a car that is not
        // their personal one, no more car packets come and the last one still says
        // "occupied", which kept their puppet in the seat and the car creeping. Their own
        // on-foot flag is the truth: their car is parked, and one of ours is left to our game.
        let mut parked_ride: Option<VehicleState> = None;
        let mut drop_ride = false;
        if let (Some(rp), Some(rv)) = (remote_player, remote_vehicle) {
            if rv.occupied && (rp.flags & FLAG_IN_VEHICLE) == 0 {
                if rules::receiver_owned_vehicle_id(rv.net_id).is_some() {
                    drop_ride = true;
                } else {
                    let mut parked = rv.clone();
                    parked.occupied = false;
                    parked.vel = [0.0, 0.0, 0.0];
                    parked.speed = 0.0;
                    parked_ride = Some(parked);
                }
            }
        }
        let remote_vehicle: Option<&VehicleState> = if drop_ride {
            None
        } else {
            parked_ride.as_ref().or(remote_vehicle)
        };

        // If they are sitting in one of OUR cars (they see it as a copy), use our real car
        // instead of spawning a second copy of it next to the first.
        let in_my_car: Option<Entity> = remote_vehicle
            .filter(|rv| rv.occupied)
            .and_then(|rv| rules::receiver_owned_vehicle_id(rv.net_id))
            .and_then(|id| self.my_vehicle_by_id(id));

        let veh_alive = self.p2_veh.is_valid() && self.natives.does_entity_exist(self.p2_veh);
        if !veh_alive {
            self.p2_veh = Entity::NONE;
            self.p2_veh_model_key = 0;
            self.p2_veh_remote_id = 0;
            self.natives.remove_blip(&mut self.p2_veh_blip);
        }

        if in_my_car.is_none() {
            if let Some(rv) = remote_vehicle {
                if rv.model_key != 0 && is_valid_world_pos(rv.pos) {
                    // Their id for this car. 0 when it names one of ours that no longer
                    // exists (then the copy below stands in for it).
                    let rid = if rules::receiver_owned_vehicle_id(rv.net_id).is_some() {
                        0
                    } else {
                        rv.net_id
                    };
                    let model_changed = veh_alive && self.p2_veh_model_key != rv.model_key;
                    // A different car of the same model. Older mods send id 1 for every car,
                    // so only ids we can tell apart count.
                    let car_changed = veh_alive
                        && rid >= VEH_ID_FIRST
                        && self.p2_veh_remote_id >= VEH_ID_FIRST
                        && rid != self.p2_veh_remote_id;
                    if (!veh_alive || model_changed || car_changed)
                        && !self.p2_veh_spawner.is_busy()
                        && self.p2_veh_spawn_cooldown == 0
                    {
                        if veh_alive {
                            self.natives.remove_blip(&mut self.p2_veh_blip);
                            if self.natives.is_ped_in_any_vehicle(local_me)
                                && self.natives.get_vehicle_ped_is_using(local_me) == self.p2_veh
                            {
                                // We are sitting in their old car: leave it to us, don't delete it.
                                events.push("Player 2 changed cars - keeping the old one you are in".to_string());
                            } else {
                                self.natives.delete_vehicle(self.p2_veh);
                            }
                            self.p2_veh = Entity::NONE;
                            self.p2_veh_model_key = 0;
                            self.p2_veh_remote_id = 0;
                        }
                        self.p2_veh_pending_id = rid;
                        self.p2_veh_pending_model = rv.model_key;
                        let fallback = model_key(DEFAULT_P2_VEHICLE_MODEL);
                        self.p2_veh_spawner.start(
                            &self.natives,
                            SpawnKind::Vehicle,
                            rv.model_key,
                            fallback,
                            Vec3::from_arr(rv.pos),
                            rv.heading,
                        );
                        events.push(format!(
                            "Spawning Player 2 vehicle (model=0x{:016X}, id={})...",
                            rv.model_key, rid
                        ));
                    }
                }
            }
        }
        if self.p2_veh_spawn_cooldown > 0 {
            self.p2_veh_spawn_cooldown -= 1;
        }

        match self.p2_veh_spawner.tick(&mut self.spawn_ctx, &self.natives) {
            SpawnOutcome::Pending => {}
            SpawnOutcome::Ready(veh, actual_key) => {
                self.natives.setup_vehicle(veh);
                self.p2_veh = veh;
                self.p2_veh_remote_id = self.p2_veh_pending_id;
                // The model we ASKED for: if it could not load and the spawner fell back to
                // another one, comparing that fallback would respawn the car forever.
                self.p2_veh_model_key = self.p2_veh_pending_model;
                let vpos = self
                    .natives
                    .get_entity_coords(veh)
                    .or_else(|| remote_vehicle.map(|r| Vec3::from_arr(r.pos)))
                    .unwrap_or_default();
                attach_blip(
                    &self.natives,
                    &mut self.p2_veh_blip,
                    veh,
                    vpos,
                    "blip_style_personal_vehicle",
                    "blip_car",
                    false,
                );
                events.push(format!(
                    "PLAYER 2 VEHICLE VISIBLE IN WORLD! (model=0x{:016X}, blip={})",
                    actual_key, self.p2_veh_blip
                ));
            }
            SpawnOutcome::Failed(e) => {
                self.p2_veh_model_key = 0;
                self.p2_veh_spawn_cooldown = 180;
                events.push(format!("Player 2 vehicle spawn failed (will retry): {}", e));
            }
        }

        // --- C. Smooth locomotion & physics-driven vehicle sync ---
        let p2_ok = self.p2_ped.is_valid() && self.natives.does_entity_exist(self.p2_ped);
        let veh_ok = self.p2_veh.is_valid() && self.natives.does_entity_exist(self.p2_veh);

        let p2_in_veh = remote_player
            .map(|r| (r.flags & FLAG_IN_VEHICLE) != 0)
            .unwrap_or(false)
            || remote_vehicle.map(|v| v.occupied).unwrap_or(false);

        if let Some(rv) = remote_vehicle {
            if is_valid_world_pos(rv.pos) {
                match in_my_car {
                    Some(car) => {
                        // They drive our car and we are not its driver: move it along their path.
                        if rv.seat_index == -1
                            && self.natives.get_ped_in_vehicle_seat(car, -1) != local_me
                        {
                            self.drive_toward(car, rv);
                        }
                    }
                    None if veh_ok => {
                        // Our copy of their car. If we drive it ourselves, our game moves it.
                        if self.natives.get_ped_in_vehicle_seat(self.p2_veh, -1) != local_me {
                            self.drive_toward(self.p2_veh, rv);
                        }
                        if self.p2_veh_blip != 0 && self.natives.does_blip_exist(self.p2_veh_blip) {
                            if let Some(c) = self.natives.get_entity_coords(self.p2_veh) {
                                self.natives.blip_set_coords(self.p2_veh_blip, c);
                            }
                        }
                    }
                    None => {}
                }
            }
        }

        if p2_ok {
            if let Some(rp) = remote_player {
                self.p2_moves += 1;
                // The game's protagonist logic can hand Jason/Lucia back their ambient
                // behaviour; keep telling it this ped ignores the world around it.
                if self.p2_is_perschar && self.frames_run % 60 == 0 {
                    self.natives.reassert_puppet_control(self.p2_ped);
                }
                let seat_car = in_my_car.or(if veh_ok { Some(self.p2_veh) } else { None });
                if let (true, Some(car)) = (p2_in_veh, seat_car) {
                    self.set_p2_pinned(false);
                    self.p2_exit_frame = None;
                    self.p2_last_task_target = None;
                    self.p2_last_moving = false;
                    let wanted = remote_vehicle.map(|v| v.seat_index as i32).unwrap_or(-1);
                    if let Some(seat) = self.pick_seat(car, wanted) {
                        if self.natives.get_ped_in_vehicle_seat(car, seat) != self.p2_ped {
                            self.natives.set_ped_into_vehicle(self.p2_ped, car, seat);
                        }
                    }
                } else if is_valid_world_pos(rp.pos) {
                    if self.natives.is_ped_in_any_vehicle(self.p2_ped) {
                        // Ask once and let the exit animation play; asking every frame
                        // restarts it. If they are still inside after ~2 s, pull them out.
                        self.set_p2_pinned(false);
                        match self.p2_exit_frame {
                            None => {
                                self.natives.task_leave_any_vehicle(self.p2_ped);
                                self.p2_exit_frame = Some(self.frames_run);
                            }
                            Some(f) if self.frames_run.saturating_sub(f) > 120 => {
                                self.natives.clear_ped_tasks_immediately(self.p2_ped);
                                self.natives
                                    .set_entity_coords_no_offset(self.p2_ped, Vec3::from_arr(rp.pos));
                                self.natives.set_entity_heading(self.p2_ped, rp.heading);
                                self.p2_exit_frame = None;
                            }
                            Some(_) => {}
                        }
                        self.p2_last_task_target = None;
                    } else {
                        self.p2_exit_frame = None;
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

                        if dist_3d > 10.0 || dz.abs() > 3.0 {
                            self.set_p2_pinned(false);
                            self.natives.clear_ped_tasks_immediately(self.p2_ped);
                            self.natives
                                .set_entity_coords_no_offset(self.p2_ped, Vec3::from_arr(rp.pos));
                            self.natives.set_entity_heading(self.p2_ped, rp.heading);
                            self.p2_last_task_target = None;
                            self.p2_last_moving = false;
                        } else if eff_speed > 0.18 || dist_xy > 0.30 {
                            self.set_p2_pinned(false);
                            // Continuous RAGE 9 moveBlendRatio: 1.0 = walk, 2.0 = jog, 3.0 = sprint
                            let mut blend = if (rp.flags & FLAG_SPRINTING) != 0 || eff_speed > 4.4 {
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
                                    rp.vel[0] + dx * 2.2,
                                    rp.vel[1] + dy * 2.2,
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
                            // Peer stopped -> cleanly transition to natural idle stance + smooth real-time turning!
                            if self.p2_last_moving {
                                self.natives.clear_ped_tasks_immediately(self.p2_ped);
                                self.p2_last_moving = false;
                                self.p2_last_task_target = None;
                            }
                            let ped_speed = self.natives.get_entity_speed(self.p2_ped);
                            if self.p2_is_perschar {
                                // Jason/Lucia: the game's protagonist logic gives an idle story
                                // character its own tasks (wander, follow you). Once settled,
                                // freeze it where Player 2 stands until they move again.
                                if !self.p2_pinned && ped_speed < 0.6 {
                                    self.natives.clear_ped_tasks_immediately(self.p2_ped);
                                    self.set_p2_pinned(true);
                                }
                            } else if ped_speed > 0.8 {
                                // Something else is walking our idle puppet: stop it.
                                self.natives.clear_ped_tasks_immediately(self.p2_ped);
                            }
                            let cur_h = self.natives.get_entity_heading(self.p2_ped);
                            let next_h = lerp_angle_rad(cur_h, rp.heading, 0.32);
                            self.natives.set_entity_heading(self.p2_ped, next_h);
                        }
                    }

                    if rp.weapon_hash != 0 && rp.weapon_hash != self.p2_last_weapon {
                        self.natives
                            .set_current_ped_weapon(self.p2_ped, rp.weapon_hash);
                        self.p2_last_weapon = rp.weapon_hash;
                    }
                }

                if self.p2_ped_blip != 0 && self.natives.does_blip_exist(self.p2_ped_blip) {
                    if let Some(c) = self.natives.get_entity_coords(self.p2_ped) {
                        self.natives.blip_set_coords(self.p2_ped_blip, c);
                    }
                }
            }
        }
    }

    fn despawn_player2(&mut self, events: &mut Vec<String>) {
        self.p2_ped_spawner.cancel(self.base, &self.natives);
        self.p2_veh_spawner.cancel(self.base, &self.natives);
        self.p2_perschar_job = None;
        self.p2_ident.reset();
        self.p2_perschar_unavail = None;
        self.p2_same_char_notified = false;
        let mut removed = false;
        if self.p2_ped.is_valid() {
            removed |= !self.p2_is_perschar && self.natives.does_entity_exist(self.p2_ped);
            self.release_p2_ped();
        } else {
            self.p2_last_applied_outfit = None;
            if self.p2_ped_blip != 0 {
                self.natives.remove_blip(&mut self.p2_ped_blip);
            }
        }
        if self.p2_veh_blip != 0 {
            self.natives.remove_blip(&mut self.p2_veh_blip);
        }
        if self.p2_veh.is_valid() {
            if self.natives.does_entity_exist(self.p2_veh) {
                let me = self.natives.player_ped_id();
                let inside = me.is_valid()
                    && self.natives.is_ped_in_any_vehicle(me)
                    && self.natives.get_vehicle_ped_is_using(me) == self.p2_veh;
                if !inside {
                    // (If we are sitting in it, leave the car to us.)
                    self.natives.delete_vehicle(self.p2_veh);
                    removed = true;
                }
            }
            self.p2_veh = Entity::NONE;
            self.p2_veh_model_key = 0;
        }
        self.p2_veh_remote_id = 0;
        self.p2_veh_pending_id = 0;
        if removed {
            events.push("Peer disconnected — cleaned up Player 2 entities & blips.".to_string());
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
        let mut flags = if sh.local_in_vehicle {
            FLAG_IN_VEHICLE
        } else {
            FLAG_ON_FOOT
        };
        if !sh.local_in_vehicle && sh.local_speed > 4.8 {
            flags |= FLAG_SPRINTING;
        }
        PlayerState {
            seq,
            tick_ms,
            pos: sh.local_pos,
            vel: sh.local_vel,
            heading: sh.local_heading,
            speed: sh.local_speed,
            flags,
            weapon_hash: sh.local_weapon_hash,
            model_key: sh.local_model_key,
            char_hash: sh.local_char_hash,
        }
    } else {
        PlayerState {
            seq,
            tick_ms,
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

/// Name of one of the game's four seasons (joaat of the lowercase name), None for anything else.
fn season_name(hash: u32) -> Option<&'static str> {
    ["winter", "spring", "summer", "autumn"]
        .into_iter()
        .find(|n| joaat(n) == hash)
}

/// Readable name for a weather hash: one of the game's base weather names (joaat), else the
/// hash (the game also has many named variants we don't know the names of).
fn weather_name(hash: u32) -> String {
    [
        "highpressure", "sunny", "clear", "misty", "fog", "clouds", "overcast", "overcastdark",
        "drizzle", "rain", "thunder", "thunderstorm", "hurricane", "shower", "hail", "sandstorm",
    ]
    .into_iter()
    .find(|n| joaat(n) == hash)
    .map(|n| n.to_uppercase())
    .unwrap_or_else(|| format!("0x{:08X}", hash))
}

/// What a (previous, next, blend) weather state looks like: one weather type when the blend
/// is (nearly) at either end, else the pair. Two states look the same when they show the same
/// single weather, or the same pair less than 5% apart. After a blend reaches 100% the game
/// moves on by itself (next becomes previous and it picks a new next at 0%), which looks the
/// same and must not count as a difference.
fn weather_looks_same(a: (u32, u32, f32), b: (u32, u32, f32)) -> bool {
    const NEAR: f32 = 0.05;
    let single = |w: (u32, u32, f32)| {
        if w.0 == w.1 || w.2 <= NEAR {
            Some(w.0)
        } else if w.2 >= 1.0 - NEAR {
            Some(w.1)
        } else {
            None
        }
    };
    match (single(a), single(b)) {
        (Some(x), Some(y)) => x == y,
        (None, None) => a.0 == b.0 && a.1 == b.1 && (a.2 - b.2).abs() <= NEAR,
        _ => false,
    }
}

#[cfg(test)]
mod weather_tests {
    use super::weather_looks_same;

    #[test]
    fn finished_blend_matches_the_next_transition() {
        // Host held at storm -> rain 100%; our game moved on to rain -> X at 2%.
        assert!(weather_looks_same((1, 2, 1.0), (2, 9, 0.02)));
        assert!(!weather_looks_same((1, 2, 1.0), (2, 9, 0.30)));
        assert!(weather_looks_same((1, 2, 0.50), (1, 2, 0.53)));
        assert!(!weather_looks_same((1, 2, 0.50), (1, 2, 0.60)));
        assert!(!weather_looks_same((1, 2, 0.50), (1, 3, 0.50)));
        assert!(weather_looks_same((4, 4, 0.7), (4, 8, 0.0)));
        assert!(!weather_looks_same((4, 4, 0.0), (5, 5, 0.0)));
    }
}
