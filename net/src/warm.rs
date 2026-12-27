//! The way to a saved computer stays open for a moment after asking about it.
//!
//! Before anything goes over a relay, this computer has to sign in there, which
//! takes several round trips. The list of saved computers asks each of them
//! again and again, and often one of them is dialed right after. So a thread
//! keeps the endpoint that asked, for the next question or for the session. If
//! the other computer knows how, the connection stays as well. It has usually
//! found the direct path by the time somebody wants to connect.
use crate::{
    Allowed, COME, DETAIL, Directory, NOTE, Pairing, READY, REVOKED, SILENT, ask, directory,
    endpoint, note, pilot::Gauge, routes, verdict,
};
use iroh::{
    Endpoint, SecretKey,
    endpoint::{Connection, RecvStream, SendStream},
};
use std::{
    sync::{
        Arc, Mutex, MutexGuard,
        atomic::{AtomicBool, AtomicU64, Ordering::Relaxed},
        mpsc as plain,
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant, SystemTime},
};
use tokio::{
    runtime::Runtime,
    sync::{mpsc, oneshot},
    time::timeout,
};

/// How long it stays after an answer. The list asks every 20 seconds.
const KEEP: Duration = Duration::from_secs(25);
/// How many wait at the same time. Others are dialed from the beginning.
const MOST: usize = 8;
/// A way that worked a moment ago answers within this time, or not at all.
pub const QUICK: Duration = Duration::from_secs(3);

/// A connection that the other computer keeps as well. It answers each question
/// with a byte, and a session can begin on it.
pub struct Line {
    conn: Connection,
    questions: SendStream,
    answers: RecvStream,
    /// Answers that are still to come. A question can be called off.
    owed: usize,
}
impl Line {
    pub fn new(conn: Connection, questions: SendStream, answers: RecvStream) -> Self {
        Self {
            conn,
            questions,
            answers,
            owed: 0,
        }
    }
    async fn answered(&mut self) -> bool {
        while self.owed > 0 {
            if self.answers.read_exact(&mut [0u8; 1]).await.is_err() {
                return false;
            }
            self.owed -= 1;
        }
        true
    }
    /// Whether that computer would still let this one in. SILENT if it hung up,
    /// which says nothing.
    async fn ask(&mut self) -> i32 {
        self.owed += 1;
        if self.questions.write_all(&[1]).await.is_ok() && self.answered().await {
            return READY;
        }
        match self.conn.close_reason().map(|why| verdict(&why)) {
            Some(REVOKED) => REVOKED,
            _ => SILENT,
        }
    }
    /// A session on this connection, once the other computer has agreed. What
    /// it has against it, it says again to a new connection.
    pub async fn begin(mut self, key: &[u8]) -> Option<crate::Session> {
        let (mut send, recv) = self.conn.open_bi().await.ok()?;
        send.write_all(key).await.ok()?;
        // Answers that nobody waited for may come first.
        let mut said = [0u8; 1];
        while said[0] != COME {
            self.answers.read_exact(&mut said).await.ok()?;
        }
        note(
            DETAIL,
            format_args!("The session starts on the connection of the last check."),
        );
        Some((self.conn, send, recv))
    }
}

/// An endpoint, and the relays it was made for.
pub struct Open {
    pub ep: Endpoint,
    pub line: Option<Line>,
    dir: Directory,
    relay_only: bool,
    used: SystemTime,
}
impl Open {
    /// The settings can have changed meanwhile. A computer that slept has lost
    /// its connections, and only the clock on the wall knows about that.
    pub fn fits(&self, dir: &Directory, relay_only: bool) -> bool {
        self.relay_only == relay_only
            && self.dir == *dir
            && !self.ep.is_closed()
            && self
                .used
                .elapsed()
                .is_ok_and(|passed| passed < KEEP + Duration::from_secs(10))
    }
}
/// A session, for the thread that kept the way or for one of its own.
pub type Session = Box<dyn FnOnce(Runtime, Option<Open>) + Send>;

/// Whether that computer would let this one in.
pub struct Question {
    pub ticket: Vec<u8>,
    pub options: i32,
    /// Resolves once nobody waits for the answer.
    pub dropped: oneshot::Receiver<()>,
    pub answer: plain::Sender<i32>,
}

pub struct Keeper {
    /// Of its connection, which the session goes on with.
    pub gauge: Arc<Gauge>,
    serial: u64,
    /// This computer has another identity for each saved one.
    who: [u8; 32],
    questions: mpsc::UnboundedSender<Question>,
    session: oneshot::Sender<Session>,
    thread: JoinHandle<()>,
    /// Whether it only waits.
    idle: bool,
}
static KEEPERS: Mutex<Vec<Keeper>> = Mutex::new(Vec::new());
fn keepers() -> MutexGuard<'static, Vec<Keeper>> {
    KEEPERS
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

pub fn runtime() -> std::io::Result<Runtime> {
    tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
}
/// Give QUIC a bounded interval to say goodbye before the runtime ends.
pub async fn farewell(ep: Endpoint) {
    let _ = timeout(Duration::from_millis(250), ep.close()).await;
}

/// Ask through the endpoint that is already there, or through a new one.
/// Returns false if there is no thread for it.
pub fn put(identity: &SecretKey, mut question: Question) -> bool {
    static NEXT: AtomicU64 = AtomicU64::new(1);
    let who = *identity.public().as_bytes();
    let mut all = keepers();
    if let Some(at) = all.iter().position(|one| one.who == who) {
        match all[at].questions.send(question) {
            Ok(()) => {
                all[at].idle = false;
                return true;
            }
            // It has just given up waiting.
            Err(back) => {
                question = back.0;
                all.remove(at);
            }
        }
    }
    let serial = NEXT.fetch_add(1, Relaxed);
    let (questions, asked) = mpsc::unbounded_channel();
    let (session, taken) = oneshot::channel();
    let keys = Pairing {
        identity: identity.clone(),
        allowed: Allowed::default(),
        port: 0,
    };
    let _ = questions.send(question);
    let gauge = Gauge::new();
    let measure = gauge.clone();
    let Ok(thread) = thread::Builder::new()
        .name("FluxDesk check".into())
        .spawn(move || keep(serial, keys, measure, asked, taken))
    else {
        return false;
    };
    all.push(Keeper {
        gauge,
        serial,
        who,
        questions,
        session,
        thread,
        idle: false,
    });
    true
}

/// The computers that sessions of this app visit, and whether they are there.
///
/// A relay hands what arrives for an identity to its newest connection. A check
/// beside a session has the same identity, so without a direct path it would
/// take the session's packets away. The session knows the answer anyway.
static VISITS: Mutex<Vec<([u8; 32], Arc<AtomicBool>)>> = Mutex::new(Vec::new());
fn visits() -> MutexGuard<'static, Vec<([u8; 32], Arc<AtomicBool>)>> {
    VISITS
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
pub struct Visit(Arc<AtomicBool>);
impl Visit {
    pub fn new(identity: &SecretKey) -> Self {
        let there = Arc::<AtomicBool>::default();
        visits().push((*identity.public().as_bytes(), there.clone()));
        Self(there)
    }
    pub fn arrived(&self) {
        self.0.store(true, Relaxed);
    }
}
impl Drop for Visit {
    fn drop(&mut self) {
        visits().retain(|(_, there)| !Arc::ptr_eq(there, &self.0));
    }
}
/// Whether a session has reached it. None: nobody visits it.
pub fn visited(identity: &SecretKey) -> Option<bool> {
    let who = *identity.public().as_bytes();
    let all = visits();
    let mut mine = all.iter().filter(|(one, _)| *one == who).peekable();
    mine.peek()?;
    Some(mine.any(|(_, there)| there.load(Relaxed)))
}

/// The thread that keeps the way to this computer, for a session.
pub fn take(identity: &SecretKey) -> Option<Keeper> {
    let who = *identity.public().as_bytes();
    let mut all = keepers();
    let at = all.iter().position(|one| one.who == who)?;
    Some(all.remove(at))
}
impl Keeper {
    /// Hands the session to it. Gives it back if the thread has just ended.
    pub fn give(self, session: Session) -> Result<JoinHandle<()>, Session> {
        self.session.send(session).map(|()| self.thread)
    }
}

#[cfg(test)]
pub fn waiting(identity: &SecretKey) -> bool {
    keepers().iter().any(|one| one.who == *identity.public().as_bytes())
}

/// The thread waits now. The list asks from its top, where the computers are
/// that somebody used last. So if there are many, the one that came last goes,
/// but never the one that has just answered.
fn rest(serial: u64) {
    let mut all = keepers();
    if let Some(one) = all.iter_mut().find(|one| one.serial == serial) {
        one.idle = true;
    }
    if all.iter().filter(|one| one.idle).count() > MOST {
        let last = all
            .iter()
            .enumerate()
            .filter(|(_, one)| one.idle && one.serial != serial)
            .max_by_key(|(_, one)| one.serial);
        if let Some((at, _)) = last {
            all.remove(at);
        }
    }
}

fn keep(
    serial: u64,
    keys: Pairing,
    gauge: Arc<Gauge>,
    mut asked: mpsc::UnboundedReceiver<Question>,
    mut taken: oneshot::Receiver<Session>,
) {
    let Ok(rt) = runtime() else {
        keepers().retain(|one| one.serial != serial);
        return;
    };
    let mut open: Option<Open> = None;
    let next = loop {
        let question = rt.block_on(async {
            tokio::select! {
                biased;
                session = &mut taken => Err(session.ok()),
                question = asked.recv() => question.ok_or(None),
                _ = tokio::time::sleep(KEEP) => Err(None),
            }
        });
        let Question {
            ticket,
            options,
            dropped,
            answer,
        } = match question {
            Ok(question) => question,
            Err(next) => break next,
        };
        let said = rt.block_on(async {
            tokio::select! {
                biased;
                // The session does not wait for the answer, it finds out itself.
                session = &mut taken => Err(session.ok()),
                _ = dropped => Ok(None),
                said = asking(&mut open, ticket, options, &keys, &gauge) => Ok(Some(said)),
            }
        });
        match said {
            Err(next) => break next,
            // Nothing is worth keeping for a computer that does not answer.
            Ok(Some(said)) if said != READY => {
                keepers().retain(|one| one.serial != serial);
                let _ = answer.send(said);
                break None;
            }
            Ok(said) => {
                // A session that began meanwhile has its own way there.
                let beside = visited(&keys.identity).is_some();
                if !beside {
                    rest(serial);
                }
                if let Some(said) = said {
                    let _ = answer.send(said);
                }
                if beside {
                    break None;
                }
            }
        }
    };
    keepers().retain(|one| one.serial != serial);
    // One may have been on its way here while this ended.
    taken.close();
    if let Some(session) = next.or_else(|| taken.try_recv().ok()) {
        // Whoever still asks hears it from the session.
        drop(asked);
        return session(rt, open);
    }
    if let Some(open) = open {
        rt.block_on(farewell(open.ep));
    }
    rt.shutdown_timeout(Duration::from_millis(100));
}

/// `open` has the endpoint also when this is called off in the middle.
async fn asking(
    open: &mut Option<Open>,
    mut ticket: Vec<u8>,
    options: i32,
    keys: &Pairing,
    gauge: &Arc<Gauge>,
) -> i32 {
    let Ok((dir, relay_only)) = directory(false, &mut ticket, options, true) else {
        return SILENT;
    };
    if let Some(mut kept) = open.take() {
        if kept.fits(&dir, relay_only) {
            kept.used = SystemTime::now();
            let kept = open.insert(kept);
            let quick = async {
                if let Some(line) = &mut kept.line {
                    let said = line.ask().await;
                    if said != SILENT {
                        return said;
                    }
                    // It hung up, perhaps as it started again.
                    kept.line = None;
                }
                let (said, line) = ask(&kept.ep, &dir, &ticket).await;
                kept.line = line;
                said
            };
            if let Ok(said @ 1..) = timeout(QUICK, quick).await {
                return said;
            }
            // Another network, perhaps. A new endpoint tells that apart from a
            // computer that is off.
        } else {
            *open = Some(kept);
        }
        if let Some(old) = open.take() {
            tokio::spawn(farewell(old.ep));
        }
    }
    // A relay has to be reached first. Packets may also get lost on the way.
    let limit = Duration::from_secs(if dir.entries.is_empty() { 4 } else { 8 });
    let Ok(ep) = endpoint(false, &dir, relay_only, Some(keys), gauge).await else {
        return SILENT;
    };
    let fresh = open.insert(Open {
        ep,
        line: None,
        dir,
        relay_only,
        used: SystemTime::now(),
    });
    let Ok((said, line)) = timeout(limit, ask(&fresh.ep, &fresh.dir, &ticket)).await else {
        return SILENT;
    };
    fresh.line = line;
    said
}

/// Sessions of a viewer say goodbye after their owner has gone on.
static LEAVING: Mutex<Vec<JoinHandle<()>>> = Mutex::new(Vec::new());
pub fn leave(thread: JoinHandle<()>) {
    let mut all = LEAVING
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    all.retain(|one| !one.is_finished());
    all.push(thread);
}
/// Waits for them, so that the program can end, but never for long.
pub fn settle() {
    let all = std::mem::take(
        &mut *LEAVING
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()),
    );
    let latest = Instant::now() + Duration::from_millis(1500);
    while all.iter().any(|one| !one.is_finished()) && Instant::now() < latest {
        thread::sleep(Duration::from_millis(5));
    }
}
/// What a session leaves behind: its endpoint, and a port of the router.
pub async fn clear(ep: Option<Endpoint>) {
    if let Some(ep) = ep {
        farewell(ep).await;
    }
    routes::closed().await;
}
/// For the log, when a session has to start over.
pub fn gone() {
    note(
        NOTE,
        format_args!("The way that was kept open no longer works, so the connection starts anew."),
    );
}
