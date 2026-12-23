"""Credential vault with encrypted storage, rotation and audited checkout.

Secrets are sealed with AES-256-GCM under FLUX_VAULT_KEY, which stays outside
the database. A manual rotation stores the new value and waits until an
administrator confirms that it was applied on the target system. Passwords of
LDAP and Active Directory accounts below the base DNs that FLUX_VAULT_LDAP_BASES
lists for a directory in FLUX_VAULT_LDAP can also be changed there by the
service, which seals the new value first and keeps the old one current until
the directory accepts the change.
"""
import base64
import hashlib
import json
import os
import re
import secrets
import sqlite3
import string
from urllib.parse import urlsplit

if __package__:
    from .identity import Error, ldap_tls, require
    from .operations import integer, text
else:
    from identity import Error, ldap_tls, require
    from operations import integer, text

KINDS = ("password", "ssh-key", "api-token", "note")
GROUP = re.compile(r"[\w .@()+-]{1,48}")
DIRECTORY = re.compile(r"[A-Za-z0-9_.-]{1,32}")
CLASSES = {"lower": string.ascii_lowercase, "upper": string.ascii_uppercase, "digits": string.digits,
           "symbols": "!#$%&()*+,-./:;<=>?@[]^_{|}~"}
APPROVAL_SECONDS = 900   # An approved request must be used within 15 minutes.
REQUEST_SECONDS = 86400  # Undecided requests lapse after a day.
STAGE_SECONDS = 300      # A directory rotation without an answer by then counts as interrupted.
OPEN = ("requested", "approved")
# One RFC 4514 attribute=value. A value may not begin with # (BER in hex) or hold unescaped quotes, semicolons or
# angle brackets, which directories read as LDAPv2 or Active Directory syntax for another name.
ESCAPE = r'\\(?:[0-9A-Fa-f]{2}|[ "#+,;<=>\\])'
AVA = re.compile(rf' *([A-Za-z][A-Za-z0-9-]*|[0-9]+(?:\.[0-9]+)*) *= *((?:[^ "#+,;<>\\]|{ESCAPE})'
                 rf'(?:[^"+,;<>\\]|{ESCAPE})*?) *([,+]|\Z)')
PIECE = re.compile(r"\\([0-9A-Fa-f]{2})|\\(.)|([^\\]+)", re.S)


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS vault_entries(id INTEGER PRIMARY KEY, name TEXT UNIQUE COLLATE NOCASE,
            kind TEXT, username TEXT, target TEXT, notes TEXT, members TEXT, groups TEXT, minutes INTEGER,
            exclusive INTEGER, approval INTEGER, rotate_days INTEGER, rotate_checkin INTEGER,
            version INTEGER, key_id TEXT, secret BLOB, previous_version INTEGER, previous_key TEXT,
            previous BLOB, pending INTEGER DEFAULT 0, due INTEGER DEFAULT 0, rotated INTEGER,
            created INTEGER, changed INTEGER);
        CREATE TABLE IF NOT EXISTS vault_checkouts(id INTEGER PRIMARY KEY, entry INTEGER, member INTEGER,
            reason TEXT, ticket INTEGER, requested INTEGER, state TEXT, approver INTEGER, decided INTEGER,
            released INTEGER, until INTEGER, ended INTEGER, version INTEGER);
        CREATE INDEX IF NOT EXISTS vault_checkouts_by_state ON vault_checkouts(state,entry);
        CREATE INDEX IF NOT EXISTS vault_checkouts_by_entry ON vault_checkouts(entry,id);
        CREATE TABLE IF NOT EXISTS vault_rotations(id INTEGER PRIMARY KEY, entry INTEGER, version INTEGER,
            actor INTEGER, at INTEGER, method TEXT, confirmed INTEGER DEFAULT 0, confirmer INTEGER);
        CREATE TABLE IF NOT EXISTS vault_scope(id INTEGER PRIMARY KEY CHECK(id=1), scope TEXT);
    """)
    # account names a configured directory and a DN. staged holds a value sealed before the directory changes.
    columns = {r[1] for r in db.execute("PRAGMA table_info(vault_entries)")}
    for name, kind in (("account", "TEXT"), ("staged_key", "TEXT"), ("staged", "BLOB"), ("staged_at", "INTEGER")):
        if name not in columns:
            db.execute(f"ALTER TABLE vault_entries ADD COLUMN {name} {kind}")


def decode(value):
    message = "Set each vault key to the base64url encoding of 32 random bytes."
    try:
        raw = base64.urlsafe_b64decode(value + "=" * (-len(value) % 4))
    except (ValueError, TypeError) as exc:
        raise Error(message) from exc
    require(len(raw) == 32 and base64.urlsafe_b64encode(raw).decode().rstrip("=") == value.rstrip("="), message)
    return raw


def key_id(key):
    return hashlib.sha256(b"fluxdesk vault key\0" + key).hexdigest()[:8]


def cipher(key):
    try:
        from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    except ImportError as exc:
        raise Error("Install the server's vault dependencies.", 503) from exc
    return AESGCM(key)


def associated(scope, entry, version, kid):
    # Binds a ciphertext to its workspace, entry, version and key, so rows can neither be swapped nor copied to
    # another workspace that shares the key, such as a tenant of the same provider. Format 1 lacks the workspace.
    if scope is None:
        return f"fluxdesk-vault-v1|{entry}|{version}|{kid}".encode()
    return f"fluxdesk-vault-v2|{scope}|{entry}|{version}|{kid}".encode()


class Keys:
    def __init__(self, current, old):
        self.current = key_id(current)
        self.known = {key_id(k): k for k in (*old, current)}
        self.scope = None  # The workspace's identity from bind(). Format 1 applies until then.

    def seal(self, entry, version, value, kid=None):
        kid = kid or self.current
        nonce = secrets.token_bytes(12)
        sealed = cipher(self.known[kid]).encrypt(nonce, value.encode(), associated(self.scope, entry, version, kid))
        return kid, nonce + sealed

    def open(self, entry, version, kid, blob, legacy=False):
        key = self.known.get(kid)
        require(key and isinstance(blob, bytes) and len(blob) > 28, "A vault entry is unavailable.", 503)
        aead, data = cipher(key), associated(None if legacy else self.scope, entry, version, kid)
        from cryptography.exceptions import InvalidTag
        try:
            return aead.decrypt(blob[:12], blob[12:], data).decode()
        except (InvalidTag, UnicodeDecodeError) as exc:
            raise Error("A vault entry failed its integrity check.", 503) from exc


def bind(ws, keys):
    """Binds every sealed value to a random identity of this database, created once, resealing values of format 1.
    A value that fails its integrity check stays as it is and never opens. Removing the identity does the same to
    every value, so nothing falls back to format 1."""
    db = ws.db
    with db:
        db.execute("BEGIN IMMEDIATE")
        found = db.execute("SELECT scope FROM vault_scope").fetchone()
        if found:
            keys.scope = found[0]
            return
        rows = db.execute("""SELECT id,version,key_id,secret,previous_version,previous_key,previous,staged_key,staged
                             FROM vault_entries""").fetchall()
        try:
            if rows:
                cipher(bytes(32))
        except Error:
            return  # Nothing opens without the library, and the next start reseals.
        keys.scope, done, failed = secrets.token_hex(16), 0, 0
        for row in rows:
            changes, broken = {}, False
            for kid, blob, version in (("key_id", "secret", row["version"]), ("staged_key", "staged", row["version"] + 1),
                                       ("previous_key", "previous", row["previous_version"])):
                if row[blob] is not None:
                    try:
                        value = keys.open(row["id"], version, row[kid], row[blob], legacy=True)
                    except Error:
                        broken = True
                        continue
                    changes[kid], changes[blob] = keys.seal(row["id"], version, value, row[kid])
            if changes:
                db.execute(f"UPDATE vault_entries SET {'=?,'.join(changes)}=? WHERE id=?", (*changes.values(), row["id"]))
            done, failed = done + bool(changes), failed + broken
        db.execute("INSERT INTO vault_scope VALUES (1,?)", (keys.scope,))
        if rows:
            ws.log(0, "vault entries resealed",
                   f"{done} entries" + (f" · {failed} failed the integrity check" if failed else ""))


def ldap3_module():
    try:
        import ldap3
    except ImportError as exc:
        raise Error("Install the server's LDAP dependencies.", 503) from exc
    return ldap3


def reason(conn):
    # ldap3 describes results with fixed names such as constraintViolation. Never pass on server text.
    found = (getattr(conn, "result", None) or {}).get("description")
    return found if isinstance(found, str) and re.fullmatch(r"[A-Za-z]{1,40}", found) else "refused"


def rdns(dn):
    """The RDNs of a distinguished name, root last, each a sorted tuple of (type, value) pairs compared without
    case. None for a name outside strict RFC 4514, which a directory might read differently."""
    names, rdn, at = [], [], 0
    try:
        while found := AVA.match(dn, at):
            value = b"".join(bytes([int(h, 16)]) if h else (c or run).encode() for h, c, run in PIECE.findall(found[2]))
            rdn.append((found[1].lower(), value.decode().casefold()))
            at = found.end()
            if found[3] != "+":
                names.append(tuple(sorted(rdn)))
                rdn = []
                if not found[3]:
                    return tuple(names)
    except UnicodeError:
        pass
    return None


class Target:
    """A directory where the vault changes account passwords. Every connection is encrypted and verified."""

    def __init__(self, name, spec, config):
        message = f"Set FLUX_VAULT_LDAP[{name}] to url, kind and optional bindDn, passwordEnv, ca and starttls."
        require(isinstance(spec, dict) and set(spec) <= {"url", "kind", "bindDn", "passwordEnv", "ca", "starttls"}
                and isinstance(spec.get("url"), str) and spec.get("kind") in ("ad", "ldap")
                and type(spec.get("starttls", False)) is bool, message)
        self.name, self.kind, self.starttls = name, spec["kind"], spec.get("starttls", False)
        u = urlsplit(spec["url"])
        require(u.scheme in ("ldaps", "ldap") and u.hostname and not u.username and not u.password
                and u.path in ("", "/") and not u.query and not u.fragment and (u.scheme == "ldaps") != self.starttls,
                f"Use ldaps://host, or ldap://host with starttls, for FLUX_VAULT_LDAP[{name}].")
        self.host, self.port = u.hostname, u.port or (636 if u.scheme == "ldaps" else 389)
        self.ca = spec.get("ca") or None
        require(self.ca is None or (isinstance(self.ca, str) and os.path.isfile(self.ca)),
                f"The ca of FLUX_VAULT_LDAP[{name}] must name a CA certificate file.")
        self.bind_dn, self.bind_password = spec.get("bindDn", ""), ""
        require(isinstance(self.bind_dn, str) and len(self.bind_dn) <= 1024 and self.bind_dn.isprintable(), message)
        if self.bind_dn:
            variable = spec.get("passwordEnv")
            require(isinstance(variable, str) and re.fullmatch(r"[A-Z][A-Z0-9_]{0,63}", variable) and config.get(variable),
                    f"Put the password of FLUX_VAULT_LDAP[{name}] in the variable named by its passwordEnv.")
            self.bind_password = config[variable]
        else:
            require("passwordEnv" not in spec, message)
        self.bases = []  # From FLUX_VAULT_LDAP_BASES. Without them no account of this directory changes.
        self.connect = self.open  # Tests substitute an offline directory.

    def permits(self, dn):
        """Whether dn is a base or below one, compared RDN by RDN. A service account can often reset every
        password, a domain administrator's too, so a text suffix such as cn=x\\,ou=Service would not do."""
        name = rdns(dn)
        return bool(name) and any(len(b) <= len(name) and name[len(name) - len(b):] == b for b in self.bases)

    def open(self, user, password):
        ldap3 = ldap3_module()
        tls = ldap_tls(ldap3, self.ca, self.host)
        server = ldap3.Server(self.host, port=self.port, use_ssl=not self.starttls, tls=tls, get_info=ldap3.NONE,
                              connect_timeout=5)
        conn = ldap3.Connection(server, user=user, password=password, receive_timeout=10, raise_exceptions=False,
                                auto_referrals=False)
        if self.starttls:
            conn.open(read_server_info=False)
            require(conn.start_tls(read_server_info=False), "Directory unavailable.", 503)
        return conn

    def change(self, dn, new, olds):
        """Sets the password of dn. Returns ("applied" | "refused" | "unknown", reason without secrets).
        Without a service account the account changes its own password with the value the vault holds."""
        from ldap3.core.exceptions import LDAPException
        failures = (LDAPException, OSError, ValueError, Error)
        conn, old, why = None, None, "refused"
        try:
            for user, candidate in ([(self.bind_dn, self.bind_password)] if self.bind_dn else [(dn, o) for o in olds]):
                conn = self.connect(user, candidate)
                if conn.bind():
                    old = None if self.bind_dn else candidate
                    break
                why = ("service account " if self.bind_dn else "stored password ") + reason(conn)
                close(conn, failures)
            else:
                return "refused", why
        except failures:
            return "refused", "unavailable"
        try:
            if self.kind == "ad":
                done = conn.extend.microsoft.modify_password(dn, new, old_password=old)
            else:
                done = conn.extend.standard.modify_password(user=dn, old_password=old, new_password=new)
            why = reason(conn)
        except failures:
            done = None  # The request may have reached the directory before the connection failed.
        finally:
            close(conn, failures)
        if done is True:
            return "applied", ""
        if done is False:
            return "refused", why
        # No answer, or a password the directory chose itself: ask whether the new one works.
        try:
            probe = self.connect(dn, new)
            accepted = bool(probe.bind())
            close(probe, failures)
        except failures:
            accepted = False
        return ("applied", "") if accepted else ("unknown", "no answer")


def close(conn, failures):
    try:
        conn.unbind()
    except failures:
        pass


def configure(ws, config):
    ws.vault = None
    current = config.get("FLUX_VAULT_KEY", "").strip()
    old = [v.strip() for v in config.get("FLUX_VAULT_OLD_KEYS", "").split(",") if v.strip()]
    directories = config.get("FLUX_VAULT_LDAP", "").strip()
    bases = config.get("FLUX_VAULT_LDAP_BASES", "").strip()
    if not current:
        require(not old, "Set FLUX_VAULT_KEY before listing old vault keys.")
        require(not directories and not bases, "Set FLUX_VAULT_KEY before FLUX_VAULT_LDAP.")
        return
    require(directories or not bases, "Set FLUX_VAULT_LDAP before FLUX_VAULT_LDAP_BASES.")
    # provider.py sets FLUX_PROVIDER_TENANT. Administrators of hosted workspaces are customers, not directory operators.
    require(not directories or not config.get("FLUX_PROVIDER_TENANT"),
            "Hosted workspaces cannot change directory passwords. Remove FLUX_VAULT_LDAP.")
    keys = Keys(decode(current), [decode(v) for v in old])
    used = {k for row in ws.db.execute("SELECT key_id,previous_key,staged_key FROM vault_entries") for k in row if k}
    require(used <= set(keys.known), "Vault entries use a key that is not configured. Add it to FLUX_VAULT_OLD_KEYS.")
    keys.targets = {}
    if directories:
        try:
            spec = json.loads(directories)
        except ValueError as exc:
            raise Error("Set FLUX_VAULT_LDAP to a JSON object of directories.") from exc
        require(isinstance(spec, dict) and 0 < len(spec) <= 20 and all(isinstance(n, str) and DIRECTORY.fullmatch(n)
                                                                         for n in spec),
                "Name up to 20 directories in FLUX_VAULT_LDAP with letters, digits, dots, dashes or underscores.")
        keys.targets = {name: Target(name, item, config) for name, item in spec.items()}
        message = "Set FLUX_VAULT_LDAP_BASES to a JSON object from directory names to lists of 1 to 20 base DNs."
        try:
            allowed = json.loads(bases or "{}")
        except ValueError as exc:
            raise Error(message) from exc
        require(isinstance(allowed, dict) and set(allowed) <= set(keys.targets)
                and all(isinstance(v, list) and 0 < len(v) <= 20 for v in allowed.values()), message)
        for name, items in allowed.items():
            found = [rdns(b) if isinstance(b, str) and len(b) <= 1024 and b.isprintable() else None for b in items]
            require(all(found), f"Check the base DNs of {name} in FLUX_VAULT_LDAP_BASES.")
            keys.targets[name].bases = found
    # Destroyed versions, closed records and values resealed by bind() are overwritten, not left in free pages.
    ws.db.execute("PRAGMA secure_delete=ON")
    bind(ws, keys)
    ws.vault = keys


def enabled(ws):
    keys = getattr(ws, "vault", None)
    require(keys, "The credential vault is not configured.", 404)
    return keys


def optional(body, field, size):
    value = body.get(field, "")
    return "" if value in ("", None) else text(value, size)


def flag(body, field, default):
    value = body.get(field, default)
    require(type(value) is bool, "Invalid " + field + ".", 400)
    return value


def secret_value(kind, value):
    try:
        size = len(value.encode()) if isinstance(value, str) else 0
    except UnicodeError as exc:
        raise Error("Invalid secret.", 400) from exc
    require(0 < size <= 16384, "A secret holds 1 to 16384 bytes.", 400)
    extra = "" if kind in ("password", "api-token") else "\n\r\t"
    require(all(c.isprintable() or c in extra for c in value), "Remove control characters from the secret.", 400)
    return value


def generate(options):
    require(isinstance(options, dict) and set(options) <= {"length", "classes"}, "Invalid generator options.", 400)
    length = integer(options.get("length", 32), 16, 128)
    classes = options.get("classes", list(CLASSES))
    require(isinstance(classes, list) and classes and len(set(classes)) == len(classes)
            and all(c in CLASSES for c in classes), "Choose character classes.", 400)
    pool = "".join(CLASSES[c] for c in classes)
    while True:
        value = "".join(secrets.choice(pool) for _ in range(length))
        if all(any(ch in CLASSES[c] for ch in value) for c in classes):
            return value


def fields(ctx, body):
    members = body.get("members", [])
    require(isinstance(members, list) and len(members) <= 100
            and all(type(m) is int and m in ctx.members for m in members), "Choose active members.", 400)
    groups = body.get("groups", [])
    require(isinstance(groups, list) and len(groups) <= 50 and all(
        isinstance(g, str) and GROUP.fullmatch(g) and g.strip() == g for g in groups), "Invalid groups.", 400)
    kind = body.get("kind")
    require(kind in KINDS, "Invalid credential kind.", 400)
    account = body.get("account")
    if account is not None:
        require(kind == "password", "Only passwords can be changed on a directory account.", 400)
        require(isinstance(account, dict) and set(account) == {"directory", "dn"}
                and account["directory"] in ctx.ws.vault.targets, "Choose a directory from FLUX_VAULT_LDAP.", 400)
        dn = account["dn"]
        require(isinstance(dn, str) and 3 <= len(dn) <= 1024 and dn.isprintable() and "=" in dn and dn.strip() == dn,
                "Enter the distinguished name of the account.", 400)
        require(ctx.ws.vault.targets[account["directory"]].permits(dn),
                "Choose an account at or below a base DN that FLUX_VAULT_LDAP_BASES lists for this directory.", 400)
    return dict(account=json.dumps(account) if account else "",
                name=text(body.get("name"), 80), kind=kind, username=optional(body, "username", 128),
                target=optional(body, "target", 200), notes=optional(body, "notes", 500),
                members=json.dumps(list(dict.fromkeys(members))), groups=json.dumps(list(dict.fromkeys(groups))),
                minutes=integer(body.get("minutes", 60), 5, 480), exclusive=int(flag(body, "exclusive", True)),
                approval=int(flag(body, "approval", False)), rotate_days=integer(body.get("rotateDays", 0), 0, 3650),
                rotate_checkin=int(flag(body, "rotateOnCheckin", False)))


def allowed(ctx, row):
    if ctx.workspace_admin or ctx.uid in json.loads(row["members"]):
        return True
    return bool(set(json.loads(row["groups"])) & ctx.ws.access.groups(ctx.me))


def entry(ctx, eid, admin=False):
    row = ctx.db.execute("SELECT * FROM vault_entries WHERE id=?", (eid,)).fetchone()
    # Entries outside the caller's access look the same as missing ones.
    require(row and (ctx.workspace_admin if admin else allowed(ctx, row)), "Vault entry not found.", 404)
    return row


def due(row, now):
    return not row["pending"] and bool(row["due"] or (row["rotate_days"] and row["rotated"] + row["rotate_days"] * 86400 <= now))


def staging(row, now):
    """A directory rotation of this entry is waiting for its answer."""
    return row["staged"] is not None and row["staged_at"] > now - STAGE_SECONDS


def describe(ctx, row, now, releases):
    item = dict(id=row["id"], name=row["name"], kind=row["kind"], username=row["username"], target=row["target"],
                notes=row["notes"], minutes=row["minutes"], exclusive=bool(row["exclusive"]),
                approval=bool(row["approval"]), rotateDays=row["rotate_days"],
                rotateOnCheckin=bool(row["rotate_checkin"]), version=row["version"], pending=bool(row["pending"]),
                rotated=row["rotated"], due=due(row, now))
    active = releases.get(row["id"], [])
    item["checkouts"] = len(active)
    item["mine"] = next((r["until"] for r in active if r["member"] == ctx.uid), None)
    if ctx.admin:
        item["holders"] = [dict(member=r["member"], until=r["until"], checkout=r["id"])
                           for r in active if ctx.oversees(r["member"])]
    item["directory"] = bool(row["account"])
    if ctx.workspace_admin:
        item["members"], item["groups"] = json.loads(row["members"]), json.loads(row["groups"])
        item["account"] = json.loads(row["account"]) if row["account"] else None
        item["rotating"] = staging(row, now)
    return item


def listing(ctx):
    enabled(ctx.ws)
    db, now = ctx.db, ctx.now
    releases = {}
    for r in db.execute("SELECT id,entry,member,until FROM vault_checkouts WHERE state='released' AND until>?", (now,)):
        releases.setdefault(r["entry"], []).append(r)
    entries = [describe(ctx, row, now, releases)
               for row in db.execute("SELECT * FROM vault_entries ORDER BY name") if allowed(ctx, row)]
    requests = [dict(r) for r in db.execute("""SELECT c.id,c.entry,e.name,c.state,c.reason,c.requested,c.decided
        FROM vault_checkouts c JOIN vault_entries e ON e.id=c.entry WHERE c.member=? AND c.state IN ('requested','approved')
        AND ((c.state='requested' AND c.requested>?) OR (c.state='approved' AND c.decided>?)) ORDER BY c.id""",
        (ctx.uid, now - REQUEST_SECONDS, now - APPROVAL_SECONDS))]
    approvals = []
    if ctx.admin:
        approvals = [dict(r) for r in db.execute("""SELECT c.id,c.entry,e.name,c.member,c.reason,c.ticket,c.requested
            FROM vault_checkouts c JOIN vault_entries e ON e.id=c.entry
            WHERE c.state='requested' AND c.requested>? ORDER BY c.id""", (now - REQUEST_SECONDS,))
            if r["member"] != ctx.uid and ctx.oversees(r["member"])]
    return {"entries": entries, "requests": requests, "approvals": approvals}


def save(ctx):
    keys = enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    body, db, now = ctx.body, ctx.db, ctx.now
    values = fields(ctx, body)
    columns = ",".join(values)
    try:
        if "id" in body:
            eid = integer(body["id"])
            require("secret" not in body, "Use vault-rotate to change a secret.", 400)
            row = entry(ctx, eid, admin=True)
            require(row["kind"] == values["kind"], "The kind of a vault entry cannot change.", 409)
            db.execute(f"UPDATE vault_entries SET {'=?,'.join(values)}=?,changed=? WHERE id=?",
                       (*values.values(), now, eid))
            ctx.log("vault entry updated", str(eid))
            return {"id": eid}
        secret = secret_value(values["kind"], body.get("secret"))
        require(db.execute("SELECT COUNT(*) FROM vault_entries").fetchone()[0] < 5000, "Vault entry limit reached.", 409)
        eid = db.execute(f"INSERT INTO vault_entries({columns},version,rotated,created,changed) VALUES "
                         f"({','.join('?' for _ in values)},1,?,?,?)", (*values.values(), now, now, now)).lastrowid
    except sqlite3.IntegrityError as exc:
        raise Error("Name already exists.", 409) from exc
    kid, blob = keys.seal(eid, 1, secret)
    db.execute("UPDATE vault_entries SET key_id=?,secret=? WHERE id=?", (kid, blob, eid))
    ctx.log("vault entry created", f"{eid} · {values['kind']}")
    return {"id": eid}


def delete(ctx):
    enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    row = entry(ctx, integer(ctx.body.get("id")), admin=True)
    require(not staging(row, ctx.now), "Wait for the directory rotation of this entry to finish.", 409)
    eid = row["id"]
    ctx.db.execute("""UPDATE vault_checkouts SET state='cancelled',ended=? WHERE entry=?
                      AND state IN ('requested','approved','released')""", (ctx.now, eid))
    ctx.db.execute("DELETE FROM vault_entries WHERE id=?", (eid,))
    ctx.log("vault entry deleted", str(eid))
    return {}


def lapse(db, eid, uid, now):
    """Expire the caller's stale request so a new one can start."""
    db.execute("""UPDATE vault_checkouts SET state='expired',ended=? WHERE entry=? AND member=?
                  AND ((state='requested' AND requested<=?) OR (state='approved' AND decided<=?))""",
               (now, eid, uid, now - REQUEST_SECONDS, now - APPROVAL_SECONDS))


def checkout(ctx):
    keys = enabled(ctx.ws)
    cipher(bytes(32))  # Refuse before recording anything when the cipher is unavailable.
    body, db, now, uid = ctx.body, ctx.db, ctx.now, ctx.uid
    row = entry(ctx, integer(body.get("id")))
    eid = row["id"]
    if body.get("previous", False) is not False:
        require(body["previous"] is True and ctx.workspace_admin, "Only workspace administrators see earlier versions.")
        require(row["pending"] and row["previous"] is not None, "No earlier version is waiting for rotation.", 409)
        value = keys.open(eid, row["previous_version"], row["previous_key"], row["previous"])
        db.execute("""INSERT INTO vault_checkouts(entry,member,reason,requested,state,released,until,ended,version)
                      VALUES (?,?,?,?,'viewed',?,?,?,?)""",
                   (eid, uid, "rotation", now, now, now, now, row["previous_version"]))
        ctx.log("vault earlier version released", f"{eid} · version {row['previous_version']}")
        return {"state": "released", "secret": value, "version": row["previous_version"]}
    lapse(db, eid, uid, now)
    request = db.execute("""SELECT * FROM vault_checkouts WHERE entry=? AND member=? AND state IN ('requested','approved')
                            ORDER BY id DESC LIMIT 1""", (eid, uid)).fetchone()
    if request and request["state"] == "requested":
        return {"state": "requested", "request": request["id"]}
    if request:
        reason = request["reason"]
    else:
        reason = text(body.get("reason"), 200)
        ticket = body.get("ticket")
        if ticket is not None:
            case = db.execute("SELECT author,assigned FROM requests WHERE id=?", (integer(ticket),)).fetchone()
            # Only a ticket the caller can already see may be cited, so IDs cannot be probed.
            require(case and (uid in (case["author"], case["assigned"]) or (ctx.admin and (
                    not ctx.me.get("scope") or ctx.oversees(case["author"])))),
                    "Support request not found.", 404)
        if row["approval"]:
            rid = db.execute("""INSERT INTO vault_checkouts(entry,member,reason,ticket,requested,state)
                                VALUES (?,?,?,?,?,'requested')""", (eid, uid, reason, ticket, now)).lastrowid
            ctx.log("vault checkout requested", f"{eid} · {reason}")
            return {"state": "requested", "request": rid}
    held = [r["member"] for r in db.execute(
        "SELECT member FROM vault_checkouts WHERE entry=? AND state='released' AND until>?", (eid, now))]
    require(uid not in held, "Check in this credential first.", 409)
    require(not (row["exclusive"] and held), "Another member has this credential checked out.", 409)
    value = keys.open(eid, row["version"], row["key_id"], row["secret"])
    until = now + row["minutes"] * 60
    if request:
        cid = request["id"]
        db.execute("UPDATE vault_checkouts SET state='released',released=?,until=?,version=? WHERE id=?",
                   (now, until, row["version"], cid))
    else:
        cid = db.execute("""INSERT INTO vault_checkouts(entry,member,reason,ticket,requested,state,released,until,version)
                            VALUES (?,?,?,?,?,'released',?,?,?)""",
                         (eid, uid, reason, ticket, now, now, until, row["version"])).lastrowid
    ctx.log("vault checkout", f"{eid} · {reason}")
    return {"state": "released", "secret": value, "until": until, "checkout": cid, "version": row["version"]}


def approve(ctx):
    enabled(ctx.ws)
    ctx.require_admin()
    body, db, now = ctx.body, ctx.db, ctx.now
    decision = body.get("approve")
    require(type(decision) is bool, "Approve or deny the request.", 400)
    request = db.execute("SELECT * FROM vault_checkouts WHERE id=?", (integer(body.get("request")),)).fetchone()
    require(request and request["state"] == "requested" and request["requested"] > now - REQUEST_SECONDS,
            "The request expired or was already decided.", 409)
    require(request["member"] != ctx.uid, "Ask another administrator to decide your own request.")
    require(ctx.oversees(request["member"]))
    state = "approved" if decision else "denied"
    db.execute("UPDATE vault_checkouts SET state=?,approver=?,decided=? WHERE id=?", (state, ctx.uid, now, request["id"]))
    ctx.log("vault checkout " + state, f'{request["entry"]} · request {request["id"]} · member {request["member"]}')
    return {"state": state}


def checkin(ctx):
    enabled(ctx.ws)
    body, db, now = ctx.body, ctx.db, ctx.now
    if "checkout" in body:
        row = db.execute("SELECT * FROM vault_checkouts WHERE id=? AND state='released' AND until>?",
                         (integer(body["checkout"]), now)).fetchone()
        require(row, "That checkout already ended.", 404)
        require(row["member"] == ctx.uid or (ctx.admin and ctx.oversees(row["member"])))
    else:
        row = db.execute("""SELECT * FROM vault_checkouts WHERE entry=? AND member=? AND state='released' AND until>?
                            ORDER BY id DESC LIMIT 1""", (integer(body.get("id")), ctx.uid, now)).fetchone()
        require(row, "You have no open checkout of this credential.", 404)
    db.execute("UPDATE vault_checkouts SET state='returned',ended=? WHERE id=?", (now, row["id"]))
    db.execute("UPDATE vault_entries SET due=1 WHERE id=? AND rotate_checkin=1", (row["entry"],))
    ctx.log("vault check-in", f'{row["entry"]} · checkout {row["id"]}'
            + ("" if row["member"] == ctx.uid else f' · member {row["member"]}'))
    return {}


def rotate(ctx):
    keys = enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    body, db, now = ctx.body, ctx.db, ctx.now
    row = entry(ctx, integer(body.get("id")), admin=True)
    require(not row["pending"], "Confirm the pending rotation first.", 409)
    require(not staging(row, now), "Wait for the directory rotation of this entry to finish.", 409)
    if "secret" in body:
        require("generate" not in body, "Supply a secret or generate one.", 400)
        value, method = secret_value(row["kind"], body["secret"]), "supplied"
    else:
        require(row["kind"] in ("password", "api-token"), "Supply the new value for this kind of credential.", 400)
        value, method = generate(body.get("generate", {})), "generated"
    version = row["version"] + 1
    kid, blob = keys.seal(row["id"], version, value)
    # The earlier value stays sealed for administrators until the change is confirmed.
    # A manual rotation replaces a directory rotation that never answered.
    db.execute("""UPDATE vault_entries SET previous_version=version,previous_key=key_id,previous=secret,
                  version=?,key_id=?,secret=?,pending=1,changed=?,staged=NULL,staged_key=NULL,staged_at=NULL
                  WHERE id=?""", (version, kid, blob, now, row["id"]))
    db.execute("INSERT INTO vault_rotations(entry,version,actor,at,method) VALUES (?,?,?,?,?)",
               (row["id"], version, ctx.uid, now, method))
    ctx.log("vault rotated", f'{row["id"]} · version {version} · {method}')
    return {"version": version, **({"secret": value} if method == "generated" else {})}


def rotate_target(ctx):
    """Generates a password and sets it on the entry's directory account. The network step runs
    after the lock is released, and the vault keeps the old value until the directory accepts."""
    keys = enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    db, now = ctx.db, ctx.now
    row = entry(ctx, integer(ctx.body.get("id")), admin=True)
    account = json.loads(row["account"]) if row["account"] else None
    require(account, "This entry has no directory account.", 409)
    target = keys.targets.get(account["directory"])
    require(target, "The directory of this entry is no longer configured.", 409)
    # Again here, because the bases may have changed since the entry was saved.
    require(target.permits(account["dn"]), "The account is outside the base DNs in FLUX_VAULT_LDAP_BASES.", 409)
    require(not row["pending"], "Confirm the pending rotation first.", 409)
    require(not staging(row, now), "A directory rotation of this entry is in progress.", 409)
    ldap3_module()
    value = generate(ctx.body.get("generate", {}))
    version = row["version"] + 1
    olds = [keys.open(row["id"], row["version"], row["key_id"], row["secret"])]
    if row["staged"] is not None:
        # An earlier attempt that never answered may have set its value instead.
        olds.append(keys.open(row["id"], version, row["staged_key"], row["staged"]))
    # Sealed before the directory changes, so a crash in between cannot lose the new password.
    kid, blob = keys.seal(row["id"], version, value)
    db.execute("UPDATE vault_entries SET staged_key=?,staged=?,staged_at=? WHERE id=?", (kid, blob, now, row["id"]))
    ws, uid, eid, name, dn = ctx.ws, ctx.uid, row["id"], account["directory"], account["dn"]

    def work():
        try:
            outcome, why = target.change(dn, value, olds)
        except Exception:  # Unexpected, so the directory may have changed. Keep the sealed value as a candidate.
            outcome, why = "unknown", "error"
        with ws.lock, ws.db:
            at = int(ws.clock())
            current = ws.db.execute("SELECT version,staged FROM vault_entries WHERE id=?", (eid,)).fetchone()
            ours = bool(current) and current["staged"] == blob and current["version"] == version - 1
            if outcome == "applied" and ours:
                ws.db.execute("""UPDATE vault_entries SET version=?,key_id=staged_key,secret=staged,staged=NULL,
                                 staged_key=NULL,staged_at=NULL,due=0,rotated=?,changed=? WHERE id=?""",
                              (version, at, at, eid))
                ws.db.execute("""INSERT INTO vault_rotations(entry,version,actor,at,method,confirmed,confirmer)
                                 VALUES (?,?,?,?,'directory',?,?)""", (eid, version, uid, at, at, uid))
                ws.log(uid, "vault target rotated", f"{eid} · version {version} · {name}")
            elif outcome == "unknown" and ours:
                # Kept sealed and tried again by the next rotation. The old value stays current.
                ws.db.execute("UPDATE vault_entries SET staged_at=0 WHERE id=?", (eid,))
                ws.log(uid, "vault target rotation unconfirmed", f"{eid} · {name}")
            else:
                if ours:
                    ws.db.execute("UPDATE vault_entries SET staged=NULL,staged_key=NULL,staged_at=NULL WHERE id=?", (eid,))
                ws.log(uid, "vault target rotation failed", f"{eid} · {name} · {why if ours else 'entry changed'}")
        if outcome == "applied" and ours:
            return {"version": version, "rotated": at}
        if outcome == "unknown" and ours:
            raise Error("The directory did not answer. The old password stays current until a later rotation.", 504)
        require(ours, "The entry changed during the rotation. Check the account before trying again.", 409)
        require(why != "unavailable", "The directory is unavailable. The old password stays current.", 503)
        raise Error("The directory refused the new password (" + why + "). The old password stays current.", 409)
    return work


def typed(ctx):
    """Records that the desktop typed a checked-out secret into a remote session. The value never comes here."""
    enabled(ctx.ws)
    row = ctx.db.execute("SELECT id,entry FROM vault_checkouts WHERE id=? AND member=? AND state='released' AND until>?",
                         (integer(ctx.body.get("checkout")), ctx.uid, ctx.now)).fetchone()
    require(row, "Check out the credential again before typing it.", 409)
    entry(ctx, row["entry"])  # Access may have ended since the checkout.
    ctx.log("vault secret typed", f'{row["entry"]} · checkout {row["id"]}')
    return {}


def confirm(ctx):
    enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    db, now = ctx.db, ctx.now
    row = entry(ctx, integer(ctx.body.get("id")), admin=True)
    require(row["pending"], "No rotation is waiting for confirmation.", 409)
    db.execute("""UPDATE vault_entries SET pending=0,due=0,previous=NULL,previous_key=NULL,previous_version=NULL,
                  rotated=?,changed=? WHERE id=?""", (now, now, row["id"]))
    db.execute("UPDATE vault_rotations SET confirmed=?,confirmer=? WHERE entry=? AND version=?",
               (now, ctx.uid, row["id"], row["version"]))
    ctx.log("vault rotation confirmed", f'{row["id"]} · version {row["version"]}')
    return {}


def history(ctx):
    enabled(ctx.ws)
    ctx.require_admin()
    body, db = ctx.body, ctx.db
    eid = integer(body["id"]) if "id" in body else None
    before = integer(body["before"]) if "before" in body else 2147483647
    scope = ctx.ws.department(ctx.me, ctx.members)
    checkouts = [dict(r) for r in db.execute("""SELECT c.id,c.entry,e.name,c.member,c.reason,c.ticket,c.requested,
        c.state,c.approver,c.decided,c.released,c.until,c.ended,c.version FROM vault_checkouts c
        LEFT JOIN vault_entries e ON e.id=c.entry WHERE (? IS NULL OR c.entry=?) AND c.id<?
        AND (? IS NULL OR c.member IN (SELECT value FROM json_each(?))) ORDER BY c.id DESC LIMIT 200""",
        (eid, eid, before, None if scope is None else 1, json.dumps(scope)))]
    rotations = [] if scope is not None else [dict(r) for r in db.execute(
        """SELECT r.id,r.entry,e.name,r.version,r.actor,r.at,r.method,r.confirmed,r.confirmer FROM vault_rotations r
           LEFT JOIN vault_entries e ON e.id=r.entry WHERE (? IS NULL OR r.entry=?) ORDER BY r.id DESC LIMIT 200""",
        (eid, eid))]
    return {"checkouts": checkouts, "rotations": rotations}


def rekey(ctx):
    keys = enabled(ctx.ws)
    require(ctx.owner)
    db, updated = ctx.db, 0
    require(not db.execute("SELECT 1 FROM vault_entries WHERE staged IS NOT NULL AND staged_at>?",
                           (ctx.now - STAGE_SECONDS,)).fetchone(), "Wait for directory rotations to finish.", 409)
    for row in db.execute("""SELECT id,version,key_id,secret,previous_version,previous_key,previous,staged_key,staged
                             FROM vault_entries""").fetchall():
        changes = {}
        if row["key_id"] != keys.current:
            changes["key_id"], changes["secret"] = keys.seal(
                row["id"], row["version"], keys.open(row["id"], row["version"], row["key_id"], row["secret"]))
        if row["previous"] is not None and row["previous_key"] != keys.current:
            changes["previous_key"], changes["previous"] = keys.seal(row["id"], row["previous_version"], keys.open(
                row["id"], row["previous_version"], row["previous_key"], row["previous"]))
        if row["staged"] is not None and row["staged_key"] != keys.current:
            changes["staged_key"], changes["staged"] = keys.seal(row["id"], row["version"] + 1, keys.open(
                row["id"], row["version"] + 1, row["staged_key"], row["staged"]))
        if changes:
            db.execute(f"UPDATE vault_entries SET {'=?,'.join(changes)}=? WHERE id=?", (*changes.values(), row["id"]))
            updated += 1
    ctx.log("vault rekeyed", f"{updated} entries")
    return {"updated": updated}


def expire(ws, now):
    db = ws.db
    for row in db.execute("""SELECT id,entry,member FROM vault_checkouts WHERE state='released' AND until<=?""",
                          (now,)).fetchall():
        db.execute("UPDATE vault_checkouts SET state='expired',ended=until WHERE id=?", (row["id"],))
        db.execute("UPDATE vault_entries SET due=1 WHERE id=? AND rotate_checkin=1", (row["entry"],))
        ws.log(row["member"], "vault checkout expired", f'{row["entry"]} · checkout {row["id"]}')
    db.execute("""UPDATE vault_checkouts SET state='expired',ended=? WHERE (state='requested' AND requested<=?)
                  OR (state='approved' AND decided<=?)""", (now, now - REQUEST_SECONDS, now - APPROVAL_SECONDS))


def tick(ws):
    if getattr(ws, "vault", None):
        with ws.lock, ws.db:
            expire(ws, int(ws.clock()))


def directory(ctx):
    keys = getattr(ctx.ws, "vault", None)
    if keys:
        return {"enabled": True, **({"directories": sorted(keys.targets)} if keys.targets and ctx.workspace_admin else {})}


ACTIONS = {"vault-list": listing, "vault-save": save, "vault-delete": delete, "vault-checkout": checkout,
           "vault-approve": approve, "vault-checkin": checkin, "vault-rotate": rotate, "vault-confirm": confirm,
           "vault-history": history, "vault-rekey": rekey, "vault-rotate-target": rotate_target, "vault-type": typed}
