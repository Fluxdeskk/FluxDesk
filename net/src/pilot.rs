//! Fits the screen's congestion control into QUIC and shows the application
//! how the connection is doing while it decides what to send.
use crate::tide::{Phase, Tide};
use iroh::endpoint::{Controller, ControllerFactory, ControllerMetrics, RttEstimator};
use std::{
    any::Any,
    sync::{
        Arc,
        atomic::{AtomicBool, AtomicU64, Ordering::Relaxed},
    },
    time::{Duration, Instant},
};

/// Headers and encryption in a packet that carries stream data.
const OVERHEAD: u64 = 34;

/// Live numbers about one connection. Any thread may read them.
#[derive(Debug)]
pub struct Gauge {
    epoch: Instant,
    paths: AtomicU64,
    /// The path that carries the traffic speaks for the connection.
    owner: AtomicU64,
    owned_at: AtomicU64,
    weight: AtomicU64,
    rate: AtomicU64,
    floor: AtomicU64,
    trip: AtomicU64,
    queue: AtomicU64,
    loss: AtomicU64,
    phase: AtomicU64,
    /// Bytes taken from the application, given to QUIC and put on the wire.
    accepted: AtomicU64,
    written: AtomicU64,
    sent: AtomicU64,
    pub repaired: AtomicU64,
    /// The other side understands parity.
    pub protect: AtomicBool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct State {
    /// Bytes per second the path is believed to carry. Zero if unknown.
    pub rate: u64,
    /// Bytes accepted that have not left this computer yet.
    pub waiting: u64,
    pub repaired: u64,
    /// Round trips in microseconds: with empty queues, and lately.
    pub floor: u32,
    pub trip: u32,
    pub queue: u32,
    /// Lost packets per 100,000.
    pub loss: u32,
    pub phase: u32,
    pub reserved: u32,
}

impl Gauge {
    pub fn new() -> Arc<Self> {
        Arc::new(Self {
            epoch: Instant::now(),
            paths: AtomicU64::new(1),
            owner: AtomicU64::new(0),
            owned_at: AtomicU64::new(0),
            weight: AtomicU64::new(0),
            rate: AtomicU64::new(0),
            floor: AtomicU64::new(0),
            trip: AtomicU64::new(0),
            queue: AtomicU64::new(0),
            loss: AtomicU64::new(500),
            phase: AtomicU64::new(0),
            accepted: AtomicU64::new(0),
            written: AtomicU64::new(0),
            sent: AtomicU64::new(0),
            repaired: AtomicU64::new(0),
            protect: AtomicBool::new(false),
        })
    }
    pub fn accept(&self, bytes: usize) {
        self.accepted.fetch_add(bytes as u64, Relaxed);
    }
    pub fn write(&self, bytes: usize) {
        self.written.fetch_add(bytes as u64, Relaxed);
    }
    pub fn loss(&self) -> f64 {
        self.loss.load(Relaxed) as f64 / 100_000.0
    }
    pub fn state(&self) -> State {
        let small = |v: &AtomicU64| v.load(Relaxed).min(u64::from(u32::MAX)) as u32;
        State {
            rate: self.rate.load(Relaxed),
            waiting: self
                .accepted
                .load(Relaxed)
                .saturating_sub(self.sent.load(Relaxed)),
            repaired: self.repaired.load(Relaxed),
            floor: small(&self.floor),
            trip: small(&self.trip),
            queue: small(&self.queue),
            loss: small(&self.loss),
            phase: small(&self.phase),
            reserved: 0,
        }
    }
    fn left(&self, bytes: u64) {
        // Packets also carry acknowledgements and probes. Never count ahead.
        let sent = self.sent.load(Relaxed) + bytes;
        self.sent
            .store(sent.min(self.written.load(Relaxed)), Relaxed);
    }
    fn emptied(&self) {
        self.sent.store(self.written.load(Relaxed), Relaxed);
    }
}

#[derive(Debug)]
pub struct Pilots(pub Arc<Gauge>);
impl ControllerFactory for Pilots {
    fn build(self: Arc<Self>, now: Instant, _mtu: u16) -> Box<dyn Controller> {
        let gauge = self.0.clone();
        let at = now.saturating_duration_since(gauge.epoch).as_micros() as u64;
        Box::new(Pilot {
            id: gauge.paths.fetch_add(1, Relaxed),
            tide: Tide::new(at),
            gauge,
            recent: 0.0,
            recent_at: at,
        })
    }
}

#[derive(Clone, Debug)]
struct Pilot {
    id: u64,
    tide: Tide,
    gauge: Arc<Gauge>,
    recent: f64,
    recent_at: u64,
}
impl Pilot {
    fn time(&self, now: Instant) -> u64 {
        now.saturating_duration_since(self.gauge.epoch).as_micros() as u64
    }
    fn publish(&mut self, now: u64) {
        let g = &self.gauge;
        let mine = self.recent as u64;
        let stale = now.saturating_sub(g.owned_at.load(Relaxed)) > 500_000;
        if g.owner.load(Relaxed) != self.id && !stale && mine <= g.weight.load(Relaxed) {
            return;
        }
        g.owner.store(self.id, Relaxed);
        g.owned_at.store(now, Relaxed);
        g.weight.store(mine, Relaxed);
        g.rate.store((self.tide.rate() * 1e6) as u64, Relaxed);
        g.floor.store(self.tide.floor(), Relaxed);
        g.trip.store(self.tide.smooth(), Relaxed);
        g.queue.store(self.tide.queue(), Relaxed);
        g.loss.store((self.tide.loss() * 100_000.0) as u64, Relaxed);
        g.phase.store(
            match self.tide.phase() {
                Phase::Opening { .. } => 0,
                Phase::Steady => 1,
                Phase::Easing { .. } => 2,
                Phase::Sharing { .. } => 3,
            },
            Relaxed,
        );
    }
}
impl Controller for Pilot {
    fn on_packet_sent(&mut self, now: Instant, bytes: u16, number: u64) {
        let now = self.time(now);
        self.tide.on_sent(now, number, u32::from(bytes));
        self.gauge.left(u64::from(bytes).saturating_sub(OVERHEAD));
        let past = now.saturating_sub(self.recent_at) as f64 / 500_000.0;
        self.recent = self.recent * (-past).exp() + f64::from(bytes);
        self.recent_at = now;
    }
    fn on_ack(
        &mut self,
        now: Instant,
        sent: Instant,
        _bytes: u64,
        number: u64,
        _idle: bool,
        _rtt: &RttEstimator,
    ) {
        let (now, sent) = (self.time(now), self.time(sent));
        self.tide.on_ack(now, sent, number);
    }
    fn on_end_acks(&mut self, now: Instant, _in_flight: u64, idle: bool, _largest: Option<u64>) {
        let now = self.time(now);
        self.tide.on_end(now, idle);
        if idle {
            self.gauge.emptied();
        }
        self.publish(now);
    }
    fn on_packet_lost(&mut self, bytes: u16, number: u64, now: Instant) {
        let now = self.time(now);
        self.tide.on_lost(now, number);
        // What it carried will be sent again.
        let again = u64::from(bytes).saturating_sub(OVERHEAD);
        self.gauge.accepted.fetch_add(again, Relaxed);
        self.gauge.written.fetch_add(again, Relaxed);
    }
    // Lost packets were reported one by one. What matters here is delay.
    fn on_congestion_event(&mut self, _: Instant, _: Instant, _: bool, _: bool, _: u64, _: u64) {}
    fn on_mtu_update(&mut self, _: u16) {}
    fn on_ack_frequency_update(&mut self, _: u64, _: Duration) {}
    fn window(&self) -> u64 {
        self.tide.window()
    }
    fn metrics(&self) -> ControllerMetrics {
        let mut m = ControllerMetrics::default();
        m.congestion_window = self.tide.window();
        m.pacing_rate = Some(self.tide.pacing());
        m.bandwidth_estimate = Some((self.tide.rate() * 8e6) as u64);
        m
    }
    fn clone_box(&self) -> Box<dyn Controller> {
        Box::new(self.clone())
    }
    fn initial_window(&self) -> u64 {
        self.tide.window()
    }
    fn into_any(self: Box<Self>) -> Box<dyn Any> {
        self
    }
}
