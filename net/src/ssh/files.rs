//! Files of the other computer over SFTP: a list to look through and copies
//! in both directions. A copy arrives under a name of its own and takes the
//! right one once it is complete. That name notes the size and time of the
//! source, so a copy that was cut off goes on where it stopped. Names from
//! the server are not trusted.
//!
//! An answer can take long to arrive, so much is asked for at once. `Walk`
//! goes through what is to be copied in its order, asks the person and makes
//! folders. The files it hands out are under way by themselves, up to 16
//! at once. How much of them may be on the line is for sftp.rs.
use super::{
    Client, Shared, Value, json, lock, number,
    sftp::{ASKED, Answer, Held, MOST, Ride, Seat, Sftp, WINDOW, about, ahead, aside, explain, is_written, list, refused, start, Turn},
    text,
};
use futures_util::{
    Stream, StreamExt,
    future::join as both,
    stream::{self, FuturesOrdered},
};
use russh::client::Handle;
use russh_sftp::{
    client::error::Error,
    protocol::{FileAttributes, OpenFlags, SftpHandle, StatusCode},
};
use std::{
    collections::{HashMap, HashSet},
    hash::{BuildHasher, Hash, RandomState},
    io::{self, ErrorKind},
    path::{Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicU64, Ordering::Relaxed},
    },
    time::{Duration, SystemTime},
};
use tokio::{
    fs,
    io::{AsyncReadExt, AsyncSeekExt, AsyncWriteExt},
    sync::{Semaphore, oneshot},
    task::{AbortHandle, JoinSet},
    time::Instant,
};

/// Megabytes of large files under way at once. One of more than that goes
/// without another large one.
const BULK: u64 = 4;
/// The end of an unfinished copy that is compared before it goes on.
const PROOF: u64 = 64 * 1024;
/// Less than this is not worth a file that waits for another try.
const WORTH: u64 = 256 * 1024;
const ENDING: &str = ".fluxpart";
/// Without any progress for so long, a write over an old file has failed.
const IDLE: Duration = Duration::from_secs(if cfg!(test) { 2 } else { 60 });

pub struct Files {
    shared: Arc<Shared>,
    handle: Arc<Handle<Client>>,
    place: String,
    session: Arc<tokio::sync::Mutex<Option<Arc<Sftp>>>>,
    /// Each with what stops it.
    jobs: Mutex<HashMap<u32, (AbortHandle, Option<oneshot::Sender<()>>)>>,
}
type Result<T> = std::result::Result<T, String>;

fn is_full(e: &io::Error) -> bool {
    // Or the file is larger than this kind of disk can take.
    matches!(e.kind(), ErrorKind::StorageFull | ErrorKind::QuotaExceeded | ErrorKind::FileTooLarge)
}
fn own(name: &str) -> impl Fn(std::io::Error) -> String {
    move |e| match e.kind() {
        ErrorKind::PermissionDenied => format!("{name}: This computer does not allow it."),
        ErrorKind::StorageFull => format!("{name}: The disk is full."),
        _ => format!("{name}: {e}."),
    }
}
fn join(folder: &str, name: &str) -> String {
    if folder.ends_with('/') {
        format!("{folder}{name}")
    } else {
        format!("{folder}/{name}")
    }
}
fn leaf(path: &str) -> &str {
    path.trim_end_matches('/').rsplit('/').next().unwrap_or(path)
}
/// A name from the server that is safe to create here, or None. It must stay
/// inside the chosen folder on every system.
pub fn safe(name: &str) -> Option<String> {
    if name.is_empty() || name == "." || name == ".." || name.contains(['/', '\0']) {
        return None;
    }
    if !cfg!(windows) {
        return Some(name.to_owned());
    }
    Some(plain(name))
}
/// Windows gives some characters, endings and names a meaning.
fn plain(name: &str) -> String {
    let mut out: String = name
        .chars()
        .map(|c| if c.is_control() || r#"<>:"/\|?*"#.contains(c) { '_' } else { c })
        .collect();
    if out.ends_with(['.', ' ']) {
        out.pop();
        out.push('_');
    }
    let stem = out.split('.').next().unwrap_or_default().trim_end().to_ascii_uppercase();
    let numbered = stem.len() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT"));
    if matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL") || (numbered && stem.ends_with(|c: char| c.is_ascii_digit())) {
        out.insert(0, '_');
    }
    out
}

/// The name of an unfinished copy, and how all of the same source and target
/// begin. Another size or time of the source makes another name.
pub(super) fn part(target: &str, source: &str, size: u64, time: u32) -> (String, String) {
    let short: String = target.chars().take(40).collect();
    let print = target.bytes().chain([0]).chain(source.bytes()).fold(0xcbf2_9ce4_8422_2325u64, |h, b| (h ^ u64::from(b)).wrapping_mul(0x100_0000_01b3));
    let family = format!(".{short}.{print:016x}-");
    (format!("{family}{size:x}-{time:x}{ENDING}"), family)
}
/// Whether it is a name as `part` makes them. Others can end the same way.
fn unfinished(name: &str) -> bool {
    let hex = |text: &str| !text.is_empty() && text.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'));
    let Some(name) = name.strip_prefix('.').and_then(|n| n.strip_suffix(ENDING)) else { return false };
    let mut ends = name.rsplitn(3, '-');
    let (time, size, front) = (ends.next().unwrap_or_default(), ends.next().unwrap_or_default(), ends.next().unwrap_or_default());
    hex(time) && hex(size) && front.rsplit_once('.').is_some_and(|(_, print)| print.len() == 16 && hex(print))
}
/// Where a server cannot replace in one step, the old file has this name for a
/// moment. No other one is ever taken for it.
fn old_name(target: &str, source: &str) -> String {
    format!("{}old", part(target, source, 0, 0).1)
}
fn beside(path: &str, name: &str) -> String {
    join(path.rsplit_once('/').map_or("", |(place, _)| place), name)
}
fn seconds(time: std::io::Result<SystemTime>) -> Option<u32> {
    time.ok().and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok()).map(|d| d.as_secs() as u32)
}
/// Whether the server said no. If not, nobody knows what became of it.
fn answered(e: &Error) -> bool {
    matches!(e, Error::Status(_) | Error::Limited(_))
}
/// Whether a finished copy is of this source. Some disks count in twos.
fn same(size: u64, time: Option<u32>, there: (Option<u64>, Option<u32>)) -> bool {
    there.0 == Some(size) && matches!((time, there.1), (Some(a), Some(b)) if a.abs_diff(b) <= 2)
}
/// The source ended before the size it had at first. What arrived is not that file.
fn shorter(name: &str, got: u64, size: u64) -> String {
    format!("{name}: Only {got} of {size} bytes arrived. The file became shorter while it was copied.")
}
/// The name of a copy that is under way, as disks see it that take large and
/// small letters for the same.
fn key(target: &str) -> String {
    target.to_lowercase()
}
/// What the copies of a window did last at each place. One that goes on passes
/// only what it completed itself, as a file of the same size and time can still
/// be another one. All of it goes with the window.
#[derive(Default)]
pub struct Brought {
    keys: RandomState,
    by: Mutex<HashMap<u64, u64>>,
    /// Files that were to get their name when the line went, each with its
    /// unfinished one. If that is gone, they can have it.
    asked: Mutex<HashMap<u64, String>>,
}
impl Brought {
    fn mark(&self, place: impl Hash, what: impl Hash) {
        lock(&self.by).insert(self.keys.hash_one(place), self.keys.hash_one(what));
    }
    fn has(&self, place: impl Hash, what: impl Hash) -> bool {
        lock(&self.by).get(&self.keys.hash_one(place)) == Some(&self.keys.hash_one(what))
    }
    fn done(&self, whole: &Whole) {
        self.mark((whole.up, &whole.to), whole);
    }
}
/// A file with everything that tells it apart from others.
#[derive(Hash)]
struct Whole {
    batch: u64,
    up: bool,
    from: String,
    to: String,
    size: u64,
    time: Option<u32>,
}
/// One copy the person asked for, with everything in it.
struct Copying {
    shared: Arc<Shared>,
    id: u32,
    sftp: Arc<Sftp>,
    /// It was cut off before. What it completed stays as it is.
    again: bool,
    /// Its number. It keeps that when it goes on.
    batch: u64,
    count: Mutex<Count>,
    /// Megabytes of large files that may be under way.
    bulk: Arc<Semaphore>,
    /// Files whose name was taken when they were complete.
    late: Mutex<Vec<(usize, Late)>>,
}
/// How far it is with each item, and with all of them.
struct Count {
    items: Vec<Sum>,
    all: Sum,
    told: Instant,
    /// Why nothing else can work either.
    broken: Option<String>,
}
#[derive(Clone, Default)]
struct Sum {
    done: u64,
    /// Without what was there from an earlier try.
    moved: u64,
    total: u64,
    files: u64,
    skipped: Vec<String>,
    /// How many that are. Only the first ones are kept.
    left: u64,
    /// Files that are being written over the old ones.
    in_place: u64,
    /// What ended it before everything was looked at.
    error: Option<String>,
    /// The walk through it and its files under way.
    open: usize,
}
#[derive(PartialEq)]
enum Choice {
    Replace,
    Keep,
    Skip,
}
/// What became of a file that is complete.
enum Named {
    Done,
    /// Only writing over the old one is possible.
    InPlace,
    /// Something has this name by now, and nobody said to replace it.
    Taken,
    Folder,
}
enum Late {
    Down(Down),
    Up(Up),
}
/// "name (2).txt" and so on, until one is free.
fn copies(name: &str) -> impl Iterator<Item = String> + Send + use<> {
    let (stem, ending) = match name.rfind('.') {
        Some(at) if at > 0 => name.split_at(at),
        _ => (name, ""),
    };
    let (stem, ending) = (stem.to_owned(), ending.to_owned());
    (2..1000).map(move |n| format!("{stem} ({n}){ending}"))
}
impl Copying {
    fn change(&self, item: usize, how: impl Fn(&mut Sum)) {
        let mut count = lock(&self.count);
        how(&mut count.all);
        how(&mut count.items[item]);
    }
    fn news(&self, count: &Count, item: usize, name: &str) -> Value {
        let of = &count.items[item];
        json!({"event":"progress","id":self.id,"item":item,"name":name,"done":of.done,"moved":of.moved,
            "total":of.total.max(of.done),"files":of.files,"inPlace":of.in_place})
    }
    /// The window has to know. Half of such a file would be all that is left.
    fn in_place(&self, item: usize, name: &str, begins: bool) {
        self.change(item, |s| s.in_place = if begins { s.in_place + 1 } else { s.in_place - 1 });
        self.tell(item, name, 0, true);
    }
    fn tell(&self, item: usize, name: &str, bytes: u64, now: bool) {
        self.change(item, |s| {
            s.done += bytes;
            s.moved += bytes;
        });
        let mut count = lock(&self.count);
        if !now && count.told.elapsed() < Duration::from_millis(100) {
            return;
        }
        count.told = Instant::now();
        let news = self.news(&count, item, name);
        drop(count);
        self.shared.emit(news);
    }
    /// So much of it is there already.
    fn pass(&self, item: usize, name: &str, bytes: u64) -> Result<()> {
        self.change(item, |s| s.done += bytes);
        self.tell(item, name, 0, bytes >= WORTH);
        Ok(())
    }
    /// One file fails and the rest goes on, unless the connection is gone.
    async fn fail(&self, item: usize, why: String) -> Result<()> {
        if !self.sftp.answers().await {
            lock(&self.count).broken.get_or_insert(why);
            return self.whole();
        }
        self.skip(item, why)
    }
    fn skip(&self, item: usize, what: String) -> Result<()> {
        self.change(item, |s| {
            s.left += 1;
            if s.skipped.len() < 200 {
                s.skipped.push(what.clone());
            }
        });
        Ok(())
    }
    fn file(&self, up: bool, from: &str, to: &str, size: u64, time: Option<u32>) -> Whole {
        Whole { batch: self.batch, up, from: from.to_owned(), to: to.to_owned(), size, time }
    }
    /// Whether this copy completed that file before it was cut off.
    async fn brought(&self, whole: Whole) -> bool {
        let known = &self.shared.brought;
        if !self.again || known.has((whole.up, &whole.to), &whole) {
            return self.again;
        }
        let key = known.keys.hash_one(&whole);
        let Some(part) = lock(&known.asked).get(&key).cloned() else { return false };
        let there = match self.sftp.own(&part).await {
            // Another copy can have taken it away, or brought a file of the
            // same size and time since. So what has the name now is compared.
            Err(Error::Status(s)) if s.status_code == StatusCode::NoSuchFile => self.alike(&whole).await,
            other => other.map(|_| false),
        };
        if there.as_ref().err().is_none_or(answered) {
            lock(&known.asked).remove(&key);
        }
        let done = there.unwrap_or(false);
        if done {
            known.done(&whole);
        }
        done
    }
    /// Nothing goes on once the connection is gone.
    fn whole(&self) -> Result<()> {
        lock(&self.count).broken.clone().map_or(Ok(()), Err)
    }
    fn hold(&self, item: usize) {
        self.change(item, |s| s.open += 1);
    }
    /// The last one to leave an item tells what became of it. If there is only
    /// one, the answer to the order does.
    fn leave(&self, item: usize) {
        self.change(item, |s| s.open -= 1);
        let count = lock(&self.count);
        let of = &count.items[item];
        if of.open > 0 || count.items.len() == 1 {
            return;
        }
        let mut news = self.news(&count, item, "");
        news["end"] = json!({"files":of.files,"bytes":of.done,"moved":of.moved,"skipped":of.skipped,"left":of.left,"error":of.error});
        drop(count);
        self.shared.emit(news);
    }
    /// What ended this item. The others go on, unless the connection is gone.
    fn end(&self, item: usize, result: Result<()>) -> Result<()> {
        self.whole()?;
        if let Err(why) = result {
            lock(&self.count).items[item].error.get_or_insert(why);
        }
        self.leave(item);
        Ok(())
    }
    /// What became of a file that was under way.
    async fn arrived(&self, item: usize, name: &str, result: Result<Named>, late: impl FnOnce() -> Late) {
        if !matches!(result, Ok(Named::Done)) {
            self.change(item, |s| s.files -= 1);
        }
        match result {
            Ok(Named::Done | Named::InPlace) => {}
            // It goes on later, so it does not leave.
            Ok(Named::Taken) => return lock(&self.late).push((item, late())),
            Ok(Named::Folder) => drop(self.skip(item, format!("{name}: a folder with this name is there"))),
            // Without a connection nobody can say what became of the item. It
            // is not told as ended, so it goes on with the next one.
            Err(why) => {
                if self.fail(item, why).await.is_err() {
                    return;
                }
            }
        }
        self.leave(item);
    }
    /// Whether what was to go there is what has its name: all of a small file,
    /// and the beginning, the middle and the end of a large one.
    async fn alike(&self, whole: &Whole) -> Answer<bool> {
        let Ok(mut here) = fs::File::open(&whole.from).await else { return Ok(false) };
        let mut there = Held::file(&self.sftp, &whole.to, OpenFlags::READ, FileAttributes::empty(), None, None).await?;
        let step = if whole.size <= 16 * PROOF { PROOF } else { whole.size / 2 };
        let mut end = PROOF.min(whole.size);
        let same = loop {
            if !self.matches(&there.handle, &mut here, end).await? {
                break false;
            }
            if end == whole.size {
                break true;
            }
            end = (end + step).min(whole.size);
        };
        there.shut();
        Ok(same)
    }
    /// Whether the end of what is here is the same there.
    async fn matches(&self, there: &SftpHandle, here: &mut fs::File, end: u64) -> Answer<bool> {
        let from = end.saturating_sub(PROOF);
        let mut ours = vec![0u8; (end - from) as usize];
        if here.seek(io::SeekFrom::Start(from)).await.is_err() || here.read_exact(&mut ours).await.is_err() {
            return Ok(false);
        }
        let mut theirs = Vec::new();
        while theirs.len() < ours.len() {
            let left = (ours.len() - theirs.len()).min(self.sftp.read) as u32;
            match self.sftp.raw.read(there.clone(), from + theirs.len() as u64, left).await {
                Ok(data) if !data.data.is_empty() => theirs.extend(data.data),
                Ok(_) | Err(Error::Status(_)) => return Ok(false),
                // Nobody knows. What is there may still be of use later.
                Err(e) => return Err(e),
            }
        }
        Ok(ours == theirs)
    }
}

/// An entry there, as the walk needs it once its turn comes.
struct Seen {
    from: String,
    info: Answer<FileAttributes>,
    /// What is in it, if it is a folder to go into.
    inside: Option<Answer<Vec<(String, FileAttributes)>>>,
}
async fn look(sftp: Arc<Sftp>, from: String, known: Option<FileAttributes>, depth: usize) -> Seen {
    // Some servers list nothing but names, and some tell of a link what it
    // leads to. The top was chosen as it is.
    let bare = known.as_ref().is_some_and(|k| k.permissions.is_none());
    let folder = known.as_ref().is_some_and(|k| k.is_dir());
    if folder && depth <= 64 {
        let mut seat = sftp.seat().await;
        // Both at once. If it is a link, the list is of no use.
        let (own, inside) = both(sftp.own(&from), sftp.open(&mut seat, || list(&sftp, &from))).await;
        let inside = match own {
            Ok(own) if own.is_symlink() => None,
            Ok(_) => Some(inside),
            Err(e) => Some(Err(e)),
        };
        return Seen { from, info: known.ok_or(Error::Timeout), inside };
    }
    let link = match &known {
        Some(_) if bare => sftp.raw.lstat(from.as_str()).await.is_ok_and(|l| l.attrs.is_symlink()),
        Some(known) => known.is_symlink(),
        None => false,
    };
    // Of a link, a list only tells that it is one.
    let info = match known {
        Some(known) if !bare && !link => Ok(known),
        _ => sftp.raw.stat(from.as_str()).await.map(|i| i.attrs),
    };
    let mut inside = None;
    // A link could lead back up, and then there would be no end to it.
    if info.as_ref().is_ok_and(|i| i.is_dir()) && !link && depth <= 64 {
        let mut seat = sftp.seat().await;
        inside = Some(sftp.open(&mut seat, || list(&sftp, &from)).await);
    }
    Seen { from, info, inside }
}
/// A folder here that files go to, with the unfinished copies in it.
struct Here {
    path: PathBuf,
    parts: Vec<String>,
}
impl Here {
    fn at(path: PathBuf) -> Self {
        let names = std::fs::read_dir(&path).into_iter().flatten().flatten().filter_map(|e| e.file_name().into_string().ok());
        let parts = names.filter(|n| unfinished(n)).collect();
        Self { path, parts }
    }
    fn make(path: PathBuf) -> io::Result<Self> {
        // A new one has nothing in it.
        if std::fs::create_dir(&path).is_ok() {
            return Ok(Self { path, parts: Vec::new() });
        }
        std::fs::create_dir_all(&path)?;
        Ok(Self::at(path))
    }
}
/// A file on its way from there.
struct Down {
    from: String,
    name: String,
    /// What it is called here.
    local: String,
    here: Arc<Here>,
    /// Whether it may take the place of another one.
    over: bool,
}
/// Something here that goes there.
struct Mine {
    from: PathBuf,
    name: String,
    info: io::Result<std::fs::Metadata>,
    link: bool,
}
impl Mine {
    fn at(from: PathBuf) -> Option<Self> {
        let name = from.file_name()?.to_string_lossy().into_owned();
        let (info, link) = (std::fs::metadata(&from), from.is_symlink());
        Some(Self { from, name, info, link })
    }
    /// The name of its unfinished copy, and how much is in that at the end.
    fn part(&self) -> (String, u64) {
        self.info.as_ref().map_or_else(|_| Default::default(), |info| ends(&self.name, &self.from, info))
    }
}
fn ends(name: &str, from: &Path, info: &std::fs::Metadata) -> (String, u64) {
    (part(name, &from.to_string_lossy(), info.len(), seconds(info.modified()).unwrap_or(0)).0, info.len())
}
/// A folder there that files go to.
struct There {
    path: String,
    /// What is in it, unless that has to be asked for.
    names: Option<HashMap<String, FileAttributes>>,
    /// Unfinished copies in it.
    parts: Vec<String>,
}
impl There {
    async fn read(sftp: &Arc<Sftp>, path: String) -> Self {
        let mut seat = sftp.seat().await;
        // Files can go to a folder that nobody may look into.
        let names = sftp.open(&mut seat, || list(sftp, &path)).await.ok();
        let parts = names.iter().flatten().map(|(n, _)| n.clone()).filter(|n| unfinished(n)).collect();
        Self { path, names: names.map(|n| n.into_iter().collect()), parts }
    }
}
/// What is at a place, and the old file of a copy that was cut off beside it.
type State = (Option<FileAttributes>, Option<String>);
/// What is there, or the link itself if it leads nowhere. A break can have left
/// an old file under the name it has while it is replaced. If its own name is
/// missing, it gets that back first. So it is asked about as any other, and
/// nobody may read more than before. But only if this copy moved it aside, or
/// if all of the new one waits there too. Any other can be from long ago.
async fn there(copy: &Copying, path: &str, old: &str, (part, size): (String, u64)) -> Result<State> {
    let sftp = &copy.sftp;
    let aside = beside(path, old);
    let kept = async { !sftp.renames && sftp.raw.lstat(aside.as_str()).await.is_ok() };
    let ((to, own), kept) = both(both(sftp.raw.stat(path), sftp.own(path)), kept).await;
    let (path, aside, kept) = match (&to, &own) {
        (Ok(_), _) => return Ok((to.ok().map(|a| a.attrs), kept.then_some(aside))),
        // Where the link leads, there could be one as well.
        (_, Ok(_)) if !sftp.renames => {
            let real = sftp.raw.realpath(path).await.ok().and_then(|n| n.files.first().map(|f| f.filename.to_string_lossy().into_owned()));
            let real = real.unwrap_or_else(|| path.to_owned());
            let aside = beside(&real, old);
            let kept = sftp.raw.lstat(aside.as_str()).await.is_ok();
            (real, aside, kept)
        }
        _ => (path.to_owned(), aside, kept),
    };
    if !kept {
        return Ok((own.ok(), None));
    }
    let ours = copy.again && copy.shared.brought.has(leaf(&aside), copy.batch);
    if !ours && !sftp.own(&beside(&path, &part)).await.is_ok_and(|new| new.size.is_none_or(|have| have >= size)) {
        return Ok((own.ok(), Some(aside)));
    }
    let back = sftp.raw.rename(aside.as_str(), path.as_str()).await;
    back.map_err(|e| format!("{}: The old one is still there as {}. {}", leaf(&path), leaf(&aside), explain(e)))?;
    Ok((sftp.raw.stat(path.as_str()).await.ok().map(|a| a.attrs), None))
}
/// The same for the other direction.
struct Found {
    mine: Mine,
    there: Result<State>,
    /// Where its files go, if it is a folder to go into.
    folder: Option<Answer<There>>,
}
async fn find(copy: Arc<Copying>, mine: Mine, to: Arc<There>, depth: usize) -> Found {
    let sftp = copy.sftp.clone();
    let target = join(&to.path, &mine.name);
    let old = old_name(&mine.name, &mine.from.to_string_lossy());
    // Only on some servers is there ever one.
    let kept = !sftp.renames && to.names.as_ref().is_some_and(|names| names.contains_key(&old));
    let state = match to.names.as_ref().map(|names| names.get(&mine.name)) {
        Some(None) if !kept => Ok((None, None)),
        Some(Some(known)) if !kept && known.permissions.is_some() && !known.is_symlink() => Ok((Some(known.clone()), None)),
        // A link that leads nowhere is there as well.
        _ => there(&copy, &target, &old, mine.part()).await,
    };
    let there = state.as_ref().ok().and_then(|(there, _)| there.clone());
    let mut folder = None;
    if mine.info.as_ref().is_ok_and(|i| i.is_dir()) && !(depth > 0 && mine.link) && depth <= 64 {
        folder = match &there {
            Some(there) if !there.is_dir() => None,
            Some(_) => Some(Ok(There::read(&sftp, target).await)),
            None => match sftp.raw.mkdir(target.as_str(), FileAttributes::empty()).await {
                Ok(_) => Some(Ok(There { path: target, names: Some(HashMap::new()), parts: Vec::new() })),
                // Another one of the same name can have been first.
                Err(e) => match sftp.raw.stat(target.as_str()).await {
                    Ok(there) if there.attrs.is_dir() => Some(Ok(There::read(&sftp, target).await)),
                    _ => Some(Err(e)),
                },
            },
        };
    }
    Found { mine, there: state, folder }
}
/// A file on its way there.
struct Up {
    from: PathBuf,
    name: String,
    /// What it is called there.
    chosen: String,
    to: Arc<There>,
    /// The one it takes the place of.
    keep: Option<FileAttributes>,
    over: bool,
    /// Bytes that were taken there.
    moved: AtomicU64,
}

/// Goes through what is to be copied. Files are handed out in their order, and
/// questions come one at a time.
struct Walk<'a> {
    copy: Arc<Copying>,
    /// The files under way.
    work: &'a mut JoinSet<()>,
    /// The answer for every further file that is already there, and the one
    /// for those whose name was taken while this copy ran.
    rule: Option<String>,
    own_rule: Option<String>,
    /// Names that files of this copy have or will have.
    given: HashSet<String>,
    /// All others are there. What was known of the folders is old by now.
    last: bool,
    /// Something there is still being cleared away.
    forgot: bool,
    /// Old files of other copies that were cut off. They stay as they are.
    olds: Vec<String>,
}
impl Walk<'_> {
    /// There is one with this name. What the person wants to happen.
    async fn conflict(&mut self, item: usize, from: &str, name: &str, path: &str, new: (Option<u64>, Option<u32>), old: (Option<u64>, Option<u32>)) -> Result<Choice> {
        // This copy may have brought that one itself. An answer for all others
        // is none for that.
        let known = if self.last { &mut self.own_rule } else { &mut self.rule };
        let rule = match known {
            Some(rule) => rule.clone(),
            None => {
                let answer = self.copy.shared.ask(json!({"type":"exists","name":name,"path":path,"files":self.copy.id,"item":item,"from":from,"own":self.last,
                    "new":{"size":new.0,"time":new.1},"old":{"size":old.0,"time":old.1}})).await;
                let answer = answer.ok_or("Stopped.")?;
                let rule = text(&answer["choice"]);
                if answer["all"] == true {
                    *known = Some(rule.clone());
                }
                rule
            }
        };
        Ok(match rule.as_str() {
            "replace" => Choice::Replace,
            "keep" => Choice::Keep,
            _ => {
                self.copy.skip(item, format!("{name}: already there"))?;
                Choice::Skip
            }
        })
    }
    /// Another file of this copy has that name, but is not there yet. This one
    /// waits until all others are.
    fn later(&self, item: usize, late: Late) -> Result<()> {
        self.copy.hold(item);
        lock(&self.copy.late).push((item, late));
        Ok(())
    }
    /// From here on it goes by itself. This waits until there is a place.
    async fn hand_out(&mut self, item: usize, target: &str, size: u64, late: Late) {
        while self.work.try_join_next().is_some() {}
        self.given.insert(key(target));
        let copy = self.copy.clone();
        // A large one fills the line by itself. Small ones still get past it.
        let bulk = copy.bulk.clone().acquire_many_owned((size >> 20).min(BULK) as u32).await;
        let mut seat = copy.sftp.seat().await;
        copy.change(item, |s| {
            s.open += 1;
            s.files += 1;
        });
        self.work.spawn(async move {
            let _bulk = bulk;
            match late {
                Late::Down(down) => {
                    let result = copy.download(item, &down, &mut seat).await;
                    drop(seat);
                    copy.arrived(item, &down.name.clone(), result, || Late::Down(Down { over: true, ..down })).await;
                }
                Late::Up(up) => {
                    let up = Arc::new(up);
                    let mut result = copy.upload(item, &up, &mut seat, false).await;
                    if matches!(result, Ok(Named::InPlace)) {
                        // From here on nobody stops it. Half of it would be all
                        // that is left of either.
                        let (copy, up, last) = (copy.clone(), up.clone(), copy.sftp.last(copy.id));
                        copy.in_place(item, &up.name, true);
                        let work = tokio::spawn(async move {
                            // A disk here can hang, and someone may wait for the end.
                            let idle = async {
                                let (mut before, mut since) = (0, Instant::now());
                                while since.elapsed() < IDLE {
                                    tokio::time::sleep(IDLE / 20).await;
                                    let moved = up.moved.load(Relaxed);
                                    if moved != before {
                                        (before, since) = (moved, Instant::now());
                                    }
                                }
                            };
                            let result = tokio::select! {
                                result = copy.upload(item, &up, &mut seat, true) => result,
                                () = idle => Err(format!("{}: Nothing moved for a minute, so this was given up. The file there may be incomplete.", up.name)),
                            };
                            if let Err(why) = &result {
                                lock(&copy.sftp.failed).push((copy.id, item, why.clone()));
                            }
                            copy.in_place(item, &up.name, false);
                            drop(last);
                            result
                        });
                        result = work.await.unwrap_or_else(|_| Err("It could not be done.".into()));
                    } else {
                        drop(seat);
                    }
                    let Some(up) = Arc::into_inner(up) else { return };
                    copy.arrived(item, &up.name.clone(), result, || Late::Up(Up { over: true, ..up })).await;
                }
            }
        });
    }
    /// Files whose name was taken. All others are there by now, so what the
    /// disk says about them counts.
    async fn rest(&mut self) -> Result<()> {
        loop {
            while self.work.join_next().await.is_some() {}
            self.copy.whole()?;
            let late = std::mem::take(&mut *lock(&self.copy.late));
            if late.is_empty() {
                return Ok(());
            }
            let sftp = self.copy.sftp.clone();
            sftp.tidied().await;
            self.given.clear();
            self.last = true;
            for (item, late) in late {
                let result = match late {
                    Late::Down(down) => match sftp.raw.stat(down.from.as_str()).await {
                        Ok(info) => {
                            let local = safe(&down.name).unwrap_or(down.local);
                            self.receive(item, Down { local, ..down }, &info.attrs).await
                        }
                        Err(e) => Err(about(&down.name)(e)),
                    },
                    Late::Up(up) => match fs::metadata(&up.from).await {
                        Ok(info) => {
                            let old = old_name(&up.name, &up.from.to_string_lossy());
                            let there = there(&self.copy, &join(&up.to.path, &up.name), &old, ends(&up.name, &up.from, &info)).await;
                            self.send(item, up, &info, there).await
                        }
                        Err(e) => Err(own(&up.name)(e)),
                    },
                };
                self.copy.end(item, result)?;
            }
        }
    }

    async fn fetch_all(&mut self, item: usize, list: Vec<(String, FileAttributes)>, here: &Arc<Here>, depth: usize) -> Result<()> {
        let sftp = self.copy.sftp.clone();
        // What another copy left unfinished is no file of that folder.
        let list = list.into_iter().filter(|(from, _)| !unfinished(leaf(from))).collect();
        let mut seen = std::pin::pin!(ahead(list, move |(from, known)| look(sftp.clone(), from, Some(known), depth)));
        while let Some(seen) = seen.next().await {
            Box::pin(self.fetch(item, seen, here, depth)).await?;
        }
        Ok(())
    }
    async fn fetch(&mut self, item: usize, seen: Seen, here: &Arc<Here>, depth: usize) -> Result<()> {
        let copy = self.copy.clone();
        copy.whole()?;
        let Seen { from, info, inside } = seen;
        let name = leaf(&from).to_owned();
        let info = match info {
            Ok(info) => info,
            Err(e) => return copy.fail(item, about(&name)(e)).await,
        };
        let Some(local) = safe(&name) else {
            return copy.skip(item, format!("{name:?}: this name is not allowed"));
        };
        if info.is_dir() {
            let inside = match inside {
                Some(Ok(inside)) => inside,
                Some(Err(e)) => return copy.fail(item, about(&name)(e)).await,
                None => return copy.skip(item, format!("{name}: a link to a folder")),
            };
            let folder = here.path.join(&local);
            let folder = Arc::new(aside(move || Here::make(folder)).await.map_err(own(&name))?);
            let size = inside.iter().filter(|(_, i)| i.is_regular()).filter_map(|(_, i)| i.size).fold(0, u64::saturating_add);
            copy.change(item, |s| s.total = s.total.saturating_add(size));
            let inside = inside.into_iter().map(|(name, info)| (join(&from, &name), info)).collect();
            return self.fetch_all(item, inside, &folder, depth + 1).await;
        }
        if info.permissions.is_some() && !info.is_regular() {
            return copy.skip(item, format!("{name}: not an ordinary file"));
        }
        if depth == 0 {
            copy.change(item, |s| s.total = info.size.unwrap_or(0));
        }
        self.receive(item, Down { from, name, local, here: here.clone(), over: false }, &info).await
    }
    /// One file from there. With `over`, its name was free and still refused.
    async fn receive(&mut self, item: usize, mut down: Down, info: &FileAttributes) -> Result<()> {
        let copy = self.copy.clone();
        let (size, here) = (info.size.unwrap_or(0), down.here.clone());
        let at = |local: &str| here.path.join(local);
        let state = |path: PathBuf| async move { fs::symlink_metadata(path).await.ok().map(|m| (Some(m.len()), seconds(m.modified()))) };
        let mut target = at(&down.local).to_string_lossy().into_owned();
        if self.given.contains(&key(&target)) {
            return self.later(item, Late::Down(down));
        }
        if let Some(there) = state(at(&down.local)).await {
            if !self.last && same(size, info.mtime, there) && copy.brought(copy.file(false, &down.from, &target, size, info.mtime)).await {
                self.given.insert(key(&target));
                return copy.pass(item, &down.name, size);
            }
            let choice = self.conflict(item, &down.from, &down.local, &target, (info.size, info.mtime), there).await?;
            if copy.again && choice != Choice::Replace {
                // Nobody comes back for what an earlier try left of it.
                let left = at(&part(&down.local, &down.from, size, info.mtime.unwrap_or(0)).0);
                if !is_written(&left.to_string_lossy()) {
                    let _ = fs::remove_file(left).await;
                }
            }
            match choice {
                Choice::Replace => down.over = true,
                Choice::Skip => return Ok(()),
                Choice::Keep => {
                    let mut free = None;
                    for next in copies(&down.local) {
                        target = at(&next).to_string_lossy().into_owned();
                        if self.given.contains(&key(&target)) {
                            continue;
                        }
                        match state(at(&next)).await {
                            None => {
                                free = Some(next);
                                break;
                            }
                            Some(there) => {
                                if same(size, info.mtime, there) && copy.brought(copy.file(false, &down.from, &target, size, info.mtime)).await {
                                    return copy.pass(item, &down.name, size);
                                }
                            }
                        }
                    }
                    down.local = free.ok_or_else(|| format!("{}: Too many copies are already there.", down.name))?;
                    down.over = false;
                }
            }
        }
        self.hand_out(item, &target, size, Late::Down(down)).await;
        Ok(())
    }

    async fn store_all(&mut self, item: usize, list: Vec<Mine>, to: Arc<There>, depth: usize) -> Result<()> {
        let (copy, place) = (self.copy.clone(), to.clone());
        let list = list.into_iter().filter(|mine| !unfinished(&mine.name)).collect();
        let mut found = std::pin::pin!(ahead(list, move |mine| find(copy.clone(), mine, place.clone(), depth)));
        while let Some(found) = found.next().await {
            Box::pin(self.store(item, found, &to, depth)).await?;
        }
        Ok(())
    }
    async fn store(&mut self, item: usize, found: Found, to: &Arc<There>, depth: usize) -> Result<()> {
        let copy = self.copy.clone();
        copy.whole()?;
        let Found { mine: Mine { from, name, info, .. }, there, folder } = found;
        let info = match info {
            Ok(info) => info,
            Err(e) => return copy.skip(item, own(&name)(e)),
        };
        if info.is_dir() {
            let folder = match (folder, there.ok().and_then(|(there, _)| there)) {
                (Some(Ok(folder)), _) => Arc::new(folder),
                (Some(Err(e)), _) => return copy.fail(item, about(&name)(e)).await,
                (None, Some(there)) if !there.is_dir() => return copy.skip(item, format!("{name}: a file with this name is there")),
                (None, _) => return copy.skip(item, format!("{name}: a link to a folder")),
            };
            let inside = aside(move || std::fs::read_dir(from)?.map(|e| Ok(Mine::at(e?.path()))).collect::<io::Result<Vec<_>>>()).await;
            return match inside {
                Ok(inside) => self.store_all(item, inside.into_iter().flatten().collect(), folder, depth + 1).await,
                Err(e) => copy.fail(item, own(&name)(e)).await,
            };
        }
        if !info.is_file() {
            return copy.skip(item, format!("{name}: not an ordinary file"));
        }
        self.send(item, Up { from, chosen: name.clone(), name, to: to.clone(), keep: None, over: false, moved: AtomicU64::new(0) }, &info, there).await
    }
    /// One file from here. With `over`, its name was free and still refused.
    async fn send(&mut self, item: usize, mut up: Up, info: &std::fs::Metadata, state: Result<State>) -> Result<()> {
        let copy = self.copy.clone();
        let (there, mut stale) = match state {
            Ok(state) => state,
            Err(why) => return copy.fail(item, why).await,
        };
        if there.is_none() {
            self.olds.extend(stale.take());
        }
        let (size, time, to) = (info.len(), seconds(info.modified()), up.to.clone());
        up.chosen = up.name.clone();
        let mut target = join(&to.path, &up.name);
        if self.given.contains(&key(&target)) {
            return self.later(item, Late::Up(up));
        }
        if let Some(there) = there {
            if there.is_dir() {
                return copy.skip(item, format!("{}: a folder with this name is there", up.name));
            }
            let state = (there.size, there.mtime);
            let from = up.from.to_string_lossy().into_owned();
            if !self.last && same(size, time, state) && copy.brought(copy.file(true, &from, &target, size, time)).await {
                self.given.insert(key(&target));
                // It was cut off after this one had its name. The old one is
                // what nobody needs anymore.
                if let Some(stale) = stale {
                    let _ = copy.sftp.raw.remove(stale).await;
                }
                return copy.pass(item, &up.name, size);
            }
            let choice = self.conflict(item, &from, &up.name, &target, (Some(size), time), state).await?;
            if choice != Choice::Replace {
                self.olds.extend(stale);
            }
            if copy.again && choice != Choice::Replace {
                // Nobody comes back for what an earlier try left of it.
                let left = beside(&target, &part(&up.name, &from, size, time.unwrap_or(0)).0);
                if !is_written(&format!("{} {left}", copy.sftp.place)) {
                    copy.sftp.forget(left);
                    self.forgot = true;
                }
            }
            match choice {
                // A link that leads nowhere has nothing worth keeping.
                Choice::Replace => (up.keep, up.over) = (Some(there).filter(|t| !t.is_symlink()), true),
                Choice::Skip => return Ok(()),
                Choice::Keep => {
                    let mut free = None;
                    for next in copies(&up.name) {
                        target = join(&to.path, &next);
                        if self.given.contains(&key(&target)) {
                            continue;
                        }
                        let there = match &to.names {
                            Some(names) if !self.last => names.get(&next).cloned(),
                            _ => copy.sftp.own(&target).await.ok(),
                        };
                        match there {
                            None => {
                                free = Some(next);
                                break;
                            }
                            Some(there) => {
                                if same(size, time, (there.size, there.mtime)) && copy.brought(copy.file(true, &from, &target, size, time)).await {
                                    return copy.pass(item, &up.name, size);
                                }
                            }
                        }
                    }
                    up.chosen = free.ok_or_else(|| format!("{}: Too many copies are already there.", up.name))?;
                    up.over = false;
                }
            }
        }
        self.hand_out(item, &target, size, Late::Up(up)).await;
        Ok(())
    }
}
/// The transfers themselves.
impl Copying {
    async fn download(&self, item: usize, down: &Down, seat: &mut Seat) -> Result<Named> {
        let (sftp, name, from) = (&self.sftp, down.name.as_str(), down.from.as_str());
        // What a list said can be old by now. Asking once more takes no time,
        // as it goes along with the rest.
        let opened = sftp.open(seat, || Held::file(sftp, from, OpenFlags::READ, FileAttributes::empty(), None, None));
        let (opened, info) = both(opened, sftp.raw.stat(from)).await;
        let mut held = opened.map_err(about(name))?;
        let info = info.map_err(about(name))?.attrs;
        let size = info.size.unwrap_or(0);
        let (part_name, family) = part(&down.local, from, size, info.mtime.unwrap_or(0));
        let (path, timed) = (down.here.path.join(&part_name), info.mtime.is_some());
        let turn = Turn::wait(path.to_string_lossy().into_owned(), sftp, seat).await;
        let (file, have, mut part) = aside(move || {
            let mut options = std::fs::OpenOptions::new();
            options.read(true).write(true).create(true).truncate(false);
            // Nobody else reads it before it has its own permissions, and it is
            // not where a link leads.
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
            }
            let file = options.open(&path)?;
            let have = file.metadata()?.len();
            // What is there already stays until it turns out to be of no use.
            Ok((file, have, Part { path, keep: have >= WORTH && have <= size && timed, _turn: turn }))
        })
        .await
        .map_err(own(name))?;
        let mut file = fs::File::from_std(file);
        let equal = part.keep && self.matches(&held.handle, &mut file, have).await.map_err(about(name))?;
        let begin = if equal { have } else { 0 };
        if have > 0 {
            file.set_len(begin).await.map_err(own(name))?;
            file.seek(io::SeekFrom::Start(begin)).await.map_err(own(name))?;
        }
        part.keep = begin > 0;
        if begin > 0 {
            self.pass(item, name, begin)?;
        }
        let mut ahead = FuturesOrdered::new();
        let read = |at: u64, len: u32, ride: Ride| {
            let handle = held.handle.clone();
            async move {
                let begun = Instant::now();
                let answer = sftp.raw.read(handle, at, len).await;
                (at, len, answer, begun.elapsed(), ride)
            }
        };
        let (mut next, mut ended, mut got_so_far, mut full) = (begin, false, begin, false);
        let result = loop {
            // The last piece is one byte longer than what there should be. If
            // that byte does not come, this was all. Files such as those in
            // /proc say they are empty. Read on until the server says so.
            let left = if size == 0 || next > size { sftp.read as u64 } else { (size - next).saturating_add(1) };
            tokio::select! {
                biased;
                ride = sftp.flow.enter(left.min(sftp.read as u64) as usize), if !ended && (next <= size || ahead.is_empty()) => {
                    let len = ride.size();
                    ahead.push_back(read(next, len as u32, ride));
                    next = next.saturating_add(len as u64);
                }
                Some((at, len, answer, took, ride)) = ahead.next(), if !ahead.is_empty() => match answer {
                    Ok(_) if ended => {}
                    Ok(data) => {
                        let (data, got) = (&data.data, data.data.len());
                        if got > len as usize || got == 0 {
                            break Err(format!("{name}: The server sent something else than it was asked for."));
                        }
                        if let Err(e) = file.write_all(data).await {
                            full |= is_full(&e);
                            break Err(own(name)(e));
                        }
                        self.tell(item, name, got as u64, false);
                        got_so_far += got as u64;
                        part.keep = got_so_far >= WORTH && timed;
                        let (at, rest) = (at + got as u64, len - got as u32);
                        if rest == 0 || at == size {
                            ended = rest > 0;
                            sftp.flow.arrived(ride, took);
                        } else {
                            ahead.push_front(read(at, rest, ride));
                        }
                    }
                    Err(Error::Status(s)) if s.status_code == StatusCode::Eof => ended = true,
                    Err(e) => break Err(about(name)(e)),
                },
                else => break Ok(()),
            }
        };
        drop(ahead);
        // All of it is here, so nothing the server says now could change that.
        held.shut();
        // The last piece may still be on its way to the disk.
        let result = match result {
            Ok(()) => file.flush().await.map_err(|e| {
                full |= is_full(&e);
                own(name)(e)
            }),
            failed => failed,
        };
        // A full disk needs the room for others.
        part.keep &= !full;
        result?;
        if got_so_far < size {
            part.keep = false; // Nothing goes on from here.
            return Err(shorter(name, got_so_far, size));
        }
        let file = file.into_std().await;
        let (here, target, over) = (down.here.clone(), down.here.path.join(&down.local), down.over);
        let (shared, whole) = (self.shared.clone(), self.file(false, &down.from, &target.to_string_lossy(), size, info.mtime));
        let done = aside(move || {
            let mut part = part; // It goes with this, whatever happens to the copy.
            let named = settle(file, &part.path, &target, &info, over)?;
            match named {
                Named::Done => {
                    shared.brought.done(&whole);
                    part.keep = true; // It has its real name now.
                    // Those of an older state of the same file are of no use.
                    for old in here.parts.iter().filter(|n| n.starts_with(&family) && **n != part_name) {
                        let _ = std::fs::remove_file(here.path.join(old));
                    }
                }
                // Whatever the person says to that, nobody comes back for it.
                Named::Folder | Named::Taken | Named::InPlace => part.keep = false,
            }
            Ok(named)
        });
        done.await.map_err(own(name))
    }

    async fn upload(&self, item: usize, up: &Up, seat: &mut Seat, in_place: bool) -> Result<Named> {
        let (sftp, name, from) = (&self.sftp, up.name.as_str(), up.from.clone());
        let opened = aside(move || {
            let file = std::fs::File::open(from)?;
            let info = file.metadata()?;
            Ok((file, info))
        });
        let (file, info) = opened.await.map_err(own(name))?;
        let mut file = fs::File::from_std(file);
        let (size, time) = (info.len(), seconds(info.modified()));
        let mut target = join(&up.to.path, &up.chosen);
        // Write to the file a link leads to, not over the link.
        if up.keep.is_some()
            && let Ok(real) = sftp.raw.realpath(target.as_str()).await
            && let Some(real) = real.files.first()
        {
            target = real.filename.to_string_lossy().into_owned();
        }
        // Beside the target, which can be where a link leads.
        let (part_name, family) = part(&up.chosen, &up.from.to_string_lossy(), size, time.unwrap_or(0));
        let beside = join(target.rsplit_once('/').map_or("", |(place, _)| place), &part_name);
        let part = beside.as_str();
        // Nobody else reads it before it has its own permissions.
        let private = FileAttributes { permissions: Some(0o600), ..FileAttributes::empty() };
        let turn = Turn::wait(format!("{} {}", sftp.place, if in_place { &target } else { part }), sftp, seat).await;
        let fresh = || Held::file(sftp, part, OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::EXCLUDE, private.clone(), Some(part), Some(turn.clone()));
        let first = if in_place {
            Some(Held::file(sftp, &target, OpenFlags::WRITE | OpenFlags::TRUNCATE, FileAttributes::empty(), None, Some(turn.clone())).await)
        } else if up.to.parts.contains(&part_name) { None } else { Some(fresh().await) };
        let mut begin = 0;
        let mut opened = match first {
            Some(answer) if in_place || !refused(&answer) => answer,
            // An earlier try left it there, or the server has another reason.
            _ => {
                begin = self.left(part, &mut file, &info).await.map_err(about(name))?;
                file.seek(io::SeekFrom::Start(begin)).await.map_err(own(name))?;
                match begin {
                    0 => sftp.open(seat, fresh).await,
                    _ => sftp.open(seat, || Held::file(sftp, part, OpenFlags::WRITE, private.clone(), None, Some(turn.clone()))).await,
                }
            }
        };
        // The new file has to belong to whoever the old one did, or a service
        // could no longer read it. Where that is not allowed, write in place.
        let mut foreign = false;
        if !in_place && let (Ok(new), Some(old)) = (&mut opened, &up.keep) {
            let own = sftp.raw.fstat(new.handle.clone()).await.map(|a| (a.attrs.uid, a.attrs.gid));
            if own.is_ok_and(|own| own != (old.uid, old.gid)) {
                let owner = FileAttributes { uid: old.uid, gid: old.gid, ..FileAttributes::empty() };
                if sftp.raw.fsetstat(new.handle.clone(), owner).await.is_err() {
                    new.part = Some(part.to_owned());
                    opened = Err(Error::Timeout);
                    foreign = true;
                }
            }
        }
        // A file can also be writable in a folder that is not.
        // Nothing else is a reason to give up the old one for it.
        let denied = matches!(&opened, Err(Error::Status(s)) if s.status_code == StatusCode::PermissionDenied);
        if !in_place && up.keep.is_some() && (foreign || denied) {
            return Ok(Named::InPlace);
        }
        let mut held = opened.map_err(about(name))?;
        if begin > 0 {
            self.pass(item, name, begin)?;
        }
        let mut ahead = FuturesOrdered::new();
        let (mut at, mut ended, mut safe) = (begin, false, begin);
        let result = loop {
            // As much as there was at first. A file that grows all the time
            // would never end. Only what says it is empty is read to its end.
            let left = if size == 0 { u64::MAX } else { size - at };
            tokio::select! {
                biased;
                ride = sftp.flow.enter(left.min(sftp.write as u64) as usize), if !ended && left > 0 => {
                    let mut data = vec![0u8; ride.size()];
                    let mut got = 0;
                    let read = loop {
                        match file.read(&mut data[got..]).await {
                            Ok(0) => break Ok(()),
                            Ok(n) => got += n,
                            Err(e) => break Err(e),
                        }
                    };
                    if let Err(e) = read {
                        break Err(own(name)(e));
                    }
                    ended = got < data.len();
                    data.truncate(got);
                    if got > 0 {
                        let handle = held.handle.clone();
                        ahead.push_back(async move {
                            let begun = Instant::now();
                            let answer = sftp.raw.write(handle, at, data).await;
                            (got as u64, answer, begun.elapsed(), ride)
                        });
                        at += got as u64;
                    }
                    ended |= size > 0 && at >= size;
                }
                Some((got, answer, took, ride)) = ahead.next(), if !ahead.is_empty() => {
                    if let Err(e) = answer {
                        // A full disk needs the room for others.
                        if matches!(e, Error::Status(_)) && !in_place {
                            held.part = Some(part.to_owned());
                        }
                        break Err(about(name)(e));
                    }
                    sftp.flow.arrived(ride, took);
                    self.tell(item, name, got, false);
                    up.moved.fetch_add(got, Relaxed);
                    safe += got;
                    if safe >= WORTH + WINDOW as u64 && time.is_some() {
                        held.part = None; // It stays for another try.
                    }
                }
                else => break Ok(()),
            }
        };
        drop(ahead);
        // What is of no use goes with `held`.
        result?;
        if at < size {
            held.part = (!in_place).then(|| part.to_owned());
            return Err(shorter(name, at, size));
        }
        let keep = up.keep.as_ref().and_then(|old| old.permissions.map(|p| p & 0o7777));
        let attrs = FileAttributes {
            mtime: time,
            atime: time,
            // As a copy made there would get them: nobody else may write to it.
            permissions: keep.or(mode(&info).or(Some(0o644)).map(|m| m & !0o022)),
            ..FileAttributes::empty()
        };
        // Not every server keeps times and permissions. It takes both in this
        // order, and what it says to the second counts.
        let times = sftp.raw.fsetstat(held.handle.clone(), attrs);
        // A last look at the place goes along with that. Some servers replace
        // what is there without being asked to.
        let free = async { up.over || in_place || sftp.own(&target).await.is_err() };
        let ((_, closed), free) = both(both(times, held.close()), free).await;
        closed.map_err(about(name))?;
        *seat = None;
        // As the walk knows it, whatever a link there leads to.
        let whole = self.file(true, &up.from.to_string_lossy(), &join(&up.to.path, &up.chosen), size, time);
        if in_place {
            self.shared.brought.done(&whole);
            return Ok(Named::Done);
        }
        if !free {
            held.part = Some(part.to_owned()); // Nobody comes back for it.
            return Ok(Named::Taken);
        }
        let aside = self::beside(&target, &old_name(&up.chosen, &up.from.to_string_lossy()));
        // Nobody stops this halfway, or neither of the two could be there.
        let last = sftp.last(self.id);
        let shared = self.shared.clone();
        let key = shared.brought.keys.hash_one(&whole);
        lock(&shared.brought.asked).insert(key, beside.clone());
        let named = take(shared.clone(), self.batch, sftp.clone(), held, beside.clone(), target.clone(), aside, up.over);
        let named = tokio::spawn(async move {
            let named = named.await;
            if matches!(named, Ok(Named::Done)) {
                shared.brought.done(&whole);
            }
            if named.as_ref().err().is_none_or(answered) {
                lock(&shared.brought.asked).remove(&key);
            }
            drop(last);
            named
        });
        let named = named.await.unwrap_or(Err(Error::Timeout)).map_err(about(name))?;
        if matches!(named, Named::Done) {
            // Those of an older state of the same file are of no use.
            for old in up.to.parts.iter().filter(|n| n.starts_with(&family) && **n != part_name) {
                let _ = sftp.raw.remove(join(&up.to.path, old)).await;
            }
        }
        Ok(named)
    }
    /// How much an earlier try left there, if this one can go on from it. If
    /// not, it goes. Some servers write what they get in any order, so what was
    /// on its way when that one was cut off goes once more.
    async fn left(&self, part: &str, file: &mut fs::File, info: &std::fs::Metadata) -> Answer<u64> {
        let sftp = &self.sftp;
        let Ok(old) = sftp.own(part).await else { return Ok(0) };
        let have = old.size.unwrap_or(0).saturating_sub(WINDOW as u64);
        if seconds(info.modified()).is_some()
            && old.is_regular()
            && have >= WORTH
            && have <= info.len()
            && let Ok(mut there) = Held::file(sftp, part, OpenFlags::READ, FileAttributes::empty(), None, None).await
        {
            let equal = self.matches(&there.handle, file, have).await;
            there.shut();
            if equal? {
                return Ok(have);
            }
        }
        let _ = sftp.raw.remove(part).await;
        Ok(0)
    }
}
#[cfg(unix)]
fn mode(info: &std::fs::Metadata) -> Option<u32> {
    Some(std::os::unix::fs::PermissionsExt::mode(&info.permissions()) & 0o777)
}
#[cfg(not(unix))]
fn mode(_: &std::fs::Metadata) -> Option<u32> {
    None
}
/// What is left of a copy that did not finish, however it ended. It goes
/// unless there is enough of it for another try.
struct Part {
    path: PathBuf,
    keep: bool,
    /// Nobody else writes to it meanwhile.
    _turn: Arc<Turn>,
}
impl Drop for Part {
    fn drop(&mut self) {
        if !self.keep {
            let _ = std::fs::remove_file(&self.path);
        }
    }
}
/// A complete copy gets what its source has, and then its name.
fn settle(file: std::fs::File, part: &Path, target: &Path, info: &FileAttributes, over: bool) -> io::Result<Named> {
    // A small one is soon copied again, should the power fail now. The time comes
    // after this, as writing changes it.
    if info.size.unwrap_or(0) >= WORTH {
        push(&file)?;
    }
    #[cfg(unix)]
    {
        // The permissions it had there, except that nobody else may write here.
        let mode = info.permissions.unwrap_or(0o644) & 0o777 & !0o022;
        let _ = file.set_permissions(std::os::unix::fs::PermissionsExt::from_mode(mode));
    }
    if let Some(time) = info.mtime {
        let _ = file.set_modified(SystemTime::UNIX_EPOCH + Duration::from_secs(time.into()));
    }
    shut(file)?;
    // One after the other, or two could find the same name free.
    static NAMES: Mutex<()> = Mutex::new(());
    let _turn = lock(&NAMES);
    match std::fs::symlink_metadata(target) {
        Ok(there) if there.is_dir() => return Ok(Named::Folder),
        Ok(_) if !over => return Ok(Named::Taken),
        _ => std::fs::rename(part, target)?,
    }
    Ok(Named::Done)
}
/// Hand it to the disk. On a Mac, Rust has the disk empty its own memory as
/// well, which takes many times as long as a small file does.
fn push(file: &std::fs::File) -> io::Result<()> {
    #[cfg(target_vendor = "apple")]
    {
        if unsafe { libc::fsync(std::os::fd::AsRawFd::as_raw_fd(file)) } != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    #[cfg(not(target_vendor = "apple"))]
    file.sync_data()?;
    Ok(())
}
/// Some drives on a network say only now that they could not take all of it.
fn shut(file: std::fs::File) -> io::Result<()> {
    #[cfg(unix)]
    {
        if unsafe { libc::close(std::os::fd::IntoRawFd::into_raw_fd(file)) } != 0 {
            let e = io::Error::last_os_error();
            return if e.kind() == ErrorKind::Interrupted { Ok(()) } else { Err(e) };
        }
    }
    #[cfg(not(unix))]
    drop(file);
    Ok(())
}
/// A complete copy there gets its name. Without `over`, it takes nobody's
/// place. Where a server cannot replace in one step, the old one waits at
/// `aside` until the new one has its name.
#[allow(clippy::too_many_arguments)]
async fn take(shared: Arc<Shared>, batch: u64, sftp: Arc<Sftp>, mut held: Held, from: String, to: String, aside: String, over: bool) -> Answer<Named> {
    let raw = &sftp.raw;
    let lost = |e: &Error| {
        if !answered(e) {
            shared.note(&format!("The connection went while {} was replaced. If it is missing there, the old one is called {}. It gets its name back when the copy goes on.", leaf(&to), leaf(&aside)));
        }
    };
    let (from, to, aside) = (from.as_str(), to.as_str(), aside.as_str());
    let mut moved = false;
    let named = if over && sftp.renames {
        raw.posix_rename(from, to).await.map(|_| Named::Done)
    } else {
        match raw.rename(from, to).await {
            Ok(_) => Ok(Named::Done),
            Err(e) if sftp.own(to).await.is_err() => match sftp.renames {
                // On some disks a server can only do it this way.
                true => raw.posix_rename(from, to).await.map(|_| Named::Done),
                false => Err(e),
            },
            Err(_) if !over => Ok(Named::Taken),
            // Neither of the two may be missing when the connection ends.
            Err(_) if sftp.leaving.load(Relaxed) => return Err(Error::Limited("The connection was closed before it was replaced".into())),
            Err(_) => {
                moved = true;
                shared.brought.mark(leaf(aside), batch);
                // From a try that was cut off here. The old one is back since.
                let _ = raw.remove(aside).await;
                match raw.rename(to, aside).await.inspect_err(lost) {
                    Err(e) => Err(e),
                    Ok(_) => match raw.rename(from, to).await.inspect_err(lost) {
                        Ok(_) => Ok(Named::Done),
                        Err(e) if raw.rename(aside, to).await.is_ok() => Err(e),
                        // Nobody refused anything. The next try puts it right.
                        Err(e) if !answered(&e) => Err(e),
                        Err(_) => {
                            held.part = None; // Both are still there, if under other names.
                            Err(Error::Limited(format!("The server refused to rename it. The old one is still there as {}", leaf(aside))))
                        }
                    },
                }
            }
        }
    };
    match named {
        Ok(Named::Done) => {
            held.part = None; // It has its real name now.
            if moved {
                let _ = raw.remove(aside).await;
            }
        }
        Ok(_) => held.part = Some(from.to_owned()), // Nobody comes back for it.
        // It can have its name by now. The next try finds out.
        Err(ref e) if !answered(e) => held.part = None,
        Err(_) => {}
    }
    named
}
/// Short requests about all of these, many at once. The first trouble, after
/// each had its turn.
async fn each<T, F: Future<Output = Result<()>>>(items: impl IntoIterator<Item = T>, ask: impl Fn(T) -> F) -> Result<()> {
    let mut asked = std::pin::pin!(stream::iter(items).map(ask).buffer_unordered(ASKED));
    let mut first = Ok(());
    while let Some(result) = asked.next().await {
        first = first.and(result);
    }
    first
}
/// All of these go, except folders. Those come back, with some links among
/// them: a server can tell of a link what it leads to. What cannot be removed
/// does not keep the others.
async fn sweep(sftp: &Arc<Sftp>, entries: impl Stream<Item = (String, Option<FileAttributes>)>, trouble: &Mutex<Option<String>>) -> Vec<String> {
    let asked = entries.map(|(path, known)| {
        let sftp = sftp.clone();
        async move {
            let folder = match known {
                Some(known) if known.permissions.is_some() => Ok(known.is_dir()),
                _ => sftp.raw.lstat(path.as_str()).await.map(|a| a.attrs.is_dir()),
            };
            let result = match folder {
                Ok(false) => sftp.raw.remove(path.as_str()).await.map(|_| false),
                other => other,
            };
            result.map(|folder| folder.then(|| path.clone())).map_err(about(leaf(&path)))
        }
    });
    let mut asked = std::pin::pin!(asked.buffer_unordered(ASKED));
    let mut folders = Vec::new();
    while let Some(result) = asked.next().await {
        match result {
            Ok(folder) => folders.extend(folder),
            Err(why) => {
                lock(trouble).get_or_insert(why);
            }
        }
    }
    folders
}
/// Everything at these places: first all files, from the top to the bottom,
/// then the empty folders, from the bottom to the top.
async fn remove(sftp: &Arc<Sftp>, items: Vec<String>) -> Result<()> {
    let trouble = Mutex::new(None);
    let mut levels = vec![sweep(sftp, stream::iter(items.into_iter().map(|item| (item, None))), &trouble).await];
    while let Some(level) = levels.last().filter(|level| !level.is_empty()) {
        if levels.len() > 128 {
            return Err("The folders are nested too deeply.".into());
        }
        let lists = stream::iter(level.clone()).map(|folder| {
            let sftp = sftp.clone();
            async move {
                let mut seat = sftp.seat().await;
                let (own, inside) = both(sftp.raw.lstat(folder.as_str()), sftp.open(&mut seat, || list(&sftp, &folder))).await;
                // Of a link only the link itself goes, never what is behind it.
                let inside = match own {
                    Ok(own) if own.attrs.is_dir() => inside,
                    Ok(_) => sftp.raw.remove(folder.as_str()).await.map(|_| Vec::new()),
                    Err(e) => Err(e),
                };
                (inside.map_err(about(leaf(&folder))), folder)
            }
        });
        // A few at once, as each can be long.
        let inside = lists.buffer_unordered(8).flat_map(|(inside, folder)| {
            let inside = inside.unwrap_or_else(|why| {
                lock(&trouble).get_or_insert(why);
                Vec::new()
            });
            stream::iter(inside.into_iter().map(move |(name, info)| (join(&folder, &name), Some(info))))
        });
        levels.push(sweep(sftp, inside, &trouble).await);
    }
    // A folder that something is left in stays as well.
    let mut last = Ok(());
    for level in levels.into_iter().rev() {
        let gone = each(level, |folder| async move {
            match sftp.raw.rmdir(folder.as_str()).await {
                // A link is gone by now.
                Err(Error::Status(s)) if s.status_code == StatusCode::NoSuchFile => Ok(()),
                gone => gone.map(drop).map_err(about(leaf(&folder))),
            }
        });
        last = last.and(gone.await);
    }
    trouble.into_inner().unwrap_or_default().map_or(last, Err)
}
/// How much there is at each of these places.
async fn measure(paths: Vec<PathBuf>) -> Vec<u64> {
    let work = tokio::task::spawn_blocking(move || {
        let mut seen = 0;
        let size = |path: PathBuf| {
            let (mut total, mut left) = (0, vec![path]);
            while let Some(path) = left.pop() {
                seen += 1;
                let Ok(info) = std::fs::metadata(&path) else { continue };
                if info.is_file() {
                    total += info.len();
                } else if seen < MOST && !path.is_symlink() {
                    left.extend(std::fs::read_dir(path).into_iter().flatten().flatten().map(|e| e.path()));
                }
            }
            total
        };
        paths.into_iter().map(size).collect()
    });
    work.await.unwrap_or_default()
}
/// Allow a public key for this account, as ssh-copy-id does.
async fn install(sftp: &Sftp, line: &str) -> Result<Value> {
    let key: russh::keys::PublicKey = line.trim().parse().map_err(|_| "This is not a public key.")?;
    let home = sftp.raw.realpath(".").await.map_err(explain)?;
    let home = home.files.first().map(|f| f.filename.to_string_lossy().into_owned()).unwrap_or_default();
    let folder = join(&home, ".ssh");
    let private = |mode| FileAttributes { permissions: Some(mode), ..FileAttributes::empty() };
    if sftp.raw.stat(folder.as_str()).await.is_err() {
        sftp.raw.mkdir(folder.as_str(), private(0o700)).await.map_err(about(".ssh"))?;
    }
    let path = join(&folder, "authorized_keys");
    let failed = about("authorized_keys");
    let mut old = Vec::new();
    if let Ok(handle) = sftp.raw.open(path.as_str(), OpenFlags::READ, FileAttributes::empty()).await {
        loop {
            match sftp.raw.read(handle.handle.clone(), old.len() as u64, 32 * 1024).await {
                Ok(data) if data.data.is_empty() => break,
                Ok(data) => old.extend(data.data),
                Err(Error::Status(s)) if s.status_code == StatusCode::Eof => break,
                // Writing after a part of it would destroy the rest.
                Err(e) => return Err(failed(e)),
            }
            if old.len() > 4 * 1024 * 1024 {
                return Err("authorized_keys: The file is too large.".into());
            }
        }
        let _ = sftp.raw.close(handle.handle).await;
    }
    let body = key.to_openssh().map_err(|_| "This is not a public key.")?;
    let body = body.split(' ').nth(1).unwrap_or_default();
    if String::from_utf8_lossy(&old).lines().any(|l| !l.trim_start().starts_with('#') && l.contains(body)) {
        return Ok(json!({"already":true}));
    }
    let mut add = format!("{}\n", line.trim());
    if old.last().is_some_and(|b| *b != b'\n') {
        add.insert(0, '\n');
    }
    // Only ever add to this file. Losing it would lock its owner out.
    let handle = sftp.raw.open(path.as_str(), OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::APPEND, private(0o600)).await.map_err(&failed)?;
    let written = sftp.raw.write(handle.handle.clone(), old.len() as u64, add.into_bytes()).await;
    let _ = sftp.raw.close(handle.handle).await;
    written.map_err(failed)?;
    Ok(json!({"already":false}))
}

impl Files {
    pub fn new(shared: Arc<Shared>, handle: Arc<Handle<Client>>, place: String) -> Self {
        Self { shared, handle, place, session: Default::default(), jobs: Default::default() }
    }
    pub fn order(&self, id: u32, order: Value) {
        if order["act"] == "cancel" {
            if let Some(stop) = lock(&self.jobs).get_mut(&id).and_then(|(_, stop)| stop.take()) {
                let _ = stop.send(());
            }
            return;
        }
        let (shared, handle, session, place) = (self.shared.clone(), self.handle.clone(), self.session.clone(), self.place.clone());
        let (stop, stopped) = oneshot::channel();
        let task = tokio::spawn(async move {
            let mut work = JoinSet::new();
            let result = async {
                let sftp = {
                    let mut session = session.lock().await;
                    match &*session {
                        Some(sftp) if !sftp.over.load(Relaxed) => sftp.clone(),
                        _ => session.insert(start(&handle, place).await?).clone(),
                    }
                };
                let result = run(&shared, sftp.clone(), id, order, &mut work).await;
                if result.is_err() && !sftp.answers().await {
                    sftp.over.store(true, Relaxed);
                }
                result
            };
            let result: Option<Result<Value>> = tokio::select! {
                result = result => Some(result),
                Ok(()) = stopped => None,
            };
            // Nothing of it goes on, and nothing is left of it that would be
            // in the way of the next copy of the same files.
            work.shutdown().await;
            let mut failed = Vec::new();
            // Not in the `if`: others need this while a file is finished.
            let sftp = session.lock().await.clone();
            if let Some(sftp) = sftp {
                if result.is_none() {
                    // What is told after this is true.
                    sftp.ended(id).await;
                    sftp.tidied().await;
                }
                failed = lock(&sftp.failed).extract_if(.., |(of, ..)| *of == id).collect();
            }
            let mut reply = match result {
                Some(Ok(reply)) => reply,
                Some(Err(why)) => json!({"error":why,"lost":handle.is_closed()}),
                None => {
                    // Whoever stopped it has to know what was not finished.
                    for (_, item, why) in &failed {
                        shared.emit(json!({"event":"progress","id":id,"item":item,"end":{"error":why}}));
                    }
                    json!({"error":failed.first().map_or("Stopped.", |(.., why)| why),"stopped":true})
                }
            };
            reply["event"] = json!("files");
            reply["id"] = json!(id);
            shared.emit(reply);
        });
        let mut jobs = lock(&self.jobs);
        jobs.retain(|_, (job, _)| !job.is_finished());
        jobs.insert(id, (task.abort_handle(), Some(stop)));
    }
}
impl Files {
    /// Before the connection ends: stops the copies and waits a moment, so that
    /// nothing unfinished stays behind there.
    pub async fn leave(&self) {
        if let Ok(session) = self.session.try_lock()
            && let Some(sftp) = &*session
        {
            sftp.leaving.store(true, Relaxed);
        }
        let mut jobs = Vec::new();
        for (job, stop) in lock(&self.jobs).values_mut() {
            let _ = stop.take().map(|stop| stop.send(()));
            jobs.push(job.clone());
        }
        // What began to replace an old file has to end. No window waits for
        // this, and whoever closed it was asked about a file that takes longer.
        let end = Instant::now() + Duration::from_secs(10);
        while jobs.iter().any(|job| !job.is_finished()) && Instant::now() < end {
            tokio::time::sleep(Duration::from_millis(10)).await;
        }
    }
}
impl Drop for Files {
    fn drop(&mut self) {
        for (id, (job, _)) in lock(&self.jobs).drain() {
            if !job.is_finished() {
                job.abort();
                self.shared.emit(json!({"event":"files","id":id,"error":"The connection was lost.","lost":true}));
            }
        }
    }
}
/// Copies in one direction, and what became of them.
async fn copy(shared: &Arc<Shared>, sftp: Arc<Sftp>, id: u32, order: &Value, items: Vec<String>, work: &mut JoinSet<()>) -> Result<Value> {
    let up = order["act"] == "upload";
    let mut sums = vec![Sum::default(); items.len()];
    if up {
        let sizes = measure(items.iter().map(PathBuf::from).collect()).await;
        for (sum, size) in sums.iter_mut().zip(sizes) {
            sum.total = size;
        }
    }
    let copy = Arc::new(Copying {
        shared: shared.clone(),
        id,
        sftp: sftp.clone(),
        again: order["again"] == true,
        batch: order["batch"].as_u64().unwrap_or(0),
        count: Mutex::new(Count { items: sums, all: Sum::default(), told: Instant::now() - Duration::from_secs(1), broken: None }),
        bulk: Arc::new(Semaphore::new(BULK as usize)),
        late: Mutex::default(),
    });
    let mut walk = Walk { copy: copy.clone(), work, rule: order["rule"].as_str().map(str::to_owned), own_rule: order["ownRule"].as_str().map(str::to_owned), given: HashSet::new(), last: false, forgot: false, olds: Vec::new() };
    let names = items.clone();
    let items: Vec<(usize, String)> = items.into_iter().enumerate().collect();
    if up {
        let parts = order["parts"].as_array().into_iter().flatten().map(text).collect();
        let to = Arc::new(There { path: text(&order["path"]), names: None, parts });
        let (place, looking) = (to.clone(), copy.clone());
        let mut found = std::pin::pin!(ahead(items, move |(item, from)| {
            let (copy, place) = (looking.clone(), place.clone());
            async move {
                let mine = aside(move || Ok(Mine::at(PathBuf::from(from)))).await.ok().flatten();
                match mine {
                    Some(mine) => (item, Some(find(copy, mine, place, 0).await)),
                    None => (item, None),
                }
            }
        }));
        while let Some((item, found)) = found.next().await {
            copy.hold(item);
            let result = match found {
                Some(found) => walk.store(item, found, &to, 0).await,
                None => copy.skip(item, format!("{}: Choose what is in it instead.", names[item])),
            };
            copy.end(item, result)?;
        }
    } else {
        let to = PathBuf::from(text(&order["to"]));
        let here = Arc::new(aside(move || Ok(Here::at(to))).await.map_err(own(""))?);
        let mut seen = std::pin::pin!(ahead(items, move |(item, from)| {
            let sftp = sftp.clone();
            async move { (item, look(sftp, from, None, 0).await) }
        }));
        while let Some((item, seen)) = seen.next().await {
            copy.hold(item);
            let result = walk.fetch(item, seen, &here, 0).await;
            copy.end(item, result)?;
        }
    }
    walk.rest().await?;
    if walk.forgot {
        copy.sftp.tidied().await;
    }
    if let [old, more @ ..] = &walk.olds[..] {
        let more = if more.is_empty() { String::new() } else { format!(", and {} more like it", more.len()) };
        shared.note(&format!("An old file is still there as {old}{more}. Another copy was cut off, so it was left alone."));
    }
    let count = lock(&copy.count);
    match &count.items[..] {
        [Sum { error: Some(why), .. }] => Err(why.clone()),
        // What ended an item is nothing that arrived either.
        items => {
            let ended = items.iter().zip(&names).filter_map(|(of, path)| {
                let (why, name) = (of.error.as_ref()?, leaf(path));
                Some(if why.starts_with(&format!("{name}:")) { why.clone() } else { format!("{name}: {why}") })
            });
            let skipped: Vec<_> = ended.chain(count.all.skipped.iter().cloned()).collect();
            let left = count.all.left + items.iter().filter(|of| of.error.is_some()).count() as u64;
            Ok(json!({"files":count.all.files,"bytes":count.all.done,"moved":count.all.moved,"skipped":skipped,"left":left}))
        }
    }
}
async fn run(shared: &Arc<Shared>, sftp: Arc<Sftp>, id: u32, order: Value, work: &mut JoinSet<()>) -> Result<Value> {
    let path = text(&order["path"]);
    let items: Vec<String> = order["items"].as_array().into_iter().flatten().map(text).collect();
    match order["act"].as_str().unwrap_or_default() {
        "list" => {
            let asked = if path.is_empty() { "." } else { &path };
            let (real, found) = both(sftp.raw.realpath(asked), list(&sftp, asked)).await;
            let real = real.map_err(about(leaf(asked)))?.files.first().map_or(asked.to_owned(), |f| f.filename.to_string_lossy().into_owned());
            let (mut rows, mut links) = (Vec::new(), Vec::new());
            for (name, attrs) in found.map_err(about(leaf(&real)))? {
                let kind = if attrs.is_dir() { "folder" } else if attrs.is_regular() || attrs.permissions.is_none() { "file" } else if attrs.is_symlink() { "link" } else { "other" };
                // Few enough to look where they lead.
                if kind == "link" && links.len() < 2000 {
                    links.push((rows.len(), join(&real, &name)));
                }
                rows.push(json!({"name":name,"kind":kind,"size":attrs.size,"time":attrs.mtime,"mode":attrs.permissions.map(|p| p & 0o7777),
                    "owner":attrs.user.or(attrs.uid.map(|u| u.to_string()))}));
            }
            let raw = &sftp.raw;
            let mut led = stream::iter(links).map(|(row, path)| async move { (row, raw.stat(path).await) }).buffer_unordered(ASKED);
            while let Some((row, to)) = led.next().await {
                if let Ok(to) = to {
                    rows[row]["kind"] = json!(if to.attrs.is_dir() { "folder-link" } else { "file-link" });
                    rows[row]["size"] = json!(to.attrs.size);
                }
            }
            drop(led);
            Ok(json!({"path":real,"rows":rows}))
        }
        "mkdir" => sftp.raw.mkdir(path.as_str(), FileAttributes::empty()).await.map(|_| json!({})).map_err(about(leaf(&path))),
        "rename" => {
            let to = text(&order["to"]);
            // SFTP's own rename refuses to replace, but not on every server.
            // Where only the case differs, it can be the same file.
            if path.to_lowercase() != to.to_lowercase() && sftp.raw.lstat(to.as_str()).await.is_ok() {
                return Err(format!("{} is already there.", leaf(&to)));
            }
            sftp.raw.rename(path.as_str(), to.as_str()).await.map(|_| json!({})).map_err(about(leaf(&path)))
        }
        "remove" => {
            if items.iter().any(|item| leaf(item).is_empty()) {
                return Err("The top folder cannot be removed.".into());
            }
            remove(&sftp, items).await.map(|()| json!({}))
        }
        "chmod" => {
            let mode = number::<u32>(&order["mode"]).ok_or("Enter the permissions as three or four digits.")? & 0o7777;
            let raw = &sftp.raw;
            let set = each(items, |item| async move {
                let attrs = FileAttributes { permissions: Some(mode), ..FileAttributes::empty() };
                raw.setstat(item.as_str(), attrs).await.map(drop).map_err(about(leaf(&item)))
            });
            set.await.map(|()| json!({}))
        }
        "download" | "upload" => copy(shared, sftp, id, &order, items, work).await,
        "install-key" => install(&sftp, &text(&order["key"])).await,
        _ => Err("Unknown request.".into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn names_from_a_server_stay_in_their_folder() {
        for bad in ["", ".", "..", "a/b", "/etc", "a\0b", "../x"] {
            assert_eq!(safe(bad), None, "{bad:?}");
        }
        assert_eq!(safe(".profile").as_deref(), Some(".profile"));
        for (name, here) in [("a:b", "a_b"), (r"..\x", ".._x"), ("con.txt", "_con.txt"), ("end.", "end_"), ("com1", "_com1"), ("common", "common")] {
            assert_eq!(plain(name), here);
        }
        assert_eq!((leaf("/a/b/"), leaf("/"), join("/", "a"), join("/a", "b")), ("b", "", "/a".into(), "/a/b".into()));
    }
    #[test]
    fn what_is_left_out_and_what_is_full() {
        for name in ["a-b.txt", "", "é", "x.fluxpart"] {
            assert!(unfinished(&part(name, "/from", 77, 5).0), "{name}");
        }
        let own = [".notes.fluxpart", ".fluxpart", ".a.0123456789abcdef-1.fluxpart", ".a.0123456789abcdeg-1-2.fluxpart", ".a.123456789abcdef-1-2.fluxpart", "a.0123456789abcdef-1-2.fluxpart"];
        assert!(own.iter().all(|name| !unfinished(name)));
        #[cfg(unix)]
        for (code, full) in [(libc::ENOSPC, true), (libc::EDQUOT, true), (libc::EFBIG, true), (libc::EACCES, false)] {
            assert_eq!(is_full(&io::Error::from_raw_os_error(code)), full, "{code}");
        }
    }
    #[test]
    fn unfinished_copies_have_names_of_their_own() {
        let (name, family) = part("é.iso", "/a/é.iso", 0x1234, 0x99);
        assert!(name.starts_with(".é.iso.") && name.ends_with("-1234-99.fluxpart") && name.starts_with(&family), "{name}");
        assert_eq!(part("é.iso", "/a/é.iso", 0x1234, 0x99).0, name);
        // A changed source shares the beginning, another one does not.
        assert!(part("é.iso", "/a/é.iso", 5, 0x99).0.starts_with(&family) && !part("é.iso", "/b/é.iso", 0x1234, 0x99).0.starts_with(&family));
        assert!(part(&"ü".repeat(255), "x", u64::MAX, u32::MAX).0.len() < 255);
        assert!(same(5, Some(10), (Some(5), Some(12))) && !same(5, Some(10), (Some(5), Some(13))) && !same(5, None, (Some(5), None)) && !same(5, Some(1), (None, Some(1))));
    }
}
