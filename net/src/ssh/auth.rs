//! Signing in: nothing, keys from files and the agent, questions of the
//! server, then a password. A person is asked only for what is needed next.
use super::{Client, Memory, Shared};
use russh::{
    MethodKind, MethodSet,
    client::{AuthResult, Handle, KeyboardInteractiveAuthResponse as Reply},
    keys::{
        Algorithm, HashAlg, PrivateKey, PrivateKeyWithHashAlg, PublicKey,
        agent::{
            AgentIdentity,
            client::{AgentClient, AgentStream},
        },
        load_openssh_certificate, load_public_key, load_secret_key,
    },
};
use serde_json::json;
use std::{path::PathBuf, sync::Arc};
use zeroize::Zeroizing;

pub type Agent = AgentClient<Box<dyn AgentStream + Send + Unpin>>;
#[derive(Clone, Default)]
pub struct Account {
    pub host: String,
    pub port: u16,
    pub user: String,
    pub keys: Vec<PathBuf>,
    /// Offer nothing but `keys`.
    pub only: bool,
    pub password: Option<Zeroizing<String>>,
    /// Its place on the way. The same address can be another computer there.
    pub step: usize,
}
impl Account {
    fn place(&self) -> String {
        format!("{} {}@{}:{}", self.step, self.user, self.host, self.port)
    }
}

/// The agent that holds the person's keys. `socket` replaces the usual one.
pub async fn agent(socket: &str) -> Option<Agent> {
    #[cfg(unix)]
    {
        let path = if socket.is_empty() {
            std::env::var("SSH_AUTH_SOCK").ok()?
        } else {
            socket.to_owned()
        };
        AgentClient::connect_uds(path).await.ok().map(|a| a.dynamic())
    }
    #[cfg(windows)]
    {
        let usual = r"\\.\pipe\openssh-ssh-agent";
        let path = if socket.is_empty() { usual } else { socket };
        if let Ok(agent) = AgentClient::connect_named_pipe(path).await {
            return Some(agent.dynamic());
        }
        AgentClient::connect_pageant().await.ok().map(|a| a.dynamic())
    }
}

/// Only finds out whether the server would take a key. The passphrase is
/// asked for afterwards, and never for a key that is of no use.
struct Knock(bool);
#[derive(Debug)]
struct Stop;
impl From<russh::SendError> for Stop {
    fn from(_: russh::SendError) -> Self {
        Self
    }
}
impl russh::Signer for Knock {
    type Error = Stop;
    async fn auth_sign(
        &mut self,
        _: &AgentIdentity,
        _: Option<HashAlg>,
        _: Vec<u8>,
    ) -> Result<Vec<u8>, Stop> {
        self.0 = true;
        Err(Stop)
    }
}

enum Step {
    In,
    /// This was right, and the server wants more.
    More(MethodSet),
    No,
}
fn step(result: AuthResult) -> Step {
    match result {
        AuthResult::Success => Step::In,
        AuthResult::Failure {
            remaining_methods,
            partial_success: true,
        } => Step::More(remaining_methods),
        _ => Step::No,
    }
}

pub struct SignIn<'a> {
    pub shared: &'a Shared,
    pub memory: &'a Memory,
    pub account: &'a Account,
    pub agent: Option<&'a str>,
}
pub const ENDED: &str = "The server ended the connection during sign-in.";
const CANCELLED: &str = "Sign-in cancelled.";

impl SignIn<'_> {
    pub async fn run(&self, handle: &mut Handle<Client>) -> Result<(), String> {
        let user = &self.account.user;
        let first = handle.authenticate_none(user).await;
        let mut methods = match first.map_err(|e| format!("{ENDED} {e}"))? {
            AuthResult::Success => return Ok(()),
            AuthResult::Failure {
                remaining_methods, ..
            } => remaining_methods,
        };
        let mut used: Vec<PublicKey> = Vec::new();
        let (mut keys, mut asked, mut passwords) = (true, 0, 0);
        loop {
            if handle.is_closed() {
                return Err(if used.len() > 4 {
                    "The server ended the connection after too many keys were offered. Choose the right key for this connection.".into()
                } else {
                    ENDED.into()
                });
            }
            let step = if keys && methods.contains(&MethodKind::PublicKey) {
                keys = false;
                self.keys(handle, &mut used).await?
            } else if asked < 3 && methods.contains(&MethodKind::KeyboardInteractive) {
                asked += 1;
                self.questions(handle, asked > 1).await?
            } else if passwords < 3 && methods.contains(&MethodKind::Password) {
                passwords += 1;
                self.password(handle, passwords > 1).await?
            } else {
                let takes: Vec<&str> = methods
                    .iter()
                    .map(|m| match m {
                        MethodKind::PublicKey => "a key",
                        MethodKind::Password => "a password",
                        MethodKind::KeyboardInteractive => "a code or password",
                        MethodKind::HostBased => "computers it knows",
                        MethodKind::GssapiWithMic => "Kerberos, which FluxDesk does not support",
                        MethodKind::None => "nothing",
                    })
                    .collect();
                return Err(format!(
                    "The server did not accept this sign-in for {user}.{} Check the account name and the key.",
                    if takes.is_empty() {
                        String::new()
                    } else {
                        format!(" It takes: {}.", takes.join(", "))
                    }
                ));
            };
            match step {
                Step::In => return Ok(()),
                Step::More(next) => {
                    methods = next;
                    keys = true;
                    (asked, passwords) = (0, 0);
                    self.shared.note("One step of the sign-in is done. The server asks for another.");
                }
                Step::No => {}
            }
        }
    }

    async fn keys(
        &self,
        handle: &mut Handle<Client>,
        used: &mut Vec<PublicKey>,
    ) -> Result<Step, String> {
        let account = self.account;
        // `only` without files means the usual ones, as with OpenSSH.
        let files = if account.keys.is_empty() {
            usual_keys()
        } else {
            account.keys.clone()
        };
        let halves: Vec<_> = files.iter().filter(|path| path.is_file()).map(public_half).collect();
        let chosen: Vec<_> = halves.iter().flatten().collect();
        let mut agent = match self.agent {
            Some(socket) => agent(socket).await,
            None => None,
        };
        let mut held = match &mut agent {
            Some(agent) => agent.request_identities().await.unwrap_or_default(),
            None => Vec::new(),
        };
        let named = |identity: &AgentIdentity| {
            let public = half(identity);
            chosen.iter().any(|k| k.key_data() == public.key_data())
        };
        // Only an RSA key needs to know, and some servers never say. Without a
        // word about it, SHA-2 is right for every current one.
        let rsa = |key: &PublicKey| matches!(key.algorithm(), Algorithm::Rsa { .. });
        let mut hash = Some(HashAlg::Sha256);
        if held.iter().any(|i| rsa(&half(i))) || halves.iter().any(|k| k.as_ref().is_none_or(rsa)) {
            hash = handle.best_supported_rsa_hash().await.ok().flatten().unwrap_or(hash);
        }
        // The agent's copy of a chosen key first, which needs no passphrase.
        let first: Vec<_> = held.extract_if(.., |i| !account.keys.is_empty() && named(i)).collect();
        if account.only {
            held.retain(named);
        }
        let mut files = files.iter();
        for (turn, list) in [first, held].into_iter().enumerate() {
            if let Some(agent) = &mut agent {
                for identity in list {
                    if let done @ (Step::In | Step::More(_)) = self.lent(handle, agent, identity, hash, used).await {
                        return Ok(done);
                    }
                }
            }
            // Chosen files come before the rest of the agent, the usual ones after it.
            if (turn == 0) == account.keys.is_empty() {
                continue;
            }
            for path in files.by_ref() {
                if let done @ (Step::In | Step::More(_)) = self.file(handle, path, hash, used).await? {
                    return Ok(done);
                }
            }
        }
        Ok(Step::No)
    }

    /// One key of the agent.
    async fn lent(
        &self,
        handle: &mut Handle<Client>,
        agent: &mut Agent,
        identity: AgentIdentity,
        hash: Option<HashAlg>,
        used: &mut Vec<PublicKey>,
    ) -> Step {
        let public = half(&identity);
        let certificate = matches!(identity, AgentIdentity::Certificate { .. });
        if handle.is_closed()
            || (!certificate && used.iter().any(|k| k.key_data() == public.key_data()))
        {
            return Step::No;
        }
        let user = &self.account.user;
        let hash = hash.filter(|_| matches!(public.algorithm(), Algorithm::Rsa { .. }));
        let result = match identity {
            AgentIdentity::PublicKey { key, .. } => {
                used.push(public);
                handle.authenticate_publickey_with(user, key, hash, agent).await
            }
            AgentIdentity::Certificate { certificate, .. } => {
                handle.authenticate_certificate_with(user, certificate, hash, agent).await
            }
        };
        result.map(step).unwrap_or_else(|e| {
            self.shared.note(&format!("The key agent did not sign: {e}"));
            Step::No
        })
    }
    async fn file(
        &self,
        handle: &mut Handle<Client>,
        path: &PathBuf,
        hash: Option<HashAlg>,
        used: &mut Vec<PublicKey>,
    ) -> Result<Step, String> {
        if handle.is_closed() {
            return Ok(Step::No);
        }
        let user = &self.account.user;
        let shown = path.display().to_string();
        let mut wanted = false;
        if let Some(public) = public_half(path) {
            if used.iter().any(|k| k.key_data() == public.key_data()) {
                return Ok(Step::No);
            }
            let kind = hash.filter(|_| matches!(public.algorithm(), Algorithm::Rsa { .. }));
            let certificate = beside(path, "-cert.pub");
            if !certificate.exists() {
                let mut knock = Knock(false);
                let answer = handle
                    .authenticate_publickey_with(user, public.clone(), kind, &mut knock)
                    .await;
                if !knock.0 {
                    used.push(public);
                    return Ok(answer.map_or(Step::No, step));
                }
                wanted = true;
            }
        }
        let Some(key) = self.unlock(path, &shown).await? else {
            return Ok(Step::No);
        };
        let public = key.public_key().clone();
        let key = Arc::new(key);
        let signed = |k: &Arc<PrivateKey>| PrivateKeyWithHashAlg::new(k.clone(), hash);
        if let Ok(certificate) = load_openssh_certificate(beside(path, "-cert.pub")) {
            let answer = handle
                .authenticate_openssh_cert(user, signed(&key), certificate)
                .await;
            match answer.map(step) {
                Ok(Step::No) => {}
                Ok(done) => return Ok(done),
                Err(e) => self.shared.note(&format!("The certificate of {shown} was not used: {e}")),
            }
        }
        used.push(public);
        // The server just said that it takes this key, so it is not asked again.
        let answer = if wanted {
            handle.authenticate_publickey_direct(user, signed(&key)).await
        } else {
            handle.authenticate_publickey(user, signed(&key)).await
        };
        answer.map(step).map_err(|e| format!("{ENDED} {e}"))
    }

    /// None if this key cannot be used. The person hears why.
    async fn unlock(&self, path: &PathBuf, shown: &str) -> Result<Option<PrivateKey>, String> {
        use russh::keys::{Error, ssh_key};
        let kept = self.memory.get(&format!("key {shown}"));
        let mut phrase = kept;
        for attempt in 0..4 {
            let locked = match load_secret_key(path, phrase.as_ref().map(|p| p.as_str())) {
                Ok(key) if key.is_encrypted() => true,
                Ok(key) => {
                    if let Some(phrase) = phrase {
                        self.memory.keep(format!("key {shown}"), phrase);
                    }
                    return Ok(Some(key));
                }
                Err(Error::KeyIsEncrypted | Error::SshKey(ssh_key::Error::Encrypted)) => true,
                // With a passphrase, any other complaint means it was wrong.
                Err(_) if phrase.is_some() => true,
                Err(e) => {
                    self.shared.note(&format!("The key {shown} was not used: {e}"));
                    return Ok(None);
                }
            };
            if !locked || attempt == 3 {
                break;
            }
            let answer = self
                .shared
                .ask(json!({"type":"passphrase","key":shown,"again":attempt>0 && phrase.is_some()}))
                .await
                .ok_or(CANCELLED)?;
            // Going on without this key is an answer too.
            let Some(text) = answer["text"].as_str() else {
                return Ok(None);
            };
            phrase = Some(Zeroizing::new(text.to_owned()));
        }
        self.shared.note(&format!("The passphrase for {shown} was not right."));
        Ok(None)
    }

    /// The password that was given in advance or worked before, once.
    fn ready(&self, again: bool) -> Option<Zeroizing<String>> {
        if again {
            return None;
        }
        let place = self.account.place();
        self.memory.get(&place).or_else(|| self.account.password.clone())
    }
    async fn password(&self, handle: &mut Handle<Client>, again: bool) -> Result<Step, String> {
        let account = self.account;
        let ready = self.ready(again);
        let text = match ready {
            Some(text) => text,
            None => {
                let answer = self
                    .shared
                    .ask(json!({"type":"password","host":account.host,"port":account.port,"user":account.user,"again":again}))
                    .await;
                let text = answer.as_ref().and_then(|a| a["text"].as_str());
                Zeroizing::new(text.ok_or(CANCELLED)?.to_owned())
            }
        };
        let answer = handle
            .authenticate_password(&account.user, text.as_str())
            .await
            .map_err(|e| format!("{ENDED} {e}"))?;
        let step = step(answer);
        self.memory.drop(&account.place());
        if !matches!(step, Step::No) {
            self.memory.keep(account.place(), text);
        }
        Ok(step)
    }
    async fn questions(&self, handle: &mut Handle<Client>, again: bool) -> Result<Step, String> {
        let account = self.account;
        let failed = |e| format!("{ENDED} {e}");
        let mut reply = handle
            .authenticate_keyboard_interactive_start(&account.user, None)
            .await
            .map_err(failed)?;
        let mut ready = self.ready(again);
        let mut password = None;
        // A server could go on asking forever.
        for _ in 0..20 {
            let (name, instructions, prompts) = match reply {
                Reply::Success => {
                    if let Some(text) = password {
                        self.memory.keep(account.place(), text);
                    }
                    return Ok(Step::In);
                }
                Reply::Failure {
                    remaining_methods,
                    partial_success: true,
                } => return Ok(Step::More(remaining_methods)),
                Reply::Failure { .. } => {
                    self.memory.drop(&account.place());
                    return Ok(Step::No);
                }
                Reply::InfoRequest {
                    name,
                    instructions,
                    prompts,
                } => (name, instructions, prompts),
            };
            // Many servers ask for the password this way. A code from a phone
            // must not be taken for one.
            let plain = prompts.len() == 1 && !prompts[0].echo && asks_password(&prompts[0].prompt);
            let answers = if prompts.is_empty() {
                Vec::new()
            } else if plain && let Some(text) = ready.take() {
                password = Some(text.clone());
                vec![text.to_string()]
            } else {
                let list: Vec<_> = prompts
                    .iter()
                    .map(|p| json!({"text":p.prompt,"echo":p.echo}))
                    .collect();
                let answer = self
                    .shared
                    .ask(json!({"type":"prompts","host":account.host,"port":account.port,"user":account.user,
                        "name":name,"instructions":instructions,"prompts":list,"password":plain,"again":again}))
                    .await
                    .ok_or(CANCELLED)?;
                let list = answer["texts"].as_array().ok_or(CANCELLED)?;
                let mut texts: Vec<_> = list
                    .iter()
                    .map(|t| t.as_str().unwrap_or_default().to_owned())
                    .collect();
                texts.resize(prompts.len(), String::new());
                if plain {
                    password = Some(Zeroizing::new(texts[0].clone()));
                }
                texts
            };
            reply = handle
                .authenticate_keyboard_interactive_respond(answers)
                .await
                .map_err(failed)?;
        }
        Err("The server kept asking questions, so the sign-in was stopped.".into())
    }
}

fn beside(path: &std::path::Path, ending: &str) -> PathBuf {
    let mut name = path.as_os_str().to_owned();
    name.push(ending);
    name.into()
}
fn half(identity: &AgentIdentity) -> PublicKey {
    match identity {
        AgentIdentity::PublicKey { key, .. } => key.clone(),
        AgentIdentity::Certificate { certificate, .. } => {
            PublicKey::new(certificate.public_key().clone(), "")
        }
    }
}
/// Whether a question asks for the account's password. Codes that are good for
/// one time are often called passwords too.
fn asks_password(prompt: &str) -> bool {
    let prompt = prompt.to_lowercase();
    let other = ["one-time", "one time", "onetime", "otp", "code", "token", "oath", "verification", "new password", "retype"];
    prompt.contains("password") && !other.iter().any(|word| prompt.contains(word))
}
/// The public half of a key, which most files show without a passphrase.
fn public_half(path: &PathBuf) -> Option<PublicKey> {
    if let Ok(key) = PrivateKey::read_openssh_file(path) {
        return Some(key.public_key().clone());
    }
    load_public_key(beside(path, ".pub")).ok()
}
fn usual_keys() -> Vec<PathBuf> {
    let Some(home) = std::env::home_dir() else {
        return Vec::new();
    };
    ["id_ed25519", "id_ecdsa", "id_rsa"]
        .iter()
        .map(|name| home.join(".ssh").join(name))
        .filter(|path| path.is_file())
        .collect()
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_code_is_no_password() {
        for yes in ["Password: ", "me@box's password:", "(me@box) Password:"] {
            assert!(super::asks_password(yes), "{yes}");
        }
        for no in ["One-time password (OATH) for `me': ", "Verification code: ", "Password & verification code: ", "Passcode or option (1-3): ", "New password: "] {
            assert!(!super::asks_password(no), "{no}");
        }
    }
}
