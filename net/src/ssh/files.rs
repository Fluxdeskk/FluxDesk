//! Files of the other computer over SFTP: a list to look through and copies
//! in both directions. A copy arrives under a name of its own and takes the
//! right one once it is complete. Names from the server are not trusted.
use super::{Client, Shared, Value, json, lock, number, text};
use futures_util::{StreamExt, stream::FuturesOrdered};
use russh::client::Handle;
use russh_sftp::{
    client::{Config, RawSftpSession, error::Error},
    protocol::{FileAttributes, OpenFlags, SftpHandle, StatusCode},
};
use std::{
    collections::HashMap,
    io::ErrorKind,
    path::{Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering::Relaxed},
    },
    time::{Duration, SystemTime},
};
use tokio::{
    fs,
    io::{AsyncReadExt, AsyncWriteExt},
    task::AbortHandle,
    time::Instant,
};

const MOST: usize = 100_000;
/// Data on its way at once. Enough for a fast link over a long distance.
const WINDOW: usize = 4 * 1024 * 1024;

struct Sftp {
    raw: RawSftpSession,
    read: u32,
    write: usize,
    renames: bool,
    /// Its process there has ended. The next request starts another.
    over: AtomicBool,
}
impl Sftp {
    async fn answers(&self) -> bool {
        !matches!(self.raw.realpath(".").await, Err(e) if !matches!(e, Error::Status(_)))
    }
}
/// An open file there. Whatever ends the copy, it is closed, and what was
/// written under a temporary name goes away.
struct Held {
    sftp: Arc<Sftp>,
    handle: SftpHandle,
    part: Option<String>,
    open: bool,
}
impl Held {
    async fn close(&mut self) -> std::result::Result<(), Error> {
        self.open = false;
        self.sftp.raw.close(self.handle.clone()).await.map(drop)
    }
}
impl Drop for Held {
    fn drop(&mut self) {
        let (part, open) = (self.part.take(), self.open);
        if let Ok(runtime) = tokio::runtime::Handle::try_current()
            && (open || part.is_some())
        {
            let (sftp, handle) = (self.sftp.clone(), self.handle.clone());
            runtime.spawn(async move {
                if open {
                    let _ = sftp.raw.close(handle).await;
                }
                if let Some(part) = part {
                    let _ = sftp.raw.remove(part).await;
                }
            });
        }
    }
}
pub struct Files {
    shared: Arc<Shared>,
    handle: Arc<Handle<Client>>,
    session: Arc<tokio::sync::Mutex<Option<Arc<Sftp>>>>,
    jobs: Mutex<HashMap<u32, AbortHandle>>,
}
type Result<T> = std::result::Result<T, String>;

fn explain(e: Error) -> String {
    match e {
        Error::Status(s) => match s.status_code {
            StatusCode::NoSuchFile => "It is not there anymore.".into(),
            StatusCode::PermissionDenied => "This account may not do that.".into(),
            _ if s.error_message.is_empty() => format!("The server refused: {}.", s.status_code),
            _ => format!("The server refused: {}.", s.error_message.trim_end_matches('.')),
        },
        Error::Timeout => "The server did not answer in time.".into(),
        e => format!("{e}."),
    }
}
fn about(name: &str) -> impl Fn(Error) -> String {
    move |e| format!("{name}: {}", explain(e))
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

/// One copy the person asked for, with everything in it.
struct Copying {
    shared: Arc<Shared>,
    id: u32,
    sftp: Arc<Sftp>,
    done: u64,
    total: u64,
    files: u64,
    told: Instant,
    /// The answer for every further file that is already there.
    rule: Option<String>,
    skipped: Vec<String>,
}
#[derive(PartialEq)]
enum Choice {
    Replace,
    Keep,
    Skip,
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
    fn tell(&mut self, name: &str, bytes: u64, now: bool) {
        self.done += bytes;
        if !now && self.told.elapsed() < Duration::from_millis(100) {
            return;
        }
        self.told = Instant::now();
        self.shared.emit(json!({"event":"progress","id":self.id,"name":name,"done":self.done,
            "total":self.total.max(self.done),"files":self.files}));
    }
    /// One item fails and the rest goes on, unless the connection is gone.
    async fn fail(&mut self, why: String) -> Result<()> {
        if !self.sftp.answers().await {
            return Err(why);
        }
        self.skip(why);
        Ok(())
    }
    fn skip(&mut self, what: String) {
        if self.skipped.len() < 200 {
            self.skipped.push(what);
        }
    }
    /// There is one with this name. What the person wants to happen.
    async fn conflict(&mut self, name: &str) -> Result<Choice> {
        let rule = match &self.rule {
            Some(rule) => rule.clone(),
            None => {
                let answer = self.shared.ask(json!({"type":"exists","name":name,"files":self.id})).await;
                let answer = answer.ok_or("Stopped.")?;
                let rule = text(&answer["choice"]);
                if answer["all"] == true {
                    self.rule = Some(rule.clone());
                }
                rule
            }
        };
        Ok(match rule.as_str() {
            "replace" => Choice::Replace,
            "keep" => Choice::Keep,
            _ => {
                self.skip(format!("{name}: already there"));
                Choice::Skip
            }
        })
    }

    async fn fetch(&mut self, from: String, folder: PathBuf, depth: usize) -> Result<()> {
        let name = leaf(&from).to_owned();
        let info = self.sftp.raw.stat(from.as_str()).await;
        let info = match info {
            Ok(info) => info.attrs,
            Err(e) => {
                self.skip(about(&name)(e));
                return Ok(());
            }
        };
        let Some(mut local) = safe(&name) else {
            self.skip(format!("{name:?}: this name is not allowed"));
            return Ok(());
        };
        if info.is_dir() {
            let link = self.sftp.raw.lstat(from.as_str()).await.is_ok_and(|l| l.attrs.is_symlink());
            // A link could lead back up, and then there would be no end to it.
            if depth > 0 && link || depth > 64 {
                self.skip(format!("{name}: a link to a folder"));
                return Ok(());
            }
            let folder = folder.join(&local);
            let children = match list(&self.sftp, &from).await {
                Ok(children) => children,
                Err(why) => return self.fail(why).await,
            };
            fs::create_dir_all(&folder).await.map_err(own(&name))?;
            for (child, _) in children {
                Box::pin(self.fetch(join(&from, &child), folder.clone(), depth + 1)).await?;
            }
            return Ok(());
        }
        if info.permissions.is_some() && !info.is_regular() {
            self.skip(format!("{name}: not an ordinary file"));
            return Ok(());
        }
        if fs::symlink_metadata(folder.join(&local)).await.is_ok() {
            match self.conflict(&local).await? {
                Choice::Replace => {}
                Choice::Skip => return Ok(()),
                Choice::Keep => {
                    let mut free = None;
                    for next in copies(&local) {
                        if fs::symlink_metadata(folder.join(&next)).await.is_err() {
                            free = Some(next);
                            break;
                        }
                    }
                    local = free.ok_or_else(|| format!("{name}: Too many copies are already there."))?;
                }
            }
        }
        self.files += 1;
        let part = Part(folder.join(format!(".{}-{}.part", local.chars().take(80).collect::<String>(), token())));
        let result = self.download(&from, &name, &info, &part.0).await;
        match result {
            Ok(()) => {
                let (part_path, info2) = (part.0.clone(), info.clone());
                let _ = tokio::task::spawn_blocking(move || finish(&part_path, &info2)).await;
                let target = folder.join(&local);
                if fs::symlink_metadata(&target).await.is_ok_and(|m| m.is_dir()) {
                    self.skip(format!("{name}: a folder with this name is there"));
                    return Ok(());
                }
                fs::rename(&part.0, target).await.map_err(own(&name))
            }
            Err(why) => self.fail(why).await,
        }
    }
    async fn download(&mut self, from: &str, name: &str, info: &FileAttributes, to: &Path) -> Result<()> {
        let sftp = self.sftp.clone();
        let handle = sftp.raw.open(from, OpenFlags::READ, FileAttributes::empty()).await.map_err(about(name))?.handle;
        let mut held = Held { sftp: sftp.clone(), handle: handle.clone(), part: None, open: true };
        let mut options = fs::OpenOptions::new();
        options.write(true).create_new(true);
        // Nobody else reads it before it has its own permissions.
        #[cfg(unix)]
        options.mode(0o600);
        let mut file = options.open(to).await.map_err(own(name))?;
        let chunk = sftp.read;
        let most = (WINDOW / chunk as usize).clamp(4, 128);
        let size = info.size.unwrap_or(0);
        let mut ahead = FuturesOrdered::new();
        let read = |at: u64, len: u32| {
            let (sftp, handle) = (sftp.clone(), handle.clone());
            async move { (at, len, sftp.raw.read(handle, at, len).await) }
        };
        let (mut next, mut ended) = (0u64, false);
        let result = loop {
            // Files such as those in /proc say they are empty. Read on until
            // the server says that this was all.
            while !ended && ahead.len() < if next > size { 1 } else { most } {
                ahead.push_back(read(next, chunk));
                next += u64::from(chunk);
            }
            let Some((at, len, answer)) = ahead.next().await else {
                break Ok(());
            };
            match answer {
                Ok(data) => {
                    let data = data.data;
                    if data.len() > len as usize || (data.is_empty() && !ended) {
                        break Err(format!("{name}: The server sent something else than it was asked for."));
                    }
                    if let Err(e) = file.write_all(&data).await {
                        break Err(own(name)(e));
                    }
                    self.tell(name, data.len() as u64, false);
                    let got = data.len() as u32;
                    if got < len && !ended {
                        ahead.push_front(read(at + u64::from(got), len - got));
                    }
                }
                Err(Error::Status(s)) if s.status_code == StatusCode::Eof => ended = true,
                Err(e) => break Err(about(name)(e)),
            }
        };
        drop(ahead);
        let _ = held.close().await;
        result?;
        file.flush().await.map_err(own(name))?;
        file.sync_data().await.map_err(own(name))
    }

    async fn store(&mut self, from: PathBuf, folder: String, depth: usize) -> Result<()> {
        let sftp = self.sftp.clone();
        let Some(name) = from.file_name().map(|n| n.to_string_lossy().into_owned()) else {
            return Ok(());
        };
        let info = match fs::metadata(&from).await {
            Ok(info) => info,
            Err(e) => {
                self.skip(own(&name)(e));
                return Ok(());
            }
        };
        let mut target = join(&folder, &name);
        let there = sftp.raw.stat(target.as_str()).await.ok().map(|a| a.attrs);
        if info.is_dir() {
            let link = fs::symlink_metadata(&from).await.is_ok_and(|m| m.is_symlink());
            if depth > 0 && link || depth > 64 {
                self.skip(format!("{name}: a link to a folder"));
                return Ok(());
            }
            match there {
                Some(there) if !there.is_dir() => {
                    self.skip(format!("{name}: a file with this name is there"));
                    return Ok(());
                }
                Some(_) => {}
                None => {
                    if let Err(e) = sftp.raw.mkdir(target.as_str(), FileAttributes::empty()).await {
                        return self.fail(about(&name)(e)).await;
                    }
                }
            }
            let mut children = match fs::read_dir(&from).await {
                Ok(children) => children,
                Err(e) => return self.fail(own(&name)(e)).await,
            };
            while let Some(child) = children.next_entry().await.map_err(own(&name))? {
                Box::pin(self.store(child.path(), target.clone(), depth + 1)).await?;
            }
            return Ok(());
        }
        if !info.is_file() {
            self.skip(format!("{name}: not an ordinary file"));
            return Ok(());
        }
        let mut keep = None;
        if let Some(there) = there {
            if there.is_dir() {
                self.skip(format!("{name}: a folder with this name is there"));
                return Ok(());
            }
            match self.conflict(&name).await? {
                // Write to the file a link leads to, not over the link.
                Choice::Replace => {
                    keep = Some(there.clone());
                    if let Ok(real) = sftp.raw.realpath(target.as_str()).await
                        && let Some(real) = real.files.first()
                    {
                        target = real.filename.to_string_lossy().into_owned();
                    }
                }
                Choice::Skip => return Ok(()),
                Choice::Keep => {
                    let mut free = None;
                    for next in copies(&name) {
                        let next = join(&folder, &next);
                        if sftp.raw.lstat(next.as_str()).await.is_err() {
                            free = Some(next);
                            break;
                        }
                    }
                    target = free.ok_or_else(|| format!("{name}: Too many copies are already there."))?;
                }
            }
        }
        self.files += 1;
        match self.upload(&from, &name, &info, &target, keep).await {
            Ok(()) => Ok(()),
            Err(why) => self.fail(why).await,
        }
    }
    async fn upload(&mut self, from: &Path, name: &str, info: &std::fs::Metadata, target: &str, keep: Option<FileAttributes>) -> Result<()> {
        let sftp = self.sftp.clone();
        let mut file = fs::File::open(from).await.map_err(own(name))?;
        let fresh = OpenFlags::WRITE | OpenFlags::CREATE | OpenFlags::EXCLUDE;
        let part = format!("{target}.{}.part", token());
        let mut writing = part.clone();
        // Nobody else reads it before it has its own permissions.
        let private = FileAttributes { permissions: Some(0o600), ..FileAttributes::empty() };
        let mut opened = sftp.raw.open(part.as_str(), fresh, private).await;
        // The new file has to belong to whoever the old one did, or a service
        // could no longer read it. Where that is not allowed, write in place.
        if let (Ok(new), Some(old)) = (&opened, &keep) {
            let own = sftp.raw.fstat(new.handle.clone()).await.map(|a| (a.attrs.uid, a.attrs.gid));
            if own.is_ok_and(|own| own != (old.uid, old.gid)) {
                let owner = FileAttributes { uid: old.uid, gid: old.gid, ..FileAttributes::empty() };
                let handle = new.handle.clone();
                if sftp.raw.fsetstat(handle.clone(), owner).await.is_err() {
                    let _ = sftp.raw.close(handle).await;
                    let _ = sftp.raw.remove(part.as_str()).await;
                    opened = Err(Error::Timeout);
                }
            }
        }
        // A file can also be writable in a folder that is not.
        if opened.is_err() && keep.is_some() {
            writing = target.to_owned();
            opened = sftp.raw.open(target, OpenFlags::WRITE | OpenFlags::TRUNCATE, FileAttributes::empty()).await;
        }
        let handle = opened.map_err(about(name))?.handle;
        let temporary = (writing == part).then(|| part.clone());
        let mut held = Held { sftp: sftp.clone(), handle: handle.clone(), part: temporary, open: true };
        let most = (WINDOW / sftp.write).clamp(4, 128);
        let mut ahead = FuturesOrdered::new();
        let (mut at, mut ended) = (0u64, false);
        let mut result = loop {
            let mut failed = None;
            while !ended && ahead.len() < most {
                let mut data = vec![0u8; sftp.write];
                let mut got = 0;
                while got < data.len() {
                    match file.read(&mut data[got..]).await {
                        Ok(0) => {ended = true;break;}
                        Ok(n) => got += n,
                        Err(e) => {failed = Some(own(name)(e));ended = true;break;}
                    }
                }
                data.truncate(got);
                if got > 0 {
                    let (sftp, handle) = (sftp.clone(), handle.clone());
                    ahead.push_back(async move { (got, sftp.raw.write(handle, at, data).await) });
                    at += got as u64;
                }
            }
            if let Some(why) = failed {
                break Err(why);
            }
            match ahead.next().await {
                Some((got, Ok(_))) => self.tell(name, got as u64, false),
                Some((_, Err(e))) => break Err(about(name)(e)),
                None => break Ok(()),
            }
        };
        drop(ahead);
        if result.is_ok() {
            let seconds = |t: std::io::Result<SystemTime>| {
                t.ok().and_then(|t| t.duration_since(SystemTime::UNIX_EPOCH).ok()).map(|d| d.as_secs() as u32)
            };
            let mut attrs = FileAttributes::empty();
            attrs.mtime = seconds(info.modified());
            attrs.atime = attrs.mtime;
            // As a copy made there would get them: nobody else may write to it.
            attrs.permissions = keep.and_then(|old| old.permissions.map(|p| p & 0o7777)).or(mode(info).or(Some(0o644)).map(|m| m & !0o022));
            // Not every server keeps times and permissions.
            let _ = sftp.raw.fsetstat(handle.clone(), attrs).await;
        }
        if let Err(e) = held.close().await
            && result.is_ok()
        {
            result = Err(about(name)(e));
        }
        if writing == part {
            if result.is_ok() {
                result = rename(&sftp, &part, target, true).await.map_err(about(name));
            }
            if result.is_ok() {
                held.part = None; // It has its real name now.
            }
        }
        result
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
/// Removes what is left of a copy that did not finish, however it ended.
struct Part(PathBuf);
impl Drop for Part {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}
fn finish(path: &Path, info: &FileAttributes) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        // The permissions it had there, except that nobody else may write here.
        let mode = info.permissions.unwrap_or(0o644) & 0o777 & !0o022;
        let _ = std::fs::set_permissions(path, PermissionsExt::from_mode(mode));
    }
    if let (Some(time), Ok(file)) = (info.mtime, std::fs::File::options().write(true).open(path)) {
        let _ = file.set_modified(SystemTime::UNIX_EPOCH + Duration::from_secs(time.into()));
    }
}
fn token() -> String {
    let mut bytes = [0u8; 4];
    rand::Rng::fill_bytes(&mut russh::keys::key::safe_rng(), &mut bytes);
    format!("{:08x}", u32::from_be_bytes(bytes))
}
async fn rename(sftp: &Sftp, from: &str, to: &str, over: bool) -> std::result::Result<(), Error> {
    if over && sftp.renames {
        return sftp.raw.posix_rename(from, to).await.map(drop);
    }
    match sftp.raw.rename(from, to).await {
        Err(_) if over && sftp.raw.lstat(to).await.is_ok() => {
            sftp.raw.remove(to).await?;
            sftp.raw.rename(from, to).await.map(drop)
        }
        answer => answer.map(drop),
    }
}
async fn list(sftp: &Sftp, folder: &str) -> Result<Vec<(String, FileAttributes)>> {
    let failed = about(leaf(folder));
    let handle = sftp.raw.opendir(folder).await.map_err(&failed)?.handle;
    let mut found = Vec::new();
    let result = loop {
        match sftp.raw.readdir(handle.clone()).await {
            Ok(names) if names.files.is_empty() => break Ok(()),
            Ok(names) => {
                for file in names.files {
                    let name = file.filename.to_string_lossy().into_owned();
                    if name != "." && name != ".." && !name.contains('/') {
                        found.push((name, file.attrs));
                    }
                }
                if found.len() > MOST {
                    break Err("This folder has too many entries to list.".into());
                }
            }
            Err(Error::Status(s)) if s.status_code == StatusCode::Eof => break Ok(()),
            Err(e) => break Err(failed(e)),
        }
    };
    let _ = sftp.raw.close(handle).await;
    result.map(|()| found)
}
async fn remove(sftp: &Sftp, path: &str, depth: usize) -> Result<()> {
    let failed = about(leaf(path));
    // The entry itself. What a link leads to stays.
    let info = sftp.raw.lstat(path).await.map_err(&failed)?.attrs;
    if !info.is_dir() {
        return sftp.raw.remove(path).await.map(drop).map_err(failed);
    }
    if depth > 128 {
        return Err("The folders are nested too deeply.".into());
    }
    for (name, _) in list(sftp, path).await? {
        Box::pin(remove(sftp, &join(path, &name), depth + 1)).await?;
    }
    sftp.raw.rmdir(path).await.map(drop).map_err(failed)
}
async fn measure(paths: Vec<PathBuf>) -> u64 {
    let work = tokio::task::spawn_blocking(move || {
        let (mut total, mut seen, mut left) = (0, 0, paths);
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
    });
    work.await.unwrap_or(0)
}
async fn start(handle: &Handle<Client>) -> Result<Arc<Sftp>> {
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
    let (mut read, mut write) = (32 * 1024, 32 * 1024);
    if version.extensions.contains_key("limits@openssh.com")
        && let Ok(limits) = raw.limits().await
    {
        // Larger pieces need fewer answers. Packets also carry a header.
        let fit = |n: u64| n.clamp(4096, 128 * 1024).min(limits.max_packet_len.max(8192) - 1024);
        if limits.max_read_len > 0 {
            read = fit(limits.max_read_len) as u32;
        }
        if limits.max_write_len > 0 {
            write = fit(limits.max_write_len) as usize;
        }
    }
    let renames = version.extensions.contains_key("posix-rename@openssh.com");
    Ok(Arc::new(Sftp { raw, read, write, renames, over: AtomicBool::new(false) }))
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
    pub fn new(shared: Arc<Shared>, handle: Arc<Handle<Client>>) -> Self {
        Self { shared, handle, session: Default::default(), jobs: Default::default() }
    }
    pub fn order(&self, id: u32, order: Value) {
        if order["act"] == "cancel" {
            if let Some(job) = lock(&self.jobs).remove(&id) {
                job.abort();
                self.shared.emit(json!({"event":"files","id":id,"error":"Stopped.","stopped":true}));
            }
            return;
        }
        let (shared, handle, session) = (self.shared.clone(), self.handle.clone(), self.session.clone());
        let task = tokio::spawn(async move {
            let result = async {
                let sftp = {
                    let mut session = session.lock().await;
                    match &*session {
                        Some(sftp) if !sftp.over.load(Relaxed) => sftp.clone(),
                        _ => session.insert(start(&handle).await?).clone(),
                    }
                };
                let result = run(&shared, sftp.clone(), id, order).await;
                if result.is_err() && !sftp.answers().await {
                    sftp.over.store(true, Relaxed);
                }
                result
            };
            let mut reply = match result.await {
                Ok(reply) => reply,
                Err(why) => json!({"error":why}),
            };
            reply["event"] = json!("files");
            reply["id"] = json!(id);
            shared.emit(reply);
        });
        let mut jobs = lock(&self.jobs);
        jobs.retain(|_, job| !job.is_finished());
        jobs.insert(id, task.abort_handle());
    }
}
impl Drop for Files {
    fn drop(&mut self) {
        for (id, job) in lock(&self.jobs).drain() {
            if !job.is_finished() {
                job.abort();
                self.shared.emit(json!({"event":"files","id":id,"error":"The connection was lost."}));
            }
        }
    }
}
async fn run(shared: &Arc<Shared>, sftp: Arc<Sftp>, id: u32, order: Value) -> Result<Value> {
    let path = text(&order["path"]);
    let items: Vec<String> = order["items"].as_array().into_iter().flatten().map(text).collect();
    let copying = |total| Copying {
        shared: shared.clone(),
        id,
        sftp: sftp.clone(),
        done: 0,
        total,
        files: 0,
        told: Instant::now() - Duration::from_secs(1),
        rule: None,
        skipped: Vec::new(),
    };
    let finished = |c: Copying| json!({"files":c.files,"bytes":c.done,"skipped":c.skipped});
    match order["act"].as_str().unwrap_or_default() {
        "list" => {
            let asked = if path.is_empty() { "." } else { &path };
            let real = sftp.raw.realpath(asked).await.map_err(about(leaf(asked)))?;
            let real = real.files.first().map_or(asked.to_owned(), |f| f.filename.to_string_lossy().into_owned());
            let mut rows = Vec::new();
            for (name, attrs) in list(&sftp, &real).await? {
                let mut kind = if attrs.is_dir() { "folder" } else if attrs.is_regular() || attrs.permissions.is_none() { "file" } else { "other" };
                let mut size = attrs.size;
                if attrs.is_symlink() {
                    kind = "link";
                    // Few enough to look where they lead.
                    if rows.len() < 2000
                        && let Ok(to) = sftp.raw.stat(join(&real, &name)).await
                    {
                        kind = if to.attrs.is_dir() { "folder-link" } else { "file-link" };
                        size = to.attrs.size;
                    }
                }
                rows.push(json!({"name":name,"kind":kind,"size":size,"time":attrs.mtime,"mode":attrs.permissions.map(|p| p & 0o7777),
                    "owner":attrs.user.or(attrs.uid.map(|u| u.to_string()))}));
            }
            Ok(json!({"path":real,"rows":rows}))
        }
        "mkdir" => sftp.raw.mkdir(path.as_str(), FileAttributes::empty()).await.map(|_| json!({})).map_err(about(leaf(&path))),
        "rename" => {
            let to = text(&order["to"]);
            // SFTP's own rename refuses to replace, but not on every server.
            if sftp.raw.lstat(to.as_str()).await.is_ok() {
                return Err(format!("{} is already there.", leaf(&to)));
            }
            rename(&sftp, &path, &to, false).await.map(|()| json!({})).map_err(about(leaf(&path)))
        }
        "remove" => {
            for item in &items {
                if leaf(item).is_empty() {
                    return Err("The top folder cannot be removed.".into());
                }
                remove(&sftp, item, 0).await?;
            }
            Ok(json!({}))
        }
        "chmod" => {
            let mode = number::<u32>(&order["mode"]).ok_or("Enter the permissions as three or four digits.")? & 0o7777;
            for item in &items {
                let attrs = FileAttributes { permissions: Some(mode), ..FileAttributes::empty() };
                sftp.raw.setstat(item.as_str(), attrs).await.map_err(about(leaf(item)))?;
            }
            Ok(json!({}))
        }
        "download" => {
            let to = PathBuf::from(text(&order["to"]));
            let mut total = 0;
            for item in &items {
                // Folders are counted as they arrive.
                total += sftp.raw.stat(item.as_str()).await.ok().and_then(|a| a.attrs.size.filter(|_| !a.attrs.is_dir())).unwrap_or(0);
            }
            let mut copy = copying(total);
            for item in items {
                copy.fetch(item, to.clone(), 0).await?;
            }
            Ok(finished(copy))
        }
        "upload" => {
            let list: Vec<PathBuf> = items.iter().map(PathBuf::from).collect();
            let mut copy = copying(measure(list.clone()).await);
            for item in list {
                copy.store(item, path.clone(), 0).await?;
            }
            Ok(finished(copy))
        }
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
}
