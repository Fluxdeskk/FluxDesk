//! FluxDesk internet adapter. Invitations are ephemeral. Only explicitly
//! paired connections use a saved identity, on a separate protocol.
//! A session owns a single Tokio thread. Only the Qt transport thread owns its
//! FFI handle. Callbacks copy their data and never re-enter this library.
use iroh::{
    Endpoint, EndpointAddr, EndpointId, RelayMode, RelayUrl, SecretKey,
    defaults::prod,
    endpoint::{
        AckFrequencyConfig, BindOpts, Connection, ConnectionError, Incoming, NetReportConfig,
        PortmapperConfig, QuicTransportConfig, RecvStream, SendStream, ServerConfig, presets,
    },
};
use pilot::{Gauge, Pilots, State};
use repair::{Guard, Rope, spares};
use std::{
    cell::Cell,
    collections::HashMap,
    env, fmt, slice,
    sync::{
        Arc, Mutex, OnceLock,
        atomic::{AtomicU8, AtomicU64, AtomicUsize, Ordering::Relaxed},
    },
    thread,
    time::Duration,
};
use subtle::ConstantTimeEq;
use tokio::{
    sync::{mpsc, oneshot},
    task::JoinSet,
    time::{Instant, interval, sleep_until, timeout},
};

mod check;
mod code;
#[cfg(feature = "emulate")]
mod emulate;
mod pilot;
mod places;
mod repair;
mod routes;
#[cfg(feature = "ssh")]
pub mod ssh;
mod tide;

const ALPN: &[u8] = b"fluxdesk/live/1";
const SAVED: &[u8] = b"fluxdesk/paired/1";
const AUTHENTICATED_PEER: u32 = 6;
// How a host turns a visitor away. Viewers read these reasons when they check
// whether a saved computer is there, so keep them the same across versions.
const NOT_PAIRED: &[u8] = b"not paired";
const WRONG_TOKEN: &[u8] = b"invalid invitation";
// How a session ends. After the second the host is about to return, for
// example because it restarts, and a viewer can connect again by itself.
const ENDED: &[u8] = b"session ended";
const RETURNING: &[u8] = b"back soon";
// The invitation admits several viewers, and all its places are taken.
const FULL: &[u8] = b"session full";
const FULL_TEXT: &str = "This session already has as many viewers as it allows. Try again later.";
// Someone else was let in with the same invitation at that very moment.
const BUSY: &[u8] = b"busy";
const BUSY_TEXT: &str =
    "Someone else joined with this link at the same moment. Open the link again.";
/// Who may come in. The application changes it while a host listens.
type Allowed = Arc<Mutex<Vec<EndpointId>>>;
struct Pairing {
    identity: SecretKey,
    allowed: Allowed,
    port: u16,
}
fn guest_list(keys: &[u8]) -> Vec<EndpointId> {
    keys.chunks_exact(32)
        .filter_map(|key| EndpointId::from_bytes(key.try_into().unwrap()).ok())
        .collect()
}
/// More than the application remembers, for those who come once.
const KNOWN: usize = 96;
// Keep the original four display IDs and system sound lane for older peers.
const DISPLAYS: usize = 31; // 4-byte header + 31 sizes in a 128-byte offer
const SOUND: usize = 5;
const MIC: usize = 6;
const BULK: usize = DISPLAYS + 3;
const CAMERA: usize = BULK + 1;
const LANES: usize = CAMERA + 1;
const LOCAL_ONLY: u8 = 255;
const NO_RELAY: &str = "These computers use different connection settings. Check Internet settings on both computers or join the same network.";
const TICKET: usize = 49;
const MAX_TICKET: usize = TICKET + places::ROUTES * places::ROUTE;
const MAX_FRAME: usize = 64 * 1024 * 1024;
const INVITE: u32 = 1;
const CONNECTED: u32 = 2;
const MESSAGE: u32 = 3;
const ROUTE: u32 = 4;
const ERROR: u32 = 5;
/// Posted right before an error ends a session. One byte: zero if the other
/// side ended it, one if it will return, and two if the connection was lost.
const PARTING: u32 = 7;
/// Another viewer came with the invitation. Eight bytes, big-endian: the
/// number to pass to fx_adopt or fx_turn_away.
const GUEST: u32 = 8;
/// Host option: the invitation admits more viewers while the first one's
/// session lasts. Each of them becomes a session of its own.
const GROUP: i32 = 8;
// Viewers who wait to be adopted, and how long they may wait.
const WAITING_GUESTS: usize = 8;
const GUEST_WAIT: Duration = Duration::from_secs(60);
type Result<T> = std::result::Result<T, &'static str>;
type Callback = extern "C" fn(usize, u32, *const u8, usize) -> i32;

/// The application's log. Its first argument is the `user` of the session
/// whose thread reports, or zero for a check whether a saved computer is
/// there. Then the level (DETAIL, NOTE or PROBLEM) and UTF-8 text.
type LogSink = extern "C" fn(usize, i32, *const u8, usize);
static SINK: OnceLock<LogSink> = OnceLock::new();
thread_local! {
    static OWNER: Cell<usize> = const { Cell::new(0) };
}
const DETAIL: i32 = 0;
const NOTE: i32 = 1;
const PROBLEM: i32 = 2;
/// Set once by the application, before it opens a connection.
#[unsafe(no_mangle)]
pub extern "C" fn fx_log_sink(sink: Option<LogSink>) {
    if let Some(sink) = sink {
        let _ = SINK.set(sink);
    }
}
/// Android tells the name servers of the network only through Java. Called once
/// before the first connection. Both pointers stay valid until the app ends.
#[cfg(target_os = "android")]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_android(vm: *mut std::ffi::c_void, context: *mut std::ffi::c_void) {
    unsafe { iroh::dns::install_android_jni_context(vm, context) };
}
fn note(level: i32, text: fmt::Arguments) {
    let Some(sink) = SINK.get() else { return };
    let owner = OWNER.get();
    // Checks for saved computers run all day. What they find is a detail.
    let level = if owner == 0 { DETAIL } else { level };
    let text = text.to_string();
    sink(owner, level, text.as_ptr(), text.len());
}
/// The person sees `what`. The log also gets the cause QUIC gave.
fn cause(what: &'static str, error: impl fmt::Display) -> &'static str {
    note(PROBLEM, format_args!("{what} Cause: {error}."));
    what
}
/// The same for what also happens when a session ends as it should. run()
/// notes how the connection closed.
fn quiet(what: &'static str, error: impl fmt::Display) -> &'static str {
    note(DETAIL, format_args!("{what} Cause: {error}."));
    what
}
/// One framed message. `more` announces that others follow right behind.
struct Parcel {
    bytes: Vec<u8>,
    more: bool,
}
type Sender = mpsc::Sender<Parcel>;
type Receiver = mpsc::Receiver<Parcel>;
type Session = (Connection, SendStream, RecvStream);

#[derive(Clone, Copy)]
struct Events {
    user: usize,
    callback: Callback,
}
impl Events {
    fn post(self, kind: u32, bytes: &[u8]) -> Result<()> {
        if (self.callback)(self.user, kind, bytes.as_ptr(), bytes.len()) == 0 {
            return Err("Incoming data exceeded the session limit.");
        }
        Ok(())
    }
}

pub struct Net {
    cancel: oneshot::Sender<bool>, // Whether this side will return.
    thread: thread::JoinHandle<()>,
    queue: [Sender; LANES],
    gauge: Arc<Gauge>,
    allowed: Option<Allowed>, // Of a host that listens for saved devices.
}

// The invitation selects a locally configured relay by index. Automatic
// mode also allows addresses that need no relay, see places.rs.
struct Directory {
    mode: RelayMode,
    entries: Vec<(u8, RelayUrl)>,
}
impl Directory {
    fn disabled() -> Self {
        Self {
            mode: RelayMode::Disabled,
            entries: Vec::new(),
        }
    }
    fn permitted(custom: Option<&str>, options: i32) -> Result<Self> {
        if options & 4 != 0 {
            return Ok(Self::disabled());
        }
        // A distributor can ship its own service without configuring each
        // desktop. A machine override always wins and neither list is mixed
        // with the public servers.
        let automatic = options & 2 != 0;
        let bundled = option_env!("FLUXDESK_BUNDLED_RELAYS").filter(|_| automatic);
        Self::configured(custom.or(bundled), automatic)
    }
    fn configured(custom: Option<&str>, public: bool) -> Result<Self> {
        // A configured list is exclusive, including on parse or connection failure.
        if let Some(url) = custom {
            let mut entries = Vec::new();
            for (index, value) in url.split(',').enumerate() {
                let url: RelayUrl = value
                    .trim()
                    .parse()
                    .map_err(|e| cause("Invalid configured relay URL.", e))?;
                if index >= 8
                    || url.scheme() != "https"
                    || url.host().is_none()
                    || !url.username().is_empty()
                    || url.password().is_some()
                    || url.query().is_some()
                    || url.fragment().is_some()
                    || url.path() != "/"
                {
                    return Err("Configure up to eight comma-separated HTTPS relay origins.");
                }
                entries.push((128 + index as u8, url));
            }
            return Ok(Self {
                mode: RelayMode::custom(entries.iter().map(|(_, url)| url.clone())),
                entries,
            });
        }
        if !public {
            return Ok(Self::disabled());
        }
        let names = [
            prod::NA_EAST_RELAY_HOSTNAME,
            prod::NA_WEST_RELAY_HOSTNAME,
            prod::EU_RELAY_HOSTNAME,
            prod::AP_RELAY_HOSTNAME,
        ];
        let entries: Vec<(u8, RelayUrl)> = names
            .iter()
            .enumerate()
            .map(|(i, host)| {
                let url = format!("https://{host}")
                    .parse()
                    .expect("constant relay URL");
                (i as u8, url)
            })
            .collect();
        Ok(Self {
            mode: RelayMode::custom(entries.iter().map(|(_, url)| url.clone())),
            entries,
        })
    }
    fn lookup(&self, n: u8) -> Result<RelayUrl> {
        self.entries
            .iter()
            .find(|(id, _)| *id == n)
            .map(|(_, url)| url.clone())
            .ok_or(NO_RELAY)
    }
    // Decide before binding. Even an idle relay-enabled endpoint can make
    // outbound connections. An invitation never grants permission to do so.
    fn select(
        self,
        host: bool,
        automatic: bool,
        relay_only: bool,
        ticket: &mut Vec<u8>,
    ) -> Result<Self> {
        if host {
            if self.entries.is_empty() && (!automatic || relay_only) {
                return Err(NO_RELAY);
            }
            return Ok(self);
        }
        if relay_only {
            ticket.truncate(TICKET);
        }
        if ticket[48] != LOCAL_ONLY && self.lookup(ticket[48]).is_ok() {
            return Ok(self);
        }
        if ticket.len() == TICKET {
            return Err(if ticket[48] == LOCAL_ONLY {
                "This link only works on the same network. Join that network or ask for a new Automatic link."
            } else {
                NO_RELAY
            });
        }
        ticket[48] = LOCAL_ONLY;
        Ok(Self::disabled())
    }
}

fn transport_config(host: bool, gauge: &Arc<Gauge>) -> QuicTransportConfig {
    // Delay is the signal everything here steers by. The usual 25 ms that a
    // receiver may sit on an acknowledgement would drown it.
    let mut acks = AckFrequencyConfig::default();
    acks.max_ack_delay(Some(Duration::from_millis(2)));
    QuicTransportConfig::builder()
        .max_concurrent_bidi_streams(u32::from(host).into())
        .max_concurrent_uni_streams(if host { 3u32 } else { LANES as u32 - 1 }.into())
        // A file on a fast connection far away needs this much on its way.
        // Pictures and everything else fit in beside it.
        .stream_receive_window((16u32 * 1024 * 1024).into())
        .receive_window((40u32 * 1024 * 1024).into())
        .send_window(40 * 1024 * 1024)
        .ack_frequency_config(Some(acks))
        .datagram_receive_buffer_size(Some(256 * 1024))
        .congestion_controller_factory(Arc::new(Pilots(gauge.clone())))
        // A direct path can die while the relay still works. By default that
        // takes 15 s to notice, and by then the session has given up. The only
        // path of a connection stays, and slow ones get more time.
        .default_path_max_idle_timeout(Duration::from_secs(3))
        .default_path_keep_alive_interval(Duration::from_secs(1))
        .build()
}

// Windows may reserve an entire block of dynamic ports after pairing.
// Keep the original route and a deterministic alternative on the same IP.
fn alternate_port(port: u16) -> Option<u16> {
    (port >= 49152).then_some(port ^ 8192)
}

async fn endpoint(
    host: bool,
    directory: &Directory,
    relay_only: bool,
    paired: Option<&Pairing>,
    gauge: &Arc<Gauge>,
) -> Result<Endpoint> {
    let port = paired.map_or(0, |keys| keys.port);
    let result = bind_endpoint(host, directory, relay_only, paired, port, gauge).await;
    if result.is_err() && host && !relay_only {
        if let Some(other) = alternate_port(port) {
            note(NOTE, format_args!("Trying port {other} instead of {port}."));
            return bind_endpoint(host, directory, relay_only, paired, other, gauge).await;
        }
    }
    result
}

async fn bind_endpoint(
    host: bool,
    directory: &Directory,
    relay_only: bool,
    paired: Option<&Pairing>,
    port: u16,
    gauge: &Arc<Gauge>,
) -> Result<Endpoint> {
    let mut b = Endpoint::builder(presets::Minimal)
        .relay_mode(directory.mode.clone())
        .portmapper_config(PortmapperConfig::Disabled)
        .transport_config(transport_config(host, gauge));
    if directory.entries.is_empty() {
        b = b.net_report_config(NetReportConfig::minimal());
    }
    if let Some(keys) = paired {
        b = b.secret_key(keys.identity.clone());
        if host && !relay_only {
            b = b
                .bind_addr((std::net::Ipv4Addr::UNSPECIFIED, port))
                // Tailscale can be without IPv4, and a computer without IPv6.
                .and_then(|b| b.bind_addr_with_opts(
                    (std::net::Ipv6Addr::UNSPECIFIED, port),
                    BindOpts::default().set_is_required(false),
                ))
                .map_err(|e| cause("Could not open the saved device connection.", e))?;
        }
    }
    if host {
        b = b.alpns(vec![if paired.is_some() { SAVED } else { ALPN }.to_vec()]);
    }
    if relay_only {
        b = b.clear_ip_transports();
    }
    // With one end on IPv4 and the other on IPv6 loopback, the emulated link
    // is the only way between them.
    #[cfg(feature = "emulate")]
    if env::var_os("FLUXDESK_EMULATE").is_some() {
        let only = if host { "0.0.0.0:0" } else { "[::1]:0" };
        b = b
            .clear_ip_transports()
            .bind_addr(only)
            .expect("emulated link");
    }
    let ep = b.bind().await.map_err(|e| {
        cause(
            "Could not start the connection. Check your network and try again.",
            format_args!("binding port {port} failed: {e}"),
        )
    })?;
    Ok(ep)
}

/// What an admission check yields: a session that showed the invitation, and
/// the measure of its connection when it was accepted with one of its own.
type Admitted = (Session, Option<Arc<Gauge>>);
type Checks = JoinSet<std::result::Result<Option<Admitted>, tokio::time::error::Elapsed>>;

fn known(keys: &Allowed, who: &EndpointId) -> bool {
    keys.lock().unwrap_or_else(|poisoned| poisoned.into_inner()).contains(who)
}

/// Check one connection attempt within five seconds: a paired device must be
/// allowed here, and everyone must show the invitation's key. With `own`, the
/// connection gets a configuration and a measure of its own.
fn check(
    checks: &mut Checks,
    incoming: Incoming,
    key: &[u8],
    allowed: Option<Allowed>,
    own: Option<(ServerConfig, Arc<Gauge>)>,
) {
    let token = key.to_vec();
    // Checks run on this thread, so their notes name the same session.
    checks.spawn(timeout(Duration::from_secs(5), async move {
        let (attempt, gauge) = match own {
            None => (incoming.await, None),
            Some((config, gauge)) => match incoming.accept_with(Arc::new(config)) {
                Ok(accepting) => (accepting.await, Some(gauge)),
                Err(e) => {
                    note(DETAIL, format_args!("A connection attempt failed: {e}."));
                    return None;
                }
            },
        };
        let conn = attempt
            .inspect_err(|e| note(DETAIL, format_args!("A connection attempt failed: {e}.")))
            .ok()?;
        // Use the identity authenticated by QUIC, never a device name.
        if allowed.is_some_and(|keys| !known(&keys, &conn.remote_id())) {
            note(
                DETAIL,
                format_args!("Turned away a device that is not allowed here."),
            );
            conn.close(1u32.into(), NOT_PAIRED);
            return None;
        }
        let (send, mut recv) = conn.accept_bi().await.ok()?;
        let mut challenge = [0u8; 16];
        recv.read_exact(&mut challenge).await.ok()?;
        // Saved viewers check this way whether the host is there.
        if !bool::from(challenge.ct_eq(&token)) {
            note(
                DETAIL,
                format_args!("Turned away a connection without this invitation."),
            );
            conn.close(1u32.into(), WRONG_TOKEN);
            return None;
        }
        Some(((conn, send, recv), gauge))
    }));
}

/// A stalled handshake cannot monopolize admission. The first verified
/// connection wins. The caller decides what becomes of the other checks.
async fn accept(
    ep: &Endpoint,
    key: &[u8],
    paired: Option<&Pairing>,
    checks: &mut Checks,
) -> Result<Session> {
    loop {
        let incoming = tokio::select! {
            biased;
            done = checks.join_next(), if !checks.is_empty() => {
                if let Some(Ok(Ok(Some((session, _))))) = done {
                    return Ok(session);
                }
                continue;
            }
            peer = ep.accept(), if checks.len() < 4 => peer.ok_or("The internet listener closed.")?,
        };
        check(
            checks,
            incoming,
            key,
            paired.map(|keys| keys.allowed.clone()),
            None,
        );
    }
}

/// Viewers who came with an invitation that admits several, each with the
/// measure of its connection. Each waits here until the application adopts
/// it as a session of its own or turns it away.
type Guest = (Session, Arc<Gauge>);
fn guests() -> std::sync::MutexGuard<'static, HashMap<u64, Guest>> {
    static GUESTS: OnceLock<Mutex<HashMap<u64, Guest>>> = OnceLock::new();
    GUESTS
        .get_or_init(Default::default)
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
fn turn_away(guest: u64, reason: &[u8]) {
    let waiting = guests().remove(&guest);
    if let Some(((conn, _, _), _)) = waiting {
        conn.close(1u32.into(), reason);
    }
}
/// The viewers a session admitted after its own, with their connections, so
/// that they end with it.
type Followers = Mutex<Vec<(u64, Connection)>>;

/// Keep admitting viewers with the same invitation while the first one's
/// session lasts. Each one is accepted with a measure of its own connection,
/// which paces its video. It never returns by itself.
async fn admit(
    ep: &Endpoint,
    key: &[u8],
    events: Events,
    followers: &Followers,
    checks: &mut Checks,
) {
    loop {
        let incoming = tokio::select! {
            biased;
            done = checks.join_next(), if !checks.is_empty() => {
                match done {
                    Some(Ok(Ok(Some((session, Some(gauge)))))) => park(session, gauge, events, followers),
                    // Its check began while the first viewer was let in, with
                    // that viewer's measure. The viewer can simply come again.
                    Some(Ok(Ok(Some(((conn, _, _), None))))) => {
                        note(NOTE, format_args!("Another viewer came at the same moment as the first one."));
                        conn.close(1u32.into(), BUSY);
                    }
                    _ => {}
                }
                continue;
            }
            peer = ep.accept(), if checks.len() < 4 => match peer {
                Some(incoming) => incoming,
                None => break,
            },
        };
        let gauge = Gauge::new();
        let config = ep
            .create_server_config_builder(vec![ALPN.to_vec()])
            .set_transport_config(transport_config(true, &gauge))
            .build();
        check(checks, incoming, key, None, Some((config, gauge)));
    }
    std::future::pending::<()>().await
}
fn park(session: Session, gauge: Arc<Gauge>, events: Events, followers: &Followers) {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    let guest = NEXT.fetch_add(1, Relaxed);
    let conn = session.0.clone();
    let refused = {
        let mut waiting = guests();
        if waiting.len() >= WAITING_GUESTS {
            Some(session)
        } else {
            waiting.insert(guest, (session, gauge));
            None
        }
    };
    if refused.is_some() {
        conn.close(1u32.into(), FULL);
        return;
    }
    followers
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .push((guest, conn));
    note(
        NOTE,
        format_args!("Another viewer came with the same invitation."),
    );
    if events.post(GUEST, &guest.to_be_bytes()).is_err() {
        turn_away(guest, ENDED);
        return;
    }
    tokio::spawn(async move {
        tokio::time::sleep(GUEST_WAIT).await;
        turn_away(guest, ENDED);
    });
}

fn relay_routes(
    mut addr: EndpointAddr,
    dir: &Directory,
    selected: u8,
    saved: bool,
) -> Result<EndpointAddr> {
    if saved {
        // Race candidates in one authenticated dial, including hosts still
        // pinned to the first relay by older clients.
        for (_, url) in &dir.entries {
            addr = addr.with_relay_url(url.clone());
        }
    } else {
        addr = addr.with_relay_url(dir.lookup(selected)?);
    }
    Ok(addr)
}

// A host can need 15 seconds to notice that its last viewer vanished before
// it listens again. QUIC doubles the gap between handshake packets, so one
// long attempt can sleep past that moment. Restart saved dials instead.
const REDIAL: Duration = Duration::from_secs(6);
const SAVED_LIMIT: Duration = Duration::from_secs(30);

async fn connect(
    ep: &Endpoint,
    addr: EndpointAddr,
    protocol: &[u8],
    limit: Duration,
) -> Option<Result<Connection>> {
    let failed = "The other computer is offline or the link has expired. Ask for a new link.";
    let routes = (addr.ip_addrs().count(), addr.relay_urls().count());
    if protocol == ALPN {
        let Ok(attempt) = timeout(limit, ep.connect(addr, protocol)).await else {
            note(
                PROBLEM,
                format_args!(
                    "No answer within {} s over {} local route(s) and {} relay(s).",
                    limit.as_secs(),
                    routes.0,
                    routes.1
                ),
            );
            return None;
        };
        return Some(attempt.map_err(|e| cause(failed, e)));
    }
    let answer = timeout(SAVED_LIMIT, async {
        loop {
            if let Ok(attempt) = timeout(REDIAL, ep.connect(addr.clone(), protocol)).await {
                return attempt.map_err(|e| cause(failed, e));
            }
        }
    })
    .await
    .ok();
    if answer.is_none() {
        note(
            PROBLEM,
            format_args!(
                "No answer within {} s over {} local route(s) and {} relay(s).",
                SAVED_LIMIT.as_secs(),
                routes.0,
                routes.1
            ),
        );
    }
    answer
}

async fn reach(
    ep: &Endpoint,
    dir: &Directory,
    ticket: &[u8],
    protocol: &[u8],
) -> Result<Connection> {
    let id = EndpointId::from_bytes(ticket[16..48].try_into().unwrap())
        .map_err(|e| cause("Invalid host identity.", e))?;
    let mut addr = EndpointAddr::new(id);
    // Qt has already removed candidates that cannot lead there from here.
    for item in ticket[TICKET..].chunks_exact(places::ROUTE) {
        let at = places::unpack(item).ok_or("Invalid local route.")?;
        #[cfg(feature = "emulate")]
        if env::var_os("FLUXDESK_EMULATE").is_some() {
            addr = EndpointAddr::new(id).with_ip_addr(emulate::through(at));
            break;
        }
        addr = addr.with_ip_addr(at);
        if protocol != ALPN {
            if let Some(other) = alternate_port(at.port()) {
                addr = addr.with_ip_addr((at.ip(), other).into());
            }
        }
    }
    // Give iroh all approved paths in one dial. Two unrelated networks
    // frequently have the same private subnet. A stale LAN candidate must
    // not cost a separate handshake before the relay is usable.
    if ticket[48] == LOCAL_ONLY {
        connect(ep, addr, protocol, Duration::from_secs(12))
            .await
            .and_then(|v| v.ok())
            .ok_or(
                "Could not connect locally. Join the same network or ask for a new Automatic link.",
            )
    } else {
        addr = relay_routes(addr, dir, ticket[48], protocol != ALPN)?;
        connect(ep, addr, protocol, Duration::from_secs(20))
            .await
            .ok_or("Could not reach the other computer. Check the internet connection on both computers.")?
    }
}

#[cfg(feature = "ssh")]
use reach as reach_saved;
async fn dial(ep: &Endpoint, dir: &Directory, ticket: &[u8], protocol: &[u8]) -> Result<Session> {
    let conn = reach(ep, dir, ticket, protocol).await?;
    let (mut send, recv) = conn
        .open_bi()
        .await
        .map_err(|e| cause("Could not open the session.", e))?;
    send.write_all(&ticket[..16])
        .await
        .map_err(|e| cause("The host disconnected.", e))?;
    Ok((conn, send, recv))
}

/// What a saved host would say to a connection right now.
const SILENT: i32 = 0;
const READY: i32 = 1;
const REVOKED: i32 = 2;

/// Ask a saved host whether it would let this viewer in. Every version checks
/// our identity first and then turns this token away, without telling the
/// person there and without giving up its place as a listener. A host that is
/// closed, or busy with a session, doesn't answer at all.
async fn ask(ep: &Endpoint, dir: &Directory, ticket: &[u8]) -> i32 {
    let Ok(conn) = reach(ep, dir, ticket, SAVED).await else {
        return SILENT;
    };
    let mut streams = conn.open_bi().await;
    if let Ok((send, _)) = &mut streams {
        let _ = send.write_all(b"fluxdesk/status?").await;
    }
    match conn.closed().await {
        ConnectionError::ApplicationClosed(why) if why.reason == WRONG_TOKEN => READY,
        ConnectionError::ApplicationClosed(why) if why.reason == NOT_PAIRED => REVOKED,
        _ => SILENT,
    }
}

async fn probe(mut ticket: Vec<u8>, options: i32, keys: Pairing) -> Result<i32> {
    let (dir, relay_only) = directory(false, &mut ticket, options, true)?;
    let ep = endpoint(false, &dir, relay_only, Some(&keys), &Gauge::new()).await?;
    // A relay has to be reached first. Packets may also get lost on the way.
    let limit = Duration::from_secs(if dir.entries.is_empty() { 4 } else { 8 });
    let answer = timeout(limit, ask(&ep, &dir, &ticket)).await;
    let _ = timeout(Duration::from_millis(250), ep.close()).await;
    Ok(answer.unwrap_or(SILENT))
}

fn lane(kind: u8, id: u8) -> Option<usize> {
    if id as usize >= DISPLAYS {
        return None;
    }
    match kind {
        3 => Some(id as usize + if id < 4 { 1 } else { 3 }),
        9 => Some(SOUND),
        24 if id == 0 => Some(SOUND),
        25 | 27..=31 if id == 0 => Some(0),
        // Who uses each display, when several viewers share them.
        32 => Some(0),
        15 if id == 0 => Some(MIC),
        16 | 17 | 20..=23 if id == 0 => Some(0),
        18 if id == 0 => Some(BULK),
        // Video of the camera tool, and of the viewer's camera for programs there.
        19 | 33 if id == 0 => Some(CAMERA),
        34 if id == 0 => Some(0),
        1..=2 | 4..=8 | 10..=14 | 26 => Some(0),
        _ => None,
    }
}
/// Parity helps wherever a person waits for the result: control messages and
/// displays. Files and sound have their own ways to cope.
fn guarded(index: usize) -> bool {
    index == 0 || (index < BULK && !matches!(index, SOUND | MIC))
}
/// Which lane goes first when several have something to send. Among pictures
/// those of the display that somebody works on do, which may change at any time.
fn standing(index: usize, gauge: &Gauge) -> i32 {
    let focus = u8::try_from(gauge.focus.load(Relaxed)).ok();
    match index {
        0 => 8,
        SOUND | MIC => 1,
        BULK => -3,
        CAMERA => -2,
        _ if focus.and_then(|id| lane(3, id)) == Some(index) => 0,
        _ => -1,
    }
}
/// Give one lane to QUIC in order. `offset` is how much of the stream has been
/// written already.
async fn writer(
    mut stream: SendStream,
    mut rx: Receiver,
    first: Option<Parcel>,
    conn: Connection,
    index: usize,
    offset: u64,
    gauge: Arc<Gauge>,
) -> Result<()> {
    let mut guard = Guard::new(index as u8, offset);
    let (mut since, mut due, mut last): (_, Option<Instant>, _) =
        (Instant::now(), None, Instant::now());
    let mut next = first;
    let mut place = i32::MIN;
    loop {
        let parcel = match next.take() {
            Some(parcel) => Some(parcel),
            None => tokio::select! {
                biased;
                parcel = rx.recv() => parcel,
                _ = sleep_until(due.unwrap_or_else(Instant::now)), if due.is_some() => {
                    // Sent a moment after the data, so that one burst of
                    // losses doesn't take both.
                    due = None;
                    if let Some(most) = conn.max_datagram_size() {
                        // A stream has a slightly shorter header.
                        guard.pieces(most + 16);
                    }
                    for packet in guard.parity(spares(guard.packets(), gauge.loss())) {
                        gauge.accept(packet.len());
                        gauge.write(packet.len());
                        let _ = conn.send_datagram(packet.into());
                    }
                    continue;
                }
            },
        };
        let Some(Parcel { bytes, more }) = parcel else {
            return Ok(());
        };
        let now = standing(index, &gauge);
        if now != place {
            place = now;
            let _ = stream.set_priority(now);
        }
        // Answers and requests in this lane are small, and somebody waits for them.
        if index == BULK && bytes.len() > 4096 {
            // Should the numbers ever be wrong, it still goes on slowly.
            let latest = Instant::now() + Duration::from_millis(200);
            while gauge.crowded() && Instant::now() < latest {
                let _ = timeout(Duration::from_millis(20), gauge.room.notified()).await;
            }
        }
        if index == BULK {
            gauge.load(bytes.len());
        }
        stream
            .write_all(&bytes)
            .await
            .map_err(|e| quiet("Failed to deliver a stream.", e))?;
        // Files wait behind everything else, so nothing waits for them.
        if index != BULK {
            gauge.write(bytes.len());
        }
        guard.wrote(&bytes);
        if !guarded(index) || !gauge.protect.load(Relaxed) {
            guard.skip();
            continue;
        }
        // One group spans a steady run of small updates, which keeps parity
        // cheap. A single update on its own is covered at once.
        let now = Instant::now();
        if due.is_none() {
            since = now;
        }
        let busy = more || now - last < Duration::from_millis(30);
        last = now;
        let wait = Duration::from_millis(if busy { 18 } else { 4 });
        let most = since + Duration::from_millis(24);
        due = Some(if guard.packets() >= 12 {
            now
        } else {
            (now + wait).min(most)
        });
    }
}
/// Pass on complete messages from one stream, in order, as early as possible.
async fn reader(
    stream: RecvStream,
    index: usize,
    offset: u64,
    events: Events,
    mut parity: mpsc::Receiver<Vec<u8>>,
    gauge: Arc<Gauge>,
) -> Result<()> {
    let mut stream = stream.into_unordered();
    let most = match index {
        BULK | CAMERA => 32768 + 16,
        0 => 32768 + 16,
        SOUND => 65536,
        MIC => 4096 + 4,
        _ => MAX_FRAME,
    };
    let mut rope = Rope::new(offset, most + 16 * 1024 * 1024);
    let mut helped = 0;
    loop {
        tokio::select! {
            chunk = stream.read_chunk(256 * 1024) => {
                let chunk = chunk
                    .map_err(|e| quiet("The other device disconnected.", e))?
                    .ok_or("The other device disconnected.")?;
                rope.insert(chunk.offset, &chunk.bytes)?;
            }
            Some(packet) = parity.recv() => rope.assist(&packet),
        }
        if rope.repaired != helped {
            gauge.repaired.fetch_add(rope.repaired - helped, Relaxed);
            helped = rope.repaired;
        }
        loop {
            let ready = rope.ready();
            if ready.len() < 6 {
                break;
            }
            let len = u32::from_be_bytes(ready[2..6].try_into().unwrap()) as usize;
            let max = if index == 0 && !matches!(ready[0], 17 | 23) {
                128
            } else {
                most
            };
            if lane(ready[0], ready[1]) != Some(index) || len > max {
                note(
                    PROBLEM,
                    format_args!(
                        "Refused message kind {} for display {} with {len} bytes on lane {index}, limit {max}.",
                        ready[0],
                        ready[1] as usize + 1
                    ),
                );
                return Err("Invalid internet message.");
            }
            if ready.len() < 6 + len {
                break;
            }
            events.post(MESSAGE, &ready[..6 + len])?;
            rope.consume(6 + len);
        }
    }
}
type Parities = [Option<mpsc::Receiver<Vec<u8>>>; LANES];
async fn receive_media(
    conn: Connection,
    events: Events,
    host: bool,
    mut parity: Parities,
    gauge: Arc<Gauge>,
) -> Result<()> {
    let mut jobs = JoinSet::new();
    loop {
        tokio::select! {
            stream=conn.accept_uni()=>{
                let mut stream=stream.map_err(|e|quiet("The host disconnected.",e))?;
                let mut id=[0u8;1];
                timeout(Duration::from_secs(5),stream.read_exact(&mut id)).await
                    .map_err(|_|cause("Stream header timed out.","nothing arrived within 5 s"))?
                    .map_err(|e|cause("Missing stream header.",e))?;
                let i=id[0] as usize;
                if i==0 || i>=LANES || (host && !matches!(i,MIC|BULK|CAMERA)) {
                    note(PROBLEM,format_args!("Refused a media stream for lane {i}."));
                    return Err("Invalid media stream.");
                }
                // Each lane opens once.
                let parity=parity[i].take().ok_or_else(||cause("Invalid media stream.",format_args!("lane {i} opened twice")))?;
                jobs.spawn(reader(stream,i,1,events,parity,gauge.clone()));
            }
            done=jobs.join_next(), if !jobs.is_empty()=> {
                return done.unwrap().map_err(|e|cause("Display receiver stopped.",e))?;
            }
        }
    }
}
/// Hand parity to the lane it belongs to. Late or unknown parity is dropped.
async fn receive_parity(conn: Connection, lanes: Vec<mpsc::Sender<Vec<u8>>>) -> Result<()> {
    loop {
        let packet = conn
            .read_datagram()
            .await
            .map_err(|e| quiet("The other device disconnected.", e))?;
        if let Some(to) = packet.first().and_then(|i| lanes.get(*i as usize)) {
            let _ = to.try_send(packet.to_vec());
        }
    }
}
fn verification(conn: &Connection) -> Result<[u8; 4]> {
    let mut bytes = [0u8; 4];
    conn.export_keying_material(&mut bytes, b"EXPORTER-FluxDesk-Verification-v1", ALPN)
        .map_err(|e| cause("Session verification unavailable.", format_args!("{e:?}")))?;
    Ok(bytes)
}
async fn pump(
    session: Session,
    host: bool,
    events: Events,
    channels: [Receiver; LANES],
    gauge: Arc<Gauge>,
) -> Result<()> {
    let (conn, control, recv) = session;
    let _ = control.set_priority(8);
    events.post(CONNECTED, &verification(&conn)?)?;
    let mut tasks = JoinSet::new();
    let mut lanes = channels.into_iter();
    let (to, from): (Vec<_>, Vec<_>) = (0..LANES).map(|_| mpsc::channel(64)).unzip();
    let mut parity: Parities = from
        .into_iter()
        .map(Some)
        .collect::<Vec<_>>()
        .try_into()
        .ok()
        .unwrap();
    // The viewer opened this stream with the 16 bytes of its invitation.
    let (wrote, read) = if host { (0, 16) } else { (16, 0) };
    tasks.spawn(writer(
        control,
        lanes.next().unwrap(),
        None,
        conn.clone(),
        0,
        wrote,
        gauge.clone(),
    ));
    tasks.spawn(reader(
        recv,
        0,
        read,
        events,
        parity[0].take().unwrap(),
        gauge.clone(),
    ));
    tasks.spawn(receive_parity(conn.clone(), to));
    tasks.spawn(receive_media(
        conn.clone(),
        events,
        host,
        parity,
        gauge.clone(),
    ));
    for (i, mut rx) in lanes.enumerate() {
        let index = i + 1;
        if !host && !matches!(index, MIC | BULK | CAMERA) {
            continue;
        }
        let (c, gauge) = (conn.clone(), gauge.clone());
        tasks.spawn(async move {
            // Open media streams lazily. QUIC retransmission for one
            // screen never blocks delivery on the interaction stream.
            let Some(first) = rx.recv().await else {
                return Ok(());
            };
            let mut s = c
                .open_uni()
                .await
                .map_err(|e| cause("Could not open a media stream.", e))?;
            let _ = s.set_priority(standing(index, &gauge));
            s.write_all(&[index as u8])
                .await
                .map_err(|e| quiet("Media channel failed.", e))?;
            writer(s, rx, Some(first), c, index, 1, gauge).await
        });
    }
    let mut tick = interval(Duration::from_millis(500));
    loop {
        tokio::select! {
            _=tick.tick()=>{
                let paths=conn.paths();
                if let Some(p)=paths.iter().find(|p|p.is_selected()) {
                    let rtt=p.rtt().as_millis().clamp(1,65535) as u16;
                    let [a,b]=rtt.to_be_bytes();
                    events.post(ROUTE,&[u8::from(p.is_ip()),a,b])?;
                }
            }
            _=conn.closed()=>return Err("The other device disconnected."),
            done=tasks.join_next()=>return done.unwrap().map_err(|e|cause("Transport worker stopped.",e))?,
        }
    }
}
/// The relays this connection may use, and whether it must use one.
fn directory(
    host: bool,
    ticket: &mut Vec<u8>,
    options: i32,
    saved: bool,
) -> Result<(Directory, bool)> {
    let relay_only = env::var("FLUXDESK_RELAY_ONLY").as_deref() == Ok("1");
    let custom = env::var_os("FLUXDESK_RELAY_URL")
        .map(|v| v.into_string().map_err(|_| "Invalid configured relay URL."))
        .transpose()?;
    let permitted = Directory::permitted(custom.as_deref(), options)?;
    if saved {
        // A saved host can move between networks and home relays. Keep
        // the whole locally approved directory available to iroh.
        ticket[48] = permitted.entries.first().map_or(LOCAL_ONLY, |(id, _)| *id);
    }
    let dir = permitted.select(host, options & 1 != 0, relay_only, ticket)?;
    Ok((dir, relay_only))
}
async fn establish(
    host: bool,
    mut ticket: Vec<u8>,
    options: i32,
    events: Events,
    paired: Option<Pairing>,
    gauge: &Arc<Gauge>,
    checks: &mut Checks,
) -> Result<(Endpoint, Session)> {
    let automatic = options & 1 != 0;
    let (dir, relay_only) = directory(host, &mut ticket, options, paired.is_some())?;
    let ep = endpoint(host, &dir, relay_only, paired.as_ref(), gauge).await?;
    if host && paired.is_some() {
        let relays: Vec<_> = dir.entries.iter().map(|(_, url)| url.clone()).collect();
        let nearby = async {
            // With one relay there is nothing to choose.
            if relays.len() < 2 {
                return std::future::pending().await;
            }
            routes::stay_near(&ep, &relays, |url, trip| {
                note(
                    DETAIL,
                    format_args!("The nearest relay is {url}, {} ms away.", trip.as_millis()),
                )
            })
            .await
        };
        let session = tokio::select! {
            session = accept(&ep, &ticket[..16], paired.as_ref(), checks) => session?,
            never = nearby => match never {},
        };
        events.post(AUTHENTICATED_PEER, session.0.remote_id().as_bytes())?;
        return Ok((ep, session));
    }
    // Only the host needs a confirmed home relay to advertise. The viewer
    // already has the host's relay and can dial while its own endpoint starts.
    let mut relay_ready = false;
    if host && !dir.entries.is_empty() {
        let can_fall_back =
            automatic && !relay_only && ep.addr().ip_addrs().any(|at| places::direct(at.ip()));
        let wait = Duration::from_secs(if can_fall_back { 8 } else { 18 });
        relay_ready = timeout(wait, ep.online()).await.is_ok();
        if !relay_ready {
            note(
                if automatic && !relay_only {
                    NOTE
                } else {
                    PROBLEM
                },
                format_args!(
                    "No relay of {} answered within {} s.",
                    dir.entries.len(),
                    wait.as_secs()
                ),
            );
        }
        if !relay_ready && !(automatic && !relay_only) {
            return Err(
                "Could not connect over the internet. Check your connection and try again.",
            );
        }
    }
    let session = if host {
        let addr = ep.addr();
        if automatic && !relay_only {
            for named in places::offered(addr.ip_addrs().copied(), places::outside()) {
                ticket.extend_from_slice(&named);
            }
        }
        ticket[48] = if let Some(url) = addr.relay_urls().next().filter(|_| relay_ready) {
            dir.entries
                .iter()
                .find(|(_, r)| r == url)
                .map(|(id, _)| *id)
                .ok_or_else(|| cause("Unrecognized relay. Update FluxDesk on both devices.", url))?
        } else if ticket.len() > TICKET {
            LOCAL_ONLY
        } else {
            note(
                PROBLEM,
                format_args!("Neither a relay nor a private network address is available."),
            );
            return Err(
                "No connection available. Join a network and try again, or choose a local network in Share.",
            );
        };
        ticket[16..48].copy_from_slice(ep.id().as_bytes());
        events.post(INVITE, &ticket)?;
        accept(&ep, &ticket[..16], None, checks).await?
    } else {
        dial(
            &ep,
            &dir,
            &ticket,
            if paired.is_some() { SAVED } else { ALPN },
        )
        .await?
    };
    Ok((ep, session))
}

/// Waits are precise while one of these exists. Windows otherwise rounds them up
/// to almost 16 ms, and QUIC spaces packets a millisecond or two apart.
struct Prompt;
static PROMPT: AtomicUsize = AtomicUsize::new(0);
#[cfg(windows)]
#[link(name = "winmm")]
unsafe extern "system" {
    fn timeBeginPeriod(milliseconds: u32) -> u32;
    fn timeEndPeriod(milliseconds: u32) -> u32;
}
#[cfg(windows)]
#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetCurrentProcess() -> isize;
    fn GetCurrentThread() -> isize;
    fn SetProcessInformation(process: isize, class: i32, info: *const u32, size: u32) -> i32;
    fn SetThreadPriority(thread: isize, priority: i32) -> i32;
}
impl Prompt {
    fn start() -> Self {
        let first = PROMPT.fetch_add(1, Relaxed) == 0;
        #[cfg(windows)]
        unsafe {
            // A host is usually minimized. Windows 11 then goes back to slow
            // timers and slow processors unless it is told that this matters.
            // Windows 10 knows only the second of these two settings.
            if first && !throttling(5) {
                throttling(1);
            }
            timeBeginPeriod(1);
        }
        let _ = first;
        Self
    }
}
impl Drop for Prompt {
    fn drop(&mut self) {
        let last = PROMPT.fetch_sub(1, Relaxed) == 1;
        #[cfg(windows)]
        unsafe {
            timeEndPeriod(1);
            if last {
                throttling(0);
            }
        }
        let _ = last;
    }
}
/// Turn these kinds of power saving off for the process. The rest is up to
/// Windows again.
#[cfg(windows)]
unsafe fn throttling(off: u32) -> bool {
    const POWER_THROTTLING: i32 = 4;
    let state = [1u32, off, 0];
    unsafe { SetProcessInformation(GetCurrentProcess(), POWER_THROTTLING, state.as_ptr(), 12) != 0 }
}
/// Run this thread ahead of ordinary work. It does little at a time, and a
/// computer that is busy compiling should still answer at once.
fn urgent() {
    #[cfg(windows)]
    unsafe {
        SetThreadPriority(GetCurrentThread(), 2);
    }
}
/// Keep waits precise while a display is shared without QUIC. Call it with one
/// and later, from any thread, with zero.
#[unsafe(no_mangle)]
pub extern "C" fn fx_prompt(on: i32) {
    if on != 0 {
        std::mem::forget(Prompt::start());
    } else {
        drop(Prompt);
    }
}

async fn run(
    host: bool,
    ticket: Vec<u8>,
    options: i32,
    events: Events,
    lanes: [Receiver; LANES],
    mut cancel: oneshot::Receiver<bool>,
    paired: Option<Pairing>,
    gauge: Arc<Gauge>,
    adopted: Option<Session>,
) -> Result<()> {
    let group = host && paired.is_none() && adopted.is_none() && options & GROUP != 0;
    let came_after = adopted.is_some();
    let key = if group {
        ticket[..16].to_vec()
    } else {
        Vec::new()
    };
    // A viewer who came with the same invitation as an earlier one is already
    // connected, through the endpoint of that earlier session.
    let mut checks = Checks::new();
    let (ep, session) = match adopted {
        Some(session) => (None, session),
        None => tokio::select! {
            biased;
            _ = &mut cancel => return Ok(()),
            session = establish(host,ticket,options,events,paired,&gauge,&mut checks) => {
                let (ep, session) = session?;
                (Some(ep), session)
            }
        },
    };
    // Only one viewer comes with this invitation, so the other checks end.
    if !group {
        checks.abort_all();
    }
    let followers = Followers::default();
    let admitting = async {
        match &ep {
            Some(ep) if group => admit(ep, &key, events, &followers, &mut checks).await,
            _ => std::future::pending::<()>().await,
        }
    };
    let connection = session.0.clone();
    // A session that starts through a relay moves to a direct path as soon as
    // there is one. An endpoint without sockets of its own may only use relays.
    let seeking = async {
        match &ep {
            Some(ep) if !ep.bound_sockets().is_empty() => {
                routes::seek_direct(ep, &connection, routes::open_router).await
            }
            _ => std::future::pending().await,
        }
    };
    // Only while connected. A saved host may listen all day on battery.
    let _prompt = Prompt::start();
    let mut reason = ENDED;
    let result = tokio::select! {
        biased;
        returning = cancel => {
            if returning == Ok(true) {
                reason = RETURNING;
            }
            Ok(())
        }
        result = pump(session,host,events,lanes,gauge) => result,
        _ = admitting => Ok(()),
        never = seeking => match never {},
    };
    // Viewers who came after this one, waiting or adopted, end with it.
    for (guest, follower) in followers
        .into_inner()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
    {
        turn_away(guest, ENDED);
        follower.close(0u32.into(), ENDED);
    }
    // A host turned this viewer away. Nothing was lost, and there is nothing
    // to come back to.
    let mut refused = None;
    if result.is_err() {
        let reason = connection.close_reason();
        refused = match &reason {
            Some(ConnectionError::ApplicationClosed(close)) if close.reason == FULL => {
                Some(FULL_TEXT)
            }
            Some(ConnectionError::ApplicationClosed(close)) if close.reason == BUSY => {
                Some(BUSY_TEXT)
            }
            _ => None,
        };
        if refused.is_some() {
            note(
                NOTE,
                format_args!("The host could not take this viewer now."),
            );
        } else {
            let parting = match &reason {
                Some(ConnectionError::ApplicationClosed(close)) => {
                    u8::from(close.reason == RETURNING)
                }
                // The session that admitted this viewer ended, and this one with it.
                Some(ConnectionError::LocallyClosed) if came_after => 0,
                _ => 2,
            };
            // Lost means a timeout or a reset, and the cause says which.
            match reason {
                Some(reason) => note(
                    if parting == 2 { PROBLEM } else { NOTE },
                    format_args!("The connection closed: {reason}."),
                ),
                None => note(
                    PROBLEM,
                    format_args!("The session stopped while its connection was still open."),
                ),
            }
            let _ = events.post(PARTING, &[parting]);
        }
    }
    // Give QUIC a bounded interval to flush CONNECTION_CLOSE before the
    // runtime exits, including when the host declines an invitation.
    connection.close(0u32.into(), reason);
    drop(connection);
    if let Some(ep) = ep {
        let _ = timeout(Duration::from_millis(250), ep.close()).await;
        routes::closed().await;
    }
    if let Some(text) = refused {
        return Err(text);
    }
    result
}

/// The caller passes a ticket and a callback valid until fx_close returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_open_v3(
    host: i32,
    ticket: *const u8,
    len: usize,
    options: i32,
    user: usize,
    callback: Callback,
) -> *mut Net {
    if !(0..=15).contains(&options)
        || (host == 0 && options & GROUP != 0)
        || !(TICKET..=MAX_TICKET).contains(&len)
        || !places::whole(len - TICKET)
        || (host != 0 && len != TICKET)
    {
        return std::ptr::null_mut();
    }
    let ticket = unsafe { slice::from_raw_parts(ticket, len) }.to_vec();
    let events = Events { user, callback };
    launch(host != 0, ticket, options, events, None, None)
}

/// A host session for a viewer from a GUEST event, with a callback valid
/// until fx_close returns. It ends with the session that admitted the viewer.
/// Null if the viewer has gone or waited too long.
#[unsafe(no_mangle)]
pub extern "C" fn fx_adopt(guest: u64, user: usize, callback: Callback) -> *mut Net {
    let waiting = guests().remove(&guest);
    let Some(guest) = waiting else {
        return std::ptr::null_mut();
    };
    launch(
        true,
        Vec::new(),
        0,
        Events { user, callback },
        None,
        Some(guest),
    )
}

/// Turn away a viewer from a GUEST event: when `full` is nonzero because there
/// is no place for them, otherwise because the session ends.
#[unsafe(no_mangle)]
pub extern "C" fn fx_turn_away(guest: u64, full: i32) {
    turn_away(guest, if full != 0 { FULL } else { ENDED });
}

/// A listening host supplies the public keys it trusts, which can be none if
/// fx_allow adds them later. A viewer supplies one host key and up to eight
/// already filtered routes that need no relay, as in places.rs.
/// The seed is always local and never part of a message or invitation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_open_saved(
    port: u16,
    seed: *const [u8; 32],
    peers: *const u8,
    len: usize,
    options: i32,
    user: usize,
    callback: Callback,
) -> *mut Net {
    let host = port != 0;
    if seed.is_null()
        || peers.is_null()
        || !matches!(options, 1 | 3 | 5)
        || (host && (port < 1024 || len > KNOWN * 32 || len % 32 != 0))
        || (!host && (len < 32 || !places::whole(len - 32)))
    {
        return std::ptr::null_mut();
    }
    let bytes = unsafe { slice::from_raw_parts(peers, len) };
    let mut allowed = Vec::new();
    let mut ticket = vec![0; TICKET];
    if host {
        allowed = guest_list(bytes);
        if allowed.is_empty() && len != 0 {
            return std::ptr::null_mut();
        }
    } else {
        ticket = saved_ticket(bytes);
    }
    let identity = SecretKey::from_bytes(unsafe { &*seed });
    let keys = Pairing {
        identity,
        allowed: Arc::new(Mutex::new(allowed)),
        port,
    };
    launch(
        host,
        ticket,
        options,
        Events { user, callback },
        Some(keys),
        None,
    )
}

/// Replace whom a listening saved host lets in, without giving up its place.
/// A visit that has begun is not affected.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_allow(net: *const Net, keys: *const u8, len: usize) {
    if net.is_null() || keys.is_null() || len > KNOWN * 32 || len % 32 != 0 {
        return;
    }
    let Some(allowed) = (unsafe { &(*net).allowed }) else {
        return;
    };
    let keys = guest_list(unsafe { slice::from_raw_parts(keys, len) });
    *allowed.lock().unwrap_or_else(|poisoned| poisoned.into_inner()) = keys;
}

/// Ask whether a saved host would accept this viewer, without starting a
/// session. The arguments match a viewer's fx_open_saved. Blocks the calling
/// thread for up to eight seconds, or until `cancel` is no longer zero.
/// Returns 1 if it would, 2 if it no longer allows this viewer and otherwise 0.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_probe(
    seed: *const [u8; 32],
    peer: *const u8,
    len: usize,
    options: i32,
    cancel: *const AtomicU8,
) -> i32 {
    if seed.is_null()
        || peer.is_null()
        || cancel.is_null()
        || !matches!(options, 1 | 3 | 5)
        || len < 32
        || !places::whole(len - 32)
    {
        return SILENT;
    }
    let ticket = saved_ticket(unsafe { slice::from_raw_parts(peer, len) });
    let cancel = unsafe { &*cancel };
    let keys = Pairing {
        identity: SecretKey::from_bytes(unsafe { &*seed }),
        allowed: Allowed::default(),
        port: 0,
    };
    let Ok(rt) = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    else {
        return SILENT;
    };
    let answer = rt.block_on(async {
        let mut tick = interval(Duration::from_millis(25));
        let stopped = async {
            while cancel.load(Relaxed) == 0 {
                tick.tick().await;
            }
        };
        tokio::select! {
            biased;
            _ = stopped => SILENT,
            answer = probe(ticket, options, keys) => answer.unwrap_or(SILENT),
        }
    });
    rt.shutdown_timeout(Duration::from_millis(100));
    answer
}

/// A dial ticket from a host key, followed by its filtered routes.
fn saved_ticket(peer: &[u8]) -> Vec<u8> {
    let mut ticket = vec![0; TICKET];
    ticket[16..48].copy_from_slice(&peer[..32]);
    ticket.extend_from_slice(&peer[32..]);
    ticket
}

fn launch(
    host: bool,
    ticket: Vec<u8>,
    options: i32,
    events: Events,
    paired: Option<Pairing>,
    adopted: Option<Guest>,
) -> *mut Net {
    let (cancel, stop) = oneshot::channel();
    let (tx, rx): (Vec<_>, Vec<_>) = (0..LANES)
        .map(|i| {
            mpsc::channel(match i {
                0 => 256,
                MIC => 4,
                BULK => 48,
                CAMERA => 3,
                SOUND => 12,
                // A display sends many small updates, paced by the gauge.
                _ => 512,
            })
        })
        .unzip();
    let lanes: [Receiver; LANES] = rx.try_into().ok().unwrap();
    // A viewer admitted after another keeps the measure of its own connection.
    let (adopted, gauge) = match adopted {
        Some((session, gauge)) => (Some(session), gauge),
        None => (None, Gauge::new()),
    };
    let shared = gauge.clone();
    let allowed = paired.as_ref().filter(|_| host).map(|keys| keys.allowed.clone());
    let worker = thread::Builder::new()
        .name("FluxDesk QUIC".into())
        .spawn(move || {
            urgent();
            // What this thread notes belongs to that session.
            OWNER.set(events.user);
            let rt = match tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
            {
                Ok(rt) => rt,
                Err(error) => {
                    let _ = events.post(
                        ERROR,
                        cause("Could not start the connection runtime.", error).as_bytes(),
                    );
                    return;
                }
            };
            if let Err(error) = rt.block_on(run(
                host, ticket, options, events, lanes, stop, paired, shared, adopted,
            )) {
                let _ = events.post(ERROR, error.as_bytes());
            }
            rt.shutdown_timeout(Duration::from_millis(100));
        });
    let Ok(thread) = worker else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Net {
        cancel,
        thread,
        queue: tx.try_into().ok().unwrap(),
        gauge,
        allowed,
    }))
}

/// Queue the header and payload directly into one owned packet. Both slices
/// must remain readable until this call returns. No pointers are retained.
/// `more` says that the next message on this lane follows immediately.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_send_parts(
    net: *const Net,
    kind: u8,
    id: u8,
    more: i32,
    prefix: *const u8,
    prefix_len: usize,
    data: *const u8,
    len: usize,
) -> i32 {
    let Some(i) = lane(kind, id) else { return 0 };
    let net = unsafe { &*net };
    if prefix_len > MAX_FRAME || len > MAX_FRAME - prefix_len {
        return 0;
    }
    // Reserve interaction capacity for key/button edges, releases and ACKs.
    // An absolute pointer move is superseded by the next move or click. The
    // caller adds a relative one that finds no room to the one after it.
    if kind == 5 && len == 9 && matches!(unsafe { *data }, 0 | 0x40) && net.queue[i].capacity() < 32
    {
        return 0;
    }
    let permit = match net.queue[i].try_reserve() {
        Ok(slot) => slot,
        Err(mpsc::error::TrySendError::Full(_)) => return 0,
        Err(mpsc::error::TrySendError::Closed(_)) => return -1,
    };
    let size = prefix_len + len;
    let mut packet = Vec::with_capacity(6 + size);
    packet.extend_from_slice(&[kind, id]);
    packet.extend_from_slice(&(size as u32).to_be_bytes());
    if prefix_len > 0 {
        packet.extend_from_slice(unsafe { slice::from_raw_parts(prefix, prefix_len) });
    }
    if len > 0 {
        packet.extend_from_slice(unsafe { slice::from_raw_parts(data, len) });
    }
    if i != BULK {
        net.gauge.accept(packet.len());
    }
    permit.send(Parcel {
        bytes: packet,
        more: more != 0,
    });
    1
}

/// The other side announced that it understands parity.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_protect(net: *const Net) {
    unsafe { &*net }.gauge.protect.store(true, Relaxed);
}

/// Somebody works on this display now, or on none of them if it is negative.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_focus(gauge: *const Gauge, display: i32) {
    unsafe { &*gauge }.focus.store(display, Relaxed);
}

/// A handle to the live numbers. It stays valid after fx_close, so another
/// thread can keep reading until it calls fx_gauge_free.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_gauge(net: *const Net) -> *const Gauge {
    Arc::into_raw(unsafe { &*net }.gauge.clone())
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_gauge_read(gauge: *const Gauge, state: *mut State) {
    unsafe { *state = (*gauge).state() };
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_gauge_free(gauge: *const Gauge) {
    drop(unsafe { Arc::from_raw(gauge) });
}

/// Called exactly once, on the owner's thread, after the final fx_send_parts.
/// `returning` tells the other side to expect this computer back soon.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_close(net: *mut Net, returning: i32) {
    if net.is_null() {
        return;
    }
    let Net {
        cancel,
        thread,
        queue,
        gauge: _,
        allowed: _,
    } = *unsafe { Box::from_raw(net) };
    let _ = cancel.send(returning != 0);
    let _ = thread.join();
    drop(queue);
}

#[cfg(test)]
mod tests {
    use super::*;

    /// One admission with checks of its own, which end with it.
    async fn accept_once(ep: &Endpoint, key: &[u8], paired: Option<&Pairing>) -> Result<Session> {
        let mut checks = Checks::new();
        accept(ep, key, paired, &mut checks).await
    }
    use std::sync::Mutex;

    #[test]
    fn saved_dial_includes_alternate_approved_relays() {
        let dir =
            Directory::configured(Some("https://one.example,https://two.example"), true).unwrap();
        let addr = EndpointAddr::new(SecretKey::from_bytes(&[1; 32]).public());
        let saved = relay_routes(addr.clone(), &dir, 128, true).unwrap();
        assert_eq!(saved.relay_urls().count(), 2);
        let invite = relay_routes(addr, &dir, 128, false).unwrap();
        assert_eq!(invite.relay_urls().count(), 1);
    }

    #[test]
    fn relay_selection_is_local_and_exclusive() {
        let off = || Directory::configured(None, false).unwrap();
        let public = || Directory::configured(None, true).unwrap();
        let private = || Directory::configured(Some("https://relay.example.org"), true).unwrap();
        let mut ticket = vec![0; TICKET];
        for custom in [None, Some("https://relay.example.org")] {
            let locked = Directory::permitted(custom, 7).unwrap();
            assert!(locked.entries.is_empty());
            assert!(locked.select(true, false, false, &mut ticket).is_err());
        }
        assert!(matches!(
            off().select(true, true, false, &mut ticket).unwrap().mode,
            RelayMode::Disabled
        ));
        assert!(off().select(true, false, false, &mut ticket).is_err());
        assert!(off().select(true, true, true, &mut ticket).is_err());
        assert!(off().select(false, false, false, &mut ticket).is_err());
        assert!(private().select(false, false, false, &mut ticket).is_err());
        assert!(public().select(false, false, false, &mut ticket).is_ok());
        assert_eq!(public().entries.len(), 4);
        ticket[48] = 128;
        assert!(public().select(false, false, false, &mut ticket).is_err());
        assert_eq!(
            private()
                .select(false, false, true, &mut ticket)
                .unwrap()
                .entries
                .len(),
            1
        );
        ticket.extend_from_slice(&[192, 168, 1, 1, 20, 30]);
        assert!(matches!(
            off().select(false, false, false, &mut ticket).unwrap().mode,
            RelayMode::Disabled
        ));
        assert_eq!(ticket[48], LOCAL_ONLY);
        assert!(matches!(
            public()
                .select(false, false, false, &mut ticket)
                .unwrap()
                .mode,
            RelayMode::Disabled
        ));
        assert!(public().select(false, false, true, &mut ticket).is_err());
        for bad in [
            "",
            "http://relay.test",
            "https://u:p@relay.test",
            "https://relay.test/path",
            "https://relay.test?q=1",
            "https://relay.test,",
            &["https://relay.test"; 9].join(","),
        ] {
            assert!(Directory::configured(Some(bad), true).is_err());
        }
    }

    #[tokio::test(flavor = "current_thread")]
    async fn direct_endpoint_has_no_relay() {
        let ep = endpoint(true, &Directory::disabled(), false, None, &Gauge::new())
            .await
            .unwrap();
        assert!(ep.addr().relay_urls().next().is_none());
        assert!(ep.addr().ip_addrs().next().is_some());
        ep.close().await;
    }

    #[tokio::test(flavor = "current_thread")]
    async fn a_slow_peer_does_not_delay_the_first_valid_invitation() {
        let local = Directory::disabled();
        let server = endpoint(true, &local, false, None, &Gauge::new())
            .await
            .unwrap();
        let slow = endpoint(false, &local, false, None, &Gauge::new())
            .await
            .unwrap();
        let viewer = endpoint(false, &local, false, None, &Gauge::new())
            .await
            .unwrap();
        let addr = server.addr();
        let (_slow, session) = timeout(Duration::from_secs(4), async {
            let (accepted, clients) = tokio::join!(accept_once(&server, &[9; 16], None), async {
                let stalled = slow.connect(addr.clone(), ALPN).await.unwrap();
                let conn = viewer.connect(addr, ALPN).await.unwrap();
                let (mut stream, recv) = conn.open_bi().await.unwrap();
                stream.write_all(&[9; 16]).await.unwrap();
                (stalled, conn, stream, recv)
            });
            (clients, accepted.unwrap())
        })
        .await
        .unwrap();
        assert_eq!(session.0.remote_id(), viewer.id());
    }

    #[tokio::test]
    async fn saved_host_recovers_when_the_original_port_is_occupied() {
        use std::net::{Ipv4Addr, UdpSocket};
        let (occupied, port) = (49152..=65535u16)
            .find_map(|port| {
                let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, port)).ok()?;
                UdpSocket::bind((Ipv4Addr::UNSPECIFIED, alternate_port(port)?)).ok()?;
                Some((socket, port))
            })
            .unwrap();
        let grant = Pairing {
            identity: SecretKey::generate(),
            allowed: Allowed::default(),
            port,
        };
        let server = endpoint(
            true,
            &Directory::disabled(),
            false,
            Some(&grant),
            &Gauge::new(),
        )
        .await
        .unwrap();
        assert!(
            server
                .bound_sockets()
                .iter()
                .any(|s| s.is_ipv4() && Some(s.port()) == alternate_port(port))
        );
        drop(occupied);
        server.close().await;
    }

    #[tokio::test(flavor = "current_thread")]
    async fn saved_host_ignores_an_unapproved_identity() {
        let approved = SecretKey::generate();
        let grant = Pairing {
            identity: SecretKey::generate(),
            allowed: Arc::new(Mutex::new(vec![approved.public()])),
            port: 0,
        };
        let server = endpoint(
            true,
            &Directory::disabled(),
            false,
            Some(&grant),
            &Gauge::new(),
        )
        .await
        .unwrap();
        let addr = server.addr();
        let connect = |secret: SecretKey| {
            let address = addr.clone();
            async move {
                let client = Endpoint::builder(presets::Minimal)
                    .secret_key(secret)
                    .relay_mode(RelayMode::Disabled)
                    .bind()
                    .await
                    .unwrap();
                let connection = client.connect(address, SAVED).await.unwrap();
                (client, connection)
            }
        };
        timeout(Duration::from_secs(10), async {
            let (accepted, _) = tokio::join!(accept_once(&server, &[0; 16], Some(&grant)), async {
                let (_other, untrusted) = connect(SecretKey::generate()).await;
                untrusted.closed().await;
                let (_client, trusted) = connect(approved.clone()).await;
                let (mut send, _recv) = trusted.open_bi().await.unwrap();
                send.write_all(&[0; 16]).await.unwrap();
                send.finish().unwrap();
                let _ = send.stopped().await;
            });
            assert_eq!(accepted.unwrap().0.remote_id(), approved.public());
        })
        .await
        .unwrap();
        server.close().await;
    }

    // The person allows or removes a device while the host waits.
    #[tokio::test(flavor = "current_thread")]
    async fn who_may_come_in_can_change_while_a_host_listens() {
        let local = Directory::disabled();
        let friend = SecretKey::from_bytes(&[3; 32]);
        let keys = Pairing {
            identity: SecretKey::from_bytes(&[4; 32]),
            allowed: Allowed::default(),
            port: 0,
        };
        let server = endpoint(true, &local, false, Some(&keys), &Gauge::new()).await.unwrap();
        let port = server.bound_sockets().iter().find(|a| a.is_ipv4()).unwrap().port();
        let ask_once = async || {
            let mut ticket = saved_ticket(server.id().as_bytes());
            ticket[48] = LOCAL_ONLY;
            ticket.extend_from_slice(&places::pack(([127, 0, 0, 1], port).into()));
            let viewer = Pairing { identity: friend.clone(), allowed: Allowed::default(), port: 0 };
            let client = endpoint(false, &local, false, Some(&viewer), &Gauge::new()).await.unwrap();
            tokio::select! {
                _ = accept_once(&server, &[0; 16], Some(&keys)) => panic!("a check became a session"),
                answer = ask(&client, &local, &ticket) => answer,
            }
        };
        timeout(Duration::from_secs(10), async {
            assert_eq!(ask_once().await, REVOKED);
            *keys.allowed.lock().unwrap() = guest_list(friend.public().as_bytes());
            assert_eq!(ask_once().await, READY);
            keys.allowed.lock().unwrap().clear();
            assert_eq!(ask_once().await, REVOKED);
        })
        .await
        .unwrap();
    }

    // Approved, removed and closed. The host keeps listening after each check,
    // so a real connection still gets through afterwards.
    #[tokio::test(flavor = "current_thread")]
    async fn a_presence_check_leaves_the_listener_alone() {
        let local = Directory::disabled();
        let viewer = || Pairing {
            identity: SecretKey::from_bytes(&[3; 32]),
            allowed: Allowed::default(),
            port: 0,
        };
        let host = |friend: SecretKey| Pairing {
            identity: SecretKey::from_bytes(&[4; 32]),
            allowed: Arc::new(Mutex::new(vec![friend.public()])),
            port: 0,
        };
        for (grant, expected) in [
            (host(SecretKey::from_bytes(&[3; 32])), READY),
            (host(SecretKey::generate()), REVOKED),
        ] {
            let server = endpoint(true, &local, false, Some(&grant), &Gauge::new())
                .await
                .unwrap();
            let client = endpoint(false, &local, false, Some(&viewer()), &Gauge::new())
                .await
                .unwrap();
            let mut ticket = saved_ticket(server.id().as_bytes());
            ticket[48] = LOCAL_ONLY;
            let port = server.bound_sockets().iter().find(|a| a.is_ipv4()).unwrap().port();
            ticket.extend_from_slice(&places::pack(([127, 0, 0, 1], port).into()));
            timeout(Duration::from_secs(10), async {
                tokio::select! {
                    _ = accept_once(&server, &[0; 16], Some(&grant)) => panic!("a check became a session"),
                    _ = async {
                        for _ in 0..3 {
                            assert_eq!(ask(&client, &local, &ticket).await, expected);
                        }
                    } => {}
                }
                if expected == READY {
                    let (session, visit) = tokio::join!(
                        accept_once(&server, &[0; 16], Some(&grant)),
                        dial(&client, &local, &ticket, SAVED)
                    );
                    assert_eq!(session.unwrap().0.remote_id(), client.id());
                    drop(visit);
                }
            })
            .await
            .unwrap();
            server.close().await;
            let gone = timeout(Duration::from_secs(2), ask(&client, &local, &ticket)).await;
            assert_eq!(gone.unwrap_or(SILENT), SILENT);
            client.close().await;
        }
    }

    static DELIVERED: Mutex<Vec<(usize, Vec<u8>)>> = Mutex::new(Vec::new());
    extern "C" fn record(user: usize, kind: u32, data: *const u8, len: usize) -> i32 {
        if kind == MESSAGE {
            let message = unsafe { slice::from_raw_parts(data, len) }.to_vec();
            DELIVERED.lock().unwrap().push((user, message));
        }
        1
    }

    #[tokio::test(flavor = "current_thread")]
    async fn duplex_media_over_loopback_quic() {
        async fn local(host: bool) -> Endpoint {
            Endpoint::builder(presets::Minimal)
                .transport_config(transport_config(host, &Gauge::new()))
                .alpns(vec![ALPN.to_vec()])
                .clear_ip_transports()
                .bind_addr("127.0.0.1:0")
                .unwrap()
                .bind()
                .await
                .unwrap()
        }
        fn channels() -> (Vec<Sender>, [Receiver; LANES]) {
            let (tx, rx): (Vec<_>, Vec<_>) = (0..LANES).map(|_| mpsc::channel(4)).unzip();
            (tx, rx.try_into().unwrap())
        }
        timeout(Duration::from_secs(10),async {
            let server=local(true).await;
            let client=local(false).await;
            let (host,viewer)=tokio::join!(accept_once(&server, &[7;16], None), async {
                let conn=client.connect(server.addr(),ALPN).await.unwrap();
                let (mut send,recv)=conn.open_bi().await.unwrap();
                send.write_all(&[7;16]).await.unwrap();
                (conn,send,recv)
            });
            let (h,hr)=channels();
            let (v,vr)=channels();
            let mut expected=Vec::new();
            for (peer,kind,id) in [(0,18,0),(1,18,0),(0,19,0),(1,19,0),(0,17,0),(1,17,0),(0,15,0),(1,15,0),(0,16,0),(1,16,0),(1,9,0),(1,3,0),(1,3,4),(1,3,30)] {
                let size: u32 = if kind >= 17 {32768+16} else {2};
                let mut packet=vec![kind,id];
                packet.extend_from_slice(&size.to_be_bytes());
                packet.extend_from_slice(&[peer,99]);
                packet.resize(6+size as usize,42);
                let sender=if peer==0 {&v} else {&h};
                sender[lane(kind,id).unwrap()].try_send(Parcel { bytes: packet.clone(), more: false }).unwrap();
                expected.push((peer as usize,packet));
            }
            tokio::select! {
                result=pump(host.unwrap(),true,Events{user:0,callback:record},hr,Gauge::new())=>panic!("host stopped: {result:?}"),
                result=pump(viewer,false,Events{user:1,callback:record},vr,Gauge::new())=>panic!("viewer stopped: {result:?}"),
                _=async {
                    while DELIVERED.lock().unwrap().len()<expected.len() {
                        tokio::time::sleep(Duration::from_millis(5)).await;
                    }
                } => {}
            }
            let mut received=std::mem::take(&mut *DELIVERED.lock().unwrap());
            received.sort();expected.sort();assert_eq!(received,expected);
        }).await.unwrap();
    }

    #[test]
    fn separate_streams_and_legacy_ids() {
        let mut used = [false; LANES];
        assert_eq!(lane(24, 0), Some(SOUND));
        for (kind, id, expected) in [(1, 0, 0), (9, 0, 5), (15, 0, 6)] {
            assert_eq!(lane(kind, id), Some(expected));
            used[expected] = true;
        }
        for id in 0..DISPLAYS as u8 {
            let index = lane(3, id).unwrap();
            assert!(!used[index]);
            if id < 4 {
                assert_eq!(index, id as usize + 1);
            }
            used[index] = true;
        }
        assert_eq!(lane(16, 0), Some(0));
        assert_eq!(lane(17, 0), Some(0));
        assert_eq!(lane(17, 1), None);
        assert_eq!(lane(18, 0), Some(BULK));
        assert_eq!(lane(19, 0), Some(CAMERA));
        for kind in [20, 21, 22, 23, 25, 27, 31] {
            assert_eq!(lane(kind, 0), Some(0));
            assert_eq!(lane(kind, 1), None);
        }
        assert_eq!(lane(26, 3), Some(0));
        // Who uses a display comes for any display, on the control lane.
        assert_eq!(lane(32, 0), Some(0));
        assert_eq!(lane(32, 3), Some(0));
        assert_eq!(lane(32, DISPLAYS as u8), None);
        assert_eq!(lane(33, 0), Some(CAMERA));
        assert_eq!(lane(33, 1), None);
        assert_eq!(lane(34, 0), Some(0));
        assert_eq!(lane(35, 0), None);
        assert_eq!(lane(18, 1), None);
        assert_eq!(lane(15, 1), None);
        assert_eq!(lane(3, DISPLAYS as u8), None);
    }
}
