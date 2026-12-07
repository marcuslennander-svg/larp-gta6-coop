use crate::PROTOCOL_VERSION;

const MAGIC: &[u8; 4] = b"LRPC";
const MAX_STRING_BYTES: usize = 160;
const MAX_WORN_ITEMS: usize = 48;
pub const MAX_BATCH_VEHICLES: usize = 14;
pub const MAX_BATCH_PEDS: usize = 16;

pub const FLAG_ON_FOOT: u32 = 1 << 0;
pub const FLAG_IN_VEHICLE: u32 = 1 << 1;
pub const FLAG_AIMING: u32 = 1 << 2;
pub const FLAG_FIRING: u32 = 1 << 3;
pub const FLAG_SPRINTING: u32 = 1 << 4;
pub const FLAG_CROUCHING: u32 = 1 << 5;
pub const FLAG_DEAD: u32 = 1 << 6;
pub const FLAG_JUMPING: u32 = 1 << 7;
pub const FLAG_FALLING: u32 = 1 << 8;
pub const FLAG_IN_COVER: u32 = 1 << 9;
pub const FLAG_RAGDOLL: u32 = 1 << 10;
pub const FLAG_RELOADING: u32 = 1 << 11;
pub const FLAG_SIMULATED: u32 = 1 << 31;

pub const VEH_FLAG_ENGINE_ON: u8 = 1 << 0;
pub const VEH_FLAG_SIREN_ON: u8 = 1 << 1;
pub const VEH_FLAG_BRAKING: u8 = 1 << 2;
pub const VEH_FLAG_LIGHTS_ON: u8 = 1 << 3;
pub const VEH_FLAG_DEAD: u8 = 1 << 4;
pub const VEH_FLAG_PERSONAL: u8 = 1 << 5;

pub const PED_FLAG_DEAD: u8 = 1 << 0;
pub const PED_FLAG_IN_VEHICLE: u8 = 1 << 1;
pub const PED_FLAG_COMBAT: u8 = 1 << 2;
pub const PED_FLAG_COP: u8 = 1 << 3;
pub const PED_FLAG_SPRINTING: u8 = 1 << 4;
pub const PED_FLAG_AIMING: u8 = 1 << 5;
pub const PED_FLAG_FIRING: u8 = 1 << 6;
pub const PED_FLAG_CROUCHING: u8 = 1 << 7;

/// Sentinel `seat_index` meaning the sender ped is NOT seated inside this vehicle.
pub const SEAT_NONE: i8 = -128;

#[derive(Debug, Clone, PartialEq)]
pub struct PlayerState {
    pub seq: u32,
    pub tick_ms: u32,
    pub pos: [f32; 3],
    pub vel: [f32; 3],
    pub heading: f32,
    pub speed: f32,
    pub flags: u32,
    pub weapon_hash: u32,
    pub model_key: u64,
    pub char_hash: u32, // 0x072B3FF4 Jason, 0xD058819F Lucia, or 0 for NPC/custom
    pub health: u16,
    pub max_health: u16,
    pub aim_target: [f32; 3],
    pub shot_seq: u16,
    pub veh_net_id: u32,
    pub seat_index: i8,
}

impl Default for PlayerState {
    fn default() -> Self {
        Self {
            seq: 0,
            tick_ms: 0,
            pos: [0.0, 0.0, 0.0],
            vel: [0.0, 0.0, 0.0],
            heading: 0.0,
            speed: 0.0,
            flags: FLAG_ON_FOOT | FLAG_SIMULATED,
            weapon_hash: 0,
            model_key: 0,
            char_hash: 0,
            health: 200,
            max_health: 200,
            aim_target: [0.0, 0.0, 0.0],
            shot_seq: 0,
            veh_net_id: 0,
            seat_index: SEAT_NONE,
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct VehicleState {
    pub seq: u32,
    pub tick_ms: u32,
    pub net_id: u32,
    pub owner_is_joiner: bool,
    pub lease_epoch: u16,
    pub model_key: u64,
    pub pos: [f32; 3],
    pub vel: [f32; 3],
    pub rot: [f32; 3],
    pub ang_vel: [f32; 3],
    pub heading: f32,
    pub speed: f32,
    pub steer: f32,
    pub seat_index: i8,
    pub occupied: bool,
    pub veh_flags: u8,
    pub health: u16,
}

impl Default for VehicleState {
    fn default() -> Self {
        Self {
            seq: 0,
            tick_ms: 0,
            net_id: 1,
            owner_is_joiner: false,
            lease_epoch: 0,
            model_key: 0,
            pos: [0.0, 0.0, 0.0],
            vel: [0.0, 0.0, 0.0],
            rot: [0.0, 0.0, 0.0],
            ang_vel: [0.0, 0.0, 0.0],
            heading: 0.0,
            speed: 0.0,
            steer: 0.0,
            seat_index: SEAT_NONE,
            occupied: false,
            veh_flags: VEH_FLAG_ENGINE_ON,
            health: 1000,
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct NetPedState {
    pub net_id: u32,
    pub model_key: u64,
    pub pos: [f32; 3],
    pub vel: [f32; 3],
    pub heading: f32,
    pub speed: f32,
    pub health: u16,
    pub weapon_hash: u32,
    pub ped_flags: u8,
    pub veh_net_id: u32,
    pub seat_index: i8,
    pub aim_target: [f32; 3],
}

impl Default for NetPedState {
    fn default() -> Self {
        Self {
            net_id: 0,
            model_key: 0,
            pos: [0.0, 0.0, 0.0],
            vel: [0.0, 0.0, 0.0],
            heading: 0.0,
            speed: 0.0,
            health: 200,
            weapon_hash: 0,
            ped_flags: 0,
            veh_net_id: 0,
            seat_index: SEAT_NONE,
            aim_target: [0.0, 0.0, 0.0],
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub struct WorldState {
    pub hour: u8,
    pub minute: u8,
    pub second: u8,
    pub weather_hash: u32,
    pub weather_next_hash: u32,
    pub weather_blend: f32,
    pub wanted_stars: u8,
    pub max_wanted_stars: u8,
    pub wanted_seq: u32,
}

impl Default for WorldState {
    fn default() -> Self {
        Self {
            hour: 12,
            minute: 0,
            second: 0,
            weather_hash: 0,
            weather_next_hash: 0,
            weather_blend: 0.0,
            wanted_stars: 0,
            max_wanted_stars: 5,
            wanted_seq: 0,
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
pub enum WorldEvent {
    /// Joiner committed a crime and local wanted stars escalated above Host's last broadcast.
    CrimeReport {
        wanted_stars: u8,
        pos: [f32; 3],
    },
    /// Joiner damaged or destroyed a Host-authoritative world ped or vehicle.
    EntityDamage {
        is_vehicle: bool,
        net_id: u32,
        new_health: u16,
        fatal: bool,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct ProfileSync {
    pub wallet_cash: i64,
    pub bank_cash: i64,
    pub stash_cash: i64,
    pub personal_vehicle_key: u64,
    pub personal_vehicle_name: String,
    pub weapon_loadout_idx: u8,
    pub storage_items_count: u32,
    pub storage_summary: String,
}

/// Live clothing & character appearance sync (GTA VI inventory wardrobe item IDs).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct OutfitSync {
    pub char_hash: u32,
    pub model_key: u64,
    pub outfit_hash: u32,
    pub worn_items: Vec<u32>,
}

/// Host-authoritative saved data for Player 2, restored immediately when P2 reconnects to the same Host!
#[derive(Debug, Clone, PartialEq, Default)]
pub struct PeerSaveRestore {
    pub wallet_cash: i64,
    pub bank_cash: i64,
    pub stash_cash: i64,
    pub char_hash: u32,
    pub model_key: u64,
    pub outfit_hash: u32,
    pub worn_items: Vec<u32>,
    pub personal_vehicle_key: u64,
    pub personal_vehicle_name: String,
    pub weapon_loadout_idx: u8,
    pub storage_summary: String,
    pub has_last_pos: bool,
    pub last_pos: [f32; 3],
    pub last_heading: f32,
    /// Weapon in hand when last seen (0 = unknown). Sent after the original fields, so
    /// older mods simply ignore it.
    pub weapon_hash: u32,
    /// Model of the last vehicle the player was in (0 = none / unknown). Same compatibility.
    pub last_vehicle_key: u64,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Packet {
    Hello {
        protocol: u8,
        game_hash: String,
        token: String,
        player_name: String,
    },
    Welcome {
        accepted: bool,
        game_hash: String,
        peer_name: String,
        reason: String,
    },
    Ping {
        seq: u32,
        sent_us: u64,
    },
    Pong {
        seq: u32,
        sent_us: u64,
    },
    PlayerState(PlayerState),
    VehicleState(VehicleState),
    WorldState(WorldState),
    Disconnect {
        reason: String,
    },
    ProfileSync(ProfileSync),
    CashTransfer {
        transfer_id: u32,
        amount: i64,
        memo: String,
    },
    CashTransferAck {
        transfer_id: u32,
        accepted: bool,
    },
    OutfitSync(OutfitSync),
    PeerSaveRestore(PeerSaveRestore),
    NameUpdate {
        player_name: String,
    },
    /// Joiner's launcher asks the Host's running game for its current story save.
    SaveRequest {
        protocol: u8,
        game_hash: String,
        token: String,
    },
    /// Host's answer: the save snapshot to download (or why not).
    SaveInfo {
        accepted: bool,
        snapshot_id: u64,
        total_len: u32,
        blob_hash: u64,
        reason: String,
    },
    /// Ask for one chunk of a snapshot, starting at `offset`.
    SaveChunkRequest {
        snapshot_id: u64,
        offset: u32,
    },
    /// One chunk of save data (at most `MAX_SAVE_CHUNK` bytes).
    SaveChunk {
        snapshot_id: u64,
        offset: u32,
        data: Vec<u8>,
    },
    /// Joiner asks Host for a canonical `net_id` (and optional driver lease) on a vehicle.
    VehicleClaimRequest {
        client_temp_id: u32,
        model_key: u64,
        pos: [f32; 3],
        rot: [f32; 3],
        heading: f32,
        seat_index: i8,
        is_personal: bool,
    },
    /// Host assigns canonical `net_id` + initial lease state for Joiner's claimed vehicle.
    VehicleClaimAck {
        client_temp_id: u32,
        canonical_net_id: u32,
        owner_is_joiner: bool,
        lease_epoch: u16,
    },
    /// Bidirectional vehicle seat / driver-lease negotiation (Host resolves conflicts with Host priority).
    VehicleLeaseUpdate {
        net_id: u32,
        request_driver: bool,
        seat_index: i8,
        owner_is_joiner: bool,
        lease_epoch: u16,
    },
    /// Host -> Joiner 15 Hz batch of active synced vehicles (parked cars, traffic, police cruisers).
    VehicleRegistryBatch {
        seq: u32,
        tick_ms: u32,
        vehicles: Vec<VehicleState>,
    },
    /// Host -> Joiner 15 Hz batch of active nearby world peds & police officers within AOI.
    WorldPedsBatch {
        seq: u32,
        tick_ms: u32,
        peds: Vec<NetPedState>,
    },
    /// Joiner -> Host authoritative world event (crime heat escalation, entity damage/kill).
    WorldEvent(WorldEvent),
}

/// Save chunk payload size: keeps every datagram well under a 1400-byte path MTU.
pub const MAX_SAVE_CHUNK: usize = 1024;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DecodeError {
    TooShort,
    BadMagic,
    UnsupportedVersion(u8),
    UnknownKind(u8),
    StringTooLong(usize),
    TooManyItems(usize),
    InvalidUtf8,
}

impl std::fmt::Display for DecodeError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::TooShort => write!(f, "packet truncated"),
            Self::BadMagic => write!(f, "invalid packet magic"),
            Self::UnsupportedVersion(v) => write!(f, "unsupported protocol version {}", v),
            Self::UnknownKind(k) => write!(f, "unknown packet kind {}", k),
            Self::StringTooLong(n) => write!(f, "string exceeds {} bytes ({})", MAX_STRING_BYTES, n),
            Self::TooManyItems(n) => write!(f, "too many outfit items ({})", n),
            Self::InvalidUtf8 => write!(f, "invalid UTF-8 in packet string"),
        }
    }
}

impl Packet {
    pub fn encode(&self) -> Vec<u8> {
        let mut buf = Vec::with_capacity(256);
        buf.extend_from_slice(MAGIC);
        buf.push(PROTOCOL_VERSION);
        match self {
            Packet::Hello {
                protocol,
                game_hash,
                token,
                player_name,
            } => {
                buf.push(1);
                buf.push(*protocol);
                write_str(&mut buf, game_hash);
                write_str(&mut buf, token);
                write_str(&mut buf, player_name);
            }
            Packet::Welcome {
                accepted,
                game_hash,
                peer_name,
                reason,
            } => {
                buf.push(2);
                buf.push(u8::from(*accepted));
                write_str(&mut buf, game_hash);
                write_str(&mut buf, peer_name);
                write_str(&mut buf, reason);
            }
            Packet::Ping { seq, sent_us } => {
                buf.push(3);
                buf.extend_from_slice(&seq.to_le_bytes());
                buf.extend_from_slice(&sent_us.to_le_bytes());
            }
            Packet::Pong { seq, sent_us } => {
                buf.push(4);
                buf.extend_from_slice(&seq.to_le_bytes());
                buf.extend_from_slice(&sent_us.to_le_bytes());
            }
            Packet::PlayerState(s) => {
                buf.push(5);
                buf.extend_from_slice(&s.seq.to_le_bytes());
                buf.extend_from_slice(&s.tick_ms.to_le_bytes());
                write_f32_array(&mut buf, &s.pos);
                write_f32_array(&mut buf, &s.vel);
                buf.extend_from_slice(&s.heading.to_le_bytes());
                buf.extend_from_slice(&s.speed.to_le_bytes());
                buf.extend_from_slice(&s.flags.to_le_bytes());
                buf.extend_from_slice(&s.weapon_hash.to_le_bytes());
                buf.extend_from_slice(&s.model_key.to_le_bytes());
                buf.extend_from_slice(&s.char_hash.to_le_bytes());
                buf.extend_from_slice(&s.health.to_le_bytes());
                buf.extend_from_slice(&s.max_health.to_le_bytes());
                // v4 combat/animation & shared-ride seating tail (19 bytes)
                write_f32_array(&mut buf, &s.aim_target);
                buf.extend_from_slice(&s.shot_seq.to_le_bytes());
                buf.extend_from_slice(&s.veh_net_id.to_le_bytes());
                buf.push(s.seat_index as u8);
            }
            Packet::VehicleState(v) => {
                buf.push(6);
                write_vehicle_state(&mut buf, v);
            }
            Packet::WorldState(w) => {
                buf.push(7);
                buf.push(w.hour);
                buf.push(w.minute);
                buf.push(w.second);
                buf.extend_from_slice(&w.weather_hash.to_le_bytes());
                buf.extend_from_slice(&w.weather_next_hash.to_le_bytes());
                buf.extend_from_slice(&w.weather_blend.to_le_bytes());
                buf.push(w.wanted_stars);
                buf.push(w.max_wanted_stars);
                buf.extend_from_slice(&w.wanted_seq.to_le_bytes());
            }
            Packet::Disconnect { reason } => {
                buf.push(8);
                write_str(&mut buf, reason);
            }
            Packet::ProfileSync(p) => {
                buf.push(9);
                buf.extend_from_slice(&p.wallet_cash.to_le_bytes());
                buf.extend_from_slice(&p.bank_cash.to_le_bytes());
                buf.extend_from_slice(&p.stash_cash.to_le_bytes());
                buf.extend_from_slice(&p.personal_vehicle_key.to_le_bytes());
                write_str(&mut buf, &p.personal_vehicle_name);
                buf.push(p.weapon_loadout_idx);
                buf.extend_from_slice(&p.storage_items_count.to_le_bytes());
                write_str(&mut buf, &p.storage_summary);
            }
            Packet::CashTransfer {
                transfer_id,
                amount,
                memo,
            } => {
                buf.push(10);
                buf.extend_from_slice(&transfer_id.to_le_bytes());
                buf.extend_from_slice(&amount.to_le_bytes());
                write_str(&mut buf, memo);
            }
            Packet::CashTransferAck {
                transfer_id,
                accepted,
            } => {
                buf.push(11);
                buf.extend_from_slice(&transfer_id.to_le_bytes());
                buf.push(u8::from(*accepted));
            }
            Packet::OutfitSync(o) => {
                buf.push(12);
                buf.extend_from_slice(&o.char_hash.to_le_bytes());
                buf.extend_from_slice(&o.model_key.to_le_bytes());
                buf.extend_from_slice(&o.outfit_hash.to_le_bytes());
                write_u32_vec(&mut buf, &o.worn_items);
            }
            Packet::PeerSaveRestore(r) => {
                buf.push(13);
                buf.extend_from_slice(&r.wallet_cash.to_le_bytes());
                buf.extend_from_slice(&r.bank_cash.to_le_bytes());
                buf.extend_from_slice(&r.stash_cash.to_le_bytes());
                buf.extend_from_slice(&r.char_hash.to_le_bytes());
                buf.extend_from_slice(&r.model_key.to_le_bytes());
                buf.extend_from_slice(&r.outfit_hash.to_le_bytes());
                write_u32_vec(&mut buf, &r.worn_items);
                buf.extend_from_slice(&r.personal_vehicle_key.to_le_bytes());
                write_str(&mut buf, &r.personal_vehicle_name);
                buf.push(r.weapon_loadout_idx);
                write_str(&mut buf, &r.storage_summary);
                buf.push(u8::from(r.has_last_pos));
                write_f32_array(&mut buf, &r.last_pos);
                buf.extend_from_slice(&r.last_heading.to_le_bytes());
                // Optional tail (added later): older decoders stop reading before it.
                buf.extend_from_slice(&r.weapon_hash.to_le_bytes());
                buf.extend_from_slice(&r.last_vehicle_key.to_le_bytes());
            }
            Packet::NameUpdate { player_name } => {
                buf.push(14);
                write_str(&mut buf, player_name);
            }
            Packet::SaveRequest {
                protocol,
                game_hash,
                token,
            } => {
                buf.push(15);
                buf.push(*protocol);
                write_str(&mut buf, game_hash);
                write_str(&mut buf, token);
            }
            Packet::SaveInfo {
                accepted,
                snapshot_id,
                total_len,
                blob_hash,
                reason,
            } => {
                buf.push(16);
                buf.push(u8::from(*accepted));
                buf.extend_from_slice(&snapshot_id.to_le_bytes());
                buf.extend_from_slice(&total_len.to_le_bytes());
                buf.extend_from_slice(&blob_hash.to_le_bytes());
                write_str(&mut buf, reason);
            }
            Packet::SaveChunkRequest {
                snapshot_id,
                offset,
            } => {
                buf.push(17);
                buf.extend_from_slice(&snapshot_id.to_le_bytes());
                buf.extend_from_slice(&offset.to_le_bytes());
            }
            Packet::SaveChunk {
                snapshot_id,
                offset,
                data,
            } => {
                buf.push(18);
                buf.extend_from_slice(&snapshot_id.to_le_bytes());
                buf.extend_from_slice(&offset.to_le_bytes());
                let n = data.len().min(MAX_SAVE_CHUNK);
                buf.extend_from_slice(&(n as u16).to_le_bytes());
                buf.extend_from_slice(&data[..n]);
            }
            Packet::VehicleClaimRequest {
                client_temp_id,
                model_key,
                pos,
                rot,
                heading,
                seat_index,
                is_personal,
            } => {
                buf.push(19);
                buf.extend_from_slice(&client_temp_id.to_le_bytes());
                buf.extend_from_slice(&model_key.to_le_bytes());
                write_f32_array(&mut buf, pos);
                write_f32_array(&mut buf, rot);
                buf.extend_from_slice(&heading.to_le_bytes());
                buf.push(*seat_index as u8);
                buf.push(u8::from(*is_personal));
            }
            Packet::VehicleClaimAck {
                client_temp_id,
                canonical_net_id,
                owner_is_joiner,
                lease_epoch,
            } => {
                buf.push(20);
                buf.extend_from_slice(&client_temp_id.to_le_bytes());
                buf.extend_from_slice(&canonical_net_id.to_le_bytes());
                buf.push(u8::from(*owner_is_joiner));
                buf.extend_from_slice(&lease_epoch.to_le_bytes());
            }
            Packet::VehicleLeaseUpdate {
                net_id,
                request_driver,
                seat_index,
                owner_is_joiner,
                lease_epoch,
            } => {
                buf.push(21);
                buf.extend_from_slice(&net_id.to_le_bytes());
                buf.push(u8::from(*request_driver));
                buf.push(*seat_index as u8);
                buf.push(u8::from(*owner_is_joiner));
                buf.extend_from_slice(&lease_epoch.to_le_bytes());
            }
            Packet::VehicleRegistryBatch {
                seq,
                tick_ms,
                vehicles,
            } => {
                buf.push(22);
                buf.extend_from_slice(&seq.to_le_bytes());
                buf.extend_from_slice(&tick_ms.to_le_bytes());
                let n = vehicles.len().min(MAX_BATCH_VEHICLES);
                buf.push(n as u8);
                for v in &vehicles[..n] {
                    write_vehicle_state(&mut buf, v);
                }
            }
            Packet::WorldPedsBatch { seq, tick_ms, peds } => {
                buf.push(23);
                buf.extend_from_slice(&seq.to_le_bytes());
                buf.extend_from_slice(&tick_ms.to_le_bytes());
                let n = peds.len().min(MAX_BATCH_PEDS);
                buf.push(n as u8);
                for p in &peds[..n] {
                    write_net_ped(&mut buf, p);
                }
            }
            Packet::WorldEvent(ev) => {
                buf.push(24);
                match ev {
                    WorldEvent::CrimeReport { wanted_stars, pos } => {
                        buf.push(1);
                        buf.push(*wanted_stars);
                        write_f32_array(&mut buf, pos);
                    }
                    WorldEvent::EntityDamage {
                        is_vehicle,
                        net_id,
                        new_health,
                        fatal,
                    } => {
                        buf.push(2);
                        buf.push(u8::from(*is_vehicle));
                        buf.extend_from_slice(&net_id.to_le_bytes());
                        buf.extend_from_slice(&new_health.to_le_bytes());
                        buf.push(u8::from(*fatal));
                    }
                }
            }
        }
        buf
    }

    pub fn decode(data: &[u8]) -> Result<Self, DecodeError> {
        if data.len() < 6 {
            return Err(DecodeError::TooShort);
        }
        if &data[0..4] != MAGIC {
            return Err(DecodeError::BadMagic);
        }
        let ver = data[4];
        let kind = data[5];
        // Allow Hello (1) and SaveRequest (15) from older protocol versions to decode so Host
        // can reply with an explicit Welcome/SaveInfo rejection reason instead of silent timeout!
        if ver != PROTOCOL_VERSION && kind != 1 && kind != 15 {
            return Err(DecodeError::UnsupportedVersion(ver));
        }
        let mut r = Reader::new(&data[6..]);
        match kind {
            1 => Ok(Packet::Hello {
                protocol: r.read_u8()?,
                game_hash: r.read_str()?,
                token: r.read_str()?,
                player_name: r.read_str()?,
            }),
            2 => Ok(Packet::Welcome {
                accepted: r.read_u8()? != 0,
                game_hash: r.read_str()?,
                peer_name: r.read_str()?,
                reason: r.read_str()?,
            }),
            3 => Ok(Packet::Ping {
                seq: r.read_u32()?,
                sent_us: r.read_u64()?,
            }),
            4 => Ok(Packet::Pong {
                seq: r.read_u32()?,
                sent_us: r.read_u64()?,
            }),
            5 => {
                let mut st = PlayerState {
                    seq: r.read_u32()?,
                    tick_ms: r.read_u32()?,
                    pos: r.read_f32x3()?,
                    vel: r.read_f32x3()?,
                    heading: r.read_f32()?,
                    speed: r.read_f32()?,
                    flags: r.read_u32()?,
                    weapon_hash: r.read_u32()?,
                    model_key: r.read_u64()?,
                    char_hash: r.read_u32()?,
                    health: if r.remaining() >= 4 { r.read_u16()? } else { 200 },
                    max_health: if r.remaining() >= 2 { r.read_u16()? } else { 200 },
                    aim_target: [0.0, 0.0, 0.0],
                    shot_seq: 0,
                    veh_net_id: 0,
                    seat_index: SEAT_NONE,
                };
                if r.remaining() >= 19 {
                    st.aim_target = r.read_f32x3()?;
                    st.shot_seq = r.read_u16()?;
                    st.veh_net_id = r.read_u32()?;
                    st.seat_index = r.read_u8()? as i8;
                }
                Ok(Packet::PlayerState(st))
            }
            6 => Ok(Packet::VehicleState(read_vehicle_state(&mut r)?)),
            7 => Ok(Packet::WorldState(WorldState {
                hour: r.read_u8()?,
                minute: r.read_u8()?,
                second: r.read_u8()?,
                weather_hash: r.read_u32()?,
                weather_next_hash: if r.remaining() >= 4 { r.read_u32()? } else { 0 },
                weather_blend: if r.remaining() >= 4 { r.read_f32()? } else { 0.0 },
                wanted_stars: if r.remaining() >= 1 { r.read_u8()? } else { 0 },
                max_wanted_stars: if r.remaining() >= 1 { r.read_u8()? } else { 5 },
                wanted_seq: if r.remaining() >= 4 { r.read_u32()? } else { 0 },
            })),
            8 => Ok(Packet::Disconnect {
                reason: r.read_str()?,
            }),
            9 => Ok(Packet::ProfileSync(ProfileSync {
                wallet_cash: r.read_i64()?,
                bank_cash: r.read_i64()?,
                stash_cash: r.read_i64()?,
                personal_vehicle_key: r.read_u64()?,
                personal_vehicle_name: r.read_str()?,
                weapon_loadout_idx: r.read_u8()?,
                storage_items_count: r.read_u32()?,
                storage_summary: r.read_str()?,
            })),
            10 => Ok(Packet::CashTransfer {
                transfer_id: r.read_u32()?,
                amount: r.read_i64()?,
                memo: r.read_str()?,
            }),
            11 => Ok(Packet::CashTransferAck {
                transfer_id: r.read_u32()?,
                accepted: r.read_u8()? != 0,
            }),
            12 => Ok(Packet::OutfitSync(OutfitSync {
                char_hash: r.read_u32()?,
                model_key: r.read_u64()?,
                outfit_hash: r.read_u32()?,
                worn_items: r.read_u32_vec()?,
            })),
            13 => {
                let mut restore = PeerSaveRestore {
                    wallet_cash: r.read_i64()?,
                    bank_cash: r.read_i64()?,
                    stash_cash: r.read_i64()?,
                    char_hash: r.read_u32()?,
                    model_key: r.read_u64()?,
                    outfit_hash: r.read_u32()?,
                    worn_items: r.read_u32_vec()?,
                    personal_vehicle_key: r.read_u64()?,
                    personal_vehicle_name: r.read_str()?,
                    weapon_loadout_idx: r.read_u8()?,
                    storage_summary: r.read_str()?,
                    has_last_pos: r.read_u8()? != 0,
                    last_pos: r.read_f32x3()?,
                    last_heading: r.read_f32()?,
                    weapon_hash: 0,
                    last_vehicle_key: 0,
                };
                // Optional tail: missing when the host runs an older mod.
                if r.remaining() >= 12 {
                    restore.weapon_hash = r.read_u32()?;
                    restore.last_vehicle_key = r.read_u64()?;
                }
                Ok(Packet::PeerSaveRestore(restore))
            }
            14 => Ok(Packet::NameUpdate {
                player_name: r.read_str()?,
            }),
            15 => Ok(Packet::SaveRequest {
                protocol: r.read_u8()?,
                game_hash: r.read_str()?,
                token: r.read_str()?,
            }),
            16 => Ok(Packet::SaveInfo {
                accepted: r.read_u8()? != 0,
                snapshot_id: r.read_u64()?,
                total_len: r.read_u32()?,
                blob_hash: r.read_u64()?,
                reason: r.read_str()?,
            }),
            17 => Ok(Packet::SaveChunkRequest {
                snapshot_id: r.read_u64()?,
                offset: r.read_u32()?,
            }),
            18 => {
                let snapshot_id = r.read_u64()?;
                let offset = r.read_u32()?;
                let n = r.read_u16()? as usize;
                if n > MAX_SAVE_CHUNK {
                    return Err(DecodeError::TooManyItems(n));
                }
                Ok(Packet::SaveChunk {
                    snapshot_id,
                    offset,
                    data: r.take(n)?.to_vec(),
                })
            }
            19 => Ok(Packet::VehicleClaimRequest {
                client_temp_id: r.read_u32()?,
                model_key: r.read_u64()?,
                pos: r.read_f32x3()?,
                rot: r.read_f32x3()?,
                heading: r.read_f32()?,
                seat_index: r.read_u8()? as i8,
                is_personal: r.read_u8()? != 0,
            }),
            20 => Ok(Packet::VehicleClaimAck {
                client_temp_id: r.read_u32()?,
                canonical_net_id: r.read_u32()?,
                owner_is_joiner: r.read_u8()? != 0,
                lease_epoch: r.read_u16()?,
            }),
            21 => Ok(Packet::VehicleLeaseUpdate {
                net_id: r.read_u32()?,
                request_driver: r.read_u8()? != 0,
                seat_index: r.read_u8()? as i8,
                owner_is_joiner: r.read_u8()? != 0,
                lease_epoch: r.read_u16()?,
            }),
            22 => {
                let seq = r.read_u32()?;
                let tick_ms = r.read_u32()?;
                let count = r.read_u8()? as usize;
                if count > MAX_BATCH_VEHICLES {
                    return Err(DecodeError::TooManyItems(count));
                }
                let mut vehicles = Vec::with_capacity(count);
                for _ in 0..count {
                    vehicles.push(read_vehicle_state(&mut r)?);
                }
                Ok(Packet::VehicleRegistryBatch {
                    seq,
                    tick_ms,
                    vehicles,
                })
            }
            23 => {
                let seq = r.read_u32()?;
                let tick_ms = r.read_u32()?;
                let count = r.read_u8()? as usize;
                if count > MAX_BATCH_PEDS {
                    return Err(DecodeError::TooManyItems(count));
                }
                let mut peds = Vec::with_capacity(count);
                for _ in 0..count {
                    peds.push(read_net_ped(&mut r)?);
                }
                Ok(Packet::WorldPedsBatch { seq, tick_ms, peds })
            }
            24 => {
                let sub = r.read_u8()?;
                match sub {
                    1 => Ok(Packet::WorldEvent(WorldEvent::CrimeReport {
                        wanted_stars: r.read_u8()?,
                        pos: r.read_f32x3()?,
                    })),
                    2 => Ok(Packet::WorldEvent(WorldEvent::EntityDamage {
                        is_vehicle: r.read_u8()? != 0,
                        net_id: r.read_u32()?,
                        new_health: r.read_u16()?,
                        fatal: r.read_u8()? != 0,
                    })),
                    other => Err(DecodeError::UnknownKind(other)),
                }
            }
            other => Err(DecodeError::UnknownKind(other)),
        }
    }
}

fn write_vehicle_state(buf: &mut Vec<u8>, v: &VehicleState) {
    buf.extend_from_slice(&v.seq.to_le_bytes());
    buf.extend_from_slice(&v.tick_ms.to_le_bytes());
    buf.extend_from_slice(&v.net_id.to_le_bytes());
    buf.push(u8::from(v.owner_is_joiner));
    buf.extend_from_slice(&v.lease_epoch.to_le_bytes());
    buf.extend_from_slice(&v.model_key.to_le_bytes());
    write_f32_array(buf, &v.pos);
    write_f32_array(buf, &v.vel);
    write_f32_array(buf, &v.rot);
    buf.extend_from_slice(&v.heading.to_le_bytes());
    buf.extend_from_slice(&v.speed.to_le_bytes());
    buf.extend_from_slice(&v.steer.to_le_bytes());
    buf.push(v.seat_index as u8);
    buf.push(u8::from(v.occupied));
    buf.push(v.veh_flags);
    buf.extend_from_slice(&v.health.to_le_bytes());
    // Compact 6-byte fixed-point angular velocity (milliradians/sec, ±32.767 rad/s)
    // keeps 14-vehicle batches strictly under 1200 bytes.
    for &w in &v.ang_vel {
        let q = if w.is_finite() {
            (w * 1000.0).round().clamp(-32767.0, 32767.0) as i16
        } else {
            0i16
        };
        buf.extend_from_slice(&q.to_le_bytes());
    }
}

fn read_vehicle_state(r: &mut Reader<'_>) -> Result<VehicleState, DecodeError> {
    let mut v = VehicleState {
        seq: r.read_u32()?,
        tick_ms: r.read_u32()?,
        net_id: r.read_u32()?,
        owner_is_joiner: r.read_u8()? != 0,
        lease_epoch: r.read_u16()?,
        model_key: r.read_u64()?,
        pos: r.read_f32x3()?,
        vel: r.read_f32x3()?,
        rot: r.read_f32x3()?,
        ang_vel: [0.0, 0.0, 0.0],
        heading: r.read_f32()?,
        speed: r.read_f32()?,
        steer: r.read_f32()?,
        seat_index: r.read_u8()? as i8,
        occupied: r.read_u8()? != 0,
        veh_flags: r.read_u8()?,
        health: r.read_u16()?,
    };
    if r.remaining() >= 6 {
        let wx = (r.read_u16()? as i16) as f32 / 1000.0;
        let wy = (r.read_u16()? as i16) as f32 / 1000.0;
        let wz = (r.read_u16()? as i16) as f32 / 1000.0;
        v.ang_vel = [wx, wy, wz];
    }
    Ok(v)
}

fn write_net_ped(buf: &mut Vec<u8>, p: &NetPedState) {
    buf.extend_from_slice(&p.net_id.to_le_bytes());
    buf.extend_from_slice(&p.model_key.to_le_bytes());
    write_f32_array(buf, &p.pos);
    write_f32_array(buf, &p.vel);
    buf.extend_from_slice(&p.heading.to_le_bytes());
    buf.extend_from_slice(&p.speed.to_le_bytes());
    buf.extend_from_slice(&p.health.to_le_bytes());
    buf.extend_from_slice(&p.weapon_hash.to_le_bytes());
    buf.push(p.ped_flags);
    buf.extend_from_slice(&p.veh_net_id.to_le_bytes());
    buf.push(p.seat_index as u8);
    if (p.ped_flags & (PED_FLAG_AIMING | PED_FLAG_FIRING)) != 0 {
        write_f32_array(buf, &p.aim_target);
    }
}

fn read_net_ped(r: &mut Reader<'_>) -> Result<NetPedState, DecodeError> {
    let net_id = r.read_u32()?;
    let model_key = r.read_u64()?;
    let pos = r.read_f32x3()?;
    let vel = r.read_f32x3()?;
    let heading = r.read_f32()?;
    let speed = r.read_f32()?;
    let health = r.read_u16()?;
    let weapon_hash = r.read_u32()?;
    let ped_flags = r.read_u8()?;
    let veh_net_id = r.read_u32()?;
    let seat_index = r.read_u8()? as i8;
    let aim_target = if (ped_flags & (PED_FLAG_AIMING | PED_FLAG_FIRING)) != 0 {
        r.read_f32x3()?
    } else {
        [0.0, 0.0, 0.0]
    };
    Ok(NetPedState {
        net_id,
        model_key,
        pos,
        vel,
        heading,
        speed,
        health,
        weapon_hash,
        ped_flags,
        veh_net_id,
        seat_index,
        aim_target,
    })
}

fn write_str(buf: &mut Vec<u8>, s: &str) {
    let mut end = s.len().min(MAX_STRING_BYTES);
    while end > 0 && !s.is_char_boundary(end) {
        end -= 1;
    }
    let bytes = &s.as_bytes()[..end];
    buf.extend_from_slice(&(bytes.len() as u16).to_le_bytes());
    buf.extend_from_slice(bytes);
}

fn write_f32_array(buf: &mut Vec<u8>, vals: &[f32]) {
    for &v in vals {
        buf.extend_from_slice(&v.to_le_bytes());
    }
}

fn write_u32_vec(buf: &mut Vec<u8>, items: &[u32]) {
    let n = items.len().min(MAX_WORN_ITEMS);
    buf.push(n as u8);
    for &item in &items[..n] {
        buf.extend_from_slice(&item.to_le_bytes());
    }
}

struct Reader<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn new(buf: &'a [u8]) -> Self {
        Self { buf, pos: 0 }
    }

    fn remaining(&self) -> usize {
        self.buf.len().saturating_sub(self.pos)
    }

    fn take(&mut self, n: usize) -> Result<&'a [u8], DecodeError> {
        if self.pos + n > self.buf.len() {
            return Err(DecodeError::TooShort);
        }
        let slice = &self.buf[self.pos..self.pos + n];
        self.pos += n;
        Ok(slice)
    }

    fn read_u8(&mut self) -> Result<u8, DecodeError> {
        Ok(self.take(1)?[0])
    }

    fn read_u16(&mut self) -> Result<u16, DecodeError> {
        let b = self.take(2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    fn read_u32(&mut self) -> Result<u32, DecodeError> {
        let b = self.take(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    fn read_u64(&mut self) -> Result<u64, DecodeError> {
        let b = self.take(8)?;
        Ok(u64::from_le_bytes([
            b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        ]))
    }

    fn read_i64(&mut self) -> Result<i64, DecodeError> {
        Ok(self.read_u64()? as i64)
    }

    fn read_f32(&mut self) -> Result<f32, DecodeError> {
        Ok(f32::from_bits(self.read_u32()?))
    }

    fn read_f32x3(&mut self) -> Result<[f32; 3], DecodeError> {
        Ok([self.read_f32()?, self.read_f32()?, self.read_f32()?])
    }

    fn read_str(&mut self) -> Result<String, DecodeError> {
        let len = self.read_u16()? as usize;
        if len > MAX_STRING_BYTES {
            return Err(DecodeError::StringTooLong(len));
        }
        let bytes = self.take(len)?;
        std::str::from_utf8(bytes)
            .map(|s| s.to_string())
            .map_err(|_| DecodeError::InvalidUtf8)
    }

    fn read_u32_vec(&mut self) -> Result<Vec<u32>, DecodeError> {
        let count = self.read_u8()? as usize;
        if count > MAX_WORN_ITEMS {
            return Err(DecodeError::TooManyItems(count));
        }
        let mut out = Vec::with_capacity(count);
        for _ in 0..count {
            out.push(self.read_u32()?);
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hash::{model_key, CHAR_JASON, CHAR_LUCIA};

    #[test]
    fn roundtrip_v3_outfit_and_peer_save_restore() {
        let cases = vec![
            Packet::OutfitSync(OutfitSync {
                char_hash: CHAR_LUCIA,
                model_key: model_key("player_story000_00"),
                outfit_hash: 0,
                worn_items: vec![0x1A6C_4856, 0x3FC7_A60F, 0xCD71_CB0D],
            }),
            Packet::PeerSaveRestore(PeerSaveRestore {
                wallet_cash: 7500,
                bank_cash: 45_000,
                stash_cash: 2500,
                char_hash: CHAR_JASON,
                model_key: model_key("player_story000_00"),
                outfit_hash: 0,
                worn_items: vec![0x1A6C_4856, 0x3FC7_A60F],
                personal_vehicle_key: model_key("comet7"),
                personal_vehicle_name: "comet7".to_string(),
                weapon_loadout_idx: 2,
                storage_summary: "Heavy Weapons, Personal Stash".to_string(),
                has_last_pos: true,
                last_pos: [-2134.5, -5544.0, 5.3],
                last_heading: 1.25,
                weapon_hash: 0x1B06_D571,
                last_vehicle_key: model_key("comet7"),
            }),
            Packet::NameUpdate {
                player_name: "ViceBoss".to_string(),
            },
            Packet::SaveRequest {
                protocol: 3,
                game_hash: "b99f876b74d4a77f".to_string(),
                token: "coop-dev-1234".to_string(),
            },
            Packet::SaveInfo {
                accepted: true,
                snapshot_id: 0xDEAD_BEEF_0123_4567,
                total_len: 1_300_000,
                blob_hash: 42,
                reason: "ok".to_string(),
            },
            Packet::SaveChunkRequest {
                snapshot_id: 7,
                offset: 4096,
            },
            Packet::WorldState(WorldState {
                hour: 21,
                minute: 45,
                second: 12,
                weather_hash: 0x36A8_3D84,
                weather_next_hash: 0x97AA_0A79,
                weather_blend: 0.42,
                wanted_stars: 3,
                max_wanted_stars: 5,
                wanted_seq: 9,
            }),
            Packet::VehicleClaimRequest {
                client_temp_id: 0x4000_0005,
                model_key: model_key("comet7"),
                pos: [-2090.0, -5440.0, 5.2],
                rot: [0.02, -0.01, 1.57],
                heading: 1.57,
                seat_index: -1,
                is_personal: true,
            },
            Packet::VehicleClaimAck {
                client_temp_id: 0x4000_0005,
                canonical_net_id: 12,
                owner_is_joiner: true,
                lease_epoch: 1,
            },
            Packet::VehicleLeaseUpdate {
                net_id: 12,
                request_driver: false,
                seat_index: SEAT_NONE,
                owner_is_joiner: false,
                lease_epoch: 2,
            },
            Packet::VehicleRegistryBatch {
                seq: 88,
                tick_ms: 14_000,
                vehicles: vec![VehicleState {
                    seq: 88,
                    tick_ms: 14_000,
                    net_id: 12,
                    owner_is_joiner: false,
                    lease_epoch: 2,
                    model_key: model_key("police"),
                    pos: [-2100.0, -5450.0, 5.0],
                    vel: [12.0, 4.0, 0.0],
                    rot: [0.01, 0.0, 0.8],
                    ang_vel: [0.0, 0.0, 0.25],
                    heading: 0.8,
                    speed: 12.6,
                    steer: -0.15,
                    seat_index: -1,
                    occupied: true,
                    veh_flags: VEH_FLAG_ENGINE_ON | VEH_FLAG_SIREN_ON | VEH_FLAG_LIGHTS_ON,
                    health: 950,
                }],
            },
            Packet::WorldPedsBatch {
                seq: 89,
                tick_ms: 14_050,
                peds: vec![NetPedState {
                    net_id: 101,
                    model_key: model_key("s_m_y_cop_01"),
                    pos: [-2102.0, -5452.0, 5.1],
                    vel: [2.1, 1.0, 0.0],
                    heading: 0.9,
                    speed: 2.3,
                    health: 200,
                    weapon_hash: 0x1B06_D571,
                    ped_flags: PED_FLAG_COP | PED_FLAG_COMBAT | PED_FLAG_AIMING,
                    veh_net_id: 0,
                    seat_index: SEAT_NONE,
                    aim_target: [-2080.0, -5430.0, 6.0],
                }],
            },
            Packet::WorldEvent(WorldEvent::CrimeReport {
                wanted_stars: 4,
                pos: [-2095.0, -5460.0, 5.2],
            }),
            Packet::WorldEvent(WorldEvent::EntityDamage {
                is_vehicle: false,
                net_id: 101,
                new_health: 0,
                fatal: true,
            }),
        ];

        for pkt in cases {
            let bytes = pkt.encode();
            assert!(bytes.len() < 1200, "datagram {} bytes", bytes.len());
            let decoded = Packet::decode(&bytes).expect("decode failed");
            assert_eq!(pkt, decoded);
        }

        let chunk = Packet::SaveChunk {
            snapshot_id: 7,
            offset: 2048,
            data: (0..MAX_SAVE_CHUNK).map(|i| i as u8).collect(),
        };
        let bytes = chunk.encode();
        assert!(bytes.len() <= 1100, "chunk datagram {} bytes", bytes.len());
        assert_eq!(Packet::decode(&bytes).unwrap(), chunk);
    }

    #[test]
    fn peer_save_restore_tail_is_optional_both_ways() {
        let full = PeerSaveRestore {
            wallet_cash: 10,
            bank_cash: 20,
            char_hash: CHAR_LUCIA,
            personal_vehicle_name: "comet7".to_string(),
            has_last_pos: true,
            last_pos: [1.0, 2.0, 3.0],
            weapon_hash: 0xAABB_CCDD,
            last_vehicle_key: 0x1122_3344_5566_7788,
            ..Default::default()
        };
        let bytes = Packet::PeerSaveRestore(full.clone()).encode();

        // An older host sends the packet without the 12-byte tail: still decodes, tail = 0.
        let old = &bytes[..bytes.len() - 12];
        match Packet::decode(old).expect("old-format restore must decode") {
            Packet::PeerSaveRestore(r) => {
                assert_eq!(r.weapon_hash, 0);
                assert_eq!(r.last_vehicle_key, 0);
                assert_eq!(r.wallet_cash, 10);
                assert_eq!(r.last_pos, [1.0, 2.0, 3.0]);
            }
            other => panic!("wrong packet {:?}", other),
        }

        // The new format round-trips, and the original fields sit at the same offsets,
        // so an older decoder reading only those gets the same values.
        assert_eq!(Packet::decode(&bytes).unwrap(), Packet::PeerSaveRestore(full));
    }

    #[test]
    fn rejects_oversized_save_chunk() {
        let mut bytes = Packet::SaveChunk {
            snapshot_id: 1,
            offset: 0,
            data: vec![0; 4],
        }
        .encode();
        // Claim a payload far bigger than allowed.
        let len_at = 6 + 8 + 4;
        bytes[len_at..len_at + 2].copy_from_slice(&5000u16.to_le_bytes());
        assert!(Packet::decode(&bytes).is_err());
    }

    #[test]
    fn player_combat_fields_and_max_batches_stay_under_mtu() {
        let ps = PlayerState {
            seq: 42,
            tick_ms: 12345,
            pos: [-2100.0, -5450.0, 5.2],
            vel: [1.5, -0.5, 0.0],
            heading: 1.2,
            speed: 1.58,
            flags: FLAG_ON_FOOT | FLAG_AIMING | FLAG_FIRING | FLAG_CROUCHING,
            weapon_hash: 0x1B06_D571,
            model_key: model_key("player_story000_00"),
            char_hash: CHAR_JASON,
            health: 175,
            max_health: 200,
            aim_target: [-2060.0, -5410.0, 6.5],
            shot_seq: 9,
            veh_net_id: 14,
            seat_index: 0,
        };
        let bytes = Packet::PlayerState(ps.clone()).encode();
        assert!(bytes.len() < 120, "player packet {} bytes", bytes.len());
        assert_eq!(Packet::decode(&bytes).unwrap(), Packet::PlayerState(ps));

        // Legacy player packet without the 19-byte v4 combat tail still decodes cleanly.
        let legacy = &bytes[..bytes.len() - 19];
        match Packet::decode(legacy).expect("legacy player decode") {
            Packet::PlayerState(d) => {
                assert_eq!(d.aim_target, [0.0, 0.0, 0.0]);
                assert_eq!(d.shot_seq, 0);
                assert_eq!(d.veh_net_id, 0);
                assert_eq!(d.seat_index, SEAT_NONE);
            }
            other => panic!("unexpected {:?}", other),
        }

        // Max-size vehicle batch (14 vehicles) must stay under 1200-byte MTU.
        let max_vehs = Packet::VehicleRegistryBatch {
            seq: 100,
            tick_ms: 99_000,
            vehicles: (0..MAX_BATCH_VEHICLES)
                .map(|i| VehicleState {
                    net_id: (i as u32) + 2,
                    ang_vel: [0.01, -0.02, 0.5],
                    ..VehicleState::default()
                })
                .collect(),
        };
        let vb = max_vehs.encode();
        assert!(vb.len() < 1200, "max vehicle batch {} bytes", vb.len());
        assert_eq!(Packet::decode(&vb).unwrap(), max_vehs);

        // Max-size ped batch (16 combat peds ALL aiming/firing with aim_target) must stay under 1200 bytes.
        let max_peds = Packet::WorldPedsBatch {
            seq: 101,
            tick_ms: 99_050,
            peds: (0..MAX_BATCH_PEDS)
                .map(|i| NetPedState {
                    net_id: (i as u32) + 1,
                    ped_flags: PED_FLAG_COP | PED_FLAG_AIMING | PED_FLAG_FIRING,
                    aim_target: [10.0, 20.0, 3.0],
                    ..NetPedState::default()
                })
                .collect(),
        };
        let pb = max_peds.encode();
        assert!(pb.len() < 1200, "max ped batch {} bytes", pb.len());
        assert_eq!(Packet::decode(&pb).unwrap(), max_peds);
    }
}
