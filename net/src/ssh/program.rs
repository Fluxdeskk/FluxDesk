//! Programs that a visitor runs on this computer: shells and commands, in a
//! terminal of their own or with plain pipes. A terminal has a thread, since
//! its ends block on Windows, and it works the same on every system. What
//! runs belongs to the visit. Once that ends, or the client closes the
//! channel, it hears of it as from a terminal window that was closed.
use alacritty_terminal::{
    event::WindowSize,
    tty::{self, ChildEvent, EventedPty, EventedReadWrite},
};
use polling::{Event, Events, PollMode, Poller};
use russh::{
    Channel, ChannelMsg, ChannelWriteHalf, Pty, Sig,
    server::{Handle, Msg},
};
use std::{
    collections::VecDeque,
    io::{self, ErrorKind, Read, Write},
    panic::{AssertUnwindSafe, catch_unwind},
    path::PathBuf,
    process::{ExitStatus, Stdio},
    sync::{
        Arc, Weak,
        atomic::{AtomicUsize, Ordering::Relaxed},
    },
    thread,
    time::{Duration, Instant},
};
use tokio::{
    io::{AsyncRead, AsyncReadExt, AsyncWriteExt},
    sync::{Notify, mpsc, oneshot, watch},
};

const MODE: PollMode = PollMode::Level;
/// What `tty` calls the event of a program that ended. Its name is not public.
const CHILD: usize = 1;
/// What a terminal prints goes out in pieces of up to this size.
const PIECE: usize = 64 * 1024;
/// So many of them still come from what a program left behind in it.
const LAST: usize = 64;
/// Typed bytes that may wait for a program that does not read them.
const PATIENCE: usize = 256 * 1024;
/// A program that ignores the end of its terminal gets so long.
const FAREWELL: Duration = Duration::from_secs(2);

/// How many programs run for one visitor.
#[derive(Clone)]
pub struct Running(Arc<watch::Sender<usize>>);
struct One(Running);
impl Drop for One {
    fn drop(&mut self) {
        self.0.0.send_modify(|n| *n -= 1);
    }
}
impl Running {
    pub fn new() -> Self {
        Self(Arc::new(watch::Sender::new(0)))
    }
    fn one(&self) -> One {
        self.0.send_modify(|n| *n += 1);
        One(self.clone())
    }
    /// Returns once none is left.
    pub async fn none(&self) {
        let _ = self.0.subscribe().wait_for(|n| *n == 0).await;
    }
}

pub enum Order {
    Type(Vec<u8>),
    Size(Size),
    Signal(Sig),
    HangUp,
}
/// The way to a program from outside. It may be kept for longer than the
/// program runs, so it does not keep the open files of its terminal.
#[derive(Clone)]
pub struct Reins {
    to: mpsc::UnboundedSender<Order>,
    wake: Weak<Poller>,
}
impl Reins {
    pub fn send(&self, order: Order) {
        if self.to.send(order).is_ok()
            && let Some(wake) = self.wake.upgrade()
        {
            let _ = wake.notify();
        }
    }
    /// Whether nothing is left that it could lead to.
    pub fn over(&self) -> bool {
        self.to.is_closed()
    }
}
struct Held(Reins);
impl Drop for Held {
    fn drop(&mut self) {
        self.0.send(Order::HangUp);
    }
}

/// A terminal's size as the client tells it, in cells and in pixels.
#[derive(Clone, Copy, Default)]
pub struct Size {
    pub columns: u32,
    pub lines: u32,
    pub width: u32,
    pub height: u32,
}
impl Size {
    fn fit(self) -> WindowSize {
        let cells = |n: u32, usual: u32| if n == 0 { usual } else { n.min(1000) } as u16;
        let (columns, lines) = (cells(self.columns, 80), cells(self.lines, 24));
        // The product has to fit into 16 bits as well.
        let each = |all: u32, n: u16| (all / u32::from(n)).min(60) as u16;
        WindowSize { num_lines: lines, num_cols: columns, cell_width: each(self.width, columns), cell_height: each(self.height, lines) }
    }
}
/// What a client asked for before it started a program. Windows takes only the
/// size of it.
#[derive(Clone, Default)]
#[cfg_attr(windows, allow(dead_code))]
pub struct Wish {
    pub kind: String,
    pub size: Size,
    pub modes: Vec<(Pty, u32)>,
}

/// Whoever this app runs as.
#[cfg_attr(windows, allow(dead_code))]
pub struct Account {
    name: String,
    pub home: PathBuf,
    shell: String,
}
/// Tests leave out what someone set up for their own shell.
#[cfg(test)]
pub static STAGE: std::sync::Mutex<Option<PathBuf>> = std::sync::Mutex::new(None);
#[cfg(unix)]
impl Account {
    pub fn own() -> Self {
        #[cfg(test)]
        if let Some(home) = super::lock(&STAGE).clone() {
            return Self { name: "tester".into(), home, shell: "/bin/sh".into() };
        }
        use std::{ffi::CStr, mem::MaybeUninit, ptr};
        let mut room = vec![0u8; 16 * 1024];
        let (mut entry, mut found) = (MaybeUninit::<libc::passwd>::uninit(), ptr::null_mut());
        let read = |at: *const libc::c_char| (!at.is_null()).then(|| unsafe { CStr::from_ptr(at) }.to_string_lossy().into_owned());
        let result = unsafe { libc::getpwuid_r(libc::getuid(), entry.as_mut_ptr(), room.as_mut_ptr().cast(), room.len(), &mut found) };
        let row = (result == 0 && !found.is_null()).then(|| unsafe { entry.assume_init_ref() });
        let known = |field: fn(&libc::passwd) -> *mut libc::c_char, name: &str| {
            row.and_then(|r| read(field(r))).filter(|v| !v.is_empty()).or_else(|| std::env::var(name).ok()).unwrap_or_default()
        };
        let runs = |path: &str| {
            let name = std::ffi::CString::new(path).unwrap_or_default();
            path.starts_with('/') && unsafe { libc::access(name.as_ptr(), libc::X_OK) } == 0
        };
        let own = known(|r| r.pw_shell, "SHELL");
        let shell = [own.as_str(), "/bin/zsh", "/bin/bash"].into_iter().find(|s| runs(s)).unwrap_or("/bin/sh").to_owned();
        Self { name: known(|r| r.pw_name, "USER"), home: known(|r| r.pw_dir, "HOME").into(), shell }
    }
}
#[cfg(windows)]
impl Account {
    pub fn own() -> Self {
        let folder = |name: &str| std::env::var_os(name).map(PathBuf::from);
        let system = folder("SystemRoot").unwrap_or_else(|| r"C:\Windows".into());
        // PowerShell 7 where it is installed, also from the Store.
        let shells = [
            folder("ProgramW6432").or_else(|| folder("ProgramFiles")).map(|p| p.join(r"PowerShell\7\pwsh.exe")),
            folder("LOCALAPPDATA").map(|p| p.join(r"Microsoft\WindowsApps\pwsh.exe")),
            Some(system.join(r"System32\WindowsPowerShell\v1.0\powershell.exe")),
        ];
        let shell = shells.into_iter().flatten().find(|p| p.symlink_metadata().is_ok()).unwrap_or_else(|| system.join(r"System32\cmd.exe"));
        Self {
            name: std::env::var("USERNAME").unwrap_or_default(),
            home: folder("USERPROFILE").or_else(std::env::home_dir).unwrap_or_else(|| r"C:\".into()),
            shell: shell.to_string_lossy().into_owned(),
        }
    }
}

/// Whether a visitor may set this variable, with this value. Others could
/// change what a program here loads before it does what it is for.
pub fn may_set(name: &str, value: &str) -> bool {
    let place = name == "LANG" || name.strip_prefix("LC_").is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_uppercase() || b == b'_'));
    let plain = |more: &str| value.chars().all(|c| c.is_ascii_alphanumeric() || more.contains(c));
    match name {
        _ if value.len() > 256 => false,
        _ if place => plain("._@-") && value.len() <= 64,
        "TZ" => plain("/_+-:") && !value.starts_with([':', '/']),
        "COLORTERM" | "NO_COLOR" | "GIT_PROTOCOL" => plain("=:.-_"),
        _ => false,
    }
}
/// What is in this app's own surroundings for the app alone, or came from a
/// terminal it was started in.
#[cfg_attr(windows, allow(dead_code))]
fn stray(name: &str) -> bool {
    let image = std::env::var_os("APPIMAGE").is_some() && matches!(name, "APPIMAGE" | "APPDIR" | "ARGV0" | "OWD" | "LD_LIBRARY_PATH");
    let parts = ["FLUXDESK_", "ALACRITTY_", "DYLD_", "ITERM_", "KONSOLE_", "LISTEN_", "TERM_"];
    let whole = [
        "QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID", "WINDOWID", "TERM", "COLORTERM",
        "TMUX", "TMUX_PANE", "STY", "VTE_VERSION", "SHLVL", "OLDPWD", "PWD", "_", "INVOCATION_ID", "JOURNAL_STREAM", "NOTIFY_SOCKET",
        "__CFBundleIdentifier", "SSH_TTY", "SSH_CONNECTION", "SSH_CLIENT",
    ];
    image || whole.contains(&name) || parts.iter().any(|p| name.starts_with(p))
}
/// Whether this computer has a language setting. Programs complain about others.
#[cfg(unix)]
fn known(place: &str) -> bool {
    let Ok(name) = std::ffi::CString::new(place) else { return false };
    let set = unsafe { libc::newlocale(libc::LC_CTYPE_MASK, name.as_ptr(), std::ptr::null_mut()) };
    if !set.is_null() {
        unsafe { libc::freelocale(set) };
    }
    !set.is_null()
}
/// Variables to add and to leave out for a program of this account.
#[cfg(unix)]
fn surroundings(account: &Account, wishes: &[(String, String)], kind: Option<&str>) -> (Vec<(String, String)>, Vec<std::ffi::OsString>) {
    let out: Vec<_> = std::env::vars_os().map(|(name, _)| name).filter(|n| n.to_str().is_some_and(stray)).collect();
    let mut add = vec![
        ("USER".to_owned(), account.name.clone()),
        ("LOGNAME".into(), account.name.clone()),
        ("HOME".into(), account.home.to_string_lossy().into_owned()),
        ("SHELL".into(), account.shell.clone()),
    ];
    if std::env::var_os("PATH").is_none() {
        add.push(("PATH".into(), "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin".into()));
    }
    if let Some(kind) = kind {
        add.push(("TERM".into(), kind.to_owned()));
    }
    let place = |name: &str| name == "LANG" || name.starts_with("LC_");
    add.extend(wishes.iter().filter(|(name, value)| !place(name) || known(value)).cloned());
    // Programs that were started from the Finder or a menu may have no
    // language at all, and then a shell shows anything but English as signs.
    let set = |name: &str| add.iter().any(|(n, _)| n == name) || std::env::var_os(name).is_some_and(|v| !v.is_empty());
    if !["LC_ALL", "LC_CTYPE", "LANG"].into_iter().any(set)
        && let Some(usual) = ["en_US.UTF-8", "C.UTF-8"].into_iter().find(|p| known(p))
    {
        add.push(("LANG".into(), usual.into()));
    }
    (add, out)
}

/// How a program ended.
#[derive(Default)]
struct End {
    code: Option<u32>,
    signal: Option<Sig>,
}
impl From<Option<ExitStatus>> for End {
    fn from(status: Option<ExitStatus>) -> Self {
        #[cfg(unix)]
        if let Some(number) = status.and_then(|s| std::os::unix::process::ExitStatusExt::signal(&s)) {
            return Self { code: None, signal: Some(named(number)) };
        }
        Self { code: status.and_then(|s| s.code()).map(|c| c as u32), signal: None }
    }
}
#[cfg(unix)]
const SIGNALS: [(Sig, i32); 12] = [
    (Sig::ABRT, libc::SIGABRT),
    (Sig::ALRM, libc::SIGALRM),
    (Sig::FPE, libc::SIGFPE),
    (Sig::HUP, libc::SIGHUP),
    (Sig::ILL, libc::SIGILL),
    (Sig::INT, libc::SIGINT),
    (Sig::KILL, libc::SIGKILL),
    (Sig::PIPE, libc::SIGPIPE),
    (Sig::QUIT, libc::SIGQUIT),
    (Sig::SEGV, libc::SIGSEGV),
    (Sig::TERM, libc::SIGTERM),
    (Sig::USR1, libc::SIGUSR1),
];
#[cfg(unix)]
fn named(number: i32) -> Sig {
    let sig = SIGNALS.into_iter().find(|(_, n)| *n == number).map(|(sig, _)| sig);
    sig.unwrap_or_else(|| Sig::Custom(format!("{number}@fluxdesk")))
}
#[cfg(unix)]
fn numbered(sig: &Sig) -> Option<i32> {
    SIGNALS.into_iter().find(|(s, _)| format!("{s:?}") == format!("{sig:?}")).map(|(_, n)| n)
}

/// A terminal with a program in it, which has not been looked at yet.
#[cfg(unix)]
fn open(account: &Account, wish: &Wish, wishes: &[(String, String)], command: Option<&str>) -> io::Result<tty::Pty> {
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    let (mut ours, mut theirs) = (0, 0);
    let mut size = pixels(wish.size);
    let none = std::ptr::null_mut();
    if unsafe { libc::openpty(&mut ours, &mut theirs, none, std::ptr::null_mut(), &mut size) } != 0 {
        return Err(io::Error::last_os_error());
    }
    let (ours, theirs) = unsafe { (OwnedFd::from_raw_fd(ours), OwnedFd::from_raw_fd(theirs)) };
    for end in [&ours, &theirs] {
        // Another program that starts right now must not keep it open.
        unsafe { libc::fcntl(end.as_raw_fd(), libc::F_SETFD, libc::FD_CLOEXEC) };
    }
    settle(theirs.as_raw_fd(), &wish.modes);
    let kind = if wish.kind.is_empty() { "xterm-256color" } else { &wish.kind };
    let (mut add, out) = surroundings(account, wishes, Some(kind));
    let mut name = [0u8; 128];
    if unsafe { libc::ttyname_r(theirs.as_raw_fd(), name.as_mut_ptr().cast(), name.len()) } == 0 {
        // How prompts and programs tell that someone is here from afar.
        add.push(("SSH_TTY".into(), name.iter().take_while(|b| **b != 0).map(|b| char::from(*b)).collect()));
    }
    // env takes away what this app has for itself, which `tty` cannot do.
    let mut line: Vec<String> = Vec::new();
    for name in out.iter().filter_map(|n| n.to_str()).chain(["WINDOWID", "ALACRITTY_WINDOW_ID"]) {
        if !add.iter().any(|(n, _)| n == name) {
            line.extend(["-u".to_owned(), name.to_owned()]);
        }
    }
    line.push(account.shell.clone());
    match command {
        Some(command) => line.extend(["-c".to_owned(), command.to_owned()]),
        None => line.push("-l".into()),
    }
    let options = tty::Options {
        shell: Some(tty::Shell::new("/usr/bin/env".into(), line)),
        working_directory: Some(account.home.clone()),
        env: add.into_iter().collect(),
        ..Default::default()
    };
    tty::from_fd(&options, 0, ours, theirs)
}
#[cfg(windows)]
fn open(account: &Account, wish: &Wish, wishes: &[(String, String)], command: Option<&str>) -> io::Result<tty::Pty> {
    let (program, line) = match command {
        Some(command) => (cmd(), format!("/d /s /c \"{command}\"")),
        None if account.shell.to_ascii_lowercase().ends_with("cmd.exe") => (account.shell.clone(), String::new()),
        None => (account.shell.clone(), "-NoLogo".into()),
    };
    let options = tty::Options {
        shell: Some(tty::Shell::new(format!("\"{program}\""), vec![line])),
        working_directory: Some(account.home.clone()),
        env: wishes.iter().cloned().collect(),
        escape_args: false,
        ..Default::default()
    };
    // It stops the thread when Windows refuses. That is no reason to go on
    // without an answer.
    catch_unwind(AssertUnwindSafe(|| tty::new(&options, wish.size.fit(), 0)))
        .unwrap_or_else(|_| Err(io::Error::other("Windows did not open a terminal")))
}
#[cfg(windows)]
fn cmd() -> String {
    let system = std::env::var("SystemRoot").unwrap_or_else(|_| r"C:\Windows".into());
    format!(r"{system}\System32\cmd.exe")
}
#[cfg(unix)]
fn pixels(size: Size) -> libc::winsize {
    let WindowSize { num_lines, num_cols, cell_width, cell_height } = size.fit();
    libc::winsize { ws_row: num_lines, ws_col: num_cols, ws_xpixel: num_cols * cell_width, ws_ypixel: num_lines * cell_height }
}
/// The keys and habits of the client's terminal, such as what deletes a letter.
#[cfg(unix)]
fn settle(end: i32, modes: &[(Pty, u32)]) {
    let mut t: libc::termios = unsafe { std::mem::zeroed() };
    if unsafe { libc::tcgetattr(end, &mut t) } != 0 {
        return;
    }
    for (mode, value) in modes {
        let key = match mode {
            Pty::VINTR => libc::VINTR,
            Pty::VQUIT => libc::VQUIT,
            Pty::VERASE => libc::VERASE,
            Pty::VKILL => libc::VKILL,
            Pty::VEOF => libc::VEOF,
            Pty::VEOL => libc::VEOL,
            Pty::VEOL2 => libc::VEOL2,
            Pty::VSTART => libc::VSTART,
            Pty::VSTOP => libc::VSTOP,
            Pty::VSUSP => libc::VSUSP,
            Pty::VREPRINT => libc::VREPRINT,
            Pty::VWERASE => libc::VWERASE,
            Pty::VLNEXT => libc::VLNEXT,
            Pty::VDISCARD => libc::VDISCARD,
            _ => usize::MAX,
        };
        if let Some(at) = t.c_cc.get_mut(key) {
            // 255 means that no key does it.
            *at = if *value >= 255 { libc::_POSIX_VDISABLE } else { *value as libc::cc_t };
            continue;
        }
        let (field, bit) = match mode {
            Pty::IGNPAR => (&mut t.c_iflag, libc::IGNPAR),
            Pty::PARMRK => (&mut t.c_iflag, libc::PARMRK),
            Pty::INPCK => (&mut t.c_iflag, libc::INPCK),
            Pty::ISTRIP => (&mut t.c_iflag, libc::ISTRIP),
            Pty::INLCR => (&mut t.c_iflag, libc::INLCR),
            Pty::IGNCR => (&mut t.c_iflag, libc::IGNCR),
            Pty::ICRNL => (&mut t.c_iflag, libc::ICRNL),
            Pty::IXON => (&mut t.c_iflag, libc::IXON),
            Pty::IXANY => (&mut t.c_iflag, libc::IXANY),
            Pty::IXOFF => (&mut t.c_iflag, libc::IXOFF),
            Pty::IMAXBEL => (&mut t.c_iflag, libc::IMAXBEL),
            Pty::IUTF8 => (&mut t.c_iflag, libc::IUTF8),
            Pty::ISIG => (&mut t.c_lflag, libc::ISIG),
            Pty::ICANON => (&mut t.c_lflag, libc::ICANON),
            Pty::ECHO => (&mut t.c_lflag, libc::ECHO),
            Pty::ECHOE => (&mut t.c_lflag, libc::ECHOE),
            Pty::ECHOK => (&mut t.c_lflag, libc::ECHOK),
            Pty::ECHONL => (&mut t.c_lflag, libc::ECHONL),
            Pty::NOFLSH => (&mut t.c_lflag, libc::NOFLSH),
            Pty::TOSTOP => (&mut t.c_lflag, libc::TOSTOP),
            Pty::IEXTEN => (&mut t.c_lflag, libc::IEXTEN),
            Pty::ECHOCTL => (&mut t.c_lflag, libc::ECHOCTL),
            Pty::ECHOKE => (&mut t.c_lflag, libc::ECHOKE),
            Pty::OPOST => (&mut t.c_oflag, libc::OPOST),
            Pty::ONLCR => (&mut t.c_oflag, libc::ONLCR),
            Pty::OCRNL => (&mut t.c_oflag, libc::OCRNL),
            Pty::ONOCR => (&mut t.c_oflag, libc::ONOCR),
            Pty::ONLRET => (&mut t.c_oflag, libc::ONLRET),
            _ => continue,
        };
        if *value != 0 {
            *field |= bit;
        } else {
            *field &= !bit;
        }
    }
    unsafe { libc::tcsetattr(end, libc::TCSANOW, &t) };
}

// What `tty` does for these would end this app when it fails, or it only
// knows the shell and not the program in front of it.
#[cfg(unix)]
fn resize(pty: &mut tty::Pty, size: Size) {
    use std::os::fd::AsRawFd;
    unsafe { libc::ioctl(pty.file().as_raw_fd(), libc::TIOCSWINSZ, &pixels(size)) };
}
#[cfg(unix)]
fn signal(pty: &mut tty::Pty, number: i32, everyone: bool) {
    use std::os::fd::AsRawFd;
    let shell = pty.child().id() as i32;
    let front = unsafe { libc::tcgetpgrp(pty.file().as_raw_fd()) };
    let mut groups = vec![if front > 0 { front } else { shell }];
    if everyone && !groups.contains(&shell) {
        groups.push(shell);
    }
    for group in groups {
        unsafe { libc::killpg(group, number) };
    }
}
#[cfg(windows)]
fn resize(pty: &mut tty::Pty, size: Size) {
    use alacritty_terminal::event::OnResize;
    let _ = catch_unwind(AssertUnwindSafe(|| pty.on_resize(size.fit())));
}

/// Bytes on their way to a program.
#[derive(Default)]
struct Owed {
    bytes: AtomicUsize,
    less: Notify,
}
impl Owed {
    fn more(&self, bytes: usize) {
        self.bytes.fetch_add(bytes, Relaxed);
    }
    async fn room(&self) {
        loop {
            let less = self.less.notified();
            if self.bytes.load(Relaxed) < PATIENCE {
                return;
            }
            less.await;
        }
    }
    fn paid(&self, bytes: usize) {
        self.bytes.fetch_sub(bytes, Relaxed);
        self.less.notify_one();
    }
}
/// The thread of one terminal, until its program ended.
struct Drive {
    pty: tty::Pty,
    poller: Arc<Poller>,
    orders: mpsc::UnboundedReceiver<Order>,
    show: Option<mpsc::Sender<Vec<u8>>>,
    owed: Arc<Owed>,
    piece: Vec<u8>,
}
/// What is left to read in a terminal.
#[derive(PartialEq)]
enum Left {
    /// Nothing for now.
    Dry,
    /// Maybe more at once.
    More,
    /// Nothing, as no program has it open.
    Shut,
}
impl Drive {
    /// What the program printed, as far as there is room for it.
    fn read(&mut self) -> Left {
        let mut got = 0;
        let state = loop {
            if got == self.piece.len() {
                break Left::More;
            }
            match self.pty.reader().read(&mut self.piece[got..]) {
                // On Windows this means that nothing is there yet.
                Ok(0) => break if cfg!(windows) { Left::Dry } else { Left::Shut },
                Ok(n) => got += n,
                Err(e) if e.kind() == ErrorKind::Interrupted => {}
                Err(e) if e.kind() == ErrorKind::WouldBlock => break Left::Dry,
                // Linux has an error of its own for a terminal without programs.
                Err(_) => break Left::Shut,
            }
        };
        if got > 0
            && let Some(show) = &self.show
        {
            // After the end nobody waits for room, so this may.
            let _ = show.blocking_send(self.piece[..got].to_vec());
        }
        state
    }
    fn full(&self) -> bool {
        self.show.as_ref().is_some_and(|s| s.capacity() == 0 && !s.is_closed())
    }
    fn run(mut self) -> End {
        let mut interest = Event::readable(0);
        if unsafe { self.pty.register(&self.poller, interest, MODE) }.is_err() {
            return End::default();
        }
        let mut events = Events::new();
        let mut input: VecDeque<Vec<u8>> = VecDeque::new();
        let mut written = 0;
        // Without a program on it a terminal always has something to say, which
        // is that it has nothing. Look again a little later.
        let mut rest: Option<Instant> = None;
        let mut leaving: Option<(Instant, bool)> = None;
        let mut more = false;
        let end = loop {
            events.clear();
            let now = Instant::now();
            let due = rest.into_iter().chain(leaving.map(|(until, _)| until)).min();
            let limit = if more { Some(Duration::ZERO) } else { due.map(|t| t.saturating_duration_since(now)) };
            match self.poller.wait(&mut events, limit) {
                Err(e) if e.kind() != ErrorKind::Interrupted => break End::default(),
                _ => {}
            }
            loop {
                match self.orders.try_recv() {
                    Ok(Order::Type(bytes)) => input.push_back(bytes),
                    Ok(Order::Size(size)) => resize(&mut self.pty, size),
                    #[cfg(unix)]
                    Ok(Order::Signal(sig)) => {
                        if let Some(number) = numbered(&sig) {
                            signal(&mut self.pty, number, false);
                        }
                    }
                    // Windows only has Ctrl+C, and the end of the window.
                    #[cfg(windows)]
                    Ok(Order::Signal(Sig::INT)) => {
                        self.owed.more(1);
                        input.push_back(vec![3]);
                    }
                    Err(mpsc::error::TryRecvError::Empty) => break,
                    _ if leaving.is_some() => break,
                    _ => {
                        // Nobody looks anymore, so nothing may wait for that.
                        self.show = None;
                        #[cfg(unix)]
                        for number in [libc::SIGHUP, libc::SIGCONT] {
                            signal(&mut self.pty, number, true);
                        }
                        leaving = Some((Instant::now() + FAREWELL, false));
                        input.iter().for_each(|b| self.owed.paid(b.len()));
                        input.clear();
                        written = 0; // What still comes begins anew.
                    }
                }
            }
            // Closing the terminal ends everything on it.
            if cfg!(windows) && leaving.is_some() {
                break End::default();
            }
            if let Some((until, killed)) = leaving
                && Instant::now() >= until
            {
                if killed {
                    break End::default();
                }
                #[cfg(unix)]
                signal(&mut self.pty, libc::SIGKILL, true);
                leaving = Some((Instant::now() + FAREWELL, true));
            }
            let mut ended = None;
            let mut readable = more;
            for event in events.iter() {
                if event.key == CHILD {
                    if let Some(ChildEvent::Exited(status)) = self.pty.next_child_event() {
                        ended = Some(status);
                    }
                } else {
                    readable |= event.readable;
                }
            }
            if let Some(status) = ended {
                self.last_words();
                break status.into();
            }
            if rest.is_some_and(|t| Instant::now() >= t) {
                rest = None;
                readable = true;
            }
            more = false;
            if readable && rest.is_none() && !self.full() {
                match self.read() {
                    Left::Dry => {}
                    Left::More => more = true,
                    Left::Shut => rest = Some(Instant::now() + Duration::from_millis(50)),
                }
            }
            while let Some(front) = input.front() {
                match self.pty.writer().write(&front[written..]) {
                    Ok(0) => break,
                    Ok(n) => written += n,
                    Err(e) if e.kind() == ErrorKind::Interrupted => {}
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    // Nobody will read it.
                    Err(_) => written = front.len(),
                }
                if written >= front.len() {
                    self.owed.paid(front.len());
                    input.pop_front();
                    written = 0;
                }
            }
            let next = Event::new(0, rest.is_none() && !self.full(), !input.is_empty());
            if (next.readable, next.writable) != (interest.readable, interest.writable) {
                interest = next;
                if self.pty.reregister(&self.poller, interest, MODE).is_err() {
                    break End::default();
                }
            }
        };
        let _ = self.pty.deregister(&self.poller);
        end
    }
    /// What the program printed right before it ended is still on its way.
    fn last_words(&mut self) {
        if self.show.is_none() {
            return;
        }
        let mut rounds = 0;
        // Windows draws the end of it a moment later.
        for _ in 0..if cfg!(windows) { 6 } else { 1 } {
            if cfg!(windows) {
                thread::sleep(Duration::from_millis(50));
            }
            while rounds < LAST && self.read() == Left::More {
                rounds += 1;
            }
        }
    }
}

/// A shell or a command to start, which stays with this until it ends or the
/// client leaves.
pub struct Start {
    pub channel: Channel<Msg>,
    pub handle: Handle,
    pub wishes: Vec<(String, String)>,
    pub command: Option<Vec<u8>>,
    pub running: Running,
}
/// The orders of a program that is about to start, and what the thread of its
/// terminal waits with.
pub fn reins(terminal: bool) -> io::Result<(Reins, mpsc::UnboundedReceiver<Order>, Option<Arc<Poller>>)> {
    let (to, orders) = mpsc::unbounded_channel();
    let poller = if terminal { Some(Arc::new(Poller::new()?)) } else { None };
    Ok((Reins { to, wake: poller.as_ref().map_or_else(Weak::new, Arc::downgrade) }, orders, poller))
}
async fn finish(handle: &Handle, write: &ChannelWriteHalf<Msg>, end: End) {
    match end.signal {
        Some(sig) => {
            let _ = handle.exit_signal_request(write.id(), sig, false, String::new(), "en".into()).await;
        }
        None => {
            let _ = write.exit_status(end.code.unwrap_or(255)).await;
        }
    }
    let _ = write.eof().await;
    let _ = write.close().await;
}
fn sorry(what: &str, e: &io::Error) -> String {
    format!("FluxDesk could not start {what} here: {e}.\r\n")
}
impl Start {
    pub async fn in_terminal(self, wish: Wish, poller: Arc<Poller>, reins: Reins, orders: mpsc::UnboundedReceiver<Order>) {
        let (mut read, write) = self.channel.split();
        let (show, mut shown) = mpsc::channel(8);
        let (tell, told) = oneshot::channel();
        let owed = Arc::new(Owed::default());
        let (theirs, wake, one) = (owed.clone(), poller.clone(), self.running.one());
        // From here on the program hears of it when this is dropped.
        let held = Held(reins);
        let (wishes, command) = (self.wishes, self.command);
        let work = move || {
            let account = Account::own();
            let command = command.map(|c| String::from_utf8_lossy(&c).into_owned());
            let begun = open(&account, &wish, &wishes, command.as_deref());
            let end = match begun {
                Ok(pty) => {
                    let drive = Drive { pty, poller, orders, show: Some(show), owed: theirs, piece: vec![0; PIECE] };
                    catch_unwind(AssertUnwindSafe(|| drive.run())).map_err(|_| "The terminal ended with an error.\r\n".to_owned())
                }
                Err(e) => Err(sorry(&account.shell, &e)),
            };
            drop(one);
            let _ = tell.send(end);
        };
        let started = thread::Builder::new().name("FluxDesk terminal".into()).spawn(work);
        let typing = async {
            loop {
                owed.room().await;
                match read.wait().await {
                    Some(ChannelMsg::Data { data }) => {
                        owed.more(data.len());
                        held.0.send(Order::Type(data.to_vec()));
                    }
                    Some(ChannelMsg::Close) | None => return,
                    Some(_) => {}
                }
            }
        };
        let showing = async {
            while let Some(piece) = shown.recv().await {
                let _ = wake.notify();
                if write.data_bytes(piece).await.is_err() {
                    return;
                }
            }
        };
        tokio::select! {
            () = typing => return,
            () = showing => {}
        }
        let end = match started {
            Ok(_) => told.await.unwrap_or_else(|_| Ok(End::default())),
            Err(e) => Err(sorry("a terminal", &e)),
        };
        let end = match end {
            Ok(end) => end,
            Err(why) => {
                let _ = write.data_bytes(why.into_bytes()).await;
                End { code: Some(127), signal: None }
            }
        };
        finish(&self.handle, &write, end).await;
    }
    /// With pipes, as scp, rsync and git want it.
    pub async fn in_pipes(self, mut orders: mpsc::UnboundedReceiver<Order>) {
        let _one = self.running.one();
        let (mut read, write) = self.channel.split();
        let account = Account::own();
        let started = pipes(&account, &self.wishes, self.command.as_deref()).spawn().and_then(|child| Ok((Group::of(&child)?, child)));
        let (mut group, mut child) = match started {
            Ok(started) => started,
            Err(e) => {
                let _ = write.extended_data_bytes(1, sorry(&account.shell, &e).into_bytes()).await;
                return finish(&self.handle, &write, End { code: Some(127), signal: None }).await;
            }
        };
        let (mut input, output, errors) = (child.stdin.take(), child.stdout.take(), child.stderr.take());
        let feeding = async {
            loop {
                match read.wait().await {
                    Some(ChannelMsg::Data { data }) => {
                        if let Some(to) = &mut input
                            && (to.write_all(&data).await.is_err() || to.flush().await.is_err())
                        {
                            input = None;
                        }
                    }
                    Some(ChannelMsg::Eof) => input = None,
                    Some(ChannelMsg::Close) | None => return,
                    Some(_) => {}
                }
            }
        };
        let minding = async {
            loop {
                match orders.recv().await {
                    Some(Order::Signal(sig)) => group.signal(&sig),
                    Some(Order::HangUp) | None => return,
                    Some(_) => {}
                }
            }
        };
        let telling = async {
            // As sshd: whoever still has the pipes may have more to say.
            tokio::join!(pump(output, &write, None), pump(errors, &write, Some(1)));
            child.wait().await.ok()
        };
        let status = tokio::select! {
            () = feeding => return,
            () = minding => return,
            status = telling => status,
        };
        // What it left running on purpose may stay.
        group.release();
        finish(&self.handle, &write, status.into()).await;
    }
}
async fn pump(from: Option<impl AsyncRead + Unpin>, write: &ChannelWriteHalf<Msg>, ext: Option<u32>) {
    let Some(mut from) = from else { return };
    let mut piece = vec![0u8; 32 * 1024];
    while let Ok(n @ 1..) = from.read(&mut piece).await {
        let data = piece[..n].to_vec();
        let sent = match ext {
            Some(ext) => write.extended_data_bytes(ext, data).await,
            None => write.data_bytes(data).await,
        };
        if sent.is_err() {
            return;
        }
    }
}
/// Without a command it is the shell, which reads what to do from the pipe.
#[cfg(unix)]
fn pipes(account: &Account, wishes: &[(String, String)], command: Option<&[u8]>) -> tokio::process::Command {
    let mut run = tokio::process::Command::new(&account.shell);
    let (add, out) = surroundings(account, wishes, None);
    for name in out {
        run.env_remove(name);
    }
    match command {
        Some(command) => run.arg("-c").arg(<std::ffi::OsStr as std::os::unix::ffi::OsStrExt>::from_bytes(command)),
        // By this name it knows that it is for a login, as with sshd.
        None => run.arg0(format!("-{}", account.shell.rsplit('/').next().unwrap_or_default())),
    };
    run.envs(add).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped());
    run.current_dir(if account.home.is_dir() { account.home.as_path() } else { std::path::Path::new("/") });
    unsafe {
        run.pre_exec(|| {
            // A group of its own that can be ended as a whole, and without
            // what this app may have chosen to ignore.
            if libc::setsid() == -1 {
                return Err(io::Error::last_os_error());
            }
            for number in [libc::SIGHUP, libc::SIGINT, libc::SIGQUIT, libc::SIGTERM, libc::SIGPIPE, libc::SIGCHLD] {
                libc::signal(number, libc::SIG_DFL);
            }
            Ok(())
        });
    }
    run
}
#[cfg(windows)]
fn pipes(account: &Account, wishes: &[(String, String)], command: Option<&[u8]>) -> tokio::process::Command {
    use windows_sys::Win32::System::Threading::CREATE_NO_WINDOW;
    // As OpenSSH does there. PowerShell would change what goes through it.
    let mut run = tokio::process::Command::new(if command.is_some() { cmd() } else { account.shell.clone() });
    match command {
        Some(command) => {
            run.raw_arg(format!("/d /s /c \"{}\"", String::from_utf8_lossy(command)));
        }
        None if account.shell.to_ascii_lowercase().ends_with("cmd.exe") => {}
        // Otherwise it would show a prompt and repeat what it reads.
        None => {
            run.args(["-NoLogo", "-Command", "-"]);
        }
    }
    run.envs(wishes.iter().cloned()).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped());
    run.current_dir(&account.home).creation_flags(CREATE_NO_WINDOW);
    run
}
/// A command with everything it started. It ends with this.
#[cfg(unix)]
struct Group(i32);
#[cfg(unix)]
impl Group {
    fn of(child: &tokio::process::Child) -> io::Result<Self> {
        Ok(Self(child.id().map_or(0, |id| id as i32)))
    }
    fn signal(&self, sig: &Sig) {
        if let (Some(number), 1..) = (numbered(sig), self.0) {
            unsafe { libc::killpg(self.0, number) };
        }
    }
    fn release(&mut self) {
        self.0 = 0;
    }
}
#[cfg(unix)]
impl Drop for Group {
    fn drop(&mut self) {
        if self.0 > 0 {
            for number in [libc::SIGHUP, libc::SIGCONT] {
                unsafe { libc::killpg(self.0, number) };
            }
        }
    }
}
#[cfg(windows)]
struct Group(std::os::windows::io::OwnedHandle);
#[cfg(windows)]
impl Group {
    fn of(child: &tokio::process::Child) -> io::Result<Self> {
        use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
        use windows_sys::Win32::System::JobObjects::{AssignProcessToJobObject, CreateJobObjectW, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE};
        let job = unsafe { CreateJobObjectW(std::ptr::null(), std::ptr::null()) };
        if job.is_null() {
            return Err(io::Error::last_os_error());
        }
        let job = Self(unsafe { OwnedHandle::from_raw_handle(job.cast()) });
        job.limit(JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE)?;
        let process = child.raw_handle().unwrap_or(std::ptr::null_mut());
        if unsafe { AssignProcessToJobObject(job.0.as_raw_handle().cast(), process.cast()) } == 0 {
            return Err(io::Error::last_os_error());
        }
        Ok(job)
    }
    fn limit(&self, flags: u32) -> io::Result<()> {
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::System::JobObjects::{
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JobObjectExtendedLimitInformation, SetInformationJobObject,
        };
        let mut limits: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = unsafe { std::mem::zeroed() };
        limits.BasicLimitInformation.LimitFlags = flags;
        let size = size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32;
        let set = unsafe {
            SetInformationJobObject(self.0.as_raw_handle().cast(), JobObjectExtendedLimitInformation, (&raw const limits).cast(), size)
        };
        if set == 0 { Err(io::Error::last_os_error()) } else { Ok(()) }
    }
    fn signal(&self, _: &Sig) {
        use std::os::windows::io::AsRawHandle;
        // There is no other word for it here.
        unsafe { windows_sys::Win32::System::JobObjects::TerminateJobObject(self.0.as_raw_handle().cast(), 1) };
    }
    fn release(&mut self) {
        let _ = self.limit(0);
    }
}
