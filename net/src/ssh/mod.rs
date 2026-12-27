//! SSH connections of this computer to others: terminals, files and tunnels.
//! Each connection owns one thread. Its window sends orders as JSON and gets
//! events the same way. Terminals are the exception: typed bytes and pictures
//! of the screen go straight to and from their slot. After a lost connection
//! the same terminals and tunnels open again.
mod auth;
mod disk;
pub mod door;
mod files;
mod forward;
mod host;
mod program;
mod run;
mod screen;
mod sftp;
mod trust;
#[cfg(all(test, unix))]
mod far_tests;
#[cfg(all(test, unix))]
mod host_tests;
#[cfg(test)]
mod tests;

use alacritty_terminal::event::WindowSize;
use auth::{Account, SignIn};
use forward::{Tunnel, Tunnels};
use russh::{
    Channel, ChannelMsg, ChannelOpenFailure, Disconnect, Preferred, Pty, Sig,
    client::{self, ChannelOpenHandle, DisconnectReason, Handle, Msg, Session},
    compression,
    keys::{Algorithm, HashAlg, PublicKeyOrCertificate},
};
use screen::{Cell, Info, Mark, Outlet, Screen};
use serde_json::{Value, json};
use std::{
    borrow::Cow,
    collections::{BTreeMap, HashMap, VecDeque},
    ffi::c_void,
    path::PathBuf,
    pin::Pin,
    slice,
    sync::{
        Arc, Mutex, MutexGuard,
        atomic::{AtomicBool, AtomicU32, AtomicUsize, Ordering::Relaxed},
    },
    task::{Context, Poll},
    thread,
    time::Duration,
};
use tokio::{
    io::{self, AsyncRead, AsyncWrite, ReadBuf},
    net::TcpStream,
    sync::{Notify, mpsc, oneshot, watch},
    task::JoinSet,
    time::{Instant, sleep, sleep_until, timeout},
};
use trust::{Trust, Verdict, title};
use zeroize::Zeroizing;

/// `user`, then the kind: NEWS with JSON, or PICTURE with a terminal's number.
type Callback = extern "C" fn(usize, u32, u32, *const u8, usize);
const NEWS: u32 = 1;
const PICTURE: u32 = 2;
/// Data a server may send ahead in each channel. 40 MB/s at 100 ms.
const PIPE: u32 = 4 * 1024 * 1024;
/// The same for a terminal. All of it is shown before Ctrl+C counts.
const SHOWN: u32 = 512 * 1024;
const REACH: Duration = Duration::from_secs(20);
/// A server that says nothing for so long before the connection stands is gone.
const SILENCE: Duration = Duration::from_secs(if cfg!(test) { 2 } else { 30 });
/// What was typed may go unanswered for so long before the window hears of it.
const QUIET: Duration = Duration::from_millis(if cfg!(test) { 1500 } else { 3000 });
/// A connection that lasted so long counts as good.
const STEADY: Duration = Duration::from_secs(60);

/// Ctrl+S would stop all output there until Ctrl+Q, which looks like a frozen
/// terminal. It goes to the program instead. Where a program turns that on
/// again, any key goes on.
const MODES: [(Pty, u32); 6] = [
    (Pty::VERASE, 127),
    (Pty::IXON, 0),
    (Pty::IXANY, 1),
    (Pty::IUTF8, 1),
    (Pty::TTY_OP_ISPEED, 38400),
    (Pty::TTY_OP_OSPEED, 38400),
];

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
}

/// What the connection's thread and the window share.
pub struct Shared {
    user: usize,
    callback: Callback,
    questions: Mutex<HashMap<u32, oneshot::Sender<Value>>>,
    next: AtomicU32,
    slots: Mutex<HashMap<u32, Arc<Slot>>>,
    palette: Mutex<Vec<u32>>,
    clipboard: AtomicBool,
    /// Something was typed, and how often terminals had something to say.
    typed: Notify,
    heard: AtomicUsize,
    /// What its copies completed, for those that go on.
    brought: files::Brought,
}
impl Shared {
    fn emit(&self, value: Value) {
        let text = value.to_string();
        (self.callback)(self.user, NEWS, 0, text.as_ptr(), text.len());
    }
    /// A remark for the person that changes nothing.
    fn note(&self, text: &str) {
        self.emit(json!({"event":"note","text":text}));
    }
    /// None once the person cancels or the connection is given up.
    async fn ask(&self, mut question: Value) -> Option<Value> {
        let id = self.next.fetch_add(1, Relaxed);
        let (tell, told) = oneshot::channel();
        lock(&self.questions).insert(id, tell);
        question["event"] = json!("question");
        question["id"] = json!(id);
        self.emit(question);
        told.await.ok().filter(|answer| answer["cancel"] != true)
    }
}
/// Secrets that worked, so that a lost connection can come back by itself.
/// They stay in memory and end with the window.
#[derive(Default)]
pub struct Memory(Mutex<HashMap<String, Zeroizing<String>>>);
impl Memory {
    fn get(&self, name: &str) -> Option<Zeroizing<String>> {
        lock(&self.0).get(name).cloned()
    }
    fn keep(&self, name: String, secret: Zeroizing<String>) {
        lock(&self.0).insert(name, secret);
    }
    fn drop(&self, name: &str) {
        lock(&self.0).remove(name);
    }
}

enum Typed {
    Bytes(Vec<u8>),
    /// What the terminal itself answers, such as where its cursor is.
    Answer(Vec<u8>),
    Size(WindowSize),
    Signal(Sig),
}
/// One terminal. It outlives the shell in it.
pub struct Slot {
    id: u32,
    shared: std::sync::Weak<Shared>,
    screen: Mutex<Option<Screen>>,
    size: Mutex<WindowSize>,
    input: Mutex<Option<mpsc::UnboundedSender<Typed>>>,
    drawn: AtomicBool,
    /// Bytes of answers that wait to be sent.
    owed: AtomicUsize,
    /// What programs reported since the last picture. Only the newest counts,
    /// so a flood of them costs nothing.
    reports: Mutex<News>,
}
#[derive(Default)]
struct News {
    title: Option<Option<String>>,
    copy: Option<String>,
    bell: bool,
}
impl Slot {
    fn send(&self, typed: Typed) -> bool {
        lock(&self.input).as_ref().is_some_and(|to| to.send(typed).is_ok())
    }
    fn with<R>(&self, act: impl FnOnce(&mut Screen) -> R) -> Option<R> {
        // The window calls this from C. A fault in here must not end the app.
        std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            lock(&self.screen).as_mut().map(act)
        }))
        .ok()
        .flatten()
    }
    /// The window hears of a change once, until it takes the picture.
    fn changed(&self) {
        if self.drawn.swap(false, Relaxed)
            && let Some(shared) = self.shared.upgrade()
        {
            (shared.callback)(shared.user, PICTURE, self.id, std::ptr::null(), 0);
        }
    }
    fn news(&self, what: &str, value: Value) {
        if let Some(shared) = self.shared.upgrade() {
            shared.emit(json!({"event":what,"shell":self.id,"value":value}));
        }
    }
}
struct Reports(std::sync::Weak<Slot>);
impl Outlet for Reports {
    fn reply(&self, bytes: Vec<u8>) {
        if let Some(slot) = self.0.upgrade() {
            // A server that asks without listening gets no more answers.
            let size = bytes.len();
            if slot.owed.fetch_add(size, Relaxed) > 64 * 1024 || !slot.send(Typed::Answer(bytes)) {
                slot.owed.fetch_sub(size, Relaxed);
            }
        }
    }
    fn title(&self, text: Option<String>) {
        let clean = |t: String| t.chars().filter(|c| !c.is_control()).take(200).collect::<String>();
        if let Some(slot) = self.0.upgrade() {
            lock(&slot.reports).title = Some(text.map(clean));
        }
    }
    fn copy(&self, text: String) {
        if let Some(slot) = self.0.upgrade().filter(|_| text.len() <= 1024 * 1024) {
            lock(&slot.reports).copy = Some(text);
        }
    }
    fn bell(&self) {
        if let Some(slot) = self.0.upgrade() {
            lock(&slot.reports).bell = true;
        }
    }
    fn color(&self, index: usize) -> u32 {
        let shared = self.0.upgrade().and_then(|slot| slot.shared.upgrade());
        shared.map_or(0, |s| lock(&s.palette).get(index).copied().unwrap_or(0) & 0xff_ffff)
    }
    fn window(&self) -> WindowSize {
        self.0.upgrade().map_or(
            WindowSize {
                num_lines: 24,
                num_cols: 80,
                cell_width: 8,
                cell_height: 16,
            },
            |slot| *lock(&slot.size),
        )
    }
}

struct Settings {
    /// The computers on the way, then the one to reach.
    accounts: Vec<Account>,
    door: Option<door::Visit>,
    trust: Trust,
    agent: Option<String>,
    forward_agent: bool,
    x11: bool,
    compress: bool,
    keepalive: u64,
    terminal: String,
    environment: Vec<(String, String)>,
}
fn text(value: &Value) -> String {
    value.as_str().unwrap_or_default().to_owned()
}
fn number<T: TryFrom<u64>>(value: &Value) -> Option<T> {
    value.as_u64().and_then(|n| n.try_into().ok())
}
impl Settings {
    fn read(value: &Value) -> Option<Self> {
        let paths = |v: &Value| -> Vec<PathBuf> {
            let list = v.as_array().map(Vec::as_slice).unwrap_or_default();
            list.iter().filter_map(|p| p.as_str().map(PathBuf::from)).collect()
        };
        let account = |v: &Value| -> Option<Account> {
            Some(Account {
                host: v["host"].as_str().filter(|h| !h.is_empty() && h.len() < 256)?.to_owned(),
                port: number(&v["port"]).filter(|p| *p > 0)?,
                user: v["user"].as_str().filter(|u| !u.is_empty())?.to_owned(),
                keys: paths(&v["keys"]),
                only: v["only"] == true,
                password: v["password"].as_str().map(|p| Zeroizing::new(p.to_owned())),
                step: 0,
            })
        };
        let mut accounts = Vec::new();
        for jump in value["jumps"].as_array().map(Vec::as_slice).unwrap_or_default() {
            accounts.push(account(jump)?);
        }
        accounts.push(account(value)?);
        for (step, account) in accounts.iter_mut().enumerate() {
            account.step = step;
        }
        let door = match &value["door"] {
            Value::Null => None,
            door => Some(door::Visit::read(door)?),
        };
        Some(Self {
            accounts,
            door,
            trust: Trust {
                own: PathBuf::from(value["trusted"].as_str()?),
                others: paths(&value["knownHosts"]),
            },
            agent: value["agent"].as_str().map(str::to_owned),
            forward_agent: value["forwardAgent"] == true,
            x11: value["x11"] == true,
            compress: value["compress"] == true,
            keepalive: number(&value["keepalive"]).unwrap_or(15),
            terminal: value["terminal"].as_str().unwrap_or("xterm-256color").to_owned(),
            environment: value["environment"]
                .as_object()
                .map(|all| all.iter().map(|(k, v)| (k.clone(), text(v))).collect())
                .unwrap_or_default(),
        })
    }
    fn config(&self, account: &Account) -> Arc<client::Config> {
        let title = self.title(account);
        let mut preferred = if self.compress {
            Preferred {
                compression: Cow::Borrowed(&[compression::ZLIB_LEGACY, compression::ZLIB, compression::NONE]),
                ..Preferred::DEFAULT
            }
        } else {
            Preferred {
                compression: Cow::Borrowed(&[compression::NONE, compression::ZLIB_LEGACY]),
                ..Preferred::DEFAULT
            }
        };
        // Kinds of keys on record first, as OpenSSH does.
        let known = self.trust.kinds(&title);
        let rsa = |a: &Algorithm| matches!(a, Algorithm::Rsa { .. });
        let mut kinds = preferred.key.to_vec();
        kinds.sort_by_key(|k| !known.iter().any(|n| n == k || (rsa(n) && rsa(k))));
        if self.trust.has_authority(&title) {
            preferred.host_key_certificates = Cow::Owned(kinds.clone());
        }
        preferred.key = Cow::Owned(kinds);
        Arc::new(client::Config {
            preferred,
            keepalive_interval: (self.keepalive > 0).then(|| Duration::from_secs(self.keepalive)),
            keepalive_max: 3,
            window_size: PIPE,
            // Never the limit: the window ends first unless the pieces are tiny.
            channel_buffer_size: 32 * 1024,
            ..Default::default()
        })
    }
    /// Through FluxDesk the name says which computer it is, wherever it is.
    fn title(&self, account: &Account) -> String {
        match &self.door {
            Some(visit) if self.accounts.len() == 1 => visit.title(),
            _ => title(&account.host, account.port),
        }
    }
}

/// The other end of one SSH connection, as russh calls it.
pub struct Client {
    shared: Arc<Shared>,
    trust: Trust,
    title: String,
    host: String,
    /// FluxDesk already proved which computer this is.
    proven: bool,
    refused: Arc<Mutex<Option<String>>>,
    gone: mpsc::UnboundedSender<String>,
    /// Only the connection that was asked for forwards anything.
    ways: Option<Arc<forward::Ways>>,
    /// Shown with the connection's state.
    facts: Arc<Mutex<Value>>,
}
impl Client {
    async fn judge(&self, server: &PublicKeyOrCertificate) -> Result<(), String> {
        if let Some(certificate) = server.certificate()
            && self.trust.vouched(&self.title, &self.host, certificate)
        {
            return Ok(());
        }
        let key = server.public_key();
        let print = key.fingerprint(HashAlg::Sha256).to_string();
        let kind = key.algorithm().to_string();
        lock(&self.facts)["hostKey"] = json!(format!("{kind} {print}"));
        if let Some(why) = self.trust.unreadable() {
            self.shared.note(&why);
        }
        let verdict = self.trust.check(&self.title, &key);
        let mut question = json!({"type":"hostkey","host":self.host,"title":self.title,"kind":kind,"fingerprint":print});
        match verdict {
            Verdict::Known => return Ok(()),
            Verdict::Revoked => {
                return Err(format!("The key of {} is marked as revoked in known_hosts, so nothing was sent to it.", self.host));
            }
            _ if self.proven => {
                let _ = self.trust.learn(&self.title, &key);
                return Ok(());
            }
            Verdict::New { others } => {
                question["changed"] = json!(false);
                question["others"] = json!(others);
            }
            Verdict::Changed { place, old } => {
                question["changed"] = json!(true);
                question["place"] = json!(place);
                question["old"] = json!(old);
            }
        }
        let answer = self.shared.ask(question).await;
        let answer = answer.as_ref().and_then(|a| a["trust"].as_str());
        match answer {
            Some("always") => {
                if let Err(e) = self.trust.learn(&self.title, &key) {
                    self.shared.note(&format!("The key could not be remembered: {e}"));
                }
                Ok(())
            }
            Some("once") => Ok(()),
            _ => Err("The key of that computer was not trusted.".into()),
        }
    }
}
impl client::Handler for Client {
    type Error = russh::Error;
    async fn auth_banner(&mut self, banner: &str, _: &mut Session) -> Result<(), Self::Error> {
        let banner: String = banner.chars().take(16_384).collect();
        self.shared.emit(json!({"event":"banner","text":banner}));
        Ok(())
    }
    async fn check_server_key(&mut self, key: &PublicKeyOrCertificate) -> Result<bool, Self::Error> {
        match self.judge(key).await {
            Ok(()) => Ok(true),
            Err(why) => {
                *lock(&self.refused) = Some(why);
                Ok(false)
            }
        }
    }
    async fn kex_done(
        &mut self,
        _: Option<&[u8]>,
        names: &russh::Names,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        let mut facts = lock(&self.facts);
        facts["exchange"] = json!(names.kex.as_ref());
        facts["cipher"] = json!(names.server_cipher.as_ref());
        Ok(())
    }
    async fn server_channel_open_forwarded_tcpip(
        &mut self,
        channel: Channel<Msg>,
        address: &str,
        port: u32,
        _: &str,
        _: u32,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        match &self.ways {
            Some(ways) => ways.arrived(address, port, channel, reply),
            None => reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await,
        }
        Ok(())
    }
    async fn server_channel_open_agent_forward(
        &mut self,
        channel: Channel<Msg>,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        match &self.ways {
            Some(ways) => ways.agent(channel, reply),
            None => reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await,
        }
        Ok(())
    }
    async fn server_channel_open_x11(
        &mut self,
        channel: Channel<Msg>,
        _: &str,
        _: u32,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        match &self.ways {
            Some(ways) => ways.window(channel, reply),
            None => reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await,
        }
        Ok(())
    }
    // russh would accept these. A server has no business opening them.
    async fn server_channel_open_session(
        &mut self,
        _: Channel<Msg>,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await;
        Ok(())
    }
    async fn server_channel_open_direct_tcpip(
        &mut self,
        _: Channel<Msg>,
        _: &str,
        _: u32,
        _: &str,
        _: u32,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await;
        Ok(())
    }
    async fn server_channel_open_direct_streamlocal(
        &mut self,
        _: Channel<Msg>,
        _: &str,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await;
        Ok(())
    }
    async fn server_channel_open_forwarded_streamlocal(
        &mut self,
        _: Channel<Msg>,
        _: &str,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        reply.reject(ChannelOpenFailure::AdministrativelyProhibited).await;
        Ok(())
    }
    async fn disconnected(&mut self, reason: DisconnectReason<Self::Error>) -> Result<(), Self::Error> {
        match reason {
            DisconnectReason::ReceivedDisconnect(info) => {
                let message: String = info.message.chars().filter(|c| !c.is_control()).take(300).collect();
                let _ = self.gone.send(format!("The server ended the connection: {message}"));
                Ok(())
            }
            DisconnectReason::Error(e) => {
                let _ = self.gone.send(explain(&e));
                Err(e)
            }
        }
    }
}
fn explain(error: &russh::Error) -> String {
    use russh::Error::*;
    match error {
        KeepaliveTimeout => "The other computer stopped answering.".into(),
        HUP | Disconnect | SendError => "The connection was closed.".into(),
        NoCommonAlgo { ours, theirs, .. } => format!(
            "This server only offers methods that are no longer considered safe ({}). FluxDesk supports: {}.",
            theirs.join(", "),
            ours.join(", ")
        ),
        IO(e) => format!("The connection was lost: {e}."),
        e => format!("The connection ended: {e}."),
    }
}

/// An open connection. The ones it goes through live as long as it does.
struct Line {
    handle: Arc<Handle<Client>>,
    gone: mpsc::UnboundedReceiver<String>,
    ways: Arc<forward::Ways>,
    facts: Value,
    _through: Vec<Handle<Client>>,
    _door: Option<door::Passage>,
}
/// Goes on reading while a write has to wait. russh does one after the other,
/// and OpenSSH's server stops reading while its own output waits. With much to
/// say in both directions each would wait for the other, for good.
struct Eager<S> {
    stream: S,
    /// How long a write may wait while nothing arrives either. russh sends no
    /// keepalive during one, so a dead network would go unnoticed.
    patience: Option<Duration>,
    /// More than all windows of a busy connection together.
    most: usize,
    stuck: Option<Pin<Box<tokio::time::Sleep>>>,
    inbox: VecDeque<u8>,
    over: Option<io::Result<()>>,
}
impl<S: Stream> Eager<S> {
    fn new(stream: S, patience: Option<Duration>, most: usize) -> Self {
        Self {
            stream,
            patience,
            most,
            stuck: None,
            inbox: VecDeque::new(),
            over: None,
        }
    }
    /// Whether the other side can still be there while a write waits.
    fn waits<T>(&mut self, cx: &mut Context<'_>, result: Poll<io::Result<T>>) -> Poll<io::Result<T>> {
        if result.is_ready() {
            self.stuck = None;
            return result;
        }
        let before = self.inbox.len();
        self.gather(cx);
        if self.inbox.len() != before {
            self.stuck = None;
        }
        if let Some(limit) = self.patience {
            let sleep = self.stuck.get_or_insert_with(|| Box::pin(tokio::time::sleep(limit)));
            if sleep.as_mut().poll(cx).is_ready() {
                return Poll::Ready(Err(io::ErrorKind::TimedOut.into()));
            }
        }
        result
    }
    fn gather(&mut self, cx: &mut Context<'_>) {
        let mut piece = [0u8; 16 * 1024];
        while self.over.is_none() && self.inbox.len() < self.most {
            let mut part = ReadBuf::new(&mut piece);
            match Pin::new(&mut self.stream).poll_read(cx, &mut part) {
                Poll::Pending => return,
                Poll::Ready(Ok(())) if part.filled().is_empty() => self.over = Some(Ok(())),
                Poll::Ready(Ok(())) => self.inbox.extend(part.filled()),
                Poll::Ready(Err(e)) => self.over = Some(Err(e)),
            }
        }
    }
}
impl<S: Stream> AsyncRead for Eager<S> {
    fn poll_read(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<io::Result<()>> {
        if !self.inbox.is_empty() {
            let (front, _) = self.inbox.as_slices();
            let n = front.len().min(buf.remaining());
            buf.put_slice(&front[..n]);
            self.inbox.drain(..n);
            return Poll::Ready(Ok(()));
        }
        // What was kept in memory for a moment is given back.
        if self.inbox.capacity() > 1024 * 1024 {
            self.inbox = VecDeque::new();
        }
        match self.over.take() {
            Some(result) => Poll::Ready(result),
            None => Pin::new(&mut self.stream).poll_read(cx, buf),
        }
    }
}
impl<S: Stream> AsyncWrite for Eager<S> {
    fn poll_write(mut self: Pin<&mut Self>, cx: &mut Context<'_>, buf: &[u8]) -> Poll<io::Result<usize>> {
        let result = Pin::new(&mut self.stream).poll_write(cx, buf);
        self.waits(cx, result)
    }
    fn poll_flush(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        let result = Pin::new(&mut self.stream).poll_flush(cx);
        self.waits(cx, result)
    }
    fn poll_shutdown(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<io::Result<()>> {
        Pin::new(&mut self.stream).poll_shutdown(cx)
    }
}
trait Stream: AsyncRead + AsyncWrite + Unpin + Send {}
impl<T: AsyncRead + AsyncWrite + Unpin + Send> Stream for T {}

/// Returns once no question has waited for the person for this long.
async fn silence(shared: &Shared, limit: Duration) {
    let step = Duration::from_millis(100);
    let mut passed = Duration::ZERO;
    while passed < limit {
        tokio::time::sleep(step).await;
        passed = if lock(&shared.questions).is_empty() {
            passed + step
        } else {
            Duration::ZERO
        };
    }
}
/// All addresses of a name, each a moment after the one before it, or as soon
/// as that one has failed. One that leads nowhere must not use up the time of
/// the others.
async fn dial(host: &str, port: u16) -> io::Result<TcpStream> {
    let (six, four): (Vec<_>, Vec<_>) = tokio::net::lookup_host((host, port)).await?.partition(|a| a.is_ipv6());
    let mut order = Vec::new();
    for i in 0..six.len().max(four.len()) {
        order.extend(six.get(i).into_iter().chain(four.get(i)).copied());
    }
    let mut order = order.into_iter().take(16);
    let (mut tries, mut last) = (JoinSet::new(), io::Error::from(io::ErrorKind::NotFound));
    loop {
        let next = order.next();
        let more = next.is_some();
        if let Some(address) = next {
            tries.spawn(TcpStream::connect(address));
        }
        tokio::select! {
            done = tries.join_next() => match done {
                Some(Ok(Ok(stream))) => return Ok(stream),
                Some(Ok(Err(e))) => last = e,
                Some(Err(_)) => {}
                None => return Err(last),
            },
            () = sleep(Duration::from_millis(250)), if more => {}
        }
    }
}
/// Both ways until each has ended, in pieces that fill a message. Every
/// message costs the same, however little is in it.
async fn both_ways<A, B>(a: &mut A, b: &mut B)
where
    A: AsyncRead + AsyncWrite + Unpin + ?Sized,
    B: AsyncRead + AsyncWrite + Unpin + ?Sized,
{
    let _ = io::copy_bidirectional_with_sizes(a, b, 32 * 1024, 32 * 1024).await;
}
async fn reach(host: &str, port: u16) -> Result<TcpStream, String> {
    let failed = |e: std::io::Error| match e.kind() {
        std::io::ErrorKind::ConnectionRefused => {
            format!("{host} is there, but nothing answers on port {port}. Is its SSH server on?")
        }
        _ => format!("Could not reach {host} on port {port}: {e}."),
    };
    let stream = timeout(REACH, dial(host, port))
        .await
        .map_err(|_| format!("{host} did not answer on port {port}."))?
        .map_err(failed)?;
    let _ = stream.set_nodelay(true);
    Ok(stream)
}
/// Why there is no connection, and whether trying again could change that.
struct Trouble {
    text: String,
    passing: bool,
}
/// The person said no, or the other side did. Asking again would only annoy.
fn settled(text: String) -> Trouble {
    Trouble {
        text,
        passing: false,
    }
}
fn passing(text: String) -> Trouble {
    Trouble {
        text,
        passing: true,
    }
}
async fn connect(shared: &Arc<Shared>, settings: &Settings, memory: &Memory) -> Result<Line, Trouble> {
    let say = |text: String| shared.emit(json!({"event":"state","state":"connecting","text":text}));
    let mut through: Vec<Handle<Client>> = Vec::new();
    let mut passage = None;
    let last = settings.accounts.len() - 1;
    for (i, account) in settings.accounts.iter().enumerate() {
        say(format!("Connecting to {}…", account.host));
        let stream: Box<dyn Stream> = if let Some(before) = through.last() {
            let channel = timeout(
                REACH,
                before.channel_open_direct_tcpip(&account.host, account.port.into(), "127.0.0.1", 0),
            )
            .await
            .map_err(|_| passing(format!("{} did not answer on port {}.", account.host, account.port)))?
            .map_err(|e| {
                let before = &settings.accounts[i - 1].host;
                passing(format!("{before} could not reach {} on port {}: {e}.", account.host, account.port))
            })?;
            Box::new(channel.into_stream())
        } else if let Some(visit) = &settings.door {
            let (stream, way) = visit.enter().await.map_err(|(text, passing)| Trouble { text, passing })?;
            passage = Some(way);
            Box::new(stream)
        } else {
            Box::new(reach(&account.host, account.port).await.map_err(passing)?)
        };
        let (gone, left) = mpsc::unbounded_channel();
        let refused = Arc::new(Mutex::new(None));
        let facts = Arc::new(Mutex::new(json!({})));
        let ways = (i == last).then(|| {
            Arc::new(forward::Ways::new(
                shared.clone(),
                settings.agent.clone().filter(|_| settings.forward_agent),
                settings.x11,
            ))
        });
        let client = Client {
            shared: shared.clone(),
            trust: settings.trust.clone(),
            title: settings.title(account),
            host: account.host.clone(),
            proven: settings.door.is_some() && i == 0,
            refused: refused.clone(),
            gone,
            ways: ways.clone(),
            facts: facts.clone(),
        };
        let patience = (settings.keepalive > 0).then(|| Duration::from_secs(settings.keepalive * 3));
        let handshake = client::connect_stream(settings.config(account), Eager::new(stream, patience, 256 * 1024 * 1024), client);
        // The person may take a while over the key, and that time does not count.
        let quiet = || passing(format!("{} stopped answering while the connection was being set up.", account.host));
        let handshake = tokio::select! {
            result = handshake => result,
            _ = silence(shared, SILENCE) => return Err(quiet()),
        };
        let mut handle = handshake.map_err(|e| {
            if let Some(why) = lock(&refused).take() {
                return settled(why);
            }
            match &e {
                russh::Error::Disconnect | russh::Error::HUP => {
                    passing(format!("{} closed the connection at once.", account.host))
                }
                russh::Error::NoCommonAlgo { .. } => settled(explain(&e)),
                e => passing(explain(e)),
            }
        })?;
        say(format!("Signing in as {}…", account.user));
        let sign_in = SignIn {
            shared,
            memory,
            account,
            agent: settings.agent.as_deref(),
        };
        // An agent may wait for a touch or a password of its own.
        let signed = tokio::select! {
            result = sign_in.run(&mut handle) => result,
            _ = silence(shared, SILENCE * 4) => return Err(quiet()),
        };
        if let Err(text) = signed {
            // A line that broke in the middle says nothing about the account.
            let broke = text.starts_with(auth::ENDED);
            return Err(Trouble {
                text,
                passing: broke,
            });
        }
        if let Some(ways) = ways {
            let facts = lock(&facts).clone();
            return Ok(Line {
                handle: Arc::new(handle),
                gone: left,
                ways,
                facts,
                _through: through,
                _door: passage,
            });
        }
        through.push(handle);
    }
    Err(settled("There is no computer to connect to.".into()))
}

#[derive(Clone, Default)]
struct Shell {
    command: String,
}
/// Run one shell in its terminal until it ends. The exit status, if any.
async fn shell(
    line: Arc<Handle<Client>>,
    ways: Arc<forward::Ways>,
    slot: Arc<Slot>,
    what: Shell,
    terminal: String,
    environment: Vec<(String, String)>,
) -> Result<Value, String> {
    let failed = |e: russh::Error| format!("The server did not open a terminal: {e}.");
    let channel = line.channel_open_session_with_window(SHOWN).await.map_err(failed)?;
    if ways.lends_agent() {
        let _ = channel.agent_forward(false).await;
    }
    if let Some(cookie) = ways.cookie() {
        let _ = channel.request_x11(false, false, "MIT-MAGIC-COOKIE-1", cookie, 0).await;
    }
    for (name, value) in &environment {
        let _ = channel.set_env(false, name, value).await;
    }
    let size = *lock(&slot.size);
    let wide = |cells: u16, each: u16| u32::from(cells) * u32::from(each);
    channel
        .request_pty(
            false,
            &terminal,
            size.num_cols.into(),
            size.num_lines.into(),
            wide(size.num_cols, size.cell_width),
            wide(size.num_lines, size.cell_height),
            &MODES,
        )
        .await
        .map_err(failed)?;
    if what.command.is_empty() {
        channel.request_shell(true).await.map_err(failed)?;
    } else {
        channel.exec(true, what.command).await.map_err(failed)?;
    }
    let (mut read, write) = channel.split();
    let (tell, mut told) = mpsc::unbounded_channel();
    *lock(&slot.input) = Some(tell);
    // Typing waits apart from reading. A program that does not read its input
    // must not keep its own output from arriving.
    let mut typing = JoinSet::new();
    let answers = slot.clone();
    typing.spawn(async move {
        while let Some(typed) = told.recv().await {
            let sent = match typed {
                Typed::Bytes(bytes) => write.data_bytes(bytes).await,
                Typed::Answer(bytes) => {
                    let size = bytes.len();
                    let sent = write.data_bytes(bytes).await;
                    answers.owed.fetch_sub(size, Relaxed);
                    sent
                }
                Typed::Size(s) => {
                    let (x, y) = (wide(s.num_cols, s.cell_width), wide(s.num_lines, s.cell_height));
                    write.window_change(s.num_cols.into(), s.num_lines.into(), x, y).await
                }
                Typed::Signal(signal) => write.signal(signal).await,
            };
            if sent.is_err() {
                return;
            }
        }
        // The tab is gone. The program in it has to hear of that.
        let _ = write.close().await;
    });
    slot.news("shell", json!({"state":"open"}));
    let mut end = json!({"state":"ended"});
    loop {
        let held = slot.with(|s| s.held_until()).flatten();
        let message = tokio::select! {
            message = read.wait() => message,
            _ = sleep_until(held.map_or_else(Instant::now, Instant::from_std)), if held.is_some() => {
                slot.with(|s| s.release());
                slot.changed();
                continue;
            }
        };
        match message {
            Some(ChannelMsg::Data { data } | ChannelMsg::ExtendedData { data, .. }) => {
                slot.with(|s| s.feed(&data));
                slot.changed();
                if let Some(shared) = slot.shared.upgrade() {
                    shared.heard.fetch_add(1, Relaxed);
                }
                // Let the window and the keyboard in between, under a flood too.
                tokio::task::yield_now().await;
            }
            Some(ChannelMsg::ExitStatus { exit_status }) => end["status"] = json!(exit_status),
            Some(ChannelMsg::ExitSignal { signal_name, .. }) => end["signal"] = json!(format!("{signal_name:?}")),
            Some(ChannelMsg::Failure) => {
                return Err("The server refused to start a shell for this account.".into());
            }
            Some(ChannelMsg::Close) => return Ok(end),
            // Without a word from the server, only the connection is gone.
            None if end["status"].is_null() && end["signal"].is_null() => return Ok(json!({"state":"cut"})),
            None => return Ok(end),
            _ => {}
        }
    }
}

/// Whatever is to be open, also after coming back.
#[derive(Default)]
struct Wanted {
    shells: BTreeMap<u32, Shell>,
    tunnels: BTreeMap<u32, Tunnel>,
    /// Someone looks at files or copies some.
    files: bool,
}
enum End {
    Left,
    Lost(String),
    /// The person did not want to wait for this connection any longer.
    Again,
}
/// Typing without an answer looks like a frozen window. Ask the server whether
/// it is there, and tell the window for as long as it is not.
async fn attend(shared: Arc<Shared>, server: Arc<Handle<Client>>) {
    loop {
        shared.typed.notified().await;
        let before = shared.heard.load(Relaxed);
        // Most of what is typed is echoed. A password is not, so ask then.
        sleep(QUIET / 3).await;
        if shared.heard.load(Relaxed) != before {
            continue;
        }
        let ping = server.send_ping();
        tokio::pin!(ping);
        if timeout(QUIET / 3 * 2, &mut ping).await.is_err() && shared.heard.load(Relaxed) == before {
            shared.emit(json!({"event":"silent","silent":true}));
            // Output counts as well, for a server that ignores the question.
            while shared.heard.load(Relaxed) == before {
                if timeout(Duration::from_millis(200), &mut ping).await.is_ok() {
                    if server.is_closed() {
                        // The connection is gone, which is told elsewhere.
                        return std::future::pending().await;
                    }
                    break;
                }
            }
            shared.emit(json!({"event":"silent","silent":false}));
        }
    }
}
/// A command does not run a second time. It may have done its work.
fn drop_commands(shared: &Shared, wanted: &mut Wanted) {
    wanted.shells.retain(|id, what| {
        if !what.command.is_empty() && let Some(slot) = lock(&shared.slots).get(id) {
            slot.news("shell", json!({"state":"failed","text":"The connection was lost while the command ran. FluxDesk does not run it again by itself."}));
        }
        what.command.is_empty()
    });
}
async fn serve(
    shared: &Arc<Shared>,
    settings: &Settings,
    mut line: Line,
    wanted: &mut Wanted,
    orders: &mut mpsc::UnboundedReceiver<Value>,
) -> End {
    let mut shells = JoinSet::new();
    let mut tunnels = Tunnels::new(shared.clone(), line.handle.clone(), line.ways.clone());
    let place = settings.accounts.last().map(|a| settings.title(a)).unwrap_or_default();
    let files = files::Files::new(shared.clone(), line.handle.clone(), place);
    let runs = run::Runs::new(shared.clone(), line.handle.clone());
    type Done = std::result::Result<(Arc<Slot>, Result<Value, String>), tokio::task::JoinError>;
    let settle = |done: Done, wanted: &mut Wanted| {
        let Ok((slot, end)) = done else { return };
        let end = end.unwrap_or_else(|text| json!({"state":"failed","text":text}));
        if end["state"] == "cut" {
            return;
        }
        wanted.shells.remove(&slot.id);
        slot.news("shell", end);
    };
    let open = |shells: &mut JoinSet<_>, id: u32, what: Shell| {
        let Some(slot) = lock(&shared.slots).get(&id).cloned() else {
            return;
        };
        let (handle, ways) = (line.handle.clone(), line.ways.clone());
        let (terminal, environment) = (settings.terminal.clone(), settings.environment.clone());
        shells.spawn(async move {
            // In a task of its own, so that a fault in it is told like any other end.
            let work = shell(handle, ways, slot.clone(), what, terminal, environment);
            let mut task = JoinSet::new();
            task.spawn(work);
            let end = match task.join_next().await {
                Some(Ok(end)) => end,
                _ => Err("The terminal ended with an error.".to_owned()),
            };
            *lock(&slot.input) = None;
            (slot, end)
        });
    };
    for (id, what) in &wanted.shells {
        open(&mut shells, *id, what.clone());
    }
    for (id, tunnel) in &wanted.tunnels {
        tunnels.open(*id, tunnel.clone());
    }
    let attention = attend(shared.clone(), line.handle.clone());
    tokio::pin!(attention);
    loop {
        tokio::select! {
            order = orders.recv() => {
                let Some(order) = order else {
                    files.leave().await;
                    let bye = line.handle.disconnect(Disconnect::ByApplication, "", "en");
                    let _ = timeout(Duration::from_millis(300), bye).await;
                    return End::Left;
                };
                let id = number(&order["id"]).unwrap_or(0);
                match order["do"].as_str().unwrap_or_default() {
                    "shell" => {
                        let what = Shell { command: text(&order["command"]) };
                        wanted.shells.insert(id, what.clone());
                        open(&mut shells, id, what);
                    }
                    "end-shell" => {
                        wanted.shells.remove(&id);
                        if let Some(slot) = lock(&shared.slots).remove(&id) {
                            *lock(&slot.input) = None;
                        }
                    }
                    "tunnel" => if let Some(tunnel) = Tunnel::read(&order) {
                        wanted.tunnels.insert(id, tunnel.clone());
                        tunnels.open(id, tunnel);
                    },
                    "end-tunnel" => {
                        wanted.tunnels.remove(&id);
                        tunnels.close(id);
                    }
                    "files" => {
                        wanted.files = true;
                        files.order(id, order);
                    }
                    "end-files" => wanted.files = false,
                    "run" => runs.order(id, order),
                    "end-run" => runs.stop(id),
                    "reconnect" => {
                        let bye = line.handle.disconnect(Disconnect::ByApplication, "", "en");
                        let _ = timeout(Duration::from_millis(300), bye).await;
                        drop_commands(shared, wanted);
                        return End::Again;
                    }
                    _ => {}
                }
            }
            () = &mut attention => {}
            Some(done) = shells.join_next(), if !shells.is_empty() => settle(done, wanted),
            why = line.gone.recv() => {
                // A shell that ended with the connection is not opened again.
                while let Ok(Some(done)) = timeout(Duration::from_millis(300), shells.join_next()).await {
                    settle(done, wanted);
                }
                drop_commands(shared, wanted);
                return End::Lost(why.unwrap_or_else(|| "The connection was lost.".into()));
            }
        }
    }
}
enum Wish {
    Again,
    Stay,
    Nothing,
}
/// An order while there is no connection. What is to be open waits for one.
fn heed(shared: &Shared, wanted: &mut Wanted, order: &Value) -> Wish {
    let id = number(&order["id"]).unwrap_or(0);
    match order["do"].as_str().unwrap_or_default() {
        "reconnect" => return Wish::Again,
        "stay" => return Wish::Stay,
        "shell" => {
            wanted.shells.insert(id, Shell { command: text(&order["command"]) });
        }
        "end-shell" => {
            wanted.shells.remove(&id);
            lock(&shared.slots).remove(&id);
        }
        "tunnel" => {
            if let Some(tunnel) = Tunnel::read(order) {
                wanted.tunnels.insert(id, tunnel);
            }
        }
        "end-tunnel" => {
            wanted.tunnels.remove(&id);
        }
        "files" => {
            wanted.files = true;
            shared.emit(json!({"event":"files","id":id,"error":"Not connected.","lost":true}));
        }
        "end-files" => wanted.files = false,
        "run" => shared.emit(run::refused(id, "Not connected.")),
        _ => {}
    }
    Wish::Nothing
}
async fn live(
    shared: Arc<Shared>,
    settings: Settings,
    mut orders: mpsc::UnboundedReceiver<Value>,
    mut stop: watch::Receiver<bool>,
) {
    let memory = Memory::default();
    let mut wanted = Wanted::default();
    let (mut tries, mut before) = (0u32, false);
    loop {
        let begun = Instant::now();
        let attempt = connect(&shared, &settings, &memory);
        tokio::pin!(attempt);
        // The person can start over or give up at any moment.
        let result = loop {
            tokio::select! {
                result = &mut attempt => break Some(result),
                _ = stop.changed() => return,
                order = orders.recv() => match order {
                    None => return,
                    Some(order) => match heed(&shared, &mut wanted, &order) {
                        Wish::Again => {tries = 0;break None;}
                        Wish::Stay => break Some(Err(settled("Not connected.".into()))),
                        Wish::Nothing => {}
                    },
                },
            }
        };
        let Some(result) = result else {
            lock(&shared.questions).clear();
            continue;
        };
        lock(&shared.questions).clear();
        let mut now = false;
        let (mut why, mut again) = match result {
            Ok(line) => {
                for id in wanted.shells.keys().filter(|_| before) {
                    if let Some(slot) = lock(&shared.slots).get(id) {
                        slot.with(|s| s.renew("Connected again. This is a new shell."));
                        slot.changed();
                    }
                }
                before = true;
                shared.emit(json!({"event":"state","state":"ready","facts":line.facts}));
                match serve(&shared, &settings, line, &mut wanted, &mut orders).await {
                    End::Left => return,
                    End::Again => {
                        (tries, now) = (0, true);
                        ("The connection was ended.".into(), true)
                    }
                    End::Lost(why) => {
                        // One that ends right after every sign-in is no reason to go on forever.
                        if begun.elapsed() > STEADY {
                            tries = 0;
                        }
                        (why, tries < 12)
                    }
                }
            }
            // Coming back may take a while. A refusal ends that, and so does a
            // first attempt that fails.
            Err(trouble) => (trouble.text, trouble.passing && before && tries < 12),
        };
        for slot in lock(&shared.slots).values() {
            *lock(&slot.input) = None;
        }
        if again && !now && !wanted.files && wanted.shells.is_empty() && wanted.tunnels.is_empty() {
            again = false;
        }
        why = why.replace("..", ".");
        tries += 1;
        let pause = Duration::from_secs(u64::from(tries.min(10)));
        shared.emit(json!({"event":"state","state":if again {"lost"} else {"closed"},"text":why}));
        let mut due = again.then(|| Instant::now() + if now { Duration::ZERO } else { pause });
        loop {
            tokio::select! {
                _ = sleep_until(due.unwrap_or_else(Instant::now)), if due.is_some() => break,
                order = orders.recv() => match order {
                    None => return,
                    Some(order) => match heed(&shared, &mut wanted, &order) {
                        Wish::Again => {tries = 0;break;}
                        Wish::Stay => {
                            due = None;
                            shared.emit(json!({"event":"state","state":"closed","text":why}));
                        }
                        Wish::Nothing => {}
                    },
                }
            }
        }
    }
}

pub struct Ssh {
    shared: Arc<Shared>,
    orders: Option<mpsc::UnboundedSender<Value>>,
    stop: watch::Sender<bool>,
    thread: Option<thread::JoinHandle<()>>,
}
unsafe fn json_from(data: *const u8, len: usize) -> Option<Value> {
    if data.is_null() || len > 16 * 1024 * 1024 {
        return None;
    }
    serde_json::from_slice(unsafe { slice::from_raw_parts(data, len) }).ok()
}
/// Begin a connection. Null if the settings make no sense. The callback comes
/// from the connection's thread, never after fx_ssh_close returned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_open(
    settings: *const u8,
    len: usize,
    user: usize,
    callback: Callback,
) -> *mut Ssh {
    let read = unsafe { json_from(settings, len) };
    let Some(settings) = read.as_ref().and_then(Settings::read) else {
        return std::ptr::null_mut();
    };
    let shared = Arc::new(Shared {
        user,
        callback,
        questions: Default::default(),
        next: AtomicU32::new(1),
        slots: Default::default(),
        palette: Default::default(),
        clipboard: AtomicBool::new(false),
        typed: Notify::new(),
        heard: AtomicUsize::new(0),
        brought: Default::default(),
    });
    let (orders, mut inbox) = mpsc::unbounded_channel();
    let (stop, stopped) = watch::channel(false);
    let (ours, name) = (shared.clone(), "FluxDesk SSH".to_owned());
    let worker = thread::Builder::new().name(name).spawn(move || {
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build();
        match runtime {
            Ok(runtime) => {
                runtime.block_on(async {
                    live(ours, settings, inbox, stopped).await;
                    crate::routes::closed().await;
                });
                runtime.shutdown_timeout(Duration::from_millis(200));
            }
            Err(e) => {
                ours.emit(json!({"event":"state","state":"closed","text":format!("Could not start: {e}.")}));
                while inbox.blocking_recv().is_some() {}
            }
        }
    });
    let Ok(thread) = worker else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Ssh {
        shared,
        orders: Some(orders),
        stop,
        thread: Some(thread),
    }))
}
/// End the connection and wait for its thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_close(ssh: *mut Ssh) {
    if ssh.is_null() {
        return;
    }
    let mut ssh = unsafe { Box::from_raw(ssh) };
    let _ = ssh.stop.send(true);
    drop(ssh.orders.take());
    lock(&ssh.shared.questions).clear();
    if let Some(thread) = ssh.thread.take() {
        let _ = thread.join();
    }
}
/// One order as JSON. Answers and the terminals' own orders act at once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_order(ssh: *const Ssh, order: *const u8, len: usize) -> i32 {
    let (ssh, order) = (unsafe { &*ssh }, unsafe { json_from(order, len) });
    let Some(order) = order else { return 0 };
    let id: u32 = number(&order["id"]).unwrap_or(0);
    match order["do"].as_str().unwrap_or_default() {
        "answer" => {
            let waiting = lock(&ssh.shared.questions).remove(&id);
            return i32::from(waiting.is_some_and(|tell| tell.send(order).is_ok()));
        }
        "palette" => {
            let list = order["colors"].as_array().map(Vec::as_slice).unwrap_or_default();
            *lock(&ssh.shared.palette) = list.iter().map(|c| number(c).unwrap_or(0)).collect();
            return 1;
        }
        "clipboard" => {
            let on = order["on"] == true;
            ssh.shared.clipboard.store(on, Relaxed);
            for slot in lock(&ssh.shared.slots).values() {
                slot.with(|s| s.share_clipboard(on));
            }
            return 1;
        }
        "signal" => {
            let slot = lock(&ssh.shared.slots).get(&id).cloned();
            let signal = match order["signal"].as_str() {
                Some("INT") => Sig::INT,
                Some("KILL") => Sig::KILL,
                _ => Sig::TERM,
            };
            return i32::from(slot.is_some_and(|s| s.send(Typed::Signal(signal))));
        }
        "shell" => {
            let each = |name: &str, usual: u16| number(&order[name]).filter(|n| *n > 0).unwrap_or(usual);
            let size = WindowSize {
                num_cols: each("columns", 80),
                num_lines: each("lines", 24),
                cell_width: each("width", 8),
                cell_height: each("height", 16),
            };
            let slot = Arc::new(Slot {
                id,
                shared: Arc::downgrade(&ssh.shared),
                screen: Mutex::new(None),
                size: Mutex::new(size),
                input: Mutex::new(None),
                drawn: AtomicBool::new(true),
                owed: AtomicUsize::new(0),
                reports: Default::default(),
            });
            let reports = Arc::new(Reports(Arc::downgrade(&slot)));
            let clipboard = ssh.shared.clipboard.load(Relaxed);
            *lock(&slot.screen) = Some(Screen::new(size.num_cols, size.num_lines, reports, clipboard));
            lock(&ssh.shared.slots).insert(id, slot);
        }
        _ => {}
    }
    i32::from(ssh.orders.as_ref().is_some_and(|to| to.send(order).is_ok()))
}
fn slot(ssh: *const Ssh, id: u32) -> Option<Arc<Slot>> {
    lock(&unsafe { &*ssh }.shared.slots).get(&id).cloned()
}
/// What was typed. Zero if no shell is there to get it.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_type(ssh: *const Ssh, id: u32, data: *const u8, len: usize) -> i32 {
    let Some(slot) = slot(ssh, id).filter(|_| len > 0) else {
        return 0;
    };
    let bytes = unsafe { slice::from_raw_parts(data, len) }.to_vec();
    let sent = slot.send(Typed::Bytes(bytes));
    if sent {
        unsafe { &*ssh }.shared.typed.notify_one();
    }
    i32::from(sent)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_resize(ssh: *const Ssh, id: u32, columns: u16, lines: u16, width: u16, height: u16) {
    let Some(slot) = slot(ssh, id).filter(|_| columns > 1 && lines > 0) else {
        return;
    };
    let size = WindowSize {
        num_lines: lines,
        num_cols: columns,
        cell_width: width.max(1),
        cell_height: height.max(1),
    };
    *lock(&slot.size) = size;
    slot.with(|s| s.resize(columns, lines));
    slot.send(Typed::Size(size));
}
type Picture = extern "C" fn(*mut c_void, *const Info, *const Cell, *const Mark, usize);
/// The visible part of a terminal, valid only during the callback.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_picture(ssh: *const Ssh, id: u32, to: *mut c_void, take: Picture) -> i32 {
    let Some(slot) = slot(ssh, id) else { return 0 };
    slot.drawn.store(true, Relaxed);
    let (mut cells, mut marks) = (Vec::new(), Vec::new());
    let Some(info) = slot.with(|s| s.snapshot(&mut cells, &mut marks)) else {
        return 0;
    };
    take(to, &info, cells.as_ptr(), marks.as_ptr(), marks.len());
    let news = std::mem::take(&mut *lock(&slot.reports));
    if let Some(title) = news.title {
        slot.news("title", json!(title));
    }
    if let Some(text) = news.copy {
        slot.news("clipboard", json!(text));
    }
    if news.bell {
        slot.news("bell", Value::Null);
    }
    1
}
/// What the person does with the terminal itself. See terminal.cpp.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_act(ssh: *const Ssh, id: u32, act: i32, a: i32, b: i32, c: i32) {
    if let Some(slot) = slot(ssh, id) {
        slot.with(|s| match act {
            0 => s.scroll(a),
            1 => s.scroll_to(a),
            // `c`: twice the kind, plus one on the right half of the cell.
            2 => s.select(a, b, c & 1 != 0, c >> 1),
            3 => s.extend(a, b, c & 1 != 0),
            4 => s.select_all(),
            5 => s.deselect(),
            6 => s.clear_history(),
            7 => s.reset(),
            _ => {}
        });
    }
}
type Taken = extern "C" fn(*mut c_void, *const u8, usize);
/// Text of a terminal: 0 the selection, 1 everything, 2 the link at a cell.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_text(ssh: *const Ssh, id: u32, what: i32, line: i32, column: i32, to: *mut c_void, take: Taken) {
    let text = slot(ssh, id).and_then(|slot| {
        slot.with(|s| match what {
            0 => s.selection(),
            1 => s.text(),
            _ => s.link(line, column),
        })
    });
    let text = text.unwrap_or_default();
    take(to, text.as_ptr(), text.len());
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_find(ssh: *const Ssh, id: u32, text: *const u8, len: usize, up: i32) -> i32 {
    let text = String::from_utf8_lossy(unsafe { slice::from_raw_parts(text, len) });
    let found = slot(ssh, id).and_then(|slot| slot.with(|s| s.find(&text, up != 0)));
    i32::from(found.unwrap_or(false))
}
/// Make an Ed25519 key pair in `path` and `path`.pub. JSON with the public
/// line or an error. Never replaces a file.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ssh_keygen(order: *const u8, len: usize, to: *mut c_void, take: Taken) {
    let order = unsafe { json_from(order, len) }.unwrap_or_default();
    let result = keygen(&text(&order["path"]), &text(&order["passphrase"]), &text(&order["comment"]));
    let text = match result {
        Ok(line) => json!({"public":line}),
        Err(why) => json!({"error":why}),
    }
    .to_string();
    take(to, text.as_ptr(), text.len());
}
fn keygen(path: &str, passphrase: &str, comment: &str) -> Result<String, String> {
    use russh::keys::{PrivateKey, key::safe_rng, ssh_key::LineEnding};
    use std::io::Write;
    let failed = |e: &dyn std::fmt::Display| format!("Could not create the key: {e}.");
    let comment: String = comment.chars().filter(|c| !c.is_control()).collect();
    let mut rng = safe_rng();
    let mut key = PrivateKey::random(&mut rng, Algorithm::Ed25519).map_err(|e| failed(&e))?;
    key.set_comment(comment);
    let public = key.public_key().to_openssh().map_err(|e| failed(&e))?;
    if !passphrase.is_empty() {
        key = key.encrypt(&mut rng, passphrase).map_err(|e| failed(&e))?;
    }
    let secret = key.to_openssh(LineEnding::LF).map_err(|e| failed(&e))?;
    let path = PathBuf::from(path);
    if let Some(folder) = path.parent().filter(|f| !f.exists()) {
        let mut make = std::fs::DirBuilder::new();
        make.recursive(true);
        #[cfg(unix)]
        std::os::unix::fs::DirBuilderExt::mode(&mut make, 0o700);
        make.create(folder).map_err(|e| failed(&e))?;
    }
    let write = |name: PathBuf, text: &str, private: bool| {
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        std::os::unix::fs::OpenOptionsExt::mode(&mut options, if private { 0o600 } else { 0o644 });
        let _ = private;
        options.open(name).and_then(|mut f| f.write_all(text.as_bytes()))
    };
    let mut half = path.as_os_str().to_owned();
    half.push(".pub");
    if std::path::Path::new(&half).exists() {
        return Err("A public key with this name is already there. Choose another name.".into());
    }
    write(path, &secret, true).map_err(|e| match e.kind() {
        std::io::ErrorKind::AlreadyExists => "A key with this name is already there. Choose another name.".into(),
        _ => failed(&e),
    })?;
    write(half.into(), &format!("{public}\n"), false).map_err(|e| failed(&e))?;
    Ok(public)
}
