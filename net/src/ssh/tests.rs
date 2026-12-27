//! Whole connections through the same calls the window makes, to a server in
//! this process. It takes the password "right" for "me", a code after the
//! password for "two", and the keys in `keys`.
use super::*;
use russh::{
    ChannelId, MethodKind, MethodSet,
    keys::{PrivateKey, PublicKey, key::safe_rng},
    server::{self, Auth},
};
use std::{path::Path, sync::Condvar, time::Instant as Clock};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt, copy_bidirectional, join},
    net::TcpListener,
};

#[derive(Default)]
pub(super) struct Watch {
    pub(super) news: Mutex<Vec<Value>>,
    came: Condvar,
}
extern "C" fn watch(user: usize, kind: u32, id: u32, data: *const u8, len: usize) {
    let watch = unsafe { &*(user as *const Watch) };
    let news = if kind == NEWS {
        unsafe { json_from(data, len) }.unwrap()
    } else {
        json!({"event":"picture","shell":id})
    };
    lock(&watch.news).push(news);
    watch.came.notify_all();
}
pub(super) struct Window {
    pub(super) ssh: *mut Ssh,
    pub(super) watch: &'static Watch,
}
impl Window {
    pub(super) fn open(settings: Value) -> Self {
        let watch_: &'static Watch = Box::leak(Box::default());
        let text = settings.to_string();
        let ssh = unsafe { fx_ssh_open(text.as_ptr(), text.len(), watch_ as *const Watch as usize, watch) };
        assert!(!ssh.is_null(), "{settings}");
        Self { ssh, watch: watch_ }
    }
    pub(super) fn order(&self, order: Value) -> bool {
        let text = order.to_string();
        unsafe { fx_ssh_order(self.ssh, text.as_ptr(), text.len()) == 1 }
    }
    /// Wait for the first event that fits, and take it.
    pub(super) fn next(&self, what: &str, fits: impl Fn(&Value) -> bool) -> Value {
        self.within(Duration::from_secs(15), what, fits)
    }
    pub(super) fn within(&self, limit: Duration, what: &str, fits: impl Fn(&Value) -> bool) -> Value {
        let end = Clock::now() + limit;
        let mut news = lock(&self.watch.news);
        loop {
            if let Some(i) = news.iter().position(|n| n["event"] == what && fits(n)) {
                return news.remove(i);
            }
            let left = end.saturating_duration_since(Clock::now());
            assert!(!left.is_zero(), "no {what} among {news:#?}");
            news = self.watch.came.wait_timeout(news, left).unwrap().0;
        }
    }
    pub(super) fn state(&self, state: &str) -> Value {
        self.next("state", |n| n["state"] == state)
    }
    pub(super) fn question(&self, kind: &str) -> Value {
        self.next("question", |n| n["type"] == kind)
    }
    pub(super) fn answer(&self, question: &Value, mut answer: Value) {
        answer["do"] = json!("answer");
        answer["id"] = question["id"].clone();
        assert!(self.order(answer));
    }
    pub(super) fn shell(&self, id: u32) {
        assert!(self.order(json!({"do":"shell","id":id,"columns":80,"lines":24})));
        self.next("shell", |n| n["shell"] == id && n["value"]["state"] == "open");
    }
    pub(super) fn write(&self, id: u32, text: &str) {
        assert_eq!(unsafe { fx_ssh_type(self.ssh, id, text.as_ptr(), text.len()) }, 1);
    }
    pub(super) fn text(&self, id: u32) -> String {
        extern "C" fn take(to: *mut c_void, data: *const u8, len: usize) {
            let text = String::from_utf8_lossy(unsafe { slice::from_raw_parts(data, len) }).into_owned();
            unsafe { *(to as *mut String) = text };
        }
        let mut text = String::new();
        unsafe { fx_ssh_text(self.ssh, id, 1, 0, 0, (&raw mut text).cast(), take) };
        text
    }
    pub(super) fn shows(&self, id: u32, what: &str) {
        let end = Clock::now() + Duration::from_secs(10);
        while !self.text(id).contains(what) {
            assert!(Clock::now() < end, "{what:?} is not in {:?}", self.text(id));
            thread::sleep(Duration::from_millis(10));
        }
    }
    pub(super) fn files(&self, id: u32, mut order: Value) -> Value {
        order["do"] = json!("files");
        order["id"] = json!(id);
        assert!(self.order(order));
        self.next("files", |n| n["id"] == id)
    }
}
impl Drop for Window {
    fn drop(&mut self) {
        unsafe { fx_ssh_close(self.ssh) };
    }
}

#[derive(Clone, Default)]
pub(super) struct Box_ {
    keys: Vec<PublicKey>,
    /// Asks for a channel nobody allowed.
    rude: bool,
    seen: Arc<Mutex<Vec<String>>>,
    streams: Arc<Mutex<HashMap<ChannelId, Channel<server::Msg>>>>,
    typed: Vec<u8>,
    shells: Vec<ChannelId>,
    /// Its files are those of a server that does some things differently.
    #[cfg(unix)]
    odd: Option<far_tests::Odd>,
}
#[cfg(unix)]
impl Box_ {
    pub(super) fn odd(odd: far_tests::Odd) -> Self {
        Self { odd: Some(odd), ..Default::default() }
    }
}
fn no(methods: &[MethodKind], partial_success: bool) -> Auth {
    Auth::Reject { proceed_with_methods: Some(MethodSet::from(methods)), partial_success }
}
impl server::Handler for Box_ {
    type Error = russh::Error;
    async fn auth_none(&mut self, user: &str) -> Result<Auth, Self::Error> {
        Ok(match user {
            "open" => Auth::Accept,
            "key" => no(&[MethodKind::PublicKey], false),
            _ => no(&[MethodKind::PublicKey, MethodKind::Password], false),
        })
    }
    async fn auth_password(&mut self, user: &str, password: &str) -> Result<Auth, Self::Error> {
        lock(&self.seen).push(format!("password {password}"));
        Ok(match (user, password) {
            ("me", "right") => Auth::Accept,
            ("two", "right") => no(&[MethodKind::KeyboardInteractive], true),
            _ => no(&[MethodKind::Password], false),
        })
    }
    async fn auth_publickey_offered(&mut self, _: &str, offer: server::PublicKeyOffer<'_>) -> Result<Auth, Self::Error> {
        let known = self.keys.iter().any(|k| k.key_data() == offer.public_key.key_data());
        lock(&self.seen).push(format!("offered {known}"));
        Ok(if known { Auth::Accept } else { no(&[MethodKind::PublicKey, MethodKind::Password], false) })
    }
    async fn auth_publickey(&mut self, _: &str, _: server::VerifiedPublicKey<'_>) -> Result<Auth, Self::Error> {
        Ok(Auth::Accept)
    }
    async fn auth_keyboard_interactive<'a>(&mut self, _: &str, _: &str, response: Option<server::Response<'a>>) -> Result<Auth, Self::Error> {
        let Some(mut given) = response else {
            return Ok(Auth::Partial {
                name: "Second step".into(),
                instructions: "Look at your phone.".into(),
                prompts: vec![("Code: ".into(), true)].into(),
            });
        };
        let right = given.next().is_some_and(|code| &code[..] == b"123456");
        Ok(if right { Auth::Accept } else { no(&[MethodKind::KeyboardInteractive], false) })
    }
    async fn channel_open_session(&mut self, channel: Channel<server::Msg>, reply: server::ChannelOpenHandle, session: &mut server::Session) -> Result<(), Self::Error> {
        lock(&self.streams).insert(channel.id(), channel);
        reply.accept().await;
        if self.rude {
            let (handle, seen) = (session.handle(), self.seen.clone());
            tokio::spawn(async move {
                let tries = [
                    ("agent", handle.channel_open_agent().await.is_ok()),
                    ("x11", handle.channel_open_x11("127.0.0.1", 1).await.is_ok()),
                    ("session", handle.channel_open_session().await.is_ok()),
                    ("tunnel", handle.channel_open_forwarded_tcpip("127.0.0.1", 22, "127.0.0.1", 1).await.is_ok()),
                ];
                lock(&seen).extend(tries.map(|(what, open)| format!("{what} {open}")));
            });
        }
        Ok(())
    }
    async fn pty_request(&mut self, channel: ChannelId, term: &str, w: u32, h: u32, _: u32, _: u32, modes: &[(Pty, u32)], session: &mut server::Session) -> Result<(), Self::Error> {
        lock(&self.seen).push(format!("{term} {w}x{h}"));
        lock(&self.seen).extend(modes.iter().map(|(mode, value)| format!("{mode:?} {value}")));
        session.channel_success(channel)
    }
    async fn window_change_request(&mut self, _: ChannelId, w: u32, h: u32, _: u32, _: u32, _: &mut server::Session) -> Result<(), Self::Error> {
        lock(&self.seen).push(format!("size {w}x{h}"));
        Ok(())
    }
    async fn shell_request(&mut self, channel: ChannelId, session: &mut server::Session) -> Result<(), Self::Error> {
        // russh waits for whoever holds a channel to read it.
        lock(&self.streams).remove(&channel);
        self.shells.push(channel);
        session.channel_success(channel)?;
        session.data(channel, "welcome\r\n")?;
        Ok(())
    }
    async fn channel_close(&mut self, _: ChannelId, _: &mut server::Session) -> Result<(), Self::Error> {
        lock(&self.seen).push("closed".into());
        Ok(())
    }
    async fn exec_request(&mut self, channel: ChannelId, data: &[u8], session: &mut server::Session) -> Result<(), Self::Error> {
        session.channel_success(channel)?;
        lock(&self.seen).push(format!("exec {}", String::from_utf8_lossy(data)));
        if data == b"drop" {
            return Err(russh::Error::Disconnect);
        }
        session.data(channel, format!("ran {}", String::from_utf8_lossy(data)))?;
        session.exit_status_request(channel, 0)?;
        session.close(channel)
    }
    async fn data(&mut self, channel: ChannelId, data: &[u8], session: &mut server::Session) -> Result<(), Self::Error> {
        if !self.shells.contains(&channel) {
            return Ok(()); // A task of its own reads it.
        }
        self.typed.extend(data);
        if self.typed.ends_with(b"hush\r") {
            // Nothing is read or answered meanwhile.
            tokio::time::sleep(Duration::from_secs(4)).await;
        }
        session.data(channel, data.to_vec())?;
        if self.typed.ends_with(b"exit\r") {
            session.exit_status_request(channel, 7)?;
            session.close(channel)?;
        } else if self.typed.ends_with(b"bye\r") {
            // Some servers hang up together with the last shell.
            session.exit_status_request(channel, 0)?;
            session.close(channel)?;
            let handle = session.handle();
            tokio::spawn(async move {
                tokio::time::sleep(Duration::from_millis(50)).await;
                let _ = handle.disconnect(Disconnect::ByApplication, "bye".into(), "en".into()).await;
            });
        } else if self.typed.ends_with(b"drop\r") {
            return Err(russh::Error::Disconnect);
        }
        Ok(())
    }
    async fn subsystem_request(&mut self, channel: ChannelId, name: &str, session: &mut server::Session) -> Result<(), Self::Error> {
        let program = ["/usr/libexec/sftp-server", "/usr/lib/openssh/sftp-server", "/usr/lib/ssh/sftp-server"];
        let program = program.into_iter().find(|p| Path::new(p).exists());
        let (Some(program), Some(stream)) = (program.filter(|_| name == "sftp"), lock(&self.streams).remove(&channel)) else {
            return session.channel_failure(channel);
        };
        session.channel_success(channel)?;
        if let Some(odd) = self.odd.clone() {
            let files = far_tests::Few::new(odd);
            russh_sftp::server::run_with_config(stream.into_stream(), files, disk::Disk::config()).await;
            return Ok(());
        }
        // tokio's own process support is no dependency of this crate.
        let (ours, theirs) = std::os::unix::net::UnixStream::pair()?;
        let input = std::os::fd::OwnedFd::from(theirs.try_clone()?);
        let mut child = std::process::Command::new(program)
            .stdin(input)
            .stdout(std::os::fd::OwnedFd::from(theirs))
            .spawn()?;
        ours.set_nonblocking(true)?;
        let mut ours = tokio::net::UnixStream::from_std(ours)?;
        tokio::spawn(async move {
            let _ = copy_bidirectional(&mut stream.into_stream(), &mut ours).await;
            drop(ours);
            let _ = child.wait();
        });
        Ok(())
    }
    async fn channel_open_direct_tcpip(&mut self, channel: Channel<server::Msg>, host: &str, port: u32, _: &str, _: u32, reply: server::ChannelOpenHandle, _: &mut server::Session) -> Result<(), Self::Error> {
        let to = (host.to_owned(), port as u16);
        tokio::spawn(async move {
            match TcpStream::connect(to).await {
                Ok(mut target) => {
                    reply.accept().await;
                    let _ = copy_bidirectional(&mut channel.into_stream(), &mut target).await;
                }
                Err(_) => reply.reject(ChannelOpenFailure::ConnectFailed).await,
            }
        });
        Ok(())
    }
    async fn tcpip_forward(&mut self, address: &str, port: &mut u32, session: &mut server::Session) -> Result<bool, Self::Error> {
        let Ok(listener) = TcpListener::bind((address, *port as u16)).await else {
            return Ok(false);
        };
        *port = listener.local_addr()?.port().into();
        let (handle, address, port) = (session.handle(), address.to_owned(), *port);
        tokio::spawn(async move {
            while let Ok((mut s, _)) = listener.accept().await {
                let Ok(channel) = handle.channel_open_forwarded_tcpip(&*address, port, "127.0.0.1", 9).await else {
                    continue;
                };
                tokio::spawn(async move { copy_bidirectional(&mut channel.into_stream(), &mut s).await });
            }
        });
        Ok(true)
    }
}
pub(super) struct Server {
    pub(super) port: u16,
    seen: Arc<Mutex<Vec<String>>>,
    pub(super) runtime: tokio::runtime::Runtime,
}
impl Server {
    pub(super) fn start(what: Box_) -> Self {
        let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
        let listener = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
        let (port, seen) = (listener.local_addr().unwrap().port(), what.seen.clone());
        let config = Arc::new(server::Config {
            keys: vec![PrivateKey::random(&mut safe_rng(), Algorithm::Ed25519).unwrap()],
            auth_rejection_time: Duration::ZERO,
            ..Default::default()
        });
        runtime.spawn(async move {
            while let Ok((stream, _)) = listener.accept().await {
                let _ = stream.set_nodelay(true);
                let (config, handler) = (config.clone(), Box_ { streams: Default::default(), ..what.clone() });
                tokio::spawn(async move {
                    if let Ok(session) = server::run_stream(config, stream, handler).await {
                        let _ = session.await;
                    }
                });
            }
        });
        Self { port, seen, runtime }
    }
    /// What FluxDesk answers itself, as the door hands visitors over to it.
    #[cfg(unix)]
    pub(super) fn own() -> Self {
        let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
        let listener = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
        let port = listener.local_addr().unwrap().port();
        runtime.spawn(async move {
            while let Ok((stream, _)) = listener.accept().await {
                let _ = stream.set_nodelay(true);
                tokio::spawn(host::serve(stream, host::key(&iroh::SecretKey::from_bytes(&[7; 32])), std::future::pending::<()>()));
            }
        });
        Self { port, seen: Default::default(), runtime }
    }
    fn saw(&self, what: &str) -> bool {
        lock(&self.seen).iter().any(|s| s == what)
    }
    fn waits(&self, what: &str) {
        let end = Clock::now() + Duration::from_secs(10);
        while !self.saw(what) {
            assert!(Clock::now() < end, "{what:?} is not in {:?}", lock(&self.seen));
            thread::sleep(Duration::from_millis(10));
        }
    }
}
pub(super) struct Folder(PathBuf);
impl Folder {
    pub(super) fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!("fluxdesk-ssh-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&path);
        std::fs::create_dir_all(&path).unwrap();
        Self(path.canonicalize().unwrap())
    }
    pub(super) fn at(&self, name: &str) -> String {
        self.0.join(name).to_str().unwrap().to_owned()
    }
}
impl Drop for Folder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}
pub(super) fn settings(server: &Server, folder: &Folder, user: &str) -> Value {
    // `only` keeps the keys of whoever runs this test out of it.
    json!({"host":"127.0.0.1","port":server.port,"user":user,"only":true,"keys":[folder.at("none")],"trusted":folder.at("trusted")})
}
pub(super) fn trust(window: &Window) {
    let q = window.question("hostkey");
    assert_eq!(q["changed"], false);
    window.answer(&q, json!({"trust":"always"}));
}

#[test]
fn password_shell_sizes_exit_and_a_known_key() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("shell"));
    let w = Window::open(settings(&server, &folder, "me"));
    let q = w.question("hostkey");
    assert!(q["fingerprint"].as_str().unwrap().starts_with("SHA256:"));
    assert!(lock(&server.seen).is_empty(), "nothing before the key is trusted");
    w.answer(&q, json!({"trust":"always"}));
    let q = w.question("password");
    assert_eq!((q["user"].as_str(), q["again"].as_bool()), (Some("me"), Some(false)));
    w.answer(&q, json!({"text":"wrong"}));
    let q = w.question("password");
    assert_eq!(q["again"], true);
    w.answer(&q, json!({"text":"right"}));
    let ready = w.state("ready");
    assert!(ready["facts"]["exchange"].as_str().unwrap().contains("mlkem"), "{ready}");
    w.shell(1);
    w.shows(1, "welcome");
    assert!(server.saw("xterm-256color 80x24"));
    w.write(1, "héllo");
    w.shows(1, "héllo");
    unsafe { fx_ssh_resize(w.ssh, 1, 100, 30, 8, 16) };
    server.waits("size 100x30");
    w.write(1, "exit\r");
    let end = w.next("shell", |n| n["value"]["state"] == "ended");
    assert_eq!(end["value"]["status"], 7);
    assert!(w.order(json!({"do":"shell","id":2,"command":"uptime"})));
    w.next("shell", |n| n["shell"] == 2 && n["value"]["status"] == 0);
    w.shows(2, "ran uptime");
    drop(w);
    // Now the key is known, and a password given in advance is enough.
    let mut again = settings(&server, &folder, "me");
    again["password"] = json!("right");
    Window::open(again).state("ready");
}
#[test]
fn a_changed_key_stops_everything() {
    let folder = Folder::new("changed");
    let server = Server::start(Box_::default());
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    drop(w);
    // Another computer answers in its place.
    let other = Server::start(Box_::default());
    let list = std::fs::read_to_string(folder.at("trusted")).unwrap();
    std::fs::write(folder.at("trusted"), list.replace(&server.port.to_string(), &other.port.to_string())).unwrap();
    let w = Window::open(settings(&other, &folder, "me"));
    let q = w.question("hostkey");
    assert_eq!(q["changed"], true);
    assert!(q["old"].as_str().unwrap().starts_with("SHA256:") && q["old"] != q["fingerprint"]);
    w.answer(&q, json!({"cancel":true}));
    assert!(w.state("closed")["text"].as_str().unwrap().contains("not trusted"));
    assert!(lock(&other.seen).is_empty());
}
#[test]
fn a_code_after_the_password() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("code"));
    let mut s = settings(&server, &folder, "two");
    s["password"] = json!("right");
    let w = Window::open(s);
    trust(&w);
    let q = w.question("prompts");
    assert_eq!(q["prompts"], json!([{"text":"Code: ","echo":true}]));
    assert_eq!((q["password"].as_bool(), q["name"].as_str()), (Some(false), Some("Second step")));
    w.answer(&q, json!({"texts":["123456"]}));
    w.state("ready");
}
#[test]
fn keys_are_locked_until_they_are_of_use() {
    let folder = Folder::new("keys");
    let make = |name: &str, phrase: &str| keygen(&folder.at(name), phrase, "me@here").unwrap();
    let (right, _wrong) = (make("right", "open sesame"), make("wrong", "never asked"));
    assert!(right.starts_with("ssh-ed25519 ") && right.ends_with(" me@here"));
    assert!(keygen(&folder.at("right"), "", "").unwrap_err().contains("already"));
    #[cfg(unix)]
    assert_eq!(std::os::unix::fs::PermissionsExt::mode(&std::fs::metadata(folder.at("right")).unwrap().permissions()) & 0o777, 0o600);
    let server = Server::start(Box_ { keys: vec![right.parse().unwrap()], ..Default::default() });
    let mut s = settings(&server, &folder, "key");
    s["keys"] = json!([folder.at("wrong"), folder.at("right")]);
    let w = Window::open(s);
    trust(&w);
    let q = w.question("passphrase");
    assert!(q["key"].as_str().unwrap().ends_with("right"));
    w.answer(&q, json!({"text":"no"}));
    let q = w.question("passphrase");
    assert_eq!(q["again"], true);
    w.answer(&q, json!({"text":"open sesame"}));
    w.state("ready");
}
#[test]
#[cfg(unix)]
fn tunnels_in_every_direction() {
    tunnels_with(Server::start(Box_::default()), Folder::new("tunnels"));
}
#[cfg(unix)]
pub(super) fn tunnels_with(server: Server, folder: Folder) {
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let echo = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
    let to = echo.local_addr().unwrap().port();
    runtime.spawn(async move {
        while let Ok((mut s, _)) = echo.accept().await {
            tokio::spawn(async move {
                let (mut r, mut w) = s.split();
                tokio::io::copy(&mut r, &mut w).await
            });
        }
    });
    let open = |id: u32, kind: &str| {
        assert!(w.order(json!({"do":"tunnel","id":id,"kind":kind,"host":"127.0.0.1","to":to})));
        w.next("tunnel", |n| n["id"] == id && n["port"].is_u64())["port"].as_u64().unwrap() as u16
    };
    let ports = [open(1, "local"), open(2, "remote"), open(3, "dynamic")];
    runtime.block_on(async {
        for (i, port) in ports.into_iter().enumerate() {
            let mut s = TcpStream::connect(("127.0.0.1", port)).await.unwrap();
            if i == 2 {
                s.write_all(&[5, 1, 0]).await.unwrap();
                let mut answer = [0u8; 2];
                s.read_exact(&mut answer).await.unwrap();
                s.write_all(&[&[5, 1, 0, 1, 127, 0, 0, 1][..], &to.to_be_bytes()].concat()).await.unwrap();
                let mut answer = [0u8; 10];
                s.read_exact(&mut answer).await.unwrap();
                assert_eq!(answer[1], 0);
            }
            let data: Vec<u8> = (0..1_000_000u32).map(|n| (n >> 3) as u8).collect();
            let (mut r, mut w) = s.into_split();
            let sent = data.clone();
            let writer = tokio::spawn(async move { w.write_all(&sent).await.unwrap(); w });
            let mut back = vec![0u8; data.len()];
            timeout(Duration::from_secs(20), r.read_exact(&mut back)).await.expect("in time").unwrap();
            assert!(back == data, "tunnel {i}");
            drop(writer.await);
        }
    });
    // A closed one no longer listens, and a taken port says so.
    let taken = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let port = taken.local_addr().unwrap().port();
    assert!(w.order(json!({"do":"tunnel","id":4,"kind":"local","port":port,"host":"x","to":1})));
    assert!(w.next("tunnel", |n| n["id"] == 4)["error"].as_str().unwrap().contains("in use"));
    assert!(w.order(json!({"do":"end-tunnel","id":1})));
    let end = Clock::now() + Duration::from_secs(5);
    while std::net::TcpStream::connect(("127.0.0.1", ports[0])).is_ok() {
        assert!(Clock::now() < end);
        thread::sleep(Duration::from_millis(20));
    }
}
#[test]
fn comes_back_after_a_lost_connection() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("back"));
    let w = Window::open(settings(&server, &folder, "me"));
    trust(&w);
    let q = w.question("password");
    w.answer(&q, json!({"text":"right"}));
    w.state("ready");
    w.shell(1);
    w.shows(1, "welcome");
    assert!(w.order(json!({"do":"tunnel","id":1,"kind":"local","host":"127.0.0.1","to":server.port})));
    let port = w.next("tunnel", |n| n["port"].is_u64())["port"].as_u64().unwrap();
    assert!(port > 0);
    w.write(1, "drop\r");
    w.state("lost");
    // Without another question.
    w.state("ready");
    w.next("shell", |n| n["shell"] == 1 && n["value"]["state"] == "open");
    w.next("tunnel", |n| n["port"].is_u64());
    w.shows(1, "Connected again");
    w.shows(1, "new shell.\nwelcome");
    // What was there stays above the new shell's own welcome.
    let text = w.text(1);
    assert!(text.find("welcome") < text.find("Connected again") && text.matches("welcome").count() > 1, "{text}");
    w.write(1, "again");
    w.shows(1, "again");
}
/// Ctrl+S must not stop a terminal for good, as it would by default.
#[test]
fn nothing_typed_freezes_a_terminal() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("flow"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    server.waits("IXON 0");
    server.waits("IXANY 1");
}
/// A server that does not answer looks like a frozen window, so the window has to know.
#[test]
fn silence_is_told_and_ends() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("silence"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    w.write(1, "a");
    w.shows(1, "a");
    thread::sleep(Duration::from_millis(2000));
    assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "silent"), "nothing was silent");
    w.write(1, "hush\r");
    assert_eq!(w.next("silent", |_| true)["silent"], true);
    // It answers again: the same shell goes on, with what was typed meanwhile.
    w.write(1, "later");
    assert_eq!(w.next("silent", |_| true)["silent"], false);
    w.shows(1, "later");
    assert_eq!(count(&server, "xterm-256color 80x24"), 1);
    // The person need not wait for an answer.
    w.write(1, "hush\r");
    assert_eq!(w.next("silent", |_| true)["silent"], true);
    let begun = Clock::now();
    assert!(w.order(json!({"do":"reconnect"})));
    w.state("lost");
    w.state("ready");
    w.next("shell", |n| n["shell"] == 1 && n["value"]["state"] == "open");
    assert!(begun.elapsed() < Duration::from_secs(3), "{:?}", begun.elapsed());
    w.shows(1, "Connected again");
    w.write(1, "alive");
    w.shows(1, "alive");
}
/// Whoever says no while it comes back is not asked again and again.
#[test]
fn a_refusal_ends_coming_back() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("refusal"));
    let w = Window::open(settings(&server, &folder, "me"));
    let q = w.question("hostkey");
    w.answer(&q, json!({"trust":"once"}));
    let q = w.question("password");
    w.answer(&q, json!({"text":"right"}));
    w.state("ready");
    w.shell(1);
    w.write(1, "drop\r");
    w.state("lost");
    let q = w.question("hostkey");
    w.answer(&q, json!({"cancel":true}));
    w.state("closed");
    thread::sleep(Duration::from_millis(2500));
    assert!(!lock(&w.watch.news).iter().any(|n| n["event"] == "question"), "asked again");
}
fn count(server: &Server, what: &str) -> usize {
    lock(&server.seen).iter().filter(|s| *s == what).count()
}
#[test]
fn a_command_runs_only_once() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("once"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    // Something else that is to come back keeps the connection coming back.
    w.shell(1);
    assert!(w.order(json!({"do":"shell","id":2,"command":"drop"})));
    let end = w.next("shell", |n| n["shell"] == 2 && n["value"]["state"] != "open");
    assert!(end["value"]["text"].as_str().unwrap().contains("not run it again"), "{end}");
    w.state("ready");
    w.next("shell", |n| n["shell"] == 1 && n["value"]["state"] == "open");
    thread::sleep(Duration::from_millis(500));
    assert_eq!(count(&server, "exec drop"), 1);
}
#[test]
fn a_shell_that_ended_stays_closed() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("bye"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    w.write(1, "bye\r");
    assert_eq!(w.next("shell", |n| n["value"]["state"] == "ended")["value"]["status"], 0);
    w.state("closed");
    thread::sleep(Duration::from_millis(1500));
    assert_eq!(count(&server, "xterm-256color 80x24"), 1);
}
#[test]
fn closing_a_tab_ends_what_runs_there() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("tab"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    assert_eq!(count(&server, "closed"), 0);
    // Its screen with all its lines goes too, not only with the connection.
    let slot = Arc::downgrade(&lock(&unsafe { &*w.ssh }.shared.slots)[&1]);
    assert!(w.order(json!({"do":"end-shell","id":1})));
    server.waits("closed");
    let end = Clock::now() + Duration::from_secs(10);
    while slot.upgrade().is_some() {
        assert!(Clock::now() < end, "the terminal is kept");
        thread::sleep(Duration::from_millis(10));
    }
}
#[test]
fn a_silent_server_is_given_up() {
    let folder = Folder::new("silent");
    // Accepts and never says a word.
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let port = listener.local_addr().unwrap().port();
    let open = || {
        Window::open(json!({"host":"127.0.0.1","port":port,"user":"me","only":true,"keys":[folder.at("none")],"trusted":folder.at("trusted")}))
    };
    let begun = Clock::now();
    let w = open();
    assert!(w.state("closed")["text"].as_str().unwrap().contains("stopped answering"));
    assert!(begun.elapsed() < Duration::from_secs(5));
    // The person need not wait for that.
    let w = open();
    w.state("connecting");
    let begun = Clock::now();
    assert!(w.order(json!({"do":"stay"})));
    w.state("closed");
    assert!(begun.elapsed() < Duration::from_secs(1));
}
/// A network that dies while there is much to send is noticed too.
#[test]
fn a_dead_network_is_noticed_during_a_write() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("dead"));
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let middle = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
    let port = middle.local_addr().unwrap().port();
    let dead = Arc::new(AtomicBool::new(false));
    let (over, to) = (dead.clone(), server.port);
    runtime.spawn(async move {
        while let Ok((near, _)) = middle.accept().await {
            let far = TcpStream::connect(("127.0.0.1", to)).await.unwrap();
            let ((mut a, mut b), (mut c, mut d)) = (near.into_split(), far.into_split());
            async fn pass(from: &mut (impl AsyncRead + Unpin), to: &mut (impl AsyncWrite + Unpin), over: Arc<AtomicBool>) {
                let mut piece = [0u8; 16384];
                loop {
                    if over.load(Relaxed) {
                        std::future::pending::<()>().await;
                    }
                    match from.read(&mut piece).await {
                        Ok(n) if n > 0 && to.write_all(&piece[..n]).await.is_ok() => {}
                        _ => return,
                    }
                }
            }
            let (one, two) = (over.clone(), over.clone());
            tokio::spawn(async move { pass(&mut a, &mut d, one).await });
            tokio::spawn(async move { pass(&mut c, &mut b, two).await });
        }
    });
    let mut s = settings(&server, &folder, "open");
    s["port"] = json!(port);
    s["keepalive"] = json!(1);
    let w = Window::open(s);
    trust(&w);
    w.state("ready");
    w.shell(1);
    dead.store(true, Relaxed);
    // More than any buffer on the way holds.
    let line = "x".repeat(65536);
    for _ in 0..64 {
        w.write(1, &line);
    }
    let begun = Clock::now();
    w.state("lost");
    assert!(begun.elapsed() < Duration::from_secs(12), "{:?}", begun.elapsed());
}
#[test]
fn through_another_computer() {
    let (first, last, folder) = (Server::start(Box_::default()), Server::start(Box_::default()), Folder::new("jump"));
    let mut s = settings(&last, &folder, "me");
    s["password"] = json!("right");
    s["jumps"] = json!([{"host":"127.0.0.1","port":first.port,"user":"open","only":true,"keys":[folder.at("none")]}]);
    let w = Window::open(s);
    trust(&w);
    trust(&w);
    w.state("ready");
    assert!(last.saw("password right") && !first.saw("password right"));
    // The one behind it does not exist.
    let mut s = settings(&last, &folder, "me");
    s["port"] = json!(1);
    s["jumps"] = json!([{"host":"127.0.0.1","port":first.port,"user":"open","only":true,"keys":[folder.at("none")]}]);
    let w = Window::open(s);
    assert!(w.state("closed")["text"].as_str().unwrap().contains("could not reach"));
}
#[test]
fn a_server_opens_nothing_by_itself() {
    let (server, folder) = (Server::start(Box_ { rude: true, ..Default::default() }), Folder::new("rude"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    for what in ["agent", "x11", "session", "tunnel"] {
        server.waits(&format!("{what} false"));
    }
    w.write(1, "still here");
    w.shows(1, "still here");
}
#[test]
#[cfg(unix)]
fn files_there_and_back() {
    files_with(Server::start(Box_::default()), Folder::new("files"));
}
#[cfg(unix)]
pub(super) fn files_with(server: Server, folder: Folder) {
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    let write = |name: &str, data: &[u8]| {
        std::fs::create_dir_all(Path::new(&folder.at(name)).parent().unwrap()).unwrap();
        std::fs::write(folder.at(name), data).unwrap();
    };
    let big: Vec<u8> = (0..9_000_011u64).map(|n| (n.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 40) as u8).collect();
    write("here/tree/big.bin", &big);
    write("here/tree/empty", b"");
    write("here/tree/deep/é (1).txt", b"text");
    std::fs::set_permissions(folder.at("here/tree/empty"), std::os::unix::fs::PermissionsExt::from_mode(0o755)).unwrap();
    std::os::unix::fs::symlink("..", folder.at("here/tree/deep/up")).unwrap();
    std::fs::create_dir(folder.at("there")).unwrap();
    std::fs::create_dir(folder.at("back")).unwrap();
    let up = w.files(1, json!({"act":"upload","items":[folder.at("here/tree")],"path":folder.at("there")}));
    assert_eq!((up["files"].as_u64(), up["bytes"].as_u64()), (Some(3), Some(9_000_015)), "{up}");
    assert_eq!(up["skipped"], json!(["up: a link to a folder"]));
    let list = w.files(2, json!({"act":"list","path":folder.at("there/tree")}));
    let row = |name: &str| list["rows"].as_array().unwrap().iter().find(|r| r["name"] == name).unwrap().clone();
    assert_eq!((row("deep")["kind"].as_str(), row("big.bin")["size"].as_u64()), (Some("folder"), Some(9_000_011)));
    assert_eq!(list["rows"].as_array().unwrap().len(), 3, "no part is left behind");
    let down = w.files(3, json!({"act":"download","items":[folder.at("there/tree")],"to":folder.at("back")}));
    assert_eq!(down["skipped"], json!([]), "{down}");
    for name in ["big.bin", "empty", "deep/é (1).txt"] {
        let read = |from: &str| std::fs::read(folder.at(&format!("{from}/tree/{name}"))).unwrap();
        assert!(read("here") == read("back"), "{name}");
    }
    let info = |name: &str| std::fs::metadata(folder.at(name)).unwrap();
    assert_ne!(std::os::unix::fs::PermissionsExt::mode(&info("back/tree/empty").permissions()) & 0o100, 0);
    let seconds = |name: &str| info(name).modified().unwrap().duration_since(std::time::UNIX_EPOCH).unwrap().as_secs();
    assert_eq!(seconds("here/tree/big.bin"), seconds("back/tree/big.bin"));
    // A file that is there already: keep both, replace, leave.
    write("here/note.txt", b"new");
    write("there/note.txt", b"old!");
    for (id, choice, there, second) in [(4, "keep", "old!", true), (5, "skip", "old!", true), (6, "replace", "new", true)] {
        assert!(w.order(json!({"do":"files","id":id,"act":"upload","items":[folder.at("here/note.txt")],"path":folder.at("there")})));
        let q = w.question("exists");
        assert_eq!(q["name"], "note.txt");
        w.answer(&q, json!({"choice":choice,"all":false}));
        let end = w.next("files", |n| n["id"] == id);
        assert!(end["error"].is_null(), "{end}");
        assert_eq!(std::fs::read_to_string(folder.at("there/note.txt")).unwrap(), there);
        assert_eq!(Path::new(&folder.at("there/note (2).txt")).exists(), second);
    }
    // Names, permissions and removal. A link goes, what it leads to stays.
    assert!(w.files(7, json!({"act":"mkdir","path":folder.at("there/new")}))["error"].is_null());
    assert!(w.files(8, json!({"act":"rename","path":folder.at("there/new"),"to":folder.at("there/tree")}))["error"].as_str().unwrap().contains("already"));
    assert!(w.files(9, json!({"act":"chmod","items":[folder.at("there/note.txt")],"mode":0o600}))["error"].is_null());
    assert_eq!(std::os::unix::fs::PermissionsExt::mode(&info("there/note.txt").permissions()) & 0o777, 0o600);
    std::os::unix::fs::symlink(folder.at("here"), folder.at("there/tree/link")).unwrap();
    assert!(w.files(10, json!({"act":"remove","items":[folder.at("there/tree")]}))["error"].is_null());
    assert!(!Path::new(&folder.at("there/tree")).exists() && Path::new(&folder.at("here/note.txt")).exists());
    assert!(w.files(11, json!({"act":"list","path":folder.at("nowhere")}))["error"].as_str().unwrap().contains("not there"));
    // Private files stay private, on both sides, and a folder that cannot be
    // read is left out without ending the rest.
    write("here/private/key", b"secret");
    write("here/private/shut/x", b"x");
    write("here/private/z", b"z");
    let modes = |name: &str, mode: u32| std::fs::set_permissions(folder.at(name), std::os::unix::fs::PermissionsExt::from_mode(mode)).unwrap();
    modes("here/private/key", 0o600);
    modes("here/private/z", 0o666);
    modes("here/private/shut", 0);
    let bits = |name: &str| std::os::unix::fs::PermissionsExt::mode(&info(name).permissions()) & 0o777;
    for (id, act, from, to) in [(20, "upload", "here", "there"), (21, "download", "here", "back")] {
        let end = w.files(id, json!({"act":act,"items":[folder.at(&format!("{from}/private"))],"path":folder.at(to),"to":folder.at(to)}));
        assert!(end["error"].is_null() && end["files"] == 2 && end["skipped"].as_array().unwrap().len() == 1, "{end}");
        assert_eq!((bits(&format!("{to}/private/key")), bits(&format!("{to}/private/z"))), (0o600, 0o644));
    }
    modes("here/private/shut", 0o755);
    // Stopping leaves at most what another try goes on with, and that try
    // leaves nothing.
    std::fs::create_dir(folder.at("stopped")).unwrap();
    for (id, act, from, to) in [(22, "upload", "here", "stopped"), (32, "download", "here", "there")] {
        let order = |id: u32, again: bool| json!({"do":"files","id":id,"act":act,"items":[folder.at(&format!("{from}/tree"))],"path":folder.at(to),"to":folder.at(to),"again":again});
        assert!(w.order(order(id, false)));
        w.next("progress", |n| n["id"] == id);
        assert!(w.order(json!({"do":"files","id":id,"act":"cancel"})));
        let end = w.next("files", |n| n["id"] == id);
        thread::sleep(Duration::from_millis(400));
        let left = || -> Vec<String> {
            let all = std::fs::read_dir(folder.at(&format!("{to}/tree"))).into_iter().flatten().flatten();
            all.map(|e| e.file_name().to_string_lossy().into_owned()).filter(|n| n.contains("part")).collect()
        };
        assert!(left().len() <= 1 && left().iter().all(|n| n.starts_with(".big.bin.") && n.ends_with(".fluxpart")), "{:?} {end}", left());
        assert!(w.order(order(id + 1, true)));
        let end = w.next("files", |n| n["id"] == id + 1);
        assert!(end["error"].is_null() && left().is_empty(), "{end} {:?}", left());
        assert!(std::fs::read(folder.at(&format!("{to}/tree/big.bin"))).unwrap() == big);
    }
}
#[test]
fn a_flood_does_not_hold_up_typing() {
    // More than a screen can show, while a key is pressed.
    let (server, folder) = (Server::start(Box_::default()), Folder::new("flood"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    let line = "x".repeat(79) + "\r\n";
    for _ in 0..if cfg!(debug_assertions) { 20 } else { 400 } {
        w.write(1, &line.repeat(200));
    }
    w.write(1, "END");
    w.shows(1, "END");
    let pictures = lock(&w.watch.news).iter().filter(|n| n["event"] == "picture").count();
    assert_eq!(pictures, 1, "one notice until the window takes the picture");
}
/// Both sides have more to say than fits on the way, and neither may wait for
/// the other to listen first.
#[test]
#[cfg(unix)]
fn full_load_in_both_directions() {
    load_with(Server::start(Box_::default()), Folder::new("load"));
}
#[cfg(unix)]
pub(super) fn load_with(server: Server, folder: Folder) {
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    const ALL: usize = if cfg!(debug_assertions) { 24 } else { 96 } * 1024 * 1024;
    async fn talk(s: TcpStream) {
        let (mut r, mut w) = s.into_split();
        let writer = tokio::spawn(async move {
            let piece: Vec<u8> = (0..65_536u32).map(|n| (n % 251) as u8).collect();
            for _ in 0..ALL / piece.len() {
                w.write_all(&piece).await.unwrap();
            }
            w
        });
        let (mut piece, mut got) = (vec![0u8; 65_536], 0);
        while got < ALL {
            let n = r.read(&mut piece).await.unwrap();
            assert!(n > 0 && piece[..n].iter().enumerate().all(|(i, b)| *b == ((got + i) % 65_536 % 251) as u8), "at {got}");
            got += n;
        }
        writer.await.unwrap();
    }
    let (to, far) = runtime.block_on(async {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let to = listener.local_addr().unwrap().port();
        (to, tokio::spawn(async move { talk(listener.accept().await.unwrap().0).await }))
    });
    assert!(w.order(json!({"do":"tunnel","id":1,"kind":"local","host":"127.0.0.1","to":to})));
    let port = w.next("tunnel", |n| n["port"].is_u64())["port"].as_u64().unwrap() as u16;
    runtime.block_on(async {
        let near = async { talk(TcpStream::connect(("127.0.0.1", port)).await.unwrap()).await };
        timeout(Duration::from_secs(40), async { (near.await, far.await.unwrap()) }).await.expect("no standstill");
    });
}
/// A program here that stops reading, such as a paused download, holds up its
/// own tunnel and nothing else. What it left waiting still arrives in full.
#[test]
fn a_paused_tunnel_leaves_the_terminal_alone() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("paused"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    w.shell(1);
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let source = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
    let to = source.local_addr().unwrap().port();
    const ALL: usize = 48 * 1024 * 1024;
    let sent = Arc::new(std::sync::atomic::AtomicUsize::new(0));
    let count = sent.clone();
    runtime.spawn(async move {
        let (mut s, _) = source.accept().await.unwrap();
        for i in 0..ALL / 65536 {
            s.write_all(&vec![i as u8; 65536]).await.unwrap();
            count.fetch_add(65536, Relaxed);
        }
    });
    assert!(w.order(json!({"do":"tunnel","id":1,"kind":"local","host":"127.0.0.1","to":to})));
    let port = w.next("tunnel", |n| n["port"].is_u64())["port"].as_u64().unwrap() as u16;
    let mut paused = std::net::TcpStream::connect(("127.0.0.1", port)).unwrap();
    // Until nothing moves anymore.
    let mut before = usize::MAX;
    while before != sent.load(Relaxed) || before == 0 {
        before = sent.load(Relaxed);
        thread::sleep(Duration::from_millis(300));
    }
    assert!(before < ALL, "the source waits for the reader");
    for i in 0..20 {
        w.write(1, &format!("alive{i}."));
        w.shows(1, &format!("alive{i}."));
    }
    let mut data = vec![0u8; ALL];
    paused.set_read_timeout(Some(Duration::from_secs(20))).unwrap();
    std::io::Read::read_exact(&mut paused, &mut data).unwrap();
    assert!(data.chunks(65536).enumerate().all(|(i, c)| c.iter().all(|b| *b == i as u8)));
}
/// A tunnel that goes on after a pause gets its share beside a busy one.
#[test]
fn a_resumed_tunnel_flows_beside_a_steady_one() {
    let (server, folder) = (Server::start(Box_::default()), Folder::new("resumed"));
    let w = Window::open(settings(&server, &folder, "open"));
    trust(&w);
    w.state("ready");
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(3).enable_all().build().unwrap();
    let source = runtime.block_on(TcpListener::bind("127.0.0.1:0")).unwrap();
    let to = source.local_addr().unwrap().port();
    runtime.spawn(async move {
        while let Ok((mut s, _)) = source.accept().await {
            tokio::spawn(async move {
                // The first byte says which one it is to be.
                let steady = s.read_u8().await.is_ok_and(|b| b == 1);
                loop {
                    let piece = vec![7u8; if steady { 1024 } else { 65536 }];
                    if s.write_all(&piece).await.is_err() {
                        return;
                    }
                    if steady {
                        tokio::time::sleep(Duration::from_millis(1)).await;
                    }
                }
            });
        }
    });
    assert!(w.order(json!({"do":"tunnel","id":1,"kind":"local","host":"127.0.0.1","to":to})));
    let port = w.next("tunnel", |n| n["port"].is_u64())["port"].as_u64().unwrap() as u16;
    runtime.block_on(async {
        let mut steady = TcpStream::connect(("127.0.0.1", port)).await.unwrap();
        steady.write_all(&[1]).await.unwrap();
        tokio::spawn(async move { tokio::io::copy(&mut steady, &mut tokio::io::sink()).await });
        let mut paused = TcpStream::connect(("127.0.0.1", port)).await.unwrap();
        paused.write_all(&[2]).await.unwrap();
        tokio::time::sleep(Duration::from_millis(1200)).await;
        let (mut piece, mut got, mut worst) = (vec![0u8; 65536], 0, Duration::ZERO);
        while got < 40 * 1024 * 1024 {
            let begun = Clock::now();
            got += paused.read(&mut piece).await.unwrap();
            worst = worst.max(begun.elapsed());
        }
        assert!(worst < Duration::from_millis(400), "{worst:?}");
    });
}
#[test]
fn nonsense_settings_are_refused() {
    for bad in [json!({}), json!({"host":"x","port":0,"user":"me","trusted":"/x"}), json!({"host":"x","port":22,"user":"","trusted":"/x"}),
        json!({"host":"x","port":22,"user":"me"}), json!({"host":"x","port":22,"user":"me","trusted":"/x","door":{"peer":"00"}})] {
        let text = bad.to_string();
        assert!(unsafe { fx_ssh_open(text.as_ptr(), text.len(), 0, watch) }.is_null(), "{bad}");
    }
    let folder = Folder::new("nobody");
    let w = Window::open(json!({"host":"127.0.0.1","port":1,"user":"me","only":true,"trusted":folder.at("t")}));
    assert!(w.state("closed")["text"].as_str().unwrap().contains("nothing answers"));
    let _ = join(tokio::io::empty(), tokio::io::sink());
}
