//! SSH through FluxDesk: a saved computer is reached the way its desktop is,
//! without an open port or a public address. The host's door leads to two
//! places and nowhere else: its own SSH server, which still asks who comes,
//! and the terminal, files and ports that FluxDesk offers by itself, see
//! host.rs. Someone there allows each device one, both or none of them.
//!
//! A relay keeps one connection per identity, so the door has an identity
//! apart from the one that shares the desktop. Visitors come with a new
//! identity each time and prove that they are a saved device by signing the
//! secret of this very connection. That way SSH and the desktop, and several
//! windows, never displace each other.
use super::{Value, both_ways, host, lock, number};
use crate::{
    Allowed, Directory, NOTE, Pairing, SAVED_LIMIT, alternate_port, directory, guard, note, places::whole, reach_saved, routes,
    saved_ticket,
};
use iroh::{
    Endpoint, EndpointId, PublicKey, SecretKey, Signature,
    endpoint::{BindOpts, Connection, ConnectionError, Incoming, QuicTransportConfig, RecvStream, SendStream},
};
use std::{
    pin::Pin,
    slice,
    sync::{Arc, Mutex},
    task::{Context, Poll},
    thread,
    time::Duration,
};
use tokio::{
    io::{self, AsyncRead, AsyncWrite, AsyncWriteExt, ReadBuf, join},
    net::TcpStream,
    sync::oneshot,
    task::JoinSet,
    time::{interval, timeout},
};

/// To the SSH server there, and to what FluxDesk offers itself.
pub const DOOR: &[u8] = b"fluxdesk/ssh/1";
pub const SHELL: &[u8] = b"fluxdesk/shell/1";
/// What a device may use, as told with its key.
const SERVER: u8 = 1;
const OWN: u8 = 2;
/// Allowed as OWN, but not while this app runs as administrator. It is told so.
const ELEVATED: u8 = 4;
const LABEL: &[u8] = b"EXPORTER-FluxDesk-SSH-Door-v1";
const STATEMENT: &[u8] = b"FluxDesk SSH visitor v1\n";
const OPEN: u8 = 1;
const STRANGER: u8 = 2;
const NO_SERVER: u8 = 3;
const BUSY: u8 = 4;
const ADMINISTRATOR: u8 = 5;
const CLOSED: &[u8] = b"closed";
const VISITORS: usize = 32;
const UNPROVEN: usize = 64;

/// What a visitor signs: this connection, on both ends the same and new each
/// time, and the door it leads to.
fn statement(conn: &Connection, door: &EndpointId, visitor: &PublicKey) -> Option<Vec<u8>> {
    let mut secret = [0u8; 32];
    conn.export_keying_material(&mut secret, LABEL, conn.alpn()).ok()?;
    Some([STATEMENT, &secret, door.as_bytes(), visitor.as_bytes()].concat())
}
fn transport() -> QuicTransportConfig {
    QuicTransportConfig::builder()
        .max_concurrent_bidi_streams(1u32.into())
        .max_concurrent_uni_streams(0u32.into())
        .stream_receive_window((8u32 * 1024 * 1024).into())
        .send_window(8 * 1024 * 1024)
        // As for the desktop: give up a dead path while another one works.
        .default_path_max_idle_timeout(Duration::from_secs(3))
        .default_path_keep_alive_interval(Duration::from_secs(1))
        .build()
}
async fn bind(dir: &Directory, relay_only: bool, key: SecretKey, port: Option<u16>) -> Result<Endpoint, String> {
    let mut last = String::new();
    let ports: Vec<u16> = match port {
        Some(port) if !relay_only => [Some(port), alternate_port(port)].into_iter().flatten().collect(),
        _ => vec![0],
    };
    for at in ports {
        let mut b = dir.builder().transport_config(transport()).secret_key(key.clone());
        if port.is_some() {
            b = b.alpns(vec![DOOR.to_vec(), SHELL.to_vec()]);
        }
        if at != 0 {
            b = b
                .bind_addr((std::net::Ipv4Addr::UNSPECIFIED, at))
                .and_then(|b| b.bind_addr_with_opts((std::net::Ipv6Addr::UNSPECIFIED, at), BindOpts::default().set_is_required(false)))
                .map_err(|e| format!("Port {at} cannot be used: {e}."))?;
        }
        if relay_only {
            b = b.clear_ip_transports();
        } else if port.is_some() {
            b = guard::bind(b, at).map_err(|e| format!("Port {at} cannot be used: {e}."))?;
        }
        match b.bind().await {
            Ok(endpoint) => return Ok(endpoint),
            Err(e) => last = format!("Port {at} cannot be used: {e}."),
        }
    }
    Err(last)
}

/// Both directions of a QUIC stream, as SSH wants them.
pub struct Passage {
    conn: Connection,
    seek: tokio::task::JoinHandle<()>,
    endpoint: Endpoint,
}
impl Drop for Passage {
    fn drop(&mut self) {
        self.seek.abort();
        self.conn.close(0u32.into(), CLOSED);
        let endpoint = self.endpoint.clone();
        if let Ok(runtime) = tokio::runtime::Handle::try_current() {
            runtime.spawn(async move { endpoint.close().await });
        }
    }
}
type Both = io::Join<RecvStream, SendStream>;
pub struct Stream(Both);
impl AsyncRead for Stream {
    fn poll_read(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<io::Result<()>> {
        Pin::new(&mut self.0).poll_read(cx, buf)
    }
}
impl AsyncWrite for Stream {
    fn poll_write(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &[u8]) -> Poll<io::Result<usize>> {
        AsyncWrite::poll_write(Pin::new(&mut self.0), cx, buf)
    }
    fn poll_flush(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        Pin::new(&mut self.0).poll_flush(cx)
    }
    fn poll_shutdown(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        Pin::new(&mut self.0).poll_shutdown(cx)
    }
}

fn bytes<const N: usize>(value: &Value) -> Option<[u8; N]> {
    unhex(value.as_str()?)?.try_into().ok()
}
fn unhex(text: &str) -> Option<Vec<u8>> {
    if !text.is_ascii() || text.len() % 2 != 0 {
        return None;
    }
    (0..text.len() / 2).map(|i| u8::from_str_radix(&text[2 * i..2 * i + 2], 16).ok()).collect()
}
/// A viewer's way to the door of one saved computer.
pub struct Visit {
    /// The viewer's key for that computer, as its desktop knows it.
    secret: SecretKey,
    /// The door's key, then the addresses that need no relay, as in places.rs.
    peer: Vec<u8>,
    options: i32,
    name: String,
    /// To what FluxDesk offers itself there, not to the SSH server.
    own: bool,
}
impl Visit {
    pub fn read(value: &Value) -> Option<Self> {
        let peer = unhex(value["peer"].as_str()?)?;
        let options: u8 = number(&value["options"])?;
        (peer.len() >= 32 && whole(peer.len() - 32) && matches!(options, 1 | 3 | 5)).then_some(())?;
        Some(Self {
            secret: SecretKey::from_bytes(&bytes(&value["seed"])?),
            peer,
            options: options.into(),
            name: value["name"].as_str().unwrap_or("That computer").to_owned(),
            own: value["own"] == true,
        })
    }
    pub fn title(&self) -> String {
        let key: String = self.peer[..8].iter().map(|b| format!("{b:02x}")).collect();
        // Each has a key of its own.
        format!("fluxdesk-{key}{}", if self.own { "-shell" } else { "" })
    }
    /// Or why not, and whether trying again could help.
    pub async fn enter(&self) -> Result<(Stream, Passage), (String, bool)> {
        let name = &self.name;
        let mut ticket = saved_ticket(&self.peer);
        let (dir, relay_only) = directory(false, &mut ticket, self.options, true).map_err(|e| (e.to_owned(), false))?;
        let endpoint = bind(&dir, relay_only, SecretKey::generate(), None).await.map_err(|e| (e, true))?;
        let enter = async {
            let conn = reach_saved(&endpoint, &dir, &ticket, if self.own { SHELL } else { DOOR }).await.map_err(|_| {
                let what = if self.own { "a terminal, files and ports" } else { "SSH access" };
                (format!("{name} did not answer. It has to be on with FluxDesk open there, and {what} must be allowed."), true)
            })?;
            let door = conn.remote_id();
            let me = self.secret.public();
            let proof = statement(&conn, &door, &me).ok_or(("This connection could not be verified.".to_owned(), true))?;
            let (mut send, mut recv) = conn.open_bi().await.map_err(|e| (format!("{name} closed the connection: {e}."), true))?;
            let hello = [&[1][..], me.as_bytes(), &self.secret.sign(&proof).to_bytes()].concat();
            let closed = |()| match conn.close_reason() {
                Some(ConnectionError::ApplicationClosed(why)) if why.reason == guard::ELSEWHERE =>
                    (format!("{name} only takes connections from certain addresses, and the one of this computer is not among them."), false),
                Some(ConnectionError::ApplicationClosed(why)) if why.reason == guard::HIDDEN =>
                    (format!("{name} only takes connections from certain addresses, and a relay hides the one of this computer. Connect from the same network or over a VPN."), true),
                _ => (format!("{name} closed the connection."), true),
            };
            send.write_all(&hello).await.map_err(|_| closed(()))?;
            let mut answer = [0u8; 1];
            recv.read_exact(&mut answer).await.map_err(|_| closed(()))?;
            match answer[0] {
                OPEN => Ok((conn, send, recv)),
                STRANGER if self.own => Err((format!("{name} does not allow this computer a terminal, files and ports. Someone there can allow it under Settings, Access, Allowed devices."), false)),
                ADMINISTRATOR => Err((format!("FluxDesk runs as administrator on {name}. It offers a terminal, files and ports only without that. Someone there has to start it again the usual way."), false)),
                BUSY => Err((format!("Too many connections to {name} are open. Close one of them first."), true)),
                STRANGER => Err((format!("{name} does not allow SSH from this computer. Connect to its desktop once with keyboard and mouse, and check its allowed devices."), false)),
                NO_SERVER => Err((format!("The SSH server of {name} is off. Turn it on there: on a Mac in System Settings → General → Sharing → Remote Login, on Windows under Optional features → OpenSSH Server."), true)),
                _ => Err((format!("{name} uses another version of FluxDesk. Update both."), false)),
            }
        };
        let entered = timeout(SAVED_LIMIT + Duration::from_secs(15), enter).await;
        match entered.unwrap_or_else(|_| Err((format!("{name} did not answer in time."), true))) {
            Ok((conn, send, recv)) => {
                let (from, to) = (endpoint.clone(), conn.clone());
                let seek = tokio::spawn(async move {
                    if !from.bound_sockets().is_empty() {
                        match routes::seek_direct(&from, &to, routes::open_router).await {}
                    }
                });
                Ok((Stream(join(recv, send)), Passage { conn, seek, endpoint }))
            }
            Err(why) => {
                let _ = timeout(Duration::from_millis(250), endpoint.close()).await;
                Err(why)
            }
        }
    }
}

/// The host's side.
pub struct Door {
    stop: Option<oneshot::Sender<()>>,
    thread: Option<thread::JoinHandle<()>>,
    guests: Arc<Guests>,
}
/// Each device with what it may use.
type Rights = Vec<(PublicKey, u8)>;
struct Guests {
    allowed: Mutex<Rights>,
    inside: Mutex<Vec<(PublicKey, u8, Connection)>>,
    server: Mutex<u16>,
    /// What this computer shows to SSH clients when it answers itself.
    key: russh::keys::PrivateKey,
}
/// A device and its rights take 33 bytes.
const ENTRY: usize = 33;
fn rights(data: &[u8]) -> Rights {
    let most = ELEVATED | if host::possible() { SERVER | OWN } else { SERVER };
    let read = |e: &[u8]| Some((PublicKey::from_bytes(e[..32].try_into().ok()?).ok()?, e[32] & most));
    data.chunks_exact(ENTRY).filter_map(read).collect()
}
fn has(list: &Rights, who: &PublicKey, right: u8) -> bool {
    list.iter().any(|(key, rights)| key == who && rights & right != 0)
}
impl Guests {
    /// Who may come from now on. Whoever may not anymore leaves at once.
    fn allow(&self, list: Rights) {
        *lock(&self.allowed) = list.clone();
        lock(&self.inside).retain(|(who, right, conn)| {
            let stays = conn.close_reason().is_none() && has(&list, who, *right);
            if !stays {
                conn.close(1u32.into(), CLOSED);
            }
            stays
        });
    }
}
/// A visitor who proved to be allowed, with the connection, its stream and
/// what it came for.
type Visitor = (Connection, SendStream, RecvStream, PublicKey, u8, guard::Watch);
/// Say no and why. The answer arrives before the connection ends.
async fn decline(conn: &Connection, send: &mut SendStream, why: u8) {
    let _ = send.write_all(&[why]).await;
    let _ = send.finish();
    let _ = timeout(Duration::from_secs(1), conn.closed()).await;
    conn.close(1u32.into(), CLOSED);
}
async fn check(incoming: Incoming, me: EndpointId, guests: Arc<Guests>) -> Option<Visitor> {
    if guard::refuses(&incoming) {
        note(NOTE, format_args!("Turned away an SSH visitor from an address that may not connect here."));
        incoming.refuse();
        return None;
    }
    let checked = timeout(Duration::from_secs(5) + guard::patience(), async {
        let conn = incoming.await.ok()?;
        let (mut send, mut recv) = conn.accept_bi().await.ok()?;
        let mut hello = [0u8; 97];
        recv.read_exact(&mut hello).await.ok()?;
        let who = PublicKey::from_bytes(hello[1..33].try_into().ok()?).ok()?;
        let signed = Signature::from_bytes(hello[33..].try_into().ok()?);
        let proof = statement(&conn, &me, &who)?;
        let right = if conn.alpn() == SHELL { OWN } else { SERVER };
        let proven = hello[0] == 1 && who.verify(&proof, &signed).is_ok();
        let may = |right| proven && has(&lock(&guests.allowed), &who, right);
        let known = may(right);
        let elevated = !known && right == OWN && may(ELEVATED);
        if !known && !elevated {
            note(NOTE, format_args!("Turned away an SSH visitor that is not allowed here."));
            decline(&conn, &mut send, STRANGER).await;
            return None;
        }
        // Rules can change meanwhile. The second look sees what changed before the
        // watch began, and the watch sees the rest.
        let mut placed = guard::place(&conn).await;
        let watch = guard::Watch::new(&conn);
        if placed.is_ok() {
            placed = guard::place(&conn).await;
        }
        if let Err(why) = placed {
            note(NOTE, format_args!("Turned away an SSH visitor whose address may not connect here, or is hidden by a relay."));
            conn.close(1u32.into(), why);
            return None;
        }
        if elevated {
            note(NOTE, format_args!("Turned away a saved device. FluxDesk runs as administrator, and offers a terminal, files and ports only without that."));
            decline(&conn, &mut send, ADMINISTRATOR).await;
            return None;
        }
        Some((conn, send, recv, who, right, watch))
    });
    checked.await.ok()?
}
/// The rules for addresses can change during a visit, and a visitor can move.
/// Whoever may not stay any longer hears why, as at the desktop.
async fn mind(conn: &Connection, mut watch: guard::Watch) {
    let mut tick = interval(Duration::from_millis(500));
    loop {
        tick.tick().await;
        if let Some(why) = watch.look(conn) {
            note(NOTE, format_args!("An SSH visitor had to leave. Its address may not connect here anymore, or is hidden by a relay."));
            return conn.close(1u32.into(), why);
        }
    }
}
async fn guide((conn, mut send, recv, who, right, watch): Visitor, guests: Arc<Guests>, room: bool) -> Option<()> {
    let port = *lock(&guests.server);
    let server = match right {
        OWN => None,
        _ => timeout(Duration::from_secs(5), TcpStream::connect((std::net::Ipv4Addr::LOCALHOST, port))).await.ok().and_then(Result::ok),
    };
    if !room || (right != OWN && server.is_none()) {
        let _ = send.write_all(&[if right == OWN { BUSY } else { NO_SERVER }]).await;
        let _ = send.finish();
        let _ = timeout(Duration::from_secs(2), conn.closed()).await;
        return None;
    }
    {
        // Access may have ended since the check.
        let allowed = lock(&guests.allowed);
        if !has(&allowed, &who, right) {
            conn.close(1u32.into(), CLOSED);
            return None;
        }
        let mut inside = lock(&guests.inside);
        inside.retain(|(_, _, c)| c.close_reason().is_none());
        inside.push((who, right, conn.clone()));
    }
    send.write_all(&[OPEN]).await.ok()?;
    note(NOTE, format_args!("A saved device opened {}.", if right == OWN { "a connection for a terminal, files or ports" } else { "an SSH connection" }));
    let mut stream = Stream(join(recv, send));
    let visit = async {
        match server {
            Some(mut server) => {
                let _ = server.set_nodelay(true);
                both_ways(&mut stream, &mut server).await;
                let _ = stream.shutdown().await;
            }
            None => host::serve(stream, guests.key.clone(), conn.closed()).await,
        }
    };
    tokio::pin!(visit);
    tokio::select! {
        () = &mut visit => {}
        // The connection is closed by then, so what was open ends as well.
        () = mind(&conn, watch) => visit.await,
    }
    // Let the last bytes arrive. The visitor closes once it has them.
    let _ = timeout(Duration::from_secs(5), conn.closed()).await;
    conn.close(0u32.into(), CLOSED);
    note(NOTE, format_args!("The SSH connection of a saved device ended."));
    Some(())
}
async fn tend(keys: Pairing, options: i32, guests: Arc<Guests>, mut stop: oneshot::Receiver<()>) -> Result<(), String> {
    let mut ticket = vec![0; crate::TICKET];
    let (dir, relay_only) = directory(true, &mut ticket, options, true)?;
    let mut pause = Duration::from_secs(5);
    let endpoint = loop {
        match bind(&dir, relay_only, keys.identity.clone(), Some(keys.port)).await {
            Ok(endpoint) => break endpoint,
            // An earlier run of the app may take a moment to let go of it.
            Err(why) => {
                note(NOTE, format_args!("The door for SSH stays closed for now. {why}"));
                tokio::select! {
                    _ = tokio::time::sleep(pause) => {}
                    _ = &mut stop => return Ok(()),
                }
                pause = (pause * 2).min(Duration::from_secs(300));
            }
        }
    };
    let relays: Vec<_> = dir.entries.iter().map(|(_, url)| url.clone()).collect();
    let nearby = async {
        if relays.len() < 2 {
            return std::future::pending().await;
        }
        routes::stay_near(&endpoint, &relays, |_, _| {}).await
    };
    tokio::pin!(nearby);
    // Those who still have to prove who they are cannot take the places of
    // those who did.
    let (mut checks, mut visits) = (JoinSet::new(), JoinSet::new());
    loop {
        tokio::select! {
            next = endpoint.accept(), if checks.len() < UNPROVEN => match next {
                Some(incoming) => {checks.spawn(check(incoming, endpoint.id(), guests.clone()));}
                None => return Err("The door for SSH closed by itself.".into()),
            },
            Some(done) = checks.join_next(), if !checks.is_empty() => if let Ok(Some(visitor)) = done {
                let room = visits.len() < VISITORS;
                visits.spawn(guide(visitor, guests.clone(), room));
            },
            Some(_) = visits.join_next(), if !visits.is_empty() => {}
            never = &mut nearby => match never {},
            _ = &mut stop => break,
        }
    }
    // Tell everyone inside. Otherwise they would wait for a timeout. What
    // they started here has to hear of it too before the app may go.
    guests.allow(Vec::new());
    let _ = timeout(Duration::from_secs(4), async { while visits.join_next().await.is_some() {} }).await;
    let _ = timeout(Duration::from_secs(2), endpoint.close()).await;
    Ok(())
}
/// Whether this computer can offer a terminal, files and ports by itself: 1
/// yes, 2 only once this app no longer runs as administrator, 0 no.
#[unsafe(no_mangle)]
pub extern "C" fn fx_door_own() -> i32 {
    if host::possible() { 1 } else { 2 * i32::from(host::elevated()) }
}
/// Open the door of this computer for these devices, each with its public key
/// and a byte that says what it may use: 1 the SSH server here, 2 what
/// FluxDesk offers itself, or 4 to be told that it does not as administrator.
/// The other arguments match fx_open_saved. `server` is the port of the SSH
/// server.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_door_open(
    port: u16,
    seed: *const [u8; 32],
    peers: *const u8,
    len: usize,
    options: i32,
    server: u16,
) -> *mut Door {
    if seed.is_null() || peers.is_null() || port < 1024 || len % ENTRY != 0 || len > 32 * ENTRY || !matches!(options, 1 | 3 | 5) {
        return std::ptr::null_mut();
    }
    let identity = SecretKey::from_bytes(unsafe { &*seed });
    let guests = Arc::new(Guests {
        allowed: Mutex::new(rights(unsafe { slice::from_raw_parts(peers, len) })),
        inside: Default::default(),
        server: Mutex::new(server),
        key: host::key(&identity),
    });
    let pairing = Pairing {
        identity,
        allowed: Allowed::default(),
        port,
    };
    let (stop, stopped) = oneshot::channel();
    let ours = guests.clone();
    let worker = thread::Builder::new().name("FluxDesk SSH door".into()).spawn(move || {
        let Ok(runtime) = tokio::runtime::Builder::new_current_thread().enable_all().build() else {
            return;
        };
        runtime.block_on(async {
            if let Err(why) = tend(pairing, options, ours, stopped).await {
                note(NOTE, format_args!("{why}"));
            }
            routes::closed().await;
        });
        runtime.shutdown_timeout(Duration::from_millis(200));
    });
    let Ok(thread) = worker else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Door {
        stop: Some(stop),
        thread: Some(thread),
        guests,
    }))
}
/// Devices that may use an open door from now on, as in fx_door_open. Others
/// are cut off.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_door_allow(door: *const Door, peers: *const u8, len: usize, server: u16) {
    let door = unsafe { &*door };
    *lock(&door.guests.server) = server;
    let list = if len == 0 { Vec::new() } else { rights(unsafe { slice::from_raw_parts(peers, len) }) };
    door.guests.allow(list);
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_door_close(door: *mut Door) {
    if door.is_null() {
        return;
    }
    let mut door = unsafe { Box::from_raw(door) };
    drop(door.stop.take());
    if let Some(thread) = door.thread.take() {
        let _ = thread.join();
    }
}

/// Stand in for `ssh`'s connection: standard input and output lead to the
/// door of a saved computer. JSON as in "door" of fx_ssh_open. Returns the
/// exit code, with any trouble on standard error.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_door_pipe(data: *const u8, len: usize) -> i32 {
    let visit = unsafe { super::json_from(data, len) }.as_ref().and_then(Visit::read);
    let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build();
    let (Some(visit), Ok(runtime)) = (visit, runtime) else {
        return 2;
    };
    let code = runtime.block_on(async {
        let (stream, passage) = match visit.enter().await {
            Ok(entered) => entered,
            Err((why, _)) => {
                eprintln!("{why}");
                return 1;
            }
        };
        let (mut from, mut to) = io::split(stream);
        // ssh closes its end when it is done, and then nothing is left to do.
        let _ = tokio::select! {
            sent = async {
                io::copy(&mut io::stdin(), &mut to).await?;
                to.shutdown().await?;
                std::future::pending::<io::Result<u64>>().await
            } => sent,
            got = async {
                let (mut out, mut piece) = (io::stdout(), vec![0u8; 64 * 1024]);
                loop {
                    let n = io::AsyncReadExt::read(&mut from, &mut piece).await?;
                    if n == 0 { return Ok(0); }
                    out.write_all(&piece[..n]).await?;
                    out.flush().await?;
                }
            } => got,
        };
        drop(passage);
        tokio::time::sleep(Duration::from_millis(100)).await;
        0
    });
    runtime.shutdown_background();
    code
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::{io::AsyncReadExt, net::TcpListener};
    fn seed(n: u8) -> SecretKey {
        SecretKey::from_bytes(&[n; 32])
    }
    fn visit(who: u8, door: &SecretKey, port: u16) -> Visit {
        let local = std::net::UdpSocket::bind("0.0.0.0:0").and_then(|s| s.connect("192.0.2.1:9").and_then(|_| s.local_addr()));
        let mut peer = door.public().as_bytes().to_vec();
        if let Ok(std::net::SocketAddr::V4(a)) = local {
            peer.extend(crate::places::pack((*a.ip(), port).into()));
        }
        Visit { secret: seed(who), peer, options: 5, name: "Box".into(), own: false }
    }
    fn port() -> u16 {
        std::net::UdpSocket::bind("0.0.0.0:0").unwrap().local_addr().unwrap().port()
    }
    /// Over the real network interface, with a stand-in for the SSH server.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn only_allowed_devices_get_in_and_leave_when_removed() {
        let echo = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let server = echo.local_addr().unwrap().port();
        tokio::spawn(async move {
            while let Ok((mut s, _)) = echo.accept().await {
                tokio::spawn(async move {
                    let (mut r, mut w) = s.split();
                    let _ = io::copy(&mut r, &mut w).await;
                });
            }
        });
        let (key, at) = (seed(9), port());
        let entry = |who: u8, rights: u8| [&seed(who).public().as_bytes()[..], &[rights]].concat();
        let list = [entry(1, SERVER), entry(2, SERVER | OWN), entry(4, OWN), entry(5, 0), entry(6, SERVER | ELEVATED), entry(7, ELEVATED)].concat();
        let door = unsafe { fx_door_open(at, &key.to_bytes(), list.as_ptr(), list.len(), 5, server) };
        assert!(!door.is_null());
        let door = door as usize;
        let (mut one, _way) = visit(1, &key, at).enter().await.unwrap();
        let (mut two, _other) = visit(2, &key, at).enter().await.unwrap();
        let data: Vec<u8> = (0..3_000_000u32).map(|i| (i * 7 >> 3) as u8).collect();
        let sent = data.clone();
        let (mut r, mut w) = io::split(one);
        let writer = tokio::spawn(async move { w.write_all(&sent).await.unwrap(); w });
        let mut back = vec![0; data.len()];
        r.read_exact(&mut back).await.unwrap();
        assert!(back == data);
        one = r.unsplit(writer.await.unwrap());
        // Each has the way that was allowed, and all others look the same.
        let own = |who| Visit { own: true, ..visit(who, &key, at) };
        for no in [visit(3, &key, at), visit(4, &key, at), visit(5, &key, at), visit(7, &key, at), own(1), own(3), own(5)] {
            let why = no.enter().await.err().unwrap().0;
            assert!(why.contains("does not allow"), "{why}");
        }
        // As administrator there. Who was allowed hears that, and need not try again.
        for who in [6, 7] {
            let (why, again) = own(who).enter().await.err().unwrap();
            assert!(why.contains("runs as administrator on Box") && !again, "{why}");
        }
        assert!(visit(6, &key, at).enter().await.is_ok());
        let (mut shell, _third) = own(4).enter().await.unwrap();
        let (mut other, _fourth) = own(2).enter().await.unwrap();
        for s in [&mut shell, &mut other] {
            let mut hello = [0u8; 16];
            s.read_exact(&mut hello).await.unwrap();
            assert_eq!(&hello, b"SSH-2.0-FluxDesk");
        }
        // Take one away, and half of what another has. The rest stays.
        let less = [entry(2, SERVER), entry(4, OWN)].concat();
        unsafe { fx_door_allow(door as *const Door, less.as_ptr(), less.len(), server) };
        let mut byte = [0u8; 1];
        let ended = timeout(Duration::from_secs(5), one.read(&mut byte)).await.expect("cut off");
        assert!(!matches!(ended, Ok(1)));
        let ended = timeout(Duration::from_secs(5), other.read_to_end(&mut Vec::new())).await.expect("cut off");
        assert!(ended.is_err());
        shell.write_all(b"SSH-2.0-test\r\n").await.unwrap();
        two.write_all(b"x").await.unwrap();
        two.read_exact(&mut byte).await.unwrap();
        assert!(visit(1, &key, at).enter().await.is_err());
        // Without an SSH server the visitor learns why.
        unsafe { fx_door_allow(door as *const Door, less.as_ptr(), less.len(), 1) };
        let why = visit(2, &key, at).enter().await.err().unwrap().0;
        assert!(why.contains("SSH server"), "{why}");
        // Closing the door itself cuts off whoever is still inside, at once.
        tokio::task::spawn_blocking(move || unsafe { fx_door_close(door as *mut Door) }).await.unwrap();
        let ended = timeout(Duration::from_secs(3), two.read(&mut byte)).await.expect("told");
        assert!(!matches!(ended, Ok(1)));
        // A list that does not add up opens nothing.
        for len in [32, 34, 33 * 33] {
            let list = vec![1u8; len];
            assert!(unsafe { fx_door_open(at, &key.to_bytes(), list.as_ptr(), len, 5, server) }.is_null(), "{len}");
        }
    }
}
