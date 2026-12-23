//! Which host keys belong to which computer. OpenSSH's own list is read but
//! never changed. What the person trusts here goes to a file of our own,
//! which wins where both name a computer.
use hmac::{Hmac, KeyInit, Mac};
use russh::keys::{
    Algorithm, Certificate, PublicKey,
    ssh_key::{
        HashAlg,
        certificate::CertType,
        known_hosts::{Entry, HostPatterns, Marker},
        public::KeyData,
    },
};
use sha1::Sha1;
use std::{
    io::Write,
    path::{Path, PathBuf},
};

#[derive(Debug, PartialEq)]
pub enum Verdict {
    Known,
    /// Never seen. `others`: kinds of keys that are known for it instead.
    New { others: Vec<String> },
    /// Another key of this kind is on record, in this file and line.
    Changed { place: String, old: String },
    Revoked,
}
#[derive(Clone, Default)]
pub struct Trust {
    pub own: PathBuf,
    pub others: Vec<PathBuf>,
}
struct Record {
    entry: Entry,
    line: usize,
}

/// The name OpenSSH files a computer under.
pub fn title(host: &str, port: u16) -> String {
    let host = host.to_lowercase();
    if port == 22 {
        host
    } else {
        format!("[{host}]:{port}")
    }
}
fn glob(pattern: &[u8], text: &[u8]) -> bool {
    match (pattern.first(), text.first()) {
        (None, None) => true,
        (Some(b'*'), _) => {
            glob(&pattern[1..], text) || (!text.is_empty() && glob(pattern, &text[1..]))
        }
        (Some(b'?'), Some(_)) => glob(&pattern[1..], &text[1..]),
        (Some(a), Some(b)) if a.eq_ignore_ascii_case(b) => glob(&pattern[1..], &text[1..]),
        _ => false,
    }
}
fn names(patterns: &HostPatterns, title: &str) -> bool {
    match patterns {
        HostPatterns::Patterns(list) => {
            let mut hit = false;
            for pattern in list {
                // Long runs of stars would only cost time.
                if pattern.len() > 512 || pattern.matches('*').count() > 8 {
                    continue;
                }
                match pattern.strip_prefix('!') {
                    Some(not) if glob(not.as_bytes(), title.as_bytes()) => return false,
                    Some(_) => {}
                    None => hit |= glob(pattern.as_bytes(), title.as_bytes()),
                }
            }
            hit
        }
        HostPatterns::HashedName { salt, hash } => Hmac::<Sha1>::new_from_slice(salt)
            .is_ok_and(|mac| mac.chain_update(title.as_bytes()).verify_slice(hash).is_ok()),
    }
}
fn records(path: &Path, title: &str) -> Vec<Record> {
    // A comment in another encoding must not hide the keys around it.
    let Ok(bytes) = std::fs::read(path) else {
        return Vec::new();
    };
    String::from_utf8_lossy(&bytes)
        .lines()
        .enumerate()
        .filter_map(|(i, line)| {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                return None;
            }
            // A line this build cannot read, such as an unknown kind of key,
            // must not hide the others.
            let entry: Entry = line.parse().ok()?;
            names(entry.host_patterns(), title).then_some(Record { entry, line: i + 1 })
        })
        .collect()
}
fn same_kind(a: &Algorithm, b: &Algorithm) -> bool {
    match (a, b) {
        (Algorithm::Rsa { .. }, Algorithm::Rsa { .. }) => true,
        _ => a == b,
    }
}
impl Trust {
    fn files(&self) -> impl Iterator<Item = &PathBuf> {
        std::iter::once(&self.own).chain(&self.others)
    }
    /// A list that is there but cannot be read. What it says would be missed.
    pub fn unreadable(&self) -> Option<String> {
        self.files().find_map(|f| match std::fs::File::open(f) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => {
                Some(format!("{} could not be read: {e}.", f.display()))
            }
            _ => None,
        })
    }
    fn revoked(&self, title: &str, key: &KeyData) -> bool {
        self.files().flat_map(|f| records(f, title)).any(|r| {
            r.entry.marker() == Some(&Marker::Revoked) && r.entry.public_key().key_data() == key
        })
    }
    pub fn check(&self, title: &str, key: &PublicKey) -> Verdict {
        if self.revoked(title, key.key_data()) {
            return Verdict::Revoked;
        }
        let sets: Vec<_> = self.files().map(|f| (f, records(f, title))).collect();
        let mut others = Vec::new();
        for (file, list) in &sets {
            let plain = || list.iter().filter(|r| r.entry.marker().is_none());
            if plain().any(|r| r.entry.public_key().key_data() == key.key_data()) {
                return Verdict::Known;
            }
            if let Some(r) =
                plain().find(|r| same_kind(&r.entry.public_key().algorithm(), &key.algorithm()))
            {
                return Verdict::Changed {
                    place: format!("{}, line {}", file.display(), r.line),
                    old: r.entry.public_key().fingerprint(HashAlg::Sha256).to_string(),
                };
            }
            others.extend(plain().map(|r| r.entry.public_key().algorithm().to_string()));
        }
        others.dedup();
        Verdict::New { others }
    }
    /// Kinds of keys on record. A server has several, and asking for one of
    /// these first avoids a question about a key nobody has seen.
    pub fn kinds(&self, title: &str) -> Vec<Algorithm> {
        self.files()
            .flat_map(|f| records(f, title))
            .filter(|r| r.entry.marker().is_none())
            .map(|r| r.entry.public_key().algorithm())
            .collect()
    }
    fn authorities(&self, title: &str) -> Vec<PublicKey> {
        self.files()
            .flat_map(|f| records(f, title))
            .filter(|r| r.entry.marker() == Some(&Marker::CertAuthority))
            .map(|r| r.entry.public_key().clone())
            .collect()
    }
    pub fn has_authority(&self, title: &str) -> bool {
        !self.authorities(title).is_empty()
    }
    /// Whether an authority on record vouches that this is `host`.
    pub fn vouched(&self, title: &str, host: &str, cert: &Certificate) -> bool {
        let trusted: Vec<_> = self
            .authorities(title)
            .iter()
            .map(|k| k.fingerprint(HashAlg::Sha256))
            .collect();
        let key = PublicKey::new(cert.public_key().clone(), "");
        cert.cert_type() == CertType::Host
            && !trusted.is_empty()
            && cert.validate(&trusted).is_ok()
            // One without names would fit every computer.
            && cert.valid_principals().iter().any(|p| glob(p.as_bytes(), host.as_bytes()))
            // The key itself, or the authority that vouches for it.
            && !self.revoked(title, key.key_data())
            && !self.revoked(title, cert.signature_key())
    }
    /// Remember this key as the one of its kind.
    pub fn learn(&self, title: &str, key: &PublicKey) -> std::io::Result<()> {
        // Two windows can learn at the same moment.
        static ONE: std::sync::Mutex<()> = std::sync::Mutex::new(());
        let _one = super::lock(&ONE);
        let encoded = PublicKey::new(key.key_data().clone(), "")
            .to_openssh()
            .map_err(|_| std::io::ErrorKind::InvalidData)?;
        let old = match std::fs::read_to_string(&self.own) {
            Ok(text) => text,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
            Err(e) => return Err(e),
        };
        let mut text: String = old
            .lines()
            .filter(|line| {
                !line.parse::<Entry>().is_ok_and(|e| {
                    e.marker().is_none()
                        && names(e.host_patterns(), title)
                        && same_kind(&e.public_key().algorithm(), &key.algorithm())
                })
            })
            .flat_map(|line| [line, "\n"])
            .collect();
        text += &format!("{title} {encoded}\n");
        if let Some(folder) = self.own.parent() {
            std::fs::create_dir_all(folder)?;
        }
        // Never leave half a list behind.
        let next = self.own.with_extension("new");
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create(true).truncate(true);
        #[cfg(unix)]
        std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
        let mut file = options.open(&next)?;
        file.write_all(text.as_bytes())?;
        file.sync_all()?;
        drop(file);
        std::fs::rename(&next, &self.own)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use russh::keys::{PrivateKey, key::safe_rng};
    fn key() -> PublicKey {
        PrivateKey::random(&mut safe_rng(), Algorithm::Ed25519)
            .unwrap()
            .public_key()
            .clone()
    }
    fn text(key: &PublicKey) -> String {
        PublicKey::new(key.key_data().clone(), "").to_openssh().unwrap()
    }
    #[test]
    fn authorities_count_until_they_are_revoked() {
        use russh::keys::ssh_key::certificate::Builder;
        let folder = std::env::temp_dir().join(format!("fluxdesk-ca-{}", std::process::id()));
        std::fs::create_dir_all(&folder).unwrap();
        let theirs = folder.join("known_hosts");
        let trust = Trust { own: folder.join("own"), others: vec![theirs.clone()] };
        let authority = PrivateKey::random(&mut safe_rng(), Algorithm::Ed25519).unwrap();
        let certificate = |name: &str| {
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_secs();
            let mut b = Builder::new_with_random_nonce(&mut safe_rng(), key().key_data().clone(), now - 60, now + 60).unwrap();
            b.cert_type(CertType::Host).unwrap();
            b.valid_principal(name).unwrap();
            b.sign(&authority).unwrap()
        };
        let (right, other) = (certificate("box.example"), certificate("else.example"));
        assert!(!trust.vouched("box.example", "box.example", &right));
        let line = format!("@cert-authority *.example {}\n", text(authority.public_key()));
        std::fs::write(&theirs, &line).unwrap();
        assert!(trust.has_authority("box.example") && trust.vouched("box.example", "box.example", &right));
        assert!(!trust.vouched("box.example", "box.example", &other), "for another computer");
        std::fs::write(&theirs, format!("{line}@revoked * {}\n", text(authority.public_key()))).unwrap();
        assert!(!trust.vouched("box.example", "box.example", &right), "revoked");
        std::fs::remove_dir_all(folder).unwrap();
    }
    #[test]
    fn names_wildcards_hashes_and_changes() {
        let folder = std::env::temp_dir().join(format!("fluxdesk-trust-{}", std::process::id()));
        std::fs::create_dir_all(&folder).unwrap();
        let theirs = folder.join("known_hosts");
        let (a, b, c, d) = (key(), key(), key(), key());
        let mut mac = Hmac::<Sha1>::new_from_slice(b"01234567890123456789").unwrap();
        mac.update(b"hidden.example");
        let hash = mac.finalize().into_bytes();
        let b64 = |b: &[u8]| {
            // Enough of base64 for one test line.
            const T: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            b.chunks(3)
                .flat_map(|c| {
                    let n = c.iter().fold(0u32, |n, v| n << 8 | u32::from(*v)) << (8 * (3 - c.len()));
                    (0..4).map(move |i| {
                        if i > c.len() { '=' } else { T[(n >> (18 - 6 * i)) as usize & 63] as char }
                    })
                })
                .collect::<String>()
        };
        std::fs::write(
            &theirs,
            format!(
                "# a comment\nbroken line\nbox.example,10.0.0.1 {}\n*.lab,!bad.lab {}\n|1|{}|{} {}\n[box.example]:2222 {}\n@revoked * {}\n",
                text(&a), text(&b), b64(b"01234567890123456789"), b64(&hash), text(&c), text(&b), text(&d)
            ),
        )
        .unwrap();
        let trust = Trust { own: folder.join("own/trusted"), others: vec![theirs.clone()] };
        assert_eq!(trust.check(&title("Box.Example", 22), &a), Verdict::Known);
        assert_eq!(trust.check("10.0.0.1", &a), Verdict::Known);
        assert_eq!(trust.check("one.lab", &b), Verdict::Known);
        assert_eq!(trust.check("bad.lab", &b), Verdict::New { others: vec![] });
        assert_eq!(trust.check("hidden.example", &c), Verdict::Known);
        assert_eq!(trust.check(&title("box.example", 2222), &b), Verdict::Known);
        assert_eq!(trust.check("anything", &d), Verdict::Revoked);
        // A comment in Latin-1 changes nothing about the rest.
        let mut text_ = std::fs::read(&theirs).unwrap();
        text_.splice(0..0, *b"# B\xfcro\n");
        std::fs::write(&theirs, text_).unwrap();
        assert_eq!(trust.check("anything", &d), Verdict::Revoked);
        assert!(matches!(trust.check("box.example", &b), Verdict::Changed { .. }));
        assert!(matches!(trust.check("box.example", &b), Verdict::Changed { ref place, .. } if place.ends_with("line 4")));
        // Our own file wins, and theirs stays as it was.
        let before = std::fs::read(&theirs).unwrap();
        trust.learn("box.example", &b).unwrap();
        assert_eq!(trust.check("box.example", &b), Verdict::Known);
        trust.learn("box.example", &c).unwrap();
        assert!(matches!(trust.check("box.example", &b), Verdict::Changed { .. }));
        assert_eq!(std::fs::read_to_string(&trust.own).unwrap().lines().count(), 1);
        assert_eq!(std::fs::read(&theirs).unwrap(), before);
        std::fs::remove_dir_all(folder).unwrap();
    }
}
