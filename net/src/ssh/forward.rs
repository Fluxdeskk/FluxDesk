//! Ways through a connection: ports of this computer that lead to the other
//! network, ports there that lead here, a SOCKS proxy, and what a server may
//! open towards this computer: the key agent and X11 windows, when allowed.
use super::{Client, Shared, Value, auth, json, lock, number, text};
use russh::{
    Channel, ChannelOpenFailure,
    client::{ChannelOpenHandle, Handle, Msg},
};
use std::{
    collections::HashMap,
    path::PathBuf,
    sync::{
        Arc, Mutex,
        atomic::{AtomicUsize, Ordering::Relaxed},
    },
    time::Duration,
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt, copy_bidirectional},
    net::{TcpListener, TcpStream},
    task::{AbortHandle, JoinSet},
    time::timeout,
};

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind {
    Local,
    Remote,
    Dynamic,
}
#[derive(Clone, Debug)]
pub struct Tunnel {
    pub kind: Kind,
    /// Where it listens, here or there.
    pub bind: String,
    pub port: u16,
    /// Where it leads.
    pub host: String,
    pub to: u16,
}
impl Tunnel {
    pub fn read(order: &Value) -> Option<Self> {
        let kind = match order["kind"].as_str()? {
            "local" => Kind::Local,
            "remote" => Kind::Remote,
            "dynamic" => Kind::Dynamic,
            _ => return None,
        };
        let host = text(&order["host"]);
        let to = number(&order["to"]).unwrap_or(0);
        if kind != Kind::Dynamic && (host.is_empty() || to == 0) {
            return None;
        }
        Some(Self {
            kind,
            bind: order["bind"].as_str().filter(|b| !b.is_empty()).unwrap_or("127.0.0.1").to_owned(),
            port: number(&order["port"]).unwrap_or(0),
            host,
            to,
        })
    }
}

/// What the server may open towards this computer.
pub struct Ways {
    shared: Arc<Shared>,
    agent: Option<String>,
    cookie: Option<String>,
    /// Ports there, each with its tunnel, the target here and its visitors.
    remote: Mutex<HashMap<u32, (u32, String, u16, Arc<AtomicUsize>)>>,
}
impl Ways {
    pub fn new(shared: Arc<Shared>, agent: Option<String>, x11: bool) -> Self {
        // The server gets a cookie of our own, never the display's.
        let cookie = (x11 && display().is_some()).then(|| {
            let mut bytes = [0u8; 16];
            rand::Rng::fill_bytes(&mut russh::keys::key::safe_rng(), &mut bytes);
            hex(&bytes)
        });
        if x11 && cookie.is_none() {
            shared.note("X11 forwarding is off, because no X server runs on this computer.");
        }
        Self {
            shared,
            agent,
            cookie,
            remote: Default::default(),
        }
    }
    pub fn lends_agent(&self) -> bool {
        self.agent.is_some()
    }
    pub fn cookie(&self) -> Option<String> {
        self.cookie.clone()
    }
    pub fn arrived(&self, _: &str, port: u32, channel: Channel<Msg>, reply: ChannelOpenHandle) {
        // Only the port says which tunnel it is. Servers write the address in
        // their own way.
        let Some((id, host, to, count)) = lock(&self.remote).get(&port).cloned() else {
            drop(reply);
            return;
        };
        let shared = self.shared.clone();
        tokio::spawn(async move {
            let target = timeout(Duration::from_secs(15), TcpStream::connect((host.as_str(), to))).await;
            let Ok(Ok(mut target)) = target else {
                reply.reject(ChannelOpenFailure::ConnectFailed).await;
                shared.emit(json!({"event":"tunnel","id":id,"warning":format!("Nothing answered on {host}, port {to}.")}));
                return;
            };
            let _ = target.set_nodelay(true);
            reply.accept().await;
            visit(&shared, id, &count, async {
                let _ = copy_bidirectional(&mut channel.into_stream(), &mut target).await;
            })
            .await;
        });
    }
    pub fn agent(&self, channel: Channel<Msg>, reply: ChannelOpenHandle) {
        let Some(socket) = self.agent.clone() else { return };
        tokio::spawn(async move {
            let Some(agent) = auth::agent(&socket).await else {
                return reply.reject(ChannelOpenFailure::ConnectFailed).await;
            };
            reply.accept().await;
            let mut stream = agent.into_inner();
            let _ = copy_bidirectional(&mut channel.into_stream(), &mut stream).await;
        });
    }
    pub fn window(&self, channel: Channel<Msg>, reply: ChannelOpenHandle) {
        let (Some(expected), Some(display)) = (self.cookie.clone(), display()) else {
            return;
        };
        tokio::spawn(async move {
            let real = display.cookie();
            let Some(mut server) = display.connect().await else {
                return reply.reject(ChannelOpenFailure::ConnectFailed).await;
            };
            reply.accept().await;
            let mut stream = channel.into_stream();
            let begin = timeout(Duration::from_secs(30), greeting(&mut stream, &expected, &real)).await;
            if let Ok(Some(hello)) = begin
                && server.write_all(&hello).await.is_ok()
            {
                let _ = copy_bidirectional(&mut stream, &mut server).await;
            }
        });
    }
}

async fn visit(shared: &Shared, id: u32, count: &AtomicUsize, work: impl Future<Output = ()>) {
    let tell = |n: usize| shared.emit(json!({"event":"tunnel","id":id,"visitors":n}));
    tell(count.fetch_add(1, Relaxed) + 1);
    // Also when the tunnel is closed in the middle of it.
    struct Leave<'a>(&'a AtomicUsize);
    impl Drop for Leave<'_> {
        fn drop(&mut self) {
            self.0.fetch_sub(1, Relaxed);
        }
    }
    let leave = Leave(count);
    work.await;
    drop(leave);
    tell(count.load(Relaxed));
}

pub struct Tunnels {
    shared: Arc<Shared>,
    handle: Arc<Handle<Client>>,
    ways: Arc<Ways>,
    open: HashMap<u32, (AbortHandle, Tunnel, Arc<Mutex<u32>>)>,
    tasks: JoinSet<()>,
}
impl Tunnels {
    pub fn new(shared: Arc<Shared>, handle: Arc<Handle<Client>>, ways: Arc<Ways>) -> Self {
        Self {
            shared,
            handle,
            ways,
            open: HashMap::new(),
            tasks: JoinSet::new(),
        }
    }
    pub fn open(&mut self, id: u32, tunnel: Tunnel) {
        self.close(id);
        while self.tasks.try_join_next().is_some() {}
        let (shared, handle, ways) = (self.shared.clone(), self.handle.clone(), self.ways.clone());
        let (what, given) = (tunnel.clone(), Arc::new(Mutex::new(0)));
        let port = given.clone();
        let task = self.tasks.spawn(async move {
            let result = match what.kind {
                Kind::Remote => remote(&shared, &handle, &ways, id, &what, &port).await,
                _ => local(&shared, &handle, id, &what).await,
            };
            if let Err(why) = result {
                shared.emit(json!({"event":"tunnel","id":id,"error":why}));
            }
        });
        self.open.insert(id, (task, tunnel, given));
    }
    pub fn close(&mut self, id: u32) {
        let Some((task, tunnel, port)) = self.open.remove(&id) else {
            return;
        };
        task.abort();
        let port = *lock(&port);
        if tunnel.kind == Kind::Remote && port != 0 {
            lock(&self.ways.remote).remove(&port);
            let handle = self.handle.clone();
            tokio::spawn(async move {
                let _ = handle.cancel_tcpip_forward(tunnel.bind, port).await;
            });
        }
    }
}
async fn remote(
    shared: &Shared,
    handle: &Handle<Client>,
    ways: &Ways,
    id: u32,
    what: &Tunnel,
    given: &Mutex<u32>,
) -> Result<(), String> {
    let port = handle
        .tcpip_forward(&what.bind, what.port.into())
        .await
        .map_err(|_| format!("The server did not open port {}. It may be in use or not allowed.", what.port))?;
    let port = if port == 0 { what.port.into() } else { port };
    *lock(given) = port;
    let entry = (id, what.host.clone(), what.to, Arc::default());
    lock(&ways.remote).insert(port, entry);
    shared.emit(json!({"event":"tunnel","id":id,"port":port,"visitors":0}));
    Ok(())
}
async fn local(shared: &Arc<Shared>, handle: &Arc<Handle<Client>>, id: u32, what: &Tunnel) -> Result<(), String> {
    let listener = TcpListener::bind((what.bind.as_str(), what.port)).await.map_err(|e| match e.kind() {
        std::io::ErrorKind::AddrInUse => format!("Port {} is already in use on this computer.", what.port),
        std::io::ErrorKind::PermissionDenied => format!("This account may not open port {}. Choose one above 1023.", what.port),
        _ => format!("Could not open port {}: {e}.", what.port),
    })?;
    let port = listener.local_addr().map_or(what.port, |a| a.port());
    shared.emit(json!({"event":"tunnel","id":id,"port":port,"visitors":0}));
    let count = Arc::new(AtomicUsize::new(0));
    let mut visitors = JoinSet::new();
    loop {
        let (mut stream, from) = tokio::select! {
            next = listener.accept() => match next {
                Ok(next) => next,
                // Too many open files, for example. Later ones may work again.
                Err(_) => {tokio::time::sleep(Duration::from_millis(200)).await;continue;}
            },
            Some(_) = visitors.join_next(), if !visitors.is_empty() => continue,
        };
        let (shared, handle, what, count) = (shared.clone(), handle.clone(), what.clone(), count.clone());
        visitors.spawn(async move {
            let _ = stream.set_nodelay(true);
            let (host, to, socks) = if what.kind == Kind::Dynamic {
                match timeout(Duration::from_secs(15), Socks::greet(&mut stream)).await {
                    Ok(Some((socks, host, to))) => (host, to, Some(socks)),
                    _ => return,
                }
            } else {
                (what.host.clone(), what.to, None)
            };
            let channel = handle
                .channel_open_direct_tcpip(&host, to.into(), from.ip().to_string(), from.port().into())
                .await;
            if let Some(socks) = socks
                && !socks.answer(&mut stream, channel.is_ok()).await
            {
                return;
            }
            match channel {
                Ok(channel) => {
                    visit(&shared, id, &count, async {
                        let _ = copy_bidirectional(&mut stream, &mut channel.into_stream()).await;
                    })
                    .await;
                }
                Err(_) if what.kind == Kind::Dynamic => {}
                Err(e) => shared.emit(json!({"event":"tunnel","id":id,
                    "warning":format!("The server could not reach {host}, port {to}: {e}.")})),
            }
        });
    }
}

/// The proxy side of SOCKS 4, 4a and 5, for connections only.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Socks {
    Four,
    Five,
}
impl Socks {
    pub async fn greet<S: AsyncReadExt + AsyncWriteExt + Unpin>(s: &mut S) -> Option<(Self, String, u16)> {
        match s.read_u8().await.ok()? {
            4 => {
                let command = s.read_u8().await.ok()?;
                let port = s.read_u16().await.ok()?;
                let mut ip = [0u8; 4];
                s.read_exact(&mut ip).await.ok()?;
                Self::line(s).await?;
                let host = if ip[..3] == [0, 0, 0] && ip[3] != 0 {
                    Self::line(s).await?
                } else {
                    std::net::Ipv4Addr::from(ip).to_string()
                };
                (command == 1 && !host.is_empty()).then_some((Self::Four, host, port))
            }
            5 => {
                let mut methods = vec![0u8; s.read_u8().await.ok()?.into()];
                s.read_exact(&mut methods).await.ok()?;
                if !methods.contains(&0) {
                    let _ = s.write_all(&[5, 0xff]).await;
                    return None;
                }
                s.write_all(&[5, 0]).await.ok()?;
                let mut head = [0u8; 4];
                s.read_exact(&mut head).await.ok()?;
                let host = match head[3] {
                    1 => {
                        let mut ip = [0u8; 4];
                        s.read_exact(&mut ip).await.ok()?;
                        std::net::Ipv4Addr::from(ip).to_string()
                    }
                    4 => {
                        let mut ip = [0u8; 16];
                        s.read_exact(&mut ip).await.ok()?;
                        std::net::Ipv6Addr::from(ip).to_string()
                    }
                    3 => {
                        let mut name = vec![0u8; s.read_u8().await.ok()?.into()];
                        s.read_exact(&mut name).await.ok()?;
                        String::from_utf8(name).ok().filter(|n| !n.is_empty())?
                    }
                    _ => return None,
                };
                let port = s.read_u16().await.ok()?;
                if head[1] != 1 {
                    let _ = s.write_all(&[5, 7, 0, 1, 0, 0, 0, 0, 0, 0]).await;
                    return None;
                }
                Some((Self::Five, host, port))
            }
            _ => None,
        }
    }
    async fn line<S: AsyncReadExt + Unpin>(s: &mut S) -> Option<String> {
        let mut bytes = Vec::new();
        loop {
            match s.read_u8().await.ok()? {
                0 => return String::from_utf8(bytes).ok(),
                _ if bytes.len() > 255 => return None,
                b => bytes.push(b),
            }
        }
    }
    async fn answer<S: AsyncWriteExt + Unpin>(self, s: &mut S, ok: bool) -> bool {
        let sent = match self {
            Self::Four => s.write_all(&[0, if ok { 90 } else { 91 }, 0, 0, 0, 0, 0, 0]).await,
            Self::Five => s.write_all(&[5, if ok { 0 } else { 5 }, 0, 1, 0, 0, 0, 0, 0, 0]).await,
        };
        sent.is_ok() && ok
    }
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}
/// The X server of this computer.
struct Display {
    socket: Option<PathBuf>,
    number: u16,
    host: String,
}
trait Pipe: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send {}
impl<T: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send> Pipe for T {}
fn display() -> Option<Display> {
    let name = std::env::var("DISPLAY").ok().filter(|n| !n.is_empty());
    #[cfg(windows)]
    let name = name.or_else(|| Some("127.0.0.1:0".into()));
    let name = name?;
    let (host, rest) = name.rsplit_once(':')?;
    let number: u16 = rest.split('.').next()?.parse().ok()?;
    // macOS names a socket of launchd's, with the number at its end.
    let socket = if host.starts_with('/') {
        Some(PathBuf::from(&name))
    } else if host.is_empty() || host == "unix" {
        Some(PathBuf::from(format!("/tmp/.X11-unix/X{number}")))
    } else {
        None
    };
    // Where a display is on another computer, it is none of ours.
    let near = matches!(host, "localhost" | "127.0.0.1" | "::1" | "[::1]");
    (socket.is_some() || near).then(|| Display {
        socket,
        number,
        host: host.trim_matches(['[', ']']).to_owned(),
    })
}
impl Display {
    async fn connect(&self) -> Option<Box<dyn Pipe>> {
        #[cfg(unix)]
        if let Some(path) = &self.socket {
            let stream = tokio::net::UnixStream::connect(path).await.ok()?;
            return Some(Box::new(stream));
        }
        if self.socket.is_some() || self.number > 59535 {
            return None;
        }
        let stream = TcpStream::connect((self.host.as_str(), 6000 + self.number)).await.ok()?;
        Some(Box::new(stream))
    }
    /// The display's own cookie from the authority file, or nothing.
    fn cookie(&self) -> Vec<u8> {
        let path = std::env::var_os("XAUTHORITY")
            .map(PathBuf::from)
            .or_else(|| std::env::home_dir().map(|h| h.join(".Xauthority")));
        let data = path.and_then(|p| std::fs::read(p).ok()).unwrap_or_default();
        authority(&data, self.number).unwrap_or_default()
    }
}
fn authority(mut data: &[u8], number: u16) -> Option<Vec<u8>> {
    fn field<'a>(data: &mut &'a [u8]) -> Option<&'a [u8]> {
        let (size, rest) = data.split_first_chunk::<2>()?;
        let (field, rest) = rest.split_at_checked(u16::from_be_bytes(*size).into())?;
        *data = rest;
        Some(field)
    }
    let number = number.to_string();
    loop {
        data = data.get(2..)?;
        field(&mut data)?;
        let (display, name, cookie) = (field(&mut data)?, field(&mut data)?, field(&mut data)?);
        if (display.is_empty() || display == number.as_bytes()) && name == b"MIT-MAGIC-COOKIE-1" {
            return Some(cookie.to_vec());
        }
    }
}
/// Read how an X11 program introduces itself and put the display's cookie in
/// the place of ours. None unless it brought ours.
async fn greeting<S: AsyncReadExt + Unpin>(s: &mut S, expected: &str, real: &[u8]) -> Option<Vec<u8>> {
    let mut head = [0u8; 12];
    s.read_exact(&mut head).await.ok()?;
    let big = match head[0] {
        b'B' => true,
        b'l' => false,
        _ => return None,
    };
    let get = |i: usize| {
        let b = [head[i], head[i + 1]];
        usize::from(if big { u16::from_be_bytes(b) } else { u16::from_le_bytes(b) })
    };
    let padded = |n: usize| n.div_ceil(4) * 4;
    let (name, cookie) = (get(6), get(8));
    if name > 256 || cookie > 256 {
        return None;
    }
    let mut body = vec![0u8; padded(name) + padded(cookie)];
    s.read_exact(&mut body).await.ok()?;
    let shown = &body[padded(name)..padded(name) + cookie];
    let ours: Vec<u8> = (0..expected.len() / 2)
        .filter_map(|i| u8::from_str_radix(&expected[2 * i..2 * i + 2], 16).ok())
        .collect();
    if &body[..name] != b"MIT-MAGIC-COOKIE-1" || !bool::from(subtle::ConstantTimeEq::ct_eq(shown, &ours[..])) {
        return None;
    }
    let mut out = head.to_vec();
    let mut put = |i: usize, n: usize| {
        let b = if big { (n as u16).to_be_bytes() } else { (n as u16).to_le_bytes() };
        out[i..i + 2].copy_from_slice(&b);
    };
    let name = if real.is_empty() { 0 } else { name };
    put(6, name);
    put(8, real.len());
    out.extend_from_slice(&body[..padded(name)]);
    out.extend_from_slice(real);
    out.resize(12 + padded(name) + padded(real.len()), 0);
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    async fn greet(bytes: &[u8]) -> Option<(Socks, String, u16)> {
        let (mut a, mut b) = tokio::io::duplex(1024);
        a.write_all(bytes).await.unwrap();
        a.shutdown().await.unwrap();
        Socks::greet(&mut b).await
    }
    #[tokio::test]
    async fn socks_requests() {
        let five = |rest: &[u8]| [&[5, 1, 0, 5, 1, 0][..], rest].concat();
        assert_eq!(greet(&five(b"\x03\x03box\x00\x50")).await, Some((Socks::Five, "box".into(), 80)));
        assert_eq!(greet(&five(&[1, 10, 0, 0, 7, 0, 22])).await, Some((Socks::Five, "10.0.0.7".into(), 22)));
        let six = [&[4][..], &[0; 15], &[1, 1, 187]].concat();
        assert_eq!(greet(&five(&six)).await, Some((Socks::Five, "::1".into(), 443)));
        assert_eq!(greet(b"\x04\x01\x00\x50\x00\x00\x00\x01me\0box\0").await, Some((Socks::Four, "box".into(), 80)));
        assert_eq!(greet(b"\x04\x01\x00\x50\x0a\x00\x00\x07\0").await, Some((Socks::Four, "10.0.0.7".into(), 80)));
        // Binding, a password, nonsense and half a request.
        for bad in [&[5, 1, 0, 5, 2, 0, 1, 1, 1, 1, 1, 0, 1][..], &[5, 1, 2], b"GET / HTTP/1.1\r\n", &[5, 1, 0, 5, 1]] {
            assert_eq!(greet(bad).await, None);
        }
    }
    #[tokio::test]
    async fn x11_programs_need_our_cookie() {
        let ours = "000102030405060708090a0b0c0d0e0f";
        for big in [false, true] {
            let hello = |cookie: &[u8]| {
                let n = |v: u16| if big { v.to_be_bytes() } else { v.to_le_bytes() };
                let mut b = vec![if big { b'B' } else { b'l' }, 0];
                for v in [11, 0, 18, cookie.len() as u16, 0] {
                    b.extend(n(v));
                }
                b.extend(b"MIT-MAGIC-COOKIE-1\0\0");
                b.extend(cookie);
                b
            };
            let right: Vec<u8> = (0..16).collect();
            let out = greeting(&mut &hello(&right)[..], ours, &[9; 16]).await.unwrap();
            assert_eq!(out, hello(&[9; 16]));
            assert_eq!(greeting(&mut &hello(&right)[..], ours, &[]).await.unwrap().len(), 12);
            assert_eq!(greeting(&mut &hello(&[7; 16])[..], ours, &[9; 16]).await, None);
            assert_eq!(greeting(&mut &hello(&[])[..], ours, &[9; 16]).await, None);
        }
        let entry = |number: &[u8], cookie: u8| {
            let f = |b: &[u8]| [&(b.len() as u16).to_be_bytes()[..], b].concat();
            [vec![1, 0], f(b"here"), f(number), f(b"MIT-MAGIC-COOKIE-1"), f(&[cookie; 16])].concat()
        };
        let file = [entry(b"1", 1), entry(b"0", 2)].concat();
        assert_eq!(authority(&file, 0), Some(vec![2; 16]));
        assert_eq!(authority(&file, 5), None);
        assert_eq!(authority(&file[..file.len() - 3], 0), None);
    }
}
