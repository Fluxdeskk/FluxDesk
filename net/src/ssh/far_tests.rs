//! Many files at once, over lines that are long or narrow, and to servers that
//! do not allow that. The first part says how long things take. It fails for
//! nothing and runs by hand, one test
//! at a time: cargo test --release ssh::far_tests::take -- --ignored --nocapture
//! With FAR=OpenSSH or FAR=FluxDesk only that server answers.
use super::{
    disk::{Disk, No},
    host_tests::stage,
    tests::{Box_, Folder, Server, Window, settings, trust},
    *,
};
use russh_sftp::{
    protocol::{Attrs, Data, FileAttributes, Handle as Opened, Name, OpenFlags, Packet, SftpHandle, SftpString, Status, StatusCode, Version},
    server::Handler,
};
use std::{path::Path, time::Instant as Clock};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::{
        TcpListener,
        tcp::{OwnedReadHalf, OwnedWriteHalf},
    },
};

const LONG: Duration = Duration::from_millis(30);
/// 10 Mbit a second.
const NARROW: Option<u32> = Some(1_250_000);

/// A line to that server on which an answer takes `delay`, and which carries
/// `rate` bytes a second if that is given. The port of its near end.
pub(super) fn far(server: &Server, delay: Duration, rate: Option<u32>) -> u16 {
    far_until(server, delay, rate, Default::default())
}
/// The same, and it breaks off without a word while `cut` is set.
fn far_until(server: &Server, delay: Duration, rate: Option<u32>, cut: Arc<AtomicBool>) -> u16 {
    async fn carry(mut from: OwnedReadHalf, mut to: OwnedWriteHalf, delay: Duration, rate: Option<u32>, cut: Arc<AtomicBool>) {
        let (tell, mut told) = mpsc::unbounded_channel::<(Instant, Vec<u8>)>();
        tokio::spawn(async move {
            while let Some((due, data)) = told.recv().await {
                sleep_until(due).await;
                if to.write_all(&data).await.is_err() {
                    return;
                }
            }
        });
        let (mut free, mut piece) = (Instant::now(), vec![0u8; 16 * 1024]);
        while let Ok(n @ 1..) = from.read(&mut piece).await {
            if cut.load(Relaxed) {
                return;
            }
            free = free.max(Instant::now());
            if let Some(rate) = rate {
                // What does not fit on the line waits with its sender.
                free += Duration::from_secs(n as u64) / rate;
                sleep_until(free).await;
            }
            if tell.send((free + delay / 2, piece[..n].to_vec())).is_err() {
                return;
            }
        }
    }
    let listener = server.runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
    let (port, to) = (listener.local_addr().unwrap().port(), server.port);
    server.runtime.spawn(async move {
        while let Ok((near, _)) = listener.accept().await {
            let Ok(there) = TcpStream::connect(("127.0.0.1", to)).await else { continue };
            let _ = (near.set_nodelay(true), there.set_nodelay(true));
            let ((from, back), (answers, on)) = (near.into_split(), there.into_split());
            tokio::spawn(carry(from, on, delay, rate, cut.clone()));
            tokio::spawn(carry(answers, back, delay, rate, cut.clone()));
        }
    });
    port
}
fn enter(server: &Server, folder: &Folder, port: u16) -> Window {
    let mut s = settings(server, folder, "open");
    s["port"] = json!(port);
    let w = Window::open(s);
    trust(&w);
    w.state("ready");
    w
}
/// So many files with that much in each, all of them different.
fn fill(folder: &Folder, name: &str, files: usize, size: usize) {
    std::fs::create_dir_all(folder.at(name)).unwrap();
    for i in 0..files {
        let data: Vec<u8> = (0..size).map(|n| (n * 31 + i * 7) as u8).collect();
        std::fs::write(folder.at(&format!("{name}/file {i:04}")), data).unwrap();
    }
}
fn equal(folder: &Folder, one: &str, other: &str, files: usize) {
    for i in 0..files {
        let read = |place: &str| std::fs::read(folder.at(&format!("{place}/file {i:04}"))).unwrap();
        assert!(read(one) == read(other), "file {i:04}");
    }
}
/// Both servers: OpenSSH's program for files, and what FluxDesk answers itself.
fn servers() -> Vec<(&'static str, Server)> {
    stage();
    let mut both = vec![("OpenSSH", Server::start(Default::default())), ("FluxDesk", Server::own())];
    both.retain(|(name, _)| std::env::var("FAR").map_or(true, |one| one == *name));
    both
}
fn order(w: &Window, id: u32, mut order: Value) -> (Value, f64) {
    order["do"] = json!("files");
    order["id"] = json!(id);
    let begun = Clock::now();
    assert!(w.order(order));
    let end = w.within(Duration::from_secs(400), "files", |n| n["id"] == id);
    assert!(end["error"].is_null() && (end["skipped"].is_null() || end["skipped"] == json!([])), "{end}");
    (end, begun.elapsed().as_secs_f64())
}

#[test]
#[ignore = "takes its time"]
fn take_many_down() {
    for (name, server) in servers() {
        let folder = Folder::new("far-down");
        fill(&folder, "from", 500, 5000);
        std::fs::create_dir(folder.at("to")).unwrap();
        let w = enter(&server, &folder, far(&server, LONG, None));
        let (end, took) = order(&w, 1, json!({"act":"download","items":[folder.at("from")],"to":folder.at("to")}));
        assert_eq!((end["files"].as_u64(), end["bytes"].as_u64()), (Some(500), Some(2_500_000)));
        equal(&folder, "from", "to/from", 500);
        println!("{name}: 500 files down in {took:.2} s");
    }
}
#[test]
#[ignore = "takes its time"]
fn take_many_up() {
    for (name, server) in servers() {
        let folder = Folder::new("far-up");
        fill(&folder, "from", 500, 5000);
        std::fs::create_dir(folder.at("to")).unwrap();
        let w = enter(&server, &folder, far(&server, LONG, None));
        let (end, took) = order(&w, 1, json!({"act":"upload","items":[folder.at("from")],"path":folder.at("to")}));
        assert_eq!((end["files"].as_u64(), end["bytes"].as_u64()), (Some(500), Some(2_500_000)));
        equal(&folder, "from", "to/from", 500);
        println!("{name}: 500 files up in {took:.2} s");
    }
}
#[test]
#[ignore = "takes its time"]
fn take_many_away() {
    for (name, server) in servers() {
        let folder = Folder::new("far-away");
        fill(&folder, "from", 1000, 10);
        let w = enter(&server, &folder, far(&server, LONG, None));
        let (_, took) = order(&w, 1, json!({"act":"remove","items":[folder.at("from")]}));
        assert!(!Path::new(&folder.at("from")).exists());
        println!("{name}: 1000 files deleted in {took:.2} s");
    }
}
#[test]
#[ignore = "takes its time"]
fn take_a_look() {
    for (name, server) in servers() {
        let folder = Folder::new("far-look");
        fill(&folder, "links", 10, 10);
        for i in 0..300 {
            std::os::unix::fs::symlink("file 0001", folder.at(&format!("links/link {i}"))).unwrap();
        }
        fill(&folder, "many", 5000, 1);
        let w = enter(&server, &folder, far(&server, LONG, None));
        for (id, what, rows) in [(1, "links", 310), (2, "many", 5000)] {
            let (end, took) = order(&w, id, json!({"act":"list","path":folder.at(what)}));
            assert_eq!(end["rows"].as_array().unwrap().len(), rows);
            println!("{name}: a folder with {rows} entries, {what}, in {took:.2} s");
        }
    }
}
/// The best of some tries. A computer that does other things too is slow at times.
#[test]
#[ignore = "takes its time"]
fn take_a_large_one() {
    for (name, server) in servers() {
        let folder = Folder::new("far-large");
        fill(&folder, "from", 1, 300 << 20);
        std::fs::create_dir(folder.at("to")).unwrap();
        let near = enter(&server, &folder, server.port);
        let long = enter_again(&server, &folder, far(&server, Duration::from_millis(100), None));
        for (line, w, tries) in [("without a delay", &near, 5), ("with 100 ms", &long, 1)] {
            for act in ["download", "upload"] {
                let mut best = f64::MAX;
                for id in 0..tries {
                    let _ = std::fs::remove_file(folder.at("to/file 0000"));
                    let to = folder.at("to");
                    best = best.min(order(w, id + 1, json!({"act":act,"items":[folder.at("from/file 0000")],"path":to,"to":to})).1);
                }
                println!("{name}: 300 MB {act} {line}: {:.0} MB/s", 300.0 / best);
            }
        }
        let open = |name: &str| std::io::BufReader::with_capacity(1 << 20, std::fs::File::open(folder.at(name)).unwrap());
        assert!(std::io::Read::bytes(open("from/file 0000")).map(Result::unwrap).eq(std::io::Read::bytes(open("to/file 0000")).map(Result::unwrap)));
    }
}
/// The key of that server is known by now.
fn enter_again(server: &Server, folder: &Folder, port: u16) -> Window {
    let mut s = settings(server, folder, "open");
    (s["port"], s["trusted"]) = (json!(port), json!(folder.at("trusted too")));
    let w = Window::open(s);
    trust(&w);
    w.state("ready");
    w
}
/// How long a key takes to its echo while a copy fills a narrow line.
#[test]
#[ignore = "takes its time"]
fn take_a_key_beside_a_copy() {
    let (server, folder) = (Server::start(Default::default()), Folder::new("far-keys"));
    fill(&folder, "from", 1, 64 << 20);
    std::fs::create_dir(folder.at("to")).unwrap();
    let w = enter(&server, &folder, far(&server, LONG, NARROW));
    w.shell(1);
    for (id, act) in [(1, "download"), (2, "upload")] {
        let to = folder.at("to");
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":[folder.at("from/file 0000")],"path":to,"to":to})));
        thread::sleep(Duration::from_secs(6));
        let mut took = Vec::new();
        for i in 0..8 {
            let begun = Clock::now();
            w.write(1, &format!("{act}{i}."));
            w.shows(1, &format!("{act}{i}."));
            took.push(begun.elapsed().as_millis());
            thread::sleep(Duration::from_millis(100));
        }
        let moved = lock(&w.watch.news).iter().rev().find(|n| n["event"] == "progress" && n["id"] == id).unwrap()["moved"].as_u64().unwrap();
        println!("a key beside the {act} on 10 Mbit/s: {took:?} ms, {:.0} KB/s", moved as f64 / 1000.0 / (6.0 + took.iter().sum::<u128>() as f64 / 1000.0 + 0.8));
        assert!(w.order(json!({"do":"files","id":id,"act":"cancel"})));
        w.next("files", |n| n["id"] == id);
        // What is still on its way.
        thread::sleep(Duration::from_secs(4));
    }
}
/// How long Ctrl+C takes to stop what is shown.
#[test]
#[ignore = "takes its time"]
fn take_a_flood_away() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("far-flood"));
    let w = enter(&server, &folder, far(&server, LONG, NARROW));
    w.shell(1);
    let mut took = Vec::new();
    for i in 0..4 {
        w.write(1, "yes 'what a flood of words that are all the same'\r");
        thread::sleep(Duration::from_secs(5));
        let begun = Clock::now();
        w.write(1, "\x03");
        w.write(1, &format!("echo over:$((40+{i}))\r"));
        w.shows(1, &format!("over:4{i}"));
        took.push(begun.elapsed().as_millis());
    }
    println!("Ctrl+C on 10 Mbit/s: {took:?} ms");
}

/// What a server does differently from OpenSSH.
#[derive(Clone)]
pub(super) struct Odd {
    /// Files it keeps open, which it does not say, and the most that were.
    most: usize,
    seen: Arc<AtomicUsize>,
    /// It has no request of its own to replace a file.
    plain: bool,
    /// Its ordinary rename replaces.
    replaces: bool,
    /// It gives no name to what is complete.
    stuck: bool,
    /// Its lists tell of a link what it leads to.
    follows: bool,
    /// New files belong to someone else, and nobody may change that.
    foreign: bool,
    /// So many bytes still fit.
    room: Option<Arc<AtomicUsize>>,
    /// How long it takes to write and to rename.
    slow: Duration,
    /// It cannot tell a link from what it leads to.
    no_lstat: bool,
    /// The line breaks after the first rename to a name with this end. The
    /// second one says that it did.
    cut: Option<(&'static str, Arc<AtomicBool>, Arc<AtomicBool>)>,
    /// Once it said that about the owner, the first of these is renamed to the
    /// second.
    swap: Arc<Mutex<Option<(String, String)>>>,
}
impl Default for Odd {
    fn default() -> Self {
        let (most, seen, slow) = (usize::MAX, Default::default(), Duration::ZERO);
        Self { most, seen, plain: false, replaces: false, stuck: false, follows: false, foreign: false, room: None, slow, no_lstat: false, cut: None, swap: Default::default() }
    }
}
pub(super) struct Few {
    disk: Disk,
    odd: Odd,
    open: usize,
    folders: HashMap<Vec<u8>, PathBuf>,
}
impl Few {
    pub(super) fn new(odd: Odd) -> Self {
        Self { disk: Disk::new(PathBuf::from("/"), None), odd, open: 0, folders: HashMap::new() }
    }
    fn room(&mut self) -> Result<(), No> {
        if self.open >= self.odd.most {
            return Err(StatusCode::Failure.into());
        }
        self.open += 1;
        self.odd.seen.fetch_max(self.open, Relaxed);
        Ok(())
    }
}
fn path(of: &SftpString) -> PathBuf {
    PathBuf::from(String::from_utf8_lossy(of.as_bytes()).into_owned())
}
/// What needs no counting goes on to the disk.
macro_rules! same {
    ($($name:ident($($part:ident: $kind:ty),*) -> $answer:ty;)*) => {$(
        async fn $name(&mut self, id: u32, $($part: $kind),*) -> Result<$answer, No> {
            self.disk.$name(id, $($part),*).await
        }
    )*};
}
impl Handler for Few {
    type Error = No;
    fn unimplemented(&self) -> No {
        StatusCode::OpUnsupported.into()
    }
    async fn init(&mut self, version: u32, extensions: HashMap<String, String>) -> Result<Version, No> {
        let mut version = self.disk.init(version, extensions).await?;
        version.extensions.remove("limits@openssh.com");
        if self.odd.plain {
            version.extensions.remove("posix-rename@openssh.com");
        }
        Ok(version)
    }
    async fn open(&mut self, id: u32, path: SftpString, flags: OpenFlags, attrs: FileAttributes) -> Result<Opened, No> {
        // A full disk takes no new file either.
        if flags.contains(OpenFlags::CREATE) && self.odd.room.as_ref().is_some_and(|room| room.load(Relaxed) < 4096) {
            return Err(StatusCode::Failure.into());
        }
        self.room()?;
        let opened = self.disk.open(id, path, flags, attrs).await;
        self.open -= usize::from(opened.is_err());
        opened
    }
    async fn opendir(&mut self, id: u32, path: SftpString) -> Result<Opened, No> {
        self.room()?;
        let at = self::path(&path);
        let opened = self.disk.opendir(id, path).await;
        if let Ok(opened) = &opened {
            self.folders.insert(opened.handle.as_bytes().to_vec(), at);
        }
        self.open -= usize::from(opened.is_err());
        opened
    }
    async fn close(&mut self, id: u32, handle: SftpHandle) -> Result<Status, No> {
        self.open -= 1;
        self.disk.close(id, handle).await
    }
    async fn readdir(&mut self, id: u32, handle: SftpHandle) -> Result<Name, No> {
        let folder = self.folders[handle.as_bytes()].clone();
        let mut name = self.disk.readdir(id, handle).await?;
        for file in name.files.iter_mut().filter(|f| self.odd.follows && f.attrs.is_symlink()) {
            if let Ok(to) = std::fs::metadata(folder.join(file.filename.to_string_lossy().as_ref())) {
                file.attrs = (&to).into();
            }
        }
        Ok(name)
    }
    async fn write(&mut self, id: u32, handle: SftpHandle, offset: u64, data: Vec<u8>) -> Result<Status, No> {
        tokio::time::sleep(self.odd.slow).await;
        if let Some(room) = &self.odd.room {
            if room.load(Relaxed) < data.len() {
                return Err(StatusCode::Failure.into());
            }
            room.fetch_sub(data.len(), Relaxed);
        }
        self.disk.write(id, handle, offset, data).await
    }
    async fn fstat(&mut self, id: u32, handle: SftpHandle) -> Result<Attrs, No> {
        let mut attrs = self.disk.fstat(id, handle).await?;
        attrs.attrs.uid = attrs.attrs.uid.map(|uid| uid + u32::from(self.odd.foreign));
        Ok(attrs)
    }
    async fn fsetstat(&mut self, id: u32, handle: SftpHandle, attrs: FileAttributes) -> Result<Status, No> {
        if self.odd.foreign && attrs.uid.is_some() {
            if let Some((from, to)) = lock(&self.odd.swap).take() {
                std::fs::rename(from, to).unwrap();
            }
            return Err(StatusCode::PermissionDenied.into());
        }
        self.disk.fsetstat(id, handle, attrs).await
    }
    async fn lstat(&mut self, id: u32, path: SftpString) -> Result<Attrs, No> {
        if self.odd.no_lstat {
            return Err(StatusCode::OpUnsupported.into());
        }
        self.disk.lstat(id, path).await
    }
    async fn remove(&mut self, id: u32, path: SftpString) -> Result<Status, No> {
        let size = std::fs::metadata(self::path(&path)).map_or(0, |m| m.len() as usize);
        let gone = self.disk.remove(id, path).await?;
        if let Some(room) = &self.odd.room {
            room.fetch_add(size, Relaxed);
        }
        Ok(gone)
    }
    async fn rename(&mut self, id: u32, from: SftpString, to: SftpString) -> Result<Status, No> {
        tokio::time::sleep(self.odd.slow).await;
        if self.odd.stuck && self::path(&from).to_string_lossy().ends_with(".fluxpart") {
            return Err(StatusCode::Failure.into());
        }
        if self.odd.replaces {
            // What was there goes, and the disk here may take both for one name.
            let _ = std::fs::remove_file(self::path(&to));
        }
        let name = self::path(&to).to_string_lossy().into_owned();
        let done = self.disk.rename(id, from, to).await?;
        if let Some((end, cut, done)) = &self.odd.cut
            && name.ends_with(end)
            && !done.swap(true, Relaxed)
        {
            cut.store(true, Relaxed);
        }
        Ok(done)
    }
    same! {
        read(handle: SftpHandle, offset: u64, len: u32) -> Data;
        stat(path: SftpString) -> Attrs;
        setstat(path: SftpString, attrs: FileAttributes) -> Status;
        mkdir(path: SftpString, attrs: FileAttributes) -> Status;
        rmdir(path: SftpString) -> Status;
        realpath(path: SftpString) -> Name;
        extended(request: String, data: Vec<u8>) -> Packet;
    }
}
fn names(folder: &Folder, place: &str) -> Vec<String> {
    let mut all: Vec<_> = std::fs::read_dir(folder.at(place)).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
    all.sort();
    all
}
fn mode(path: &str, mode: u32) {
    std::fs::set_permissions(path, std::os::unix::fs::PermissionsExt::from_mode(mode)).unwrap();
}
/// All of them in one order. What became of each, by its place.
fn batch(w: &Window, id: u32, act: &str, items: &[String], to: &str, more: Value) -> (Value, Vec<Value>) {
    let mut order = json!({"do":"files","id":id,"act":act,"items":items,"path":to,"to":to});
    order.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
    assert!(w.order(order));
    let end = w.next("files", |n| n["id"] == id);
    let mut each = vec![Value::Null; items.len()];
    let mut news = lock(&w.watch.news);
    for n in news.extract_if(.., |n| n["event"] == "progress" && n["id"] == id) {
        assert!(n["done"].as_u64() <= n["total"].as_u64(), "{n}");
        if !n["end"].is_null() {
            let at = n["item"].as_u64().unwrap() as usize;
            assert!(each[at].is_null(), "told twice: {n}");
            each[at] = n["end"].clone();
        }
    }
    (end, each)
}

/// One that fails is named, and all others arrive. Not one after the other.
#[test]
fn many_at_once_and_one_that_fails() {
    stage();
    let (seen, folder) = (Arc::new(AtomicUsize::new(0)), Folder::new("far-many"));
    let server = Server::start(Box_::odd(Odd { seen: seen.clone(), ..Default::default() }));
    fill(&folder, "from", 60, 5000);
    mode(&folder.at("from/file 0031"), 0);
    let w = enter(&server, &folder, far(&server, Duration::from_millis(10), None));
    let items: Vec<_> = (0..60).map(|i| folder.at(&format!("from/file {i:04}"))).collect();
    for (id, act, to) in [(1, "download", "down"), (2, "upload", "up")] {
        std::fs::create_dir(folder.at(to)).unwrap();
        seen.store(0, Relaxed);
        let (end, each) = batch(&w, id, act, &items, &folder.at(to), json!({}));
        assert!(end["error"].is_null() && end["files"] == 59 && end["bytes"] == 59 * 5000, "{end}");
        assert_eq!(end["skipped"].as_array().unwrap().len(), 1, "{end}");
        for (i, one) in each.iter().enumerate() {
            let left = one["skipped"].as_array().unwrap();
            assert_eq!((one["files"] == 1, left.is_empty()), (i != 31, i != 31), "{one}");
            assert!(left.iter().all(|why| why.as_str().unwrap().starts_with("file 0031: ")), "{one}");
        }
        assert_eq!(names(&folder, to).len(), 59, "and nothing else is there");
        let read = |place: &str, i: usize| std::fs::read(folder.at(&format!("{place}/file {i:04}"))).unwrap();
        assert!((0..60).filter(|i| *i != 31).all(|i| read("from", i) == read(to, i)));
        let most = seen.load(Relaxed);
        assert!((8..=20).contains(&most), "{act}: {most} at once");
    }
    // The same as one folder, and then away with it. What stays is named.
    std::fs::create_dir_all(folder.at("from/deep/shut")).unwrap();
    std::fs::write(folder.at("from/deep/shut/x"), b"x").unwrap();
    std::fs::write(folder.at("from/deep/y"), b"y").unwrap();
    mode(&folder.at("from/deep/shut"), 0o500);
    let end = w.files(3, json!({"act":"remove","items":[folder.at("up"), folder.at("from"), folder.at("nowhere")]}));
    let why = end["error"].as_str().unwrap();
    assert!(why.starts_with("x: ") || why.starts_with("nowhere: "), "{end}");
    assert!(!Path::new(&folder.at("up")).exists());
    assert_eq!((names(&folder, "from"), names(&folder, "from/deep")), (vec!["deep".to_owned()], vec!["shut".to_owned()]));
    mode(&folder.at("from/deep/shut"), 0o700);
}
/// A server that keeps only one file open, or a few, gets them one at a time.
/// Folders count as well.
#[test]
fn few_open_files() {
    stage();
    for most in [1, 3] {
        let (seen, folder) = (Arc::new(AtomicUsize::new(0)), Folder::new(&format!("far-few-{most}")));
        let server = Server::start(Box_::odd(Odd { most, seen: seen.clone(), ..Default::default() }));
        fill(&folder, "from/a", 30, 3000);
        fill(&folder, "from/b", 30, 3000);
        fill(&folder, "from/b/c", 1, 600_000);
        std::fs::create_dir(folder.at("to")).unwrap();
        std::fs::create_dir(folder.at("back")).unwrap();
        let w = enter(&server, &folder, server.port);
        for (id, act, from, to) in [(1, "upload", "from", "to"), (2, "download", "to/from", "back")] {
            let (end, _) = batch(&w, id, act, &[folder.at(from)], &folder.at(to), json!({}));
            assert!(end["error"].is_null() && end["files"] == 61 && end["skipped"] == json!([]), "{most}: {end}");
        }
        for place in ["a", "b"] {
            equal(&folder, &format!("from/{place}"), &format!("back/from/{place}"), 30);
        }
        equal(&folder, "from/b/c", "back/from/b/c", 1);
        assert_eq!(seen.load(Relaxed), most, "as many as it allows were tried");
        assert!(w.files(3, json!({"act":"remove","items":[folder.at("to/from")]}))["error"].is_null());
        assert!(names(&folder, "to").is_empty());
        // A file it refuses for another reason is still named.
        mode(&folder.at("from/a/file 0003"), 0);
        std::os::unix::fs::symlink("loop", folder.at("from/a/loop")).unwrap();
        let (end, _) = batch(&w, 4, "download", &[folder.at("from/a")], &folder.at("to"), json!({}));
        assert!(end["files"] == 29 && end["skipped"].as_array().unwrap().len() == 2, "{end}");
    }
}
/// The connection goes while many files are on their way. The next try asks
/// nothing, brings what is missing and leaves nothing behind.
#[test]
fn a_break_in_the_middle_of_many() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("far-break"));
    fill(&folder, "from", 300, 20_000);
    fill(&folder, "from/large", 1, 24 << 20);
    let w = enter(&server, &folder, far(&server, LONG, None));
    let mut items: Vec<_> = (0..300).map(|i| folder.at(&format!("from/file {i:04}"))).collect();
    items.insert(100, folder.at("from/large"));
    let (all, mut id) = (300 * 20_000 + (24u64 << 20), 0);
    for (act, to) in [("download", "down"), ("upload", "up")] {
        std::fs::create_dir(folder.at(to)).unwrap();
        let mut moved = 0;
        // Twice by the line, once by the person, who goes on at once.
        for (how, at) in [("reconnect", 50), ("cancel", 101), ("reconnect", 150)] {
            id += 1;
            assert!(w.order(json!({"do":"files","id":id,"act":act,"items":items,"path":folder.at(to),"to":folder.at(to),"again":id % 4 != 1})));
            w.next("progress", |n| n["id"] == id && n["item"].as_u64() >= Some(at) && n["done"].as_u64() > Some(0));
            assert!(w.order(if how == "cancel" { json!({"do":"files","id":id,"act":"cancel"}) } else { json!({"do":how}) }));
            let end = w.next("files", |n| n["id"] == id);
            assert!(!end["error"].is_null(), "too late to stop it: {end}");
            if how == "reconnect" {
                w.state("ready");
            }
            let ends = lock(&w.watch.news);
            moved += ends.iter().filter(|n| n["id"] == id && !n["end"].is_null()).map(|n| n["end"]["moved"].as_u64().unwrap()).sum::<u64>();
        }
        assert!(moved > 0, "some were complete");
        id += 1;
        let (end, each) = batch(&w, id, act, &items, &folder.at(to), json!({"again":true}));
        assert!(end["error"].is_null() && end["skipped"] == json!([]) && end["bytes"] == all, "{end}");
        assert!(end["moved"].as_u64().unwrap() <= all - moved, "{end}, {moved} before");
        assert!(each.iter().all(|one| one["error"].is_null() && one["skipped"] == json!([])));
        equal(&folder, "from", to, 300);
        equal(&folder, "from/large", &format!("{to}/large"), 1);
        assert_eq!(names(&folder, to).len(), 301, "{:?}", names(&folder, to).iter().filter(|n| n.starts_with('.')).collect::<Vec<_>>());
        assert_eq!(names(&folder, &format!("{to}/large")).len(), 1);
        assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "question"));
    }
}
/// Questions come one at a time and in the order of the files, however many
/// are on their way. Two with the same name count as well.
#[test]
fn questions_keep_their_order() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("far-questions"));
    let w = enter(&server, &folder, far(&server, Duration::from_millis(10), None));
    fill(&folder, "from", 40, 3000);
    fill(&folder, "other", 3, 2000);
    std::fs::rename(folder.at("other/file 0002"), folder.at("other/FILE 0002")).unwrap();
    let mut items: Vec<_> = (0..40).map(|i| folder.at(&format!("from/file {i:04}"))).collect();
    items.insert(1, folder.at("other/file 0000"));
    items.push(folder.at("other/FILE 0002"));
    for (id, act, to) in [(1, "download", "down"), (2, "upload", "up")] {
        std::fs::create_dir(folder.at(to)).unwrap();
        for i in [7, 8, 30] {
            std::fs::write(folder.at(&format!("{to}/file {i:04}")), format!("old {i}")).unwrap();
        }
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":items,"path":folder.at(to),"to":folder.at(to)})));
        // The last two are asked about once the others with these names are there.
        for (name, item, size, choice) in
            [("file 0007", 8, 5, "replace"), ("file 0008", 9, 5, "skip"), ("file 0030", 31, 6, "keep"), ("file 0000", 1, 3000, "keep"), ("FILE 0002", 41, 3000, "replace")]
        {
            // The disk of a Mac takes both for one name, others do not.
            if name == "FILE 0002" && !Path::new(&folder.at("FROM")).exists() {
                break;
            }
            let q = w.question("exists");
            assert_eq!((q["name"].as_str(), q["item"].as_u64(), q["old"]["size"].as_u64()), (Some(name), Some(item), Some(size)), "{q}");
            thread::sleep(Duration::from_millis(120));
            assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "question" || n["event"] == "files"), "one at a time");
            w.answer(&q, json!({"choice":choice,"all":false}));
        }
        let end = w.next("files", |n| n["id"] == id);
        assert!(end["error"].is_null() && end["files"] == 41 && end["skipped"] == json!(["file 0008: already there"]), "{end}");
        let read = |name: &str| std::fs::read(folder.at(name)).unwrap();
        let there = |name: &str| read(&format!("{to}/{name}"));
        assert!(there("file 0007") == read("from/file 0007") && there("file 0008") == b"old 8" && there("file 0030") == b"old 30");
        assert!(there("file 0030 (2)") == read("from/file 0030") && there("file 0000 (2)") == read("other/file 0000"));
        assert!(there("file 0000") == read("from/file 0000") && there("FILE 0002") == read("other/FILE 0002"));
        lock(&w.watch.news).retain(|n| n["event"] != "progress");
    }
}
/// An address where nobody answers does not hold up the next one.
#[tokio::test]
async fn the_next_address_at_once() {
    let four = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let port = four.local_addr().unwrap().port();
    let begun = Clock::now();
    dial("localhost", port).await.unwrap();
    assert!(begun.elapsed() < Duration::from_millis(200), "{:?}", begun.elapsed());
    drop(four);
    let why = dial("localhost", port).await.unwrap_err();
    assert_eq!(why.kind(), io::ErrorKind::ConnectionRefused);
}

fn odd(name: &str, odd: Odd) -> (Server, Folder, Window) {
    stage();
    let (server, folder) = (Server::start(Box_::odd(odd)), Folder::new(name));
    let w = enter(&server, &folder, server.port);
    (server, folder, w)
}
fn all(place: &str, folder: &Folder, files: usize) -> Vec<String> {
    (0..files).map(|i| folder.at(&format!("{place}/file {i:04}"))).collect()
}
fn hidden(folder: &Folder, place: &str) -> Vec<String> {
    names(folder, place).into_iter().filter(|n| n.starts_with('.')).collect()
}
/// When the line goes, only what is really there is told as complete.
#[test]
fn a_lost_line_completes_nothing() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("far-lost"));
    fill(&folder, "from", 60, 20_000);
    let cut = Arc::new(AtomicBool::new(false));
    let w = enter(&server, &folder, far_until(&server, LONG, None, cut.clone()));
    for (id, act, wait) in [(1, "upload", 150), (2, "upload", 230), (3, "download", 100), (4, "download", 160)] {
        let to = folder.at(&format!("to {id}"));
        std::fs::create_dir(&to).unwrap();
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":all("from", &folder, 60),"path":to,"to":to})));
        thread::sleep(Duration::from_millis(wait));
        cut.store(true, Relaxed);
        let end = w.next("files", |n| n["id"] == id);
        assert!(!end["error"].is_null(), "too late to cut it: {end}");
        cut.store(false, Relaxed);
        w.state("ready");
        let news = lock(&w.watch.news);
        let ended: Vec<_> = news.iter().filter(|n| n["id"] == id && !n["end"].is_null()).collect();
        for n in &ended {
            assert!(n["end"]["files"] == 1 && n["end"]["skipped"] == json!([]), "{n}");
            let name = format!("file {:04}", n["item"].as_u64().unwrap());
            assert!(std::fs::read(format!("{to}/{name}")).ok() == std::fs::read(folder.at(&format!("from/{name}"))).ok(), "{act}: {name} is told as complete");
        }
    }
}
/// Whenever a copy that replaces is stopped, each file is the old or the new one.
#[test]
fn stopping_never_leaves_half() {
    let slow = Duration::from_millis(8);
    for (name, how) in [("aside", Odd { plain: true, slow, ..Default::default() }), ("in-place", Odd { foreign: true, slow: slow / 4, ..Default::default() })] {
        let (_server, folder, w) = odd(&format!("far-stop-{name}"), how);
        fill(&folder, "from", 16, 70_000);
        std::fs::create_dir(folder.at("to")).unwrap();
        for id in 1..=10u32 {
            for i in 0..16 {
                std::fs::write(folder.at(&format!("to/file {i:04}")), format!("old {i}")).unwrap();
            }
            assert!(w.order(json!({"do":"files","id":id,"act":"upload","items":all("from", &folder, 16),"path":folder.at("to"),"rule":"replace"})));
            thread::sleep(Duration::from_millis(u64::from(id) * 25));
            assert!(w.order(json!({"do":"files","id":id,"act":"cancel"})));
            w.next("files", |n| n["id"] == id);
            for i in 0..16 {
                let read = |place: &str| std::fs::read(folder.at(&format!("{place}/file {i:04}"))).unwrap_or_default();
                let (there, new) = (read("to"), read("from"));
                assert!(there == new || there == format!("old {i}").as_bytes(), "{name}, try {id}: file {i} has {} bytes", there.len());
            }
            assert!(hidden(&folder, "to").is_empty(), "{:?}", hidden(&folder, "to"));
        }
    }
    // Neither goes where the server refuses the new name.
    let (_server, folder, w) = odd("far-stuck", Odd { plain: true, stuck: true, ..Default::default() });
    fill(&folder, "from", 1, 1000);
    std::fs::create_dir(folder.at("to")).unwrap();
    std::fs::write(folder.at("to/file 0000"), "old").unwrap();
    let end = batch(&w, 1, "upload", &all("from", &folder, 1), &folder.at("to"), json!({"rule":"replace"})).0;
    assert!(end["files"] == 0 && end["skipped"].as_array().unwrap().len() == 1, "{end}");
    assert_eq!(std::fs::read(folder.at("to/file 0000")).unwrap(), b"old");
}
/// Lists that tell of a link what it leads to lead nobody through it.
#[test]
fn links_that_look_like_folders() {
    let (_server, folder, w) = odd("far-follow", Odd { follows: true, ..Default::default() });
    fill(&folder, "precious", 5, 100);
    fill(&folder, "old/deep", 5, 100);
    for (to, at) in [("../precious", "old/precious"), ("..", "old/deep/up"), ("../precious/file 0001", "old/one")] {
        std::os::unix::fs::symlink(to, folder.at(at)).unwrap();
    }
    std::fs::create_dir(folder.at("to")).unwrap();
    let end = batch(&w, 1, "download", &[folder.at("old")], &folder.at("to"), json!({})).0;
    assert_eq!((end["files"].as_u64(), end["skipped"].as_array().unwrap().len()), (Some(6), 2), "{end}");
    let end = w.files(2, json!({"act":"remove","items":[folder.at("old")]}));
    assert!(end["error"].is_null() && !Path::new(&folder.at("old")).exists(), "{end}");
    assert_eq!(names(&folder, "precious").len(), 5, "what a link leads to stays");
}
/// A file that grows faster than it is sent ends at the size it had.
#[test]
fn a_growing_file_ends() {
    let (server, folder, _w) = odd("far-grow", Odd::default());
    fill(&folder, "from", 1, 300_000);
    std::fs::create_dir(folder.at("to")).unwrap();
    let w = enter_again(&server, &folder, far(&server, Duration::from_millis(5), Some(2_000_000)));
    let (from, stop) = (folder.at("from/file 0000"), Arc::new(AtomicBool::new(false)));
    let (at, over) = (from.clone(), stop.clone());
    let grows = thread::spawn(move || {
        let mut log = std::fs::File::options().append(true).open(at).unwrap();
        while !over.load(Relaxed) && log.metadata().unwrap().len() < 60_000_000 {
            std::io::Write::write_all(&mut log, &[7; 40_000]).unwrap();
            thread::sleep(Duration::from_millis(4));
        }
    });
    let begun = std::fs::metadata(&from).unwrap().len();
    let end = batch(&w, 1, "upload", &[from], &folder.at("to"), json!({})).0;
    stop.store(true, Relaxed);
    grows.join().unwrap();
    let there = std::fs::read(folder.at("to/file 0000")).unwrap();
    assert!(end["files"] == 1 && there.len() as u64 >= begun && there.len() < 3_000_000, "{end}: {} bytes", there.len());
    assert!(there[..300_000] == std::fs::read(folder.at("from/file 0000")).unwrap()[..300_000]);
}
/// Two windows copy the same file to the same place, and one of them stops.
#[test]
fn the_same_copy_twice() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("far-twice"));
    fill(&folder, "from", 1, 12 << 20);
    let port = far(&server, Duration::from_millis(4), Some(40_000_000));
    let (one, two) = (enter(&server, &folder, port), enter_again(&server, &folder, port));
    for (id, act) in [(1, "download"), (2, "upload")] {
        let to = folder.at(&format!("to {id}"));
        std::fs::create_dir(&to).unwrap();
        let order = json!({"do":"files","id":id,"act":act,"items":all("from", &folder, 1),"path":to,"to":to,"rule":"skip"});
        assert!(one.order(order.clone()));
        thread::sleep(Duration::from_millis(40));
        assert!(two.order(order));
        thread::sleep(Duration::from_millis(80));
        assert!(two.order(json!({"do":"files","id":id,"act":"cancel"})));
        two.next("files", |n| n["id"] == id);
        let end = one.next("files", |n| n["id"] == id);
        assert!(end["files"] == 1 && end["skipped"] == json!([]), "{end}");
        assert!(std::fs::read(format!("{to}/file 0000")).unwrap() == std::fs::read(folder.at("from/file 0000")).unwrap(), "{act}");
        assert_eq!(std::fs::read_dir(&to).unwrap().count(), 1);
    }
}
/// A server whose rename replaces is not asked to while something is there.
#[test]
fn a_rename_that_replaces() {
    let (_server, folder, w) = odd("far-replace", Odd { plain: true, replaces: true, ..Default::default() });
    // The disk of a Mac takes both for one name. Others have two files then.
    std::fs::create_dir_all(folder.at("from/box")).unwrap();
    let one = Path::new(&folder.at("FROM")).exists();
    std::fs::create_dir_all(folder.at("to/box")).unwrap();
    std::fs::write(folder.at("from/box/report.txt"), "new").unwrap();
    std::fs::write(folder.at("to/box/Report.TXT"), "precious").unwrap();
    assert!(w.order(json!({"do":"files","id":1,"act":"upload","items":[folder.at("from/box")],"path":folder.at("to")})));
    if one {
        let q = w.question("exists");
        assert_eq!((q["own"].as_bool(), q["old"]["size"].as_u64()), (Some(true), Some(8)), "{q}");
        w.answer(&q, json!({"choice":"skip"}));
    }
    w.next("files", |n| n["id"] == 1);
    assert_eq!(std::fs::read(folder.at("to/box/Report.TXT")).unwrap(), b"precious");
    assert!(hidden(&folder, "to/box").is_empty());
}
/// The answer for all of them names what one of them ran into.
#[test]
fn an_item_that_ends_early_is_named() {
    let (_server, folder, w) = odd("far-named", Odd::default());
    fill(&folder, "from/box", 3, 10);
    fill(&folder, "from", 205, 10);
    std::fs::create_dir(folder.at("to")).unwrap();
    std::fs::write(folder.at("to/box"), "in the way").unwrap();
    let (end, each) = batch(&w, 1, "download", &[folder.at("from/box"), folder.at("from/file 0001")], &folder.at("to"), json!({}));
    assert!(end["files"] == 1 && end["skipped"][0].as_str().unwrap().starts_with("box: ") && end["left"] == 1, "{end}");
    assert!(each[0]["error"].is_string() && each[1]["error"].is_null());
    // More than can be named are still counted.
    (0..205).for_each(|i| mode(&folder.at(&format!("from/file {i:04}")), 0));
    let end = batch(&w, 2, "upload", &[folder.at("from")], &folder.at("to"), json!({})).0;
    assert_eq!((end["left"].as_u64(), end["skipped"].as_array().unwrap().len()), (Some(205), 200));
    // A place without a name of its own.
    let end = batch(&w, 3, "upload", &["/tmp/..".into()], &folder.at("to"), json!({})).0;
    assert!(end["files"] == 0 && end["left"] == 1, "{end}");
}
/// What does not fit takes no room from the others, and nothing from what it
/// was to replace.
#[test]
fn a_full_disk() {
    // Enough for a part that would be worth another try.
    let room = Arc::new(AtomicUsize::new(6_000_000));
    let (_server, folder, w) = odd("far-full", Odd { room: Some(room.clone()), ..Default::default() });
    fill(&folder, "from", 100, 5000);
    fill(&folder, "from/large", 1, 9 << 20);
    std::fs::create_dir(folder.at("to")).unwrap();
    let mut items = all("from", &folder, 100);
    items.insert(0, folder.at("from/large"));
    let (end, _) = batch(&w, 1, "upload", &items, &folder.at("to"), json!({}));
    assert!(end["skipped"].as_array().unwrap().iter().any(|s| s.as_str().unwrap().starts_with("file 0000: ")), "{end}");
    assert!(names(&folder, "to/large").is_empty(), "{:?}", names(&folder, "to/large"));
    let again = batch(&w, 2, "upload", &items[1..], &folder.at("to"), json!({"again":true})).0;
    assert!(again["skipped"] == json!([]) && names(&folder, "to").len() == 101, "{again}");
    // Replacing with something that does not fit.
    std::fs::write(folder.at("to/large/file 0000"), "old").unwrap();
    room.store(4000, Relaxed);
    let end = batch(&w, 3, "upload", &[folder.at("from/large/file 0000")], &folder.at("to/large"), json!({"rule":"replace"})).0;
    assert!(end["files"] == 0 && std::fs::read(folder.at("to/large/file 0000")).unwrap() == b"old", "{end}");
}
/// An answer for all the others does not count for what this copy brought.
#[test]
fn names_that_become_one() {
    let (_server, folder, w) = odd("far-names", Odd::default());
    for (at, text) in [("a/Makefile", "one"), ("b/makefile", "two")] {
        std::fs::create_dir_all(Path::new(&folder.at(at)).parent().unwrap()).unwrap();
        std::fs::write(folder.at(at), text).unwrap();
        let file = std::fs::File::options().write(true).open(folder.at(at)).unwrap();
        file.set_modified(std::time::UNIX_EPOCH + Duration::from_secs(1_700_000_000)).unwrap();
    }
    if !Path::new(&folder.at("A")).exists() {
        return; // Two files there, and nothing to ask.
    }
    for (id, act, again) in [(1, "upload", false), (2, "upload", true), (3, "download", false), (4, "download", true)] {
        let to = folder.at(if id < 3 { "up" } else { "down" });
        let _ = std::fs::create_dir(&to);
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":[folder.at("a/Makefile"), folder.at("b/makefile")],"path":to,"to":to,"rule":"replace","again":again})));
        let q = w.question("exists");
        assert_eq!((q["item"].as_u64(), q["own"].as_bool(), q["from"].as_str()), (Some(1), Some(true), Some(&*folder.at("b/makefile"))), "{q}");
        w.answer(&q, json!({"choice":"skip"}));
        assert_eq!(w.next("files", |n| n["id"] == id)["skipped"], json!(["makefile: already there"]));
        assert_eq!(std::fs::read(format!("{to}/Makefile")).unwrap(), b"one");
    }
}
/// Unfinished copies are no files, a link that leads nowhere is something, and
/// closing a window in the middle leaves nothing behind.
#[test]
fn nothing_odd_is_left() {
    let slow = Duration::from_millis(3);
    let (server, folder, w) = odd("far-left", Odd { slow, ..Default::default() });
    fill(&folder, "from", 40, 60_000);
    std::fs::write(folder.at("from/.x.0123456789abcdef-4-9.fluxpart"), "half").unwrap();
    std::fs::write(folder.at("from/.notes.fluxpart"), "a file of the person").unwrap();
    for place in ["up", "down", "links", "closed"] {
        std::fs::create_dir(folder.at(place)).unwrap();
    }
    for (id, act, to) in [(1, "upload", "up"), (2, "download", "down")] {
        let end = batch(&w, id, act, &[folder.at("from")], &folder.at(to), json!({})).0;
        assert!(end["files"] == 41 && hidden(&folder, &format!("{to}/from")) == [".notes.fluxpart"], "{end}");
    }
    std::os::unix::fs::symlink("nowhere", folder.at("links/file 0000")).unwrap();
    let end = batch(&w, 3, "upload", &all("from", &folder, 1), &folder.at("links"), json!({"rule":"skip"})).0;
    assert!(end["skipped"] == json!(["file 0000: already there"]) && Path::new(&folder.at("links/file 0000")).is_symlink(), "{end}");
    let other = enter_again(&server, &folder, server.port);
    assert!(other.order(json!({"do":"files","id":1,"act":"upload","items":all("from", &folder, 40),"path":folder.at("closed")})));
    thread::sleep(Duration::from_millis(60));
    drop(other);
    assert!(names(&folder, "closed").len() < 40, "too late to close it");
    assert!(hidden(&folder, "closed").is_empty(), "{:?}", hidden(&folder, "closed"));
}
/// "Stopped" is said once that is true, also where a file has to be finished.
#[test]
fn stopped_once_it_is_said() {
    let (_server, folder, w) = odd("far-said", Odd { foreign: true, slow: Duration::from_millis(80), ..Default::default() });
    fill(&folder, "from", 1, 2_000_000);
    std::fs::create_dir(folder.at("to")).unwrap();
    std::fs::write(folder.at("to/file 0000"), "old").unwrap();
    assert!(w.order(json!({"do":"files","id":1,"act":"upload","items":all("from", &folder, 1),"path":folder.at("to"),"rule":"replace"})));
    w.next("progress", |n| n["inPlace"] == 1 && n["done"].as_u64() > Some(0));
    assert!(w.order(json!({"do":"files","id":1,"act":"cancel"})));
    assert_eq!(w.next("files", |n| n["id"] == 1)["stopped"], true);
    let (there, new) = (std::fs::read(folder.at("to/file 0000")).unwrap(), std::fs::read(folder.at("from/file 0000")).unwrap());
    assert!(there == new, "{} of {} bytes when it is said", there.len(), new.len());
    w.next("progress", |n| n["inPlace"] == 0 && n["done"] == 2_000_000);
}
/// The line breaks while a file has two names. The old one gets its name and
/// its rights back and is asked about as before. What only looks like it stays.
#[test]
fn a_break_while_replacing() {
    stage();
    let left = [("left", "-old", "skip"), ("anew", "-old", "skip"), ("changed", "-old", "skip")];
    for (name, end, rule) in [("between", "-old", "replace"), ("after", "/file 0000", "replace")].into_iter().chain(left) {
        let cut = Arc::new(AtomicBool::new(false));
        let server = Server::start(Box_::odd(Odd { plain: true, cut: Some((end, cut.clone(), Default::default())), ..Default::default() }));
        let folder = Folder::new(&format!("far-names-{name}"));
        fill(&folder, "from", 1, 30_000);
        std::fs::create_dir(folder.at("to")).unwrap();
        let target = folder.at("to/file 0000");
        std::fs::write(&target, "old").unwrap();
        mode(&target, 0o600);
        std::fs::write(folder.at("to/.file 0000.0123456789abcdef-old"), "of the person").unwrap();
        let w = enter(&server, &folder, far_until(&server, Duration::ZERO, None, cut.clone()));
        assert!(w.order(json!({"do":"files","id":1,"act":"upload","items":all("from", &folder, 1),"path":folder.at("to"),"rule":"replace"})));
        assert!(!w.next("files", |n| n["id"] == 1)["error"].is_null());
        assert_eq!((Path::new(&target).exists(), names(&folder, "to").iter().filter(|n| n.ends_with("-old")).count()), (name == "after", 2), "{name}");
        let note = w.next("note", |n| n["text"].as_str().unwrap().contains("-old"))["text"].as_str().unwrap().to_owned();
        assert!(note.contains("file 0000") && !note.contains("refused"), "{note}");
        cut.store(false, Relaxed);
        w.state("ready");
        // It goes on, or another copy brings the same file. Or that one is not
        // the same anymore.
        let more = if name == "anew" { json!({"batch":2,"rule":rule}) } else { json!({"again":true,"rule":rule}) };
        if name == "changed" {
            fill(&folder, "from", 1, 40_000);
        }
        let end = batch(&w, 2, "upload", &all("from", &folder, 1), &folder.at("to"), more).0;
        assert!(end["error"].is_null() && end["skipped"].as_array().unwrap().len() == usize::from(rule == "skip"), "{name}: {end}");
        let there = std::fs::read(&target).unwrap();
        assert!(if rule == "skip" { there == b"old" } else { there == std::fs::read(folder.at("from/file 0000")).unwrap() }, "{name}");
        let rights = std::os::unix::fs::PermissionsExt::mode(&std::fs::metadata(&target).unwrap().permissions()) & 0o777;
        // The first copy could still come back for what waits there of it.
        let left = usize::from(name == "anew" || name == "changed");
        assert_eq!((rights, names(&folder, "to").len()), (0o600, 2 + left), "{name}: {:?}", names(&folder, "to"));
    }
}
/// The line goes before anyone hears that a file has its name. Another one of
/// the same size and time can be there once the copy goes on, and stays only if
/// all of it is the same.
#[test]
fn a_name_without_an_answer() {
    stage();
    for swapped in [false, true] {
        let cut = Arc::new(AtomicBool::new(false));
        let server = Server::start(Box_::odd(Odd { plain: true, cut: Some(("/file 0000", cut.clone(), Default::default())), ..Default::default() }));
        let folder = Folder::new(&format!("far-unheard-{swapped}"));
        fill(&folder, "from", 1, 400_000);
        std::fs::create_dir(folder.at("to")).unwrap();
        let (from, target) = (folder.at("from/file 0000"), folder.at("to/file 0000"));
        let w = enter(&server, &folder, far_until(&server, Duration::ZERO, None, cut.clone()));
        assert!(w.order(json!({"do":"files","id":1,"act":"upload","items":all("from", &folder, 1),"path":folder.at("to"),"rule":"replace"})));
        assert!(!w.next("files", |n| n["id"] == 1)["error"].is_null());
        let new = std::fs::read(&from).unwrap();
        assert_eq!(std::fs::read(&target).unwrap(), new, "it has its name");
        if swapped {
            let time = std::fs::metadata(&target).unwrap().modified().unwrap();
            let mut other = new.clone();
            other[250_000] ^= 1;
            std::fs::write(&target, other).unwrap();
            std::fs::File::options().write(true).open(&target).unwrap().set_modified(time).unwrap();
        }
        cut.store(false, Relaxed);
        w.state("ready");
        let end = batch(&w, 2, "upload", &all("from", &folder, 1), &folder.at("to"), json!({"again":true,"rule":"replace"})).0;
        assert!(end["error"].is_null() && end["skipped"].as_array().unwrap().is_empty(), "{swapped}: {end}");
        assert!(std::fs::read(&target).unwrap() == new, "another file counts as this one");
        // What is there already does not go over the line again.
        assert_eq!(end["moved"].as_u64().unwrap() == 0, !swapped, "{end}");
    }
}
/// What such a break left of a copy long ago stays what it is and is named. It
/// never becomes the file that is there.
#[test]
fn an_old_one_from_long_ago() {
    stage();
    for rule in ["skip", "keep"] {
        let cut = Arc::new(AtomicBool::new(false));
        let server = Server::start(Box_::odd(Odd { plain: true, cut: Some(("/file 0000", cut.clone(), Default::default())), ..Default::default() }));
        let folder = Folder::new(&format!("far-ago-{rule}"));
        fill(&folder, "from", 1, 30_000);
        std::fs::create_dir(folder.at("to")).unwrap();
        let target = folder.at("to/file 0000");
        std::fs::write(&target, "old").unwrap();
        let w = enter(&server, &folder, far_until(&server, Duration::ZERO, None, cut.clone()));
        let copy = |id: u32, rule: &str| json!({"do":"files","id":id,"act":"upload","items":all("from", &folder, 1),"path":folder.at("to"),"rule":rule,"batch":id});
        assert!(w.order(copy(1, "replace")));
        assert!(!w.next("files", |n| n["id"] == 1)["error"].is_null());
        cut.store(false, Relaxed);
        w.state("ready");
        let old = format!("to/{}", hidden(&folder, "to").first().expect("an old one"));
        // Nobody goes on with that copy, and the file is deleted.
        std::fs::remove_file(&target).unwrap();
        if rule == "keep" {
            // As long as only some of the new one waits there, it says nothing.
            let (from, begun) = (folder.at("from/file 0000"), std::time::SystemTime::UNIX_EPOCH);
            let info = std::fs::metadata(&from).unwrap();
            let time = info.modified().unwrap().duration_since(begun).unwrap().as_secs() as u32;
            let part = files::part("file 0000", &from, info.len(), time).0;
            std::fs::write(folder.at(&format!("to/{part}")), "some").unwrap();
        }
        for (id, brings) in [(2, 1), (3, if rule == "keep" { 1 } else { 0 })] {
            assert!(w.order(copy(id, rule)));
            let end = w.next("files", |n| n["id"] == id);
            assert!(end["error"].is_null() && end["files"] == brings, "{rule}, {id}: {end}");
            assert!(std::fs::read(&target).unwrap() == std::fs::read(folder.at("from/file 0000")).unwrap(), "{rule}, {id}");
            assert_eq!(std::fs::read(folder.at(&old)).unwrap(), b"old");
            let note = w.next("note", |n| n["text"].as_str().unwrap().contains("left alone"));
            assert!(note["text"].as_str().unwrap().contains(&folder.at(&old)), "{note}");
        }
        assert_eq!(names(&folder, "to").len(), if rule == "keep" { 3 } else { 2 });
    }
}
/// The window closes while files are replaced that need two steps for it. What
/// began comes to its end, and nothing else begins, so all have their names.
#[test]
fn closing_while_replacing() {
    for begun in [false, true] {
        let (_server, folder, w) = odd(&format!("far-close-{begun}"), Odd { plain: true, slow: Duration::from_millis(80), ..Default::default() });
        fill(&folder, "from", 24, 1000);
        fill(&folder, "to", 24, 10);
        let complete = |name: &String| std::fs::metadata(folder.at(&format!("to/{name}"))).is_ok_and(|m| m.len() == 1000);
        assert!(w.order(json!({"do":"files","id":1,"act":"upload","items":all("from", &folder, 24),"path":folder.at("to"),"rule":"replace"})));
        let end = Clock::now() + Duration::from_secs(15);
        // Either all of the first ones are there but for their names, or one of
        // them has made room already.
        while match begun {
            false => hidden(&folder, "to").iter().filter(|n| complete(n)).count() < 16,
            true => !hidden(&folder, "to").iter().any(|n| n.ends_with("-old")),
        } {
            assert!(Clock::now() < end, "nothing is replaced");
            thread::sleep(Duration::from_millis(5));
        }
        let since = Clock::now();
        drop(w);
        let there: Vec<_> = (0..24).map(|i| format!("file {i:04}")).collect();
        assert_eq!(names(&folder, "to"), there, "{begun}, after {:?}", since.elapsed());
        let new = there.iter().filter(|n| complete(n)).count();
        assert_eq!(new > 0, begun, "{new} were replaced");
    }
}
/// Files of the same size and time can still be others, such as those of two
/// packages. A copy that goes on passes only those it brought itself.
#[test]
fn going_on_passes_only_its_own() {
    const SIZE: usize = 4000;
    stage();
    let (server, folder, cut) = (Server::start(Default::default()), Folder::new("far-equal"), Arc::new(AtomicBool::new(false)));
    let w = enter(&server, &folder, far_until(&server, LONG, None, cut.clone()));
    let (items, mut id) = (all("from", &folder, 200), 0);
    let write = |what: &str| {
        std::fs::create_dir_all(folder.at("from")).unwrap();
        for path in &items {
            std::fs::write(path, what.repeat(SIZE)).unwrap();
            let time = std::time::SystemTime::UNIX_EPOCH + Duration::from_secs(499_162_500);
            std::fs::File::options().write(true).open(path).unwrap().set_modified(time).unwrap();
        }
    };
    for (act, to) in [("download", "down"), ("upload", "up")] {
        std::fs::create_dir(folder.at(to)).unwrap();
        // A copy before these brought all of them.
        id += 1;
        write("1");
        let end = batch(&w, id, act, &items, &folder.at(to), json!({"batch":id})).0;
        assert_eq!(end["files"], 200, "{act}: {end}");
        for (how, what) in [("break", "2"), ("stop", "3")] {
            id += 1;
            write(what);
            let more = json!({"batch":id,"rule":"replace"});
            let mut order = json!({"do":"files","id":id,"act":act,"items":items,"path":folder.at(to),"to":folder.at(to)});
            order.as_object_mut().unwrap().extend(more.as_object().unwrap().clone());
            assert!(w.order(order));
            w.next("progress", |n| n["id"] == id && n["item"].as_u64() >= Some(90) && !n["end"].is_null());
            if how == "break" {
                cut.store(true, Relaxed);
            } else {
                assert!(w.order(json!({"do":"files","id":id,"act":"cancel"})));
            }
            let end = w.next("files", |n| n["id"] == id);
            assert!(!end["error"].is_null(), "too late for that: {end}");
            if how == "break" {
                cut.store(false, Relaxed);
                w.state("ready");
            }
            let told = lock(&w.watch.news).iter().filter(|n| n["id"] == id && n["end"]["moved"] == SIZE).count();
            let mut more = more;
            more["again"] = json!(true);
            id += 1;
            let end = batch(&w, id, act, &items, &folder.at(to), more).0;
            assert!(end["bytes"] == 200 * SIZE && end["skipped"] == json!([]), "{act}, {how}: {end}");
            let old = all(to, &folder, 200).iter().filter(|path| std::fs::read(path).unwrap() != what.repeat(SIZE).as_bytes()).count();
            assert_eq!(old, 0, "{act}, {how}: so many are still the old ones");
            // And what it said is there does not come once more.
            assert!(told > 50 && end["moved"].as_u64().unwrap() <= ((200 - told) * SIZE) as u64, "{act}, {how}: {told} before, {end}");
        }
        assert_eq!(names(&folder, to).len(), 200);
    }
}
/// The disk here stands still while a file is written over the old one. Nobody
/// waits for that without end, and it is told, also after a stop.
#[test]
fn a_disk_that_hangs() {
    let swap = Arc::new(Mutex::new(None));
    let (_server, folder, w) = odd("far-hang", Odd { foreign: true, swap: swap.clone(), ..Default::default() });
    fill(&folder, "from", 1, 30_000);
    fill(&folder, "to", 1, 10);
    let (from, pipe) = (folder.at("from/file 0000"), folder.at("pipe"));
    let data = std::fs::read(&from).unwrap();
    for (id, stops) in [(1, false), (2, true)] {
        // From a pipe that nobody writes to, nothing ever comes.
        let name = std::ffi::CString::new(pipe.as_str()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(name.as_ptr(), 0o600) }, 0);
        let hang = std::fs::File::options().read(true).write(true).open(&pipe).unwrap();
        *lock(&swap) = Some((pipe.clone(), from.clone()));
        assert!(w.order(json!({"do":"files","id":id,"act":"upload","items":all("from", &folder, 1),"path":folder.at("to"),"rule":"replace","batch":id})));
        w.next("progress", |n| n["id"] == id && n["inPlace"] == 1);
        if stops {
            assert!(w.order(json!({"do":"files","id":id,"act":"cancel"})));
            // Folders can be looked into meanwhile.
            w.files(id + 20, json!({"act":"list","path":folder.at("to")}));
            assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "files" && n["id"] == id), "that waited for the disk here");
        }
        let end = w.next("files", |n| n["id"] == id);
        let why = if stops { &end["error"] } else { &end["skipped"][0] };
        assert!(why.as_str().is_some_and(|why| why.starts_with("file 0000: Nothing moved for a minute")), "{end}");
        assert_eq!(end["stopped"] == true, stops);
        if stops {
            assert_eq!(w.next("progress", |n| n["id"] == id && !n["end"].is_null())["end"]["error"], *why);
        }
        // Once it works again, so does the copy.
        drop(hang);
        std::fs::remove_file(&from).unwrap();
        std::fs::write(&from, &data).unwrap();
        let end = batch(&w, id + 10, "upload", &all("from", &folder, 1), &folder.at("to"), json!({"again":true,"rule":"replace","batch":id})).0;
        assert!(end["files"] == 1 && end["skipped"] == json!([]), "{end}");
        equal(&folder, "from", "to", 1);
    }
}
/// A server that cannot tell a link from what it leads to. Its lists are
/// enough for copies, but not to delete what they name.
#[test]
fn a_server_without_lstat() {
    let (_server, folder, w) = odd("far-lstat", Odd { no_lstat: true, plain: true, ..Default::default() });
    fill(&folder, "from/deep/er", 3, 100);
    fill(&folder, "from", 2, 100);
    for (id, act, to) in [(1, "download", "down"), (2, "upload", "up")] {
        std::fs::create_dir(folder.at(to)).unwrap();
        let end = batch(&w, id, act, &[folder.at("from")], &folder.at(to), json!({})).0;
        assert!(end["files"] == 5 && end["skipped"] == json!([]), "{act}: {end}");
        equal(&folder, "from/deep/er", &format!("{to}/from/deep/er"), 3);
    }
    let end = w.files(3, json!({"act":"remove","items":[folder.at("up/from")]}));
    assert!(end["error"].as_str().unwrap().starts_with("from: "), "{end}");
    equal(&folder, "from/deep/er", "up/from/deep/er", 3);
}
/// One answer is enough for all the names that this copy took itself, and an
/// agent that answers each by itself gets each.
#[test]
fn one_answer_for_names_that_become_one() {
    let (_server, folder, w) = odd("far-same", Odd::default());
    for (at, i) in (0..3).flat_map(|i| [(format!("a/NAME{i}"), i), (format!("b/name{i}"), i)]) {
        std::fs::create_dir_all(Path::new(&folder.at(&at)).parent().unwrap()).unwrap();
        std::fs::write(folder.at(&at), format!("{at} {i}")).unwrap();
    }
    if !Path::new(&folder.at("A")).exists() {
        return; // Two files there, and nothing to ask.
    }
    let items: Vec<_> = ["a/NAME", "b/name"].iter().flat_map(|at| (0..3).map(move |i| format!("{at}{i}"))).map(|at| folder.at(&at)).collect();
    for (id, act, all) in [(1, "upload", true), (2, "download", true), (3, "upload", false)] {
        let to = folder.at(&format!("to {id}"));
        std::fs::create_dir(&to).unwrap();
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":items,"path":to,"to":to,"rule":"replace"})));
        for _ in 0..if all { 1 } else { 3 } {
            let q = w.question("exists");
            assert_eq!(q["own"], true);
            w.answer(&q, json!({"choice":"keep","all":all}));
        }
        let end = w.next("files", |n| n["id"] == id);
        assert!(end["files"] == 6 && end["skipped"] == json!([]), "{end}");
        assert_eq!(std::fs::read_dir(&to).unwrap().count(), 6);
        assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "question"));
    }
}
