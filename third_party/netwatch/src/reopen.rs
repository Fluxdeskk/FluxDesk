//! FluxDesk: which port a socket takes when it opens again after a change of
//! the network.
//!
//! It used to be the same one always. When a computer goes from Wi-Fi to a
//! cable at the same router, that router still knows the port as one of the
//! old address. It then hands out other ports for the new address, but only
//! towards those that the old one talked to a moment ago. So relays see
//! another port than the computer at the other end of a session does, which
//! never hears where to answer, and trying again keeps it that way. A port
//! that the router has not seen before has none of this.
use std::{
    io,
    net::{IpAddr, Ipv4Addr, SocketAddr, UdpSocket},
    sync::{Mutex, MutexGuard, OnceLock},
    time::{Duration, Instant},
};

use super::udp::SocketState;

/// What became of a socket. The port it has now is another one if it had to
/// be, and it has none if it could not be opened.
#[derive(Debug)]
pub struct Reopened<'a> {
    /// The port it had.
    pub was: u16,
    /// The port it has.
    pub now: Option<u16>,
    /// Why it does not have the port it should have.
    pub error: Option<&'a io::Error>,
}
static NEWS: OnceLock<fn(Reopened<'_>)> = OnceLock::new();
/// Calls this whenever a socket was opened again, on the thread that did it.
pub fn tell(news: fn(Reopened<'_>)) {
    let _ = NEWS.set(news);
}

/// Ports to leave, and since when.
static LEFT: Mutex<Vec<(u16, Instant)>> = Mutex::new(Vec::new());
/// A socket that has gone does not answer anymore.
const COUNTS: Duration = Duration::from_secs(5);
fn left() -> MutexGuard<'static, Vec<(u16, Instant)>> {
    let mut left = LEFT.lock().unwrap_or_else(|e| e.into_inner());
    left.retain(|(_, since)| since.elapsed() < COUNTS);
    left
}
/// The sockets with these ports take others when the network is looked at the
/// next time, which `Monitor::network_change` asks for. That counts as a major
/// change then. A socket that was made for a certain port keeps it.
pub fn leave(ports: impl IntoIterator<Item = u16>) {
    let now = Instant::now();
    left().extend(ports.into_iter().map(|port| (port, now)));
}
/// Addresses of this computer that something works with, for each port.
static WORKS: Mutex<Vec<(u16, IpAddr)>> = Mutex::new(Vec::new());
fn works() -> MutexGuard<'static, Vec<(u16, IpAddr)>> {
    WORKS.lock().unwrap_or_else(|e| e.into_inner())
}
/// The way from this address through this port is in use, or none is anymore.
/// The port stays for as long as the computer has that address.
pub fn uses(port: u16, from: Option<IpAddr>) {
    let mut works = works();
    works.retain(|(p, _)| *p != port);
    works.extend(from.map(|ip| (port, ip)));
}
/// Whether some socket should still take another port.
pub(crate) fn asked() -> bool {
    !left().is_empty()
}

/// Where a socket is, as its owner wanted it.
#[derive(Debug)]
pub(crate) struct Place {
    /// The port it was made for, or zero for any.
    port: u16,
    /// Whether it follows the way outside. Routers leave the ports of IPv6 alone.
    roams: bool,
    /// The address of this computer that led outside when it got its port.
    from: Mutex<Option<IpAddr>>,
}
impl Place {
    pub(crate) fn new(addr: SocketAddr) -> Self {
        let roams = addr.port() == 0 && addr.ip() == Ipv4Addr::UNSPECIFIED;
        Self {
            port: addr.port(),
            roams,
            from: Mutex::new(outside().filter(|_| roams)),
        }
    }
    pub(crate) fn open(&self, socket: &mut SocketState) -> io::Result<()> {
        let was = socket.port();
        let first = if self.port != 0 {
            self.port
        } else if self.moved(was) | leaving(was) {
            0
        } else {
            was
        };
        let mut result = socket.rebind(first);
        let mut error = None;
        // Any port is better than none: a socket that stays closed is closed
        // for good, as nothing opens it before the network changes again.
        if first != 0
            && let Err(e) = result
        {
            error = Some(e);
            result = socket.rebind(0);
        }
        if let Some(news) = NEWS.get() {
            news(Reopened {
                was,
                now: result.is_ok().then(|| socket.port()),
                error: result.as_ref().err().or(error.as_ref()),
            });
        }
        result
    }
    /// Whether the address is gone that the port was used with. While it is
    /// still there, what goes on with it goes on best with the same port.
    fn moved(&self, port: u16) -> bool {
        let Some(now) = outside().filter(|_| self.roams) else {
            return false;
        };
        let used = works().iter().find(|(p, _)| *p == port).map(|(_, ip)| *ip);
        let mut from = self.from.lock().unwrap_or_else(|e| e.into_inner());
        *from = used.or(*from);
        let moved = from.is_some_and(|old| old != now && !here(old));
        if moved || from.is_none() {
            *from = Some(now);
        }
        moved
    }
}
fn leaving(port: u16) -> bool {
    let mut left = left();
    let before = left.len();
    left.retain(|(p, _)| *p != port);
    left.len() < before
}
/// The address that packets to the internet leave from. Nothing is sent.
fn outside() -> Option<IpAddr> {
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).ok()?;
    socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).ok()?;
    Some(socket.local_addr().ok()?.ip())
}
/// Whether this computer has the address.
fn here(ip: IpAddr) -> bool {
    UdpSocket::bind((ip, 0)).is_ok()
}
