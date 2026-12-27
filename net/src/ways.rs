//! The ways out that a person chose in the app: relays of their own, and a
//! proxy in front of every relay.
//!
//! iroh talks to HTTP proxies itself. For SOCKS5 a bridge on this computer
//! stands in for one. It serves only our own endpoints, which know its random
//! key, and passes everything on to the real proxy. Direct connections between
//! two computers need no relay and don't go through a proxy.
use crate::{Directory, NOTE, Result, cause, note};
use data_encoding::{BASE64, HEXLOWER};
use iroh::{Endpoint, RelayUrl, SecretKey, Watcher, endpoint::{PortmapperConfig, presets}};
use percent_encoding::percent_decode_str;
use std::{
    env, fmt,
    net::{IpAddr, Ipv4Addr},
    sync::{
        Mutex, PoisonError, RwLock,
        atomic::{AtomicU8, AtomicU32, Ordering::Relaxed},
    },
    thread,
    time::Duration,
};
use tokio::{
    io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt, copy_bidirectional},
    net::{TcpListener, TcpStream, lookup_host},
    task::JoinSet,
    time::{Instant, interval, sleep, timeout},
};
use url::Url;

/// How long a proxy may take to open a way.
const LIMIT: Duration = Duration::from_secs(10);
/// Connections that the bridge carries at the same time.
const VISITS: usize = 128;
/// More than any proxy says before the first byte of the other side.
const HEAD: usize = 8192;

#[derive(Default)]
struct Chosen {
    relays: Option<String>,
    proxy: Option<Proxy>,
}
static CHOSEN: RwLock<Chosen> = RwLock::new(Chosen {
    relays: None,
    proxy: None,
});

/// The relays from the settings, as Directory::configured reads them.
pub fn relays() -> Option<String> {
    let chosen = CHOSEN.read().unwrap_or_else(PoisonError::into_inner);
    chosen.relays.clone()
}

/// The proxy in use. The one of this computer goes before the person's.
/// One that cannot be read is an error, so that nothing goes around it.
pub fn proxy() -> Result<Option<Proxy>> {
    if let Some(own) = env::var_os("FLUXDESK_PROXY").filter(|v| !v.is_empty()) {
        let proxy = own.to_str().and_then(Proxy::parse);
        return proxy
            .map(Some)
            .ok_or("The proxy of this computer is not valid. Check FLUXDESK_PROXY.");
    }
    let chosen = CHOSEN.read().unwrap_or_else(PoisonError::into_inner);
    Ok(chosen.proxy.clone())
}

/// An access token travels in a header. See RFC 6750.
pub fn token(text: &str) -> bool {
    (1..=256).contains(&text.len())
        && text
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-._~+/=".contains(&b))
}

/// Why a proxy did not open a way.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Refusal {
    /// Nothing answers there, or not in time.
    Absent,
    /// It wants another name or password.
    Login,
    /// It does not allow this address.
    Denied,
    /// It works, but the address behind it does not answer.
    Beyond,
    /// Something else than such a proxy answers.
    Strange,
}

#[derive(Clone, PartialEq)]
pub struct Proxy {
    socks: bool,
    host: String,
    port: u16,
    login: Option<(String, String)>,
}
impl fmt::Debug for Proxy {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let kind = if self.socks { "SOCKS5" } else { "HTTP" };
        write!(f, "{kind} proxy") // Its address and login stay out of the log.
    }
}
fn gone(_: std::io::Error) -> Refusal {
    Refusal::Absent
}
impl Proxy {
    /// From http://user:password@host:port or socks5://, with everything but
    /// the scheme and host optional.
    pub fn parse(text: &str) -> Option<Self> {
        let url = Url::parse(text.trim()).ok()?;
        let socks = match url.scheme() {
            "http" => false,
            "socks5" | "socks5h" => true,
            _ => return None,
        };
        if !matches!(url.path(), "" | "/") || url.query().is_some() || url.fragment().is_some() {
            return None;
        }
        let host = url.host_str()?.trim_start_matches('[').trim_end_matches(']');
        let plain = |b: u8| b.is_ascii_alphanumeric() || b"-._:".contains(&b);
        if !(1..=253).contains(&host.len()) || !host.bytes().all(plain) {
            return None;
        }
        let port = url.port().unwrap_or(if socks { 1080 } else { 80 });
        let part = |text: &str| -> Option<String> {
            let text = percent_decode_str(text).decode_utf8().ok()?.into_owned();
            (text.len() <= 255 && !text.contains(char::is_control)).then_some(text)
        };
        let (user, password) = (part(url.username())?, part(url.password().unwrap_or(""))?);
        if port == 0 || (user.is_empty() && !password.is_empty()) || (!socks && user.contains(':')) {
            return None;
        }
        Some(Self {
            socks,
            host: host.to_owned(),
            port,
            login: (!user.is_empty()).then_some((user, password)),
        })
    }
    fn basic(&self) -> Option<String> {
        let (user, password) = self.login.as_ref()?;
        Some(BASE64.encode(format!("{user}:{password}").as_bytes()))
    }
    /// As iroh wants it. Only for an HTTP proxy.
    fn url(&self) -> Option<Url> {
        let host = &self.host;
        let mut url = Url::parse(&if host.contains(':') {
            format!("http://[{host}]:{}", self.port)
        } else {
            format!("http://{host}:{}", self.port)
        })
        .ok()?;
        if let Some((user, password)) = &self.login {
            url.set_username(user).ok()?;
            url.set_password(Some(password)).ok()?;
        }
        Some(url)
    }
    /// A connection to that address through the proxy. The proxy looks up the
    /// name, as a network that needs one often can't.
    pub async fn open(&self, host: &str, port: u16) -> std::result::Result<TcpStream, Refusal> {
        let host = host.trim_start_matches('[').trim_end_matches(']').trim_end_matches('.');
        let dial = async {
            let mut stream = TcpStream::connect((self.host.as_str(), self.port))
                .await
                .map_err(gone)?;
            let _ = stream.set_nodelay(true);
            if self.socks {
                socks5(&mut stream, self.login.as_ref(), host, port).await?;
            } else {
                tunnel(&mut stream, self.basic(), host, port).await?;
            }
            Ok(stream)
        };
        timeout(LIMIT, dial).await.unwrap_or(Err(Refusal::Absent))
    }
}

/// RFC 1928, with names and passwords as in RFC 1929.
async fn socks5<S: AsyncRead + AsyncWrite + Unpin>(
    stream: &mut S,
    login: Option<&(String, String)>,
    host: &str,
    port: u16,
) -> std::result::Result<(), Refusal> {
    let hello: &[u8] = if login.is_some() { &[5, 2, 0, 2] } else { &[5, 1, 0] };
    stream.write_all(hello).await.map_err(gone)?;
    let mut chosen = [0u8; 2];
    stream.read_exact(&mut chosen).await.map_err(gone)?;
    match (chosen, login) {
        ([5, 0], _) => {}
        ([5, 2], Some((user, password))) => {
            let mut say = vec![1, user.len() as u8];
            say.extend_from_slice(user.as_bytes());
            say.push(password.len() as u8);
            say.extend_from_slice(password.as_bytes());
            stream.write_all(&say).await.map_err(gone)?;
            let mut answer = [0u8; 2];
            // Some just hang up on a wrong password.
            stream.read_exact(&mut answer).await.map_err(|_| Refusal::Login)?;
            if answer[1] != 0 {
                return Err(Refusal::Login);
            }
        }
        ([5, 255], _) => return Err(Refusal::Login),
        _ => return Err(Refusal::Strange),
    }
    let mut ask = vec![5, 1, 0];
    match host.parse::<IpAddr>() {
        Ok(IpAddr::V4(ip)) => {
            ask.push(1);
            ask.extend_from_slice(&ip.octets());
        }
        Ok(IpAddr::V6(ip)) => {
            ask.push(4);
            ask.extend_from_slice(&ip.octets());
        }
        Err(_) => {
            ask.push(3);
            ask.push(u8::try_from(host.len()).map_err(|_| Refusal::Denied)?);
            ask.extend_from_slice(host.as_bytes());
        }
    }
    ask.extend_from_slice(&port.to_be_bytes());
    stream.write_all(&ask).await.map_err(gone)?;
    let mut head = [0u8; 4];
    stream.read_exact(&mut head).await.map_err(gone)?;
    match head[..2] {
        [5, 0] => {}
        [5, 2] => return Err(Refusal::Denied),
        [5, _] => return Err(Refusal::Beyond),
        _ => return Err(Refusal::Strange),
    }
    // Where it connected from, which nobody needs.
    let rest = match head[3] {
        1 => 4,
        4 => 16,
        3 => usize::from(stream.read_u8().await.map_err(gone)?),
        _ => return Err(Refusal::Strange),
    };
    let mut skip = vec![0; rest + 2];
    stream.read_exact(&mut skip).await.map_err(gone)?;
    Ok(())
}

/// Everything up to the empty line, and not one byte more.
async fn head<S: AsyncRead + Unpin>(stream: &mut S) -> Option<String> {
    let mut text = Vec::new();
    while !text.ends_with(b"\r\n\r\n") {
        if text.len() == HEAD {
            return None;
        }
        text.push(stream.read_u8().await.ok()?);
    }
    String::from_utf8(text).ok()
}

/// CONNECT, as in RFC 9110.
async fn tunnel<S: AsyncRead + AsyncWrite + Unpin>(
    stream: &mut S,
    login: Option<String>,
    host: &str,
    port: u16,
) -> std::result::Result<(), Refusal> {
    let to = if host.contains(':') {
        format!("[{host}]:{port}")
    } else {
        format!("{host}:{port}")
    };
    let mut say = format!("CONNECT {to} HTTP/1.1\r\nHost: {to}\r\n");
    if let Some(login) = login {
        say += &format!("Proxy-Authorization: Basic {login}\r\n");
    }
    say += "\r\n";
    stream.write_all(say.as_bytes()).await.map_err(gone)?;
    let answer = head(stream).await.ok_or(Refusal::Strange)?;
    let status = answer
        .strip_prefix("HTTP/1.")
        .and_then(|rest| rest.get(2..5))
        .and_then(|code| code.parse::<u16>().ok());
    match status {
        Some(200..=299) => Ok(()),
        Some(407) => Err(Refusal::Login),
        Some(502..=504) => Err(Refusal::Beyond),
        Some(400..=599) => Err(Refusal::Denied),
        _ => Err(Refusal::Strange),
    }
}

/// One visitor of the bridge, who asks like a client of an HTTP proxy.
async fn carry(mut near: TcpStream, proxy: Proxy, key: String) {
    let _ = near.set_nodelay(true);
    let Ok(Some(ask)) = timeout(LIMIT, head(&mut near)).await else {
        return;
    };
    let mut lines = ask.split("\r\n");
    let mut first = lines.next().unwrap_or("").split(' ');
    let known = lines.any(|line| {
        line.split_once(':').is_some_and(|(name, value)| {
            name.eq_ignore_ascii_case("proxy-authorization") && value.trim() == key
        })
    });
    let to = match (first.next(), first.next()) {
        (Some("CONNECT"), Some(to)) if known => to.rsplit_once(':'),
        _ => None,
    };
    let Some((host, Ok(port))) = to.map(|(host, port)| (host, port.parse::<u16>())) else {
        let _ = near.write_all(b"HTTP/1.1 407 No\r\n\r\n").await;
        return;
    };
    match proxy.open(host, port).await {
        Ok(mut far) => {
            if near.write_all(b"HTTP/1.1 200 OK\r\n\r\n").await.is_ok() {
                let _ = copy_bidirectional(&mut near, &mut far).await;
            }
        }
        Err(_) => {
            let _ = near.write_all(b"HTTP/1.1 502 No way\r\n\r\n").await;
        }
    }
}
async fn serve(listener: TcpListener, proxy: Proxy, key: String) {
    let mut visits = JoinSet::new();
    loop {
        tokio::select! {
            next = listener.accept(), if visits.len() < VISITS => match next {
                Ok((near, _)) => {visits.spawn(carry(near, proxy.clone(), key.clone()));}
                // Out of sockets, for example. It may pass.
                Err(_) => sleep(Duration::from_millis(200)).await,
            },
            Some(_) = visits.join_next(), if !visits.is_empty() => {}
        }
    }
}
/// Start one, on a thread of its own, as endpoints of many sessions use it.
fn bridge(proxy: Proxy) -> Result<Url> {
    const FAILED: &str = "Could not start the way through the proxy.";
    let listener = std::net::TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).map_err(|e| cause(FAILED, e))?;
    listener.set_nonblocking(true).map_err(|e| cause(FAILED, e))?;
    let port = listener.local_addr().map_err(|e| cause(FAILED, e))?.port();
    let key = HEXLOWER.encode(&SecretKey::generate().to_bytes());
    let url = Url::parse(&format!("http://fluxdesk:{key}@127.0.0.1:{port}")).map_err(|e| cause(FAILED, e))?;
    let key = format!("Basic {}", BASE64.encode(format!("fluxdesk:{key}").as_bytes()));
    let runtime = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
        .map_err(|e| cause(FAILED, e))?;
    thread::Builder::new()
        .name("FluxDesk proxy".into())
        .spawn(move || {
            runtime.block_on(async move {
                match TcpListener::from_std(listener) {
                    Ok(listener) => serve(listener, proxy, key).await,
                    Err(e) => note(NOTE, format_args!("The way through the proxy did not start: {e}")),
                }
            })
        })
        .map_err(|e| cause(FAILED, e))?;
    Ok(url)
}
fn front_of(proxy: &Proxy) -> Result<Url> {
    if !proxy.socks {
        return proxy.url().ok_or("The proxy address is not valid.");
    }
    // One for each proxy that was ever in use. A session that started with an
    // earlier one keeps its way.
    static BRIDGES: Mutex<Vec<(Proxy, Url)>> = Mutex::new(Vec::new());
    let mut bridges = BRIDGES.lock().unwrap_or_else(PoisonError::into_inner);
    if let Some((_, url)) = bridges.iter().find(|(known, _)| known == proxy) {
        return Ok(url.clone());
    }
    let url = bridge(proxy.clone())?;
    bridges.push((proxy.clone(), url.clone()));
    Ok(url)
}
/// What an endpoint is told to use as its proxy, if there is one.
pub fn front() -> Result<Option<Url>> {
    proxy()?.as_ref().map(front_of).transpose()
}

/// How long the way to a relay and back takes, through the proxy.
pub async fn trip(proxy: &Proxy, url: &RelayUrl) -> std::result::Result<Duration, Refusal> {
    let host = url.host_str().ok_or(Refusal::Strange)?;
    let port = url.port_or_known_default().ok_or(Refusal::Strange)?;
    let start = Instant::now();
    proxy.open(host, port).await?;
    Ok(start.elapsed())
}

/// The same without one: a TCP handshake takes exactly one round trip.
async fn plainly(url: &RelayUrl) -> Option<Duration> {
    let (host, port) = (url.host_str()?, url.port_or_known_default()?);
    let host = host.trim_start_matches('[').trim_end_matches(']').trim_end_matches('.');
    let all: Vec<_> = lookup_host((host, port)).await.ok()?.collect();
    let first = all.iter().find(|a| a.is_ipv4()).or(all.first())?;
    let start = Instant::now();
    if TcpStream::connect(first).await.is_ok() {
        return Some(start.elapsed());
    }
    // Some networks know only the other kind of address.
    let other = all.iter().find(|a| a.is_ipv4() != first.is_ipv4())?;
    let start = Instant::now();
    TcpStream::connect(other).await.ok()?;
    Some(start.elapsed())
}

/// Relays and a proxy from the settings of the app, in place of those given
/// before. Empty ones are none. New connections use them. Returns 0, or 1 if
/// the relays and 2 if the proxy cannot be used, and then nothing changes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_ways(
    relays: *const u8,
    relays_len: usize,
    proxy: *const u8,
    proxy_len: usize,
) -> i32 {
    let text = |data: *const u8, len: usize| -> Option<Option<String>> {
        if len == 0 {
            return Some(None);
        }
        if data.is_null() || len > 16384 {
            return None;
        }
        let text = unsafe { std::slice::from_raw_parts(data, len) };
        std::str::from_utf8(text).ok().map(|t| Some(t.to_owned()))
    };
    let Some(relays) = text(relays, relays_len) else {
        return 1;
    };
    if relays.is_some() && Directory::configured(relays.as_deref(), false).is_err() {
        return 1;
    }
    let proxy = match text(proxy, proxy_len) {
        Some(None) => None,
        Some(Some(text)) => match Proxy::parse(&text) {
            Some(proxy) => Some(proxy),
            None => return 2,
        },
        None => return 2,
    };
    *CHOSEN.write().unwrap_or_else(PoisonError::into_inner) = Chosen { relays, proxy };
    0
}

/// Whether this build brings relays of its own.
#[unsafe(no_mangle)]
pub extern "C" fn fx_bundled() -> i32 {
    i32::from(option_env!("FLUXDESK_BUNDLED_RELAYS").is_some_and(|list| !list.is_empty()))
}

/// It works.
const WORKS: i32 = 0;
/// Nothing answers at its address.
const SILENT: i32 = 1;
/// It wants another access token.
const TOKEN: i32 = 2;
/// The proxy does not answer.
const PROXY_ABSENT: i32 = 3;
/// The proxy wants another name or password.
const PROXY_LOGIN: i32 = 4;
/// The proxy does not allow this address.
const PROXY_DENIES: i32 = 5;
/// Something else answers there, or without a valid certificate.
const STRANGE: i32 = 6;

async fn try_out(dir: Directory, proxy: Option<Proxy>, time: &AtomicU32) -> i32 {
    let url = dir.entries[0].1.clone();
    let took = match &proxy {
        Some(proxy) => match trip(proxy, &url).await {
            Ok(took) => took,
            Err(Refusal::Absent | Refusal::Strange) => return PROXY_ABSENT,
            Err(Refusal::Login) => return PROXY_LOGIN,
            Err(Refusal::Denied) => return PROXY_DENIES,
            Err(Refusal::Beyond) => return SILENT,
        },
        None => match timeout(LIMIT, plainly(&url)).await {
            Ok(Some(took)) => took,
            _ => return SILENT,
        },
    };
    let mut builder = Endpoint::builder(presets::Minimal)
        .relay_mode(dir.mode)
        .portmapper_config(PortmapperConfig::Disabled)
        .clear_ip_transports();
    if let Some(proxy) = &proxy {
        match front_of(proxy) {
            Ok(front) => builder = builder.proxy_url(front),
            Err(_) => return PROXY_ABSENT,
        }
    }
    let Ok(ep) = builder.bind().await else {
        return STRANGE;
    };
    let mut status = ep.home_relay_status();
    let outcome = async {
        loop {
            for relay in status.get() {
                if relay.is_connected() {
                    return WORKS;
                }
                if relay.auth_denied_reason().is_some() {
                    return TOKEN;
                }
                if let Some(why) = relay.last_error() {
                    note(NOTE, format_args!("A relay on trial did not take us in: {why}"));
                    return STRANGE;
                }
            }
            if status.updated().await.is_err() {
                return STRANGE;
            }
        }
    };
    let found = timeout(Duration::from_secs(12), outcome).await.unwrap_or(STRANGE);
    let _ = timeout(Duration::from_millis(250), ep.close()).await;
    if found == WORKS {
        time.store((took.as_millis() as u32).max(1), Relaxed);
    }
    found
}

/// Whether one relay works, as it is written in the settings, through a proxy
/// or without one. Without a relay it is the first of the public ones. Blocks for up to about 20 seconds, or until `cancel` is no
/// longer zero. Returns one of the values above, or -1 when canceled or if one
/// of them cannot be read. `trip` gets the milliseconds there and back.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_relay_try(
    relay: *const u8,
    relay_len: usize,
    proxy: *const u8,
    proxy_len: usize,
    cancel: *const AtomicU8,
    trip: *mut u32,
) -> i32 {
    if cancel.is_null() || trip.is_null() || relay_len > 4096 || proxy_len > 4096 {
        return -1;
    }
    let cancel = unsafe { &*cancel };
    let dir = if relay_len == 0 || relay.is_null() {
        let first = format!("https://{}", iroh::defaults::prod::NA_EAST_RELAY_HOSTNAME);
        Directory::configured(Some(&first), false)
    } else {
        let text = unsafe { std::slice::from_raw_parts(relay, relay_len) };
        Directory::configured(Some(std::str::from_utf8(text).unwrap_or("")), false)
    };
    let Ok(dir) = dir else {
        return -1;
    };
    let proxy = if proxy_len == 0 || proxy.is_null() {
        None
    } else {
        let text = unsafe { std::slice::from_raw_parts(proxy, proxy_len) };
        match std::str::from_utf8(text).ok().and_then(Proxy::parse) {
            Some(proxy) => Some(proxy),
            None => return -1,
        }
    };
    if dir.entries.len() != 1 {
        return -1;
    }
    let Ok(rt) = tokio::runtime::Builder::new_current_thread().enable_all().build() else {
        return -1;
    };
    let time = AtomicU32::new(0);
    let answer = rt.block_on(async {
        let mut tick = interval(Duration::from_millis(25));
        let stopped = async {
            while cancel.load(Relaxed) == 0 {
                tick.tick().await;
            }
        };
        tokio::select! {
            biased;
            _ = stopped => -1,
            found = try_out(dir, proxy, &time) => found,
        }
    });
    rt.shutdown_timeout(Duration::from_millis(100));
    unsafe { *trip = time.load(Relaxed) };
    answer
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::io::duplex;

    #[test]
    fn proxies_are_read_with_their_login() {
        let plain = Proxy::parse("socks5://127.0.0.1:9050").unwrap();
        assert!(plain.socks && plain.login.is_none() && plain.port == 9050);
        let full = Proxy::parse("http://ann:p%40ss%3A@proxy.example.org:8080").unwrap();
        assert!(!full.socks);
        assert_eq!(full.login, Some(("ann".into(), "p@ss:".into())));
        // What iroh gets means the same.
        assert_eq!(Proxy::parse(full.url().unwrap().as_str()), Some(full));
        assert_eq!(Proxy::parse("socks5://[fd00::5]").unwrap().host, "fd00::5");
        assert_eq!(Proxy::parse("socks5://[fd00::5]").unwrap().port, 1080);
        assert_eq!(Proxy::parse("http://proxy").unwrap().port, 80);
        for bad in [
            "",
            "proxy:8080",
            "ftp://proxy:21",
            "https://proxy:443",
            "http://proxy:8080/path",
            "http://proxy:8080?a=1",
            "socks5://:1080",
            "socks5://a b:1080",
            "socks5://proxy:0",
            "socks5://proxy:70000",
            "http://a%3Ab:c@proxy:1",
            "socks5://%0a:c@proxy:1",
            "socks5://:secret@proxy:1",
            &format!("socks5://{}:c@proxy:1", "u".repeat(256)),
        ] {
            assert!(Proxy::parse(bad).is_none(), "{bad}");
        }
        // Neither the address nor the login ends up in a log.
        assert_eq!(format!("{:?}", Proxy::parse("http://ann:secret@proxy:1").unwrap()), "HTTP proxy");
    }

    #[test]
    fn tokens_fit_into_a_header() {
        assert!(token("abc-DEF_123.~+/=="));
        for bad in ["", "a b", "a\r\nb", "ä", &"x".repeat(257)] {
            assert!(!token(bad), "{bad}");
        }
    }

    /// What a client says to a proxy that answers with those pieces.
    async fn said(answers: &'static [u8], login: Option<(&str, &str)>, socks: bool) -> (Vec<u8>, std::result::Result<(), Refusal>) {
        let (mut near, mut far) = duplex(4096);
        let login = login.map(|(a, b)| (a.to_owned(), b.to_owned()));
        let peer = tokio::spawn(async move {
            far.write_all(answers).await.unwrap();
            let mut all = Vec::new();
            let _ = far.shutdown().await;
            far.read_to_end(&mut all).await.unwrap();
            all
        });
        let result = if socks {
            socks5(&mut near, login.as_ref(), "relay.example.org", 443).await
        } else {
            let login = login.map(|(a, b)| BASE64.encode(format!("{a}:{b}").as_bytes()));
            tunnel(&mut near, login, "relay.example.org", 443).await
        };
        drop(near);
        (peer.await.unwrap(), result)
    }

    #[tokio::test]
    async fn socks_servers_get_names_and_logins() {
        let (all, done) = said(&[5, 0, 5, 0, 0, 1, 1, 2, 3, 4, 0, 80], None, true).await;
        assert_eq!(done, Ok(()));
        assert_eq!(all[..3], [5, 1, 0]);
        assert_eq!(all[3..8], [5, 1, 0, 3, 17]);
        assert_eq!(&all[8..25], b"relay.example.org");
        assert_eq!(all[25..], [1, 187]);
        let (all, done) = said(&[5, 2, 1, 0, 5, 0, 0, 3, 2, 9, 9, 0, 80], Some(("ann", "pw")), true).await;
        assert_eq!(done, Ok(()));
        assert_eq!(all[..4], [5, 2, 0, 2]);
        assert_eq!(all[4..11], [1, 3, b'a', b'n', b'n', 2, b'p']);
        for (answers, why) in [
            (&[5u8, 255][..], Refusal::Login),
            (&[5, 2, 1, 1], Refusal::Login),
            (&[5, 2, 1], Refusal::Login),
            (&[4, 0], Refusal::Strange),
            (&[5, 1], Refusal::Strange),
            (b"HTTP/1.1 400", Refusal::Strange),
            (&[5, 0, 5, 2, 0, 1], Refusal::Denied),
            (&[5, 0, 5, 5, 0, 1], Refusal::Beyond),
            (&[5, 0, 5, 0, 0, 9], Refusal::Strange),
            (&[5, 0, 5, 0, 0, 3, 200, 1], Refusal::Absent),
            (&[5], Refusal::Absent),
        ] {
            assert_eq!(said(answers, Some(("ann", "pw")), true).await.1, Err(why), "{answers:?}");
        }
        // Without a login of ours, one is not made up.
        assert_eq!(said(&[5, 2], None, true).await.1, Err(Refusal::Strange));
    }

    #[tokio::test]
    async fn http_proxies_open_a_tunnel() {
        let (all, done) = said(b"HTTP/1.1 200 Connection established\r\nVia: x\r\n\r\n", Some(("ann", "pw")), false).await;
        assert_eq!(done, Ok(()));
        let all = String::from_utf8(all).unwrap();
        assert!(all.starts_with("CONNECT relay.example.org:443 HTTP/1.1\r\nHost: relay.example.org:443\r\n"));
        assert!(all.contains("\r\nProxy-Authorization: Basic YW5uOnB3\r\n"));
        for (answers, why) in [
            (&b"HTTP/1.1 407 Proxy Authentication Required\r\n\r\n"[..], Refusal::Login),
            (b"HTTP/1.0 403 Forbidden\r\n\r\n", Refusal::Denied),
            (b"HTTP/1.1 503 Down\r\n\r\n", Refusal::Beyond),
            (b"HTTP/1.1 302 Look elsewhere\r\n\r\n", Refusal::Strange),
            (b"SSH-2.0-OpenSSH\r\n\r\n", Refusal::Strange),
            (b"HTTP/1.1 200", Refusal::Strange),
            (b"HTTP/1.\r\n\r\n", Refusal::Strange),
        ] {
            assert_eq!(said(answers, None, false).await.1, Err(why));
        }
        let long: &'static [u8] = Box::leak(vec![b'a'; HEAD * 2].into_boxed_slice());
        let (mut near, mut far) = duplex(HEAD * 4);
        far.write_all(long).await.unwrap();
        assert!(head(&mut near).await.is_none());
    }

    /// A SOCKS5 proxy with a login that leads everyone to the same place.
    async fn fake(to: std::net::SocketAddr) -> u16 {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = listener.local_addr().unwrap().port();
        tokio::spawn(async move {
            while let Ok((mut near, _)) = listener.accept().await {
                tokio::spawn(async move {
                    let mut hello = [0u8; 4];
                    near.read_exact(&mut hello).await?;
                    near.write_all(&[5, 2]).await?;
                    let mut login = [0u8; 9];
                    near.read_exact(&mut login).await?;
                    assert_eq!(login, *b"\x01\x03ann\x03pw!");
                    near.write_all(&[1, 0]).await?;
                    let mut ask = [0u8; 5];
                    near.read_exact(&mut ask).await?;
                    let mut rest = vec![0; usize::from(ask[4]) + 2];
                    near.read_exact(&mut rest).await?;
                    assert!(rest.starts_with(b"relay.example.org"));
                    near.write_all(&[5, 0, 0, 1, 0, 0, 0, 0, 0, 0]).await?;
                    let mut far = TcpStream::connect(to).await?;
                    copy_bidirectional(&mut near, &mut far).await
                });
            }
        });
        port
    }

    #[tokio::test]
    async fn the_bridge_serves_only_us() {
        let echo = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = fake(echo.local_addr().unwrap()).await;
        tokio::spawn(async move {
            while let Ok((mut stream, _)) = echo.accept().await {
                tokio::spawn(async move {
                    let (mut r, mut w) = stream.split();
                    tokio::io::copy(&mut r, &mut w).await
                });
            }
        });
        let proxy = Proxy::parse(&format!("socks5://ann:pw!@127.0.0.1:{port}")).unwrap();
        let url = front_of(&proxy).unwrap();
        assert_eq!(front_of(&proxy).unwrap(), url, "one bridge for each proxy");
        // iroh comes with the key that its address contains.
        let inner = Proxy::parse(url.as_str()).unwrap();
        let mut way = inner.open("relay.example.org.", 443).await.unwrap();
        way.write_all(b"through both").await.unwrap();
        let mut back = [0u8; 12];
        way.read_exact(&mut back).await.unwrap();
        assert_eq!(&back, b"through both");
        // Other programs here don't know it.
        let mut stranger = inner.clone();
        stranger.login = Some(("fluxdesk".into(), "guess".into()));
        assert_eq!(stranger.open("relay.example.org", 443).await.unwrap_err(), Refusal::Login);
        stranger.login = None;
        assert_eq!(stranger.open("relay.example.org", 443).await.unwrap_err(), Refusal::Login);
        assert_eq!(
            trip(&proxy, &"https://relay.example.org".parse().unwrap()).await.is_ok(),
            true
        );
    }

    #[test]
    fn choices_are_checked_before_they_count() {
        let ways = |relays: &str, proxy: &str| unsafe { fx_ways(relays.as_ptr(), relays.len(), proxy.as_ptr(), proxy.len()) };
        assert_eq!(ways("https://one.example#key,https://two.example", ""), 0);
        assert_eq!(relays().as_deref(), Some("https://one.example#key,https://two.example"));
        assert_eq!(ways("http://one.example", ""), 1);
        assert_eq!(ways("https://one.example#a b", ""), 1);
        assert_eq!(ways("", "gopher://proxy:1"), 2);
        assert_eq!(relays().as_deref(), Some("https://one.example#key,https://two.example"));
        assert_eq!(ways("", ""), 0);
        assert_eq!(relays(), None);
        assert_eq!(unsafe { fx_ways(std::ptr::null(), 3, std::ptr::null(), 0) }, 1);
    }
}
