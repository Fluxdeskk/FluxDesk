//! FluxDesk's own answer behind the door: a terminal, commands, the files and
//! the ports of this computer, for a saved device that someone here allowed
//! all of that. The door has proved which device it is, so nobody is asked for
//! a name or a password. Whatever a visitor opened ends with the visit.
use super::{
    Eager, PIPE, REACH, Stream, both_ways, dial,
    disk::Disk,
    program::{Account, Order, Reins, Running, Size, Start, Wish, may_set, reins},
};
use iroh::SecretKey;
use russh::{
    Channel, ChannelId, ChannelOpenFailure, ChannelStream, Error, MethodKind, MethodSet, Pty, Sig, SshId,
    keys::{HashAlg, PrivateKey, ssh_key::private::Ed25519Keypair},
    server::{self, Auth, ChannelOpenHandle, Msg, Session},
};
use std::{
    collections::HashMap,
    net::{IpAddr, Ipv4Addr},
    pin::Pin,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering::Relaxed},
    },
    task::{Context, Poll},
    time::Duration,
};
use tokio::{
    io::{self, AsyncRead, AsyncWrite, ReadBuf},
    net::TcpListener,
    sync::{OwnedSemaphorePermit, Semaphore, watch},
    time::{sleep, timeout},
};

/// What one visitor may have open at once: terminals, commands and transfers,
/// connections through tunnels, and ports here that lead to the visitor.
const SESSIONS: usize = 32;
const WAYS: usize = 512;
const PORTS: usize = 32;
/// Variables for one program.
const WISHES: usize = 32;
/// The client has to introduce itself in this time.
const GREETING: Duration = Duration::from_secs(if cfg!(test) { 3 } else { 30 });
/// A client that takes nothing and says nothing for so long is gone.
const SILENT: Duration = Duration::from_secs(60);
/// What may arrive while the client takes nothing.
const INBOX: usize = 64 * 1024 * 1024;

/// Whether this app may answer by itself. As root, as administrator or as a
/// service of the system it would give away more than the account of a person
/// has, and in a Flatpak nothing of the computer is there to offer.
pub fn possible() -> bool {
    #[cfg(unix)]
    {
        let root = unsafe { libc::geteuid() == 0 || libc::getuid() == 0 };
        !root && !std::path::Path::new("/.flatpak-info").exists()
    }
    #[cfg(windows)]
    {
        !service() && !administrator()
    }
}
/// Whether nothing else is in the way than that someone started this app as
/// administrator. Then it says so to those it would answer without that.
pub fn elevated() -> bool {
    #[cfg(windows)]
    {
        !service() && administrator()
    }
    #[cfg(not(windows))]
    {
        false
    }
}
/// What Windows tells about the rights of this app, if it does.
#[cfg(windows)]
fn token<T>(what: windows_sys::Win32::Security::TOKEN_INFORMATION_CLASS, read: impl FnOnce(&T) -> bool) -> Option<bool> {
    use windows_sys::Win32::{
        Foundation::{CloseHandle, HANDLE},
        Security::{GetTokenInformation, TOKEN_QUERY},
        System::Threading::{GetCurrentProcess, OpenProcessToken},
    };
    let mut token: HANDLE = std::ptr::null_mut();
    if unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) } == 0 {
        return None;
    }
    // Aligned as the structures at its start.
    let (mut room, mut size) = ([0u64; 32], 0u32);
    let told = unsafe { GetTokenInformation(token, what, room.as_mut_ptr().cast(), size_of_val(&room) as u32, &mut size) };
    unsafe { CloseHandle(token) };
    (told != 0).then(|| read(unsafe { &*room.as_ptr().cast::<T>() }))
}
#[cfg(windows)]
fn service() -> bool {
    use windows_sys::Win32::Security::{IsWellKnownSid, TOKEN_USER, TokenUser, WinLocalServiceSid, WinLocalSystemSid, WinNetworkServiceSid};
    let services = [WinLocalSystemSid, WinLocalServiceSid, WinNetworkServiceSid];
    token(TokenUser, |t: &TOKEN_USER| services.into_iter().any(|kind| unsafe { IsWellKnownSid(t.User.Sid, kind) } != 0)).unwrap_or(true)
}
#[cfg(windows)]
fn administrator() -> bool {
    use windows_sys::Win32::Security::{TOKEN_ELEVATION, TokenElevation};
    token(TokenElevation, |t: &TOKEN_ELEVATION| t.TokenIsElevated != 0).unwrap_or(true)
}
/// The key this computer shows to SSH clients. It stays the same for as long
/// as the door does, and says nothing about the door's own.
pub fn key(seed: &SecretKey) -> PrivateKey {
    let print = HashAlg::Sha256.digest(&[&b"FluxDesk shell host key v1\n"[..], &seed.to_bytes()].concat());
    let mut own = [0u8; 32];
    own.copy_from_slice(&print);
    Ed25519Keypair::from_seed(&own).into()
}

/// Ends what it runs once the visit is over.
#[derive(Clone)]
struct Tie(watch::Receiver<()>);
impl Tie {
    fn run(&self, work: impl Future<Output = ()> + Send + 'static) {
        let mut over = self.0.clone();
        tokio::spawn(async move {
            tokio::select! {
                _ = over.changed() => {}
                () = work => {}
            }
        });
    }
}
/// One session channel: what was asked for, then the way to what runs in it.
#[derive(Default)]
struct Room {
    channel: Option<Channel<Msg>>,
    place: Option<OwnedSemaphorePermit>,
    wishes: Vec<(String, String)>,
    terminal: Option<Wish>,
    reins: Option<Reins>,
}
/// The channel of an SFTP session. scp takes its copies for failed unless the
/// server says at the end that all went well.
struct Told {
    stream: Option<ChannelStream<Msg>>,
    handle: server::Handle,
    id: ChannelId,
}
impl Drop for Told {
    fn drop(&mut self) {
        let (stream, handle, id) = (self.stream.take(), self.handle.clone(), self.id);
        if let Ok(runtime) = tokio::runtime::Handle::try_current() {
            runtime.spawn(async move {
                let _ = handle.exit_status_request(id, 0).await;
                drop(stream); // This closes it.
            });
        }
    }
}
impl AsyncRead for Told {
    fn poll_read(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<io::Result<()>> {
        self.stream.as_mut().map_or(Poll::Ready(Ok(())), |s| Pin::new(s).poll_read(cx, buf))
    }
}
impl AsyncWrite for Told {
    fn poll_write(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &[u8]) -> Poll<io::Result<usize>> {
        self.stream.as_mut().map_or(Poll::Ready(Ok(0)), |s| Pin::new(s).poll_write(cx, buf))
    }
    fn poll_flush(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        self.stream.as_mut().map_or(Poll::Ready(Ok(())), |s| Pin::new(s).poll_flush(cx))
    }
    fn poll_shutdown(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        self.stream.as_mut().map_or(Poll::Ready(Ok(())), |s| Pin::new(s).poll_shutdown(cx))
    }
}
struct Host {
    _over: watch::Sender<()>,
    tie: Tie,
    rooms: HashMap<ChannelId, Room>,
    sessions: Arc<Semaphore>,
    ways: Arc<Semaphore>,
    ports: HashMap<(String, u32), watch::Sender<()>>,
    running: Running,
    signed: Arc<AtomicBool>,
}
/// Answer one visitor until the visit is over and what it started has heard
/// of that. `gone` ends it too. The visit itself would not notice that its
/// connection was closed while it waits for a program that takes nothing.
pub async fn serve(stream: impl Stream + 'static, key: PrivateKey, gone: impl Future) {
    let config = Arc::new(server::Config {
        server_id: SshId::Standard("SSH-2.0-FluxDesk".into()),
        methods: MethodSet::from(&[MethodKind::None][..]),
        keys: vec![key],
        window_size: PIPE,
        // As for the client in mod.rs.
        channel_buffer_size: 32 * 1024,
        inactivity_timeout: None,
        ..Default::default()
    });
    let (over, seen) = watch::channel(());
    let (running, signed) = (Running::new(), Arc::new(AtomicBool::new(false)));
    let host = Host {
        _over: over,
        tie: Tie(seen),
        rooms: HashMap::new(),
        sessions: Arc::new(Semaphore::new(SESSIONS)),
        ways: Arc::new(Semaphore::new(WAYS)),
        ports: HashMap::new(),
        running: running.clone(),
        signed: signed.clone(),
    };
    let late = async {
        sleep(GREETING).await;
        if signed.load(Relaxed) {
            std::future::pending::<()>().await;
        }
    };
    let visit = async {
        if let Ok((_, session)) = server::start_stream(config, Eager::new(stream, Some(SILENT), INBOX), host).await {
            let _ = session.await;
        }
    };
    tokio::select! {
        () = visit => {}
        () = late => {}
        _ = gone => {}
    }
    let _ = timeout(Duration::from_secs(3), running.none()).await;
}
impl Host {
    /// The channel of a session in which nothing runs yet.
    fn enter(&mut self, id: ChannelId) -> Option<(&mut Room, Channel<Msg>)> {
        let room = self.rooms.get_mut(&id)?;
        let channel = room.channel.take()?;
        Some((room, channel))
    }
    fn start(&mut self, id: ChannelId, command: Option<Vec<u8>>, session: &mut Session) -> Result<(), Error> {
        let (tie, running) = (self.tie.clone(), self.running.clone());
        let Some((room, channel)) = self.enter(id) else {
            return session.channel_failure(id);
        };
        let Ok((reins, orders, poller)) = reins(room.terminal.is_some()) else {
            return session.channel_failure(id);
        };
        let (place, terminal) = (room.place.take(), room.terminal.take());
        room.reins = Some(reins.clone());
        let start = Start { channel, handle: session.handle(), wishes: std::mem::take(&mut room.wishes), command, running };
        session.channel_success(id)?;
        tie.run(async move {
            let _place = place;
            match terminal.zip(poller) {
                Some((wish, poller)) => start.in_terminal(wish, poller, reins, orders).await,
                None => start.in_pipes(orders).await,
            }
        });
        Ok(())
    }
}
impl server::Handler for Host {
    type Error = Error;
    async fn auth_none(&mut self, _: &str) -> Result<Auth, Error> {
        Ok(Auth::Accept)
    }
    async fn auth_succeeded(&mut self, _: &mut Session) -> Result<(), Error> {
        self.signed.store(true, Relaxed);
        Ok(())
    }
    async fn channel_open_session(&mut self, channel: Channel<Msg>, reply: ChannelOpenHandle, _: &mut Session) -> Result<(), Error> {
        let Ok(place) = self.sessions.clone().try_acquire_owned() else {
            reply.reject(ChannelOpenFailure::ResourceShortage).await;
            return Ok(());
        };
        // Nobody tells when a channel closed that ended on this side.
        self.rooms.retain(|_, room| room.channel.is_some() || room.reins.as_ref().is_some_and(|reins| !reins.over()));
        self.rooms.insert(channel.id(), Room { channel: Some(channel), place: Some(place), ..Default::default() });
        reply.accept().await;
        Ok(())
    }
    async fn channel_close(&mut self, id: ChannelId, _: &mut Session) -> Result<(), Error> {
        if let Some(reins) = self.rooms.remove(&id).and_then(|room| room.reins) {
            reins.send(Order::HangUp);
        }
        Ok(())
    }
    async fn env_request(&mut self, id: ChannelId, name: &str, value: &str, session: &mut Session) -> Result<(), Error> {
        match self.rooms.get_mut(&id) {
            Some(room) if room.wishes.len() < WISHES && may_set(name, value) => {
                room.wishes.push((name.to_owned(), value.to_owned()));
                session.channel_success(id)
            }
            _ => session.channel_failure(id),
        }
    }
    async fn pty_request(
        &mut self,
        id: ChannelId,
        kind: &str,
        columns: u32,
        lines: u32,
        width: u32,
        height: u32,
        modes: &[(Pty, u32)],
        session: &mut Session,
    ) -> Result<(), Error> {
        let Some(room) = self.rooms.get_mut(&id).filter(|room| room.channel.is_some()) else {
            return session.channel_failure(id);
        };
        let plain = kind.len() <= 64 && kind.bytes().all(|b| b.is_ascii_alphanumeric() || b"._+-".contains(&b));
        let kind = if plain { kind.to_owned() } else { String::new() };
        room.terminal = Some(Wish { kind, size: Size { columns, lines, width, height }, modes: modes.to_vec() });
        session.channel_success(id)
    }
    async fn window_change_request(
        &mut self,
        id: ChannelId,
        columns: u32,
        lines: u32,
        width: u32,
        height: u32,
        _: &mut Session,
    ) -> Result<(), Error> {
        let size = Size { columns, lines, width, height };
        if let Some(room) = self.rooms.get_mut(&id) {
            match (&room.reins, &mut room.terminal) {
                (Some(reins), _) => reins.send(Order::Size(size)),
                (None, Some(wish)) => wish.size = size,
                _ => {}
            }
        }
        Ok(())
    }
    async fn signal(&mut self, id: ChannelId, signal: Sig, _: &mut Session) -> Result<(), Error> {
        if let Some(reins) = self.rooms.get(&id).and_then(|room| room.reins.as_ref()) {
            reins.send(Order::Signal(signal));
        }
        Ok(())
    }
    async fn shell_request(&mut self, id: ChannelId, session: &mut Session) -> Result<(), Error> {
        self.start(id, None, session)
    }
    async fn exec_request(&mut self, id: ChannelId, command: &[u8], session: &mut Session) -> Result<(), Error> {
        self.start(id, Some(command.to_vec()), session)
    }
    async fn subsystem_request(&mut self, id: ChannelId, name: &str, session: &mut Session) -> Result<(), Error> {
        if name != "sftp" {
            return session.channel_failure(id);
        }
        let Some((room, channel)) = self.enter(id) else {
            return session.channel_failure(id);
        };
        let disk = Disk::new(Account::own().home, room.place.take());
        session.channel_success(id)?;
        // It ends with its channel, which ends with the visit.
        let stream = Told { stream: Some(channel.into_stream()), handle: session.handle(), id };
        russh_sftp::server::run_with_config(stream, disk, Disk::config()).await;
        Ok(())
    }
    // Without an answer the client would wait for one.
    async fn x11_request(&mut self, id: ChannelId, _: bool, _: &str, _: &str, _: u32, session: &mut Session) -> Result<(), Error> {
        session.channel_failure(id)
    }
    async fn channel_open_direct_tcpip(
        &mut self,
        channel: Channel<Msg>,
        host: &str,
        port: u32,
        _: &str,
        _: u32,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Error> {
        let (Ok(place), Ok(port @ 1..), 1..=255) = (self.ways.clone().try_acquire_owned(), u16::try_from(port), host.len()) else {
            reply.reject(ChannelOpenFailure::ResourceShortage).await;
            return Ok(());
        };
        let host = host.to_owned();
        self.tie.run(async move {
            let _place = place;
            let Ok(Ok(mut target)) = timeout(REACH, dial(&host, port)).await else {
                return reply.reject(ChannelOpenFailure::ConnectFailed).await;
            };
            let _ = target.set_nodelay(true);
            reply.accept().await;
            both_ways(&mut channel.into_stream(), &mut target).await;
        });
        Ok(())
    }
    async fn tcpip_forward(&mut self, address: &str, port: &mut u32, session: &mut Session) -> Result<bool, Error> {
        // The names OpenSSH has for these. Looking up others could take long.
        let at = match address {
            "" | "*" => Some(IpAddr::V4(Ipv4Addr::UNSPECIFIED)),
            "localhost" => Some(Ipv4Addr::LOCALHOST.into()),
            other => other.parse().ok(),
        };
        let (Some(at), Ok(wanted), true) = (at, u16::try_from(*port), self.ports.len() < PORTS) else {
            return Ok(false);
        };
        let Ok(listener) = TcpListener::bind((at, wanted)).await else {
            return Ok(false);
        };
        *port = listener.local_addr()?.port().into();
        let (stop, mut stopped) = watch::channel(());
        self.ports.insert((address.to_owned(), *port), stop);
        let (address, port) = (address.to_owned(), *port);
        let (handle, tie, ways) = (session.handle(), self.tie.clone(), self.ways.clone());
        self.tie.run(async move {
            loop {
                let (mut stream, from) = tokio::select! {
                    // The client asked to close it. Its visitors stay.
                    _ = stopped.changed() => return,
                    next = listener.accept() => match next {
                        Ok(next) => next,
                        // Too many open files, for example. Later ones may work again.
                        Err(_) => {sleep(Duration::from_millis(200)).await;continue;}
                    },
                };
                let Ok(place) = ways.clone().try_acquire_owned() else { continue };
                let (handle, address) = (handle.clone(), address.clone());
                tie.run(async move {
                    let _place = place;
                    let _ = stream.set_nodelay(true);
                    let channel = handle.channel_open_forwarded_tcpip(address, port, from.ip().to_string(), from.port().into()).await;
                    if let Ok(channel) = channel {
                        both_ways(&mut channel.into_stream(), &mut stream).await;
                    }
                });
            }
        });
        Ok(true)
    }
    async fn cancel_tcpip_forward(&mut self, address: &str, port: u32, _: &mut Session) -> Result<bool, Error> {
        Ok(self.ports.remove(&(address.to_owned(), port)).is_some())
    }
}
