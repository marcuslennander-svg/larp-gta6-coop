use std::collections::HashMap;
use std::ffi::c_void;

/// RAGE 9 16-byte entity handle (2 x 64-bit cells). All-zero = invalid/none.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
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
}

// Verified GTA VI Xbox Series 1.0.2.1 (TimeDateStamp = 1794606036 / 0x6AF783D4) native IDs
pub mod id {
    pub const PLAYER_PED_ID: u64 = 0x6471_F11F_F69D_8A77;
    pub const GET_PLAYER_INDEX: u64 = 0x26A8_372B_B81C_7A4F;
    pub const CHANGE_PLAYER_PED: u64 = 0x0AB7_68C9_0340_657C;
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
    pub const SET_ENTITY_VELOCITY: u64 = 0x9169_2E90_E366_4484;
    pub const GET_ENTITY_MODEL: u64 = 0x6DEF_2C9A_2589_560C;
    pub const DOES_ENTITY_EXIST: u64 = 0xD1F0_E988_2BD4_2914;
    pub const DELETE_ENTITY: u64 = 0x42E6_5B68_B32C_7387;
    pub const SET_ENTITY_AS_MISSION_ENTITY: u64 = 0xF7D1_A791_23E6_3D77;
    pub const SET_ENTITY_INVINCIBLE: u64 = 0x3BD9_0347_5A3C_78C9;
    pub const FREEZE_ENTITY_POSITION: u64 = 0x294E_68AB_8261_0485;
    pub const SET_ENTITY_COLLISION: u64 = 0xF6BA_C473_0990_7DF6;
    pub const SET_ENTITY_VISIBLE: u64 = 0x37B2_7ED0_E86B_4B03;

    // Streaming & Async Create
    pub const REQUEST_MODEL: u64 = 0x9DB9_03CF_05D7_01C5;
    pub const HAS_MODEL_LOADED: u64 = 0x622A_2E49_ED7C_4747;
    pub const SET_MODEL_AS_NO_LONGER_NEEDED: u64 = 0xD742_B065_B526_9106;
    pub const VI_CREATE_PED_ASYNC: u64 = 0x84FA_C91E_D5FE_7B56;
    pub const VI_CREATE_VEHICLE_ASYNC: u64 = 0xE964_9529_58DE_F7B3;

    // Ped & Tasks & Weapons
    pub const DELETE_PED: u64 = 0x066C_9A3A_33F1_0EBF;
    pub const SET_BLOCKING_OF_NON_TEMPORARY_EVENTS: u64 = 0x9268_240B_6075_56B2;
    pub const SET_PED_KEEP_TASK: u64 = 0xF043_FD10_68E2_C789;
    pub const SET_PED_FLEE_ATTRIBUTES: u64 = 0x8371_2836_8F5D_2EEC;
    pub const TASK_GO_STRAIGHT_TO_COORD: u64 = 0xB0E1_9074_2894_A84B;
    pub const CLEAR_PED_TASKS_IMMEDIATELY: u64 = 0x834C_DF67_555C_B075;
    pub const GIVE_WEAPON_COLLECTION_TO_PED: u64 = 0x338D_A2FB_7665_FB50;
    pub const SET_CURRENT_PED_WEAPON: u64 = 0xAB68_83F3_5209_6D4D;
    pub const GET_CURRENT_PED_WEAPON: u64 = 0x465F_E2AB_C578_1BB4;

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

    // World Clock
    pub const GET_CLOCK_HOURS: u64 = 0x3D4E_6E66_37D3_0DF7;
    pub const GET_CLOCK_MINUTES: u64 = 0x47DC_2440_B1E9_DDCE;
    pub const GET_CLOCK_SECONDS: u64 = 0x9D4A_0F7F_49EF_E541;
    pub const SET_CLOCK_TIME: u64 = 0x04D2_1127_C5AD_3A60;

    // Verified in-game 2026-12-07 (test install, probes with read-back):
    // date getters agree with SET_CLOCK_DATE(15, 5, 2026) read back as 15/5/2026;
    // GET_ENTITY_HEALTH / MAX_HEALTH gave 85/170, matching the game's own crash report
    // ("Player Health: 85.00/170.00"); SET_ENTITY_HEALTH(me, 120, 0) read back as 120.
    pub const GET_CLOCK_DAY_OF_MONTH: u64 = 0x3ABB_7F5A_20D0_2869;
    pub const GET_CLOCK_MONTH: u64 = 0x8615_4E53_D2BB_1703;
    pub const GET_CLOCK_YEAR: u64 = 0x73B5_B745_1EC9_235D;
    pub const SET_CLOCK_DATE: u64 = 0xA9D6_BE1D_FD52_CF6D;
    pub const GET_ENTITY_HEALTH: u64 = 0x158C_3F08_7DC9_7878;
    pub const GET_ENTITY_MAX_HEALTH: u64 = 0x92E8_F3C3_EA28_A89F;
    pub const SET_ENTITY_HEALTH: u64 = 0x7420_54EA_53D8_9812;
    // Season (verified 2026-12-07 on the test install): the two getters read the game's
    // season table (4 entries: joaat winter/spring/summer/autumn, each with sub-variants)
    // and returned 0x3EAC282A ("winter") / 0xD74C17E3 - the exact pair the game's own script
    // passed to SET_SEASON at startup (seen in a native trace).
    pub const GET_SEASON: u64 = 0xA8DE_A124_30B4_DBDA;
    pub const GET_SEASON_SUB: u64 = 0x3F3A_CBCC_0677_FAF4;
    pub const SET_SEASON: u64 = 0xA1AF_F1EB_FAAD_1345;
    // Weather (verified 2026-12-07 on the test install). The game's weather-type table
    // (168 entries; entry 8 = joaat "rain") is indexed by the "previous" and "next" weather;
    // the getters returned table[prev] / table[next] exactly as read from memory. SET_WEATHER_
    // TRANSITION(prev, next, blend, false) with the variant hashes the getters return set
    // prev/next/blend exactly (read back 50/52/0.5); GET_WEATHER_TRANSITION's third pointer
    // got the blend (0.5). The game keeps cycling its own weather afterwards.
    pub const GET_PREV_WEATHER_TYPE: u64 = 0x4358_CD16_B414_BD51;
    pub const GET_NEXT_WEATHER_TYPE: u64 = 0x09D5_557C_AEFD_E2C9;
    pub const GET_WEATHER_TRANSITION: u64 = 0xCBD0_EB0D_F539_864D;
    pub const SET_WEATHER_TRANSITION: u64 = 0x5E21_92A2_05C1_C357;
}

pub struct NativeTable {
    map: HashMap<u64, usize>,
}

impl NativeTable {
    /// Walks `.pdata` (`IMAGE_DIRECTORY_ENTRY_EXCEPTION`) inside the mapped `larp-image-*.dll`
    /// and extracts every RAGE 9 native handler's 64-bit ID from its `argc < 0` cold path.
    pub fn scan_image(base: usize, size: usize) -> Self {
        let mut map = HashMap::with_capacity(8192);
        let mut seen: HashMap<u64, u32> = HashMap::with_capacity(8192);

        if base == 0 || size < 0x1000 {
            return Self { map };
        }
        let img = unsafe { std::slice::from_raw_parts(base as *const u8, size) };
        if &img[0..2] != b"MZ" {
            return Self { map };
        }
        let e_lfanew = u32::from_le_bytes(img[0x3C..0x40].try_into().unwrap()) as usize;
        if e_lfanew + 0x108 > size || &img[e_lfanew..e_lfanew + 4] != b"PE\0\0" {
            return Self { map };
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
            return Self { map };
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
            return Self { map };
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

        Self { map }
    }

    pub fn len(&self) -> usize {
        self.map.len()
    }

    pub fn get(&self, native_id: u64) -> Option<usize> {
        self.map.get(&native_id).copied()
    }

    /// Every (native id, handler address) pair (research mode).
    pub fn entries(&self) -> Vec<(u64, usize)> {
        self.map.iter().map(|(k, v)| (*k, *v)).collect()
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
        self.set_entity_visible(ped, true);
        self.set_entity_as_mission_entity(ped);
        self.set_entity_invincible(ped, true);
        let _ = self.call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, &[ped.a, ped.b, 1]);
        let _ = self.call(id::SET_PED_KEEP_TASK, &[ped.a, ped.b, 1]);
        let _ = self.call(id::SET_PED_FLEE_ATTRIBUTES, &[ped.a, ped.b, 0, 0]);
        let _ = self.call(id::CLEAR_PED_TASKS_IMMEDIATELY, &[ped.a, ped.b, 1, 1]);
    }

    /// Re-applies the "ignore the world" flags of [`harden_puppet_ped`] without clearing the
    /// ped's current task (safe to call while it is walking).
    pub fn reassert_puppet_control(&self, ped: Entity) {
        let _ = self.call(id::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, &[ped.a, ped.b, 1]);
        let _ = self.call(id::SET_PED_KEEP_TASK, &[ped.a, ped.b, 1]);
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

    pub fn set_vehicle_steer_bias(&self, veh: Entity, steer: f32) {
        let _ = self.call(id::SET_VEHICLE_STEER_BIAS, &[veh.a, veh.b, steer.to_bits() as u64]);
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

    /// (day of month, month as the game counts it, year); None if a call failed.
    pub fn get_clock_date(&self) -> Option<(u8, u8, u16)> {
        let d = self.call(id::GET_CLOCK_DAY_OF_MONTH, &[])?[0] as u32;
        let m = self.call(id::GET_CLOCK_MONTH, &[])?[0] as u32;
        let y = self.call(id::GET_CLOCK_YEAR, &[])?[0] as u32;
        (d <= 31 && m <= 12 && y <= 9999).then_some((d as u8, m as u8, y as u16))
    }

    pub fn set_clock_date(&self, day: u8, month: u8, year: u16) {
        let _ = self.call(id::SET_CLOCK_DATE, &[day as u64, month as u64, year as u64]);
    }

    /// (season, sub-variant) hashes; None until the game has a season.
    pub fn get_season(&self) -> Option<(u32, u32)> {
        let s = self.call(id::GET_SEASON, &[])?[0] as u32;
        let sub = self.call(id::GET_SEASON_SUB, &[])?[0] as u32;
        (s != 0).then_some((s, sub))
    }

    pub fn set_season(&self, season: u32, sub: u32) {
        let _ = self.call(id::SET_SEASON, &[season as u64, sub as u64]);
    }

    /// (previous weather, next weather, blend 0..1); None until the game has weather.
    pub fn get_weather(&self) -> Option<(u32, u32, f32)> {
        let prev = self.call(id::GET_PREV_WEATHER_TYPE, &[])?[0] as u32;
        let next = self.call(id::GET_NEXT_WEATHER_TYPE, &[])?[0] as u32;
        let (mut a, mut b, mut blend): (u64, u64, u64) = (0, 0, 0);
        let pa = &mut a as *mut u64 as usize as u64;
        let pb = &mut b as *mut u64 as usize as u64;
        let pc = &mut blend as *mut u64 as usize as u64;
        self.call(id::GET_WEATHER_TRANSITION, &[pa, pb, pc])?;
        let blend = f32::from_bits(blend as u32);
        (prev != 0 && next != 0 && blend.is_finite())
            .then_some((prev, next, blend.clamp(0.0, 1.0)))
    }

    /// Only pass hashes the game's own weather getters returned (the game looks them up
    /// in its weather-type table).
    pub fn set_weather_transition(&self, prev: u32, next: u32, blend: f32) {
        let _ = self.call(
            id::SET_WEATHER_TRANSITION,
            &[prev as u64, next as u64, blend.clamp(0.0, 1.0).to_bits() as u64, 0],
        );
    }

    /// (health, max health); None if the calls failed or the entity is gone.
    pub fn get_entity_health(&self, e: Entity) -> Option<(i32, i32)> {
        if !e.is_valid() {
            return None;
        }
        let h = self.call(id::GET_ENTITY_HEALTH, &[e.a, e.b])?[0] as i32;
        let m = self.call(id::GET_ENTITY_MAX_HEALTH, &[e.a, e.b])?[0] as i32;
        Some((h, m))
    }

    pub fn set_entity_health(&self, e: Entity, health: i32) {
        if e.is_valid() {
            let _ = self.call(id::SET_ENTITY_HEALTH, &[e.a, e.b, health.max(0) as u64, 0]);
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
