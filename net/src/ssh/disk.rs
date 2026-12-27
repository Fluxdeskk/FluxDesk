//! The files of this computer as SFTP shows them, for the file manager, scp
//! and sftp of a visitor. It may do what the account here may, no less and no
//! more. Requests are answered one after the other, in the order they came.
use russh_sftp::{
    de,
    extensions::{
        EXPAND_PATH, ExpandPathExtension, FSYNC, FsyncExtension, HARDLINK, HardlinkExtension, LIMITS, LimitsExtension, POSIX_RENAME,
        PosixRenameExtension, STATVFS, Statvfs, StatvfsExtension,
    },
    protocol::{
        Attrs, Data, ExtendedReply, File, FileAttributes, Handle, Name, OpenFlags, Packet, SftpHandle, SftpString, Status, StatusCode, Version,
    },
    ser,
    server::{Config, Handler, StatusReply},
};
use std::{
    collections::HashMap,
    fs,
    io::{self, ErrorKind, Write},
    path::{Path, PathBuf},
    sync::Arc,
    time::{Duration, SystemTime},
};
use tokio::sync::OwnedSemaphorePermit;

/// As OpenSSH: a message, what one can carry, and files open at once.
const MESSAGE: u32 = 256 * 1024;
const PIECE: u32 = MESSAGE - 1024;
const HANDLES: usize = 250;
/// Entries of a folder in one answer.
const ROWS: usize = 100;

/// Why something was not done.
pub struct No(StatusReply);
impl From<No> for StatusReply {
    fn from(no: No) -> Self {
        no.0
    }
}
impl From<StatusCode> for No {
    fn from(code: StatusCode) -> Self {
        Self(code.into())
    }
}
impl From<io::Error> for No {
    fn from(e: io::Error) -> Self {
        Self(match e.kind() {
            ErrorKind::NotFound => StatusCode::NoSuchFile.into(),
            ErrorKind::PermissionDenied => StatusCode::PermissionDenied.into(),
            ErrorKind::AlreadyExists => StatusCode::Failure.with_message("It already exists"),
            ErrorKind::StorageFull => StatusCode::Failure.with_message("The disk is full"),
            ErrorKind::DirectoryNotEmpty => StatusCode::Failure.with_message("The folder is not empty"),
            _ => StatusCode::Failure.with_message(e.to_string()),
        })
    }
}
type Result<T> = std::result::Result<T, No>;
fn no(text: &str) -> No {
    No(StatusCode::Failure.with_message(text))
}
/// Disks can take their time, and terminals go on meanwhile.
async fn aside<T: Send + 'static>(work: impl FnOnce() -> io::Result<T> + Send + 'static) -> Result<T> {
    let done = tokio::task::spawn_blocking(work).await;
    Ok(done.unwrap_or_else(|_| Err(io::Error::other("It could not be done")))?)
}

type Rows = Box<dyn Iterator<Item = File> + Send>;
enum Open {
    File { file: Arc<fs::File>, adds: bool },
    Folder(Option<Rows>),
}
pub struct Disk {
    home: PathBuf,
    open: HashMap<u32, Open>,
    next: u32,
    _place: Option<OwnedSemaphorePermit>,
}
impl Disk {
    pub fn new(home: PathBuf, place: Option<OwnedSemaphorePermit>) -> Self {
        Self { home, open: HashMap::new(), next: 0, _place: place }
    }
    pub fn config() -> Config {
        Config { max_client_packet_len: MESSAGE }
    }
    /// Where a path of the client leads. One that begins nowhere begins at home.
    fn at(&self, path: &SftpString) -> Result<PathBuf> {
        let bytes = path.as_bytes();
        if bytes.contains(&0) || bytes.len() > 32 * 1024 {
            return Err(StatusCode::BadMessage.into());
        }
        Ok(self.home.join(local(bytes)?))
    }
    fn keep(&mut self, id: u32, what: Open) -> Handle {
        self.next = self.next.wrapping_add(1);
        self.open.insert(self.next, what);
        Handle { id, handle: SftpHandle::from(&self.next.to_be_bytes()) }
    }
    fn number(handle: &SftpHandle) -> Result<u32> {
        let bytes: [u8; 4] = handle.as_bytes().try_into().map_err(|_| no("There is no such file handle"))?;
        Ok(u32::from_be_bytes(bytes))
    }
    fn file(&self, handle: &SftpHandle) -> Result<(Arc<fs::File>, bool)> {
        match self.open.get(&Self::number(handle)?) {
            Some(Open::File { file, adds }) => Ok((file.clone(), *adds)),
            _ => Err(no("There is no such file handle")),
        }
    }
    fn free(&self) -> Result<()> {
        if self.open.len() < HANDLES { Ok(()) } else { Err(no("Too many files are open")) }
    }
}
fn done(id: u32) -> Status {
    Status { id, status_code: StatusCode::Ok, error_message: "Ok".into(), language_tag: "en".into() }
}
fn one(id: u32, path: &Path) -> Name {
    Name { id, files: vec![File::dummy(wire(path))] }
}

#[cfg(unix)]
fn local(bytes: &[u8]) -> Result<PathBuf> {
    Ok(PathBuf::from(<std::ffi::OsStr as std::os::unix::ffi::OsStrExt>::from_bytes(bytes)))
}
#[cfg(unix)]
fn wire(path: &Path) -> Vec<u8> {
    std::os::unix::ffi::OsStrExt::as_bytes(path.as_os_str()).to_vec()
}
/// SFTP has one tree. On Windows the drives are the folders at its top, as
/// with OpenSSH: /C:/Users.
#[cfg_attr(unix, allow(dead_code))]
const TOP: &str = "/";
#[cfg(windows)]
fn local(bytes: &[u8]) -> Result<PathBuf> {
    let text = std::str::from_utf8(bytes).map_err(|_| No::from(StatusCode::NoSuchFile))?;
    Ok(drives(text).into())
}
#[cfg(windows)]
fn wire(path: &Path) -> Vec<u8> {
    tree(&path.to_string_lossy()).into_bytes()
}
#[cfg_attr(unix, allow(dead_code))]
fn drives(text: &str) -> String {
    if !text.is_empty() && text.trim_matches('/').is_empty() {
        return TOP.into();
    }
    let inside = text.strip_prefix('/').filter(|t| t.as_bytes().get(1) == Some(&b':')).unwrap_or(text);
    let mut path = inside.replace('/', "\\");
    // Without a slash it would be the current folder of that drive.
    if path.len() == 2 && path.ends_with(':') {
        path.push('\\');
    }
    path
}
#[cfg_attr(unix, allow(dead_code))]
fn tree(path: &str) -> String {
    let plain = path.replace('\\', "/");
    let plain = match plain.strip_prefix("//?/") {
        Some(rest) => rest.strip_prefix("UNC/").map_or(rest.to_owned(), |share| format!("//{share}")),
        None => plain,
    };
    if plain.as_bytes().get(1) == Some(&b':') { format!("/{plain}") } else { plain }
}
fn top(path: &Path) -> bool {
    cfg!(windows) && path == Path::new(TOP)
}
fn folder() -> FileAttributes {
    FileAttributes { size: Some(0), permissions: Some(0o040_755), ..FileAttributes::empty() }
}
fn look(path: &Path, follow: bool) -> io::Result<FileAttributes> {
    if top(path) {
        return Ok(folder());
    }
    let info = if follow { fs::metadata(path)? } else { fs::symlink_metadata(path)? };
    Ok((&info).into())
}
fn rows(path: &Path) -> io::Result<Rows> {
    if top(path) {
        let there = (b'A'..=b'Z').map(|c| format!("{}:", char::from(c))).filter(|d| Path::new(&format!("{d}\\")).exists());
        return Ok(Box::new(there.map(|d| File::new(d, folder()))));
    }
    Ok(Box::new(fs::read_dir(path)?.flatten().map(|entry| {
        let attrs = entry.metadata().map(|info| FileAttributes::from(&info)).unwrap_or_default();
        File::new(wire(Path::new(&entry.file_name())), attrs)
    })))
}
/// The whole path, without links. The last name need not be there yet.
fn real(path: &Path) -> io::Result<PathBuf> {
    if top(path) {
        return Ok(path.to_owned());
    }
    match (path.canonicalize(), path.parent(), path.file_name()) {
        (Err(e), Some(parent), Some(name)) if e.kind() == ErrorKind::NotFound => Ok(parent.canonicalize()?.join(name)),
        (result, ..) => result,
    }
}
fn times(attrs: &FileAttributes) -> Option<fs::FileTimes> {
    let at = |seconds: u32| SystemTime::UNIX_EPOCH + Duration::from_secs(seconds.into());
    let (seen, changed) = (attrs.atime?, attrs.mtime?);
    Some(fs::FileTimes::new().set_accessed(at(seen)).set_modified(at(changed)))
}
fn change(file: &fs::File, attrs: &FileAttributes) -> io::Result<()> {
    if let Some(size) = attrs.size {
        file.set_len(size)?;
    }
    if let Some(mode) = attrs.permissions {
        #[cfg(unix)]
        file.set_permissions(std::os::unix::fs::PermissionsExt::from_mode(mode & 0o7777))?;
        #[cfg(windows)]
        {
            let mut now = file.metadata()?.permissions();
            now.set_readonly(mode & 0o222 == 0);
            file.set_permissions(now)?;
        }
    }
    if let Some(times) = times(attrs) {
        file.set_times(times)?;
    }
    #[cfg(unix)]
    if let (Some(user), Some(group)) = (attrs.uid, attrs.gid) {
        std::os::unix::fs::fchown(file, Some(user), Some(group))?;
    }
    Ok(())
}
/// The same for a path, which can be a folder or a file nobody may open.
#[cfg(unix)]
fn change_at(path: &Path, attrs: &FileAttributes) -> io::Result<()> {
    if let Some(size) = attrs.size {
        fs::File::options().write(true).open(path)?.set_len(size)?;
    }
    if let Some(mode) = attrs.permissions {
        fs::set_permissions(path, std::os::unix::fs::PermissionsExt::from_mode(mode & 0o7777))?;
    }
    if let (Some(seen), Some(changed)) = (attrs.atime, attrs.mtime) {
        let name = std::ffi::CString::new(wire(path))?;
        let at = |seconds: u32| {
            let mut time: libc::timespec = unsafe { std::mem::zeroed() };
            time.tv_sec = seconds as libc::time_t;
            time
        };
        if unsafe { libc::utimensat(libc::AT_FDCWD, name.as_ptr(), [at(seen), at(changed)].as_ptr(), 0) } != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    if let (Some(user), Some(group)) = (attrs.uid, attrs.gid) {
        std::os::unix::fs::chown(path, Some(user), Some(group))?;
    }
    Ok(())
}
#[cfg(windows)]
fn change_at(path: &Path, attrs: &FileAttributes) -> io::Result<()> {
    use std::os::windows::fs::OpenOptionsExt;
    use windows_sys::Win32::Storage::FileSystem::{FILE_FLAG_BACKUP_SEMANTICS, FILE_READ_ATTRIBUTES, FILE_WRITE_ATTRIBUTES};
    if let Some(size) = attrs.size {
        fs::File::options().write(true).open(path)?.set_len(size)?;
    }
    let rest = FileAttributes { size: None, ..attrs.clone() };
    // Folders open only this way.
    let file = fs::File::options().access_mode(FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES).custom_flags(FILE_FLAG_BACKUP_SEMANTICS).open(path)?;
    change(&file, &rest)
}
fn unlink(path: &Path) -> io::Result<()> {
    // Windows has links that count as folders.
    if cfg!(windows) && fs::symlink_metadata(path)?.is_symlink() && fs::metadata(path).is_ok_and(|m| m.is_dir()) {
        return fs::remove_dir(path);
    }
    fs::remove_file(path)
}
#[cfg(unix)]
fn link(target: &[u8], at: &Path) -> io::Result<()> {
    std::os::unix::fs::symlink(<std::ffi::OsStr as std::os::unix::ffi::OsStrExt>::from_bytes(target), at)
}
#[cfg(windows)]
fn link(target: &[u8], at: &Path) -> io::Result<()> {
    let target = drives(&String::from_utf8_lossy(target));
    if at.parent().unwrap_or(at).join(&target).is_dir() {
        std::os::windows::fs::symlink_dir(target, at)
    } else {
        std::os::windows::fs::symlink_file(target, at)
    }
}
#[cfg(unix)]
fn space(path: &Path) -> io::Result<Statvfs> {
    let name = std::ffi::CString::new(wire(path))?;
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    if unsafe { libc::statvfs(name.as_ptr(), &mut s) } != 0 {
        return Err(io::Error::last_os_error());
    }
    // The sizes of these fields differ between systems.
    #[allow(clippy::unnecessary_cast)]
    Ok(Statvfs {
        block_size: s.f_bsize as u64,
        fragment_size: s.f_frsize as u64,
        blocks: s.f_blocks as u64,
        blocks_free: s.f_bfree as u64,
        blocks_avail: s.f_bavail as u64,
        inodes: s.f_files as u64,
        inodes_free: s.f_ffree as u64,
        inodes_avail: s.f_favail as u64,
        fs_id: s.f_fsid as u64,
        flags: s.f_flag as u64,
        name_max: s.f_namemax as u64,
    })
}
#[cfg(windows)]
fn space(path: &Path) -> io::Result<Statvfs> {
    use windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW;
    let name: Vec<u16> = std::os::windows::ffi::OsStrExt::encode_wide(path.as_os_str()).chain([0]).collect();
    let (mut ours, mut all, mut free) = (0u64, 0u64, 0u64);
    if unsafe { GetDiskFreeSpaceExW(name.as_ptr(), &mut ours, &mut all, &mut free) } == 0 {
        return Err(io::Error::last_os_error());
    }
    const BLOCK: u64 = 4096;
    Ok(Statvfs {
        block_size: BLOCK,
        fragment_size: BLOCK,
        blocks: all / BLOCK,
        blocks_free: free / BLOCK,
        blocks_avail: ours / BLOCK,
        inodes: 0,
        inodes_free: 0,
        inodes_avail: 0,
        fs_id: 0,
        flags: 0,
        name_max: 255,
    })
}
fn read_at(file: &fs::File, at: u64, len: usize) -> io::Result<Vec<u8>> {
    let mut data = vec![0u8; len];
    let mut got = 0;
    while got < len {
        #[cfg(unix)]
        let n = std::os::unix::fs::FileExt::read_at(file, &mut data[got..], at + got as u64);
        #[cfg(windows)]
        let n = std::os::windows::fs::FileExt::seek_read(file, &mut data[got..], at + got as u64);
        match n {
            Ok(0) => break,
            Ok(n) => got += n,
            Err(e) if e.kind() == ErrorKind::Interrupted => {}
            // What came before it is worth something.
            Err(_) if got > 0 => break,
            Err(e) => return Err(e),
        }
    }
    data.truncate(got);
    Ok(data)
}
fn write_at(file: &fs::File, mut at: u64, mut data: &[u8]) -> io::Result<()> {
    while !data.is_empty() {
        #[cfg(unix)]
        let n = std::os::unix::fs::FileExt::write_at(file, data, at);
        #[cfg(windows)]
        let n = std::os::windows::fs::FileExt::seek_write(file, data, at);
        match n {
            Ok(0) => return Err(ErrorKind::WriteZero.into()),
            Ok(n) => {
                data = &data[n..];
                at += n as u64;
            }
            Err(e) if e.kind() == ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

impl Handler for Disk {
    type Error = No;
    fn unimplemented(&self) -> No {
        StatusCode::OpUnsupported.into()
    }
    async fn init(&mut self, _: u32, _: HashMap<String, String>) -> Result<Version> {
        let mut version = Version::new();
        for (name, number) in [(LIMITS, "1"), (POSIX_RENAME, "1"), (FSYNC, "1"), (HARDLINK, "1"), (STATVFS, "2"), (EXPAND_PATH, "1")] {
            version.extensions.insert(name.into(), number.into());
        }
        Ok(version)
    }
    async fn open(&mut self, id: u32, path: SftpString, flags: OpenFlags, attrs: FileAttributes) -> Result<Handle> {
        self.free()?;
        let path = self.at(&path)?;
        let file = aside(move || {
            #[cfg_attr(windows, allow(unused_mut))]
            let mut how = fs::OpenOptions::from(flags);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                // A pipe without a second program on it would wait for one.
                how.mode(attrs.permissions.unwrap_or(0o666) & 0o7777).custom_flags(libc::O_NONBLOCK | libc::O_NOCTTY);
            }
            let _ = &attrs;
            let file = how.open(path)?;
            if file.metadata()?.is_dir() {
                return Err(io::Error::other("This is a folder"));
            }
            Ok(file)
        })
        .await?;
        Ok(self.keep(id, Open::File { file: Arc::new(file), adds: flags.contains(OpenFlags::APPEND) }))
    }
    async fn close(&mut self, id: u32, handle: SftpHandle) -> Result<Status> {
        let old = self.open.remove(&Self::number(&handle)?).ok_or_else(|| no("There is no such file handle"))?;
        aside(move || {
            drop(old);
            Ok(())
        })
        .await?;
        Ok(done(id))
    }
    async fn read(&mut self, id: u32, handle: SftpHandle, offset: u64, len: u32) -> Result<Data> {
        let (file, _) = self.file(&handle)?;
        let data = aside(move || read_at(&file, offset, len.min(PIECE) as usize)).await?;
        if data.is_empty() && len > 0 {
            return Err(StatusCode::Eof.into());
        }
        Ok(Data { id, data })
    }
    async fn write(&mut self, id: u32, handle: SftpHandle, offset: u64, data: Vec<u8>) -> Result<Status> {
        let (file, adds) = self.file(&handle)?;
        aside(move || if adds { (&*file).write_all(&data) } else { write_at(&file, offset, &data) }).await?;
        Ok(done(id))
    }
    async fn lstat(&mut self, id: u32, path: SftpString) -> Result<Attrs> {
        let path = self.at(&path)?;
        Ok(Attrs { id, attrs: aside(move || look(&path, false)).await? })
    }
    async fn stat(&mut self, id: u32, path: SftpString) -> Result<Attrs> {
        let path = self.at(&path)?;
        Ok(Attrs { id, attrs: aside(move || look(&path, true)).await? })
    }
    async fn fstat(&mut self, id: u32, handle: SftpHandle) -> Result<Attrs> {
        let (file, _) = self.file(&handle)?;
        Ok(Attrs { id, attrs: aside(move || Ok((&file.metadata()?).into())).await? })
    }
    async fn setstat(&mut self, id: u32, path: SftpString, attrs: FileAttributes) -> Result<Status> {
        let path = self.at(&path)?;
        aside(move || change_at(&path, &attrs)).await?;
        Ok(done(id))
    }
    async fn fsetstat(&mut self, id: u32, handle: SftpHandle, attrs: FileAttributes) -> Result<Status> {
        let (file, _) = self.file(&handle)?;
        aside(move || change(&file, &attrs)).await?;
        Ok(done(id))
    }
    async fn opendir(&mut self, id: u32, path: SftpString) -> Result<Handle> {
        self.free()?;
        let path = self.at(&path)?;
        let rows = aside(move || rows(&path)).await?;
        Ok(self.keep(id, Open::Folder(Some(rows))))
    }
    async fn readdir(&mut self, id: u32, handle: SftpHandle) -> Result<Name> {
        let number = Self::number(&handle)?;
        let Some(Open::Folder(rest)) = self.open.get_mut(&number) else {
            return Err(no("There is no such folder handle"));
        };
        let mut rows = rest.take().ok_or(StatusCode::Eof)?;
        let (files, rows) = aside(move || Ok((rows.by_ref().take(ROWS).collect::<Vec<_>>(), rows))).await?;
        if files.is_empty() {
            return Err(StatusCode::Eof.into());
        }
        self.open.insert(number, Open::Folder(Some(rows)));
        Ok(Name { id, files })
    }
    async fn remove(&mut self, id: u32, path: SftpString) -> Result<Status> {
        let path = self.at(&path)?;
        aside(move || unlink(&path)).await?;
        Ok(done(id))
    }
    async fn mkdir(&mut self, id: u32, path: SftpString, attrs: FileAttributes) -> Result<Status> {
        let path = self.at(&path)?;
        aside(move || {
            #[cfg_attr(windows, allow(unused_mut))]
            let mut make = fs::DirBuilder::new();
            #[cfg(unix)]
            std::os::unix::fs::DirBuilderExt::mode(&mut make, attrs.permissions.unwrap_or(0o777) & 0o7777);
            let _ = &attrs;
            make.create(path)
        })
        .await?;
        Ok(done(id))
    }
    async fn rmdir(&mut self, id: u32, path: SftpString) -> Result<Status> {
        let path = self.at(&path)?;
        aside(move || fs::remove_dir(path)).await?;
        Ok(done(id))
    }
    async fn realpath(&mut self, id: u32, path: SftpString) -> Result<Name> {
        let path = self.at(&path)?;
        Ok(one(id, &aside(move || real(&path)).await?))
    }
    /// Never over something else. The client asks for that by another name.
    async fn rename(&mut self, id: u32, from: SftpString, to: SftpString) -> Result<Status> {
        let (from, to) = (self.at(&from)?, self.at(&to)?);
        aside(move || {
            // Another way to write the same name is not something else. What
            // a link leads to is, though both come out as the same place.
            let link = from.is_symlink() || to.is_symlink();
            let same = || !link && matches!((from.canonicalize(), to.canonicalize()), (Ok(a), Ok(b)) if a == b);
            if fs::symlink_metadata(&to).is_ok() && !same() {
                return Err(ErrorKind::AlreadyExists.into());
            }
            fs::rename(&from, &to)
        })
        .await?;
        Ok(done(id))
    }
    async fn readlink(&mut self, id: u32, path: SftpString) -> Result<Name> {
        let path = self.at(&path)?;
        Ok(one(id, &aside(move || fs::read_link(path)).await?))
    }
    /// The other way around than it says in the protocol, as OpenSSH has it
    /// and therefore everyone.
    async fn symlink(&mut self, id: u32, target: SftpString, at: SftpString) -> Result<Status> {
        let at = self.at(&at)?;
        aside(move || link(target.as_bytes(), &at)).await?;
        Ok(done(id))
    }
    async fn extended(&mut self, id: u32, request: String, data: Vec<u8>) -> Result<Packet> {
        macro_rules! ask {
            ($kind:ty) => {
                de::from_bytes::<$kind>(&mut data.into()).map_err(|_| No::from(StatusCode::BadMessage))?
            };
        }
        macro_rules! reply {
            ($what:expr) => {{
                let data = ser::to_bytes(&$what).map_err(|_| no("It could not be told"))?.to_vec();
                Ok(ExtendedReply { id, data }.into())
            }};
        }
        match request.as_str() {
            LIMITS => {
                let (packet, piece) = (MESSAGE.into(), PIECE.into());
                reply!(LimitsExtension { max_packet_len: packet, max_read_len: piece, max_write_len: piece, max_open_handles: HANDLES as u64 })
            }
            POSIX_RENAME => {
                let ask = ask!(PosixRenameExtension);
                let (from, to) = (self.at(&ask.oldpath)?, self.at(&ask.newpath)?);
                aside(move || fs::rename(from, to)).await?;
                Ok(done(id).into())
            }
            HARDLINK => {
                let ask = ask!(HardlinkExtension);
                let (from, to) = (self.at(&ask.oldpath)?, self.at(&ask.newpath)?);
                aside(move || fs::hard_link(from, to)).await?;
                Ok(done(id).into())
            }
            FSYNC => {
                let ask = ask!(FsyncExtension);
                let (file, _) = self.file(&ask.handle)?;
                aside(move || file.sync_all()).await?;
                Ok(done(id).into())
            }
            STATVFS => {
                let ask = ask!(StatvfsExtension);
                let path = self.at(&ask.path)?;
                let space = aside(move || space(&path)).await?;
                reply!(space)
            }
            EXPAND_PATH => {
                let ask = ask!(ExpandPathExtension);
                let bytes = ask.path.as_bytes();
                let inside = match bytes.strip_prefix(b"~") {
                    Some(rest) if rest.is_empty() || rest.starts_with(b"/") => rest.strip_prefix(b"/").unwrap_or(rest),
                    // The home of someone else is none of the visitor's.
                    Some(_) => return Err(StatusCode::NoSuchFile.into()),
                    None => bytes,
                };
                let path = self.at(&SftpString::from(inside))?;
                Ok(one(id, &aside(move || real(&path)).await?).into())
            }
            _ => Err(StatusCode::OpUnsupported.into()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn drives_are_folders_at_the_top() {
        for (path, here) in [
            ("/C:/Users/me", r"C:\Users\me"),
            ("/D:", r"D:\"),
            ("/", "/"),
            ("//", "/"),
            ("notes/a.txt", r"notes\a.txt"),
            ("", ""),
            ("C:/x", r"C:\x"),
            ("//server/share/x", r"\\server\share\x"),
        ] {
            assert_eq!(drives(path), here, "{path}");
        }
        for (path, there) in [(r"\\?\C:\Users\me", "/C:/Users/me"), (r"C:\", "/C:/"), (r"\\?\UNC\server\share\x", "//server/share/x"), ("/", "/")] {
            assert_eq!(tree(path), there, "{path}");
        }
    }
}
