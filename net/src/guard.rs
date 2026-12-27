//! Which addresses may connect to this computer. Its owner allows only some
//! of them or turns some away, as single addresses or as networks. That comes
//! on top of every other check, and it also ends what is open when the rules
//! change or a visitor moves to another address.
//!
//! A relay hides where a connection comes from. Where only some addresses may
//! connect it is therefore not enough: such a visitor gets a moment to find a
//! direct way, which shows the address. Rules that turn addresses away can't
//! recognize anyone behind a relay.

use iroh::{
    TransportAddr,
    endpoint::{Builder, Connection, Incoming, IncomingAddr, InvalidSocketAddr},
};
use std::{
    net::{IpAddr, Ipv4Addr, Ipv6Addr},
    sync::{
        RwLock,
        atomic::{AtomicU32, Ordering::Relaxed},
    },
    time::{Duration, Instant},
};

/// What a visitor hears whose address may not connect here.
pub const ELSEWHERE: &[u8] = b"address not allowed";
/// What a visitor hears whose address a relay hides.
pub const HIDDEN: &[u8] = b"address hidden";
/// How long a visitor may take to show an address that may connect.
const PATIENCE: Duration = Duration::from_secs(8);
const LOOK: Duration = Duration::from_millis(50);
/// The same for one that was here already. Its network may just be changing.
const GRACE: Duration = Duration::from_secs(15);
const MOST_TEXT: usize = 65536;

#[derive(Clone, Copy, Debug, PartialEq)]
struct Net {
    ip: IpAddr,
    bits: u8,
}
/// An IPv4 address that came as an IPv6 one is the same address.
fn plain(ip: IpAddr) -> IpAddr {
    match ip {
        IpAddr::V6(v6) => v6.to_ipv4_mapped().map_or(ip, IpAddr::V4),
        v4 => v4,
    }
}
impl Net {
    /// An address such as `192.168.1.7`, or a network such as `192.168.1.0/24`.
    fn parse(text: &str) -> Option<Self> {
        let (address, bits) = match text.split_once('/') {
            Some((address, bits)) => (address, Some(bits)),
            None => (text, None),
        };
        let given: IpAddr = address.parse().ok()?;
        let ip = plain(given);
        let most = if ip.is_ipv4() { 32 } else { 128 };
        let bits = match bits {
            None => most,
            Some(b) if !b.is_empty() && b.len() <= 3 && b.bytes().all(|c| c.is_ascii_digit()) => {
                let b: u8 = b.parse().ok()?;
                if ip == given { b } else { b.checked_sub(96)? }
            }
            Some(_) => return None,
        };
        (bits <= most).then_some(Self { ip, bits })
    }
    fn has(&self, ip: IpAddr) -> bool {
        let same = |a: u128, b: u128, width: u8| {
            self.bits == 0 || (a ^ b) >> (width - self.bits) == 0
        };
        match (self.ip, ip) {
            (IpAddr::V4(a), IpAddr::V4(b)) => same(a.to_bits().into(), b.to_bits().into(), 32),
            (IpAddr::V6(a), IpAddr::V6(b)) => same(a.to_bits(), b.to_bits(), 128),
            _ => false,
        }
    }
}

/// One list. Several can be in force at the same time, such as the one an
/// administrator approved and the one of the person here. Every one of them
/// has to let an address in.
#[derive(Debug, PartialEq)]
struct List {
    /// Only these, and otherwise all but these.
    only: bool,
    nets: Vec<Net>,
}
impl List {
    fn has(&self, ip: IpAddr) -> bool {
        self.nets.iter().any(|n| n.has(ip))
    }
}
/// The word `only` or `not` on a line of its own starts a list, and one
/// address or network per line follows. Fails with the number of the first
/// line that is none of these.
fn parse(text: &str) -> std::result::Result<Vec<List>, i32> {
    let mut lists: Vec<List> = Vec::new();
    for (at, line) in text.lines().enumerate() {
        let line = line.trim();
        match (line, lists.last_mut()) {
            ("", _) => {}
            ("only" | "not", _) => lists.push(List {
                only: line == "only",
                nets: Vec::new(),
            }),
            (entry, Some(list)) => list.nets.push(Net::parse(entry).ok_or(at as i32 + 1)?),
            (_, None) => return Err(at as i32 + 1),
        }
    }
    Ok(lists)
}

static LISTS: RwLock<Vec<List>> = RwLock::new(Vec::new());
/// Grows with each change of the lists.
static CHANGES: AtomicU32 = AtomicU32::new(0);
fn lists() -> std::sync::RwLockReadGuard<'static, Vec<List>> {
    LISTS.read().unwrap_or_else(|poisoned| poisoned.into_inner())
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Sight {
    Fine,
    /// It may be somewhere else as well, where it may connect from.
    Elsewhere,
    /// Only a relay knows.
    Hidden,
    /// It is somewhere that is turned away.
    Refused,
}
/// What the addresses of a visitor say. One can have several at once.
fn judge(lists: &[List], ips: &[IpAddr]) -> Sight {
    let hit = |list: &List| ips.iter().any(|ip| list.has(*ip));
    if lists.iter().any(|l| !l.only && hit(l)) {
        Sight::Refused
    } else if lists.iter().all(|l| !l.only || hit(l)) {
        Sight::Fine
    } else if ips.is_empty() {
        Sight::Hidden
    } else {
        Sight::Elsewhere
    }
}
fn addresses(conn: &Connection) -> Vec<IpAddr> {
    let mut found = Vec::new();
    for path in conn.paths().iter() {
        if let TransportAddr::Ip(at) = path.remote_addr() {
            found.push(plain(at.ip()));
        }
    }
    found
}

/// Whether an address may connect. The answer for ordinary connections, which
/// have one address only.
pub fn admits(ip: IpAddr) -> bool {
    judge(&lists(), &[plain(ip)]) == Sight::Fine
}
/// The kinds of addresses that can get in at all, IPv4 and IPv6. The others
/// are not worth listening on: a visitor would come that way although it has
/// an address of the right kind too.
pub fn kinds() -> (bool, bool) {
    let lists = lists();
    (possible(&lists, true), possible(&lists, false))
}
fn possible(lists: &[List], v4: bool) -> bool {
    let some = |l: &List| l.nets.iter().any(|n| n.ip.is_ipv4() == v4);
    lists.iter().all(|l| !l.only || some(l))
}
/// Listens only for the kinds of addresses that can get in at all.
pub fn bind(b: Builder, port: u16) -> std::result::Result<Builder, InvalidSocketAddr> {
    match kinds() {
        (true, false) => b.clear_ip_transports().bind_addr((Ipv4Addr::UNSPECIFIED, port)),
        (false, true) => b.clear_ip_transports().bind_addr((Ipv6Addr::UNSPECIFIED, port)),
        _ => Ok(b),
    }
}
/// Whether to turn this attempt away before anything is said. That is only
/// certain for addresses that are turned away by name: whoever comes from
/// another one that is not allowed may have one that is.
pub fn refuses(incoming: &Incoming) -> bool {
    match incoming.remote_addr() {
        IncomingAddr::Ip(at) => judge(&lists(), &[plain(at.ip())]) == Sight::Refused,
        _ => false,
    }
}
/// How long the checks of a new connection may take because of the lists.
pub fn patience() -> Duration {
    if lists().iter().any(|l| l.only) {
        PATIENCE
    } else {
        Duration::ZERO
    }
}
/// Whether a visitor may stay who has proven everything else, or what to say
/// to it.
pub async fn place(conn: &Connection) -> std::result::Result<(), &'static [u8]> {
    let end = Instant::now() + PATIENCE;
    loop {
        let answer = match judge(&lists(), &addresses(conn)) {
            Sight::Fine => return Ok(()),
            Sight::Refused => return Err(ELSEWHERE),
            Sight::Elsewhere => ELSEWHERE,
            Sight::Hidden => HIDDEN,
        };
        if Instant::now() >= end || conn.close_reason().is_some() {
            return Err(answer);
        }
        tokio::time::sleep(LOOK).await;
    }
}

/// Follows one connection that was let in, for as long as it lasts.
pub struct Watch {
    /// Where it was when it came in.
    seen: Vec<IpAddr>,
    changes: u32,
    since: Option<Instant>,
}
impl Watch {
    pub fn new(conn: &Connection) -> Self {
        Self {
            seen: addresses(conn),
            changes: CHANGES.load(Relaxed),
            since: None,
        }
    }
    /// What to say to a visitor that may not stay any longer.
    pub fn look(&mut self, conn: &Connection) -> Option<&'static [u8]> {
        let now = addresses(conn);
        let sight = judge(&lists(), &now);
        self.judge(sight, &now, CHANGES.load(Relaxed))
    }
    fn judge(&mut self, sight: Sight, now: &[IpAddr], changes: u32) -> Option<&'static [u8]> {
        // It was let in with these, and spare ways close after a while.
        let same = changes == self.changes && !now.is_empty() && now.iter().all(|ip| self.seen.contains(ip));
        let answer = match sight {
            Sight::Refused => return Some(ELSEWHERE),
            Sight::Elsewhere if !same => ELSEWHERE,
            Sight::Hidden => HIDDEN,
            _ => {
                self.since = None;
                return None;
            }
        };
        let since = *self.since.get_or_insert_with(Instant::now);
        (since.elapsed() >= GRACE).then_some(answer)
    }
}

fn read<'a>(text: *const u8, len: usize) -> Option<&'a str> {
    if len == 0 {
        return Some("");
    }
    if text.is_null() || len > MOST_TEXT {
        return None;
    }
    // SAFETY: the caller passes `len` readable bytes that last for the call.
    std::str::from_utf8(unsafe { std::slice::from_raw_parts(text, len) }).ok()
}
/// Puts lists in force, see `parse`, or with `check` only reads them. Returns
/// 0, or the number of the first line that is wrong. Nothing changes then.
///
/// # Safety
/// `text` has to point to `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_guard(text: *const u8, len: usize, check: i32) -> i32 {
    let Some(text) = read(text, len) else {
        return 1;
    };
    match parse(text) {
        Err(line) => line,
        Ok(new) => {
            if check == 0 {
                let mut lists = LISTS.write().unwrap_or_else(|poisoned| poisoned.into_inner());
                if *lists != new {
                    *lists = new;
                    CHANGES.fetch_add(1, Relaxed);
                }
            }
            0
        }
    }
}
/// The kinds of addresses that can get in: 1 for IPv4, 2 for IPv6. What listens
/// already has to start anew when that changes.
#[unsafe(no_mangle)]
pub extern "C" fn fx_guard_kinds() -> i32 {
    let (four, six) = kinds();
    i32::from(four) | i32::from(six) << 1
}
/// Whether an address may connect here: 1, or 0, also for what is no address.
///
/// # Safety
/// `address` has to point to `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_guard_admits(address: *const u8, len: usize) -> i32 {
    // The system names the network card of some addresses after a percent sign.
    let ip = read(address, len).and_then(|t| t.split('%').next()?.parse().ok());
    i32::from(ip.is_some_and(admits))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ip(text: &str) -> IpAddr {
        text.parse().unwrap()
    }
    #[test]
    fn addresses_and_networks() {
        let has = |net: &str, at: &str| Net::parse(net).unwrap().has(plain(ip(at)));
        assert!(has("192.168.1.7", "192.168.1.7") && !has("192.168.1.7", "192.168.1.8"));
        assert!(has("192.168.1.0/24", "192.168.1.255") && !has("192.168.1.0/24", "192.168.2.0"));
        // People also write their own address with the size of the network.
        assert!(has("192.168.1.7/24", "192.168.1.200") && has("10.0.0.0/8", "10.255.1.2"));
        assert!(has("0.0.0.0/0", "8.8.8.8") && !has("0.0.0.0/0", "::1") && has("::/0", "fe80::1"));
        assert!(has("2001:db8::/32", "2001:db8:1::5") && !has("2001:db8::/32", "2001:db9::"));
        assert!(has("fe80::1", "fe80::1") && !has("fe80::1", "fe80::2"));
        // The same address in its two ways of writing.
        assert!(has("::ffff:10.0.0.5", "10.0.0.5") && has("10.0.0.0/8", "::ffff:10.1.2.3"));
        assert!(has("::ffff:10.0.0.0/104", "10.200.0.1") && !has("::ffff:10.0.0.0/104", "11.0.0.1"));
        for wrong in [
            "", "/", "/24", "192.168.1", "192.168.1.0/", "192.168.1.0/33", "192.168.1.0/-1", "192.168.1.0/+4", "192.168.1.0/024x",
            "192.168.1.0/24/1", "::/129", "::ffff:10.0.0.0/24", "fe80::1%en0", "desk.local", "192.168.1.*", "1.2.3.4 5.6.7.8", "256.0.0.1",
            "192.168.1.0/1000",
        ] {
            assert_eq!(Net::parse(wrong), None, "{wrong}");
        }
    }
    #[test]
    fn lists_say_who_comes_in() {
        let sight = |rules: &str, ips: &[&str]| {
            let ips: Vec<_> = ips.iter().map(|t| ip(t)).collect();
            judge(&parse(rules).unwrap(), &ips)
        };
        assert_eq!(sight("", &["1.2.3.4"]), Sight::Fine);
        assert_eq!(sight("", &[]), Sight::Fine);
        let only = "only\n192.168.1.0/24\n\n fd00::/8 \n";
        assert_eq!(sight(only, &["192.168.1.9"]), Sight::Fine);
        assert_eq!(sight(only, &["fd12::1"]), Sight::Fine);
        assert_eq!(sight(only, &["8.8.8.8"]), Sight::Elsewhere);
        // A computer with several addresses is in the right place with one.
        assert_eq!(sight(only, &["100.64.0.9", "192.168.1.9"]), Sight::Fine);
        assert_eq!(sight(only, &[]), Sight::Hidden);
        let not = "not\r\n10.0.0.9\r\n";
        assert_eq!(sight(not, &["10.0.0.8"]), Sight::Fine);
        assert_eq!(sight(not, &["10.0.0.8", "10.0.0.9"]), Sight::Refused);
        assert_eq!(sight(not, &[]), Sight::Fine);
        // Two lists: both have to agree.
        let both = "only\n10.0.0.0/8\nnot\n10.0.0.9";
        assert_eq!(sight(both, &["10.0.0.8"]), Sight::Fine);
        assert_eq!(sight(both, &["10.0.0.9"]), Sight::Refused);
        assert_eq!(sight(both, &["11.0.0.8"]), Sight::Elsewhere);
        assert_eq!(sight(both, &[]), Sight::Hidden);
        assert_eq!(sight("only\n10.0.0.0/8\nonly\n10.1.0.0/16", &["10.2.0.1"]), Sight::Elsewhere);
        // Nobody at all.
        assert_eq!(sight("only", &["10.0.0.1"]), Sight::Elsewhere);
        assert_eq!(parse("10.0.0.1"), Err(1));
        assert_eq!(parse("only\n10.0.0.1\nhere\n"), Err(3));
        assert_eq!(parse("only\n10.0.0.1/40"), Err(2));
        assert_eq!(parse("ONLY"), Err(1));
    }
    #[test]
    fn kinds_of_addresses() {
        let kinds = |rules: &str| {
            let lists = parse(rules).unwrap();
            (possible(&lists, true), possible(&lists, false))
        };
        assert_eq!(kinds(""), (true, true));
        assert_eq!(kinds("not\n10.0.0.1\n::1"), (true, true));
        assert_eq!(kinds("only\n10.0.0.1"), (true, false));
        assert_eq!(kinds("only\nfd00::/8"), (false, true));
        assert_eq!(kinds("only\nfd00::/8\n10.0.0.1"), (true, true));
        assert_eq!(kinds("only\nfd00::/8\nonly\n10.0.0.1"), (false, false));
        assert_eq!(kinds("only"), (false, false));
    }
    #[test]
    fn a_visitor_that_moves_may_not_stay() {
        let mut w = Watch {
            seen: vec![ip("10.0.0.5")],
            changes: 3,
            since: None,
        };
        // A spare way that let it in is closed again. The other one is known.
        assert_eq!(w.judge(Sight::Elsewhere, &[ip("10.0.0.5")], 3), None);
        assert!(w.since.is_none());
        // It is somewhere else now, or a relay hides where, but only for a moment.
        assert_eq!(w.judge(Sight::Elsewhere, &[ip("9.9.9.9")], 3), None);
        assert!(w.since.is_some());
        assert_eq!(w.judge(Sight::Fine, &[ip("10.0.0.5")], 3), None);
        assert!(w.since.is_none());
        assert_eq!(w.judge(Sight::Hidden, &[], 3), None);
        w.since = Instant::now().checked_sub(GRACE);
        assert_eq!(w.judge(Sight::Hidden, &[], 3), Some(HIDDEN));
        assert_eq!(w.judge(Sight::Elsewhere, &[ip("9.9.9.9")], 3), Some(ELSEWHERE));
        // New lists count for whoever is here as well.
        w.since = Instant::now().checked_sub(GRACE);
        assert_eq!(w.judge(Sight::Elsewhere, &[ip("10.0.0.5")], 4), Some(ELSEWHERE));
        w.since = None;
        assert_eq!(w.judge(Sight::Refused, &[ip("10.0.0.5")], 4), Some(ELSEWHERE));
    }
}
