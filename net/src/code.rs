//! Connection codes. One person reads a short code from a screen, another types
//! it, and no server keeps a list of codes.
//!
//! Both computers turn the code into the same secret (src/code.cpp). The host
//! listens under an identity made from it, so whoever knows the code also knows
//! whom to dial. The rest of the secret then proves it, and the host answers
//! with its invitation. From there a session starts as if someone had pasted
//! that invitation, and the person at the host still has to allow it.
//!
//! Relays only see a public key that is gone a few minutes later. It does not
//! tell them the code: every guess costs a slow, memory hungry derivation.
use crate::{
    DETAIL, Directory, LOCAL_ONLY, NOTE, Result, TICKET, WRONG_TOKEN, cause, directory, guard,
    nearest_open, note, places, relay_routes, warm,
};
use iroh::{
    Endpoint, EndpointAddr, SecretKey,
    endpoint::{Connection, Incoming},
};
use std::{
    cell::Cell,
    slice,
    sync::{
        Arc,
        atomic::{AtomicU8, AtomicU16, Ordering::Relaxed},
    },
    thread,
    time::Duration,
};
use subtle::ConstantTimeEq;
use tokio::{
    sync::{oneshot, watch},
    task::JoinSet,
    time::{sleep, timeout},
};

const CODE: &[u8] = b"fluxdesk/code/1";
/// An identity of 32 bytes and a proof of 16.
const SECRET: usize = 48;
/// An invitation with a signature and the name of the computer.
const LONGEST: usize = 2048;
/// How many people may be asking at the same moment.
const VISITS: usize = 16;
/// A visitor who connects before the invitation is ready waits this long.
const PATIENCE: Duration = Duration::from_secs(30);
/// QUIC doubles the gap between handshake packets, so a long attempt can sleep
/// past the moment the host appears. Several short ones cannot.
const REDIAL: Duration = Duration::from_secs(4);
const SEARCH: Duration = Duration::from_secs(20);

const NOTHING: i32 = 0;
const STOPPED: i32 = -1;
const OFFLINE: i32 = -2;
const NO_ROUTE: i32 = -3;

type Secret = [u8; SECRET];
fn identity(secret: &Secret) -> SecretKey {
    SecretKey::from_bytes(secret[..32].try_into().unwrap())
}

async fn bind(dir: &Directory, relay_only: bool, host: Option<SecretKey>) -> Result<Endpoint> {
    let mut b = dir.builder();
    let hosts = host.is_some();
    if let Some(key) = host {
        b = b.secret_key(key).alpns(vec![CODE.to_vec()]);
    }
    if relay_only {
        b = b.clear_ip_transports();
    } else if hosts {
        b = guard::bind(b, 0).map_err(|e| cause("Could not start the connection.", e))?;
    }
    b.bind()
        .await
        .map_err(|e| cause("Could not start the connection.", e))
}

/// Where visitors without the internet come in, with IPv4 and with IPv6.
type Ports = Arc<[AtomicU16; 2]>;
/// The host's side of one code.
pub struct Desk {
    words: watch::Sender<Vec<u8>>,
    ports: Ports,
    stop: oneshot::Sender<()>,
    thread: thread::JoinHandle<()>,
}

async fn answer(incoming: Incoming, proof: [u8; 16], mut words: watch::Receiver<Vec<u8>>) {
    // Whoever comes through a relay is checked when the session starts.
    if guard::refuses(&incoming) {
        return incoming.refuse();
    }
    let visit = async {
        let conn = timeout(Duration::from_secs(5), incoming)
            .await
            .ok()?
            .ok()?;
        let shown = async {
            let (send, mut recv) = conn.accept_bi().await.ok()?;
            let mut shown = [0u8; 16];
            recv.read_exact(&mut shown).await.ok()?;
            Some((send, shown))
        };
        let (mut send, shown) = timeout(Duration::from_secs(5), shown).await.ok()??;
        if !bool::from(shown.ct_eq(&proof)) {
            note(DETAIL, format_args!("Turned away a visitor without the code."));
            conn.close(1u32.into(), WRONG_TOKEN);
            return None;
        }
        let text = timeout(PATIENCE, words.wait_for(|w| !w.is_empty()))
            .await
            .ok()?
            .ok()?
            .clone();
        send.write_all(&(text.len() as u16).to_be_bytes())
            .await
            .ok()?;
        send.write_all(&text).await.ok()?;
        send.finish().ok()?;
        note(NOTE, format_args!("Someone with the code asked to connect."));
        // They hang up as soon as they have it.
        let _ = timeout(Duration::from_secs(5), conn.closed()).await;
        Some(())
    };
    visit.await;
}

async fn tend(
    secret: Secret,
    options: i32,
    words: watch::Receiver<Vec<u8>>,
    ports: Ports,
    mut stop: oneshot::Receiver<()>,
) -> Result<()> {
    let mut ticket = vec![0; TICKET];
    let (dir, relay_only) = directory(true, &mut ticket, options | 1, false)?;
    let ep = bind(&dir, relay_only, Some(identity(&secret))).await?;
    for at in ep.bound_sockets() {
        ports[usize::from(at.is_ipv6())].store(at.port(), Relaxed);
    }
    let proof: [u8; 16] = secret[32..].try_into().unwrap();
    let mut visits = JoinSet::new();
    let nearby = nearest_open(&ep, &dir, None);
    tokio::pin!(nearby);
    loop {
        tokio::select! {
            _ = &mut stop => break,
            never = &mut nearby => match never {},
            Some(_) = visits.join_next(), if !visits.is_empty() => {}
            next = ep.accept(), if visits.len() < VISITS => match next {
                Some(incoming) => {visits.spawn(answer(incoming, proof, words.clone()));}
                None => return Err("The connection code stopped working by itself."),
            },
        }
    }
    let _ = timeout(Duration::from_secs(1), ep.close()).await;
    Ok(())
}

/// Answer people who type the code behind `secret`: an identity of 32 bytes and
/// a proof of 16. `options` are those of fx_open_v3. Null if it cannot start.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_code_open(secret: *const Secret, options: i32) -> *mut Desk {
    if secret.is_null() || !(0..16).contains(&options) {
        return std::ptr::null_mut();
    }
    let secret = unsafe { *secret };
    let (words, given) = watch::channel(Vec::new());
    let (stop, stopped) = oneshot::channel();
    let ports = Ports::default();
    let places = ports.clone();
    let worker = thread::Builder::new()
        .name("FluxDesk code".into())
        .spawn(move || {
            let Ok(rt) = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
            else {
                return;
            };
            if let Err(why) = rt.block_on(tend(secret, options, given, places, stopped)) {
                note(NOTE, format_args!("No one can use the code: {why}"));
            }
            rt.shutdown_timeout(Duration::from_millis(100));
        });
    let Ok(thread) = worker else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Desk {
        words,
        ports,
        stop,
        thread,
    }))
}

/// What to answer. Visitors wait until it is known, and it can change.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_code_offer(desk: *const Desk, text: *const u8, len: usize) {
    if desk.is_null() || text.is_null() || len > LONGEST {
        return;
    }
    let text = unsafe { slice::from_raw_parts(text, len) }.to_vec();
    unsafe { &*desk }.words.send_replace(text);
}

/// The UDP port for visitors on the same network, or 0 while it is not open.
/// IPv6 has another one than IPv4.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_code_port(desk: *const Desk, six: i32) -> u16 {
    if desk.is_null() {
        return 0;
    }
    unsafe { &*desk }.ports[usize::from(six != 0)].load(Relaxed)
}

/// Called once. Waits up to about a second for the endpoint to close.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_code_close(desk: *mut Desk) {
    if desk.is_null() {
        return;
    }
    let desk = *unsafe { Box::from_raw(desk) };
    let _ = desk.stop.send(());
    let _ = desk.thread.join();
}

async fn ask(conn: &Connection, proof: &[u8]) -> Option<Vec<u8>> {
    let (mut send, mut recv) = conn.open_bi().await.ok()?;
    send.write_all(proof).await.ok()?;
    let mut size = [0u8; 2];
    recv.read_exact(&mut size).await.ok()?;
    let size = usize::from(u16::from_be_bytes(size));
    if size == 0 || size > LONGEST {
        return None;
    }
    let mut text = vec![0; size];
    recv.read_exact(&mut text).await.ok()?;
    conn.close(0u32.into(), b"thanks");
    Some(text)
}

async fn look(ep: Endpoint, addr: EndpointAddr, proof: Vec<u8>) -> Option<Vec<u8>> {
    loop {
        match timeout(REDIAL, ep.connect(addr.clone(), CODE)).await {
            Ok(Ok(conn)) => match timeout(PATIENCE, ask(&conn, &proof)).await {
                Ok(Some(text)) => return Some(text),
                // It just closed, or needs too long for its invitation.
                _ => sleep(Duration::from_millis(500)).await,
            },
            Ok(Err(e)) => {
                note(DETAIL, format_args!("An attempt with a code failed: {e}."));
                sleep(Duration::from_millis(500)).await;
            }
            Err(_) => {}
        }
    }
}

/// The addresses behind a code, which are the same relays a saved computer has
/// and whatever answered on this network.
fn whereabouts(secret: &Secret, dir: &Directory, routes: &[u8]) -> Result<EndpointAddr> {
    let mut addr = EndpointAddr::new(identity(secret).public());
    for at in routes.chunks_exact(places::ROUTE).filter_map(places::unpack) {
        addr = addr.with_ip_addr(at);
    }
    relay_routes(addr, dir, LOCAL_ONLY, true)
}

/// `left` gets the endpoint, which still has to say goodbye.
async fn find(
    secrets: Vec<Secret>,
    routes: Vec<u8>,
    options: i32,
    left: &mut Option<Endpoint>,
) -> std::result::Result<Vec<u8>, i32> {
    let mut ticket = vec![0; TICKET];
    ticket.extend_from_slice(&routes);
    let (dir, relay_only) =
        directory(false, &mut ticket, options | 1, true).map_err(|_| NO_ROUTE)?;
    let ep = &*left.insert(bind(&dir, relay_only, None).await.map_err(|_| OFFLINE)?);
    let mut tries = JoinSet::new();
    for secret in &secrets {
        let addr = whereabouts(secret, &dir, &routes).map_err(|_| NO_ROUTE)?;
        tries.spawn(look(ep.clone(), addr, secret[32..].to_vec()));
    }
    // Tells a wrong code from a computer that is not on the internet.
    let online = Cell::new(false);
    let answer = {
        let connected = async {
            if dir.entries.is_empty() {
                return std::future::pending::<()>().await;
            }
            ep.online().await;
            online.set(true);
            std::future::pending().await
        };
        let found = async {
            while let Some(done) = tries.join_next().await {
                if let Ok(Some(text)) = done {
                    return Some(text);
                }
            }
            None
        };
        tokio::select! {
            found = timeout(SEARCH, found) => found.ok().flatten(),
            _ = connected => None,
        }
    };
    answer.ok_or(if dir.entries.is_empty() || online.get() {
        NOTHING
    } else {
        OFFLINE
    })
}

/// Look for the computer that shows a code. `secrets` has one or more secrets of
/// 48 bytes, since a code depends on the day. `routes` are the addresses that
/// answered without the internet, as in places.rs. Blocks for up to 20 seconds, or until
/// `cancel` is no longer zero. Writes the invitation to `out` and returns its
/// size. Otherwise 0: nobody shows this code, -1: canceled, -2: this computer is
/// offline, -3: there is no permitted way to look.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_code_find(
    secrets: *const Secret,
    count: usize,
    routes: *const u8,
    len: usize,
    options: i32,
    cancel: *const AtomicU8,
    out: *mut u8,
    room: usize,
) -> i32 {
    if secrets.is_null()
        || !(1..=4).contains(&count)
        || cancel.is_null()
        || out.is_null()
        || (routes.is_null() && len != 0)
        || !places::whole(len)
        || !(0..16).contains(&options)
    {
        return NOTHING;
    }
    let secrets = unsafe { slice::from_raw_parts(secrets, count) }.to_vec();
    let routes = if len == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(routes, len) }.to_vec()
    };
    let cancel = unsafe { &*cancel };
    // A thread of its own, so that nobody waits for its goodbye.
    let (_waiting, dropped) = oneshot::channel::<()>();
    let (answer, said) = std::sync::mpsc::channel();
    let search = thread::Builder::new()
        .name("FluxDesk search".into())
        .spawn(move || {
            let Ok(rt) = warm::runtime() else { return };
            let mut left = None;
            let found = rt.block_on(async {
                tokio::select! {
                    biased;
                    _ = dropped => Err(STOPPED),
                    found = find(secrets, routes, options, &mut left) => found,
                }
            });
            let _ = answer.send(found);
            if let Some(ep) = left {
                rt.block_on(warm::farewell(ep));
            }
            rt.shutdown_timeout(Duration::from_millis(100));
        });
    let Ok(search) = search else { return OFFLINE };
    warm::leave(search);
    let found = loop {
        if cancel.load(Relaxed) != 0 {
            break Err(STOPPED);
        }
        match said.recv_timeout(Duration::from_millis(10)) {
            Ok(found) => break found,
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => break Err(OFFLINE),
        }
    };
    match found {
        Ok(text) if text.len() <= room => {
            unsafe { std::ptr::copy_nonoverlapping(text.as_ptr(), out, text.len()) };
            text.len() as i32
        }
        Ok(_) => NOTHING,
        Err(why) => why,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn secret(n: u8) -> Secret {
        let mut s = [n; SECRET];
        s[32..].fill(n ^ 0x55);
        s
    }
    struct Host {
        desk: *mut Desk,
    }
    impl Host {
        fn new(n: u8, words: Option<&[u8]>) -> Self {
            let desk = unsafe { fx_code_open(&secret(n), 5) };
            assert!(!desk.is_null());
            let host = Self { desk };
            if let Some(words) = words {
                host.offer(words);
            }
            host
        }
        fn offer(&self, words: &[u8]) {
            unsafe { fx_code_offer(self.desk, words.as_ptr(), words.len()) };
        }
        /// Loopback, as the host's port would be found on the network.
        fn route(&self) -> Vec<u8> {
            for _ in 0..200 {
                let port = unsafe { fx_code_port(self.desk, 0) };
                if port != 0 {
                    return places::pack(([127, 0, 0, 1], port).into()).to_vec();
                }
                thread::sleep(Duration::from_millis(20));
            }
            panic!("the host never opened a port");
        }
    }
    impl Drop for Host {
        fn drop(&mut self) {
            unsafe { fx_code_close(self.desk) };
        }
    }
    fn search(secrets: &[Secret], routes: &[u8], cancel: &AtomicU8) -> (i32, Vec<u8>) {
        let mut out = vec![0; LONGEST];
        let size = unsafe {
            fx_code_find(
                secrets.as_ptr(),
                secrets.len(),
                routes.as_ptr(),
                routes.len(),
                5,
                cancel,
                out.as_mut_ptr(),
                out.len(),
            )
        };
        out.truncate(size.max(0) as usize);
        (size, out)
    }

    #[test]
    fn whoever_has_the_code_gets_the_invitation() {
        let host = Host::new(1, Some(b"flux://auto/example"));
        let go = AtomicU8::new(0);
        // Yesterday's secret is tried beside today's.
        let (size, text) = search(&[secret(9), secret(1)], &host.route(), &go);
        assert_eq!((size, &text[..]), (19, &b"flux://auto/example"[..]));
        // It works again: the first attempt may have been a mistake.
        assert_eq!(search(&[secret(1)], &host.route(), &go).0, 19);
    }

    #[test]
    fn a_visitor_waits_until_the_invitation_is_ready() {
        let host = Host::new(2, None);
        let route = host.route();
        let visitor =
            thread::spawn(move || search(&[secret(2)], &route, &AtomicU8::new(0)));
        thread::sleep(Duration::from_millis(700));
        assert!(!visitor.is_finished());
        host.offer(b"later");
        assert_eq!(visitor.join().unwrap(), (5, b"later".to_vec()));
    }

    #[test]
    fn the_right_identity_without_the_proof_gets_nothing() {
        let host = Host::new(3, Some(b"flux://auto/example"));
        let mut half = secret(3);
        half[40] ^= 1;
        let cancel = AtomicU8::new(0);
        let route = host.route();
        thread::scope(|s| {
            let visitor = s.spawn(|| search(&[half], &route, &cancel));
            thread::sleep(Duration::from_millis(1500));
            assert!(!visitor.is_finished());
            cancel.store(1, Relaxed);
            assert_eq!(visitor.join().unwrap().0, STOPPED);
        });
    }

    #[test]
    fn canceling_ends_a_search_at_once() {
        let cancel = &AtomicU8::new(0);
        thread::scope(|s| {
            // Nobody listens there.
            let nowhere = places::pack(([127, 0, 0, 1], 1025).into());
            let visitor = s.spawn(move || search(&[secret(4)], &nowhere, cancel));
            thread::sleep(Duration::from_millis(300));
            let begun = std::time::Instant::now();
            cancel.store(1, Relaxed);
            assert_eq!(visitor.join().unwrap().0, STOPPED);
            assert!(begun.elapsed() < Duration::from_secs(1));
        });
    }

    #[test]
    fn without_relays_or_an_answer_nearby_there_is_no_way() {
        assert_eq!(search(&[secret(5)], &[], &AtomicU8::new(0)).0, NO_ROUTE);
    }

    #[test]
    fn every_relay_leads_to_a_code() {
        let dir =
            Directory::configured(Some("https://one.example,https://two.example"), true).unwrap();
        let addr = whereabouts(&secret(6), &dir, &places::pack(([10, 0, 0, 7], 25600).into())).unwrap();
        assert_eq!(addr.relay_urls().count(), 2);
        assert_eq!(addr.ip_addrs().count(), 1);
        assert_eq!(addr.id, identity(&secret(6)).public());
    }
}
