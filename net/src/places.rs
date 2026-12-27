//! Addresses that lead to a computer without the internet: those of private
//! networks, of Tailscale and of other networks laid over the internet.
//!
//! Between here and the application a route is always 18 bytes: an IPv6
//! address, where an IPv4 one is mapped into it, and a port. What computers
//! tell each other is older and shorter, see `near`.
use iroh::Endpoint;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, SocketAddrV4, UdpSocket};

pub const ROUTE: usize = 18;
/// For one computer, counting each form an address may stand for.
pub const ROUTES: usize = 8;
/// In an invitation. Earlier versions take no more.
const NAMED: usize = 4;

/// 100.64.0.0/10, which Tailscale and others hand out. It belongs to nobody on
/// the internet, but a carrier may use it between its customers and itself.
pub fn shared(ip: Ipv4Addr) -> bool {
    ip.octets()[0] == 100 && ip.octets()[1] & 0xc0 == 64
}

/// Private to a network, so nobody can be reached there over the internet.
pub fn direct(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(ip) => ip.is_private() || shared(ip),
        IpAddr::V6(ip) => ip.is_unique_local(),
    }
}

/// As the application writes one. Only tests need it here.
#[cfg(test)]
pub fn pack(at: SocketAddr) -> [u8; ROUTE] {
    let ip = match at.ip() {
        IpAddr::V4(ip) => ip.to_ipv6_mapped(),
        IpAddr::V6(ip) => ip,
    };
    let mut route = [0; ROUTE];
    route[..16].copy_from_slice(&ip.octets());
    route[16..].copy_from_slice(&at.port().to_be_bytes());
    route
}

/// Nothing for an address on the internet or a port of the system. This
/// computer itself counts, as the application decides whom it dials.
pub fn unpack(route: &[u8]) -> Option<SocketAddr> {
    let octets: [u8; 16] = route.get(..16)?.try_into().ok()?;
    let port = u16::from_be_bytes(route.get(16..ROUTE)?.try_into().ok()?);
    let ip = Ipv6Addr::from(octets).to_canonical();
    ((direct(ip) || ip.is_loopback()) && port >= 1024).then_some(SocketAddr::new(ip, port))
}

/// A list of routes from the application.
pub fn whole(size: usize) -> bool {
    size % ROUTE == 0 && size / ROUTE <= ROUTES
}

/// How an invitation names an address: four bytes and the port. FluxDesk 1.0
/// refuses all of an invitation that has any address but a private one of IPv4,
/// so one of 100.64.0.0/10 is written as 10.64.0.0/10. An earlier version then
/// leaves it out, and ours tries both (Places::routes in src/places.cpp).
fn near(at: SocketAddrV4) -> [u8; 6] {
    let mut named = [0; 6];
    named[..4].copy_from_slice(&at.ip().octets());
    if shared(*at.ip()) {
        named[0] = 10;
    }
    named[4..].copy_from_slice(&at.port().to_be_bytes());
    named
}

/// What an invitation says about where this computer is. There is room for
/// four addresses, and a computer can have more, such as those of containers.
/// The one that leads outside comes first, then Tailscale and its like.
pub fn offered(own: impl Iterator<Item = SocketAddr>, outside: Option<Ipv4Addr>) -> Vec<[u8; 6]> {
    let mut found: Vec<_> = own
        .filter_map(|at| match at {
            SocketAddr::V4(at) if direct(IpAddr::V4(*at.ip())) && at.port() >= 1024 => Some(at),
            _ => None,
        })
        .collect();
    found.sort_by_key(|at| (outside != Some(*at.ip()), !shared(*at.ip())));
    found.truncate(NAMED);
    found.into_iter().map(near).collect()
}

/// The address of this computer that packets to the internet leave from.
/// Nothing is sent to find out.
pub fn outside() -> Option<Ipv4Addr> {
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)).ok()?;
    socket.connect((Ipv4Addr::new(192, 0, 2, 1), 9)).ok()?;
    match socket.local_addr().ok()?.ip() {
        IpAddr::V4(ip) => Some(ip),
        IpAddr::V6(_) => None,
    }
}

/// Where the endpoint is on private networks of IPv6, such as Tailscale's
/// fd7a:115c:a1e0::/48. iroh leaves those out while there are others, and
/// Tailscale can be without IPv4.
pub async fn beyond(ep: &Endpoint) -> Vec<SocketAddr> {
    let Some(port) = ep.bound_sockets().iter().find(|a| a.is_ipv6()).map(|a| a.port()) else {
        return Vec::new();
    };
    let state = netwatch::interfaces::State::new().await;
    let all = state.interfaces.values().filter(|i| i.is_up());
    let mut found: Vec<_> = all
        .flat_map(|i| i.addrs().map(|net| net.addr()).collect::<Vec<_>>())
        .filter(|ip| ip.is_ipv6() && direct(*ip))
        .collect();
    found.sort_by_key(|ip| !tailscale(*ip));
    found.dedup();
    found.truncate(2);
    found.into_iter().map(|ip| SocketAddr::new(ip, port)).collect()
}

/// The same for every Tailscale network.
fn tailscale(ip: IpAddr) -> bool {
    matches!(ip, IpAddr::V6(ip) if ip.segments()[..3] == [0xfd7a, 0x115c, 0xa1e0])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn at(text: &str) -> SocketAddr {
        text.parse().unwrap()
    }

    #[test]
    fn addresses_of_the_internet_are_no_routes() {
        for ip in [
            "10.1.2.3",
            "172.31.0.1",
            "192.168.1.9",
            "100.64.0.1",
            "100.127.255.254",
            "fd7a:115c:a1e0::1",
            "fd12::9",
        ] {
            assert!(direct(ip.parse().unwrap()), "{ip}");
        }
        for ip in [
            "8.8.8.8",
            "100.63.255.255",
            "100.128.0.1",
            "172.32.0.1",
            "169.254.1.1",
            "2001:db8::1",
            "fe80::1",
            "0.0.0.0",
            "::",
        ] {
            assert!(!direct(ip.parse().unwrap()), "{ip}");
        }
    }

    #[test]
    fn a_route_keeps_its_address_and_port() {
        for place in [
            "10.0.0.7:50000",
            "100.101.102.103:43133",
            "[fd7a:115c:a1e0::5]:50001",
            "127.0.0.1:1024",
            "[::1]:50000",
        ] {
            assert_eq!(unpack(&pack(at(place))), Some(at(place)));
        }
        for place in [
            "10.0.0.7:22",
            "9.9.9.9:50000",
            "[2001:db8::1]:50000",
            "0.0.0.0:50000",
        ] {
            assert_eq!(unpack(&pack(at(place))), None, "{place}");
        }
        assert_eq!(unpack(&pack(at("10.0.0.7:50000"))[..17]), None);
    }

    #[test]
    fn an_invitation_names_four_addresses_that_earlier_versions_accept() {
        let own = [
            "10.0.0.1:5000",
            "100.90.1.2:5000",
            "172.17.0.1:5000",
            "172.18.0.1:5000",
            "192.168.1.7:5000",
            "203.0.113.1:5000",
            "[fd7a:115c:a1e0::9]:5000",
        ];
        let named = offered(own.into_iter().map(at), Some("192.168.1.7".parse().unwrap()));
        let ips: Vec<_> = named.iter().map(|n| Ipv4Addr::new(n[0], n[1], n[2], n[3])).collect();
        let expected = ["192.168.1.7", "10.90.1.2", "10.0.0.1", "172.17.0.1"];
        assert_eq!(ips, expected.map(|ip| ip.parse::<Ipv4Addr>().unwrap()));
        assert!(ips.iter().all(Ipv4Addr::is_private));
        assert!(named.iter().all(|n| n[4..] == 5000u16.to_be_bytes()));
        // Without a way outside, what they have in common still works.
        assert_eq!(offered(own.into_iter().map(at), None)[0][..4], [10, 90, 1, 2]);
    }
}
