//! Congestion control for a live screen.
//!
//! Ordinary control sends faster until packets are dropped. That fills the
//! longest queue on the path first, so every update arrives late, and then it
//! backs off just as hard for a stray loss on Wi-Fi. This controller watches
//! how fast data comes out at the far end and whether a queue is standing in
//! front of it. The delivery rate is the capacity whenever there is a queue,
//! so one measurement replaces a search. Loss alone does not slow it down.
//!
//! A queue that shrinks when we ease off was ours. One that does not belongs
//! to somebody else's download, and giving way to it forever would starve the
//! session, so the controller then holds its share instead.
use std::collections::VecDeque;

pub const MTU: f64 = 1200.0;
const OPENING_RATE: f64 = 0.5; // Bytes per microsecond, 4 Mbit/s.
const OPENING_WINDOW: f64 = 32.0 * MTU;
/// How long a limit counts as real after data queued at it.
const CONFIRMED: u64 = 10_000_000;

#[derive(Clone, Copy, Debug)]
struct Packet {
    number: u64,
    at: u64,
    size: u32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Phase {
    /// Nothing is known yet. Double until something gives.
    Opening {
        measured: bool,
    },
    Steady,
    /// Let our own queue drain. Packets from `mark` on were sent afterwards,
    /// so only they can tell whether it worked.
    Easing {
        mark: u64,
        tries: u32,
    },
    /// The queue is not ours. Trade places with loss-based flows the way they
    /// do among themselves, and look again after a while.
    Sharing {
        window: f64,
        until: u64,
    },
}

/// Packets sent back to back spread out at the narrowest link. Their spacing
/// on arrival shows its speed even when a session sends only short bursts.
/// Packets confirmed together count as one arrival, that of the newest.
#[derive(Clone, Copy, Debug, Default)]
struct Train {
    sent: (u64, u64),
    arrived: (u64, u64),
    bytes: f64,
    count: u32,
    /// A packet that was confirmed alone, and so perhaps late, because the
    /// other side waited for another. It counts once more of them follow.
    tail: Option<(u64, u64, f64)>,
    lost: u32,
}
impl Train {
    fn extend(&mut self, sent: u64, arrived: u64, bytes: f64, count: u32) {
        self.sent.1 = sent;
        self.arrived.1 = arrived;
        self.bytes += bytes;
        self.count += count;
    }
    fn newest(&self) -> u64 {
        self.tail.map_or(self.sent.1, |t| t.0)
    }
    fn times(&self) -> (f64, f64) {
        (
            (self.sent.1 - self.sent.0) as f64,
            (self.arrived.1 - self.arrived.0) as f64,
        )
    }
    /// More than stray losses. A link with hardly any buffer drops packets
    /// where another would delay them.
    fn cut(&self) -> bool {
        self.lost >= 4 && 10 * self.lost > self.count
    }
    /// Long enough to tell the speed of the link by itself.
    fn clear(&self) -> bool {
        let back = self.arrived.1 - self.arrived.0;
        (self.count >= 4 && back >= 20_000)
            || (self.count >= 8 && back >= 8_000)
            || (self.count >= 16 && back >= 2_500)
    }
}

/// Trains added up. A short one alone is hardly longer than the jitter, which
/// would then pass for the speed of the link. Over several it cancels out.
#[derive(Clone, Copy, Debug, Default)]
struct Pool {
    out: f64,
    back: f64,
    bytes: f64,
    packets: f64,
    trains: f64,
}

#[derive(Clone, Debug)]
pub struct Tide {
    rate: f64, // Bytes per microsecond.
    phase: Phase,
    flight: VecDeque<Packet>,
    next: u64,
    inflight: u64,
    delivered: u64,
    /// Lowest round trip of the current and the previous ten seconds.
    floors: [u64; 2],
    floor_since: u64,
    /// Until when less is sent, to find out how short a round trip can be.
    sounding: Option<u64>,
    smooth: f64,
    /// How long packets wait beyond what all recent ones waited.
    jitter: f64,
    /// The same without files on the way, whose own bursts look like jitter.
    calm: f64,
    /// Files are on their way.
    pub hauling: bool,
    /// Number and round trip of the newest packet in this acknowledgement.
    latest: (u64, u64),
    trips: VecDeque<(u64, u64)>,
    marks: VecDeque<(u64, u64)>,
    idle_at: u64,
    /// Full packets in this acknowledgement: when the first and the last of
    /// them were sent, their bytes and their number.
    batch: (u64, u64, f64, u32),
    train: Train,
    pool: Pool,
    /// Recent shares of packets that were lost, quick and slow.
    loss: (f64, f64),
    cut_at: u64,
    grown: (u64, f64, u32),
    /// When data last queued behind a full window.
    queued: Option<u64>,
    patience: u64,
    /// The rate before easing off, to return to if that changed nothing.
    held: f64,
    /// Jitter looks like a queue and would hold the rate down, so when there
    /// is delay we did not cause, try a little more for one round trip.
    probing: bool,
    probe_at: u64,
    wait: u64,
}

impl Tide {
    pub fn new(now: u64) -> Self {
        Self {
            rate: OPENING_RATE,
            phase: Phase::Opening { measured: false },
            flight: VecDeque::new(),
            next: 0,
            inflight: 0,
            delivered: 0,
            floors: [u64::MAX; 2],
            floor_since: now,
            sounding: None,
            smooth: 0.0,
            jitter: 0.0,
            calm: 0.0,
            hauling: false,
            latest: (0, 0),
            trips: VecDeque::new(),
            marks: VecDeque::new(),
            idle_at: now,
            batch: (0, 0, 0.0, 0),
            train: Train::default(),
            pool: Pool::default(),
            loss: (0.0, 0.0),
            cut_at: 0,
            grown: (now, 0.0, 0),
            queued: None,
            patience: 4_000_000,
            held: 0.0,
            probing: false,
            probe_at: 0,
            wait: 5,
        }
    }
    pub fn rate(&self) -> f64 {
        self.rate
    }
    pub fn phase(&self) -> Phase {
        self.phase
    }
    pub fn loss(&self) -> f64 {
        self.loss.0.max(self.loss.1)
    }
    /// The round trip with every queue empty.
    pub fn floor(&self) -> u64 {
        self.floors[0].min(self.floors[1])
    }
    pub fn smooth(&self) -> u64 {
        self.smooth as u64
    }
    /// A wait that was there for every recent packet, unlike jitter.
    pub fn queue(&self) -> u64 {
        let least = self.trips.iter().map(|t| t.1).min().unwrap_or(0);
        least.saturating_sub(self.floor())
    }
    fn floor_or(&self, unknown: u64) -> f64 {
        (if self.floor() == u64::MAX {
            unknown
        } else {
            self.floor()
        }) as f64
    }
    /// The small queue that keeps the link busy between acknowledgements.
    fn target(&self) -> f64 {
        let floor = self.floor_or(50_000);
        (floor / 8.0)
            .max(2.0 * self.jitter)
            .clamp(5_000.0, 50_000.0)
            + 0.5 * MTU / self.rate
    }
    pub fn window(&self) -> u64 {
        let floor = self.floor_or(50_000);
        let bytes = match self.phase {
            Phase::Opening { measured: false } => OPENING_WINDOW,
            Phase::Opening { .. } => (2.0 * self.rate * floor).max(OPENING_WINDOW),
            Phase::Steady if self.probing => 1.2 * self.rate * self.smooth + 1.5 * MTU,
            Phase::Steady => self.rate * (floor + self.target()) + 1.5 * MTU,
            Phase::Easing { .. } => 0.9 * self.rate * floor + MTU,
            Phase::Sharing { window, .. } => window,
        };
        let bytes = match self.sounding {
            Some(_) => bytes.min(0.75 * self.rate * floor + MTU),
            None => bytes,
        };
        bytes.max(3.0 * MTU) as u64
    }
    pub fn inflight(&self) -> u64 {
        self.inflight
    }
    /// How much may be on its way when files are what fills the connection.
    /// Enough to keep the link busy, and no queue that somebody typing would
    /// then wait in. Until the link is known, where others fill it anyway and
    /// where every packet takes another time, as on a busy Wi-Fi, files go like
    /// everything else. There it would only make them slower.
    pub fn cargo(&self) -> u64 {
        match self.phase {
            Phase::Steady => {
                let floor = self.floor_or(50_000);
                let spare =
                    (floor / 40.0).max(1_500.0) + self.calm + 8.0 * (self.calm - 2_500.0).max(0.0);
                ((self.rate * (floor + spare) + 1.5 * MTU) as u64).min(self.window())
            }
            _ => self.window(),
        }
    }
    /// Bytes per second. Bursts leave a little faster than the link is
    /// believed to be, which is how a faster one gets noticed.
    pub fn pacing(&self) -> u64 {
        let rate = match self.phase {
            Phase::Opening { .. } => 2.0 * self.rate,
            Phase::Steady => 1.25 * self.rate,
            Phase::Easing { .. } => self.rate,
            Phase::Sharing { window, .. } => 1.2 * window / self.smooth.max(1_000.0),
        };
        (rate * 1e6).max(8_000.0) as u64
    }
    pub fn on_sent(&mut self, now: u64, number: u64, size: u32) {
        if number < self.next {
            // Numbers restart with each stage of the handshake.
            self.flight.clear();
            self.inflight = 0;
            self.trips.clear();
        }
        self.flight.push_back(Packet {
            number,
            at: now,
            size,
        });
        self.next = number + 1;
        self.inflight += u64::from(size);
    }
    fn take(&mut self, number: u64) -> Option<Packet> {
        let i = self
            .flight
            .binary_search_by_key(&number, |p| p.number)
            .ok()?;
        let packet = self.flight.remove(i)?;
        self.inflight -= u64::from(packet.size);
        Some(packet)
    }
    pub fn on_ack(&mut self, now: u64, sent: u64, number: u64) {
        let Ok(i) = self.flight.binary_search_by_key(&number, |p| p.number) else {
            return;
        };
        if self.flight[i].at != sent {
            return;
        }
        let Some(packet) = self.take(number) else {
            return;
        };
        self.delivered += u64::from(packet.size);
        if number >= self.latest.0 {
            self.latest = (number, now.saturating_sub(packet.at).max(1));
        }
        self.count_loss(0.0);
        if let Phase::Sharing { window, .. } = &mut self.phase {
            *window += MTU * f64::from(packet.size) / *window;
        }
        // Small packets say nothing about speed.
        if packet.size < 600 {
            return;
        }
        let b = &mut self.batch;
        if b.3 == 0 {
            b.0 = packet.at;
        }
        *b = (b.0, packet.at, b.2 + f64::from(packet.size), b.3 + 1);
    }
    pub fn on_lost(&mut self, now: u64, number: u64) {
        let Some(packet) = self.take(number) else {
            return;
        };
        self.count_loss(1.0);
        if packet.at >= self.train.sent.0 {
            self.train.lost += 1;
        }
        if let Phase::Sharing { window, .. } = &mut self.phase {
            if now.saturating_sub(self.cut_at) > self.smooth as u64 {
                *window = (0.7 * *window).max(3.0 * MTU);
                self.cut_at = now;
            }
        }
    }
    fn count_loss(&mut self, lost: f64) {
        self.loss.0 += (lost - self.loss.0) / 64.0;
        self.loss.1 += (lost - self.loss.1) / 1024.0;
    }
    /// Adds this acknowledgement to the train it belongs to. The speed that is
    /// known by now: the link has at least the first, and if it was what
    /// spread the packets out, about the second.
    fn arrival(&mut self, now: u64) -> Option<(f64, Option<f64>)> {
        let (first, last, bytes, count) = std::mem::take(&mut self.batch);
        if count == 0 {
            return None;
        }
        let pause = 4_000 + (3.0 * MTU / self.rate) as u64;
        let t = &mut self.train;
        if t.count == 0 || first.saturating_sub(t.newest()) > pause || last < t.newest() {
            let done = std::mem::replace(
                t,
                Train {
                    sent: (last, last),
                    arrived: (now, now),
                    count,
                    ..Train::default()
                },
            );
            return self.gather(done);
        }
        if let Some((sent, arrived, bytes)) = t.tail.take() {
            t.extend(sent, arrived, bytes, 1);
        }
        if count == 1 {
            t.tail = Some((last, now, bytes));
        } else {
            t.extend(last, now, bytes, count);
        }
        if !t.clear() {
            return None;
        }
        let ((out, back), bytes) = (t.times(), t.bytes);
        let cut = t.cut();
        Some(self.weigh(out, back, bytes, 1.0, cut))
    }
    /// Adds a finished train to the others.
    fn gather(&mut self, t: Train) -> Option<(f64, Option<f64>)> {
        let (out, back) = t.times();
        // One that left slower than the link is believed to be says nothing.
        if t.bytes == 0.0 || t.bytes < 0.9 * self.rate * out {
            return None;
        }
        let p = &mut self.pool;
        p.out += out;
        p.back += back;
        p.bytes += t.bytes;
        p.packets += f64::from(t.count);
        p.trains += 1.0;
        if p.packets < 24.0 || p.back < 5_000.0 {
            return None;
        }
        let p = *p;
        let found = self.weigh(p.out, p.back, p.bytes, p.trains, false);
        if found.0 > self.rate || found.1.is_some() {
            self.pool = Pool::default();
        } else if p.packets > 400.0 {
            let p = &mut self.pool;
            for sum in [
                &mut p.out,
                &mut p.back,
                &mut p.bytes,
                &mut p.packets,
                &mut p.trains,
            ] {
                *sum /= 2.0;
            }
        }
        Some(found)
    }
    fn weigh(&self, out: f64, back: f64, bytes: f64, trains: f64, cut: bool) -> (f64, Option<f64>) {
        let offered = bytes / out.max(1.0);
        let speed = bytes / back.max(1.0);
        // Jitter lengthens every train a little, as the order stays the same.
        // Allowing for more of it would notice a slower link too late.
        let mut slack = trains * (1_000.0 + self.jitter);
        if matches!(self.phase, Phase::Opening { .. }) {
            // How much there is takes a while to learn.
            slack += 5_000.0 + self.floor_or(0) / 4.0;
        }
        let limited = speed < 0.85 * offered && (cut || back > out + slack);
        let least = bytes / (back + self.jitter * trains.sqrt()).max(1.0);
        (least.min(offered), limited.then_some(speed))
    }
    /// All packets in one acknowledgement have been counted. `idle` means the
    /// application had nothing more to send.
    pub fn on_end(&mut self, now: u64, idle: bool) {
        let (number, trip) = std::mem::take(&mut self.latest);
        if trip == 0 {
            return;
        }
        if now.saturating_sub(self.floor_since) > 10_000_000 && !self.sound(now) {
            self.floors = [u64::MAX, self.floors[0]];
            self.floor_since = now;
        }
        self.floors[0] = self.floors[0].min(trip);
        self.smooth = if self.smooth == 0.0 {
            trip as f64
        } else {
            self.smooth + (trip as f64 - self.smooth) / 8.0
        };
        // Once packets sent after easing off return, older ones stop counting.
        if let Phase::Easing { mark, .. } = self.phase {
            if number >= mark && self.trips.back().is_some_and(|t| t.0 < mark) {
                self.trips.clear();
            }
        }
        self.trips.push_back((number, trip));
        let keep = (0.6 * self.smooth).clamp(15_000.0, 100_000.0) * self.rate / MTU;
        while self.trips.len() > (keep as usize).clamp(4, 400) {
            self.trips.pop_front();
        }
        let above = (self.smooth - self.floor() as f64 - self.queue() as f64).max(0.0);
        self.jitter += (above - self.jitter) / 32.0;
        // While files go, only a lasting change counts.
        if !self.hauling {
            self.calm += (above - self.calm) / 32.0;
        } else if self.phase == Phase::Steady {
            self.calm += (above - self.calm) / 4096.0;
        }
        // Delivery over about one round trip.
        self.marks.push_back((now, self.delivered));
        let span = (self.smooth as u64).clamp(40_000, 400_000);
        while self.marks.len() > 2 && now - self.marks[1].0 >= span {
            self.marks.pop_front();
        }
        if idle {
            self.idle_at = now;
        }
        let (since, before) = self.marks[0];
        let elapsed = now - since;
        let full = elapsed >= span && now - self.idle_at >= elapsed;
        let goodput = if elapsed > 0 {
            (self.delivered - before) as f64 / elapsed as f64
        } else {
            0.0
        };
        self.steer(now, number, goodput, full);
        self.rate = self.rate.clamp(0.004, 1_250.0);
    }
    /// While something is sent without a pause, our own small queue is part of
    /// every round trip. Once the last one without it is forgotten, it would
    /// pass for the path, and another queue would come on top of it: half a
    /// second after some minutes. So before the floor may rise, let the queue
    /// run empty for two round trips and look again. True while that goes on.
    fn sound(&mut self, now: u64) -> bool {
        match self.sounding {
            Some(until) if now < until => true,
            Some(_) => {
                self.sounding = None;
                false
            }
            None => {
                let before = self.floors[1];
                let rises = before != u64::MAX && self.floors[0] > before + (before / 64).max(300);
                match self.phase {
                    Phase::Steady if rises => {
                        self.sounding = Some(now + (2.0 * self.smooth) as u64);
                        true
                    }
                    // The queue is running empty already.
                    Phase::Easing { .. } => rises,
                    _ => false,
                }
            }
        }
    }
    fn steer(&mut self, now: u64, number: u64, goodput: f64, full: bool) {
        let queue = self.queue();
        let target = self.target();
        let high = (2.0 * target + 4_000.0) as u64;
        let trip = self.smooth as u64;
        let arrival = self.arrival(now);
        if self.phase == Phase::Steady && full && now >= self.probe_at {
            let unexplained = self.smooth - self.floor() as f64 > 1.5 * target + 1_000.0;
            self.probing = !self.probing && unexplained;
            self.probe_at = now
                + if self.probing {
                    2 * trip
                } else {
                    self.wait * trip
                };
            if self.probing {
                self.wait = (self.wait + 2).min(16);
            }
        }
        match self.phase {
            Phase::Opening { measured } => {
                if !measured {
                    // The handshake already timed the path. The opening window
                    // may fill one round trip, so nearby computers start fast.
                    self.rate = self.rate.max(OPENING_WINDOW / self.floor().max(200) as f64);
                }
                if let Some((least, limit)) = arrival {
                    if let Some(speed) = limit {
                        self.settle(now, speed);
                        return;
                    }
                    self.rate = self.rate.max(least);
                    self.phase = Phase::Opening { measured: true };
                }
                if full {
                    self.rate = self.rate.max(goodput);
                    // Three round trips without real growth is the limit.
                    if now - self.grown.0 >= trip {
                        let stalled = goodput < 1.25 * self.grown.1;
                        self.grown = (
                            now,
                            goodput.max(self.grown.1),
                            if stalled { self.grown.2 + 1 } else { 0 },
                        );
                        if self.grown.2 >= 3 {
                            self.settle(now, goodput);
                        }
                    }
                }
                if queue > high && self.trips.len() > 3 {
                    if full {
                        self.queued = Some(now);
                    }
                    self.ease(0, if full { goodput } else { self.rate });
                }
            }
            Phase::Steady => {
                if now - self.grown.0 > 8 * trip {
                    self.grown = (now, self.rate, 0);
                } else if self.rate > 1.25 * self.grown.1 {
                    // A limit that gives way was none. Look for the real one.
                    // But where data has queued, the link itself became
                    // faster, and may be slower again in a moment.
                    if self.queued.is_none_or(|at| now - at > CONFIRMED) {
                        self.grown = (now, goodput, 0);
                        self.phase = Phase::Opening { measured: true };
                        return;
                    }
                    self.grown = (now, self.rate, 0);
                }
                if queue > high && self.trips.len() > 3 {
                    let capacity = if full {
                        self.queued = Some(now);
                        goodput
                    } else {
                        arrival.map_or(self.rate, |a| a.1.unwrap_or(a.0))
                    };
                    self.ease(0, capacity.min(self.rate));
                } else if full && goodput > self.rate {
                    if self.probing && goodput > 1.04 * self.rate {
                        self.wait = 1;
                    }
                    self.rate = goodput;
                } else if full
                    && self.loss.0 > 0.15
                    && self.loss.0 > 2.0 * self.loss.1
                    && now - self.cut_at > 2 * trip
                {
                    // Drops without any delay: a hard limit with no buffer.
                    self.rate = self.rate.min(goodput);
                    self.cut_at = now;
                } else if !full {
                    if let Some((least, limit)) = arrival {
                        if least > self.rate {
                            self.rate = least;
                        } else if let Some(speed) = limit.filter(|s| *s < 0.9 * self.rate) {
                            self.rate += (speed - self.rate) / 8.0;
                        }
                    }
                }
            }
            Phase::Easing { mark, tries } => {
                self.probing = false;
                if full && queue > high {
                    self.rate = self.rate.min(goodput);
                }
                if number < mark {
                    return;
                }
                // The wait that our own packets in flight would cause.
                let ours = (self.inflight as f64 / self.rate - self.floor() as f64).max(0.0);
                if (queue as f64) < target + ours {
                    self.settle(now, self.rate);
                } else if self.trips.len() > 3 {
                    if tries >= 2 {
                        self.phase = Phase::Sharing {
                            window: (0.9 * self.held * self.smooth).max(4.0 * MTU),
                            until: now + self.patience,
                        };
                        self.patience = (2 * self.patience).min(16_000_000);
                    } else {
                        self.ease(tries + 1, 0.95 * self.rate);
                    }
                }
            }
            Phase::Sharing { window, until } => {
                self.rate = if full { goodput } else { window / self.smooth };
                if (queue as f64) < target {
                    self.patience = 4_000_000;
                    self.settle(now, self.rate);
                } else if now > until {
                    self.rate = window / self.smooth;
                    self.ease(0, 0.9 * self.rate);
                }
            }
        }
    }
    fn settle(&mut self, now: u64, rate: f64) {
        self.rate = rate;
        self.grown = (now, rate, 0);
        self.phase = Phase::Steady;
    }
    fn ease(&mut self, tries: u32, rate: f64) {
        if tries == 0 {
            self.held = self.rate;
        }
        self.rate = rate.max(0.004);
        self.phase = Phase::Easing {
            mark: self.next,
            tries,
        };
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{cmp::Reverse, collections::BinaryHeap};

    /// What a saturated loss-based sender does, for comparison and company.
    #[derive(Clone)]
    struct Reno {
        window: f64,
        threshold: f64,
        inflight: u64,
        halved: u64,
    }
    #[derive(Clone)]
    enum Flow {
        Tide(Box<Tide>),
        Reno(Reno),
    }
    #[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
    enum Event {
        Send(usize),
        Ack(usize, u64, u64),
        /// Nothing followed a packet, so it is confirmed alone.
        Alone(usize, u64),
        Lose(usize, u64),
    }
    struct Link {
        capacity: fn(u64) -> f64, // Mbit/s at a time in microseconds.
        trip: u64,
        buffer_ms: f64,
        loss: f64,
        jitter: u64,
        seed: u64,
    }
    impl Default for Link {
        fn default() -> Self {
            Self {
                capacity: |_| 10.0,
                trip: 60_000,
                buffer_ms: 200.0,
                loss: 0.0,
                jitter: 0,
                seed: 88172645463325252,
            }
        }
    }
    struct Outcome {
        used: Vec<f64>, // Share of the link each flow got.
        median: f64,    // Queueing delay of the first flow in ms.
        p95: f64,
        rate: f64,
        /// When how many bytes of the first flow had left and would arrive.
        sent: Vec<(u64, u64)>,
    }
    /// `offer` says whether flow zero has data at a time, given how much it
    /// has sent. Others always do.
    fn run(
        link: &Link,
        mut flows: Vec<Flow>,
        from: u64,
        until: u64,
        offer: impl Fn(u64, u64) -> bool,
    ) -> Outcome {
        let mut events = BinaryHeap::new();
        for i in 0..flows.len() {
            events.push(Reverse((1u64, Event::Send(i))));
        }
        let (mut free, mut random) = (0f64, link.seed);
        let mut next = vec![0u64; flows.len()];
        let mut tokens = vec![(0f64, 0u64); flows.len()];
        let mut got = vec![0f64; flows.len()];
        let mut waits = Vec::new();
        let mut arrive = vec![0u64; flows.len()];
        let mut held: Vec<Option<(u64, u64)>> = vec![None; flows.len()];
        let (mut sent, mut through) = (Vec::new(), 0u64);
        let mut total = 0f64;
        let mut traced = 0;
        while let Some(Reverse((now, event))) = events.pop() {
            if now > until {
                break;
            }
            let size = 1200u32;
            match event {
                Event::Send(i) => {
                    let mut again = 500;
                    loop {
                        let has_data = i > 0 || offer(now, through);
                        let (room, pace) = match &flows[i] {
                            Flow::Tide(t) => {
                                (t.inflight + 1200 <= t.window(), t.pacing() as f64 / 1e6)
                            }
                            Flow::Reno(r) => (r.inflight + 1200 <= r.window as u64, 1e9),
                        };
                        let (credit, at) = &mut tokens[i];
                        *credit = (*credit + (now - *at) as f64 * pace)
                            .min((pace * 1000.0).max(2.0 * MTU));
                        *at = now;
                        if !has_data || !room {
                            break;
                        }
                        if *credit < MTU {
                            again = (((MTU - *credit) / pace) as u64).clamp(20, 5000);
                            break;
                        }
                        *credit -= MTU;
                        let number = next[i];
                        next[i] += 1;
                        match &mut flows[i] {
                            Flow::Tide(t) => t.on_sent(now, number, size),
                            Flow::Reno(r) => r.inflight += 1200,
                        }
                        // The shared bottleneck.
                        let speed = (link.capacity)(now) / 8.0;
                        let wait = (free - now as f64).max(0.0);
                        random ^= random << 13;
                        random ^= random >> 7;
                        random ^= random << 17;
                        let dice = (random >> 11) as f64 / (1u64 << 53) as f64;
                        if i == 0 && now > from {
                            waits.push(wait / 1000.0);
                        }
                        if wait > link.buffer_ms * 1000.0 || dice < link.loss {
                            // Noticed about when later packets are confirmed.
                            let notice = now + wait as u64 + link.trip + (3.0 * MTU / speed) as u64;
                            events.push(Reverse((notice, Event::Lose(i, number))));
                            continue;
                        }
                        free = free.max(now as f64) + (f64::from(size) + 28.0) / speed;
                        let extra = if link.jitter > 0 {
                            random % link.jitter
                        } else {
                            0
                        };
                        arrive[i] = (free as u64 + link.trip + extra).max(arrive[i]);
                        if i == 0 {
                            through += u64::from(size);
                            sent.push((through, arrive[i] - link.trip));
                        }
                        events.push(Reverse((arrive[i], Event::Ack(i, number, now))));
                    }
                    events.push(Reverse((now + again, Event::Send(i))));
                }
                Event::Ack(..) | Event::Alone(..) => {
                    let (i, number, sent) = match event {
                        Event::Ack(i, number, sent) => (i, number, Some(sent)),
                        Event::Alone(i, number) => (i, number, None),
                        _ => unreachable!(),
                    };
                    if sent.is_some() && now > from {
                        got[i] += f64::from(size);
                    }
                    match &mut flows[i] {
                        Flow::Tide(t) => {
                            // Every second packet is confirmed, or one alone
                            // after 2 ms.
                            match (held[i], sent) {
                                (None, Some(sent)) => {
                                    held[i] = Some((number, sent));
                                    events.push(Reverse((now + 2_000, Event::Alone(i, number))));
                                    continue;
                                }
                                (Some(first), Some(sent)) => {
                                    t.on_ack(now, first.1, first.0);
                                    t.on_ack(now, sent, number);
                                }
                                (Some(first), None) if first.0 == number => {
                                    t.on_ack(now, first.1, first.0)
                                }
                                _ => continue,
                            }
                            held[i] = None;
                            t.on_end(now, i == 0 && !offer(now, through));
                            if std::env::var_os("TIDE").is_some()
                                && i == 0
                                && now / 200_000 != traced
                            {
                                traced = now / 200_000;
                                println!(
                                    "{:6.2}s {:?} rate {:.2} Mbit/s queue {} ms floor {} smooth {} window {} inflight {} loss {:.3} jitter {:.1} target {:.1}",
                                    now as f64 / 1e6,
                                    t.phase(),
                                    t.rate() * 8.0,
                                    t.queue() / 1000,
                                    t.floor() / 1000,
                                    t.smooth() / 1000,
                                    t.window() / 1200,
                                    t.inflight / 1200,
                                    t.loss(),
                                    t.jitter / 1000.0,
                                    t.target() / 1000.0
                                );
                            }
                        }
                        Flow::Reno(r) => {
                            r.inflight -= 1200;
                            r.window += if r.window < r.threshold {
                                MTU
                            } else {
                                MTU * MTU / r.window
                            };
                        }
                    }
                }
                Event::Lose(i, number) => match &mut flows[i] {
                    Flow::Tide(t) => t.on_lost(now, number),
                    Flow::Reno(r) => {
                        r.inflight -= 1200;
                        if now > r.halved + link.trip {
                            r.halved = now;
                            r.window = (r.window / 2.0).max(2.0 * MTU);
                            r.threshold = r.window;
                        }
                    }
                },
            }
        }
        let mut t = from;
        while t < until {
            total += (link.capacity)(t) / 8.0 * 1000.0;
            t += 1000;
        }
        waits.sort_by(f64::total_cmp);
        let at = |q: f64| {
            waits
                .get((waits.len() as f64 * q) as usize)
                .copied()
                .unwrap_or(0.0)
        };
        Outcome {
            used: got.iter().map(|g| g / total).collect(),
            median: at(0.5),
            p95: at(0.95),
            rate: match &flows[0] {
                Flow::Tide(t) => t.rate() * 8.0,
                Flow::Reno(_) => 0.0,
            },
            sent,
        }
    }
    fn tide() -> Flow {
        Flow::Tide(Box::new(Tide::new(0)))
    }
    fn reno() -> Flow {
        Flow::Reno(Reno {
            window: 12_000.0,
            threshold: 1e9,
            inflight: 0,
            halved: 0,
        })
    }
    const SECOND: u64 = 1_000_000;

    #[test]
    fn uses_the_link_without_filling_its_queue() {
        for (capacity, trip) in [
            ((|_| 0.5) as fn(u64) -> f64, 120_000),
            (|_| 1.0, 150_000),
            (|_| 2.0, 100_000),
            (|_| 5.0, 20_000),
            (|_| 20.0, 60_000),
            (|_| 100.0, 10_000),
            (|_| 100.0, 80_000),
        ] {
            let link = Link {
                capacity,
                trip,
                buffer_ms: 800.0,
                ..Default::default()
            };
            let ours = run(&link, vec![tide()], 3 * SECOND, 20 * SECOND, |_, _| true);
            let usual = run(&link, vec![reno()], 3 * SECOND, 20 * SECOND, |_, _| true);
            println!(
                "{:6.1} Mbit/s, {:3} ms: used {:.0}% with {:.1} ms queued (p95 {:.1}). Loss-based: {:.0}% with {:.0} ms (p95 {:.0})",
                capacity(0),
                trip / 1000,
                ours.used[0] * 100.0,
                ours.median,
                ours.p95,
                usual.used[0] * 100.0,
                usual.median,
                usual.p95
            );
            assert!(ours.used[0] > 0.85, "idle link");
            // Four packets, as one may still wait to be confirmed.
            assert!(ours.p95 < 45.0 + 4.0 * 9.6 / capacity(0), "standing queue");
        }
    }
    /// Sending without a pause, its own queue must not pass for the path. The
    /// delay used to double about every two minutes.
    #[test]
    fn a_long_transfer_keeps_its_queue_short() {
        for (capacity, trip, most) in [
            ((|_| 20.0) as fn(u64) -> f64, 35_000, 12.0),
            (|_| 10.0, 150_000, 30.0),
        ] {
            let link = Link {
                capacity,
                trip,
                buffer_ms: 800.0,
                ..Default::default()
            };
            let ours = run(&link, vec![tide()], 120 * SECOND, 140 * SECOND, |_, _| true);
            println!(
                "after two minutes at {} Mbit/s: used {:.0}% with p95 {:.1} ms queued",
                capacity(0),
                ours.used[0] * 100.0,
                ours.p95
            );
            assert!(ours.used[0] > 0.9 && ours.p95 < most);
        }
    }
    /// A path that really got longer is taken for what it is.
    #[test]
    fn a_longer_path_is_noticed_while_sending() {
        let mut t = Tide::new(0);
        let (mut now, mut number) = (0, 0);
        for trip in [30_000u64, 60_000] {
            for _ in 0..(30 * SECOND / trip) {
                let sent = now;
                for _ in 0..8 {
                    t.on_sent(sent, number, 1200);
                    number += 1;
                }
                now += trip;
                for n in number - 8..number {
                    t.on_ack(now, sent, n);
                }
                t.on_end(now, false);
            }
            assert_eq!(t.floor(), trip);
        }
    }
    #[test]
    fn stray_loss_does_not_slow_it_down() {
        for loss in [0.01, 0.03, 0.06] {
            let link = Link {
                loss,
                trip: 100_000,
                ..Default::default()
            };
            let ours = run(&link, vec![tide()], 3 * SECOND, 20 * SECOND, |_, _| true);
            let usual = run(&link, vec![reno()], 3 * SECOND, 20 * SECOND, |_, _| true);
            println!(
                "{:.0}% loss on 10 Mbit/s, 100 ms: used {:.0}% with p95 {:.1} ms queued. Loss-based: {:.0}%",
                loss * 100.0,
                ours.used[0] * 100.0,
                ours.p95,
                usual.used[0] * 100.0
            );
            assert!(ours.used[0] > 0.8);
        }
    }
    #[test]
    fn follows_a_changing_link() {
        let link = Link {
            capacity: |t| {
                if (8 * SECOND..14 * SECOND).contains(&t) {
                    2.0
                } else {
                    12.0
                }
            },
            trip: 80_000,
            buffer_ms: 2000.0,
            ..Default::default()
        };
        let low = run(&link, vec![tide()], 9 * SECOND, 14 * SECOND, |_, _| true);
        let back = run(&link, vec![tide()], 17 * SECOND, 24 * SECOND, |_, _| true);
        println!(
            "12 to 2 Mbit/s: used {:.0}%, p95 {:.0} ms. Back at 12: used {:.0}%",
            low.used[0] * 100.0,
            low.p95,
            back.used[0] * 100.0
        );
        assert!(low.used[0] > 0.75 && low.p95 < 120.0 && back.used[0] > 0.8);
    }
    #[test]
    fn a_link_that_keeps_changing_stays_quick() {
        // Another speed from 15 to 60 Mbit/s four times a second, as on busy
        // Wi-Fi. Starting over whenever it rises fills the queue as it falls.
        let link = Link {
            capacity: |t| {
                let dice = (t / 250_000).wrapping_mul(0x9e3779b97f4a7c15) >> 32;
                15.0 * 4f64.powf(dice as f64 / 4_294_967_296.0)
            },
            trip: 30_000,
            jitter: 8_000,
            buffer_ms: 100.0,
            ..Default::default()
        };
        let ours = run(&link, vec![tide()], 2 * SECOND, 32 * SECOND, |_, _| true);
        println!(
            "15 to 60 Mbit/s: used {:.0}% with {:.1} ms queued (p95 {:.1})",
            ours.used[0] * 100.0,
            ours.median,
            ours.p95
        );
        assert!(ours.used[0] > 0.7 && ours.median < 18.0);
    }
    #[test]
    fn jitter_is_not_mistaken_for_a_queue() {
        // The last is as much as three quarters of the round trip.
        for (jitter, least) in [(5_000, 0.9), (15_000, 0.85), (30_000, 0.5)] {
            let link = Link {
                jitter,
                trip: 40_000,
                capacity: |_| 20.0,
                ..Default::default()
            };
            let ours = run(&link, vec![tide()], 4 * SECOND, 20 * SECOND, |_, _| true);
            println!(
                "{} ms of jitter: used {:.0}%, p95 {:.1} ms queued",
                jitter / 1000,
                ours.used[0] * 100.0,
                ours.p95
            );
            assert!(ours.used[0] > least);
        }
    }
    #[test]
    fn shallow_buffers_are_respected() {
        let link = Link {
            buffer_ms: 8.0,
            trip: 50_000,
            ..Default::default()
        };
        let ours = run(&link, vec![tide()], 3 * SECOND, 20 * SECOND, |_, _| true);
        println!("8 ms of buffer: used {:.0}%", ours.used[0] * 100.0);
        assert!(ours.used[0] > 0.75);
    }
    #[test]
    fn shares_with_a_download() {
        let link = Link {
            capacity: |_| 20.0,
            trip: 40_000,
            buffer_ms: 150.0,
            ..Default::default()
        };
        let both = run(
            &link,
            vec![tide(), reno()],
            5 * SECOND,
            40 * SECOND,
            |_, _| true,
        );
        println!(
            "Beside a download: {:.0}% and {:.0}%",
            both.used[0] * 100.0,
            both.used[1] * 100.0
        );
        assert!(both.used[0] > 0.2 && both.used[1] > 0.2);
    }
    #[test]
    fn short_bursts_still_teach_the_speed() {
        // A 30 ms burst every 250 ms, then a large picture at ten seconds.
        let bursts = |t: u64, _: u64| t % 250_000 < 30_000 || t > 10 * SECOND;
        for capacity in [(|_| 3.0) as fn(u64) -> f64, |_| 30.0] {
            let link = Link {
                capacity,
                trip: 60_000,
                buffer_ms: 500.0,
                ..Default::default()
            };
            let before = run(&link, vec![tide()], 2 * SECOND, 10 * SECOND, bursts);
            let first = run(
                &link,
                vec![tide()],
                10 * SECOND + 60_000,
                10 * SECOND + 600_000,
                bursts,
            );
            println!(
                "Bursts on {} Mbit/s: believed {:.1}, then used {:.0}% in the first half second, p95 {:.1} ms",
                capacity(0),
                before.rate,
                first.used[0] * 100.0,
                first.p95
            );
            assert!(before.rate > 0.6 * capacity(0) && before.rate < 1.5 * capacity(0));
            assert!(first.used[0] > 0.6 && first.p95 < 80.0);
        }
    }
    /// Pictures of a session: a large first one, then one every 16 ms. How
    /// late each is complete, in ms, and the speed believed in at the end, over
    /// many starts on the same link.
    fn lateness(link: &Link, picture: fn(u64) -> u64) -> (Vec<f64>, Vec<f64>) {
        const FRAME: u64 = 16_000;
        let ends: Vec<u64> = (0..190)
            .scan(0, |sum, k| {
                *sum += if k == 0 { 80_000 } else { picture(k) };
                Some(*sum)
            })
            .collect();
        let (mut late, mut rates) = (Vec::new(), Vec::new());
        for start in 1..=200u64 {
            let link = Link {
                seed: start.wrapping_mul(0x9e3779b97f4a7c15) | 1,
                ..*link
            };
            let offer = |now: u64, sent: u64| sent < ends[(now / FRAME) as usize];
            let r = run(&link, vec![tide()], 0, 3 * SECOND, offer);
            let mut arrivals = r.sent.iter().peekable();
            for (k, end) in ends.iter().enumerate().take(180).skip(1) {
                while arrivals.next_if(|a| a.0 < *end).is_some() {}
                let done = arrivals.peek().map_or(3 * SECOND, |a| a.1);
                late.push(done.saturating_sub(k as u64 * FRAME) as f64 / 1000.0);
            }
            rates.push(r.rate);
        }
        late.sort_by(f64::total_cmp);
        rates.sort_by(f64::total_cmp);
        (late, rates)
    }
    #[test]
    fn pictures_are_on_time_from_the_start() {
        let at = |v: &[f64], share: f64| v[((v.len() - 1) as f64 * share) as usize];
        let link = |mbit: fn(u64) -> f64, trip, jitter, loss| Link {
            capacity: mbit,
            trip,
            buffer_ms: 100.0,
            loss,
            jitter,
            ..Default::default()
        };
        for (name, link, picture, usual, rare) in [
            (
                "scrolling, steady link",
                link(|_| 50.0, 30_000, 0, 0.003),
                (|_| 6_000) as fn(u64) -> u64,
                3.0,
                35.0,
            ),
            (
                "scrolling, some jitter",
                link(|_| 50.0, 30_000, 3_000, 0.003),
                |_| 6_000,
                4.6,
                38.0,
            ),
            (
                "scrolling, poor Wi-Fi",
                link(|_| 50.0, 30_000, 8_000, 0.01),
                |_| 6_000,
                10.5,
                50.0,
            ),
            (
                "busy screen, some jitter",
                link(|_| 50.0, 30_000, 3_000, 0.003),
                |_| 22_000,
                9.0,
                54.0,
            ),
            (
                "busy screen, poor Wi-Fi",
                link(|_| 50.0, 30_000, 8_000, 0.01),
                |_| 22_000,
                30.0,
                80.0,
            ),
            (
                "busy screen, bad Wi-Fi",
                link(|_| 50.0, 30_000, 15_000, 0.01),
                |_| 22_000,
                50.0,
                120.0,
            ),
            (
                "switching windows, some jitter",
                link(|_| 50.0, 30_000, 3_000, 0.003),
                |k| if k % 62 == 0 { 90_000 } else { 1_200 },
                5.0,
                37.0,
            ),
            (
                "busy screen, nearby",
                link(|_| 500.0, 4_000, 1_000, 0.0),
                |_| 22_000,
                2.4,
                2.8,
            ),
        ] {
            let (late, rates) = lateness(&link, picture);
            println!(
                "{name}: {:.1} ms late, p95 {:.1}, p99 {:.1}, worst {:.0}. Believed {:.0} to {:.0} of {} Mbit/s",
                at(&late, 0.5),
                at(&late, 0.95),
                at(&late, 0.99),
                at(&late, 1.0),
                at(&rates, 0.05),
                at(&rates, 0.95),
                (link.capacity)(0)
            );
            assert!(at(&late, 0.95) < usual, "{name}: often late");
            assert!(at(&late, 0.99) < rare, "{name}: sometimes late");
        }
    }
}
