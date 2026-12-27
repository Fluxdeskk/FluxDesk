//! The devices of one person keep their lists of computers the same, without a
//! server that knows them. Each device has an identity of its own and knows
//! those of the others, so what they tell each other is encrypted, and both
//! ends are certain who is there. What they say is up to src/circle.cpp.
//!
//! A device answers while the application runs. It calls the others when it
//! starts, when there is news, and now and then. A call hands over what each
//! side knows, and ends. A device that is not known here may say one short
//! thing, and only while someone waits for it. It hears nothing until the
//! application takes it in.
use crate::{
    DETAIL, Directory, LOCAL_ONLY, NOTE, Result, TICKET, cause, directory, guard, note, places,
    relay_routes,
};
use iroh::{
    Endpoint, EndpointAddr, EndpointId, SecretKey,
    endpoint::{BindOpts, ConnectionError, Incoming},
};
use std::{
    collections::HashMap,
    net::{Ipv4Addr, Ipv6Addr, SocketAddr},
    slice,
    sync::{
        Arc,
        atomic::{AtomicU16, Ordering::Relaxed},
    },
    thread,
    time::{Duration, SystemTime},
};
use tokio::{
    sync::{oneshot, watch},
    task::JoinSet,
    time::{Instant, sleep, sleep_until, timeout},
};

const CIRCLE: &[u8] = b"fluxdesk/circle/1";
/// All that one device knows.
const LONGEST: usize = 4 << 20;
/// The time in front of it.
const DATE: usize = 8;
/// What someone may say who is not known yet.
const SHORT: usize = 1024;
/// More devices than one person has.
const MEMBERS: usize = 32;
const VISITS: usize = 8;
/// Someone decides about a new device in this time.
const DECISION: Duration = Duration::from_secs(180);
const PATIENCE: Duration = Duration::from_secs(20);
/// As for codes: several short attempts find a device that just appeared.
const REDIAL: Duration = Duration::from_secs(5);
const AGAIN: Duration = Duration::from_secs(15 * 60);
const UNKNOWN: u32 = 1;
const DECLINED: u32 = 2;
/// Nothing usable came. That says nothing about who belongs to it.
const UNCLEAR: u32 = 3;

/// What the application hears about a device.
const MEMBER: i32 = 1;
const STRANGER: i32 = 0;
/// It answered that it does not know this device, or does not want to.
const TURNED_AWAY: i32 = -1;
const SILENT: i32 = -2;

type Heard = extern "C" fn(usize, *const u8, i32, *const u8, usize);
#[derive(Clone, Copy)]
struct Events {
    user: usize,
    heard: Heard,
}
impl Events {
    fn post(&self, who: &EndpointId, what: i32, text: &[u8]) {
        (self.heard)(
            self.user,
            who.as_bytes().as_ptr(),
            what,
            text.as_ptr(),
            text.len(),
        );
    }
}

#[derive(Default)]
struct State {
    text: Vec<u8>,
    members: Vec<(EndpointId, Vec<SocketAddr>)>,
    /// Someone waits for a new device.
    open: bool,
    /// Counts the times everyone has to be called at once.
    news: u64,
}
impl State {
    fn knows(&self, who: &EndpointId) -> bool {
        self.members.iter().any(|(key, _)| key == who)
    }
}
type Told = watch::Receiver<Arc<State>>;

/// What goes out starts with the time here, so that the other one sees how far
/// the clocks are apart. The application may have handed it over long before.
fn dated(text: &[u8]) -> Vec<u8> {
    let now = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map_or(0, |t| t.as_millis() as u64);
    [&now.to_be_bytes()[..], text].concat()
}

/// Someone calls. Says whether it was one of the devices known here.
async fn answer(incoming: Incoming, mut told: Told, events: Events) -> Option<EndpointId> {
    if guard::refuses(&incoming) {
        incoming.refuse();
        return None;
    }
    let conn = timeout(Duration::from_secs(5), incoming)
        .await
        .ok()?
        .ok()?;
    let who = conn.remote_id();
    let (known, open) = {
        let now = told.borrow();
        (now.knows(&who), now.open)
    };
    if !known && !open {
        note(DETAIL, format_args!("A device that is not known here wanted the list."));
        conn.close(UNKNOWN.into(), b"unknown");
        return None;
    }
    // The rules for addresses count for the list as well, whoever calls.
    if let Err(why) = guard::place(&conn).await {
        note(NOTE, format_args!("Kept the list from a device whose address may not connect here, or is hidden by a relay."));
        conn.close(UNCLEAR.into(), why);
        return None;
    }
    let limit = if known { LONGEST + DATE } else { SHORT };
    let said = async {
        let (send, mut recv) = conn.accept_bi().await.ok()?;
        Some((send, recv.read_to_end(limit).await.ok()?))
    };
    let Some((mut send, text)) = timeout(PATIENCE, said).await.ok().flatten() else {
        conn.close(UNCLEAR.into(), b"unclear");
        return None;
    };
    events.post(&who, if known { MEMBER } else { STRANGER }, &text);
    if !known {
        // Until the application takes it in, or nobody waits any longer.
        let decided = timeout(DECISION, told.wait_for(|now| now.knows(&who) || !now.open));
        let taken = tokio::select! {
            now = decided => now.is_ok_and(|now| now.is_ok_and(|now| now.knows(&who))),
            _ = conn.closed() => false,
        };
        if !taken {
            // The question in the application has no one to answer to any more.
            events.post(&who, SILENT, b"");
            conn.close(DECLINED.into(), b"declined");
            return None;
        }
    }
    let text = dated(&told.borrow().text);
    let given = async {
        send.write_all(&text).await.ok()?;
        send.finish().ok()
    };
    timeout(PATIENCE, given).await.ok()??;
    // They hang up as soon as they have it.
    let _ = timeout(Duration::from_secs(10), conn.closed()).await;
    Some(who)
}

fn whereabouts(who: &EndpointId, routes: &[SocketAddr], dir: &Directory) -> Result<EndpointAddr> {
    let mut addr = EndpointAddr::new(*who);
    for at in routes {
        addr = addr.with_ip_addr(*at);
    }
    relay_routes(addr, dir, LOCAL_ONLY, true)
}

/// Calls one of the others. What it says, or why not.
async fn call(ep: Endpoint, addr: EndpointAddr, text: Vec<u8>, wait: Duration) -> std::result::Result<Vec<u8>, i32> {
    let dial = async {
        loop {
            match timeout(REDIAL, ep.connect(addr.clone(), CIRCLE)).await {
                Ok(Ok(conn)) => return conn,
                Ok(Err(_)) => sleep(Duration::from_millis(700)).await,
                Err(_) => {}
            }
        }
    };
    let conn = timeout(PATIENCE, dial).await.map_err(|_| SILENT)?;
    if let Err(why) = guard::place(&conn).await {
        note(NOTE, format_args!("Kept the list from a device whose address may not connect here, or is hidden by a relay."));
        conn.close(UNCLEAR.into(), why);
        return Err(SILENT);
    }
    let talk = async {
        let (mut send, mut recv) = conn.open_bi().await.ok()?;
        send.write_all(&dated(&text)).await.ok()?;
        send.finish().ok()?;
        recv.read_to_end(LONGEST + DATE).await.ok()
    };
    match timeout(wait, talk).await {
        Ok(Some(theirs)) => {
            conn.close(0u32.into(), b"thanks");
            Ok(theirs)
        }
        _ => Err(match conn.close_reason() {
            Some(ConnectionError::ApplicationClosed(why))
                if why.error_code == UNKNOWN.into() || why.error_code == DECLINED.into() =>
            {
                TURNED_AWAY
            }
            _ => SILENT,
        }),
    }
}

async fn bind(dir: &Directory, relay_only: bool, key: &SecretKey, port: u16) -> Result<Endpoint> {
    let mut b = dir.builder().secret_key(key.clone()).alpns(vec![CIRCLE.to_vec()]);
    if relay_only {
        b = b.clear_ip_transports();
    } else {
        b = b
            .bind_addr((Ipv4Addr::UNSPECIFIED, port))
            .and_then(|b| {
                b.bind_addr_with_opts(
                    (Ipv6Addr::UNSPECIFIED, port),
                    BindOpts::default().set_is_required(false),
                )
            })
            .and_then(|b| guard::bind(b, port))
            .map_err(|e| cause("Could not start the connection.", e))?;
    }
    b.bind().await.map_err(|e| cause("Could not start the connection.", e))
}

struct Turn {
    next: Instant,
    failed: u32,
    calling: bool,
    /// Which news it was called for, and whether more came during the call.
    news: u64,
    more: bool,
}

async fn tend(
    key: SecretKey,
    port: u16,
    options: i32,
    mut told: Told,
    events: Events,
    at: Arc<AtomicU16>,
    mut stop: oneshot::Receiver<()>,
) -> Result<()> {
    let mut ticket = vec![0; TICKET];
    let (dir, relay_only) = directory(true, &mut ticket, options | 1, false)?;
    // The others know the usual port. Another program can have it.
    let ep = match bind(&dir, relay_only, &key, port).await {
        Ok(ep) => ep,
        Err(_) if port != 0 => bind(&dir, relay_only, &key, 0).await?,
        Err(e) => return Err(e),
    };
    if let Some(v4) = ep.bound_sockets().into_iter().find(SocketAddr::is_ipv4) {
        at.store(v4.port(), Relaxed);
    }
    // Until the application said who belongs to it, everyone would look like a
    // stranger, and those who are turned away take themselves out.
    tokio::select! {
        _ = &mut stop => return Ok(()),
        said = told.changed() => if said.is_err() {return Ok(())},
    }
    let me = key.public();
    let mut turns: HashMap<EndpointId, Turn> = HashMap::new();
    let mut calls = JoinSet::new();
    let mut visits = JoinSet::new();
    loop {
        let state = told.borrow_and_update().clone();
        let now = Instant::now();
        turns.retain(|who, _| state.knows(who));
        for (who, routes) in &state.members {
            if *who == me {
                continue;
            }
            let turn = turns.entry(*who).or_insert(Turn {
                next: now,
                failed: 0,
                calling: false,
                news: state.news,
                more: false,
            });
            if turn.news != state.news {
                turn.news = state.news;
                turn.more = turn.calling;
                turn.next = now;
                turn.failed = 0;
            }
            if turn.calling || turn.next > now {
                continue;
            }
            turn.next = now + AGAIN;
            // Without a relay and without an address there is nowhere to call.
            if dir.entries.is_empty() && routes.is_empty() {
                continue;
            }
            turn.calling = true;
            let addr = whereabouts(who, routes, &dir)?;
            // Someone there may have to say yes first.
            let wait = if state.open { DECISION } else { PATIENCE };
            let (ep, text, who) = (ep.clone(), state.text.clone(), *who);
            calls.spawn(async move { (who, call(ep, addr, text, wait).await) });
        }
        let next = turns
            .values()
            .filter(|t| !t.calling)
            .map(|t| t.next)
            .min()
            .unwrap_or(now + AGAIN);
        tokio::select! {
            _ = &mut stop => break,
            changed = told.changed() => if changed.is_err() {break},
            Some(done) = calls.join_next(), if !calls.is_empty() => {
                let Ok((who, said)) = done else {continue};
                if let Some(turn) = turns.get_mut(&who) {
                    turn.calling = false;
                    // News that came in the meantime go out at once.
                    if !std::mem::take(&mut turn.more) {
                        turn.failed = if said.is_ok() {0} else {turn.failed + 1};
                        turn.next = Instant::now() + if turn.failed == 0 {AGAIN} else {AGAIN.min(Duration::from_secs(30 << turn.failed.min(6)))};
                    }
                }
                match said {
                    Ok(text) => events.post(&who, MEMBER, &text),
                    Err(why) => events.post(&who, why, &[]),
                }
            }
            Some(done) = visits.join_next(), if !visits.is_empty() => {
                // Both sides know everything now, so there is no need to call back.
                if let Ok(Some(who)) = done && let Some(turn) = turns.get_mut(&who) && !turn.calling {
                    turn.failed = 0;
                    turn.next = Instant::now() + AGAIN;
                }
            }
            next = ep.accept(), if visits.len() < VISITS => match next {
                Some(incoming) => {visits.spawn(answer(incoming, told.clone(), events));}
                None => return Err("The connection to the other devices stopped working."),
            },
            _ = sleep_until(next) => {}
        }
    }
    let _ = timeout(Duration::from_secs(1), ep.close()).await;
    Ok(())
}

pub struct Circle {
    told: watch::Sender<Arc<State>>,
    port: Arc<AtomicU16>,
    stop: oneshot::Sender<()>,
    thread: thread::JoinHandle<()>,
}

/// Answers and calls the other devices of this person. `options` are those of
/// fx_open_saved. `heard` gets the identity of a device, what is with it, and
/// what it says: 1 for one of the others, 0 for one that is not known here and
/// waits to be taken in, -1 if it turned this one away, -2 if it does not
/// answer. What it says starts with the time there, eight bytes, in milliseconds
/// since 1970. It is called from another thread. Null if it cannot start.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_circle_open(
    seed: *const [u8; 32],
    port: u16,
    options: i32,
    user: usize,
    heard: Heard,
) -> *mut Circle {
    if seed.is_null() || !matches!(options, 1 | 3 | 5) || (port != 0 && port < 1024) {
        return std::ptr::null_mut();
    }
    let key = SecretKey::from_bytes(unsafe { &*seed });
    let (told, hears) = watch::channel(Arc::new(State::default()));
    let (stop, stopped) = oneshot::channel();
    let at = Arc::new(AtomicU16::new(0));
    let place = at.clone();
    let events = Events { user, heard };
    let worker = thread::Builder::new()
        .name("FluxDesk circle".into())
        .spawn(move || {
            let Ok(rt) = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
            else {
                return;
            };
            if let Err(why) = rt.block_on(tend(key, port, options, hears, events, place, stopped)) {
                note(NOTE, format_args!("Your other devices cannot be reached: {why}"));
            }
            rt.shutdown_timeout(Duration::from_millis(100));
        });
    let Ok(thread) = worker else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Circle {
        told,
        port: at,
        stop,
        thread,
    }))
}

/// Who belongs to it: for each device its key of 32 bytes, how many addresses
/// follow, and those as in places.rs.
fn members(mut list: &[u8]) -> Option<Vec<(EndpointId, Vec<SocketAddr>)>> {
    let mut all = Vec::new();
    while !list.is_empty() {
        let (key, rest) = list.split_first_chunk::<32>()?;
        let (&count, rest) = rest.split_first()?;
        let size = usize::from(count) * places::ROUTE;
        if !places::whole(size) || rest.len() < size || all.len() == MEMBERS {
            return None;
        }
        let (routes, rest) = rest.split_at(size);
        let key = EndpointId::from_bytes(key).ok()?;
        all.push((key, routes.chunks_exact(places::ROUTE).filter_map(places::unpack).collect()));
        list = rest;
    }
    Some(all)
}

/// The others, and what they get to hear. `open` lets one that is not known
/// yet say who it is. `now` calls all of them at once. 0 if something is
/// damaged, and then nothing changes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_circle_tell(
    circle: *const Circle,
    list: *const u8,
    size: usize,
    text: *const u8,
    len: usize,
    open: i32,
    now: i32,
) -> i32 {
    if circle.is_null() || (list.is_null() && size != 0) || (text.is_null() && len != 0) || len > LONGEST {
        return 0;
    }
    let bytes = |at: *const u8, size: usize| {
        if size == 0 { Vec::new() } else { unsafe { slice::from_raw_parts(at, size) }.to_vec() }
    };
    let Some(members) = members(&bytes(list, size)) else {
        return 0;
    };
    let told = &unsafe { &*circle }.told;
    let news = told.borrow().news + u64::from(now != 0);
    told.send_replace(Arc::new(State {
        text: bytes(text, len),
        members,
        open: open != 0,
        news,
    }));
    1
}

/// The UDP port, or 0 while it is not open.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_circle_port(circle: *const Circle) -> u16 {
    if circle.is_null() { 0 } else { unsafe { &*circle }.port.load(Relaxed) }
}

/// Called once. Nothing is heard afterwards. Waits up to about a second.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn fx_circle_close(circle: *mut Circle) {
    if circle.is_null() {
        return;
    }
    let circle = *unsafe { Box::from_raw(circle) };
    let _ = circle.stop.send(());
    let _ = circle.thread.join();
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;

    type Log = Mutex<Vec<(Vec<u8>, i32, Vec<u8>)>>;
    extern "C" fn hear(user: usize, who: *const u8, what: i32, text: *const u8, len: usize) {
        let log = unsafe { &*(user as *const Log) };
        let who = unsafe { slice::from_raw_parts(who, 32) }.to_vec();
        let mut text = if len == 0 { Vec::new() } else { unsafe { slice::from_raw_parts(text, len) }.to_vec() };
        if what == MEMBER || what == STRANGER {
            let date = u64::from_be_bytes(text[..DATE].try_into().unwrap());
            let now = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).unwrap().as_millis() as u64;
            assert!(now >= date && now - date < 60_000);
            text.drain(..DATE);
        }
        log.lock().unwrap().push((who, what, text));
    }
    struct Device {
        circle: *mut Circle,
        log: Box<Log>,
        key: [u8; 32],
    }
    impl Device {
        fn new(n: u8) -> Self {
            let log = Box::new(Log::default());
            let circle = unsafe { fx_circle_open(&[n; 32], 0, 5, &*log as *const Log as usize, hear) };
            assert!(!circle.is_null());
            let key = *SecretKey::from_bytes(&[n; 32]).public().as_bytes();
            Self { circle, log, key }
        }
        /// As one of the others writes it down, with its address on this computer.
        fn entry(&self) -> Vec<u8> {
            for _ in 0..200 {
                let port = unsafe { fx_circle_port(self.circle) };
                if port != 0 {
                    return [&self.key[..], &[1], &places::pack(([127, 0, 0, 1], port).into())].concat();
                }
                thread::sleep(Duration::from_millis(20));
            }
            panic!("it never opened a port");
        }
        fn tell(&self, others: &[u8], text: &[u8], open: bool, now: bool) -> i32 {
            unsafe {
                fx_circle_tell(self.circle, others.as_ptr(), others.len(), text.as_ptr(), text.len(), open.into(), now.into())
            }
        }
        fn hears(&self, from: &Device, what: i32, text: &[u8]) -> bool {
            for _ in 0..600 {
                if self.log.lock().unwrap().iter().any(|(who, w, t)| who[..] == from.key && *w == what && t == text) {
                    return true;
                }
                thread::sleep(Duration::from_millis(20));
            }
            false
        }
        fn forget(&self) {
            self.log.lock().unwrap().clear();
        }
    }
    impl Drop for Device {
        fn drop(&mut self) {
            unsafe { fx_circle_close(self.circle) };
        }
    }

    #[test]
    fn both_sides_hear_each_other_and_news() {
        let (a, b) = (Device::new(1), Device::new(2));
        let long = vec![7u8; 300_000];
        assert_eq!(a.tell(&b.entry(), &long, false, false), 1);
        assert_eq!(b.tell(&a.entry(), b"what b knows", false, false), 1);
        assert!(a.hears(&b, MEMBER, b"what b knows") && b.hears(&a, MEMBER, &long));
        // News reach the other one without waiting for the next round.
        b.forget();
        assert_eq!(a.tell(&b.entry(), b"news", false, true), 1);
        assert!(b.hears(&a, MEMBER, b"news"));
    }
    #[test]
    fn news_during_a_call_are_not_lost() {
        // The second one is called before it can say who belongs to it, so the call lasts until then.
        let (a, b) = (Device::new(11), Device::new(12));
        assert_eq!(a.tell(&b.entry(), b"old", false, false), 1);
        thread::sleep(Duration::from_millis(400));
        assert_eq!(a.tell(&b.entry(), b"news", false, true), 1);
        thread::sleep(Duration::from_millis(400));
        assert_eq!(b.tell(&[&a.key[..], &[0]].concat(), b"nothing", false, false), 1);
        assert!(b.hears(&a, MEMBER, b"news"));
    }
    #[test]
    fn a_stranger_waits_until_it_is_taken_in() {
        let (a, new) = (Device::new(3), Device::new(4));
        a.tell(&[], b"the list", false, false);
        // Nobody waits for it: it is not even listened to.
        new.tell(&a.entry(), b"let me in", true, true);
        assert!(new.hears(&a, TURNED_AWAY, b""));
        assert!(a.log.lock().unwrap().is_empty());
        a.tell(&[], b"the list", true, false);
        new.tell(&a.entry(), b"let me in", true, true);
        assert!(a.hears(&new, STRANGER, b"let me in"));
        thread::sleep(Duration::from_millis(300));
        assert!(!new.log.lock().unwrap().iter().any(|(_, what, _)| *what == MEMBER));
        a.tell(&new.entry(), b"the list", false, false);
        assert!(new.hears(&a, MEMBER, b"the list"));
    }
    #[test]
    fn a_stranger_can_be_declined_and_not_ramble() {
        let (a, new) = (Device::new(5), Device::new(6));
        a.tell(&[], b"the list", true, false);
        new.tell(&a.entry(), &vec![1; SHORT + 1], true, true);
        assert!(new.hears(&a, SILENT, b""));
        new.forget();
        new.tell(&a.entry(), b"let me in", true, true);
        assert!(a.hears(&new, STRANGER, b"let me in"));
        assert_eq!(a.log.lock().unwrap().len(), 1);
        a.tell(&[], b"the list", false, false);
        assert!(new.hears(&a, TURNED_AWAY, b""));
    }
    #[test]
    fn whoever_gives_up_waiting_says_so() {
        let (a, new) = (Device::new(21), Device::new(22));
        a.tell(&[], b"the list", true, false);
        new.tell(&a.entry(), b"let me in", true, true);
        assert!(a.hears(&new, STRANGER, b"let me in"));
        let who = new.key;
        drop(new);
        assert!((0..600).any(|_| {
            thread::sleep(Duration::from_millis(20));
            a.log.lock().unwrap().iter().any(|(from, what, _)| from[..] == who && *what == SILENT)
        }));
    }
    #[test]
    fn nobody_is_turned_away_before_the_list_is_known() {
        let (early, b) = (Device::new(8), Device::new(9));
        b.tell(&early.entry(), b"b", false, true);
        thread::sleep(Duration::from_millis(1500));
        assert!(b.log.lock().unwrap().is_empty());
        early.tell(&b.entry(), b"early", false, false);
        assert!(b.hears(&early, MEMBER, b"early"));
        assert!(!b.log.lock().unwrap().iter().any(|(_, what, _)| *what == TURNED_AWAY));
    }
    #[test]
    fn damaged_lists_change_nothing() {
        let a = Device::new(7);
        let entry = a.entry();
        for bad in [
            &entry[..31],
            &entry[..33 + 17],
            &[entry.as_slice(), &[0; 5]].concat(),
            &[&entry[..32], &[9][..], &[0; 9 * places::ROUTE]].concat(),
            &entry.repeat(MEMBERS + 1),
        ] {
            assert_eq!(a.tell(bad, b"", false, false), 0);
        }
        assert_eq!(a.tell(&entry, &vec![0; LONGEST + 1], false, false), 0);
        assert_eq!(a.tell(&entry, b"", false, false), 1);
        assert!(unsafe { fx_circle_open(std::ptr::null(), 0, 5, 0, hear) }.is_null());
        assert!(unsafe { fx_circle_open(&[1; 32], 80, 5, 0, hear) }.is_null());
    }
}
