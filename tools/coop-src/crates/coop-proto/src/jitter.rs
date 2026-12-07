use crate::packet::{PlayerState, VehicleState, FLAG_AIMING, FLAG_FIRING};
use std::f32::consts::{PI, TAU};

const MAX_BUFFERED_SAMPLES: usize = 64;
/// How far past the newest snapshot we keep moving the remote entity in a straight line.
const MAX_EXTRAPOLATION_MS: f64 = 150.0;
/// A sender clock that moves this far from our estimate means the peer restarted.
const CLOCK_RESET_MS: f64 = 1500.0;
/// After this many "very old" packets in a row we assume the sender's seq restarted.
const STALE_RESET_COUNT: u32 = 20;
/// Positions further apart than this between two snapshots are a teleport, not movement.
const MAX_VELOCITY_JUMP_M: f32 = 30.0;
/// Gaps between snapshots longer than this don't count towards the learned send rate.
const MAX_LEARNED_INTERVAL_MS: f32 = 200.0;

/// A network snapshot that can be placed on the sender's timeline and blended.
pub trait Snapshot: Clone {
    fn seq(&self) -> u32;
    fn tick_ms(&self) -> u32;
    fn pos(&self) -> [f32; 3];
    fn blend(a: &Self, b: &Self, t: f32) -> Self;
    /// Overwrites the velocity with one measured from timestamped positions.
    fn set_vel(&mut self, vel: [f32; 3]);
    /// Moves the snapshot forward in time by `dt` seconds using `vel`.
    fn extrapolate(&mut self, vel: [f32; 3], dt: f32);
}

#[derive(Debug, Clone)]
struct Sample<T> {
    /// Sender capture time (`tick_ms`) unwrapped to 64 bits.
    sender_ms: i64,
    state: T,
}

/// Playout buffer that blends remote snapshots on the **sender's** timeline.
///
/// Each snapshot carries the time the sender's game captured it (`tick_ms`). We estimate the
/// offset between that clock and ours from the fastest packets seen, so network jitter does not
/// change the speed the remote player moves at. Playback runs a little behind real time
/// (about 1.5 send intervals plus a jitter margin) so there is nearly always a newer snapshot
/// to blend towards. Velocity is measured from the timestamped positions instead of trusting
/// the sender's smoothed estimate.
#[derive(Debug, Clone)]
pub struct PlayoutBuffer<T: Snapshot> {
    min_delay_ms: f64,
    max_delay_ms: f64,
    samples: Vec<Sample<T>>,
    latest_seq: Option<u32>,
    last_sender_ms: Option<i64>,
    last_arrival_ms: Option<u64>,
    /// Estimated `local_ms - sender_ms` for the fastest packet.
    offset_ms: Option<f64>,
    /// Smoothed time between fresh snapshots on the sender.
    interval_ms: f32,
    /// Fast-attack / slow-decay envelope of sender frame intervals so occasional frame spikes
    /// do not push playout into constant extrapolation.
    peak_interval_ms: f32,
    stale_in_row: u32,
    pub jitter_ms: f32,
    pub total_received: u64,
    pub dropped_stale: u64,
    pub interpolated: u64,
    pub extrapolated: u64,
}

pub type JitterBuffer = PlayoutBuffer<PlayerState>;
pub type VehicleJitterBuffer = PlayoutBuffer<VehicleState>;

impl<T: Snapshot> PlayoutBuffer<T> {
    pub const fn with_limits(min_delay_ms: u32, max_delay_ms: u32) -> Self {
        Self {
            min_delay_ms: min_delay_ms as f64,
            max_delay_ms: max_delay_ms as f64,
            samples: Vec::new(),
            latest_seq: None,
            last_sender_ms: None,
            last_arrival_ms: None,
            offset_ms: None,
            interval_ms: 33.0,
            peak_interval_ms: 33.0,
            stale_in_row: 0,
            jitter_ms: 0.0,
            total_received: 0,
            dropped_stale: 0,
            interpolated: 0,
            extrapolated: 0,
        }
    }

    /// Fixed minimum delay (used by the test bot).
    pub fn new(target_delay_ms: u64) -> Self {
        let min_d = target_delay_ms.clamp(20, 250) as u32;
        Self::with_limits(min_d, min_d.max(250))
    }

    /// Low-latency adaptive buffer used by the mod.
    pub const fn adaptive() -> Self {
        Self::with_limits(35, 250)
    }

    /// Playout buffer tuned for 15-20 Hz world vehicle batches (avoids constant extrapolation).
    pub const fn for_world_batch() -> Self {
        Self::with_limits(95, 280)
    }

    pub fn effective_delay_ms(&self) -> u64 {
        let eff_interval = (self.interval_ms * 1.6).max(self.peak_interval_ms * 1.15);
        let d = eff_interval as f64 + self.jitter_ms as f64 * 2.5 + 10.0;
        d.clamp(self.min_delay_ms, self.max_delay_ms).round() as u64
    }

    /// Smoothed time between fresh snapshots from the sender, in ms.
    pub fn send_interval_ms(&self) -> f32 {
        self.interval_ms
    }

    pub fn clear(&mut self) {
        self.samples.clear();
        self.latest_seq = None;
        self.last_sender_ms = None;
        self.last_arrival_ms = None;
        self.offset_ms = None;
        self.interval_ms = 33.0;
        self.peak_interval_ms = 33.0;
        self.stale_in_row = 0;
        self.jitter_ms = 0.0;
    }

    /// Read-only peek of the newest snapshot without advancing playout counters or draining samples.
    /// Used by the network/UI status thread so ONLY the game script thread drives `sample()`.
    pub fn peek_latest(&self) -> Option<T> {
        self.samples.last().map(|s| s.state.clone())
    }

    pub fn buffered_count(&self) -> usize {
        self.samples.len()
    }

    fn unwrap_tick(&self, tick: u32) -> i64 {
        match self.last_sender_ms {
            Some(last) => last + tick.wrapping_sub(last as u32) as i32 as i64,
            None => tick as i64,
        }
    }

    fn clock_jumped(&self, recv_ms: u64, tick: u32) -> bool {
        let d = recv_ms as f64 - self.unwrap_tick(tick) as f64;
        self.offset_ms
            .map(|off| (d - off).abs() > CLOCK_RESET_MS)
            .unwrap_or(false)
    }

    pub fn push(&mut self, recv_ms: u64, state: T) {
        self.total_received += 1;

        let seq = state.seq();
        let mut is_new = true;
        if let Some(latest) = self.latest_seq {
            let delta = seq.wrapping_sub(latest) as i32;
            if delta <= -48 {
                self.dropped_stale += 1;
                self.stale_in_row += 1;
                if self.stale_in_row < STALE_RESET_COUNT
                    && !self.clock_jumped(recv_ms, state.tick_ms())
                {
                    return;
                }
                // The sender restarted its counters: start over with this packet.
                self.clear();
            } else if delta <= 0 {
                is_new = false;
            }
        }
        self.stale_in_row = 0;

        let mut sender_ms = self.unwrap_tick(state.tick_ms());
        let d = recv_ms as f64 - sender_ms as f64;
        // Only fresh snapshots move the clock estimate; keep-alive resends of an old
        // snapshot (e.g. while the sender's game is paused) would drag it off.
        if is_new || self.offset_ms.is_none() {
            match self.offset_ms {
                Some(off) if (d - off).abs() > CLOCK_RESET_MS => {
                    // Sender clock jumped (peer restarted the game or mod): drop old timeline.
                    self.clear();
                    sender_ms = state.tick_ms() as i64;
                    self.offset_ms = Some(recv_ms as f64 - sender_ms as f64);
                }
                Some(off) if d < off => self.offset_ms = Some(d),
                // Let the estimate creep up very slowly so clock drift can't build up.
                Some(off) => self.offset_ms = Some(off + (d - off) * 0.002),
                None => self.offset_ms = Some(d),
            }
        }

        if is_new {
            if let (Some(prev_arr), Some(prev_sender)) = (self.last_arrival_ms, self.last_sender_ms)
            {
                let arrival_diff = recv_ms as f32 - prev_arr as f32;
                let sender_diff = (sender_ms - prev_sender) as f32;
                if sender_diff > 0.0 {
                    let jd = (arrival_diff - sender_diff).abs().min(250.0);
                    self.jitter_ms += (jd - self.jitter_ms) / 16.0;
                    // Long gaps are pauses (parked car sent ~1/s, game loading), not the
                    // real send rate; learning from them would add delay once moving again.
                    if sender_diff <= MAX_LEARNED_INTERVAL_MS {
                        self.interval_ms += (sender_diff - self.interval_ms) * 0.2;
                        if sender_diff > self.peak_interval_ms {
                            self.peak_interval_ms += (sender_diff - self.peak_interval_ms) * 0.45;
                        } else {
                            self.peak_interval_ms += (sender_diff - self.peak_interval_ms) * 0.04;
                        }
                    }
                }
            }
            self.latest_seq = Some(seq);
            self.last_arrival_ms = Some(recv_ms);
            self.last_sender_ms = Some(sender_ms);
        }

        // Same seq again (a keep-alive resend): keep the first copy, it has the real timing.
        if self.samples.iter().any(|s| s.state.seq() == seq) {
            return;
        }
        let insert_idx = self
            .samples
            .iter()
            .position(|s| s.sender_ms > sender_ms)
            .unwrap_or(self.samples.len());
        self.samples.insert(insert_idx, Sample { sender_ms, state });
        while self.samples.len() > MAX_BUFFERED_SAMPLES {
            self.samples.remove(0);
        }
    }

    /// Returns the blended remote state for local time `now_ms`.
    pub fn sample(&mut self, now_ms: u64) -> Option<T> {
        let len = self.samples.len();
        if len == 0 {
            return None;
        }
        if len == 1 {
            return Some(self.samples[0].state.clone());
        }
        let offset = self.offset_ms.unwrap_or(0.0);
        let playout_sender = now_ms as f64 - self.effective_delay_ms() as f64 - offset;

        // Forget snapshots we can never need again (keep two before the playout point).
        let keep_from = self
            .samples
            .iter()
            .rposition(|s| (s.sender_ms as f64) < playout_sender - 1000.0)
            .map(|i| i + 1)
            .unwrap_or(0)
            .min(len - 2);
        if keep_from > 0 {
            self.samples.drain(0..keep_from);
        }
        let len = self.samples.len();

        if playout_sender <= self.samples[0].sender_ms as f64 {
            return Some(self.samples[0].state.clone());
        }

        for i in 0..len - 1 {
            let a = &self.samples[i];
            let b = &self.samples[i + 1];
            let (ta, tb) = (a.sender_ms as f64, b.sender_ms as f64);
            if playout_sender >= ta && playout_sender <= tb {
                let span = tb - ta;
                let t = if span <= 0.0 {
                    1.0
                } else {
                    ((playout_sender - ta) / span) as f32
                };
                let mut out = T::blend(&a.state, &b.state, t.clamp(0.0, 1.0));
                if let Some(v) = measured_velocity(a, b) {
                    out.set_vel(v);
                }
                self.interpolated += 1;
                return Some(out);
            }
        }

        // Ran past the newest snapshot: keep moving briefly, then hold.
        let a = &self.samples[len - 2];
        let b = &self.samples[len - 1];
        let over_ms = (playout_sender - b.sender_ms as f64).min(MAX_EXTRAPOLATION_MS);
        let mut out = b.state.clone();
        if let Some(v) = measured_velocity(a, b) {
            out.set_vel(v);
            out.extrapolate(v, (over_ms / 1000.0) as f32);
        }
        self.extrapolated += 1;
        Some(out)
    }
}

fn measured_velocity<T: Snapshot>(a: &Sample<T>, b: &Sample<T>) -> Option<[f32; 3]> {
    let dt = (b.sender_ms - a.sender_ms) as f32 / 1000.0;
    if !(0.004..=0.5).contains(&dt) {
        return None;
    }
    let pa = a.state.pos();
    let pb = b.state.pos();
    let d = [pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]];
    if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt() > MAX_VELOCITY_JUMP_M {
        return None;
    }
    Some([d[0] / dt, d[1] / dt, d[2] / dt])
}

impl Snapshot for PlayerState {
    fn seq(&self) -> u32 {
        self.seq
    }
    fn tick_ms(&self) -> u32 {
        self.tick_ms
    }
    fn pos(&self) -> [f32; 3] {
        self.pos
    }
    fn blend(a: &Self, b: &Self, t: f32) -> Self {
        lerp_player_state(a, b, t)
    }
    fn set_vel(&mut self, vel: [f32; 3]) {
        self.vel = vel;
    }
    fn extrapolate(&mut self, vel: [f32; 3], dt: f32) {
        for i in 0..3 {
            self.pos[i] += vel[i] * dt;
        }
    }
}

impl Snapshot for VehicleState {
    fn seq(&self) -> u32 {
        self.seq
    }
    fn tick_ms(&self) -> u32 {
        self.tick_ms
    }
    fn pos(&self) -> [f32; 3] {
        self.pos
    }
    fn blend(a: &Self, b: &Self, t: f32) -> Self {
        lerp_vehicle_state(a, b, t)
    }
    fn set_vel(&mut self, vel: [f32; 3]) {
        // A parked, empty car must stay still even if it was nudged between snapshots.
        if self.occupied {
            self.vel = vel;
        }
    }
    fn extrapolate(&mut self, vel: [f32; 3], dt: f32) {
        if self.occupied {
            for i in 0..3 {
                self.pos[i] += vel[i] * dt;
            }
            for i in 0..3 {
                let w = if self.ang_vel[i].is_finite() {
                    self.ang_vel[i].clamp(-6.0, 6.0)
                } else {
                    0.0
                };
                if w.abs() > 1e-4 {
                    self.rot[i] = (self.rot[i] + w * dt).rem_euclid(TAU);
                }
            }
            if self.ang_vel[2].is_finite() && self.ang_vel[2].abs() > 1e-4 {
                self.heading = self.rot[2];
            }
        }
    }
}

fn lerp_f32(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

fn lerp_vec3(a: [f32; 3], b: [f32; 3], t: f32) -> [f32; 3] {
    [
        lerp_f32(a[0], b[0], t),
        lerp_f32(a[1], b[1], t),
        lerp_f32(a[2], b[2], t),
    ]
}

pub fn lerp_angle_rad(a: f32, b: f32, t: f32) -> f32 {
    let diff = (b - a + PI).rem_euclid(TAU) - PI;
    (a + diff * t).rem_euclid(TAU)
}

fn lerp_player_state(a: &PlayerState, b: &PlayerState, t: f32) -> PlayerState {
    let a_combat = (a.flags & (FLAG_AIMING | FLAG_FIRING)) != 0;
    let b_combat = (b.flags & (FLAG_AIMING | FLAG_FIRING)) != 0;
    let a_aim_valid = a.aim_target[0].abs() > 0.01 || a.aim_target[1].abs() > 0.01 || a.aim_target[2].abs() > 0.01;
    let b_aim_valid = b.aim_target[0].abs() > 0.01 || b.aim_target[1].abs() > 0.01 || b.aim_target[2].abs() > 0.01;
    let aim_target = if a_combat && b_combat && a_aim_valid && b_aim_valid {
        lerp_vec3(a.aim_target, b.aim_target, t)
    } else if b_aim_valid {
        b.aim_target
    } else {
        a.aim_target
    };
    // Preserve single-frame shots across sample transitions so rapid semi-auto taps never vanish.
    let flags = b.flags | (a.flags & FLAG_FIRING);
    let shot_seq = if b.shot_seq.wrapping_sub(a.shot_seq) < 32768 {
        b.shot_seq
    } else {
        a.shot_seq
    };
    PlayerState {
        seq: b.seq,
        tick_ms: b.tick_ms,
        pos: lerp_vec3(a.pos, b.pos, t),
        vel: lerp_vec3(a.vel, b.vel, t),
        heading: lerp_angle_rad(a.heading, b.heading, t),
        speed: lerp_f32(a.speed, b.speed, t),
        flags,
        weapon_hash: b.weapon_hash,
        model_key: b.model_key,
        char_hash: b.char_hash,
        health: b.health,
        max_health: b.max_health,
        aim_target,
        shot_seq,
        veh_net_id: b.veh_net_id,
        seat_index: b.seat_index,
    }
}

fn lerp_vehicle_state(a: &VehicleState, b: &VehicleState, t: f32) -> VehicleState {
    VehicleState {
        seq: b.seq,
        tick_ms: b.tick_ms,
        net_id: b.net_id,
        owner_is_joiner: b.owner_is_joiner,
        lease_epoch: b.lease_epoch,
        model_key: b.model_key,
        pos: lerp_vec3(a.pos, b.pos, t),
        vel: lerp_vec3(a.vel, b.vel, t),
        rot: [
            lerp_angle_rad(a.rot[0], b.rot[0], t),
            lerp_angle_rad(a.rot[1], b.rot[1], t),
            lerp_angle_rad(a.rot[2], b.rot[2], t),
        ],
        ang_vel: lerp_vec3(a.ang_vel, b.ang_vel, t),
        heading: lerp_angle_rad(a.heading, b.heading, t),
        speed: lerp_f32(a.speed, b.speed, t),
        steer: lerp_f32(a.steer, b.steer, t),
        seat_index: b.seat_index,
        occupied: b.occupied,
        veh_flags: b.veh_flags,
        health: b.health,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mk_state(seq: u32, tick_ms: u32, x: f32, heading: f32) -> PlayerState {
        PlayerState {
            seq,
            tick_ms,
            pos: [x, 0.0, 10.0],
            vel: [0.0, 0.0, 0.0],
            heading,
            ..PlayerState::default()
        }
    }

    #[test]
    fn interpolates_position_and_shortest_heading_wrap() {
        let mut jb = JitterBuffer::new(100);
        jb.push(1000, mk_state(1, 0, 0.0, 6.18)); // near 2*PI
        jb.push(1100, mk_state(2, 100, 10.0, 0.10));

        let s = jb.sample(1150).unwrap();
        assert!((s.pos[0] - 5.0).abs() < 1e-3, "x={}", s.pos[0]);
        assert!(
            s.heading < 0.3 || s.heading > 6.0,
            "got heading={}",
            s.heading
        );
    }

    #[test]
    fn reorders_out_of_order_packets_and_drops_very_stale() {
        let mut jb = JitterBuffer::new(50);
        jb.push(1000, mk_state(100, 1000, 10.0, 0.0));
        jb.push(1060, mk_state(102, 1060, 20.0, 0.0));
        jb.push(1065, mk_state(101, 1030, 15.0, 0.0));
        jb.push(1070, mk_state(40, 1040, 0.0, 0.0));

        assert_eq!(jb.dropped_stale, 1);
        assert_eq!(jb.buffered_count(), 3);
        // Samples are ordered by sender time, so the late seq 101 sits between 100 and 102.
        let s = jb.sample(1030 + jb.effective_delay_ms()).unwrap();
        assert!((s.pos[0] - 15.0).abs() < 0.05, "x={}", s.pos[0]);
    }

    #[test]
    fn adaptive_buffer_stays_low_latency_on_low_jitter() {
        let mut jb = JitterBuffer::adaptive();
        for i in 0..20u32 {
            jb.push(1000 + (i as u64) * 16, mk_state(i, i * 16, i as f32, 0.0));
        }
        assert!(
            jb.effective_delay_ms() <= 40,
            "delay={}",
            jb.effective_delay_ms()
        );
    }

    #[test]
    fn delay_covers_slow_senders() {
        // A game running at ~17 fps sends a fresh snapshot every ~59 ms.
        let mut jb = JitterBuffer::adaptive();
        for i in 0..30u32 {
            jb.push(1000 + (i as u64) * 59, mk_state(i, i * 59, i as f32, 0.0));
        }
        let d = jb.effective_delay_ms();
        assert!(d >= 85 && d <= 110, "delay={}", d);
    }

    #[test]
    fn motion_follows_sender_clock_not_arrival_jitter() {
        // Sender walks 1 m every 60 ms, but packets arrive unevenly.
        let mut jb = JitterBuffer::new(100);
        let arrivals = [1000u64, 1075, 1121, 1190, 1240, 1318, 1361];
        for (i, &arr) in arrivals.iter().enumerate() {
            jb.push(arr, mk_state(i as u32, i as u32 * 60, i as f32, 0.0));
        }
        // Offset is fixed by the fastest packet (seq 0: 1000 - 0). Sample every 20 ms; each step
        // must move exactly 1/3 m because the sender moved at a constant speed.
        let mut prev: Option<f32> = None;
        for k in 0..12u64 {
            let s = jb.sample(1200 + k * 20).unwrap();
            if let Some(p) = prev {
                assert!(
                    ((s.pos[0] - p) - 1.0 / 3.0).abs() < 1e-3,
                    "k={} step={}",
                    k,
                    s.pos[0] - p
                );
            }
            prev = Some(s.pos[0]);
        }
    }

    #[test]
    fn velocity_is_measured_from_timestamped_positions() {
        let mut jb = JitterBuffer::new(100);
        jb.push(1000, mk_state(1, 0, 0.0, 0.0));
        jb.push(1060, mk_state(2, 60, 3.0, 0.0));
        let s = jb.sample(1130).unwrap();
        assert!((s.vel[0] - 50.0).abs() < 1e-2, "vx={}", s.vel[0]);
        assert_eq!(jb.interpolated, 1);
    }

    #[test]
    fn extrapolation_is_capped() {
        let mut jb = JitterBuffer::new(100);
        jb.push(1000, mk_state(1, 0, 0.0, 0.0));
        jb.push(1100, mk_state(2, 100, 1.0, 0.0)); // 10 m/s
                                                   // Far past the newest snapshot: at most 150 ms of extra movement (1.5 m).
        let s = jb.sample(5000).unwrap();
        assert!((s.pos[0] - 2.5).abs() < 1e-3, "x={}", s.pos[0]);
        assert_eq!(jb.extrapolated, 1);
    }

    #[test]
    fn keepalive_resend_does_not_add_samples_or_jitter() {
        let mut jb = JitterBuffer::adaptive();
        jb.push(1000, mk_state(1, 0, 0.0, 0.0));
        jb.push(1050, mk_state(2, 50, 1.0, 0.0));
        jb.push(1300, mk_state(2, 50, 1.0, 0.0));
        jb.push(1550, mk_state(2, 50, 1.0, 0.0));
        assert_eq!(jb.buffered_count(), 2);
        assert!(jb.jitter_ms < 0.01, "jitter={}", jb.jitter_ms);
    }

    #[test]
    fn sender_restart_resets_timeline() {
        let mut jb = JitterBuffer::new(50);
        for i in 0..10u32 {
            jb.push(
                1000 + (i as u64) * 50,
                mk_state(1000 + i, 500_000 + i * 50, i as f32, 0.0),
            );
        }
        // Peer restarted: seq and clock start over near zero.
        jb.push(2000, mk_state(1, 10, 100.0, 0.0));
        jb.push(2050, mk_state(2, 60, 101.0, 0.0));
        assert_eq!(jb.buffered_count(), 2);
        let s = jb.sample(2050 + jb.effective_delay_ms()).unwrap();
        assert!(s.pos[0] >= 100.0, "x={}", s.pos[0]);
    }

    #[test]
    fn parked_vehicle_does_not_drift() {
        let mut vb = VehicleJitterBuffer::adaptive();
        let mk = |seq: u32, tick: u32, x: f32| VehicleState {
            seq,
            tick_ms: tick,
            pos: [x, 0.0, 0.0],
            occupied: false,
            ..VehicleState::default()
        };
        vb.push(1000, mk(1, 0, 0.0));
        vb.push(1050, mk(2, 50, 0.5));
        let s = vb.sample(9000).unwrap();
        assert!((s.pos[0] - 0.5).abs() < 1e-3);
        assert_eq!(s.vel, [0.0, 0.0, 0.0]);
    }

    #[test]
    fn parked_updates_do_not_inflate_delay_when_driving_starts() {
        let mut vb = VehicleJitterBuffer::adaptive();
        let mk = |seq: u32, tick: u32, occupied: bool| VehicleState {
            seq,
            tick_ms: tick,
            occupied,
            ..VehicleState::default()
        };
        // Parked: one update every ~1.2 s.
        for i in 0..10u32 {
            vb.push(1000 + i as u64 * 1200, mk(i * 20, i * 1200, false));
        }
        // Start driving at ~17 updates/s.
        let base_seq = 200;
        let base_t = 12_000u32;
        for i in 0..3u32 {
            vb.push(
                1000 + (base_t + i * 59) as u64,
                mk(base_seq + i, base_t + i * 59, true),
            );
        }
        assert!(vb.effective_delay_ms() <= 110, "delay={}", vb.effective_delay_ms());
    }

    #[test]
    fn player_combat_shot_and_aim_survive_blend() {
        let mut jb = JitterBuffer::new(100);
        let mut s1 = mk_state(1, 0, 0.0, 0.0);
        s1.flags = FLAG_AIMING | FLAG_FIRING;
        s1.aim_target = [10.0, 20.0, 2.0];
        s1.shot_seq = 5;
        let mut s2 = mk_state(2, 100, 1.0, 0.0);
        s2.flags = FLAG_AIMING;
        s2.aim_target = [20.0, 20.0, 4.0];
        s2.shot_seq = 5;
        jb.push(1000, s1);
        jb.push(1100, s2);
        let mid = jb.sample(1150).unwrap();
        assert_ne!(mid.flags & FLAG_FIRING, 0);
        assert_eq!(mid.shot_seq, 5);
        assert!((mid.aim_target[0] - 15.0).abs() < 1e-2);
        assert!((mid.aim_target[2] - 3.0).abs() < 1e-2);
    }

    #[test]
    fn vehicle_extrapolate_advances_rotation_with_ang_vel() {
        let mut vb = VehicleJitterBuffer::new(100);
        let v1 = VehicleState {
            seq: 1,
            tick_ms: 0,
            pos: [0.0, 0.0, 0.0],
            rot: [0.0, 0.0, 1.0],
            heading: 1.0,
            ang_vel: [0.0, 0.0, 1.0],
            occupied: true,
            ..VehicleState::default()
        };
        let v2 = VehicleState {
            seq: 2,
            tick_ms: 100,
            pos: [1.0, 0.0, 0.0],
            rot: [0.0, 0.0, 1.1],
            heading: 1.1,
            ang_vel: [0.0, 0.0, 1.0],
            occupied: true,
            ..VehicleState::default()
        };
        vb.push(1000, v1);
        vb.push(1100, v2);
        // Far past newest snapshot: capped at 150ms -> rot.z advances by ~0.15 rad.
        let s = vb.sample(5000).unwrap();
        assert!((s.rot[2] - 1.25).abs() < 1e-2, "rot_z={}", s.rot[2]);
        assert!((s.heading - 1.25).abs() < 1e-2, "heading={}", s.heading);
    }
}
