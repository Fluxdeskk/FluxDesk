//! One command without a terminal: what it is given to read, what it prints and
//! how it ends. Programs use this, such as the tools of an AI agent.
//!
//! What it prints comes in parts, a few each second. A command can print faster
//! than anyone reads, so of too much only the beginning and the end are kept.
use super::{Client, Shared, lock};
use russh::{ChannelMsg, Sig, client::Handle};
use serde_json::{Value, json};
use std::{
    collections::HashMap,
    sync::{Arc, Mutex},
    time::Duration,
};
use tokio::{
    sync::oneshot,
    task::AbortHandle,
    time::{MissedTickBehavior, interval, sleep},
};

/// How often news are told.
const NEWS: Duration = Duration::from_millis(150);
/// How much of each kind one of them has at most, and how much of that is from
/// the beginning.
const MOST: usize = 96 * 1024;
const HEAD: usize = 32 * 1024;
/// Time to end by itself, before it is made to.
const POLITE: Duration = Duration::from_secs(3);

#[derive(Default)]
struct Pile {
    bytes: Vec<u8>,
    left_out: usize,
}
impl Pile {
    fn add(&mut self, more: &[u8]) {
        self.bytes.extend_from_slice(more);
        if self.bytes.len() > MOST {
            let much = self.bytes.len() - MOST;
            self.bytes.drain(HEAD..HEAD + much);
            self.left_out += much;
        }
    }
    /// All of it as text. A letter that has not arrived whole waits for the rest,
    /// unless this is the end.
    fn take(&mut self, end: bool) -> String {
        let cut = match std::str::from_utf8(&self.bytes) {
            Err(e) if !end && e.error_len().is_none() => e.valid_up_to(),
            _ => self.bytes.len(),
        };
        let rest = self.bytes.split_off(cut);
        let all = std::mem::replace(&mut self.bytes, rest);
        let left_out = std::mem::take(&mut self.left_out);
        if left_out == 0 {
            return String::from_utf8_lossy(&all).into_owned();
        }
        let (head, tail) = all.split_at(HEAD.min(all.len()));
        format!(
            "{}\n[{left_out} bytes left out]\n{}",
            String::from_utf8_lossy(head),
            String::from_utf8_lossy(tail)
        )
    }
}

async fn run(
    line: &Handle<Client>,
    order: &Value,
    stopped: oneshot::Receiver<()>,
    tell: impl Fn(Value),
) -> Result<Value, String> {
    let failed = |e: russh::Error| format!("The command did not start: {e}.");
    let channel = line.channel_open_session().await.map_err(failed)?;
    let command = order["command"].as_str().unwrap_or_default();
    channel.exec(true, command.as_bytes()).await.map_err(failed)?;
    let (mut read, write) = channel.split();
    let input = order["input"].as_str().unwrap_or_default().as_bytes().to_vec();
    let feeding = async {
        if !input.is_empty() {
            let _ = write.data_bytes(input).await;
        }
        // Many programs read until the end of what they are given.
        let _ = write.eof().await;
        std::future::pending::<()>().await
    };
    let ending = async {
        if stopped.await.is_err() {
            std::future::pending::<()>().await;
        }
        let _ = write.signal(Sig::TERM).await;
        sleep(POLITE).await;
        let _ = write.signal(Sig::KILL).await;
        sleep(Duration::from_secs(1)).await;
        let _ = write.close().await;
        std::future::pending::<()>().await
    };
    tokio::pin!(feeding, ending);
    let mut tick = interval(NEWS);
    tick.set_missed_tick_behavior(MissedTickBehavior::Delay);
    let (mut out, mut err) = (Pile::default(), Pile::default());
    let mut end = json!({"state":"ended"});
    loop {
        let message = tokio::select! {
            message = read.wait() => message,
            _ = tick.tick(), if !out.bytes.is_empty() || !err.bytes.is_empty() => {
                let (out, err) = (out.take(false), err.take(false));
                if !out.is_empty() || !err.is_empty() {
                    tell(json!({"state":"running","out":out,"err":err}));
                }
                continue;
            }
            () = &mut feeding => continue,
            () = &mut ending => continue,
        };
        match message {
            Some(ChannelMsg::Data { data }) => out.add(&data),
            Some(ChannelMsg::ExtendedData { data, .. }) => err.add(&data),
            Some(ChannelMsg::ExitStatus { exit_status }) => end["status"] = json!(exit_status),
            Some(ChannelMsg::ExitSignal { signal_name, .. }) => {
                end["signal"] = json!(format!("{signal_name:?}"))
            }
            Some(ChannelMsg::Failure) => {
                return Err("The other computer refused to run a command.".into());
            }
            Some(ChannelMsg::Close) | None => break,
            _ => {}
        }
        // Under a flood the others get their turn too.
        tokio::task::yield_now().await;
    }
    end["out"] = json!(out.take(true));
    end["err"] = json!(err.take(true));
    // Without a word from there, only the connection is gone.
    if end["status"].is_null() && end["signal"].is_null() {
        end["error"] = json!("The connection was lost while the command ran.");
        end["lost"] = json!(true);
    }
    Ok(end)
}

/// The commands of one connection. None of them is run again after it was lost.
pub struct Runs {
    shared: Arc<Shared>,
    line: Arc<Handle<Client>>,
    /// Each with what stops it.
    jobs: Mutex<HashMap<u32, (AbortHandle, Option<oneshot::Sender<()>>)>>,
}
impl Runs {
    pub fn new(shared: Arc<Shared>, line: Arc<Handle<Client>>) -> Self {
        Self { shared, line, jobs: Default::default() }
    }
    pub fn order(&self, id: u32, order: Value) {
        let (shared, line) = (self.shared.clone(), self.line.clone());
        let (stop, stopped) = oneshot::channel();
        let task = tokio::spawn(async move {
            let tell = |mut news: Value| {
                news["event"] = json!("run");
                news["id"] = json!(id);
                shared.emit(news);
            };
            let end = run(&line, &order, stopped, tell).await;
            tell(end.unwrap_or_else(
                |why| json!({"state":"ended","error":why,"lost":line.is_closed()}),
            ));
        });
        let mut jobs = lock(&self.jobs);
        jobs.retain(|_, (job, _)| !job.is_finished());
        jobs.insert(id, (task.abort_handle(), Some(stop)));
    }
    pub fn stop(&self, id: u32) {
        if let Some(stop) = lock(&self.jobs).get_mut(&id).and_then(|(_, stop)| stop.take()) {
            let _ = stop.send(());
        }
    }
}
impl Drop for Runs {
    fn drop(&mut self) {
        for (id, (job, _)) in lock(&self.jobs).drain() {
            if !job.is_finished() {
                job.abort();
                self.shared.emit(refused(id, "The connection was lost while the command ran."));
            }
        }
    }
}
/// For a command that cannot run, or no longer.
pub fn refused(id: u32, why: &str) -> Value {
    json!({"event":"run","id":id,"state":"ended","error":why,"lost":true})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn of_too_much_the_beginning_and_the_end_stay() {
        let mut pile = Pile::default();
        pile.add(b"start ");
        for _ in 0..100 {
            pile.add(&[b'x'; 9999]);
        }
        pile.add(b" end");
        assert_eq!(pile.bytes.len(), MOST);
        let text = pile.take(false);
        assert!(text.starts_with("start x") && text.ends_with("x end"));
        assert!(text.contains(&format!("[{} bytes left out]", 6 + 999_900 + 4 - MOST)));
        assert!(pile.take(true).is_empty());
    }

    #[test]
    fn letters_stay_whole_between_two_parts() {
        let mut pile = Pile::default();
        let word = "Grüße €".as_bytes();
        let mut text = String::new();
        for byte in word {
            pile.add(&[*byte]);
            text += &pile.take(false);
        }
        assert_eq!(text, "Grüße €");
        // What is no text at all still arrives, and half a letter at the end too.
        pile.add(&[0xff, b'a', 0xe2, 0x82]);
        assert_eq!(pile.take(true), "\u{fffd}a\u{fffd}");
    }
}
