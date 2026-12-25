//! A slow, lossy link between two real endpoints on one computer. Compiled
//! only with the `emulate` feature, which no package enables.
//!
//! FLUXDESK_EMULATE holds key=value pairs: `down` and `up` in kbit/s as the
//! viewer sees them, `delay` each way, `jitter` and `queue` in milliseconds,
//! `loss` in percent, `burst` for the mean length of a run of losses. `later`
//! holds a second `down` that applies from `at` seconds onward, until `until`.
//! With `shared=1` all connections of this program go through one link, as
//! several sessions of one home do. `nap` lets the link sleep that many
//! microseconds at a time, which leaves the processor to what is measured.
use std::{
    collections::VecDeque,
    env,
    net::{SocketAddr, UdpSocket},
    sync::{Arc, Mutex, OnceLock},
    thread,
    time::{Duration, Instant},
};

#[derive(Clone)]
struct Lane {
    rates: [(f64, f64); 3], // From this second on, bytes per microsecond.
    delay: f64,
    jitter: f64,
    queue: f64,
    loss: f64,
    burst: f64,
    losing: bool,
    busy: Arc<Mutex<f64>>, // Until when it sends what it took, for all who share it.
    last: f64,
    random: u64,
    waiting: VecDeque<(f64, Vec<u8>)>,
}
impl Lane {
    fn chance(&mut self) -> f64 {
        self.random ^= self.random << 13;
        self.random ^= self.random >> 7;
        self.random ^= self.random << 17;
        (self.random >> 11) as f64 / (1u64 << 53) as f64
    }
    fn take(&mut self, now: f64, packet: &[u8]) {
        // Two-state losses. The chance to start a run keeps the stated mean.
        let start = self.loss / (self.burst * (1.0 - self.loss)).max(1e-9);
        let p = if self.losing {
            1.0 - 1.0 / self.burst
        } else {
            start
        };
        self.losing = self.loss > 0.0 && self.chance() < p;
        if self.losing {
            return;
        }
        let mut busy = self.busy.lock().unwrap();
        let begin = busy.max(now);
        if begin - now > self.queue {
            return;
        }
        let rate = self
            .rates
            .iter()
            .rev()
            .find(|(from, _)| now >= from * 1e6)
            .map_or(1e9, |(_, rate)| *rate);
        *busy = begin + (packet.len() + 28) as f64 / rate;
        let sent = *busy;
        drop(busy);
        let jitter = self.chance() * self.jitter;
        self.last = (sent + self.delay + jitter).max(self.last);
        self.waiting.push_back((self.last, packet.to_vec()));
    }
}

/// The address to dial instead of `target`, if a link is being emulated.
pub fn through(target: SocketAddr) -> SocketAddr {
    let Ok(text) = env::var("FLUXDESK_EMULATE") else {
        return target;
    };
    let get = |key: &str, default: f64| {
        text.split(',')
            .find_map(|pair| {
                pair.trim()
                    .strip_prefix(key)?
                    .strip_prefix('=')?
                    .parse()
                    .ok()
            })
            .unwrap_or(default)
    };
    let lane = |key: &str, seed: u64| {
        let rate = get(key, 1e6) / 8e3;
        let (later, at) = if key == "down" {
            (get("later", 0.0) / 8e3, get("at", 0.0))
        } else {
            (0.0, 0.0)
        };
        let changes = later > 0.0;
        Lane {
            rates: [
                (0.0, rate),
                if changes {
                    (at, later)
                } else {
                    (f64::MAX, rate)
                },
                if changes {
                    (get("until", f64::MAX), rate)
                } else {
                    (f64::MAX, rate)
                },
            ],
            delay: get("delay", 0.0) * 1e3,
            jitter: get("jitter", 0.0) * 1e3,
            queue: get("queue", 200.0) * 1e3,
            loss: get("loss", 0.0) / 100.0,
            burst: get("burst", 1.0).max(1.0),
            losing: false,
            busy: if get("shared", 0.0) > 0.0 {
                static COMMON: [OnceLock<Arc<Mutex<f64>>>; 2] = [OnceLock::new(), OnceLock::new()];
                COMMON[usize::from(key == "down")]
                    .get_or_init(Default::default)
                    .clone()
            } else {
                Arc::default()
            },
            last: 0.0,
            random: seed ^ ((get("seed", 1.0) as u64) << 20) | 1,
            waiting: VecDeque::new(),
        }
    };
    let (mut up, mut down) = (
        lane("up", 0x9e3779b97f4a7c15),
        lane("down", 0xd6e8feb86659fd93),
    );
    let front = UdpSocket::bind("[::1]:0").expect("emulated link");
    let back = UdpSocket::bind("0.0.0.0:0").expect("emulated link");
    front.set_nonblocking(true).unwrap();
    back.set_nonblocking(true).unwrap();
    let address = front.local_addr().unwrap();
    let nap = get("nap", 0.0);
    let link = move || {
        // The link must not slow down when the computer under test is busy.
        crate::urgent();
        static BEGIN: OnceLock<Instant> = OnceLock::new();
        let start = *BEGIN.get_or_init(Instant::now);
        let (mut viewer, mut buffer, mut idle) = (None, [0u8; 65536], Instant::now());
        // Spin for accuracy. A sleeping thread wakes milliseconds late.
        while idle.elapsed() < Duration::from_secs(20) {
            let now = start.elapsed().as_nanos() as f64 / 1e3;
            let mut quiet = true;
            while let Ok((n, from)) = front.recv_from(&mut buffer) {
                viewer = Some(from);
                up.take(now, &buffer[..n]);
                quiet = false;
            }
            while let Ok((n, _)) = back.recv_from(&mut buffer) {
                down.take(now, &buffer[..n]);
                quiet = false;
            }
            while up.waiting.front().is_some_and(|p| p.0 <= now) {
                let _ = back.send_to(&up.waiting.pop_front().unwrap().1, target);
            }
            while down.waiting.front().is_some_and(|p| p.0 <= now) {
                let packet = down.waiting.pop_front().unwrap().1;
                if let Some(to) = viewer {
                    let _ = front.send_to(&packet, to);
                }
            }
            if !quiet {
                idle = Instant::now();
            } else if nap > 0.0 {
                thread::sleep(Duration::from_nanos((nap * 1e3) as u64));
            } else {
                thread::yield_now();
            }
        }
    };
    thread::Builder::new()
        .name("(the link)".into())
        .spawn(link)
        .expect("emulated link");
    address
}
