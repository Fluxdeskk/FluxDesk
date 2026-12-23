//! Whether other computers can reach this one, for people who wonder why not.
use crate::{Directory, Result, TICKET, cause, directory, routes};
use iroh::{
    Endpoint, RelayUrl,
    endpoint::{PortmapperConfig, presets},
};
use std::{
    net::SocketAddr,
    sync::atomic::{AtomicU8, AtomicU32, Ordering::Relaxed},
    time::Duration,
};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::TcpStream,
    time::{interval, sleep, timeout},
};

/// A connection service answered, so other networks can reach this computer.
const REACHABLE: i32 = 1;
/// It also saw our packets from a public address, so direct routes can work.
const DIRECT: i32 = 2;
/// Something else answered in its place, such as the sign-in page of a hotel.
const CAPTIVE: i32 = 4;

fn stranger(head: &[u8; 12]) -> bool {
    head.starts_with(b"HTTP/1.") && &head[9..12] != b"204"
}

/// The page a relay keeps for this question. A network that wants a sign-in
/// first answers with its own page instead of an empty one.
async fn captive(url: &RelayUrl) -> Option<bool> {
    let host = url.host_str()?.trim_end_matches('.');
    let ask = async {
        let mut stream = TcpStream::connect((host, 80)).await.ok()?;
        let request =
            format!("GET /generate_204 HTTP/1.1\r\nHost: {host}\r\nConnection: close\r\n\r\n");
        stream.write_all(request.as_bytes()).await.ok()?;
        let mut head = [0u8; 12];
        stream.read_exact(&mut head).await.ok()?;
        Some(stranger(&head))
    };
    timeout(Duration::from_secs(4), ask).await.ok()?
}

fn public(at: &SocketAddr) -> bool {
    match at {
        SocketAddr::V4(v4) => {
            let ip = v4.ip();
            let shared = ip.octets()[0] == 100 && ip.octets()[1] & 0xc0 == 64;
            !(ip.is_private() || ip.is_loopback() || ip.is_link_local() || shared)
        }
        SocketAddr::V6(v6) => v6.ip().segments()[0] & 0xe000 == 0x2000,
    }
}

async fn look(dir: &Directory, trip: &AtomicU32) -> Result<i32> {
    let relays: Vec<_> = dir.entries.iter().map(|(_, url)| url.clone()).collect();
    let ep = Endpoint::builder(presets::Minimal)
        .relay_mode(dir.mode.clone())
        .portmapper_config(PortmapperConfig::Disabled)
        .bind()
        .await
        .map_err(|e| cause("Could not check the connection.", e))?;
    let near = async {
        if let Some((_, time)) = routes::nearest(&relays).await {
            trip.store((time.as_millis() as u32).max(1), Relaxed);
        }
    };
    let online = timeout(Duration::from_secs(9), ep.online());
    let (_, online) = tokio::join!(near, online);
    let mut found = 0;
    if online.is_ok() {
        found |= REACHABLE;
        // Its answer to our packets takes a moment longer than the relay itself.
        for _ in 0..30 {
            if ep.addr().ip_addrs().any(public) {
                found |= DIRECT;
                break;
            }
            sleep(Duration::from_millis(100)).await;
        }
    } else {
        for url in &relays {
            if let Some(yes) = captive(url).await {
                found |= if yes { CAPTIVE } else { 0 };
                break;
            }
        }
    }
    let _ = timeout(Duration::from_millis(250), ep.close()).await;
    Ok(found)
}

/// Find out what a connection from another network would meet. `options` are
/// those of fx_open_v3. Blocks for up to about 14 seconds, or until `cancel` is
/// no longer zero. Returns the bits above, or -1 without a relay to ask or when
/// canceled. `trip` gets the milliseconds to the nearest one and back.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_check(options: i32, cancel: *const AtomicU8, trip: *mut u32) -> i32 {
    if cancel.is_null() || trip.is_null() || !(0..16).contains(&options) {
        return -1;
    }
    let cancel = unsafe { &*cancel };
    let mut ticket = vec![0; TICKET];
    let Ok((dir, _)) = directory(true, &mut ticket, options | 1, false) else {
        return -1;
    };
    if dir.entries.is_empty() {
        return -1;
    }
    let Ok(rt) = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    else {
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
            found = look(&dir, &time) => found.unwrap_or(0),
        }
    });
    rt.shutdown_timeout(Duration::from_millis(100));
    unsafe { *trip = time.load(Relaxed) };
    answer
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_addresses_of_the_internet_are_public() {
        for (at, expected) in [
            ("8.8.4.4:1", true),
            ("192.168.1.9:1", false),
            ("10.0.0.1:1", false),
            ("100.64.3.2:1", false),
            ("100.128.3.2:1", true),
            ("169.254.1.1:1", false),
            ("127.0.0.1:1", false),
            ("[2001:db8::1]:1", true),
            ("[fe80::1]:1", false),
            ("[fd00::1]:1", false),
            ("[::1]:1", false),
        ] {
            assert_eq!(public(&at.parse().unwrap()), expected, "{at}");
        }
    }

    #[test]
    fn without_a_service_there_is_nothing_to_ask() {
        let mut trip = 0;
        assert_eq!(unsafe { fx_check(5, &AtomicU8::new(0), &mut trip) }, -1);
    }

    #[test]
    fn a_page_in_place_of_the_empty_answer_is_a_sign_in() {
        assert!(!stranger(b"HTTP/1.1 204"));
        assert!(stranger(b"HTTP/1.1 302"));
        assert!(stranger(b"HTTP/1.0 200"));
        assert!(!stranger(b"SSH-2.0-Open"));
    }
}
