use std::collections::HashMap;
use std::ffi::c_void;

/// RAGE 9 16-byte entity handle (2 x 64-bit cells). All-zero = invalid/none.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub struct Entity {
    pub a: u64,
    pub b: u64,
}

impl Entity {
    pub const NONE: Self = Self { a: 0, b: 0 };

    #[inline]
    pub fn is_valid(&self) -> bool {
        self.a != 0 || self.b != 0
    }
}

/// RAGE 9 16-byte Vector3 cell layout (`x, y, z, _w`).
#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct Vec3 {
    pub x: f32,
    pub y: f32,
    pub z: f32,
    pub _w: f32,
}

impl Vec3 {
    pub fn from_arr(a: [f32; 3]) -> Self {
        Self {
            x: a[0],
            y: a[1],
            z: a[2],
            _w: 0.0,
        }
    }

    pub fn to_arr(self) -> [f32; 3] {
        [self.x, self.y, self.z]
    }

    pub fn cells(self) -> [u64; 2] {
        let c0 = (self.x.to_bits() as u64) | ((self.y.to_bits() as u64) << 32);
        let c1 = self.z.to_bits() as u64;
        [c0, c1]
    }

    pub fn from_cells(ret: &[u64]) -> Self {
        let x = f32::from_bits(ret[0] as u32);
        let y = f32::from_bits((ret[0] >> 32) as u32);
        let z = f32::from_bits(ret[1] as u32);
        Self { x, y, z, _w: 0.0 }
    }
}

#[repr(C)]
pub struct NativeContext {
    pub args: *mut u64,
    pub ret: *mut u64,
    pub argc: i32,
    pub retc: i32,
}

extern "C" {
    pub fn seh_call_native(handler: *mut c_void, ctx: *mut NativeContext) -> u32;
    pub fn seh_read_mem(addr: u64, out: *mut c_void, len: usize) -> i32;
    pub fn seh_is_readable(addr: u64, len: usize) -> i32;
    pub fn seh_read_gs_qword(offset: u32) -> u64;
    pub fn seh_call_u64_fn1(fn_ptr: *mut c_void, a: u64, out_ret: *mut u64) -> u32;
    pub fn seh_call_void_fn2(fn_ptr: *mut c_void, a: *mut c_void, b: *mut c_void) -> u32;
    pub fn seh_wallet_read_i64(fn_ptr: *mut c_void, out_val: *mut i64) -> i32;
    pub fn seh_wallet_set_bucket(
        base: u64,
        bucket_hash: u32,
        target_qty: i64,
        is_wallet: i32,
    ) -> i32;
    pub fn seh_get_pe_timestamp(base: u64) -> u32;
    pub fn seh_enum_vehicles_in_radius(
        base: u64,
        x: f32,
        y: f32,
        z: f32,
        radius: f32,
        out: *mut Entity,
        max_out: i32,
    ) -> i32;
    pub fn seh_enum_peds_in_radius(
        base: u64,
        x: f32,
        y: f32,
        z: f32,
        radius: f32,
        out: *mut Entity,
        max_out: i32,
    ) -> i32;
}

/// Expected PE TimeDateStamp for GTA VI Xbox Series v1.0.2.1 (`1794606036`).
pub const EXPECTED_PE_TIMESTAMP: u32 = 0x6AF7_83D4;

/// Verified RAGE 9 `CTaskGun::SetWeaponControllerType` (`0x00D16EE0`) enum constants.
pub const WCT_AIM: u32 = 5;
pub const WCT_FIRE: u32 = 8;
#[allow(dead_code)]
pub const WCT_AIM_AND_FIRE: u32 = 0x0B;

// Verified GTA VI Xbox Series 1.0.2.1 (TimeDateStamp = 1794606036 / 0x6AF783D4) native IDs
#[allow(dead_code)]
pub mod id {
    pub const PLAYER_PED_ID: u64 = 0x6471_F11F_F69D_8A77;
    pub const GET_PLAYER_INDEX: u64 = 0x26A8_372B_B81C_7A4F;
    pub const CHANGE_PLAYER_PED: u64 = 0x0AB7_68C9_0340_657C;
    pub const GET_PLAYERS_LAST_VEHICLE: u64 = 0xF4F4_E615_D069_188D;
    pub const IS_PLAYER_DEAD: u64 = 0x9867_0C68_D163_C034;
    pub const GET_FRAME_COUNT: u64 = 0x030E_FF3E_8820_56A7;
    pub const GET_ID_OF_THIS_THREAD: u64 = 0x9410_969F_AAAD_A3CB;

    // Persistent Story Characters (Jason = 0x072B3FF4, Lucia = 0xD058819F)
    pub const CREATE_PERSISTENT_CHARACTER: u64 = 0x9A7C_26AE_B089_1C98;
    pub const IS_PERSISTENT_CHARACTER_VALID: u64 = 0x6ECC_AA0C_7FF2_0C03;
    pub const GET_PERSCHAR_PED_INDEX: u64 = 0x9351_E011_CE38_F58E;
    pub const FORCE_SPAWN_PERSCHAR: u64 = 0x8866_8B8D_F352_3C56;
    pub const FORCE_DESPAWN_PERSCHAR: u64 = 0x093C_2D78_84DF_B077;
    pub const GET_PERSCHAR_OUTFIT: u64 = 0x8213_FCAC_2369_AA2B;
    pub const SET_PERSCHAR_OUTFIT: u64 = 0x12E2_F421_D207_632D;
    pub const RELEASE_PERSCHAR_OWNERSHIP: u64 = 0xB2A0_083F_0388_3A4B;
    pub const TAKE_OWNERSHIP_OF_PERSCHAR: u64 = 0x57C3_23B6_CFB9_608F;
    pub const PAUSE_PERSCHAR_SCHEDULE: u64 = 0xFDDF_BFA4_BF97_F79E;
    pub const RESUME_PERSCHAR_SCHEDULE: u64 = 0x2C60_9278_5D4E_7007;
    pub const LOCK_PERSCHAR_AI: u64 = 0x89D1_EBF4_98A6_4119;
    pub const UNLOCK_PERSCHAR_AI: u64 = 0xC6A9_30DA_49A1_808C;
    pub const DISABLE_PERSCHAR_AI: u64 = 0x418F_6437_0339_2472;
    pub const ENABLE_PERSCHAR_AI: u64 = 0x2170_5E64_B07E_152E;
    pub const ACTIVATE_PERSCHAR_AI: u64 = 0x687E_ADEA_B657_3D32;
    pub const WARP_PERSCHAR_POSITION: u64 = 0x15D5_3BB6_A638_5290;
    pub const REVIVE_PERSCHAR: u64 = 0x2EE5_1423_4497_6F73;
    pub const IS_PED_READY_TO_RENDER: u64 = 0x2730_14C3_5F43_7051;

    // Wardrobe & Inventory (clothes sync)
    pub const INVENTORY_GET_INVENTORY_ID_FROM_PED: u64 = 0x5C09_919C_EC2D_CB5D;
    pub const INVENTORY_GET_GUID_FROM_ITEMID: u64 = 0xE7A3_7576_7792_02C1;
    pub const INVENTORY_GET_INVENTORY_ITEM: u64 = 0x3B54_6F76_68FF_1710;
    pub const INVENTORY_GET_INVENTORY_ITEM_CHILD: u64 = 0xD4C7_C4BB_3265_B7A0;
    pub const INVENTORY_EQUIP_ITEM_WITH_GUID: u64 = 0x7AD8_9F2F_8CBC_EE1D;
    pub const VI_GIVE_ITEM_TO_PED_ASYNC: u64 = 0xF6B9_0B9A_3B4F_8493;

    // Entity
    pub const GET_ENTITY_COORDS: u64 = 0x6C66_0BB2_5792_A0F9;
    pub const SET_ENTITY_COORDS_NO_OFFSET: u64 = 0x53E2_5C7A_DC65_CCAE;
    pub const GET_ENTITY_HEADING: u64 = 0x91D0_AAF8_3DCF_226A;
    pub const SET_ENTITY_HEADING: u64 = 0xBA3B_9AE4_30D4_63F9;
    pub const GET_ENTITY_SPEED: u64 = 0x5ACC_207E_0494_5AEF;
    pub const GET_ENTITY_SPEED_VECTOR: u64 = 0x95BE_623A_0D24_F67E;
    pub const GET_ENTITY_ROTATION_VELOCITY: u64 = 0x9749_C5EA_51F1_FB46;
    pub const GET_ENTITY_FORWARD_VECTOR: u64 = 0xA44F_6468_DBED_263F;
    pub const GET_ENTITY_RIGHT_VECTOR: u64 = 0x7704_EFEB_6CA5_CF55;
    pub const SET_ENTITY_VELOCITY: u64 = 0x9169_2E90_E366_4484;
    pub const GET_ENTITY_MODEL: u64 = 0x6DEF_2C9A_2589_560C;
    pub const DOES_ENTITY_EXIST: u64 = 0xD1F0_E988_2BD4_2914;
    pub const DELETE_ENTITY: u64 = 0x42E6_5B68_B32C_7387;
    pub const SET_ENTITY_AS_MISSION_ENTITY: u64 = 0xF7D1_A791_23E6_3D77;
    pub const SET_ENTITY_INVINCIBLE: u64 = 0x3BD9_0347_5A3C_78C9;
    pub const FREEZE_ENTITY_POSITION: u64 = 0x294E_68AB_8261_0485;
    pub const SET_ENTITY_COLLISION: u64 = 0xF6BA_C473_0990_7DF6;
    pub const SET_ENTITY_VISIBLE: u64 = 0x37B2_7ED0_E86B_4B03;
    pub const SET_ENTITY_ALPHA: u64 = 0xE261_8458_F208_96D4;
    pub const RESET_ENTITY_ALPHA: u64 = 0xB886_2654_8BB4_610B;
    pub const GET_ENTITY_ROTATION: u64 = 0x3CD3_4B70_1F63_5079;
    pub const SET_ENTITY_ROTATION: u64 = 0x0121_BBE1_6337_CEB2;
    pub const GET_ENTITY_HEALTH: u64 = 0x158C_3F08_7DC9_7878;
    pub const GET_ENTITY_MAX_HEALTH: u64 = 0x92E8_F3C3_EA28_A89F;
    pub const SET_ENTITY_HEALTH: u64 = 0x7420_54EA_53D8_9812;
    pub const IS_ENTITY_DEAD: u64 = 0x18AF_B445_82A4_E077;

    // Streaming & Async Create
    pub const REQUEST_MODEL: u64 = 0x9DB9_03CF_05D7_01C5;
    pub const HAS_MODEL_LOADED: u64 = 0x622A_2E49_ED7C_4747;
    pub const SET_MODEL_AS_NO_LONGER_NEEDED: u64 = 0xD742_B065_B526_9106;
    pub const VI_CREATE_PED_ASYNC: u64 = 0x84FA_C91E_D5FE_7B56;
    pub const VI_CREATE_VEHICLE_ASYNC: u64 = 0xE964_9529_58DE_F7B3;

    // Ped & Tasks & Weapons & Combat/Animations
    pub const DELETE_PED: u64 = 0x066C_9A3A_33F1_0EBF;
    pub const IS_PED_DEAD_OR_DYING: u64 = 0x7736_AFC7_CCE8_2124;
    pub const GET_CLOSEST_PED: u64 = 0x5880_7E9B_3CC5_4789;
    pub const SET_PED_DENSITY_MULTIPLIER_THIS_FRAME: u64 = 0x20E1_0293_D13A_DD21;
    pub const SET_SCENARIO_PED_DENSITY_MULTIPLIER_A: u64 = 0x1DF5_91DA_54F2_AAC0;
    pub const SET_SCENARIO_PED_DENSITY_MULTIPLIER_B: u64 = 0x5E3F_C767_85AA_9EBC;
    pub const SET_CREATE_RANDOM_COPS: u64 = 0xFDB2_AC92_EFD1_974D;
    pub const SET_BLOCKING_OF_NON_TEMPORARY_EVENTS: u64 = 0x9268_240B_6075_56B2;
    pub const SET_PED_KEEP_TASK: u64 = 0xF043_FD10_68E2_C789;
    pub const SET_PED_FLEE_ATTRIBUTES: u64 = 0x8371_2836_8F5D_2EEC;
    pub const SET_PED_CONFIG_FLAG: u64 = 0x40BE_3B9C_E6EC_01B3;
    pub const TASK_GO_STRAIGHT_TO_COORD: u64 = 0xB0E1_9074_2894_A84B;
    pub const CLEAR_PED_TASKS_IMMEDIATELY: u64 = 0x834C_DF67_555C_B075;
    pub const TASK_GUN_AT_COORD: u64 = 0x40B4_9B1B_A7BD_7DB7;
    pub const TASK_GUN_AT_COORD_TIMED: u64 = 0xE668_92DE_EDA3_D25F;
    pub const TASK_ACHIEVE_HEADING: u64 = 0x6780_E0C2_6C46_C5C8;
    pub const TASK_STAND_STILL: u64 = 0x126C_E6A6_6E64_1EC1;
    pub const TASK_TURN_PED_TO_FACE_COORD: u64 = 0xF53C_7A8E_E225_6CF5;
    pub const GIVE_WEAPON_COLLECTION_TO_PED: u64 = 0x338D_A2FB_7665_FB50;
    pub const SET_CURRENT_PED_WEAPON: u64 = 0xAB68_83F3_5209_6D4D;
    pub const GET_CURRENT_PED_WEAPON: u64 = 0x465F_E2AB_C578_1BB4;
    pub const SET_PED_INFINITE_AMMO_ALL: u64 = 0xB974_9640_0434_A90C;
    pub const SET_PED_INFINITE_AMMO_CLIP: u64 = 0x4943_58BE_0455_E1F9;

    // Player/Ped Aiming, Shooting & Action State Queries
    pub const IS_PLAYER_FREE_AIMING: u64 = 0xB41E_3162_6C90_6982;
    pub const IS_PLAYER_TARGETTING_ANYTHING: u64 = 0xF06C_A07C_B9FA_3991;
    pub const IS_PED_TARGETTING_ANYTHING: u64 = 0x15E6_BC7F_1F29_9128;
    pub const IS_PED_USING_GUN_TASK: u64 = 0xC7E0_7B7D_4433_1FF4;
    pub const IS_PED_SHOOTING: u64 = 0x379E_C409_C764_E2E7;
    pub const IS_PED_FALLING: u64 = 0xE407_0D40_4D3F_7933;
    pub const IS_PED_JUMPING: u64 = 0x47C1_D415_A888_64AA;
    pub const IS_PED_RAGDOLL: u64 = 0xA7E3_A4AA_B81B_1688;
    pub const IS_PED_CROUCHED: u64 = 0x739B_A6AE_DB4E_FF39;
    pub const SET_PED_CROUCH_MOVEMENT: u64 = 0x1F04_AC98_28A5_330A;

    // Camera (for exact 3D crosshair aim target ray)
    pub const GET_FINAL_RENDERED_CAM_COORD: u64 = 0xF467_A691_A6AC_DFDF;
    pub const GET_FINAL_RENDERED_CAM_ROT: u64 = 0xA7D6_A859_FDAD_2D4A;
    pub const GET_GAMEPLAY_CAM_COORD: u64 = 0x13D4_BE90_ACAD_1FDA;
    pub const GET_GAMEPLAY_CAM_ROT: u64 = 0x7A22_D935_9FD9_7A42;

    // Vehicles
    pub const IS_PED_IN_ANY_VEHICLE: u64 = 0xE2DA_35F4_6685_4298;
    pub const GET_VEHICLE_PED_IS_USING: u64 = 0xE5D1_5782_9F6B_52FE;
    pub const DELETE_VEHICLE: u64 = 0x73B5_8F07_1DF5_6F62;
    pub const SET_PED_INTO_VEHICLE: u64 = 0x61E3_F9C2_08A4_F29D;
    pub const GET_PED_IN_VEHICLE_SEAT: u64 = 0x8F49_AC99_44BF_22DD;
    pub const SET_VEHICLE_ON_GROUND_PROPERLY: u64 = 0xFE1F_80AD_8D9C_CCDA;
    pub const SET_VEHICLE_ENGINE_ON: u64 = 0x3465_D187_49B3_05EB;
    pub const SET_VEHICLE_DOORS_LOCKED: u64 = 0xF8A2_AA26_6908_7595;
    pub const SET_VEHICLE_STEER_BIAS: u64 = 0x1611_B03C_7B25_51EE;
    pub const SET_VEHICLE_FORWARD_SPEED: u64 = 0x60ED_0918_0606_D50B;
    pub const SET_VEHICLE_SIREN: u64 = 0x1B91_07B9_A2DD_FF65;
    pub const IS_VEHICLE_SIREN_ON: u64 = 0x2BD8_340A_7E06_12F6;
    pub const SET_VEHICLE_LIGHTS: u64 = 0x6AD3_5182_9D60_F5F1;
    pub const SET_VEHICLE_BRAKE_LIGHTS: u64 = 0x50DA_6AD7_E069_1AF6;
    pub const GET_CLOSEST_VEHICLE: u64 = 0xC9BA_E7E4_AD0B_A2FC;
    pub const SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME: u64 = 0x03D8_4ECC_9F9C_8B14;
    pub const SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME: u64 = 0x6F1E_15F3_E06E_2BBB;
    pub const SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME: u64 = 0xC729_E2B5_0120_5689;
    pub const SET_AMBIENT_VEH_DENSITY_EXTRA_A: u64 = 0x48E2_4B32_73B0_167D;
    pub const SET_AMBIENT_VEH_DENSITY_EXTRA_B: u64 = 0x5500_241F_DEFF_E663;
    pub const SET_AMBIENT_VEHICLES_ENABLED_A: u64 = 0x817D_5675_EEA9_3911;
    pub const SET_AMBIENT_VEHICLES_ENABLED_B: u64 = 0xB1C9_2478_0BB2_BB92;
    pub const TASK_LEAVE_ANY_VEHICLE: u64 = 0xC090_DDB8_AFB2_AB20;

    // Map Blips
    pub const BLIP_ADD_FOR_COORDS: u64 = 0x0969_2FFD_AAB2_62AC;
    pub const BLIP_SET_ATTACHED_ENTITY: u64 = 0x6291_8CED_7CBC_0752;
    pub const REMOVE_BLIP: u64 = 0xB855_5AB5_0D3C_3625;
    pub const DOES_BLIP_EXIST: u64 = 0xBF7F_4C4E_327D_05E8;
    pub const SET_BLIP_COORDS: u64 = 0x1DC2_B631_B009_8B0A;
    pub const SET_BLIP_SPRITE: u64 = 0xF812_ADA3_8B08_B2CD;
    pub const SET_BLIP_SCALE: u64 = 0x84D0_5DA8_2C78_BBE9;
    pub const BLIP_ADD_MODIFIER: u64 = 0x40E9_21D0_99D2_C9B5;

    // World Clock, Weather & Wanted Level (verified in game_scarlett_master.exe)
    pub const GET_CLOCK_HOURS: u64 = 0x3D4E_6E66_37D3_0DF7;
    pub const GET_CLOCK_MINUTES: u64 = 0x47DC_2440_B1E9_DDCE;
    pub const GET_CLOCK_SECONDS: u64 = 0x9D4A_0F7F_49EF_E541;
    pub const SET_CLOCK_TIME: u64 = 0x04D2_1127_C5AD_3A60;

    pub const GET_PREV_WEATHER_TYPE_HASH_NAME: u64 = 0x4358_CD16_B414_BD51;
    pub const GET_WEATHER_TYPE_TRANSITION: u64 = 0xCBD0_EB0D_F539_864D;
    pub const SET_WEATHER_TYPE_TRANSITION: u64 = 0x5E21_92A2_05C1_C357;
    pub const CLEAR_OVERRIDE_WEATHER: u64 = 0x9001_C33C_7F5C_670E;

    pub const GET_PED_WANTED_LEVEL: u64 = 0xF674_0262_543A_CD06;
    pub const SET_PED_WANTED_LEVEL: u64 = 0x88C9_7E5E_37D8_2C5F;
    pub const GET_MAX_WANTED_LEVEL: u64 = 0x1D48_67B5_2FB3_052E;
    pub const SET_MAX_WANTED_LEVEL: u64 = 0x11DC_91E6_D75B_42D3;
}

pub struct NativeTable {
    map: HashMap<u64, usize>,
    base: usize,
    spatial_ok: bool,
}

#[allow(dead_code)]
impl NativeTable {
    /// Walks `.pdata` (`IMAGE_DIRECTORY_ENTRY_EXCEPTION`) inside the mapped `larp-image-*.dll`
    /// and extracts every RAGE 9 native handler's 64-bit ID from its `argc < 0` cold path.
    pub fn scan_image(base: usize, size: usize) -> Self {
        let mut map = HashMap::with_capacity(8192);
        let mut seen: HashMap<u64, u32> = HashMap::with_capacity(8192);
        let spatial_ok =
            base != 0 && unsafe { seh_get_pe_timestamp(base as u64) } == EXPECTED_PE_TIMESTAMP;

        if base == 0 || size < 0x1000 {
            return Self {
                map,
                base,
                spatial_ok: false,
            };
        }
        let img = unsafe { std::slice::from_raw_parts(base as *const u8, size) };
        if &img[0..2] != b"MZ" {
            return Self {
                map,
                base,
                spatial_ok: false,
            };
        }
        let e_lfanew = u32::from_le_bytes(img[0x3C..0x40].try_into().unwrap()) as usize;
        if e_lfanew + 0x108 > size || &img[e_lfanew..e_lfanew + 4] != b"PE\0\0" {
            return Self {
                map,
                base,
                spatial_ok: false,
            };
        }

        // IMAGE_FILE_HEADER at e_lfanew + 4
        let fh = e_lfanew + 4;
        let num_sections = u16::from_le_bytes(img[fh + 2..fh + 4].try_into().unwrap()) as usize;
        let opt_size = u16::from_le_bytes(img[fh + 16..fh + 18].try_into().unwrap()) as usize;

        // IMAGE_OPTIONAL_HEADER64 starts at fh + 20; DataDirectory starts at +112 (0x70).
        // IMAGE_DIRECTORY_ENTRY_EXCEPTION = index 3 -> offset 0x70 + 3*8 = 0x88.
        let opt = fh + 20;
        let dd_exc = opt + 0x88;
        if dd_exc + 8 > size {
            return Self {
                map,
                base,
                spatial_ok: false,
            };
        }
        let pdata_rva = u32::from_le_bytes(img[dd_exc..dd_exc + 4].try_into().unwrap()) as usize;
        let pdata_size =
            u32::from_le_bytes(img[dd_exc + 4..dd_exc + 8].try_into().unwrap()) as usize;

        // Find `.text` RVA bounds
        let mut text_start: usize = 0;
        let mut text_end: usize = 0;
        let sec_table = opt + opt_size;
        for i in 0..num_sections.min(32) {
            let off = sec_table + i * 40;
            if off + 40 > size {
                break;
            }
            if &img[off..off + 5] == b".text" {
                let vsize = u32::from_le_bytes(img[off + 8..off + 12].try_into().unwrap()) as usize;
                let vaddr =
                    u32::from_le_bytes(img[off + 12..off + 16].try_into().unwrap()) as usize;
                text_start = vaddr;
                text_end = vaddr.saturating_add(vsize).min(size);
                break;
            }
        }

        if text_start == 0 || pdata_rva == 0 || pdata_rva + pdata_size > size {
            return Self {
                map,
                base,
                spatial_ok: false,
            };
        }

        // RUNTIME_FUNCTION is 3 x u32 (12 bytes): BeginAddress, EndAddress, UnwindInfoAddress
        let func_count = pdata_size / 12;
        for i in 0..func_count {
            let entry = pdata_rva + i * 12;
            let begin = u32::from_le_bytes(img[entry..entry + 4].try_into().unwrap()) as usize;
            let end = u32::from_le_bytes(img[entry + 4..entry + 8].try_into().unwrap()) as usize;
            if begin < text_start || end > text_end || end <= begin || end - begin < 0x10 {
                continue;
            }
            let fn_len = end - begin;
            let scan_len = fn_len.min(0x50);
            let f = &img[begin..end];

            for o in 0..=scan_len.saturating_sub(4) {
                // `cmp dword ptr [rcx+10h], 0` -> 83 79 10 00
                if f[o] != 0x83 || f[o + 1] != 0x79 || f[o + 2] != 0x10 || f[o + 3] != 0x00 {
                    continue;
                }
                let mut tgt_rva: Option<usize> = None;
                let k_max = (o + 16).min(fn_len.saturating_sub(6));
                for k in (o + 4)..k_max {
                    if f[k] == 0x78 {
                        // `js rel8`
                        let rel = f[k + 1] as i8 as isize;
                        let target = (begin + k + 2) as isize + rel;
                        if target >= text_start as isize {
                            tgt_rva = Some(target as usize);
                        }
                        break;
                    }
                    if f[k] == 0x0F && f[k + 1] == 0x88 {
                        // `js rel32`
                        let rel =
                            i32::from_le_bytes(f[k + 2..k + 6].try_into().unwrap()) as isize;
                        let target = (begin + k + 6) as isize + rel;
                        if target >= text_start as isize {
                            tgt_rva = Some(target as usize);
                        }
                        break;
                    }
                }

                if let Some(t) = tgt_rva {
                    if t >= text_start && t + 24 <= text_end {
                        let cold = &img[t..t + 24];
                        for k in 0..14 {
                            if (cold[k] == 0x48 || cold[k] == 0x49)
                                && (0xB8..=0xBF).contains(&cold[k + 1])
                            {
                                let native_id =
                                    u64::from_le_bytes(cold[k + 2..k + 10].try_into().unwrap());
                                let count = seen.entry(native_id).or_insert(0);
                                *count += 1;
                                if *count == 1 {
                                    map.insert(native_id, base + begin);
                                } else {
                                    map.remove(&native_id);
                                }
                                break;
                            }
                        }
                    }
                }
                break;
            }
        }

        Self {
            map,
            base,
            spatial_ok,
        }
    }

    pub fn spatial_grid_enabled(&self) -> bool {
        self.spatial_ok
    }

    pub fn len(&self) -> usize {
        self.map.len()
    }

    pub fn get(&self, native_id: u64) -> Option<usize> {
        self.map.get(&native_id).copied()
    }

    /// Replaces a handler entry (used to point `PLAYER_PED_ID` to MinHook's trampoline so our own calls skip our detour).
    pub fn override_handler(&mut self, native_id: u64, addr: usize) {
        self.map.insert(native_id, addr);
    }

    /// Invokes a RAGE 9 native handler on the elected game script thread, protected by MSVC SEH.
    pub fn call(&self, native_id: u64, args: &[u64]) -> Option<[u64; 4]> {
        let handler = self.get(native_id)?;
        let mut arg_buf = [0u64; 32];
        let argc = args.len().min(32);
        arg_buf[..argc].copy_from_slice(&args[..argc]);
        let mut ret = [0u64; 4];
        let mut ctx = NativeContext {
            args: if argc > 0 {
                arg_buf.as_mut_ptr()
            } else {
                std::ptr::null_mut()
            },
            ret: ret.as_mut_ptr(),
            argc: argc as i32,
            retc: 4,
        };
        let exc = unsafe { seh_call_native(handler as *mut c_void, &mut ctx) };
        if exc == 0 {
            Some(ret)
        } else {
            None
        }
    }

    // --- Typed High-Level Wrappers (must be called ONLY on elected script thread) ---

    pub fn player_ped_id(&self) -> Entity {
        self.call(id::PLAYER_PED_ID, &[])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn get_player_index(&self) -> i32 {
        self.call(id::GET_PLAYER_INDEX, &[])
            .map(|r| r[0] as i32)
            .unwrap_or(0)
    }

    pub fn change_player_ped(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        let pidx = self.get_player_index() as u32 as u64;
        self.call(id::CHANGE_PLAYER_PED, &[pidx, ped.a, ped.b, 1, 0, 0])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn create_persistent_character(&self, char_hash: u32) -> Entity {
        self.call(id::CREATE_PERSISTENT_CHARACTER, &[char_hash as u64])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn is_persistent_character_valid(&self, pc: Entity) -> bool {
        if !pc.is_valid() {
            return false;
        }
        self.call(id::IS_PERSISTENT_CHARACTER_VALID, &[pc.a, pc.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn get_perschar_ped_index(&self, pc: Entity) -> Entity {
        if !pc.is_valid() {
            return Entity::NONE;
        }
        self.call(id::GET_PERSCHAR_PED_INDEX, &[pc.a, pc.b])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn force_spawn_perschar(&self, pc: Entity) -> Entity {
        if !pc.is_valid() {
            return Entity::NONE;
        }
        self.call(id::FORCE_SPAWN_PERSCHAR, &[pc.a, pc.b])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn force_despawn_perschar(&self, pc: Entity) {
        if pc.is_valid() {
            let _ = self.call(id::FORCE_DESPAWN_PERSCHAR, &[pc.a, pc.b]);
        }
    }

    pub fn get_perschar_outfit(&self, char_hash: u32) -> u32 {
        self.call(id::GET_PERSCHAR_OUTFIT, &[char_hash as u64])
            .map(|r| r[0] as u32)
            .unwrap_or(0)
    }

    pub fn set_perschar_outfit(&self, char_hash: u32, outfit_hash: u32) {
        let _ = self.call(
            id::SET_PERSCHAR_OUTFIT,
            &[char_hash as u64, outfit_hash as u64],
        );
    }

    /// Takes priority-0 script ownership of a persistent protagonist and freezes its story
    /// schedule and autonomous AI so the game never hijacks Player 2's puppet!
    pub fn lockdown_perschar(&self, pc: Entity) {
        if !pc.is_valid() {
            return;
        }
        let _ = self.call(id::RELEASE_PERSCHAR_OWNERSHIP, &[pc.a, pc.b]);
        let _ = self.call(id::TAKE_OWNERSHIP_OF_PERSCHAR, &[pc.a, pc.b, 0, 0]);
        let _ = self.call(id::PAUSE_PERSCHAR_SCHEDULE, &[pc.a, pc.b]);
        let _ = self.call(id::LOCK_PERSCHAR_AI, &[pc.a, pc.b]);
        let _ = self.call(id::DISABLE_PERSCHAR_AI, &[pc.a, pc.b]);
    }

    /// Cleanly releases persistent protagonist lockdown BEFORE switching the local player onto it
    /// or when Player 2 disconnects, restoring normal story behavior.
    pub fn release_perschar_lockdown(&self, pc: Entity) {
        if !pc.is_valid() {
            return;
        }
        let _ = self.call(id::ENABLE_PERSCHAR_AI, &[pc.a, pc.b]);
        let _ = self.call(id::UNLOCK_PERSCHAR_AI, &[pc.a, pc.b]);
        let _ = self.call(id::ACTIVATE_PERSCHAR_AI, &[pc.a, pc.b]);
        let _ = self.call(id::RESUME_PERSCHAR_SCHEDULE, &[pc.a, pc.b]);
        let _ = self.call(id::RELEASE_PERSCHAR_OWNERSHIP, &[pc.a, pc.b]);
    }

    pub fn warp_perschar_position(&self, pc: Entity, pos: Vec3) {
        if !pc.is_valid() {
            return;
        }
        let p = pos.cells();
        let _ = self.call(id::WARP_PERSCHAR_POSITION, &[pc.a, pc.b, p[0], p[1]]);
    }

    pub fn revive_perschar(&self, pc: Entity) {
        if !pc.is_valid() {
            return;
        }
        let _ = self.call(id::REVIVE_PERSCHAR, &[pc.a, pc.b]);
    }

    pub fn set_ped_config_flag(&self, ped: Entity, flag_id: i32, value: bool) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(
            id::SET_PED_CONFIG_FLAG,
            &[ped.a, ped.b, (flag_id as u32) as u64, u64::from(value)],
        );
    }

    pub fn freeze_entity_position(&self, e: Entity, freeze: bool) {
        let _ = self.call(id::FREEZE_ENTITY_POSITION, &[e.a, e.b, u64::from(freeze)]);
    }

    pub fn set_entity_collision(&self, e: Entity, col: bool) {
        let _ = self.call(
            id::SET_ENTITY_COLLISION,
            &[e.a, e.b, u64::from(col), u64::from(col), 0],
        );
    }

    pub fn get_frame_count(&self) -> i64 {
        self.call(id::GET_FRAME_COUNT, &[])
            .map(|r| (r[0] as i32) as i64)
            .unwrap_or(-1)
    }

    pub fn get_id_of_this_thread(&self) -> i64 {
        self.call(id::GET_ID_OF_THIS_THREAD, &[])
            .map(|r| (r[0] as i32) as i64)
            .unwrap_or(-1)
    }

    pub fn does_entity_exist(&self, e: Entity) -> bool {
        if !e.is_valid() {
            return false;
        }
        self.call(id::DOES_ENTITY_EXIST, &[e.a, e.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn get_entity_coords(&self, e: Entity) -> Option<Vec3> {
        self.call(id::GET_ENTITY_COORDS, &[e.a, e.b, 0])
            .map(|r| Vec3::from_cells(&r))
    }

    pub fn set_entity_coords_no_offset(&self, e: Entity, pos: Vec3) {
        let p = pos.cells();
        let _ = self.call(
            id::SET_ENTITY_COORDS_NO_OFFSET,
            &[e.a, e.b, p[0], p[1], 1, 1, 0, (-1.0f32).to_bits() as u64],
        );
    }

    pub fn get_entity_heading(&self, e: Entity) -> f32 {
        self.call(id::GET_ENTITY_HEADING, &[e.a, e.b])
            .map(|r| f32::from_bits(r[0] as u32))
            .unwrap_or(0.0)
    }

    pub fn set_entity_heading(&self, e: Entity, heading_rad: f32) {
        let _ = self.call(id::SET_ENTITY_HEADING, &[e.a, e.b, heading_rad.to_bits() as u64]);
    }

    pub fn get_entity_speed(&self, e: Entity) -> f32 {
        self.call(id::GET_ENTITY_SPEED, &[e.a, e.b])
            .map(|r| f32::from_bits(r[0] as u32))
            .unwrap_or(0.0)
    }

    /// True RAGE 9 physics velocity vector in m/s (`relative = false` for world-space).
    pub fn get_entity_speed_vector(&self, e: Entity, relative: bool) -> Option<Vec3> {
        self.call(id::GET_ENTITY_SPEED_VECTOR, &[e.a, e.b, u64::from(relative)])
            .map(|r| Vec3::from_cells(&r))
    }

    /// True RAGE 9 physics angular velocity vector in world rad/s.
    pub fn get_entity_rotation_velocity(&self, e: Entity) -> Option<Vec3> {
        self.call(id::GET_ENTITY_ROTATION_VELOCITY, &[e.a, e.b])
            .map(|r| Vec3::from_cells(&r))
    }

    pub fn get_entity_forward_vector(&self, e: Entity) -> Option<Vec3> {
        self.call(id::GET_ENTITY_FORWARD_VECTOR, &[e.a, e.b])
            .map(|r| Vec3::from_cells(&r))
    }

    pub fn set_entity_velocity(&self, e: Entity, vel: Vec3) {
        let v = vel.cells();
        let _ = self.call(id::SET_ENTITY_VELOCITY, &[e.a, e.b, v[0], v[1]]);
    }

    pub fn get_entity_model(&self, e: Entity) -> u64 {
        self.call(id::GET_ENTITY_MODEL, &[e.a, e.b])
            .map(|r| r[0])
            .unwrap_or(0)
    }

    pub fn set_entity_visible(&self, e: Entity, visible: bool) {
        let _ = self.call(id::SET_ENTITY_VISIBLE, &[e.a, e.b, u64::from(visible)]);
    }

    pub fn set_entity_as_mission_entity(&self, e: Entity) {
        let _ = self.call(id::SET_ENTITY_AS_MISSION_ENTITY, &[e.a, e.b, 1, 1]);
    }

    pub fn set_entity_invincible(&self, e: Entity, invincible: bool) {
        let _ = self.call(id::SET_ENTITY_INVINCIBLE, &[e.a, e.b, u64::from(invincible)]);
    }

    pub fn delete_ped(&self, mut e: Entity) {
        if !e.is_valid() {
            return;
        }
        let ptr = &mut e as *mut Entity as usize as u64;
        let _ = self.call(id::DELETE_PED, &[ptr]);
    }

    pub fn delete_vehicle(&self, mut e: Entity) {
        if !e.is_valid() {
            return;
        }
        let ptr = &mut e as *mut Entity as usize as u64;
        let _ = self.call(id::DELETE_VEHICLE, &[ptr]);
    }

    pub fn request_model(&self, model_key: u64) {
        let _ = self.call(id::REQUEST_MODEL, &[model_key, 0]);
    }

    pub fn has_model_loaded(&self, model_key: u64) -> bool {
        self.call(id::HAS_MODEL_LOADED, &[model_key])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn set_model_as_no_longer_needed(&self, model_key: u64) {
        let _ = self.call(id::SET_MODEL_AS_NO_LONGER_NEEDED, &[model_key]);
    }

    pub fn harden_puppet_ped(&self, ped: Entity) {
        self.reset_entity_alpha(ped);
        self.set_entity_visible(ped, true);
        self.set_entity_as_mission_entity(ped);
        self.set_entity_invincible(ped, true);
        let _ = self.call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, &[ped.a, ped.b, 1]);
        // Keep-task = 0 so stale story/AI tasks don't fight our synced tasks.
        let _ = self.call(id::SET_PED_KEEP_TASK, &[ped.a, ped.b, 0]);
        let _ = self.call(id::SET_PED_FLEE_ATTRIBUTES, &[ped.a, ped.b, 0, 0]);
        self.set_ped_infinite_ammo_all(ped, true);
        self.set_ped_infinite_ammo_clip(ped, true);
        let _ = self.call(id::CLEAR_PED_TASKS_IMMEDIATELY, &[ped.a, ped.b, 1, 1]);
    }

    /// Periodic watchdog re-hardening for Player 2 puppet WITHOUT clearing active driving/aiming tasks.
    pub fn reassert_puppet_lockdown(&self, ped: Entity, alive: bool) {
        self.reset_entity_alpha(ped);
        self.set_entity_visible(ped, true);
        self.set_entity_as_mission_entity(ped);
        self.set_entity_invincible(ped, alive);
        let _ = self.call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, &[ped.a, ped.b, 1]);
        let _ = self.call(id::SET_PED_KEEP_TASK, &[ped.a, ped.b, 0]);
        let _ = self.call(id::SET_PED_FLEE_ATTRIBUTES, &[ped.a, ped.b, 0, 0]);
        self.set_ped_infinite_ammo_all(ped, true);
        self.set_ped_infinite_ammo_clip(ped, true);
    }

    /// Hardens a Joiner-mirrored world NPC / traffic driver so local AI never flees or brakes/hijacks synced cars.
    pub fn harden_mirrored_world_ped(&self, ped: Entity) {
        self.reset_entity_alpha(ped);
        self.set_entity_visible(ped, true);
        self.set_entity_as_mission_entity(ped);
        // World peds remain mortal so Joiner can fight/shoot cops & NPCs.
        self.set_entity_invincible(ped, false);
        let _ = self.call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, &[ped.a, ped.b, 1]);
        let _ = self.call(id::SET_PED_KEEP_TASK, &[ped.a, ped.b, 0]);
        let _ = self.call(id::SET_PED_FLEE_ATTRIBUTES, &[ped.a, ped.b, 0, 0]);
    }

    pub fn set_ped_infinite_ammo_all(&self, ped: Entity, toggle: bool) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(id::SET_PED_INFINITE_AMMO_ALL, &[ped.a, ped.b, u64::from(toggle)]);
    }

    pub fn set_ped_infinite_ammo_clip(&self, ped: Entity, toggle: bool) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(id::SET_PED_INFINITE_AMMO_CLIP, &[ped.a, ped.b, u64::from(toggle)]);
    }

    pub fn is_player_free_aiming(&self) -> bool {
        let pidx = (self.get_player_index() as u8) as u64;
        self.call(id::IS_PLAYER_FREE_AIMING, &[pidx])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_player_targetting_anything(&self) -> bool {
        let pidx = (self.get_player_index() as u8) as u64;
        self.call(id::IS_PLAYER_TARGETTING_ANYTHING, &[pidx])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_targetting_anything(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_TARGETTING_ANYTHING, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_using_gun_task(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_USING_GUN_TASK, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_shooting(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_SHOOTING, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_falling(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_FALLING, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_jumping(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_JUMPING, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_ragdoll(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_RAGDOLL, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_crouched(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_CROUCHED, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn set_ped_crouch_movement(&self, ped: Entity, crouch: bool, duration_ms: i32) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(
            id::SET_PED_CROUCH_MOVEMENT,
            &[ped.a, ped.b, u64::from(crouch), (duration_ms as u32) as u64],
        );
    }

    pub fn get_final_rendered_cam_coord(&self) -> Option<Vec3> {
        self.call(id::GET_FINAL_RENDERED_CAM_COORD, &[])
            .map(|r| Vec3::from_cells(&r))
            .or_else(|| {
                self.call(id::GET_GAMEPLAY_CAM_COORD, &[])
                    .map(|r| Vec3::from_cells(&r))
            })
    }

    /// Rendered camera Euler rotation in radians (ZXY order 2).
    pub fn get_final_rendered_cam_rot(&self) -> Option<Vec3> {
        self.call(id::GET_FINAL_RENDERED_CAM_ROT, &[2])
            .map(|r| Vec3::from_cells(&r))
            .or_else(|| {
                self.call(id::GET_GAMEPLAY_CAM_ROT, &[2])
                    .map(|r| Vec3::from_cells(&r))
            })
    }

    /// Computes a 3D world aim point `dist_m` meters along the active rendered camera crosshair ray.
    pub fn compute_camera_aim_target(&self, dist_m: f32) -> Option<[f32; 3]> {
        let cam = self.get_final_rendered_cam_coord()?;
        let rot = self.get_final_rendered_cam_rot()?;
        if !cam.x.is_finite() || !rot.x.is_finite() || !rot.z.is_finite() {
            return None;
        }
        let cos_pitch = rot.x.cos();
        let fwd_x = -rot.z.sin() * cos_pitch;
        let fwd_y = rot.z.cos() * cos_pitch;
        let fwd_z = rot.x.sin();
        Some([
            cam.x + fwd_x * dist_m,
            cam.y + fwd_y * dist_m,
            cam.z + fwd_z * dist_m,
        ])
    }

    /// Unified RAGE 9 `CTaskGun` at a 3D world coordinate (`controller_type`: `WCT_AIM=5`, `WCT_FIRE=8`).
    pub fn task_gun_at_coord(&self, ped: Entity, target: Vec3, controller_type: u32, gun_flags: u64) {
        if !ped.is_valid() {
            return;
        }
        let t = target.cells();
        let _ = self.call(
            id::TASK_GUN_AT_COORD,
            &[ped.a, ped.b, t[0], t[1], controller_type as u64, gun_flags],
        );
    }

    pub fn task_gun_at_coord_timed(
        &self,
        ped: Entity,
        target: Vec3,
        controller_type: u32,
        gun_flags: u64,
        duration_sec: f32,
    ) {
        if !ped.is_valid() {
            return;
        }
        let t = target.cells();
        let _ = self.call(
            id::TASK_GUN_AT_COORD_TIMED,
            &[
                ped.a,
                ped.b,
                t[0],
                t[1],
                controller_type as u64,
                gun_flags,
                duration_sec.to_bits() as u64,
                (-1i32 as u32) as u64,
                0,
                0,
            ],
        );
    }

    pub fn task_achieve_heading(&self, ped: Entity, heading_rad: f32, timeout_ms: i32) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(
            id::TASK_ACHIEVE_HEADING,
            &[
                ped.a,
                ped.b,
                heading_rad.to_bits() as u64,
                (timeout_ms as u32) as u64,
            ],
        );
    }

    pub fn task_turn_ped_to_face_coord(&self, ped: Entity, coord: Vec3, duration_ms: i32) {
        if !ped.is_valid() {
            return;
        }
        let c = coord.cells();
        let _ = self.call(
            id::TASK_TURN_PED_TO_FACE_COORD,
            &[ped.a, ped.b, c[0], c[1], (duration_ms as u32) as u64],
        );
    }

    pub fn task_stand_still(&self, ped: Entity, duration_ms: i32) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(
            id::TASK_STAND_STILL,
            &[ped.a, ped.b, (duration_ms as u32) as u64],
        );
    }

    pub fn give_weapon_loadout_by_idx(&self, ped: Entity, idx: usize) {
        let (_, name) = coop_proto::hash::WEAPON_LOADOUTS
            .get(idx)
            .copied()
            .unwrap_or(coop_proto::hash::WEAPON_LOADOUTS[0]);
        let coll = coop_proto::hash::joaat(name) as u64;
        let kind = coop_proto::hash::joaat("loadout") as u64;
        let _ = self.call(id::GIVE_WEAPON_COLLECTION_TO_PED, &[ped.a, ped.b, coll, kind]);
    }

    pub fn give_basic_weapon_loadout(&self, ped: Entity) {
        self.give_weapon_loadout_by_idx(ped, 0);
    }

    pub fn get_current_ped_weapon(&self, ped: Entity) -> u32 {
        let mut out_hash: u64 = 0;
        let ptr = &mut out_hash as *mut u64 as usize as u64;
        let ok = self
            .call(id::GET_CURRENT_PED_WEAPON, &[ped.a, ped.b, ptr, 0, 0])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false);
        if ok {
            out_hash as u32
        } else {
            0
        }
    }

    pub fn set_current_ped_weapon(&self, ped: Entity, weapon_hash: u32) {
        if weapon_hash == 0 {
            return;
        }
        let _ = self.call(
            id::SET_CURRENT_PED_WEAPON,
            &[ped.a, ped.b, weapon_hash as u64, 1, 0, 0, 0, 0],
        );
    }

    pub fn task_go_straight_to_coord(
        &self,
        ped: Entity,
        pos: Vec3,
        speed_blend: f32,
        heading_rad: f32,
    ) {
        // Verified directly from GTA VI v1.0.2.1 RVA 0x44C5BE0 / 0x44E7260:
        //   [rax+0x00..0x10] = Entity ped (2 cells)
        //   [rax+0x10..0x20] = Vec3 target pos (2 cells: x|y<<32, z|0<<32)
        //   [rax+0x20]       = f32 moveBlendRatio (lo32) | i32 timeout_ms (hi32)
        //   [rax+0x28]       = u8 bSlideFlag (lo8)       | f32 targetRadius (hi32)
        //   [rax+0x30]       = f32 desiredHeading (lo32) | 0 (hi32)
        //   [rax+0x38..0x60] = 0
        let p = pos.cells();
        let speed_and_timeout =
            (speed_blend.clamp(0.5, 3.0).to_bits() as u64) | ((20_000u32 as u64) << 32);
        let flag_and_radius = ((0.45f32).to_bits() as u64) << 32;
        let heading_cell = heading_rad.to_bits() as u64;
        let _ = self.call(
            id::TASK_GO_STRAIGHT_TO_COORD,
            &[
                ped.a,
                ped.b,
                p[0],
                p[1],
                speed_and_timeout,
                flag_and_radius,
                heading_cell,
                0,
                0,
                0,
                0,
                0,
            ],
        );
    }

    pub fn clear_ped_tasks_immediately(&self, ped: Entity) {
        let _ = self.call(id::CLEAR_PED_TASKS_IMMEDIATELY, &[ped.a, ped.b, 1, 1]);
    }

    pub fn is_ped_in_any_vehicle(&self, ped: Entity) -> bool {
        self.call(id::IS_PED_IN_ANY_VEHICLE, &[ped.a, ped.b, 0, 0, 0])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn get_vehicle_ped_is_using(&self, ped: Entity) -> Entity {
        self.call(id::GET_VEHICLE_PED_IS_USING, &[ped.a, ped.b, 0])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn get_ped_in_vehicle_seat(&self, veh: Entity, seat: i32) -> Entity {
        self.call(id::GET_PED_IN_VEHICLE_SEAT, &[veh.a, veh.b, (seat as u32) as u64])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn set_ped_into_vehicle(&self, ped: Entity, veh: Entity, seat: i32) {
        let _ = self.call(
            id::SET_PED_INTO_VEHICLE,
            &[ped.a, ped.b, veh.a, veh.b, (seat as u32) as u64],
        );
    }

    pub fn task_leave_any_vehicle(&self, ped: Entity) {
        let _ = self.call(id::TASK_LEAVE_ANY_VEHICLE, &[ped.a, ped.b, 0, 0]);
    }

    pub fn setup_vehicle(&self, veh: Entity) {
        self.set_entity_visible(veh, true);
        self.set_entity_as_mission_entity(veh);
        let _ = self.call(id::SET_VEHICLE_ON_GROUND_PROPERLY, &[veh.a, veh.b, 1, 0, 0]);
        let _ = self.call(id::SET_VEHICLE_ENGINE_ON, &[veh.a, veh.b, 1, 1, 0]);
        let _ = self.call(id::SET_VEHICLE_DOORS_LOCKED, &[veh.a, veh.b, 1]); // unlocked so players can share rides!
    }

    pub fn set_vehicle_engine_on(&self, veh: Entity, on: bool, instant: bool) {
        if !veh.is_valid() {
            return;
        }
        let _ = self.call(
            id::SET_VEHICLE_ENGINE_ON,
            &[veh.a, veh.b, u64::from(on), u64::from(instant), 0],
        );
    }

    pub fn set_vehicle_steer_bias(&self, veh: Entity, steer: f32) {
        let _ = self.call(id::SET_VEHICLE_STEER_BIAS, &[veh.a, veh.b, steer.to_bits() as u64]);
    }

    pub fn set_vehicle_forward_speed(&self, veh: Entity, speed: f32) {
        if !veh.is_valid() {
            return;
        }
        let _ = self.call(
            id::SET_VEHICLE_FORWARD_SPEED,
            &[veh.a, veh.b, speed.to_bits() as u64, 0],
        );
    }

    pub fn get_clock_hms(&self) -> (u8, u8, u8) {
        let h = self.call(id::GET_CLOCK_HOURS, &[]).map(|r| r[0] as u8).unwrap_or(12);
        let m = self.call(id::GET_CLOCK_MINUTES, &[]).map(|r| r[0] as u8).unwrap_or(0);
        let s = self.call(id::GET_CLOCK_SECONDS, &[]).map(|r| r[0] as u8).unwrap_or(0);
        (h, m, s)
    }

    pub fn set_clock_time(&self, h: u8, m: u8, s: u8) {
        let _ = self.call(id::SET_CLOCK_TIME, &[h as u64, m as u64, s as u64, 0]);
    }

    pub fn is_ped_ready_to_render(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return false;
        }
        self.call(id::IS_PED_READY_TO_RENDER, &[ped.a, ped.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(true)
    }

    pub fn set_entity_alpha(&self, e: Entity, alpha: u8) {
        let _ = self.call(id::SET_ENTITY_ALPHA, &[e.a, e.b, alpha as u64, 0]);
    }

    pub fn reset_entity_alpha(&self, e: Entity) {
        let _ = self.call(id::RESET_ENTITY_ALPHA, &[e.a, e.b]);
    }

    pub fn get_entity_rotation(&self, e: Entity) -> Option<Vec3> {
        self.call(id::GET_ENTITY_ROTATION, &[e.a, e.b, 2])
            .map(|r| Vec3::from_cells(&r))
    }

    pub fn set_entity_rotation(&self, e: Entity, rot_rad: Vec3, update_physics: bool) {
        let r = rot_rad.cells();
        let _ = self.call(
            id::SET_ENTITY_ROTATION,
            &[e.a, e.b, r[0], r[1], 2, u64::from(update_physics)],
        );
    }

    pub fn get_entity_health(&self, e: Entity) -> i32 {
        self.call(id::GET_ENTITY_HEALTH, &[e.a, e.b])
            .map(|r| r[0] as i32)
            .unwrap_or(0)
    }

    pub fn get_entity_max_health(&self, e: Entity) -> i32 {
        self.call(id::GET_ENTITY_MAX_HEALTH, &[e.a, e.b])
            .map(|r| r[0] as i32)
            .unwrap_or(200)
    }

    pub fn set_entity_health(&self, e: Entity, health: i32) {
        let _ = self.call(
            id::SET_ENTITY_HEALTH,
            &[e.a, e.b, (health as u32) as u64, 0, 0, 0, 0],
        );
    }

    pub fn is_entity_dead(&self, e: Entity) -> bool {
        if !e.is_valid() {
            return true;
        }
        self.call(id::IS_ENTITY_DEAD, &[e.a, e.b, 0])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_ped_dead_or_dying(&self, ped: Entity) -> bool {
        if !ped.is_valid() {
            return true;
        }
        self.call(id::IS_PED_DEAD_OR_DYING, &[ped.a, ped.b, 1])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn is_player_dead(&self) -> bool {
        let pidx = (self.get_player_index() as u8) as u64;
        self.call(id::IS_PLAYER_DEAD, &[pidx])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn get_players_last_vehicle(&self) -> Entity {
        self.call(id::GET_PLAYERS_LAST_VEHICLE, &[])
            .map(|r| Entity { a: r[0], b: r[1] })
            .unwrap_or(Entity::NONE)
    }

    pub fn delete_entity(&self, mut e: Entity) {
        if !e.is_valid() {
            return;
        }
        let ptr = &mut e as *mut Entity as usize as u64;
        let _ = self.call(id::DELETE_ENTITY, &[ptr]);
    }

    pub fn set_vehicle_siren(&self, veh: Entity, on: bool) {
        let _ = self.call(id::SET_VEHICLE_SIREN, &[veh.a, veh.b, u64::from(on)]);
    }

    pub fn is_vehicle_siren_on(&self, veh: Entity) -> bool {
        self.call(id::IS_VEHICLE_SIREN_ON, &[veh.a, veh.b])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn set_vehicle_brake_lights(&self, veh: Entity, on: bool) {
        let _ = self.call(id::SET_VEHICLE_BRAKE_LIGHTS, &[veh.a, veh.b, u64::from(on)]);
    }

    pub fn set_vehicle_lights(&self, veh: Entity, state: i32) {
        let _ = self.call(id::SET_VEHICLE_LIGHTS, &[veh.a, veh.b, (state as u32) as u64]);
    }

    pub fn get_ped_wanted_level(&self, ped: Entity) -> u8 {
        if !ped.is_valid() {
            return 0;
        }
        self.call(id::GET_PED_WANTED_LEVEL, &[ped.a, ped.b])
            .map(|r| (r[0] as i32).clamp(0, 6) as u8)
            .unwrap_or(0)
    }

    pub fn set_ped_wanted_level(&self, ped: Entity, stars: u8) {
        if !ped.is_valid() {
            return;
        }
        let _ = self.call(
            id::SET_PED_WANTED_LEVEL,
            &[ped.a, ped.b, (stars.min(6)) as u64],
        );
    }

    pub fn get_max_wanted_level(&self) -> u8 {
        self.call(id::GET_MAX_WANTED_LEVEL, &[])
            .map(|r| (r[0] as i32).clamp(0, 6) as u8)
            .unwrap_or(5)
    }

    pub fn set_max_wanted_level(&self, stars: u8) {
        let _ = self.call(id::SET_MAX_WANTED_LEVEL, &[(stars.min(6)) as u64]);
    }

    pub fn get_weather_state(&self) -> (u32, u32, f32) {
        let mut w1: u64 = 0;
        let mut w2: u64 = 0;
        let mut pct_bits: u64 = 0;
        let ok = self
            .call(
                id::GET_WEATHER_TYPE_TRANSITION,
                &[
                    &mut w1 as *mut u64 as usize as u64,
                    &mut w2 as *mut u64 as usize as u64,
                    &mut pct_bits as *mut u64 as usize as u64,
                ],
            )
            .is_some();
        if ok && (w1 as u32) != 0 {
            let pct = f32::from_bits(pct_bits as u32).clamp(0.0, 1.0);
            return (w1 as u32, w2 as u32, pct);
        }
        let prev = self
            .call(id::GET_PREV_WEATHER_TYPE_HASH_NAME, &[])
            .map(|r| r[0] as u32)
            .unwrap_or(0);
        (prev, prev, 0.0)
    }

    pub fn set_weather_state(&self, w1_hash: u32, w2_hash: u32, pct: f32) {
        if w1_hash == 0 {
            return;
        }
        let w2 = if w2_hash != 0 { w2_hash } else { w1_hash };
        let _ = self.call(id::CLEAR_OVERRIDE_WEATHER, &[]);
        let _ = self.call(
            id::SET_WEATHER_TYPE_TRANSITION,
            &[
                w1_hash as u64,
                w2 as u64,
                pct.clamp(0.0, 1.0).to_bits() as u64,
                1,
            ],
        );
    }

    pub fn suppress_ambient_population_this_frame(&self, suppress_cops: bool) {
        let zero = 0.0f32.to_bits() as u64;
        let _ = self.call(id::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
        let _ = self.call(id::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
        let _ = self.call(id::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
        let _ = self.call(id::SET_AMBIENT_VEH_DENSITY_EXTRA_A, &[zero]);
        let _ = self.call(id::SET_AMBIENT_VEH_DENSITY_EXTRA_B, &[zero]);
        let _ = self.call(id::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME, &[zero]);
        let _ = self.call(id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_A, &[zero]);
        let _ = self.call(id::SET_SCENARIO_PED_DENSITY_MULTIPLIER_B, &[zero]);
        if suppress_cops {
            let _ = self.call(id::SET_CREATE_RANDOM_COPS, &[0]);
        }
    }

    pub fn set_ambient_population_flags(&self, enabled: bool) {
        let v = u64::from(enabled);
        let _ = self.call(id::SET_AMBIENT_VEHICLES_ENABLED_A, &[v]);
        let _ = self.call(id::SET_AMBIENT_VEHICLES_ENABLED_B, &[v]);
        let _ = self.call(id::SET_CREATE_RANDOM_COPS, &[v]);
    }

    /// Direct SEH-protected RAGE 9 spatial-grid enumeration of all vehicles within `radius` meters
    /// (nearest-first). Automatically falls back to `GET_CLOSEST_VEHICLE` if the build differs.
    pub fn enum_vehicles_in_radius(&self, pos: Vec3, radius: f32, max_out: usize) -> Vec<Entity> {
        let cap = max_out.clamp(1, 64);
        if self.spatial_ok && self.base != 0 {
            let mut buf = vec![Entity::NONE; cap];
            let n = unsafe {
                seh_enum_vehicles_in_radius(
                    self.base as u64,
                    pos.x,
                    pos.y,
                    pos.z,
                    radius,
                    buf.as_mut_ptr(),
                    cap as i32,
                )
            };
            if n >= 0 {
                buf.truncate(n as usize);
                return buf;
            }
        }
        let mut out = Vec::new();
        let cv = self.get_closest_vehicle(pos, radius, 70);
        if cv.is_valid() {
            out.push(cv);
        }
        out
    }

    /// Direct SEH-protected RAGE 9 spatial-grid enumeration of all peds within `radius` meters
    /// (nearest-first). Automatically falls back to `GET_CLOSEST_PED` if the build differs.
    pub fn enum_peds_in_radius(&self, pos: Vec3, radius: f32, max_out: usize) -> Vec<Entity> {
        let cap = max_out.clamp(1, 64);
        if self.spatial_ok && self.base != 0 {
            let mut buf = vec![Entity::NONE; cap];
            let n = unsafe {
                seh_enum_peds_in_radius(
                    self.base as u64,
                    pos.x,
                    pos.y,
                    pos.z,
                    radius,
                    buf.as_mut_ptr(),
                    cap as i32,
                )
            };
            if n >= 0 {
                buf.truncate(n as usize);
                return buf;
            }
        }
        let mut out = Vec::new();
        let cp = self.get_closest_ped(pos, radius);
        if cp.is_valid() {
            out.push(cp);
        }
        out
    }

    pub fn get_closest_vehicle(&self, pos: Vec3, radius: f32, flags: i32) -> Entity {
        let p = pos.cells();
        self.call(
            id::GET_CLOSEST_VEHICLE,
            &[p[0], p[1], radius.to_bits() as u64, 0, (flags as u32) as u64],
        )
        .map(|r| Entity { a: r[0], b: r[1] })
        .unwrap_or(Entity::NONE)
    }

    pub fn get_closest_ped(&self, pos: Vec3, radius: f32) -> Entity {
        let p = pos.cells();
        let mut out = Entity::NONE;
        let out_ptr = &mut out as *mut Entity as usize as u64;
        let ok = self
            .call(
                id::GET_CLOSEST_PED,
                &[
                    p[0],
                    p[1],
                    radius.to_bits() as u64,
                    1,
                    1,
                    out_ptr,
                    0,
                    1,
                    0,
                    (-1i32 as u32) as u64,
                ],
            )
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false);
        if ok {
            out
        } else {
            Entity::NONE
        }
    }

    pub fn blip_add_for_coords(&self, style: u32, pos: Vec3) -> i32 {
        let p = pos.cells();
        self.call(id::BLIP_ADD_FOR_COORDS, &[style as u64, p[0], p[1]])
            .map(|r| r[0] as i32)
            .unwrap_or(0)
    }

    pub fn blip_attach_to_entity(&self, blip: i32, e: Entity) -> i32 {
        if blip == 0 || !e.is_valid() {
            return blip;
        }
        let got = self
            .call(
                id::BLIP_SET_ATTACHED_ENTITY,
                &[(blip as u32) as u64, e.a, e.b, 0x48C7_6438, 0, 1],
            )
            .map(|r| r[0] as i32)
            .unwrap_or(blip);
        if got != 0 && got != -1 {
            got
        } else {
            blip
        }
    }

    pub fn blip_set_sprite(&self, blip: i32, icon: u32) {
        if blip != 0 && icon != 0 {
            let _ = self.call(id::SET_BLIP_SPRITE, &[(blip as u32) as u64, icon as u64, 0]);
        }
    }

    pub fn blip_set_scale(&self, blip: i32, scale: f32) {
        if blip != 0 {
            let _ = self.call(
                id::SET_BLIP_SCALE,
                &[(blip as u32) as u64, scale.to_bits() as u64],
            );
        }
    }

    pub fn blip_add_modifier(&self, blip: i32, modifier: u32) {
        if blip != 0 && modifier != 0 {
            let _ = self.call(
                id::BLIP_ADD_MODIFIER,
                &[(blip as u32) as u64, modifier as u64],
            );
        }
    }

    pub fn blip_set_coords(&self, blip: i32, pos: Vec3) {
        if blip != 0 {
            let p = pos.cells();
            let _ = self.call(id::SET_BLIP_COORDS, &[(blip as u32) as u64, p[0], p[1]]);
        }
    }

    pub fn does_blip_exist(&self, blip: i32) -> bool {
        if blip == 0 {
            return false;
        }
        self.call(id::DOES_BLIP_EXIST, &[(blip as u32) as u64])
            .map(|r| (r[0] & 0xFF) != 0)
            .unwrap_or(false)
    }

    pub fn remove_blip(&self, blip: &mut i32) {
        if *blip == 0 {
            return;
        }
        #[repr(C, align(16))]
        struct BlipCell([u64; 2]);
        let mut cell = BlipCell([(*blip as u32) as u64, 0]);
        let ptr = &mut cell as *mut BlipCell as usize as u64;
        let _ = self.call(id::REMOVE_BLIP, &[ptr]);
        *blip = 0;
    }
}
