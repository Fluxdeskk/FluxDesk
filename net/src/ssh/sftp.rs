//! The SFTP session with the other computer: what may be on its way at once,
//! what is open there, and lists. Copies are in files.rs.
use super::{Client, lock};
use futures_util::{
    FutureExt, Stream, StreamExt,
    stream::{self, FuturesOrdered},
};
use russh::client::Handle;
use russh_sftp::{
    client::{Config, RawSftpSession, error::Error},
    protocol::{FileAttributes, OpenFlags, SftpHandle, StatusCode},
};
use std::{
    collections::BTreeSet,
    io,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering::Relaxed},
    },
    time::Duration,
};
use tokio::{
    sync::{Notify, OwnedSemaphorePermit, Semaphore},
    task::JoinHandle,
    time::{Instant, timeout},
};

pub const MOST: usize = 100_000;
/// Data on its way at once, at most. Enough for a fast link over a long
/// distance.
pub const WINDOW: usize = 4 * 1024 * 1024;
/// The smallest piece of a large file that is asked for by itself.
const PIECE: usize = 32 * 1024;
/// How much longer than the line needs an answer may take before less is on
/// its way. Disks and other devices need a moment too.
const SPARE: Duration = Duration::from_millis(60);
/// Files open there at once.
const FILES: usize = 16;
/// Short requests on their way at once.
pub const ASKED: usize = 64;

pub type Answer<T> = Result<T, Error>;
/// A place among the open files.
pub type Seat = Option<OwnedSemaphorePermit>;
pub struct Sftp {
    pub raw: RawSftpSession,
    pub read: usize,
    pub write: usize,
    pub renames: bool,
    pub flow: Flow,
    seats: Arc<Semaphore>,
    files: usize,
    /// The server did not say how many files may be open.
    unsure: bool,
    /// It refused another one beside the first. So there is one at a time.
    single: AtomicBool,
    /// Which computer it is. Parts there are told apart by that.
    pub place: String,
    /// The orders with work that nobody may stop halfway, and which item of
    /// it failed, and why.
    last: Mutex<Vec<u32>>,
    pub failed: Mutex<Vec<(u32, usize, String)>>,
    /// The connection is about to end. Nothing may begin that has to be ended.
    pub leaving: AtomicBool,
    /// Taken by everything that is open, until it is closed and cleared away.
    tidy: Arc<Semaphore>,
    /// Its process there has ended. The next request starts another.
    pub over: AtomicBool,
}
pub const TIDY: u32 = 4096;
impl Sftp {
    pub async fn answers(&self) -> bool {
        !matches!(self.raw.realpath(".").await, Err(e) if !matches!(e, Error::Status(_)))
    }
    pub async fn seat(&self) -> Seat {
        let many = if self.single.load(Relaxed) { self.files } else { 1 };
        self.seats.clone().acquire_many_owned(many as u32).await.ok()
    }
    /// Open something there. A server can refuse because others are open and
    /// not say that. Then it is asked again without them, and if that helps,
    /// there is one at a time from now on.
    pub async fn open<T, F: Future<Output = Answer<T>>>(&self, seat: &mut Seat, ask: impl Fn() -> F) -> Answer<T> {
        let others = |seat: &Seat| self.seats.available_permits() + seat.as_ref().map_or(0, |s| s.num_permits()) < self.files;
        let crowded = others(seat);
        let first = ask().await;
        if !self.unsure || !refused(&first) || !(crowded || others(seat)) {
            return first;
        }
        // Its own place first. Two that wait for each other's would wait for good.
        *seat = None;
        *seat = self.seats.clone().acquire_many_owned(self.files as u32).await.ok();
        let second = ask().await;
        if second.is_ok() {
            self.single.store(true, Relaxed);
        }
        second
    }
    /// The entry itself, not what it leads to. Some servers cannot tell that
    /// apart. What they do say is enough, except for deleting.
    pub async fn own(&self, path: &str) -> Answer<FileAttributes> {
        let own = match self.raw.lstat(path).await {
            Err(Error::Status(s)) if s.status_code == StatusCode::OpUnsupported => self.raw.stat(path).await,
            own => own,
        };
        own.map(|a| a.attrs)
    }
    /// Remove a file that may be there. `tidied` waits for it.
    pub fn forget(self: &Arc<Self>, path: String) {
        let (sftp, busy) = (self.clone(), self.tidy.clone().try_acquire_owned());
        tokio::spawn(async move {
            let _ = sftp.raw.remove(path).await;
            drop(busy);
        });
    }
    /// For work of that order that nobody may stop halfway.
    pub fn last(self: &Arc<Self>, order: u32) -> Last {
        lock(&self.last).push(order);
        Last(self.clone(), order)
    }
    /// Once all such work of that order has ended, however long it takes.
    pub async fn ended(&self, order: u32) {
        loop {
            let free = FREE.notified();
            tokio::pin!(free);
            free.as_mut().enable();
            if !lock(&self.last).contains(&order) {
                return;
            }
            free.await;
        }
    }
    /// Once everything that was open is closed, and what it left is gone.
    pub async fn tidied(&self) {
        let _ = timeout(Duration::from_secs(3), self.tidy.acquire_many(TIDY)).await;
    }
}
pub struct Last(Arc<Sftp>, u32);
impl Drop for Last {
    fn drop(&mut self) {
        let mut last = lock(&self.0.last);
        if let Some(at) = last.iter().position(|order| *order == self.1) {
            last.swap_remove(at);
        }
        FREE.notify_waiters();
    }
}
/// What is being written, here and there, by all connections of this app. Two
/// that write to the same place would mix up what they bring.
static WRITTEN: Mutex<BTreeSet<String>> = Mutex::new(BTreeSet::new());
static FREE: Notify = Notify::const_new();
pub struct Turn(String);
impl Turn {
    /// Waits until nobody else writes there.
    pub async fn wait(place: String, sftp: &Sftp, seat: &mut Seat) -> Arc<Self> {
        loop {
            let free = FREE.notified();
            tokio::pin!(free);
            free.as_mut().enable();
            if lock(&WRITTEN).insert(place.clone()) {
                return Arc::new(Self(place));
            }
            // The other one may need a place among the open files to end.
            *seat = None;
            free.await;
            *seat = sftp.seat().await;
        }
    }
}
/// Whether someone is writing there.
pub fn is_written(place: &str) -> bool {
    lock(&WRITTEN).contains(place)
}
impl Drop for Turn {
    fn drop(&mut self) {
        lock(&WRITTEN).remove(&self.0);
        FREE.notify_waiters();
    }
}
/// No without a reason. That can be anything.
pub fn refused<T>(answer: &Answer<T>) -> bool {
    matches!(answer, Err(Error::Status(s)) if s.status_code == StatusCode::Failure)
}

/// How much of files may be on its way at once. What the line cannot carry yet
/// only waits on it, in front of the keys and echoes of terminals on the same
/// connection. So there is more of it as long as answers come soon, and less
/// once they take much longer than the line does by itself.
pub struct Flow {
    room: Arc<Semaphore>,
    most: usize,
    pace: Mutex<Pace>,
}
struct Pace {
    /// Bytes that may be on their way, and for how many there is room by now.
    now: usize,
    given: usize,
    /// The shortest time an answer took.
    best: Duration,
    /// When there was last less of it.
    cut: Instant,
}
/// A piece of a file on its way, and the room it takes.
pub struct Ride {
    room: OwnedSemaphorePermit,
}
impl Ride {
    pub fn size(&self) -> usize {
        self.room.num_permits()
    }
}
impl Flow {
    /// It begins with little. On a line that carries more, that nearly doubles
    /// with each round of answers.
    pub fn new(most: usize) -> Self {
        let now = (4 * PIECE).min(most);
        let pace = Pace { now, given: now, best: Duration::MAX, cut: Instant::now() };
        Self { room: Arc::new(Semaphore::new(now)), most, pace: Mutex::new(pace) }
    }
    /// Room for a piece of up to `wanted` bytes. Large ones need fewer answers,
    /// and are only worth it where several of them fit on the line.
    pub async fn enter(&self, wanted: usize) -> Ride {
        let least = wanted.clamp(1, PIECE);
        let mut room = self.room.clone().acquire_many_owned(least as u32).await.expect("nobody closes it");
        let more = wanted.min(lock(&self.pace).now / 4).saturating_sub(least);
        if more > 0 && let Ok(rest) = self.room.clone().try_acquire_many_owned(more as u32) {
            room.merge(rest);
        }
        Ride { room }
    }
    /// The answer for that piece came after this time.
    pub fn arrived(&self, mut ride: Ride, took: Duration) {
        let mut p = lock(&self.pace);
        p.best = p.best.min(took);
        let (least, limit) = ((2 * PIECE).min(self.most), p.best * 2 + SPARE);
        if Instant::now() - took <= p.cut {
            // Asked for before there was less, so it knows nothing of that.
        } else if took < limit {
            // The closer to the limit, the less is added. Unless all of it is
            // in use, this says nothing about more.
            if self.room.available_permits() < PIECE {
                let spare = 1.0 - took.as_secs_f64() / limit.as_secs_f64();
                p.now = (p.now + (ride.size() as f64 * spare) as usize).min(self.most);
            }
        } else if p.now > least {
            p.now = (p.now - p.now / 4).max(least);
            p.cut = Instant::now();
        } else {
            // Hardly anything is in front of it, so it is the way itself that
            // takes longer now.
            p.best = took;
        }
        if p.given < p.now {
            self.room.add_permits(p.now - p.given);
            p.given = p.now;
        } else if let Some(less) = ride.room.split((p.given - p.now).min(ride.size())) {
            p.given -= less.num_permits();
            less.forget();
        }
    }
}

/// Something open there. Whatever ends the copy, it is closed. What was written
/// under a name of its own goes away too, unless there is enough of it.
pub struct Held {
    sftp: Arc<Sftp>,
    pub handle: SftpHandle,
    pub part: Option<String>,
    open: bool,
    busy: Seat,
    /// Nobody else writes there until all of it is cleared away.
    turn: Option<Arc<Turn>>,
}
impl Held {
    /// This goes on by itself. What was opened for someone who left has to be
    /// closed all the same.
    pub async fn open(
        sftp: &Arc<Sftp>,
        part: Option<&str>,
        turn: Option<Arc<Turn>>,
        ask: impl Future<Output = Answer<russh_sftp::protocol::Handle>> + Send + 'static,
    ) -> Answer<Self> {
        let (sftp, part, busy) = (sftp.clone(), part.map(str::to_owned), sftp.tidy.clone().try_acquire_owned().ok());
        let asked = tokio::spawn(async move { ask.await.map(|new| Self { sftp, handle: new.handle, part, open: true, busy, turn }) });
        asked.await.unwrap_or(Err(Error::Timeout))
    }
    pub async fn file(sftp: &Arc<Sftp>, path: &str, how: OpenFlags, attrs: FileAttributes, part: Option<&str>, turn: Option<Arc<Turn>>) -> Answer<Self> {
        let (to, path) = (sftp.clone(), path.to_owned());
        Self::open(sftp, part, turn, async move { to.raw.open(path, how, attrs).await }).await
    }
    async fn folder(sftp: &Arc<Sftp>, path: &str) -> Answer<Self> {
        let (to, path) = (sftp.clone(), path.to_owned());
        Self::open(sftp, None, None, async move { to.raw.opendir(path).await }).await
    }
    pub async fn close(&mut self) -> Answer<()> {
        self.open = false;
        self.sftp.raw.close(self.handle.clone()).await.map(drop)
    }
    /// The same where the answer changes nothing, so nobody waits for it.
    pub fn shut(&mut self) {
        let _ = self.close().now_or_never();
    }
}
impl Drop for Held {
    fn drop(&mut self) {
        let (part, open) = (self.part.take(), self.open);
        if let Ok(runtime) = tokio::runtime::Handle::try_current()
            && (open || part.is_some())
        {
            let (sftp, handle, busy, turn) = (self.sftp.clone(), self.handle.clone(), self.busy.take(), self.turn.take());
            runtime.spawn(async move {
                if open {
                    let _ = sftp.raw.close(handle).await;
                }
                if let Some(part) = part {
                    let _ = sftp.raw.remove(part).await;
                }
                drop((busy, turn));
            });
        }
    }
}
/// Work that goes on by itself, but not longer than someone waits for it.
pub struct Ahead<T>(JoinHandle<T>);
impl<T: Send + 'static> Ahead<T> {
    pub async fn done(mut self) -> Option<T> {
        (&mut self.0).await.ok()
    }
}
impl<T> Drop for Ahead<T> {
    fn drop(&mut self) {
        self.0.abort();
    }
}
/// The answers about all of these in their order. While someone is busy with
/// the first of them, the next ones are asked for already.
pub fn ahead<I, T: Send + 'static, F: Future<Output = T> + Send + 'static>(list: Vec<I>, ask: impl Fn(I) -> F) -> impl Stream<Item = T> {
    let asked = stream::iter(list).map(move |one| Ahead(tokio::spawn(ask(one))).done());
    asked.buffered(ASKED).filter_map(|done| async move { done })
}
/// Disks can take their time, and terminals go on meanwhile.
pub async fn aside<T: Send + 'static>(work: impl FnOnce() -> io::Result<T> + Send + 'static) -> io::Result<T> {
    let done = tokio::task::spawn_blocking(work).await;
    done.unwrap_or_else(|_| Err(io::Error::other("It could not be done")))
}
pub fn explain(e: Error) -> String {
    match e {
        Error::Status(s) => match s.status_code {
            StatusCode::NoSuchFile => "It is not there anymore.".into(),
            StatusCode::PermissionDenied => "This account may not do that.".into(),
            _ if s.error_message.is_empty() => format!("The server refused: {}.", s.status_code),
            _ => format!("The server refused: {}.", s.error_message.trim_end_matches('.')),
        },
        Error::Timeout => "The server did not answer in time.".into(),
        Error::Limited(text) => format!("{text}."),
        e => format!("{e}."),
    }
}
pub fn about(name: &str) -> impl Fn(Error) -> String {
    move |e| format!("{name}: {}", explain(e))
}
/// What is in a folder there. A long one takes many answers, so the longer it
/// gets, the more of them are asked for at once.
pub async fn list(sftp: &Arc<Sftp>, folder: &str) -> Answer<Vec<(String, FileAttributes)>> {
    let mut held = Held::folder(sftp, folder).await?;
    let (mut found, mut ahead, mut most) = (Vec::new(), FuturesOrdered::new(), 2);
    let result = loop {
        while ahead.len() < most {
            ahead.push_back(sftp.raw.readdir(held.handle.clone()));
        }
        match ahead.next().await {
            Some(Ok(names)) if !names.files.is_empty() => {
                for file in names.files {
                    let name = file.filename.to_string_lossy().into_owned();
                    if name != "." && name != ".." && !name.contains('/') {
                        found.push((name, file.attrs));
                    }
                }
                if found.len() > MOST {
                    break Err(Error::Limited("This folder has too many entries to list".into()));
                }
                most = (most * 2).min(16);
            }
            Some(Err(Error::Status(s))) if s.status_code == StatusCode::Eof => break Ok(()),
            Some(Err(e)) => break Err(e),
            _ => break Ok(()),
        }
    };
    drop(ahead);
    held.shut();
    result.map(|()| found)
}
pub async fn start(handle: &Handle<Client>, place: String) -> Result<Arc<Sftp>, String> {
    let failed = |e: russh::Error| format!("The server does not offer file access: {e}.");
    let mut channel = handle.channel_open_session().await.map_err(failed)?;
    channel.request_subsystem(true, "sftp").await.map_err(failed)?;
    loop {
        match channel.wait().await {
            Some(russh::ChannelMsg::Success) => break,
            Some(russh::ChannelMsg::WindowAdjusted { .. }) => {}
            _ => return Err("The server does not offer file access (SFTP) for this account.".into()),
        }
    }
    let config = Config {
        request_timeout_secs: 60,
        ..Config::default()
    };
    let raw = RawSftpSession::new_with_config(channel.into_stream(), config);
    let version = raw.init().await.map_err(explain)?;
    let (mut read, mut write, mut files, mut unsure) = (32 * 1024, 32 * 1024, FILES, true);
    if version.extensions.contains_key("limits@openssh.com")
        && let Ok(limits) = raw.limits().await
    {
        // Larger pieces need fewer answers. Packets also carry a header.
        let fit = |n: u64| n.clamp(4096, 128 * 1024).min(limits.max_packet_len.max(8192) - 1024);
        if limits.max_read_len > 0 {
            read = fit(limits.max_read_len) as usize;
        }
        if limits.max_write_len > 0 {
            write = fit(limits.max_write_len) as usize;
        }
        // Someone may look at folders meanwhile.
        if limits.max_open_handles > 0 {
            (files, unsure) = (files.min(limits.max_open_handles.saturating_sub(2).max(1) as usize), false);
        }
    }
    let renames = version.extensions.contains_key("posix-rename@openssh.com");
    Ok(Arc::new(Sftp {
        raw,
        read,
        write,
        renames,
        place,
        flow: Flow::new((128 * read.min(write)).min(WINDOW)),
        last: Mutex::default(),
        failed: Mutex::default(),
        leaving: AtomicBool::new(false),
        seats: Arc::new(Semaphore::new(files)),
        files,
        unsure,
        single: AtomicBool::new(false),
        tidy: Arc::new(Semaphore::new(TIDY as usize)),
        over: AtomicBool::new(false),
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    /// As much is on its way as the line carries, and hardly more.
    #[tokio::test]
    async fn the_line_is_busy_and_not_full() {
        // Bytes a second, how long the way is in milliseconds, first and later,
        // how much to carry, and between what a narrow line should end up.
        let narrow = (1_250_000, 30, 30, 1 << 20, 2 * PIECE, 10 * PIECE);
        let fast = (2_000_000_000, 40, 40, 200 << 20, WINDOW, WINDOW);
        // Another way through the network, longer than the first.
        let moved = (2_000_000_000, 5, 90, 200 << 20, WINDOW / 2, WINDOW);
        for (rate, first, later, all, least, most) in [narrow, fast, moved] {
            let (flow, begun) = (Flow::new(WINDOW), Instant::now());
            let (mut left, mut free, mut ahead) = (all, begun, stream::FuturesUnordered::new());
            let mut longest = Duration::ZERO;
            while left > 0 || !ahead.is_empty() {
                tokio::select! {
                    biased;
                    ride = flow.enter(left.min(128 * 1024)), if left > 0 => {
                        left -= ride.size();
                        free = free.max(Instant::now()) + Duration::from_secs(ride.size() as u64) / rate;
                        let due = free + Duration::from_millis(if left > all / 2 { first } else { later });
                        ahead.push(async move {
                            let begun = Instant::now();
                            tokio::time::sleep_until(due).await;
                            (ride, begun.elapsed())
                        });
                    }
                    Some((ride, took)) = ahead.next(), if !ahead.is_empty() => {
                        if left < all / 2 {
                            longest = longest.max(took);
                        }
                        flow.arrived(ride, took);
                    }
                }
            }
            let (now, given) = (lock(&flow.pace).now, flow.room.available_permits());
            assert!((least..=most).contains(&now), "{rate} bytes, {first} to {later} ms: {now}");
            assert!(given >= now, "no room is lost");
            if rate < 2_000_000 {
                let ideal = all as f64 / f64::from(rate) + 0.03;
                assert!(begun.elapsed().as_secs_f64() < ideal * 1.25, "{:?} instead of {ideal}", begun.elapsed());
                assert!(longest < Duration::from_millis(300), "a key would wait {longest:?}");
            }
        }
    }
}
