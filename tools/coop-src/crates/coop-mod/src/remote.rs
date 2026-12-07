//! Remote-player playout buffers shared by the network thread (which pushes snapshots) and
//! the game script thread (which samples them at the exact moment it moves Player 2).

use coop_proto::jitter::{JitterBuffer, VehicleJitterBuffer};
use coop_proto::packet::{PlayerState, VehicleState};
use std::sync::{Mutex, OnceLock};
use std::time::Instant;

struct Buffers {
    player: JitterBuffer,
    vehicle: VehicleJitterBuffer,
}

static BUFFERS: Mutex<Buffers> = Mutex::new(Buffers {
    player: JitterBuffer::adaptive(),
    vehicle: VehicleJitterBuffer::adaptive(),
});

static CLOCK_START: OnceLock<Instant> = OnceLock::new();

/// Monotonic milliseconds shared by both threads, so capture and playout times line up.
pub fn now_ms() -> u64 {
    CLOCK_START.get_or_init(Instant::now).elapsed().as_millis() as u64
}

/// Snapshot of buffer health for status logs.
#[derive(Debug, Clone, Copy, Default)]
pub struct BufferStats {
    pub jitter_ms: f32,
    pub delay_ms: u64,
    pub send_interval_ms: f32,
    pub interpolated: u64,
    pub extrapolated: u64,
    pub dropped_stale: u64,
}

/// Handle used by the network thread for the on-foot buffer.
pub struct RemotePlayerBuf;
/// Handle used by the network thread for the vehicle buffer.
pub struct RemoteVehicleBuf;

impl RemotePlayerBuf {
    pub fn clear(&mut self) {
        if let Ok(mut b) = BUFFERS.lock() {
            b.player.clear();
        }
    }

    pub fn push(&mut self, recv_ms: u64, state: PlayerState) {
        if let Ok(mut b) = BUFFERS.lock() {
            b.player.push(recv_ms, state);
        }
    }

    pub fn peek_latest(&self) -> Option<PlayerState> {
        BUFFERS.lock().ok().and_then(|b| b.player.peek_latest())
    }

    pub fn sample(&mut self, now_ms: u64) -> Option<PlayerState> {
        BUFFERS
            .lock()
            .ok()
            .and_then(|mut b| b.player.sample(now_ms))
    }

    pub fn stats(&self) -> BufferStats {
        BUFFERS
            .lock()
            .map(|b| BufferStats {
                jitter_ms: b.player.jitter_ms,
                delay_ms: b.player.effective_delay_ms(),
                send_interval_ms: b.player.send_interval_ms(),
                interpolated: b.player.interpolated,
                extrapolated: b.player.extrapolated,
                dropped_stale: b.player.dropped_stale,
            })
            .unwrap_or_default()
    }
}

impl RemoteVehicleBuf {
    pub fn clear(&mut self) {
        if let Ok(mut b) = BUFFERS.lock() {
            b.vehicle.clear();
        }
    }

    pub fn push(&mut self, recv_ms: u64, state: VehicleState) {
        if let Ok(mut b) = BUFFERS.lock() {
            b.vehicle.push(recv_ms, state);
        }
    }

    pub fn peek_latest(&self) -> Option<VehicleState> {
        BUFFERS.lock().ok().and_then(|b| b.vehicle.peek_latest())
    }

    pub fn sample(&mut self, now_ms: u64) -> Option<VehicleState> {
        BUFFERS
            .lock()
            .ok()
            .and_then(|mut b| b.vehicle.sample(now_ms))
    }
}

/// Called from the game script thread every frame. Never blocks the game: if the network
/// thread is holding the lock this frame, returns `None` and the caller falls back to the
/// last state the network thread published.
pub fn sample_for_game_frame() -> Option<(Option<PlayerState>, Option<VehicleState>)> {
    let now = now_ms();
    let mut b = BUFFERS.try_lock().ok()?;
    let p = b.player.sample(now);
    let v = b.vehicle.sample(now);
    Some((p, v))
}
