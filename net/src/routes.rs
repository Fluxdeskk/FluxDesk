//! Gets a session onto a fast route sooner than iroh does by itself.
//!
//! iroh ranks relays by how fast they answer its address probes. A relay that
//! doesn't answer those is timed over HTTPS instead, which takes about four
//! round trips, so a server on another continent can beat one next door. A
//! session then starts at half a second per round trip. And when the first
//! attempt at a direct path fails, iroh waits up to a minute for the next.
//!
//! It also gets a session back to one after the network has changed.
use crate::{places, ways};
use iroh::{
    Endpoint, EndpointAddr, EndpointId, RelayUrl, SecretKey, TransportAddr,
    endpoint::{Connection, LocalTransportAddr, Side},
};
use std::{
    cell::Cell,
    convert::Infallible,
    fmt,
    net::{IpAddr, Ipv4Addr, SocketAddr, SocketAddrV4},
    num::NonZeroU16,
    sync::OnceLock,
    time::Duration,
};
use tokio::{
    net::{TcpStream, lookup_host},
    runtime::Handle,
    sync::watch,
    task::JoinSet,
    time::{Instant, sleep, timeout, timeout_at},
};

/// iroh closes a relay nothing was sent through for a minute.
const KEEP_OPEN: Duration = Duration::from_secs(40);
/// How long a comparison of the relays is good for, and one that lacks some.
const MEASURED: [Duration; 2] = [Duration::from_secs(600), Duration::from_secs(80)];
/// The first and the longest pause between attempts while no relay answers.
const OFFLINE: [Duration; 2] = [Duration::from_secs(5), Duration::from_secs(60)];

/// The relays that answer with their round trips, the nearest one first. A TCP
/// handshake takes exactly one, whatever else a server offers.
async fn survey(relays: &[RelayUrl]) -> Vec<(RelayUrl, Duration)> {
    let Ok(proxy) = ways::proxy() else {
        return Vec::new();
    };
    let mut checks = JoinSet::new();
    for url in relays.iter().cloned() {
        let proxy = proxy.clone();
        checks.spawn(async move {
            let trip = match proxy {
                // It takes the same longer way to all of them.
                Some(proxy) => ways::trip(&proxy, &url).await.ok()?,
                None => shortest(&url).await?,
            };
            Some((url, trip))
        });
    }
    let limit = Instant::now() + Duration::from_secs(3);
    let mut all = Vec::new();
    while let Ok(Some(done)) = timeout_at(limit, checks.join_next()).await {
        all.extend(done.ok().flatten());
    }
    all.sort_by_key(|(_, trip)| *trip);
    all
}
/// Over both kinds of addresses, and twice. Some ways lose every fourth first
/// packet, and then the relay next door looks as if it was far away.
async fn shortest(url: &RelayUrl) -> Option<Duration> {
    const AGAIN: Duration = Duration::from_millis(250);
    let host = url.host_str()?;
    let host = host
        .trim_start_matches('[')
        .trim_end_matches(']')
        .trim_end_matches('.');
    let all: Vec<_> = lookup_host((host, url.port_or_known_default()?))
        .await
        .ok()?
        .collect();
    let both = [
        all.iter().find(|a| a.is_ipv4()),
        all.iter().find(|a| a.is_ipv6()),
    ];
    let mut tries = JoinSet::new();
    for at in both.into_iter().flatten().copied() {
        for later in [Duration::ZERO, AGAIN] {
            tries.spawn(async move {
                sleep(later).await;
                let start = Instant::now();
                TcpStream::connect(at).await.ok()?;
                Some(start.elapsed())
            });
        }
    }
    let mut best = None;
    let mut limit = Instant::now() + Duration::from_millis(2500);
    while let Ok(Some(done)) = timeout_at(limit, tries.join_next()).await {
        if let Ok(Some(trip)) = done {
            best = Some(best.map_or(trip, |best: Duration| best.min(trip)));
            // The others get as long as this one took.
            limit = limit.min(Instant::now() + AGAIN + trip);
        }
    }
    best
}
/// The relay with the shortest round trip.
pub async fn nearest(relays: &[RelayUrl]) -> Option<(RelayUrl, Duration)> {
    survey(relays).await.into_iter().next()
}

/// While a host waits for its devices, keep the nearest relay open beside the
/// one iroh chose. Viewers try every relay at once, and the first to reach the
/// host carries the session until there is a direct path.
pub async fn stay_near(
    ep: &Endpoint,
    relays: &[RelayUrl],
    found: impl Fn(&RelayUrl, Duration),
) -> Infallible {
    let mut near: Option<(RelayUrl, Instant)> = None; // And until when that counts.
    let mut pause = OFFLINE[0];
    loop {
        if near.as_ref().is_none_or(|n| n.1 <= Instant::now()) {
            let answered = survey(relays).await;
            // One that said nothing may be the nearest, and only missed it this time.
            let counts = MEASURED[usize::from(answered.len() < relays.len())];
            let measured = answered.into_iter().next();
            if let Some((url, trip)) = &measured
                && near.as_ref().is_none_or(|n| n.0 != *url)
            {
                found(url, *trip);
            }
            near = measured.map(|(url, _)| (url, Instant::now() + counts));
        }
        let Some((url, _)) = &near else {
            // Probably offline, perhaps for days.
            sleep(pause).await;
            pause = (pause * 2).min(OFFLINE[1]);
            continue;
        };
        pause = OFFLINE[0];
        knock(ep, url).await;
        sleep(KEEP_OPEN).await;
    }
}
/// An invitation names one relay. This computer stays there, also after iroh
/// has found a better one for itself.
pub async fn stay_at(ep: &Endpoint, url: &RelayUrl) -> Infallible {
    loop {
        knock(ep, url).await;
        sleep(KEEP_OPEN).await;
    }
}
/// A relay stays open as long as something is sent through it, so knock for
/// nobody now and then. Also at the one that iroh chose: when it chooses
/// another, it closes this one at once if nothing went through it lately.
async fn knock(ep: &Endpoint, url: &RelayUrl) {
    // Always the same one, as iroh remembers everybody.
    static NOBODY: OnceLock<EndpointId> = OnceLock::new();
    let nobody = *NOBODY.get_or_init(|| SecretKey::generate().public());
    let nobody = EndpointAddr::new(nobody).with_relay_url(url.clone());
    let _ = timeout(
        Duration::from_secs(2),
        ep.connect(nobody, b"fluxdesk/nobody"),
    )
    .await;
}

pub fn direct(conn: &Connection) -> bool {
    conn.paths().iter().any(|p| p.is_selected() && p.is_ip())
}
/// The address of this computer that the direct path leaves from.
fn leaves_from(conn: &Connection) -> Option<IpAddr> {
    conn.paths()
        .iter()
        .filter(|p| p.is_selected())
        .find_map(|p| match p.local_addr() {
            LocalTransportAddr::Ip(ip) => *ip,
            _ => None,
        })
}
/// Keeps the port of a path that works, see `netwatch::reopen::uses`.
#[derive(Default)]
struct Used(Option<(u16, IpAddr)>);
impl Used {
    fn set(&mut self, now: Option<(u16, IpAddr)>) {
        if self.0 != now {
            if let Some((port, _)) = self.0 {
                netwatch::reopen::uses(port, None);
            }
            if let Some((port, ip)) = now {
                netwatch::reopen::uses(port, Some(ip));
            }
            self.0 = now;
        }
    }
}
impl Drop for Used {
    fn drop(&mut self) {
        self.set(None);
    }
}

/// Addresses that may lead here although nothing confirmed them: many routers
/// keep the port number, and others hand out the next one. The endpoint also
/// lists the guesses `made` so far, which say nothing about the router.
fn guesses(listed: &[SocketAddr], bound: &[SocketAddr], made: &[SocketAddr]) -> [SocketAddr; 2] {
    let outside = |a: &&SocketAddr| match a.ip() {
        // An address of Tailscale says nothing about the router either.
        IpAddr::V4(ip) => !(places::direct(a.ip()) || ip.is_loopback() || ip.is_link_local()),
        IpAddr::V6(_) => false,
    };
    let real = || listed.iter().filter(|a| !made.contains(a));
    let known = real().find(outside).or(real().find(|a| a.is_ipv4()));
    let known = known.copied().unwrap_or(([127, 0, 0, 1], 9).into());
    let own = bound.iter().find(|a| a.is_ipv4());
    near_misses(known, own.map_or(known.port(), |a| a.port()))
}
fn near_misses(known: SocketAddr, own: u16) -> [SocketAddr; 2] {
    let next = |n: u16| known.port().checked_add(n).unwrap_or(1023 + n);
    let kept = if own == known.port() { next(2) } else { own };
    let after = if next(1) == kept { next(2) } else { next(1) };
    [kept, after].map(|port| SocketAddr::new(known.ip(), port))
}

/// Attempts in vain before the router is asked. Most connections find a direct
/// path without that.
const TRIES_FIRST: usize = 2;
/// A way through the router, open until this is dropped.
pub struct Opened {
    /// The address that leads there, once there is one.
    pub address: watch::Receiver<Option<SocketAddrV4>>,
    /// Asks again, for a router that did not answer.
    pub again: Box<dyn Fn() + Send>,
}
thread_local! {
    /// Ports that the routers are being given back. Every session has a thread.
    static CLOSING: Cell<usize> = const { Cell::new(0) };
}
/// Waits a moment for that. Call it before the runtime ends.
pub async fn closed() {
    // A search that was called off ends with the next turn of the runtime.
    sleep(Duration::from_millis(10)).await;
    for _ in 0..40 {
        if CLOSING.get() == 0 {
            return;
        }
        sleep(Duration::from_millis(20)).await;
    }
}
/// Asks the router of this network to pass on what arrives at one of its ports
/// to this one, by whichever of UPnP, PCP and NAT-PMP it understands.
pub fn open_router(port: u16) -> Option<Opened> {
    struct Way(portmapper::Client);
    impl Drop for Way {
        fn drop(&mut self) {
            let client = self.0.clone();
            client.deactivate();
            // It gives the port back only while somebody still holds it.
            if let Ok(runtime) = Handle::try_current() {
                CLOSING.set(CLOSING.get() + 1);
                runtime.spawn(async move {
                    sleep(Duration::from_millis(400)).await;
                    drop(client);
                    CLOSING.set(CLOSING.get() - 1);
                });
            }
        }
    }
    let client = portmapper::Client::new(portmapper::Config::default());
    client.update_local_port(NonZeroU16::new(port)?);
    let address = client.watch_external_address();
    let way = Way(client);
    let again = move || {
        // PCP and NAT-PMP are only used once a look around has found them.
        let client = way.0.clone();
        tokio::spawn(async move {
            let _ = timeout(Duration::from_secs(4), client.probe()).await;
            client.procure_mapping();
        });
    };
    again();
    Some(Opened {
        address,
        again: Box::new(again),
    })
}

/// So long without a direct path, and a viewer goes on with another port, as
/// connecting again would. After a change of the network a router can hand out
/// one port of its own towards the relays and another one towards the host,
/// which then never hears where to answer. Trying again with the same port
/// keeps that alive.
const ANEW: [Duration; 3] = [
    Duration::from_secs(8),
    Duration::from_secs(40),
    Duration::from_secs(180),
];
/// And from then on.
const LATER: Duration = Duration::from_secs(600);

/// Where the sockets of this computer are.
#[derive(PartialEq)]
struct Home {
    ports: Vec<u16>,
    own: Vec<Ipv4Addr>,
    v6: bool,
}
impl Home {
    fn of(ep: &Endpoint) -> Self {
        let listed = ep.addr();
        // What others see of this computer comes and goes by itself.
        let mut own: Vec<_> = listed
            .ip_addrs()
            .filter_map(|at| match at.ip() {
                IpAddr::V4(ip) if places::direct(at.ip()) => Some(ip),
                _ => None,
            })
            .collect();
        own.sort();
        own.dedup();
        Self {
            ports: ep.bound_sockets().iter().map(|at| at.port()).collect(),
            own,
            v6: listed
                .ip_addrs()
                .any(|at| at.is_ipv6() && !at.ip().is_loopback()),
        }
    }
    fn same_network(&self, other: &Self) -> bool {
        self.own == other.own && self.v6 == other.v6
    }
}
impl fmt::Display for Home {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        let own = self.own.iter().map(|ip| ip.to_string());
        let all: Vec<_> = own.chain(self.v6.then(|| "IPv6".into())).collect();
        f.write_str(&if all.is_empty() {
            "no address".into()
        } else {
            all.join(", ")
        })
    }
}
/// For the log: what became of a socket after the network changed.
pub fn reopened(it: netwatch::reopen::Reopened) {
    let was = it.was;
    match (it.now, it.error) {
        (Some(now), Some(e)) => crate::note(
            crate::PROBLEM,
            format_args!(
                "Port {was} could not be opened again, so port {now} takes its place. Cause: {e}."
            ),
        ),
        (Some(now), None) if now != was => crate::note(
            crate::NOTE,
            format_args!("Port {now} takes the place of port {was}."),
        ),
        (Some(_), None) => crate::note(crate::DETAIL, format_args!("Port {was} was opened again.")),
        (None, e) => crate::note(
            crate::PROBLEM,
            format_args!(
                "Port {was} could not be opened again, and no other one either. Cause: {}.",
                e.map_or(String::new(), |e| e.to_string())
            ),
        ),
    }
}

/// Until a connection has a direct path, keep looking for one. iroh tries
/// again as soon as the addresses of either side change, so one side is
/// enough, and the other may run an earlier version. If nothing helps, `ask`
/// opens a way through the router for as long as the connection lasts, and a
/// viewer goes on with another port.
pub async fn seek_direct(
    ep: &Endpoint,
    conn: &Connection,
    ask: impl Fn(u16) -> Option<Opened>,
) -> Infallible {
    const LOOK: Duration = Duration::from_secs(1);
    let pauses = [1000, 1500, 5500, 5500, 5500, 10_000, 10_000, 20_000];
    let pause = |tries| Duration::from_millis(*pauses.get(tries).unwrap_or(&30_000));
    let mut extra: Vec<SocketAddr> = Vec::new();
    let mut beyond: Vec<SocketAddr> = Vec::new();
    let (mut router, mut opened): (Option<Opened>, Option<SocketAddr>) = (None, None);
    let (mut tries, mut anew) = (0, 0);
    let mut next = Instant::now() + pause(0);
    // Since when there is no direct path, or since the network changed after that.
    let mut without: Option<Instant> = None;
    let mut home = Home::of(ep);
    // The ports of a host are known to others, and a viewer looks for the way.
    let viewer = conn.side() == Side::Client;
    let mut used = Used::default();
    if !direct(conn) {
        beyond = places::beyond(ep).await;
        for addr in &beyond {
            ep.add_external_addr(*addr).await;
        }
    }
    loop {
        let news = async {
            match &mut router {
                Some(way) => way.address.changed().await.is_ok(),
                None => std::future::pending().await,
            }
        };
        let told = tokio::select! {
            _ = sleep(LOOK.min(next.saturating_duration_since(Instant::now()))) => None,
            well = news => Some(well),
        };
        if let Some(well) = told {
            let address = router.as_ref().and_then(|way| *way.address.borrow());
            let address = address.map(SocketAddr::V4).filter(|_| well);
            if !well {
                router = None;
            }
            if address != opened {
                if let Some(old) = opened.take() {
                    ep.remove_external_addr(&old).await;
                }
                if let Some(new) = address {
                    crate::note(
                        crate::NOTE,
                        format_args!("The router opened port {} for a direct route.", new.port()),
                    );
                    ep.add_external_addr(new).await;
                    // It may have been guessed. From now on it is no guess.
                    extra.retain(|a| *a != new);
                }
                opened = address;
            }
            continue;
        }
        let now = Instant::now();
        let at = Home::of(ep);
        if !at.same_network(&home) {
            crate::note(
                crate::NOTE,
                format_args!("The network of this computer changed from {home} to {at}."),
            );
            without = without.map(|_| now);
            (tries, anew, next) = (0, 0, now + pause(0));
        }
        if at.ports != home.ports {
            // All of these lead to a port that is closed now.
            router = None;
            for addr in extra.drain(..).chain(beyond.drain(..)).chain(opened.take()) {
                ep.remove_external_addr(&addr).await;
            }
            beyond = places::beyond(ep).await;
            for addr in &beyond {
                ep.add_external_addr(*addr).await;
            }
            (tries, next) = (0, now + pause(0));
        }
        home = at;
        if direct(conn) {
            for addr in extra.drain(..) {
                ep.remove_external_addr(&addr).await;
            }
            let port = ep
                .bound_sockets()
                .iter()
                .find(|at| at.is_ipv4())
                .map(|at| at.port());
            used.set(port.zip(leaves_from(conn).filter(|ip| viewer && ip.is_ipv4())));
            if let Some(since) = without.take()
                && anew > 0
            {
                crate::note(
                    crate::NOTE,
                    format_args!(
                        "There is a direct route after {} s.",
                        since.elapsed().as_secs()
                    ),
                );
            }
            // It may be lost later, for example with a change of network.
            (tries, anew, next) = (0, 0, now + pause(0));
            continue;
        }
        let since = *without.get_or_insert(now);
        let patience = match ANEW.get(anew) {
            Some(patience) => *patience,
            None => LATER * (anew - ANEW.len() + 1) as u32,
        };
        if viewer && since.elapsed() >= patience {
            anew += 1;
            let theirs = match ep.remote_info(conn.remote_id()).await {
                Some(info) => info
                    .addrs()
                    .filter(|a| matches!(a.addr(), TransportAddr::Ip(_)))
                    .count(),
                None => 0,
            };
            crate::note(
                crate::NOTE,
                format_args!(
                    "No direct route for {} s, with {} address(es) of this computer and {theirs} of the other one. Trying another port.",
                    since.elapsed().as_secs(),
                    ep.addr().ip_addrs().count()
                ),
            );
            netwatch::reopen::leave(home.ports.iter().copied());
            ep.network_change().await;
            continue;
        }
        if now < next {
            continue;
        }
        tries += 1;
        next = now + pause(tries);
        if tries == TRIES_FIRST && router.is_none() {
            let bound = ep.bound_sockets();
            let own = bound.iter().find(|a| a.is_ipv4()).or(bound.first());
            router = own.and_then(|a| ask(a.port()));
        } else if let (Some(way), None) = (&router, opened) {
            (way.again)();
        }
        // An address that is new counts at once. Taking one away counts when
        // the last attempt was more than five seconds ago.
        let listed: Vec<_> = ep.addr().ip_addrs().copied().collect();
        let made: Vec<_> = extra.iter().copied().chain(opened).collect();
        let guesses = guesses(&listed, &ep.bound_sockets(), &made);
        let new = |a: &&SocketAddr| !extra.contains(a) && opened != Some(**a);
        match guesses.iter().find(new) {
            Some(addr) if extra.len() < 2 => {
                extra.push(*addr);
                ep.add_external_addr(*addr).await;
            }
            _ if !extra.is_empty() => {
                let addr = extra.remove(0);
                ep.remove_external_addr(&addr).await;
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use iroh::{
        RelayMode,
        defaults::prod,
        endpoint::{PortmapperConfig, presets},
    };
    use std::{
        net::UdpSocket,
        sync::{
            Arc, Mutex,
            atomic::{AtomicBool, Ordering::Relaxed},
        },
    };

    fn runtime() -> tokio::runtime::Runtime {
        tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()
            .unwrap()
    }

    #[test]
    fn the_nearest_relay_is_one_that_answers() {
        let open = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let closed = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let url = |l: &std::net::TcpListener| -> RelayUrl {
            format!("https://{}", l.local_addr().unwrap())
                .parse()
                .unwrap()
        };
        let (here, gone) = (url(&open), url(&closed));
        drop(closed);
        runtime().block_on(async {
            let found = nearest(&[gone.clone(), here.clone()]).await.unwrap();
            assert_eq!(found.0, here);
            assert!(nearest(&[gone]).await.is_none());
            assert!(nearest(&[]).await.is_none());
        });
    }

    #[test]
    fn guesses_are_two_new_addresses() {
        for (known, own) in [("198.51.100.7:40000", 52000), ("198.51.100.7:52000", 52000)] {
            let known: SocketAddr = known.parse().unwrap();
            let [a, b] = near_misses(known, own);
            assert!(a != b && a != known && b != known);
            assert!(a.ip() == known.ip() && b.ip() == known.ip());
        }
        // The first guess joins the list, and may sort before the real address.
        let at = |a: &str| -> SocketAddr { a.parse().unwrap() };
        let (inside, real) = (at("192.168.1.5:50000"), at("198.51.100.7:60000"));
        let bound = [at("0.0.0.0:50000")];
        let first = guesses(&[inside, real], &bound, &[]);
        assert_eq!(first, [at("198.51.100.7:50000"), at("198.51.100.7:60001")]);
        let made = [first[0]];
        assert_eq!(guesses(&[inside, first[0], real], &bound, &made), first);
        let top = near_misses("198.51.100.7:65535".parse().unwrap(), 65535);
        assert!(top.iter().all(|a| a.port() >= 1024) && top[0] != top[1]);
    }

    #[test]
    fn a_port_stays_until_there_is_a_reason() {
        use netwatch::{UdpSocket as Socket, reopen::leave};
        let port = |socket: &Socket| socket.local_addr().unwrap().port();
        runtime().block_on(async {
            let socket = Socket::bind_full(([127, 0, 0, 1], 0)).unwrap();
            let first = port(&socket);
            socket.rebind().unwrap();
            assert_eq!(port(&socket), first);
            leave([first]);
            socket.rebind().unwrap();
            let second = port(&socket);
            assert_ne!(second, first);
            // Asking once counts once.
            socket.rebind().unwrap();
            assert_eq!(port(&socket), second);

            // Somebody else has it by now. Another one is better than none.
            socket.close().await;
            let taken = UdpSocket::bind(("127.0.0.1", second)).unwrap();
            socket.rebind().unwrap();
            assert!(!socket.is_closed() && port(&socket) != second);

            // One that was made for a certain port does not leave it, and
            // returns to it as soon as it can.
            drop(taken);
            let made = Socket::bind_full(([127, 0, 0, 1], second)).unwrap();
            leave([second]);
            made.rebind().unwrap();
            assert_eq!(port(&made), second);
            made.close().await;
            let taken = UdpSocket::bind(("127.0.0.1", second)).unwrap();
            made.rebind().unwrap();
            assert_ne!(port(&made), second);
            drop(taken);
            made.rebind().unwrap();
            assert_eq!(port(&made), second);
        });
    }

    /// Ports of viewers that the gates do not let through anymore.
    static BURNT: Mutex<Vec<u16>> = Mutex::new(Vec::new());
    /// The only direct way to `target`. It drops everything until it opens.
    fn gate(target: SocketAddr, open: Arc<AtomicBool>) -> SocketAddr {
        let front = UdpSocket::bind("127.0.0.1:0").unwrap();
        let back = UdpSocket::bind("[::1]:0").unwrap();
        let address = front.local_addr().unwrap();
        let viewer = Arc::new(Mutex::new(None));
        let (out, answers) = (front.try_clone().unwrap(), back.try_clone().unwrap());
        let (to, opened) = (viewer.clone(), open.clone());
        std::thread::spawn(move || {
            let mut buffer = [0; 65536];
            while let Ok((n, from)) = front.recv_from(&mut buffer) {
                if BURNT.lock().unwrap().contains(&from.port()) {
                    continue;
                }
                *viewer.lock().unwrap() = Some(from);
                if open.load(Relaxed) {
                    let _ = back.send_to(&buffer[..n], target);
                }
            }
        });
        std::thread::spawn(move || {
            let mut buffer = [0; 65536];
            while let Ok((n, _)) = answers.recv_from(&mut buffer) {
                let to = *to.lock().unwrap();
                let to = to.filter(|to: &SocketAddr| !BURNT.lock().unwrap().contains(&to.port()));
                if let (Some(to), true) = (to, opened.load(Relaxed)) {
                    let _ = out.send_to(&buffer[..n], to);
                }
            }
        });
        address
    }

    /// Two endpoints as in FluxDesk that reach each other through the public
    /// relays, and directly only while the gate is open.
    /// `known` tells whether the host lists that way from the beginning.
    async fn pair(
        open: Arc<AtomicBool>,
        known: bool,
    ) -> (Endpoint, Endpoint, EndpointAddr, SocketAddr) {
        let relays: Vec<RelayUrl> = [
            prod::NA_EAST_RELAY_HOSTNAME,
            prod::NA_WEST_RELAY_HOSTNAME,
            prod::EU_RELAY_HOSTNAME,
            prod::AP_RELAY_HOSTNAME,
        ]
        .iter()
        .map(|host| format!("https://{host}").parse().unwrap())
        .collect();
        let bind = |at: &'static str| {
            Endpoint::builder(presets::Minimal)
                .relay_mode(RelayMode::custom(relays.clone()))
                .portmapper_config(PortmapperConfig::Disabled)
                .transport_config(crate::transport_config(true, &crate::pilot::Gauge::new()))
                .clear_ip_transports()
                .bind_addr(at)
                .unwrap()
                .alpns(vec![b"test".to_vec()])
                .bind()
        };
        let (host, viewer) = (
            bind("[::1]:0").await.unwrap(),
            bind("127.0.0.1:0").await.unwrap(),
        );
        let way = gate(host.bound_sockets()[0], open);
        if known {
            host.add_external_addr(way).await;
        }
        host.online().await;
        let mut addr = EndpointAddr::new(host.id());
        for url in host.addr().relay_urls() {
            addr = addr.with_relay_url(url.clone());
        }
        (host, viewer, addr, way)
    }
    /// Answers every byte on the first stream, and looks for a direct path.
    async fn serve(host: &Endpoint, ask: impl Fn(u16) -> Option<Opened>) -> Infallible {
        let conn = host.accept().await.unwrap().await.unwrap();
        let echo = async {
            let (mut send, mut recv) = conn.accept_bi().await.unwrap();
            let mut byte = [0; 1];
            while recv.read_exact(&mut byte).await.is_ok() {
                send.write_all(&byte).await.unwrap();
            }
            std::future::pending().await
        };
        tokio::select! {
            never = echo => never,
            never = seek_direct(host, &conn, ask) => never,
        }
    }
    async fn until_direct(conn: &Connection) -> Duration {
        let start = Instant::now();
        while !direct(conn) {
            sleep(Duration::from_millis(20)).await;
        }
        start.elapsed()
    }

    // Run these with `cargo test --release -- --ignored direct_path --nocapture`.
    // They take 60 and 15 seconds without what they test.
    #[test]
    #[ignore = "contacts the public relays"]
    fn a_direct_path_is_used_soon_after_it_opens() {
        runtime().block_on(async {
            let open = Arc::new(AtomicBool::new(false));
            let (host, viewer, addr, _) = pair(open.clone(), true).await;
            let test = async {
                let start = Instant::now();
                let conn = viewer.connect(addr, b"test").await.unwrap();
                let connected = start.elapsed();
                let _stream = conn.open_bi().await.unwrap();
                sleep(Duration::from_secs(12)).await;
                assert!(!direct(&conn));
                open.store(true, Relaxed);
                let took = until_direct(&conn).await;
                println!("connected after {connected:?}, direct {took:?} after it was possible");
                assert!(took < Duration::from_secs(15));
            };
            tokio::select! {
                _ = test => {}
                never = serve(&host, |_| None) => match never {},
            }
        });
    }
    #[test]
    #[ignore = "contacts the public relays"]
    fn the_direct_path_of_a_router_is_used() {
        runtime().block_on(async {
            // Nobody but the router knows the way, and it takes its time.
            let (host, viewer, addr, way) = pair(Arc::new(AtomicBool::new(true)), false).await;
            let asked = Arc::new(Mutex::new(Vec::new()));
            let port = Arc::new(AtomicBool::new(false));
            let (seen, closed) = (asked.clone(), port.clone());
            struct Way(Arc<AtomicBool>);
            impl Drop for Way {
                fn drop(&mut self) {
                    self.0.store(true, Relaxed);
                }
            }
            let router = move |own: u16| -> Option<Opened> {
                seen.lock().unwrap().push(own);
                let (tell, address) = watch::channel(None);
                let SocketAddr::V4(way) = way else {
                    panic!("the way is not IPv4")
                };
                tokio::spawn(async move {
                    sleep(Duration::from_millis(800)).await;
                    let _ = tell.send(Some(way));
                    std::future::pending::<()>().await;
                });
                let way = Way(closed.clone());
                Some(Opened {
                    address,
                    again: Box::new(move || {
                        let _ = &way;
                    }),
                })
            };
            let test = async {
                let conn = viewer.connect(addr, b"test").await.unwrap();
                let _stream = conn.open_bi().await.unwrap();
                sleep(Duration::from_millis(1800)).await;
                assert!(!direct(&conn) && asked.lock().unwrap().is_empty());
                let took = until_direct(&conn).await;
                println!("direct {took:?} later, through the router");
                assert!(took < Duration::from_secs(8));
                // Asked once, and the way stays open while it is used.
                sleep(Duration::from_secs(3)).await;
                assert_eq!(asked.lock().unwrap().len(), 1);
                assert!(direct(&conn) && !port.load(Relaxed));
            };
            tokio::select! {
                _ = test => {}
                never = serve(&host, router) => match never {},
            }
            assert!(port.load(Relaxed), "the router was left open");
        });
    }
    /// What a router does after its computer went from Wi-Fi to a cable: with
    /// the port of before, there is no way to the host anymore.
    #[test]
    #[ignore = "contacts the public relays"]
    fn a_viewer_leaves_a_port_that_gets_no_direct_path() {
        runtime().block_on(async {
            let (host, viewer, addr, _) = pair(Arc::new(AtomicBool::new(true)), true).await;
            let test = async {
                let conn = viewer.connect(addr, b"test").await.unwrap();
                let (mut send, mut recv) = conn.open_bi().await.unwrap();
                until_direct(&conn).await;
                let port = || viewer.bound_sockets()[0].port();
                let first = port();
                // The session goes on over the relay all the time.
                let talk = async {
                    loop {
                        send.write_all(&[7]).await.unwrap();
                        timeout(Duration::from_secs(8), recv.read_exact(&mut [0; 1]))
                            .await
                            .unwrap()
                            .unwrap();
                        sleep(Duration::from_millis(20)).await;
                    }
                };
                let change = async {
                    sleep(Duration::from_secs(2)).await;
                    assert!(direct(&conn) && port() == first);
                    BURNT.lock().unwrap().push(first);
                    while direct(&conn) {
                        sleep(Duration::from_millis(20)).await;
                    }
                    let took = until_direct(&conn).await;
                    println!("direct again {took:?} after the path was lost, with another port");
                    assert!(port() != first && took < Duration::from_secs(20));
                };
                tokio::select! {
                    () = talk => {}
                    () = change => {}
                    never = seek_direct(&viewer, &conn, |_| None) => match never {},
                }
            };
            tokio::select! {
                _ = test => {}
                never = serve(&host, |_| None) => match never {},
            }
        });
    }
    #[test]
    #[ignore = "contacts the public relays"]
    fn a_dead_direct_path_gives_way_to_the_relay() {
        runtime().block_on(async {
            let open = Arc::new(AtomicBool::new(true));
            let (host, viewer, addr, _) = pair(open.clone(), true).await;
            let test = async {
                let conn = viewer.connect(addr, b"test").await.unwrap();
                let (mut send, mut recv) = conn.open_bi().await.unwrap();
                let mut ask = async || {
                    let start = Instant::now();
                    send.write_all(&[7]).await.unwrap();
                    recv.read_exact(&mut [0; 1]).await.unwrap();
                    start.elapsed()
                };
                ask().await;
                until_direct(&conn).await;
                sleep(Duration::from_secs(1)).await;
                let usual = ask().await;
                open.store(false, Relaxed);
                let gap = ask().await;
                assert!(!direct(&conn));
                open.store(true, Relaxed);
                let back = until_direct(&conn).await;
                println!("answers took {usual:?}, then {gap:?} as the path died, direct again after {back:?}");
                assert!(gap < Duration::from_secs(6) && back < Duration::from_secs(15));
            };
            tokio::select! {
                _ = test => {}
                never = serve(&host, |_| None) => match never {},
            }
        });
    }
}
