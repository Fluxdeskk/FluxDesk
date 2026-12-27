//! What FluxDesk answers itself, with the same client the windows use and,
//! where that asks for too little, with one that says anything it likes.
use super::{
    door::{fx_door_allow, fx_door_close, fx_door_open},
    far_tests::far,
    program::STAGE,
    tests::{Folder, Server, Window, files_with, load_with, settings, trust, tunnels_with},
    *,
};
use russh::client::Handler;
use std::{path::Path, time::Instant as Clock};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    net::TcpListener,
};

fn home() -> PathBuf {
    std::env::temp_dir().join(format!("fluxdesk-ssh-home-{}", std::process::id()))
}
/// The same home and a plain shell for every test, whoever runs them.
pub(super) fn stage() -> PathBuf {
    extern "C" fn clean() {
        let _ = std::fs::remove_dir_all(home());
    }
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| {
        unsafe { libc::atexit(clean) };
    });
    let home = home();
    std::fs::create_dir_all(&home).unwrap();
    let home = home.canonicalize().unwrap();
    *lock(&STAGE) = Some(home.clone());
    home
}
fn enter(server: &Server, folder: &Folder) -> Window {
    let w = Window::open(settings(server, folder, "whoever"));
    trust(&w);
    w.state("ready");
    w
}
fn until(what: &str, done: impl Fn() -> bool) {
    let end = Clock::now() + Duration::from_secs(10);
    while !done() {
        assert!(Clock::now() < end, "{what}");
        thread::sleep(Duration::from_millis(10));
    }
}

/// Whether this process has that file open.
fn is_open(path: &str) -> bool {
    (0..4096).any(|fd| {
        #[cfg(target_vendor = "apple")]
        {
            let mut name = [0u8; 1024];
            let known = unsafe { libc::fcntl(fd, libc::F_GETPATH, name.as_mut_ptr()) } != -1;
            known && name.split(|b| *b == 0).next() == Some(path.as_bytes())
        }
        #[cfg(not(target_vendor = "apple"))]
        std::fs::read_link(format!("/proc/self/fd/{fd}")).is_ok_and(|p| p == Path::new(path))
    })
}
/// A message of SFTP, and a text in one.
fn packet(kind: u8, body: &[u8]) -> Vec<u8> {
    [&(body.len() as u32 + 1).to_be_bytes()[..], &[kind], body].concat()
}
fn packed(text: &[u8]) -> Vec<u8> {
    [&(text.len() as u32).to_be_bytes()[..], text].concat()
}

/// A client without manners.
struct Any;
impl Handler for Any {
    type Error = russh::Error;
    async fn check_server_key(&mut self, _: &PublicKeyOrCertificate) -> Result<bool, Self::Error> {
        Ok(true)
    }
    async fn server_channel_open_forwarded_tcpip(
        &mut self,
        channel: Channel<Msg>,
        _: &str,
        _: u32,
        _: &str,
        _: u32,
        reply: ChannelOpenHandle,
        _: &mut Session,
    ) -> Result<(), Self::Error> {
        reply.accept().await;
        tokio::spawn(async move { channel.data(&b"from the client"[..]).await });
        Ok(())
    }
}
async fn any(port: u16) -> Handle<Any> {
    any_through(TcpStream::connect(("127.0.0.1", port)).await.unwrap()).await
}
async fn any_through(stream: impl Stream + 'static) -> Handle<Any> {
    let mut client = client::connect_stream(Default::default(), stream, Any).await.unwrap();
    assert!(client.authenticate_none("nobody").await.unwrap().success());
    client
}
#[derive(Default, Debug)]
struct Said {
    out: Vec<u8>,
    err: Vec<u8>,
    code: Option<u32>,
    signal: Option<String>,
    refused: bool,
}
async fn hear(channel: &mut Channel<Msg>) -> Said {
    let mut said = Said::default();
    while let Some(message) = timeout(Duration::from_secs(20), channel.wait()).await.expect("in time") {
        match message {
            ChannelMsg::Data { data } => said.out.extend_from_slice(&data),
            ChannelMsg::ExtendedData { data, .. } => said.err.extend_from_slice(&data),
            ChannelMsg::ExitStatus { exit_status } => said.code = Some(exit_status),
            ChannelMsg::ExitSignal { signal_name, .. } => said.signal = Some(format!("{signal_name:?}")),
            ChannelMsg::Failure => said.refused = true,
            _ => {}
        }
    }
    said
}
async fn run(client: &Handle<Any>, command: &[u8], input: &[u8]) -> Said {
    let mut channel = client.channel_open_session().await.unwrap();
    channel.exec(true, command).await.unwrap();
    // Both at once, as it may answer before it has read everything.
    let (input, mut to) = (input.to_vec(), channel.make_writer());
    let typing = tokio::spawn(async move {
        let _ = to.write_all(&input).await;
        let _ = to.shutdown().await;
    });
    let said = hear(&mut channel).await;
    typing.abort();
    said
}

#[test]
fn a_shell_of_its_own() {
    let home = stage();
    let (server, folder) = (Server::own(), Folder::new("own-shell"));
    let w = enter(&server, &folder);
    w.shell(1);
    w.write(1, "echo at:$(pwd) size:$(stty size) term:$TERM tty:$SSH_TTY\r");
    w.shows(1, &format!("at:{} size:24 80 term:xterm-256color tty:/dev/", home.display()));
    unsafe { fx_ssh_resize(w.ssh, 1, 100, 30, 8, 16) };
    until("the new size", || {
        w.write(1, "echo now:$(stty size)\r");
        thread::sleep(Duration::from_millis(100));
        w.text(1).contains("now:30 100")
    });
    // The client's habits: Ctrl+S reaches programs, and letters are UTF-8.
    w.write(1, "stty -a | tr ' ;' '\\n\\n' | grep -E '^-?(ixon|iutf8|echo)$' | tr '\\n' '+'\r");
    w.shows(1, "echo+");
    let text = w.text(1);
    assert!(text.contains("-ixon+") && text.contains("+iutf8") || text.contains("iutf8+"), "{text}");
    w.write(1, "printf 'gr\\303\\274\\303\\237 %s\\n' \"$LANG\"\r");
    w.shows(1, "grüß ");
    assert!(w.text(1).contains("UTF-8"), "{}", w.text(1));
    w.write(1, "exit 7\r");
    assert_eq!(w.next("shell", |n| n["value"]["state"] == "ended")["value"]["status"], 7);
    w.shell(2);
    w.write(2, "kill -KILL $$\r");
    assert_eq!(w.next("shell", |n| n["shell"] == 2 && n["value"]["state"] == "ended")["value"]["signal"], "KILL");
    // A command in a terminal, and a key that ends it there.
    assert!(w.order(json!({"do":"shell","id":3,"command":"test -t 0 && echo a terminal; exit 4"})));
    assert_eq!(w.next("shell", |n| n["shell"] == 3 && n["value"]["state"] == "ended")["value"]["status"], 4);
    w.shows(3, "a terminal");
    w.shell(4);
    w.write(4, "echo ready:$((1+1)); sleep 100; echo stopped:$?\r");
    w.shows(4, "ready:2");
    // More than once, as nobody can say when the program is there.
    until("Ctrl+C ends it", || {
        w.write(4, "\x03");
        w.write(4, "echo alive:$((40+2))\r");
        thread::sleep(Duration::from_millis(100));
        w.text(4).contains("alive:42")
    });
    // The menu of the terminal can end what is in front too.
    w.write(4, "sleep 100 || echo ended:$?\r");
    until("a signal ends it", || {
        assert!(w.order(json!({"do":"signal","id":4,"signal":"TERM"})));
        thread::sleep(Duration::from_millis(100));
        w.text(4).contains("ended:143")
    });
}
/// What the tools of an agent run: output and errors apart, how it ended, what
/// it is given to read, a flood, and being stopped.
#[test]
fn commands_for_tools() {
    let home = stage();
    let (server, folder) = (Server::own(), Folder::new("own-run"));
    let w = enter(&server, &folder);
    let begin = |id: u32, command: &str, input: &str| {
        assert!(w.order(json!({"do":"run","id":id,"command":command,"input":input})));
    };
    let ran = |id: u32, command: &str, input: &str| {
        begin(id, command, input);
        let (mut out, mut err) = (String::new(), String::new());
        loop {
            let news = w.next("run", |n| n["id"] == id);
            out += news["out"].as_str().unwrap_or_default();
            err += news["err"].as_str().unwrap_or_default();
            if news["state"] == "ended" {
                return (out, err, news);
            }
        }
    };
    let ended = |id: u32| w.next("run", |n| n["id"] == id && n["state"] == "ended");
    let (out, err, end) = ran(1, "pwd; echo wrong >&2; exit 3", "");
    assert_eq!((out.trim(), err.trim()), (home.to_str().unwrap(), "wrong"));
    assert!(end["status"] == 3 && end["error"].is_null(), "{end}");
    assert_eq!(ran(2, "cat; echo .", "what it is given ü\n").0, "what it is given ü\n.\n");
    assert_eq!(ran(3, "cat; echo done", "").0, "done\n", "it waits for more to read");
    let (out, _, end) = ran(4, "echo first; head -c 30000000 /dev/zero | tr '\\0' x; echo; echo last", "");
    assert!(out.starts_with("first\nx") && out.ends_with("x\nlast\n") && out.contains(" bytes left out]\n"), "{}", out.len());
    assert!(out.len() < 20_000_000 && end["status"] == 0, "{end}");
    // Others answer while one runs.
    begin(5, "echo ready; sleep 60", "");
    assert_eq!(w.next("run", |n| n["id"] == 5)["out"], "ready\n");
    assert_eq!(ran(6, "echo beside", "").0, "beside\n");
    let start = Clock::now();
    assert!(w.order(json!({"do":"end-run","id":5})));
    let end = ended(5);
    assert!(start.elapsed() < Duration::from_secs(3) && end["signal"] == "TERM", "{end}");
    // One that does not want to is ended all the same.
    begin(7, "trap '' TERM HUP; echo deaf; while :; do sleep 1; done", "");
    assert_eq!(w.next("run", |n| n["id"] == 7)["out"], "deaf\n");
    assert!(w.order(json!({"do":"end-run","id":7})));
    let end = w.within(Duration::from_secs(10), "run", |n| n["id"] == 7 && n["state"] == "ended");
    assert_eq!(end["signal"], "KILL");
    // It is not run again after the connection was lost.
    begin(8, "echo once >> once; sleep 60", "");
    until("it runs", || home.join("once").exists());
    assert!(w.order(json!({"do":"reconnect"})));
    assert_eq!(ended(8)["lost"], true);
    w.state("ready");
    assert_eq!(ran(9, "cat once; rm once", "").0, "once\n");
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn commands_with_pipes() {
    let home = stage();
    let server = tokio::task::spawn_blocking(Server::own).await.unwrap();
    let client = any(server.port).await;
    let big: Vec<u8> = (0..5_000_000u32).map(|n| (n * 7 >> 3) as u8).collect();
    let said = run(&client, b"cat; echo trouble >&2; exit 3", &big).await;
    assert!(said.out == big && said.err == b"trouble\n" && said.code == Some(3), "{} {:?} {:?}", said.out.len(), said.err, said.code);
    assert_eq!(run(&client, b"kill -TERM $$", b"").await.signal.as_deref(), Some("TERM"));
    assert_eq!(run(&client, b"test -t 0 || echo pipes; echo [$SSH_TTY]", b"").await.out, b"pipes\n[]\n");
    assert_eq!(run(&client, b"no-such-program", b"").await.code, Some(127));
    let said = run(&client, b"a\0b", b"").await;
    assert!(said.code == Some(127) && String::from_utf8_lossy(&said.err).contains("could not start"), "{said:?}");
    // A shell without a terminal takes its commands from the pipe.
    let mut channel = client.channel_open_session().await.unwrap();
    channel.request_shell(true).await.unwrap();
    channel.data(&b"echo shell:$0\nexit 6\n"[..]).await.unwrap();
    channel.eof().await.unwrap();
    let said = hear(&mut channel).await;
    assert!(said.out == b"shell:-sh\n" && said.code == Some(6), "{said:?}");
    // Only harmless variables are taken, and the client hears which.
    let mut channel = client.channel_open_session().await.unwrap();
    for (name, value, fine) in [
        ("LC_TIME", "C", true),
        ("GIT_PROTOCOL", "version=2", true),
        ("TZ", "Europe/Berlin", true),
        ("LD_PRELOAD", "/tmp/x.so", false),
        ("PATH", "/tmp", false),
        ("LANG", "../../x", false),
        ("LC_ALL", "en;reboot", false),
        ("TZ", ":/etc/passwd", false),
        ("GIT_PROTOCOL", &"x".repeat(300), false),
    ] {
        channel.set_env(true, name, value).await.unwrap();
        let answer = channel.wait().await;
        assert!(matches!(answer, Some(ChannelMsg::Success)) == fine, "{name}={value}: {answer:?}");
    }
    channel.exec(true, "echo $LC_TIME $GIT_PROTOCOL $TZ $LD_PRELOAD $PATH").await.unwrap();
    let said = hear(&mut channel).await;
    let text = String::from_utf8_lossy(&said.out).into_owned();
    assert!(text.starts_with("C version=2 Europe/Berlin /") && !text.contains("/tmp"), "{text}");
    // Nothing starts twice in one channel, and nothing else is offered.
    let mut channel = client.channel_open_session().await.unwrap();
    channel.exec(true, "cat").await.unwrap();
    assert!(matches!(channel.wait().await, Some(ChannelMsg::Success)));
    channel.exec(true, "echo again").await.unwrap();
    channel.request_subsystem(true, "sftp").await.unwrap();
    channel.eof().await.unwrap();
    assert!({ let said = hear(&mut channel).await; said.refused && said.out.is_empty() });
    for what in ["shell-of-mine", "SFTP"] {
        let mut channel = client.channel_open_session().await.unwrap();
        channel.request_subsystem(true, what).await.unwrap();
        assert!(matches!(channel.wait().await, Some(ChannelMsg::Failure)));
    }
    let mut channel = client.channel_open_session().await.unwrap();
    channel.agent_forward(true).await.unwrap();
    assert!(matches!(channel.wait().await, Some(ChannelMsg::Failure)));
    channel.request_x11(true, false, "MIT-MAGIC-COOKIE-1", "00", 0).await.unwrap();
    assert!(matches!(channel.wait().await, Some(ChannelMsg::Failure)));
    // A command hears that its visitor closed the channel, or is gone. What it
    // started in a session of its own stays. A shell also reports how the sleep
    // ended, and would end itself when nobody has that pipe open anymore.
    let watch = |name: &str| format!("trap 'echo x > gone-{name}; exit' HUP; exec 2>/dev/null; echo here; while :; do sleep 0.1; done");
    for name in ["closed", "left"] {
        let _ = std::fs::remove_file(home.join(format!("gone-{name}")));
        let mut channel = client.channel_open_session().await.unwrap();
        channel.exec(true, watch(name)).await.unwrap();
        while !matches!(channel.wait().await, Some(ChannelMsg::Data { .. })) {}
        if name == "closed" {
            channel.close().await.unwrap();
        } else {
            client.disconnect(Disconnect::ByApplication, "", "en").await.unwrap();
        }
        let gone = home.join(format!("gone-{name}"));
        tokio::task::spawn_blocking(move || until("the command hears of it", || gone.exists())).await.unwrap();
    }
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}
#[test]
fn tunnels_there_too() {
    stage();
    tunnels_with(Server::own(), Folder::new("own-tunnels"));
}
#[test]
fn files_there_too() {
    stage();
    files_with(Server::own(), Folder::new("own-files"));
}
#[test]
fn load_there_too() {
    stage();
    load_with(Server::own(), Folder::new("own-load"));
}
/// Neither a target that reads nothing nor a program that does may keep the
/// other terminals waiting. What was sent still arrives in full.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn what_pauses_holds_up_nothing_else() {
    stage();
    let server = tokio::task::spawn_blocking(Server::own).await.unwrap();
    let client = any(server.port).await;
    let target = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let to = target.local_addr().unwrap().port();
    const ALL: usize = 24 * 1024 * 1024;
    let sent = Arc::new(AtomicUsize::new(0));
    let flood = |channel: Channel<Msg>, sent: Arc<AtomicUsize>| async move {
        let mut to = channel.make_writer();
        for i in 0..ALL / 65536 {
            to.write_all(&vec![i as u8; 65536]).await.unwrap();
            sent.fetch_add(65536, Relaxed);
        }
        channel.eof().await.unwrap();
        channel
    };
    let tunnel = client.channel_open_direct_tcpip("127.0.0.1", to.into(), "127.0.0.1", 9).await.unwrap();
    let (mut paused, _) = target.accept().await.unwrap();
    let upload = client.channel_open_session().await.unwrap();
    upload.exec(true, "read -r go < /dev/tty 2>/dev/null; sleep 3; wc -c").await.unwrap();
    let work = [tokio::spawn(flood(tunnel, sent.clone())), tokio::spawn(flood(upload, sent.clone()))];
    // Until nothing moves anymore.
    let mut before = usize::MAX;
    while before != sent.load(Relaxed) || before == 0 {
        before = sent.load(Relaxed);
        sleep(Duration::from_millis(300)).await;
    }
    assert!(before < 2 * ALL, "both wait for their readers");
    for i in 0..10 {
        let said = timeout(Duration::from_secs(2), run(&client, format!("echo {i}").as_bytes(), b"")).await.expect("at once");
        assert_eq!(said.out, format!("{i}\n").as_bytes());
    }
    let mut data = vec![0u8; ALL];
    timeout(Duration::from_secs(20), paused.read_exact(&mut data)).await.expect("in time").unwrap();
    assert!(data.chunks(65536).enumerate().all(|(i, c)| c.iter().all(|b| *b == i as u8)));
    let [_, upload] = work;
    let said = hear(&mut upload.await.unwrap()).await;
    assert_eq!(String::from_utf8_lossy(&said.out).trim(), ALL.to_string());
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}
/// Whoever waits for room in a channel hears that none can come anymore: a
/// tunnel once its channel is closed, a copy once the connection is gone. The
/// other side waits in the same way.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn nothing_waits_for_someone_who_left() {
    stage();
    let (server, folder) = (tokio::task::spawn_blocking(Server::own).await.unwrap(), Folder::new("own-left"));
    let client = any(server.port).await;
    let target = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let to = target.local_addr().unwrap().port();
    let mut tunnel = client.channel_open_direct_tcpip("127.0.0.1", to.into(), "127.0.0.1", 9).await.unwrap();
    let (mut source, _) = target.accept().await.unwrap();
    // It has more to send than the channel has room for.
    let sending = tokio::spawn(async move { while source.write_all(&[7; 65536]).await.is_ok() {} });
    while !matches!(tunnel.wait().await, Some(ChannelMsg::Data { .. })) {}
    tunnel.close().await.unwrap();
    timeout(Duration::from_secs(10), sending).await.expect("its connection to the target ends").unwrap();
    assert_eq!(run(&client, b"echo on", b"").await.out, b"on\n");
    // Far more is asked for than anyone takes.
    let big = folder.at("big");
    std::fs::File::create(&big).unwrap().set_len(64 << 20).unwrap();
    let id = 9u32.to_be_bytes();
    let open = packet(3, &[&id[..], &packed(big.as_bytes()), &1u32.to_be_bytes(), &0u32.to_be_bytes()].concat());
    let read = packet(5, &[&id[..], &packed(&1u32.to_be_bytes()), &0u64.to_be_bytes(), &200_000u32.to_be_bytes()].concat());
    let copy = client.channel_open_session().await.unwrap();
    copy.request_subsystem(true, "sftp").await.unwrap();
    copy.data(&[packet(1, &3u32.to_be_bytes()), open, read.repeat(60)].concat()[..]).await.unwrap();
    until("the file is open", || is_open(&big));
    sleep(Duration::from_secs(1)).await;
    assert!(is_open(&big), "it waits");
    drop((copy, tunnel, client));
    until("the file is closed", || !is_open(&big));
    // Three that write what nobody reads: until the connection goes, in both
    // ways there are to write, and until the channel is closed on this side.
    let client = any(server.port).await;
    let mut writers = Vec::new();
    let mut closing = None;
    for way in 0..3 {
        let channel = client.channel_open_session().await.unwrap();
        channel.exec(false, "exec sleep 100").await.unwrap();
        let (_, write) = channel.split();
        let write = Arc::new(write);
        if way == 2 {
            closing = Some(write.clone());
        }
        writers.push(tokio::spawn(async move {
            let (piece, mut stream) = (vec![7u8; 65536], write.make_writer());
            while if way == 1 { stream.write_all(&piece).await.is_ok() } else { write.data_bytes(piece.clone()).await.is_ok() } {}
        }));
    }
    sleep(Duration::from_secs(1)).await;
    assert!(writers.iter().all(|w| !w.is_finished()), "they wait");
    closing.unwrap().close().await.unwrap();
    timeout(Duration::from_secs(10), writers.pop().unwrap()).await.expect("the closed one ends").unwrap();
    client.disconnect(Disconnect::ByApplication, "", "en").await.unwrap();
    for writer in writers {
        timeout(Duration::from_secs(10), writer).await.expect("the others end").unwrap();
    }
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}
/// What ended is not kept for the rest of the visit, above all no open files.
/// To count those takes a process without the other tests.
#[test]
fn nothing_is_kept_of_what_ended() {
    const ALONE: &str = "FLUXDESK_TEST_ALONE";
    if std::env::var_os(ALONE).is_none() {
        let mut alone = std::process::Command::new(std::env::current_exe().unwrap());
        alone.args(["--exact", "ssh::host_tests::nothing_is_kept_of_what_ended", "--nocapture"]).env(ALONE, "1");
        let done = alone.output().unwrap();
        let said = String::from_utf8_lossy(&[done.stdout, done.stderr].concat()).into_owned();
        assert!(done.status.success() && said.contains("1 passed"), "{said}");
        return;
    }
    stage();
    let server = Server::own();
    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let count = || (0..4096).filter(|fd| unsafe { libc::fcntl(*fd, libc::F_GETFD) } != -1).count();
    let client = runtime.block_on(any(server.port));
    let some = |times: u32| {
        for _ in 0..times {
            let said = runtime.block_on(async {
                let mut channel = client.channel_open_session().await.unwrap();
                channel.request_pty(false, "xterm", 80, 24, 0, 0, &[]).await.unwrap();
                channel.exec(false, "exit 5").await.unwrap();
                hear(&mut channel).await
            });
            assert_eq!(said.code, Some(5), "{said:?}");
        }
    };
    some(3);
    let before = count();
    some(40);
    until("as many files are open as before", || count() <= before + 4);
}
/// A program may ignore the end of its terminal, and input for it may still
/// arrive after that. It is ended all the same.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn whoever_ignores_the_end_is_ended() {
    stage();
    let server = tokio::task::spawn_blocking(Server::own).await.unwrap();
    let client = any(server.port).await;
    // Several, as it takes some luck that the last input comes too late.
    let mut all = Vec::new();
    for _ in 0..24 {
        let mut channel = client.channel_open_session().await.unwrap();
        channel.request_pty(false, "xterm", 80, 24, 0, 0, &[(Pty::ICANON, 0), (Pty::ECHO, 0)]).await.unwrap();
        channel.exec(false, "trap '' HUP; echo $$; while :; do sleep 0.5; done").await.unwrap();
        let mut said = Vec::new();
        while !said.ends_with(b"\n") {
            if let Some(ChannelMsg::Data { data }) = channel.wait().await {
                said.extend_from_slice(&data);
            }
        }
        // Of the first piece a part fits. The small ones wait behind all of it.
        channel.data_bytes(vec![7u8; 256 * 1024]).await.unwrap();
        for _ in 0..20 {
            channel.data_bytes(&b"x"[..]).await.unwrap();
        }
        all.push((channel, String::from_utf8_lossy(&said).trim().parse::<i32>().unwrap()));
    }
    sleep(Duration::from_secs(1)).await;
    for (channel, _) in &all {
        channel.close().await.unwrap();
    }
    for (_, program) in &all {
        until("it is ended", || unsafe { libc::kill(*program, 0) } == -1);
    }
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}
/// Whoever asks for more than there is gets a no, and the rest goes on.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn there_are_limits() {
    stage();
    let server = tokio::task::spawn_blocking(Server::own).await.unwrap();
    let client = any(server.port).await;
    let mut kept = Vec::new();
    for _ in 0..32 {
        kept.push(client.channel_open_session().await.unwrap());
    }
    assert!(matches!(client.channel_open_session().await, Err(russh::Error::ChannelOpenFailure(ChannelOpenFailure::ResourceShortage))));
    kept.pop().unwrap().close().await.unwrap();
    let again = timeout(Duration::from_secs(5), async {
        while client.channel_open_session().await.is_err() {
            sleep(Duration::from_millis(20)).await;
        }
    });
    again.await.expect("a place is free again");
    let mut ports = Vec::new();
    for _ in 0..32 {
        ports.push(client.tcpip_forward("127.0.0.1", 0).await.unwrap());
    }
    assert!(client.tcpip_forward("127.0.0.1", 0).await.is_err());
    // Nothing is looked up, and no other's port is taken.
    client.cancel_tcpip_forward("127.0.0.1", ports[0]).await.unwrap();
    assert!(client.tcpip_forward("example.org", 0).await.is_err());
    assert!(client.tcpip_forward("127.0.0.1", ports[1]).await.is_err());
    assert!(client.cancel_tcpip_forward("127.0.0.1", ports[0]).await.is_err());
    let mut visitor = TcpStream::connect(("127.0.0.1", ports[1] as u16)).await.unwrap();
    let mut hello = [0u8; 15];
    timeout(Duration::from_secs(5), visitor.read_exact(&mut hello)).await.expect("in time").unwrap();
    assert_eq!(&hello, b"from the client");
    until("the port is closed", || std::net::TcpStream::connect(("127.0.0.1", ports[0] as u16)).is_err());
    for (host, port) in [("", 80), ("127.0.0.1", 0), ("127.0.0.1", 70_000), (&*"x".repeat(300), 80), ("127.0.0.1", 1)] {
        assert!(client.channel_open_direct_tcpip(host, port, "127.0.0.1", 9).await.is_err(), "{host} {port}");
    }
    drop((kept, client));
    until("the ports go with the visitor", || std::net::TcpStream::connect(("127.0.0.1", ports[1] as u16)).is_err());
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}
/// Broken requests end in a refusal or, at worst, in the end of that visit.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn nonsense_is_survived() {
    let home = stage();
    let server = tokio::task::spawn_blocking(Server::own).await.unwrap();
    // Not even SSH, or only the beginning of it.
    for hello in [&b"GET / HTTP/1.1\r\n\r\n"[..], b"SSH-2.0-x\r\n\xff\xff\xff\xff\xff\xff\xff\xff", b"", b"SSH-1.5-old\r\n"] {
        let mut s = TcpStream::connect(("127.0.0.1", server.port)).await.unwrap();
        s.write_all(hello).await.unwrap();
        let mut all = Vec::new();
        let _ = timeout(Duration::from_secs(8), s.read_to_end(&mut all)).await.expect("it is not kept waiting");
    }
    let client = any(server.port).await;
    // A size no screen has, a kind that is none, and orders without a program.
    let mut channel = client.channel_open_session().await.unwrap();
    channel.window_change(1, 1, 1, 1).await.unwrap();
    channel.signal(Sig::Custom("NONSENSE".into())).await.unwrap();
    channel.request_pty(true, "../../x\n", u32::MAX, u32::MAX, u32::MAX, u32::MAX, &[(Pty::VERASE, u32::MAX), (Pty::ECHO, 7)]).await.unwrap();
    channel.exec(true, "stty size; echo $TERM").await.unwrap();
    channel.window_change(0, 0, 0, 0).await.unwrap();
    channel.signal(Sig::Custom("NONSENSE".into())).await.unwrap();
    let said = hear(&mut channel).await;
    let text = String::from_utf8_lossy(&said.out).into_owned();
    assert!(text.contains("xterm-256color") && said.code == Some(0), "{said:?}");
    // SFTP: what each broken message gets as an answer, if any.
    let ask = |bytes: Vec<u8>| {
        let client = &client;
        async move {
            let mut channel = client.channel_open_session().await.unwrap();
            channel.request_subsystem(true, "sftp").await.unwrap();
            channel.data(&bytes[..]).await.unwrap();
            channel.eof().await.unwrap();
            let said = hear(&mut channel).await;
            assert_eq!(said.code, Some(0), "scp counts on it");
            said.out
        }
    };
    let hello = packet(1, &3u32.to_be_bytes());
    let answer = ask(hello.clone()).await;
    assert!(answer[4] == 2 && String::from_utf8_lossy(&answer).contains("posix-rename@openssh.com"));
    let status = |answer: &[u8]| -> u32 {
        let first = 4 + u32::from_be_bytes(answer[..4].try_into().unwrap()) as usize;
        let rest = &answer[first..];
        assert_eq!(rest[4], 101, "a status");
        u32::from_be_bytes(rest[9..13].try_into().unwrap())
    };
    let id = 9u32.to_be_bytes();
    let handle = packed(&77u32.to_be_bytes());
    for (what, message, code) in [
        ("an unknown message", packet(99, &id), 5),
        ("half a message", packet(3, &id), 5),
        ("a name longer than the message", packet(17, &[&id[..], &[0xff; 4]].concat()), 5),
        ("no handle", packet(5, &[&id[..], &packed(b"x"), &[0; 12]].concat()), 4),
        ("a handle nobody has", packet(5, &[&id[..], &handle, &[0; 12]].concat()), 4),
        ("a name with a zero", packet(17, &[&id[..], &packed(b"a\0b")].concat()), 5),
        ("an unknown extension", packet(200, &[&id[..], &packed(b"format@disk")].concat()), 8),
        ("a broken extension", packet(200, &[&id[..], &packed(b"statvfs@openssh.com"), &[1]].concat()), 5),
        ("a folder as a file", packet(3, &[&id[..], &packed(b"."), &1u32.to_be_bytes(), &0u32.to_be_bytes()].concat()), 4),
    ] {
        assert_eq!(status(&ask([hello.clone(), message].concat()).await), code, "{what}");
    }
    // A length without end closes that channel only.
    assert_eq!(ask([hello.clone(), vec![0xff; 64]].concat()).await.len(), answer.len());
    assert_eq!(run(&client, b"echo fine", b"").await.out, b"fine\n");
    // Files without end: as many as fit, and then no more.
    std::fs::write(home.join("one"), b"1").unwrap();
    let open = packet(3, &[&id[..], &packed(b"one"), &1u32.to_be_bytes(), &0u32.to_be_bytes()].concat());
    let many = ask([hello.clone(), open.repeat(260)].concat()).await;
    let count = |kind: u8| {
        let (mut at, mut n) = (0, 0);
        while at < many.len() {
            n += usize::from(many[at + 4] == kind);
            at += 4 + u32::from_be_bytes(many[at..at + 4].try_into().unwrap()) as usize;
        }
        n
    };
    assert_eq!((count(102), count(101)), (250, 10));
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}

/// Both ways: a copy that was cut off goes on where it stopped, unless its
/// source or what is there of it changed.
#[test]
fn copies_go_on_where_they_stopped() {
    stage();
    let (mut server, folder) = (Server::own(), Folder::new("own-resume"));
    // Slow enough to be stopped in the middle.
    server.port = far(&server, Duration::ZERO, Some(100_000_000));
    let w = enter(&server, &folder);
    const ALL: usize = 48 * 1024 * 1024;
    let mut big: Vec<u8> = (0..ALL as u64).map(|n| (n.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 40) as u8).collect();
    for place in ["from", "to"] {
        std::fs::create_dir_all(folder.at(place)).unwrap();
    }
    let from = folder.at("from/big.bin");
    let write = |data: &[u8], day: u64| {
        std::fs::write(&from, data).unwrap();
        let file = std::fs::File::options().write(true).open(&from).unwrap();
        file.set_modified(std::time::UNIX_EPOCH + Duration::from_secs(1_700_000_000 + day * 86_400)).unwrap();
    };
    let parts = || -> Vec<PathBuf> {
        let all = std::fs::read_dir(folder.at("to")).unwrap().flatten().map(|e| e.path());
        all.filter(|p| p.to_string_lossy().ends_with(".fluxpart")).collect()
    };
    let mut id = 100;
    for act in ["download", "upload"] {
        let target = folder.at("to/big.bin");
        let mut start = |again: bool| {
            id += 1;
            let known: Vec<String> = parts().iter().map(|p| p.file_name().unwrap().to_string_lossy().into_owned()).collect();
            assert!(w.order(json!({"do":"files","id":id,"act":act,"items":[from],"path":folder.at("to"),"to":folder.at("to"),"again":again,"parts":known})));
            id
        };
        // Stop in the middle of it, then see how much the next try has to move.
        let cut = |id: u32, how: Value| {
            w.next("progress", |n| n["id"] == id && n["done"].as_u64().unwrap() > ALL as u64 / 4);
            assert!(w.order(how));
            let end = w.next("files", |n| n["id"] == id);
            assert!(!end["error"].is_null(), "too late to stop it");
            thread::sleep(Duration::from_millis(300));
            lock(&w.watch.news).retain(|n| n["event"] != "progress");
            end
        };
        let finish = |id: u32| -> u64 {
            let end = w.next("files", |n| n["id"] == id);
            assert!(end["error"].is_null() && end["skipped"] == json!([]), "{end}");
            assert!(parts().is_empty(), "{:?}", parts());
            end["moved"].as_u64().unwrap()
        };
        write(&big, 1);
        let n = start(false);
        let stopped = cut(n, json!({"do":"files","id":n,"act":"cancel"}));
        assert_eq!((stopped["stopped"].as_bool(), parts().len()), (Some(true), 1), "{stopped}");
        assert!(finish(start(false)) < ALL as u64, "it went on");
        assert!(std::fs::read(&target).unwrap() == big);
        std::fs::remove_file(&target).unwrap();
        // The connection goes, and comes back by itself.
        let n = start(false);
        let lost = cut(n, json!({"do":"reconnect"}));
        assert_eq!(lost["lost"], true, "{lost}");
        w.state("ready");
        assert!(finish(start(true)) < ALL as u64, "it went on");
        assert!(std::fs::read(&target).unwrap() == big);
        // What is complete is not copied or asked about again.
        assert_eq!(finish(start(true)), 0);
        std::fs::remove_file(&target).unwrap();
        // Another state of the source, of which nothing is there yet.
        let n = start(false);
        cut(n, json!({"do":"files","id":n,"act":"cancel"}));
        big[ALL / 8] ^= 1;
        write(&big, 2);
        assert_eq!(finish(start(false)), ALL as u64, "from the beginning");
        assert!(std::fs::read(&target).unwrap() == big);
        std::fs::remove_file(&target).unwrap();
        // Something else wrote to what is there of it.
        let n = start(false);
        cut(n, json!({"do":"files","id":n,"act":"cancel"}));
        let part = parts().remove(0);
        let size = std::fs::metadata(&part).unwrap().len();
        std::fs::write(&part, vec![0u8; size as usize]).unwrap();
        assert_eq!(finish(start(false)), ALL as u64, "from the beginning");
        assert!(std::fs::read(&target).unwrap() == big);
        std::fs::remove_file(&target).unwrap();
    }
    // An answer for all of them can come with the order.
    std::fs::write(folder.at("to/big.bin"), b"old").unwrap();
    let end = w.files(200, json!({"act":"download","items":[from],"to":folder.at("to"),"rule":"skip"}));
    assert_eq!((end["files"].as_u64(), end["skipped"].as_array().unwrap().len()), (Some(0), 1), "{end}");
    assert!(w.order(json!({"do":"files","id":201,"act":"upload","items":[from],"path":folder.at("to")})));
    let q = w.question("exists");
    assert_eq!((q["old"]["size"].as_u64(), q["new"]["size"].as_u64(), q["path"].as_str()), (Some(3), Some(ALL as u64), Some(&*folder.at("to/big.bin"))));
    w.answer(&q, json!({"choice":"replace","all":false}));
    assert!(w.next("files", |n| n["id"] == 201)["error"].is_null());
    assert_eq!(std::fs::metadata(folder.at("to/big.bin")).unwrap().len(), ALL as u64);
}

/// What got shorter while it was copied is no complete copy.
#[test]
fn half_a_file_is_no_copy() {
    stage();
    let (server, folder) = (Server::own(), Folder::new("own-short"));
    let w = enter(&server, &folder);
    std::fs::create_dir(folder.at("to")).unwrap();
    let from = folder.at("log");
    for (id, act) in [(1, "download"), (2, "upload")] {
        // The disk has nothing of it, so it costs nothing to be this long.
        let source = std::fs::File::create(&from).unwrap();
        source.set_len(8 << 30).unwrap();
        assert!(w.order(json!({"do":"files","id":id,"act":act,"items":[from],"path":folder.at("to"),"to":folder.at("to")})));
        w.next("progress", |n| n["id"] == id && n["done"].as_u64().unwrap() > 0);
        source.set_len(1).unwrap();
        let end = w.next("files", |n| n["id"] == id);
        assert!(end["files"] == 0 && end["skipped"][0].as_str().unwrap().contains("bytes arrived"), "{end}");
        until("nothing is left of it", || std::fs::read_dir(folder.at("to")).unwrap().count() == 0);
    }
}
/// A rename takes the place of nothing, not of what a link leads to either.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn a_rename_replaces_nothing() {
    stage();
    let (server, folder) = (tokio::task::spawn_blocking(Server::own).await.unwrap(), Folder::new("own-rename"));
    let client = any(server.port).await;
    let channel = client.channel_open_session().await.unwrap();
    channel.request_subsystem(false, "sftp").await.unwrap();
    let files = russh_sftp::client::RawSftpSession::new(channel.into_stream());
    files.init().await.unwrap();
    std::fs::write(folder.at("real"), b"kept").unwrap();
    std::fs::write(folder.at("second"), b"too").unwrap();
    std::os::unix::fs::symlink("real", folder.at("link")).unwrap();
    for (from, to) in [("link", "real"), ("real", "link"), ("real", "second")] {
        assert!(files.rename(folder.at(from), folder.at(to)).await.is_err(), "{from} to {to}");
        let read = |name: &str| std::fs::read(folder.at(name)).unwrap();
        assert!(read("real") == b"kept" && read("second") == b"too" && Path::new(&folder.at("link")).is_symlink());
    }
    // Where the disk takes both for one name, only the way to write it changes.
    for (from, to) in [("real", "Real"), ("Real", "other"), ("link", "away")] {
        files.rename(folder.at(from), folder.at(to)).await.unwrap();
    }
    assert!(std::fs::read(folder.at("other")).unwrap() == b"kept" && Path::new(&folder.at("away")).is_symlink());
    drop((files, client));
    tokio::task::spawn_blocking(move || drop(server)).await.unwrap();
}

fn door(list: &[(u8, u8)], at: u16) -> *mut door::Door {
    let list: Vec<u8> = list.iter().flat_map(|(who, may)| [&iroh::SecretKey::from_bytes(&[*who; 32]).public().as_bytes()[..], &[*may]].concat()).collect();
    let door = unsafe { fx_door_open(at, &[9; 32], list.as_ptr(), list.len(), 5, 1) };
    assert!(!door.is_null());
    door
}
/// How visitor `who` reaches the door at that port.
fn way(who: u8, at: u16) -> Value {
    let hex = |bytes: &[u8]| bytes.iter().map(|b| format!("{b:02x}")).collect::<String>();
    let local = std::net::UdpSocket::bind("0.0.0.0:0").and_then(|s| s.connect("192.0.2.1:9").and_then(|_| s.local_addr()));
    let mut peer = iroh::SecretKey::from_bytes(&[9; 32]).public().as_bytes().to_vec();
    if let Ok(std::net::SocketAddr::V4(a)) = local {
        peer.extend(crate::places::pack((*a.ip(), at).into()));
    }
    json!({"seed":hex(&[who; 32]),"peer":hex(&peer),"options":5,"name":"Box","own":true})
}
fn visit(who: u8, at: u16, folder: &Folder) -> Window {
    let w = Window::open(json!({"host":"Box","port":22,"user":"whoever","trusted":folder.at("trusted"),"door":way(who, at)}));
    // The door says who it is, so nobody is asked.
    w.state("ready");
    w
}
/// The whole way: a door, a visitor, and what is left of a visit after the
/// device lost the right to it, or the app here ends.
#[test]
fn taken_back_in_the_middle() {
    let home = stage();
    let folder = Folder::new("own-door");
    let at = std::net::UdpSocket::bind("0.0.0.0:0").unwrap().local_addr().unwrap().port();
    let door = door(&[(1, 2), (2, 2)], at);
    let mark = |name: &str| home.join(name);
    for name in ["one", "two"] {
        let _ = std::fs::remove_file(mark(&format!("gone-{name}")));
    }
    let watch = |name: &str| format!("trap 'echo x > gone-{name}; exit' HUP; echo wait''ing; while :; do sleep 0.1; done\r");
    let (one, two) = (visit(1, at, &folder), visit(2, at, &folder));
    for (w, name) in [(&one, "one"), (&two, "two")] {
        w.shell(1);
        w.write(1, &watch(name));
        w.shows(1, "waiting");
    }
    let open = |w: &Window, id: u32, kind: &str| {
        assert!(w.order(json!({"do":"tunnel","id":id,"kind":kind,"host":"127.0.0.1","to":9})));
        w.next("tunnel", |n| n["id"] == id && n["port"].is_u64())["port"].as_u64().unwrap() as u16
    };
    let there = open(&one, 7, "remote");
    assert!(std::net::TcpStream::connect(("127.0.0.1", there)).is_ok());
    let less = [&iroh::SecretKey::from_bytes(&[2; 32]).public().as_bytes()[..], &[2]].concat();
    unsafe { fx_door_allow(door, less.as_ptr(), less.len(), 1) };
    let begun = Clock::now();
    until("the program hears of it", || mark("gone-one").exists());
    until("the port is closed", || std::net::TcpStream::connect(("127.0.0.1", there)).is_err());
    assert!(begun.elapsed() < Duration::from_secs(3));
    let end = one.next("state", |n| n["state"] == "lost" || n["state"] == "closed");
    assert!(!end["text"].as_str().unwrap().is_empty());
    let end = one.next("state", |n| n["state"] == "closed");
    assert!(end["text"].as_str().unwrap().contains("does not allow this computer a terminal"), "{end}");
    // The other goes on until the app here ends, which waits for programs.
    assert!(!mark("gone-two").exists());
    two.write(1, "still typing");
    two.shows(1, "still typing");
    unsafe { fx_door_close(door) };
    assert!(mark("gone-two").exists(), "told before the app may go");
}
/// A rule for addresses that comes later counts for whoever is here already.
/// Rules are for the whole process, so this visitor comes from an address that
/// no other test uses.
#[test]
fn a_new_rule_ends_a_visit() {
    let home = stage();
    let folder = Folder::new("own-rule");
    let at = std::net::UdpSocket::bind("0.0.0.0:0").unwrap().local_addr().unwrap().port();
    let door = door(&[(4, 2)], at);
    let mut from = way(4, at);
    let peer = [&iroh::SecretKey::from_bytes(&[9; 32]).public().as_bytes()[..], &crate::places::pack((std::net::Ipv6Addr::LOCALHOST, at).into())].concat();
    from["peer"] = json!(peer.iter().map(|b| format!("{b:02x}")).collect::<String>());
    let w = Window::open(json!({"host":"Box","port":22,"user":"whoever","trusted":folder.at("trusted"),"door":from}));
    w.state("ready");
    w.shell(1);
    let gone = home.join("gone-rule");
    let _ = std::fs::remove_file(&gone);
    w.write(1, "trap 'echo x > gone-rule; exit' HUP; echo wait''ing; while :; do sleep 0.1; done\r");
    w.shows(1, "waiting");
    let rule = |text: &str| assert_eq!(unsafe { crate::guard::fx_guard(text.as_ptr(), text.len(), 0) }, 0);
    // One that is not about this address changes nothing.
    rule("not\n2001:db8::1");
    thread::sleep(Duration::from_millis(1200));
    w.write(1, "still typing");
    w.shows(1, "still typing");
    assert!(!gone.exists());
    rule("not\n2001:db8::1\n::1");
    let begun = Clock::now();
    until("the program hears of it", || gone.exists());
    assert!(begun.elapsed() < Duration::from_secs(3), "{:?}", begun.elapsed());
    w.next("state", |n| n["state"] == "lost" || n["state"] == "closed");
    rule("");
    unsafe { fx_door_close(door) };
}
/// So much for a program that reads nothing that this visit is deaf. It ends
/// with the right to it all the same.
#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn a_deaf_visit_is_taken_back_too() {
    let home = stage();
    let at = std::net::UdpSocket::bind("0.0.0.0:0").unwrap().local_addr().unwrap().port();
    let door = door(&[(3, 2)], at) as usize;
    let (stream, _passage) = door::Visit::read(&way(3, at)).unwrap().enter().await.map_err(|(why, _)| why).unwrap();
    let client = any_through(stream).await;
    let gone = home.join("gone-deaf");
    let _ = std::fs::remove_file(&gone);
    let mut channel = client.channel_open_session().await.unwrap();
    channel.exec(true, "trap 'echo x > gone-deaf; exit' HUP; exec 2>/dev/null; echo here; while :; do sleep 0.1; done").await.unwrap();
    while !matches!(channel.wait().await, Some(ChannelMsg::Data { .. })) {}
    channel.data_bytes(vec![7u8; 256 * 1024]).await.unwrap();
    for _ in 0..34_000 {
        channel.data_bytes(&b"x"[..]).await.unwrap();
    }
    assert!(timeout(Duration::from_secs(2), client.send_ping()).await.is_err(), "it hears nothing anymore");
    unsafe { fx_door_allow(door as *const door::Door, std::ptr::null(), 0, 1) };
    until("the program hears of it", || gone.exists());
    tokio::task::spawn_blocking(move || unsafe { fx_door_close(door as *mut door::Door) }).await.unwrap();
}
/// The key says which computer it is, and stays.
#[test]
fn the_key_stays_the_same() {
    let key = |n: u8| host::key(&iroh::SecretKey::from_bytes(&[n; 32])).public_key().fingerprint(HashAlg::Sha256).to_string();
    assert_eq!(key(1), key(1));
    assert_ne!(key(1), key(2));
    assert!(Path::new("/").exists() && host::possible());
}
