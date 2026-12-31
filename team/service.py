"""One FluxDesk workspace. Mount application() behind a TLS reverse proxy.
One process owns transient invitations. A restart invalidates every lease.
"""
import argparse
import base64
import hashlib
import hmac
import io
import ipaddress
import json
import os
import re
import secrets
import socket
import sqlite3
import ssl
import threading
import time
from http import HTTPStatus
from pathlib import Path
import socketserver
from wsgiref.simple_server import make_server, WSGIRequestHandler, WSGIServer

if __package__:
    from .identity import Error, Identity, require, subject
    from . import operations, browser, audit, witness
    from . import (vault, archive, calsync, mailer, intake, fleet, jobs, rollout, assistant,
                   directory as ldap_directory, saml, itsm, branding, vulns)
    from . import unattended
    from .access import Access
    from .extensions import Background, Context, Registry
else:
    from identity import Error, Identity, require, subject
    import operations, browser, audit, witness
    import vault, archive, calsync, mailer, intake, fleet, jobs, rollout, assistant, saml, itsm, branding, vulns
    import directory as ldap_directory
    import unattended
    from access import Access
    from extensions import Background, Context, Registry

CONTROL, AUDIO, MIC = 32, 64, 128
CHAT, CLIPBOARD, FILES, BOARD, RECORD = 1, 2, 4, 8, 16
DEFAULT = dict(allow=CHAT | BOARD, watermark=True, lan=False, duration=60, idle=0,
               start=0, end=24, displays=4)
ROLES = ("admin", "member", "viewer", "guest")
ADMIN = ("owner", "admin")
# Of one share at the same time. Each has an invitation and an approval of its own.
MOST_VIEWERS = 100
LABEL = re.compile(r"[\w .@()+-]{1,48}")
# Of a person, such as D'Angelo. Groups are also named in settings and stay plain.
NAME = re.compile(r"[\w .@()+'’-]{1,48}")
KEY = re.compile(r"[a-zA-Z0-9_-]{43}")
ASSETS = {"/watch": ("watch.html", "text/html"), "/watch.js": ("watch.js", "text/javascript"),
          "/watch.css": ("watch.css", "text/css"), "/": ("console.html", "text/html"), "/console.css": ("console.css", "text/css"),
          "/support": ("console.html", "text/html"),
          "/appearance.css": ("appearance.css", "text/css"), "/appearance.js": ("appearance.js", "text/javascript"),
          "/console.js": ("console.js", "text/javascript"), "/geist.woff2": ("geist.woff2", "font/woff2")}
# Optional features. Each is inactive until its deployment settings enable it.
FEATURES = (vault, archive, calsync, mailer, intake, fleet, jobs, rollout, assistant, ldap_directory,
            saml, itsm, branding, vulns, witness, unattended)
BUILTIN = {"login", "logout", "logins", "terminate", "directory", "issue", "revoke", "rotate", "update",
           "policy", "audit", "usage", "wake", "messages", "message", "request", "take", "close",
           "conversation", "reply", "assign", "schedule", "survey", "enroll", "devices", "forget",
           "heartbeat", "publish", "end", "claim", "approve", "lease", *browser.HOST, *browser.GUEST}
HEADERS = [("Cache-Control", "no-store"), ("X-Content-Type-Options", "nosniff"),
           ("Referrer-Policy", "no-referrer"),
           ("Content-Security-Policy", "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; font-src 'self'; "
                                       "connect-src 'self'; media-src blob:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")]


def number(obj, field, low=1, high=2147483647):
    value = obj.get(field)
    require(type(value) is int and low <= value <= high, "Invalid " + field + ".", 400)
    return value


def label(obj, field, allowed=LABEL):
    value = obj.get(field)
    require(isinstance(value, str) and allowed.fullmatch(value.strip()), "Invalid " + field + ".", 400)
    return value.strip()


# A hundred years. Every comparison of times stays as it is, and lists show none.
FOREVER = 3155760000


def whole(config, name, default, low, high):
    """A setting that is a whole number."""
    text = str(config.get(name, default)).strip()
    require(re.fullmatch(r"[0-9]{1,6}", text) and low <= int(text) <= high, f"{name} must be a number from {low} to {high}.")
    return int(text)


def digest(key):
    return hashlib.sha256(key.encode()).hexdigest()


def totp(seed, step):
    mac = hmac.digest(seed, step.to_bytes(8, "big"), "sha1")
    offset = mac[-1] & 15
    value = int.from_bytes(mac[offset:offset + 4], "big") & 0x7fffffff
    return f"{value % 1000000:06d}"


def policy(obj):
    require(isinstance(obj, dict) and set(obj) == set(DEFAULT), "Incomplete policy.", 400)
    for key in ("watermark", "lan"):
        require(type(obj[key]) is bool, "Invalid policy flag.", 400)
    number(obj, "allow", 0, 511)
    number(obj, "duration", 1, 1440)
    number(obj, "idle", 0, 1440)
    number(obj, "displays", 1, 31)
    number(obj, "end", number(obj, "start", 0, 23) + 1, 24)
    return obj


def check_invite(link, lan):
    """Validate the invitation and report whether it only works locally."""
    require(isinstance(link, str), "Invalid invitation.", 400)
    if not lan and re.fullmatch(r"flux://internet/[a-zA-Z0-9_-]{66}", link):
        return False
    if re.fullmatch(r"flux://auto/[a-zA-Z0-9_-]{74}(?:[a-zA-Z0-9_-]{8}){0,3}", link):
        data = base64.urlsafe_b64decode(link[12:]+"==")
        require(base64.urlsafe_b64encode(data).decode().rstrip("=") == link[12:]
                and (data[48] in (*range(4), *range(128,136), 255)), "Invalid relay.", 400)
        for offset in range(49,len(data),6):
            ip = ipaddress.IPv4Address(data[offset:offset+4])
            require(any(ip in ipaddress.ip_network(net) for net in ("10.0.0.0/8","172.16.0.0/12","192.168.0.0/16"))
                    and int.from_bytes(data[offset+4:offset+6],"big")>=1024, "Invalid LAN route.",400)
        # Such a link without a relay leads to the addresses in it and nowhere else.
        require(not lan or data[48] == 255, "Use a valid LAN invitation.", 400)
        return data[48] == 255
    local = re.fullmatch(r"flux://([0-9.]{7,15}|\[[0-9a-f:]{3,39}\]):([0-9]{1,5})/[a-zA-Z0-9_-]{43}", link)
    require(local and 0 < int(local[2]) <= 65535, "Use a valid LAN invitation.", 400)
    try:
        ip = ipaddress.ip_address(local[1].strip("[]"))
    except ValueError as exc:
        raise Error("Invalid LAN address.") from exc
    require(not ip.is_multicast and not ip.is_unspecified and not ip.is_link_local
            and not ip.is_reserved and (ip.is_loopback or overlay(ip) or (ip.is_private if ip.version == 4 else ip in ipaddress.ip_network("fc00::/7"))), "Private LAN address required.", 400)
    return True


def overlay(ip):
    """100.64.0.0/10, where Tailscale and its like are. Their IPv6 addresses are private ones."""
    return ip.version == 4 and ip in ipaddress.ip_network("100.64.0.0/10")


class Workspace:
    def __init__(self, path, clock=time.time, config=None, *, seal_audit=False):
        config = os.environ if config is None else config
        self.identity = Identity(self, config)
        self.seats = int(config.get("FLUX_SEATS", 1000))
        self.limit = int(config.get("FLUX_CONCURRENCY", 1000))
        self.endpoints = int(config.get("FLUX_DEVICES",1000))
        require(1 <= self.endpoints <= 2000, "Check device quota.")
        self.automatic = config.get("FLUX_AUTO_ASSIGN","0") == "1"
        require(1 <= self.seats <= 1000 and 1 <= self.limit <= 3000, "Check workspace limits.")
        self.networks = [ipaddress.ip_network(x.strip()) for x in config.get("FLUX_NETWORKS","").split(",") if x.strip()]
        self.step_up = config.get("FLUX_CLAIM_MFA", "0") == "1"
        self.device_certs = {}
        self.login_certs = {}
        if "FLUX_DEVICE_CERTS" in config:
            pins = json.loads(config["FLUX_DEVICE_CERTS"])
            require(isinstance(pins,dict) and 0<len(pins)<=1000,"Invalid certificate policy.")
            for uid, values in pins.items():
                require(re.fullmatch(r"[1-9][0-9]{0,9}",uid) and isinstance(values,list) and 0<len(values)<=20
                        and all(isinstance(v,str) and re.fullmatch(r"[0-9a-fA-F]{64}",v) for v in values),
                        "Use member IDs and lists of SHA-256 device certificate fingerprints.")
                self.device_certs[int(uid)] = {v.lower() for v in values}
        self.wake_targets = operations.wake_config(config.get("FLUX_WAKE_TARGETS","{}"))
        self.woken = {}
        self.support_groups = {v.strip() for v in config.get("FLUX_SUPPORT_GROUPS","").split(",") if v.strip()}
        self.case_limit = int(config.get("FLUX_OPEN_CASES","5"))
        require(1<=self.case_limit<=50, "Check the support ticket limit.")
        self.browser_guests = config.get("FLUX_BROWSER_GUESTS","0") == "1" and not self.device_certs
        self.preapproval = self.step_up and config.get("FLUX_PREAPPROVAL","0") == "1"
        self.routes = json.loads(config.get("FLUX_GROUP_ROUTES","[]"))
        self.access = Access(config, LABEL)
        require(isinstance(self.routes,list) and all(isinstance(pair,list) and len(pair)==2 and
                all(isinstance(g,str) and LABEL.fullmatch(g) for g in pair) for pair in self.routes),
                "Invalid group routes.")
        self.lock = threading.Lock()
        self.clock = clock
        self.active = {}
        self.sessions = {}
        self.started = {}      # When each sign-in began.
        self.computers = {}    # Sign-ins of enrolled computers, and which installation each one is.
        hours = lambda name, default, high: whole(config, name, default, 0, high)
        # Zero means that a sign-in ends only when someone ends it.
        self.signin_seconds = hours("FLUX_SIGNIN_HOURS", 12, 8784) * 3600 or FOREVER
        # "off": staying signed in on a device is no longer than any other sign-in.
        self.remember_seconds = (0 if str(config.get("FLUX_REMEMBER_DAYS", "")).strip().lower() == "off"
                                 else hours("FLUX_REMEMBER_DAYS", 30, 3660) * 86400 or FOREVER)
        self.signin_limit = whole(config, "FLUX_SIGNIN_LIMIT", 32, 1, 256)
        self.failures = {}
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        self.db.executescript("""
        CREATE TABLE IF NOT EXISTS settings(id INTEGER PRIMARY KEY, title TEXT, rules TEXT);
        CREATE TABLE IF NOT EXISTS members(id INTEGER PRIMARY KEY, name TEXT UNIQUE COLLATE NOCASE,
            role TEXT, team TEXT, expires INTEGER, hash TEXT UNIQUE, seen INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY, at INTEGER, actor INTEGER,
            action TEXT, detail TEXT);
        CREATE TABLE IF NOT EXISTS requests(id INTEGER PRIMARY KEY, at INTEGER,
            author INTEGER, subject TEXT, assigned INTEGER, closed INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS factors(uid INTEGER PRIMARY KEY, seed BLOB, last_step INTEGER);
        CREATE TABLE IF NOT EXISTS identities(uid INTEGER PRIMARY KEY, issuer TEXT, sub TEXT,
            managed INTEGER, UNIQUE(issuer,sub));
        CREATE TABLE IF NOT EXISTS usage(sid TEXT PRIMARY KEY, host INTEGER, viewer INTEGER,
            approved INTEGER, last_seen INTEGER, flags INTEGER, displays INTEGER);
        CREATE INDEX IF NOT EXISTS usage_by_date ON usage(approved);
        CREATE TABLE IF NOT EXISTS sign_ins(key TEXT PRIMARY KEY, uid INTEGER, started INTEGER, expires INTEGER,
            certificate TEXT, computer TEXT);
        """)
        operations.setup(self.db)
        # A department administrator manages one group and the groups below it.
        if "scope" not in {r[1] for r in self.db.execute("PRAGMA table_info(members)")}:
            self.db.execute("ALTER TABLE members ADD COLUMN scope TEXT")
        self.extensions = Registry(FEATURES, BUILTIN)
        try:
            self.extensions.setup(self.db)
            self.db.commit()
            with self.db:
                self.db.execute("BEGIN IMMEDIATE")
                for role, in self.db.execute("SELECT DISTINCT role FROM members WHERE hash IS NOT NULL"):
                    require(role in (*ROLES, "owner") or role in self.access.profiles,
                            "Restore missing custom role definitions before starting the workspace.")
                self.audit_key, self.audit_days = audit.configure(self.db, config, seal_audit)
            self.extensions.configure(self, config)
            self.recall_logins(int(self.clock()))
        except Exception:
            self.db.close()
            raise

    def set_factor(self, name, enable):
        with self.lock, self.db:
            row = self.db.execute("SELECT id FROM members WHERE name=? AND hash IS NOT NULL", (name,)).fetchone()
            require(row, "Member not found.", 404)
            uid = row["id"]
            self.db.execute("DELETE FROM factors WHERE uid=?", (uid,))
            self.invalidate(uid)
            self.log(uid, "authenticator enabled" if enable else "authenticator removed", "offline administration")
            if enable:
                seed = secrets.token_bytes(20)
                self.db.execute("INSERT INTO factors VALUES (?,?,-1)", (uid, seed))
                return base64.b32encode(seed).decode("ascii")

    def invalidate(self, uid):
        self.identity.clear(uid)
        for key, (user, _) in list(self.sessions.items()):
            if user == uid:
                self.drop_login(key, uid)

    def recall_logins(self, now):
        """Sign-ins outlast a restart. Only a digest of each token is kept."""
        with self.db:
            self.db.execute("DELETE FROM sign_ins WHERE expires<=? OR uid NOT IN (SELECT id FROM members WHERE hash IS NOT NULL)", (now,))
        # The rules may be stricter since the last start: shorter sign-ins, or another list of devices.
        longest = max(self.signin_seconds, self.remember_seconds)
        for row in self.db.execute("SELECT * FROM sign_ins ORDER BY started,rowid").fetchall():
            expires = row["expires"] if row["computer"] else min(row["expires"], row["started"] + longest)
            if expires <= now or (self.device_certs and row["certificate"] not in self.device_certs.get(row["uid"], ())):
                with self.db:
                    self.db.execute("DELETE FROM sign_ins WHERE key=?", (row["key"],))
                continue
            self.sessions[row["key"]] = (row["uid"], expires)
            self.started[row["key"]] = row["started"]
            if row["certificate"]:
                self.login_certs[row["key"]] = row["certificate"]
            if row["computer"]:
                self.computers[row["key"]] = row["computer"]

    def add_login(self, uid, now, expires, fingerprint=None, computer=None):
        token = secrets.token_urlsafe(32)
        key = digest(token)
        self.sessions[key] = (uid, expires)
        self.started[key] = now
        if fingerprint and self.device_certs:
            self.login_certs[key] = fingerprint
        if computer:
            self.computers[key] = computer
        self.db.execute("INSERT INTO sign_ins VALUES (?,?,?,?,?,?)",
                        (key, uid, now, expires, self.login_certs.get(key), computer))
        return token

    def drop_login(self, key, actor):
        self.sessions.pop(key, None)
        self.login_certs.pop(key, None)
        self.started.pop(key, None)
        self.computers.pop(key, None)
        self.db.execute("DELETE FROM sign_ins WHERE key=?", (key,))
        for sid, s in list(self.active.items()):
            if key in (s["publisher"],s.get("claimant")):
                self.remove(sid, actor, "withdrawn")

    def withdraw(self, uid, actor):
        self.invalidate(uid)
        self.db.execute("DELETE FROM devices WHERE owner=?", (uid,))
        for k,s in list(self.active.items()):
            if uid in (s["host"],s["viewer"]):
                self.remove(k, actor, "withdrawn")

    def check_capacity(self):
        require(len(self.members(int(self.clock()))) < self.seats, "Workspace seat limit reached.", 409)

    def check_factor(self, uid, body, now, required=False):
        factor = self.db.execute("SELECT * FROM factors WHERE uid=?", (uid,)).fetchone()
        require(factor or not required, "Enroll a workspace authenticator before joining.")
        if factor:
            failures = [t for t in self.failures.get(uid, ()) if t > now - 60]
            require(len(failures) < 5, "Try again in a minute.", 429)
            code = body.get("code")
            step = now // 30
            matched = None
            if isinstance(code, str) and re.fullmatch(r"[0-9]{6}", code):
                for check in (step, step - 1, step + 1):
                    if check > factor["last_step"] and hmac.compare_digest(totp(factor["seed"], check), code):
                        matched = check
                        break
            if matched is None:
                self.failures[uid] = failures + [now]
                raise Error("A fresh authenticator code is required.", 401)
            self.db.execute("UPDATE factors SET last_step=? WHERE uid=?", (matched, uid))
            self.failures.pop(uid, None)
        return bool(factor)

    def client_fingerprint(self, env):
        if not self.device_certs:
            return None
        # Only the TLS terminator can populate these WSGI variables. Never
        # accept the similarly named HTTP_* values supplied by clients.
        cert = env.get("SSL_CLIENT_CERT")
        require(env.get("wsgi.url_scheme")=="https" and env.get("SSL_CLIENT_VERIFY")=="SUCCESS"
                and isinstance(cert,str) and 0<len(cert)<=32768, "A verified client certificate is required.",403)
        try:
            der = ssl.PEM_cert_to_DER_cert(cert)
        except (ValueError,UnicodeError) as exc:
            raise Error("Invalid client certificate.",403) from exc
        return hashlib.sha256(der).hexdigest()

    def login(self, token, body, now, fingerprint):
        ticket = self.identity.tickets.get(digest(token))
        if ticket:
            uid, expiry = ticket
            require(expiry > now and uid in self.members(now), "SSO key expired.", 401)
        else:
            row = self.db.execute("""SELECT id FROM members WHERE hash=? AND (expires=0 OR expires>?)""",
                                  (digest(token), now)).fetchone()
            require(row, "Invalid or expired workspace key.", 401)
            uid = row["id"]
        if self.device_certs:
            require(fingerprint in self.device_certs.get(uid,()),"Device not authorized for this member.",403)
        factor = self.check_factor(uid, body, now)
        self.identity.tickets.pop(digest(token), None)
        for key,(user,expires) in list(self.sessions.items()):
            if expires<=now:
                self.drop_login(key,user)
        # An enrolled computer is no sign-in of a person, so it takes nobody's place.
        previous = [k for k, v in self.sessions.items() if v[0] == uid and k not in self.computers]
        if len(previous) >= self.signin_limit:
            self.drop_login(previous[0],uid)
        remember = body.get("remember", False)
        require(type(remember) is bool, "Invalid sign-in.", 400)
        seconds = max(self.remember_seconds, self.signin_seconds) if remember else self.signin_seconds
        session = self.add_login(uid, now, now + seconds, fingerprint)
        self.log(uid, "signed in", ("SSO" if ticket else "key") + (" + authenticator" if factor else "")
                 + (" · remembered" if remember else ""))
        return {"session": session, "seconds": 0 if seconds >= FOREVER else seconds}

    def issue(self, name, role, group, expires, scope=None):
        token = secrets.token_urlsafe(32)
        try:
            uid = self.db.execute("INSERT INTO members(name,role,team,expires,hash,scope) VALUES (?,?,?,?,?,?)",
                                  (name, role, group, expires, digest(token), scope)).lastrowid
        except sqlite3.IntegrityError as exc:
            raise Error("Name already exists.", 409) from exc
        return uid, token

    def free_name(self, name, me, now):
        """A member whose key was revoked or has expired is on no list any more. Whoever manages that
        member may give the name to a new one, who gets nothing of the old: no messages, computers or grants."""
        row = self.db.execute("""SELECT id,name,role,team,scope FROM members WHERE name=? AND role!='owner'
            AND (hash IS NULL OR (expires>0 AND expires<=?)) AND id NOT IN (SELECT uid FROM identities WHERE managed=1)""", (name, now)).fetchone()
        if not row:
            return
        require(self.manages(me, dict(row)), "This name belonged to a former member. Ask the owner.", 409)
        self.invalidate(row["id"])
        self.db.execute("DELETE FROM devices WHERE owner=?", (row["id"],))
        # No name can have brackets, so this one is never taken.
        self.db.execute("UPDATE members SET hash=NULL,name=? WHERE id=?", (f'{row["name"]} [{row["id"]}]', row["id"]))
        self.emit("member", action="revoke", id=row["id"], actor=me["id"])

    def initialize(self, name, owner):
        with self.lock, self.db:
            require(not self.db.execute("SELECT 1 FROM settings").fetchone(), "Already initialized.", 409)
            self.db.execute("INSERT INTO settings VALUES (1,?,?)",
                            (label({"name": name}, "name"), json.dumps(DEFAULT)))
            uid, token = self.issue(label({"owner": owner}, "owner", NAME), "owner", "General", 0)
            self.log(uid, "created", name)
            return token

    def log(self, uid, action, detail):
        audit.append(self.db, self.audit_key, self.audit_days, int(self.clock()), uid, action, detail)

    def members(self, now, *, active_only=False, actor=None):
        sql = """SELECT id,name,role,team,expires,seen,scope FROM members
                 WHERE hash IS NOT NULL AND (expires=0 OR expires>?)"""
        args = [now]
        if active_only:
            # Polling and lease renewal need only the caller and the identities
            # used by prune(). Read live rows so revocation takes effect immediately.
            ids = {uid for s in self.active.values() for uid in (s["host"], s["viewer"]) if uid}
            if actor is not None:
                ids.add(actor)
            if not ids:
                return {}
            if len(ids) < 900:
                sql += " AND id IN (" + ",".join("?" for _ in ids) + ")"
                args.extend(ids)
        rows = {r["id"]: dict(r) for r in self.db.execute(sql, args)}
        for row in rows.values():
            self.access.apply(row, CHAT | BOARD | AUDIO)
            if row["role"] != "admin" or not row["scope"]:
                row.pop("scope")
        return rows

    def in_department(self, admin, member):
        return admin["scope"] in self.access.groups(member)

    def manages(self, a, b):
        """Whether a may change b's membership, keys and sign-ins."""
        if a["id"] == b["id"] or b["role"] == "owner":
            return False
        if a["role"] == "owner":
            return True
        if a["role"] != "admin" or b["role"] == "admin":
            return False
        return not a.get("scope") or self.in_department(a, b)

    def oversees(self, a, b):
        """Whether a may see b's sessions, devices, requests and events as an administrator."""
        if a["id"] == b["id"] or a["role"] == "owner" or (a["role"] == "admin" and not a.get("scope")):
            return True
        # As in manages(): group membership must not hand a department the records
        # of an administrator or the owner, who act beyond that department.
        return a["role"] == "admin" and b["role"] not in ADMIN and self.in_department(a, b)

    def department(self, me, members):
        """Member IDs that a department administrator oversees, or None for the whole workspace."""
        if me["role"] not in ADMIN or not me.get("scope"):
            return None
        return [m["id"] for m in members.values() if self.oversees(me, m)]

    def sees_share(self, me, share, members):
        return any(peer in members and self.oversees(me, members[peer]) for peer in (share["host"], share["viewer"]))

    def scope_for(self, body, role, me, current=None):
        """Department of a new or changed administrator. Only the owner assigns one.
        Without a scope field an administrator keeps the current department."""
        if "scope" not in body:
            return current if role == "admin" else None
        scope = body["scope"]
        if scope in (None, ""):
            return None
        require(role == "admin" and me["role"] == "owner", "Only the owner can limit an administrator to a department.")
        return label(body, "scope")

    def check_scope(self, me, team):
        require(not me.get("scope") or me["scope"] in self.access.groups({"team": team}),
                "Choose a group in your department.")

    def support_allowed(self, member):
        return (not self.support_groups or member["role"] in ADMIN or
                bool(self.access.groups(member) & self.support_groups))

    def role_allowed(self, role, actor):
        return (isinstance(role,str) and (role in ROLES or role in self.access.profiles)
                and (role!="admin" or actor["role"]=="owner"))

    def visible(self, a, b):
        return ((a["role"] in ADMIN and self.oversees(a, b)) or b["role"] in ADMIN
                or self.access.connected(a,b,self.routes))

    def remove(self, sid, actor, reason):
        s = self.active.pop(sid)
        self.log(actor, reason, f'{sid} · {s["host"]} → {s["viewer"]}')
        self.emit("share", action="ended", id=sid, host=s["host"], viewer=s["viewer"], reason=reason,
                  approved=s["state"] == "approved")

    def prune(self, now, members, rules):
        for sid, s in list(self.active.items()):
            if (s["until"] <= now or s.get("heartbeat", now+1) <= now
                    or s["host"] not in members or (not s.get("web") and s["viewer"] not in members)
                    or (s.get("web") and (s.get("watching",now+1)<=now or
                                         self.sessions.get(s["publisher"],(0,0))[1]<=now))
                    or not rules["start"] <= time.gmtime(now).tm_hour < rules["end"]):
                self.remove(sid, s["host"], "expired")

    def emit(self, kind, **data):
        """Tell optional features about a change inside the current transaction."""
        self.extensions.emit(self, kind, data)

    def call(self, token, action, body, *, fingerprint=None, remote=None):
        result = self.dispatch(token, action, body, fingerprint, remote)
        # A feature that contacts another service does so after this request
        # committed and released the workspace lock.
        return result() if callable(result) else result

    def dispatch(self, token, action, body, fingerprint, remote):
        require(isinstance(body, dict), "Expected an object.", 400)
        require(isinstance(token, str) and KEY.fullmatch(token), "Sign in again.", 401)
        with self.lock, self.db:
            now = int(self.clock())
            if action == "login":
                return self.login(token, body, now, fingerprint)
            key = digest(token)
            if self.device_certs:
                require(fingerprint and self.login_certs.get(key)==fingerprint,
                        "Use the device that started this workspace session.",403)
            if action in browser.GUEST:
                rules = json.loads(self.db.execute("SELECT rules FROM settings WHERE id=1").fetchone()[0])
                members = self.members(now, active_only=True)
                self.prune(now, members, rules)
                return browser.guest(self,token,action,body,members,rules,now)
            session = self.sessions.get(key)
            require(session and session[1] > now, "Workspace session expired. Sign in again.", 401)
            uid = session[0]
            if key in self.computers:
                # It answers requests for unattended support, and can do nothing else in its owner's name.
                require(unattended.may(action, body), "This key belongs to a computer.")
            if action == "logout":
                self.drop_login(key,uid)
                self.log(uid, "signed out", "desktop")
                return {}
            members = self.members(now, active_only=action in (
                *browser.HOST,"lease","approve","heartbeat","unattended-poll"), actor=uid)
            require(uid in members, "Membership expired.", 401)
            me = members[uid]
            admin = me["role"] in ADMIN
            title, encoded = self.db.execute("SELECT title,rules FROM settings WHERE id=1").fetchone()
            rules = json.loads(encoded)
            self.prune(now, members, rules)
            if action in browser.HOST:
                require(admin)
                # Browser guests get only what both the policy and the host's role allow.
                return browser.host(self,uid,key,action,body,rules,now,rules["allow"] & me["allow"])
            if action == "logins":
                records = [dict(id=digest(k)[:24],member=user,current=k==key,expires=0 if expiry-now>FOREVER//2 else expiry,
                                started=self.started.get(k,0),computer=k in self.computers) for k,(user,expiry) in reversed(self.sessions.items())
                           if expiry>now and user in members and (user==uid or (admin and self.oversees(me,members[user])))]
                return {"logins":records[:1000]}
            if action == "terminate":
                target = next((k for k in self.sessions if digest(k)[:24]==body.get("id")),None)
                require(target and target!=key,"Select a different active sign-in.",409)
                other=self.sessions[target][0]
                require(other==uid or (other in members and self.manages(me,members[other])))
                self.drop_login(target,uid)
                self.log(uid,"terminated sign-in",str(other))
                return {}
            handler = self.extensions.actions.get(action)
            if handler:
                return handler(Context(self, uid, key, me, admin, members, rules, now, body, remote))
            if action == "directory":
                self.db.execute("UPDATE members SET seen=? WHERE id=?", (now, uid))
                me["seen"] = now
                visible = [m for m in members.values() if self.visible(me, m)]
                if admin:
                    protected = {row[0] for row in self.db.execute("SELECT uid FROM factors")}
                    # SCIM provisions accounts for the OIDC issuer. LDAP and SAML create their own.
                    provisioned = {row[0]: row[1] for row in self.db.execute(
                        "SELECT uid,issuer FROM identities WHERE managed=1")}
                    for member in visible:
                        member["mfa"] = member["id"] in protected
                        member["scim"] = provisioned.get(member["id"]) == self.identity.issuer
                        member["directory"] = member["id"] in provisioned and not member["scim"]
                inbox = [dict(id=k, host=s["host"], until=s["until"], flags=s["flags"], lan=s["lan"],preapproved=s["preapproved"])
                         for k, s in self.active.items() if s["viewer"] == uid and s["state"] == "waiting"
                         and not s.get("unattended")]
                scope = self.department(me, members)
                requests = operations.cases(self.db, admin, uid, False, now, scope)
                sessions = [dict(id=k, host=s["host"], viewer=s["viewer"], state=s["state"],
                                 until=s["until"]) for k, s in self.active.items()
                            if uid in (s["host"], s["viewer"]) or (admin and self.sees_share(me, s, members))]
                ctx = Context(self, uid, key, me, admin, members, rules, now, body, remote)
                return dict(title=title, me=uid, members=visible, inbox=inbox, policy=rules, now=now,
                            sessions=sessions, requests=requests, stepUp=self.step_up,
                            browserGuests=admin and browser.enabled(self,rules),
                            wakeTargets=sorted(self.wake_targets) if ctx.workspace_admin else [],
                            supportEnabled=self.support_allowed(me), customRoles=self.access.profiles if admin else {},
                            caseLimit=self.case_limit,
                            closed=operations.cases(self.db,admin,uid,True,now,scope),
                            seats=self.seats, concurrency=self.limit, preapproval=self.preapproval,
                            department=me.get("scope"), features=self.extensions.directory(ctx))
            if action == "issue":
                role = body.get("role")
                require(admin and self.role_allowed(role,me))
                days = number(body, "days", 1 if role == "guest" else 0, 30 if role == "guest" else 365)
                team = label(body, "team")
                self.check_scope(me, team)
                scope = self.scope_for(body, role, me)
                self.check_capacity()
                name = label(body, "name", NAME)
                self.free_name(name, me, now)
                who, token = self.issue(name, role, team, now + days * 86400 if days else 0, scope)
                self.log(uid, "issued", f'{who} · {role} · {name} · {team} · {days} days'
                                        + (f" · department {scope}" if scope else ""))
                self.emit("member", action="issued", id=who, actor=uid)
                return dict(id=who, key=token)
            if action in ("revoke", "rotate", "update"):
                who = number(body, "id")
                require(who in members and self.manages(me, members[who]))
                result = {}
                detail = str(who)
                managed = self.db.execute("SELECT uid FROM identities WHERE uid=? AND managed=1",(who,)).fetchone()
                require(not managed or (action=="update" and body.get("role") in ("member","viewer")),
                        "Manage directory users in SCIM, LDAP or SAML. Only viewer and member roles are available.")
                if action == "update":
                    role = body.get("role")
                    require(self.role_allowed(role,me))
                    days = number(body, "days", 1 if role == "guest" else 0, 30 if role == "guest" else 365)
                    team = label(body, "team")
                    self.check_scope(me, team)
                    scope = self.scope_for(body, role, me, members[who].get("scope"))
                    self.db.execute("UPDATE members SET role=?,team=?,expires=?,scope=? WHERE id=?",
                                    (role, team, now + days * 86400 if days else 0, scope, who))
                    detail += f" · {role} · {team} · {days} days" + (f" · department {scope}" if scope else "")
                else:
                    self.invalidate(who)
                    if action=="revoke":
                        self.db.execute("DELETE FROM devices WHERE owner=?", (who,))
                    new_hash = None
                    if action == "rotate":
                        result["key"] = secrets.token_urlsafe(32)
                        new_hash = digest(result["key"])
                    self.db.execute("UPDATE members SET hash=?,seen=0 WHERE id=?", (new_hash, who))
                for k, s in list(self.active.items()):
                    if who in (s["host"], s["viewer"]):
                        self.remove(k, uid, "withdrawn")
                self.log(uid, action, detail)
                self.emit("member", action=action, id=who, actor=uid)
                return result
            if action == "policy":
                require(me["role"] == "owner")
                change = policy(body)
                self.db.execute("UPDATE settings SET rules=? WHERE id=1", (json.dumps(change),))
                for k in list(self.active):
                    self.remove(k, uid, "policy change")
                self.log(uid, action, json.dumps(change, sort_keys=True))
                return {}
            if action == "audit":
                require(admin)
                if self.audit_key:
                    audit.verify(self.db, self.audit_key)
                before = number(body, "before") if "before" in body else 2147483647
                scope = self.department(me, members)
                return {"events": [dict(r) for r in self.db.execute(
                    """SELECT e.id,e.at,COALESCE(m.name,'System') AS actor,e.action,e.detail FROM events e
                       LEFT JOIN members m ON m.id=e.actor WHERE e.id<?
                       AND (? IS NULL OR e.actor IN (SELECT value FROM json_each(?)))
                       ORDER BY e.id DESC LIMIT 500""",
                    (before, None if scope is None else 1, json.dumps(scope)))]}
            if action == "usage":
                require(admin)
                since = now - number(body, "days", 1, 365) * 86400
                scope = self.department(me, members)
                return {"rows": [dict(r) for r in self.db.execute(
                    """SELECT m.name AS name, COUNT(*) AS approvals, COUNT(DISTINCT viewer) AS viewers,
                       SUM(MAX(0, last_seen-approved)) AS seconds, SUM((flags & 32) != 0) AS control,
                       MAX(displays) AS screens FROM usage u JOIN members m ON u.host=m.id
                       WHERE approved >= ? AND (? IS NULL OR u.host IN (SELECT value FROM json_each(?)))
                       GROUP BY u.host ORDER BY seconds DESC LIMIT 1000""",
                    (since, None if scope is None else 1, json.dumps(scope)))]}
            if action == "wake":
                require(admin and not me.get("scope") and rules["start"] <= time.gmtime(now).tm_hour < rules["end"])
                return operations.wake(self,uid,body,now)
            if action in ("messages","message"):
                require(rules["allow"] & CHAT, "Messaging is disabled by team policy.")
                return operations.messages(self,uid,action,body,members,now)
            if action in ("request","take","close","conversation","reply","assign","schedule","survey"):
                return operations.ticket(self,action,body,now,uid,members,admin)
            if action in ("enroll","devices","forget","heartbeat"):
                return operations.devices(self,action,body,now,uid,members,admin)
            if action == "publish":
                require(policy(body.get("policy")) == rules, "Team policy changed. Refresh and try again.", 409)
                who = number(body, "viewer")
                # A share with oneself makes sense only between two computers of the same person.
                require(me["role"] in (*ADMIN, "member") and (who != uid or "unattended" in body) and who in members)
                require(self.visible(me, members[who]), "Different access groups.")
                require(rules["start"] <= time.gmtime(now).tm_hour < rules["end"], "Outside team access hours.")
                # Each computer of a person answers requests on its own. What people
                # share themselves counts together, on however many computers they are.
                own = "unattended" in body
                peers = [s for s in self.active.values() if s["host"] == uid
                         and (s["publisher"] == key if own else "unattended" not in s or s["publisher"] == key)]
                require(len(self.active) < self.limit, "Workspace concurrency limit reached.", 409)
                require(len(peers)<MOST_VIEWERS and not any(s.get("web") or s["viewer"] == who or s["state"] != "approved" for s in peers),
                        "Finish the pending invitation or choose another viewer.", 409)
                link = body.get("link")
                local_only = check_invite(link, rules["lan"])
                allowed = rules["allow"] & me["allow"] & members[who]["allow"]
                flags = number(body, "flags", 0, 511)
                require(not flags & ~allowed, "Permissions exceed team policy.")
                if peers:
                    additional = CHAT | BOARD | CONTROL
                    if any(peer["flags"] & FILES for peer in peers):
                        additional |= FILES
                    require(not flags & ~additional,
                            "This permission is unavailable for additional participants.")
                displays = number(body, "displays", 1, rules["displays"])
                ttl = number(body, "ttl", 1, 600)
                preapproved = body.get("preapproved",False)
                require(type(preapproved) is bool and not any(s["preapproved"] for s in peers))
                if preapproved:
                    require(self.preapproval and not peers and not flags and ttl<=600
                            and members[who]["role"] in (*ADMIN,"member")
                            and self.db.execute("SELECT uid FROM factors WHERE uid=?",(who,)).fetchone(),
                            "Advance approval needs a member with an authenticator and a view-only invitation.")
                sid = secrets.token_hex(12)
                # An answer to an unattended request checks the request before anything changes.
                extra = unattended.publish(self, sid, body, uid, who, flags, peers, ttl, now) if "unattended" in body else {}
                self.active[sid] = dict(host=uid, viewer=who, state="waiting", link=link, flags=flags,
                                        lan=local_only, until=now + ttl,
                                        screens=displays, preapproved=preapproved,publisher=key, **extra)
                self.log(uid, "preapproved" if preapproved else action, f"{sid} · viewer {who} · flags {flags}")
                return dict(id=sid, policy=rules, viewer=members[who]["name"],preapproved=preapproved)
            sid = body.get("id")
            require(isinstance(sid, str) and sid in self.active, "Session expired or withdrawn.", 410)
            s = self.active[sid]
            if action == "end":
                require(uid in (s["host"], s["viewer"]) or (admin and self.sees_share(me, s, members)))
                self.remove(sid, uid, "ended")
                return {}
            require(not s.get("web"), "Use the browser session controls.")
            if action == "claim":
                require(uid == s["viewer"] and s["state"] == "waiting" and s.get("requester", key) == key)
                # Optional VPN source network and compliant enrolled device.
                admitted, reason = fleet.admit(self, uid, remote, body.get("installation"), now)
                require(admitted, reason)
                if self.step_up or s.get("mfa"):
                    self.check_factor(uid, body, now, True)
                s.update(state="claimed",claimant=key,until=min(s["until"] + (0 if s["preapproved"] else 60), now + 110))
                self.log(uid, action, sid)
                return {"link": s.pop("link")}
            require(uid == s["host"])
            if action == "approve":
                require(s["state"] == "claimed" and key==s["publisher"])
                self.db.execute("INSERT INTO usage VALUES (?,?,?,?,?,?,?)",
                                (sid, uid, s["viewer"], now, now, s["flags"], s["screens"]))
                s.update(state="approved", until=now + min(15 if s["preapproved"] else 1440,rules["duration"]) * 60)
                self.log(uid, action, sid)
                self.emit("share", action="approve", id=sid, host=uid, viewer=s["viewer"])
            if action in ("lease", "approve"):
                require(s["state"] == "approved" and key==s["publisher"])
                viewer_login = self.sessions.get(s.get("claimant"))
                require(viewer_login and viewer_login[1]>now, "Viewer sign-in expired.",410)
                s["heartbeat"] = now + 16
                self.db.execute("UPDATE usage SET last_seen=? WHERE sid=?", (now, sid))
                midnight = now - now % 86400
                expires = min(s["until"], midnight + rules["end"] * 3600, now + 15, session[1],viewer_login[1])
                for peer in (me, members[s["viewer"]]):
                    expires = min(expires, peer["expires"] or expires)
                if s.get("unattended"):
                    # The computer checks this person against its own list before it shares anything.
                    return dict(seconds=expires-now, claimer=unattended.claimer(s, members))
                return dict(seconds=expires-now)
            raise Error("Unknown method.", 404)

    @staticmethod
    def page_headers(headers):
        """Security defaults, replaced only where a feature route sets the same header."""
        names = {name.lower() for name, _ in headers}
        return [h for h in HEADERS if h[0].lower() not in names] + list(headers)

    def application(self, env, start_response):
        path = env.get("PATH_INFO","")
        scim = path.startswith("/scim/v2/")
        mime = "application/scim+json" if scim else "application/json"
        headers = []
        try:
            if self.networks:
                try:
                    addr = ipaddress.ip_address(env.get("REMOTE_ADDR",""))
                except ValueError as exc:
                    raise Error("Unknown client network.",403) from exc
                require(any(addr in net for net in self.networks), "Network is outside the allowlist.")
            if path.startswith("/sso/"):
                status, headers, output = self.identity.browser(env)
                # The provider chooser replaces the policy to allow its form, as feature routes may.
                start_response(f"{status} {HTTPStatus(status).phrase}", self.page_headers(headers) + [
                    ("Content-Type","text/html; charset=utf-8"), ("Content-Length",str(len(output)))])
                return [output]
            route = self.extensions.routes.get((env["REQUEST_METHOD"], path))
            if route:
                status, headers, output = route(self, env)
                chunks, length = ([output], len(output)) if isinstance(output, bytes) else output
                start_response(f"{status} {HTTPStatus(status).phrase}", self.page_headers(headers) + [
                    ("Content-Length", str(length))])
                return chunks
            if env["REQUEST_METHOD"] == "GET" and path == "/favicon.ico":
                # Browsers ask every origin for an icon. An error here shows in the console of every page.
                start_response("204 No Content", list(HEADERS))
                return []
            assets = {**ASSETS, **self.extensions.assets}
            if env["REQUEST_METHOD"] == "GET" and env["PATH_INFO"] in assets:
                name, mime = assets[env["PATH_INFO"]]
                try:
                    content = Path(__file__).with_name(name).read_bytes()
                except OSError as exc:
                    raise Error("Console assets missing.", 404) from exc
                start_response("200 OK", HEADERS + [("Content-Type", mime + "; charset=utf-8"),
                                                     ("Content-Length", str(len(content)))])
                return [content]
            if scim:
                status, result = self.identity.scim_request(env)
                if status == 201:
                    headers.append(("Location", result["meta"]["location"]))
            else:
                require(env["REQUEST_METHOD"] == "POST" and path.startswith("/v1/"), "POST required.", 405)
                require(env.get("CONTENT_TYPE", "").split(";")[0] == "application/json", "JSON required.", 415)
                length = env.get("CONTENT_LENGTH", "")
                maximum = browser.LIMITS.get(path[4:]) or self.extensions.limits.get(path[4:], 4096)
                require(length.isdigit() and len(length) < 9 and int(length) <= maximum, "Request too large.", 413)
                auth = env.get("HTTP_AUTHORIZATION", "")
                require(auth.startswith("Bearer "), "Workspace key required.", 401)
                data = json.loads(env["wsgi.input"].read(int(length)))
                result = self.call(auth[7:], path[4:], data, fingerprint=self.client_fingerprint(env),
                                   remote=env.get("REMOTE_ADDR"))
                status = 200
        except Error as exc:
            result, status = {"error": str(exc)}, exc.status
        except audit.IntegrityError:
            result, status = {"error": "Audit integrity check failed."}, 503
        except (ValueError, UnicodeError, RecursionError):
            result, status = {"error": "Invalid JSON."}, 400
        except sqlite3.Error:
            result, status = {"error": "Workspace storage unavailable."}, 503
        if scim and status >= 400:
            result = dict(schemas=[Identity.BASE+"Error"], status=str(status), detail=result["error"])
        output = json.dumps(result).encode() if status!=204 else b""
        start_response(f"{status} {HTTPStatus(status).phrase}", HEADERS + headers + [
            ("Content-Type", mime), ("Content-Length", str(len(output)))])
        return [output]


class Exchange(io.RawIOBase):
    """Socket reads and writes of one request and its reply."""

    def __init__(self, sock, timeout, deadline):
        self.sock, self.wait, self.end = sock, timeout, time.monotonic() + deadline

    def readable(self):
        return True

    def writable(self):
        return True

    def readinto(self, buffer):
        # A socket timeout limits each wait only, so a client sending a byte at a time could hold
        # its thread for days. The deadline limits the whole request, headers and body.
        return self.within(min(self.wait, self.end - time.monotonic()), self.sock.recv_into, buffer)

    def write(self, data):
        # sendall would have to pass a whole block of a download within the timeout. Sending what
        # the client accepts limits only a stall, so a slow client still gets a long reply.
        view = memoryview(data)
        while view:
            view = view[self.within(self.wait, self.sock.send, view):]
        return len(data)

    def within(self, seconds, operation, data):
        try:
            if seconds <= 0:
                raise TimeoutError
            self.sock.settimeout(seconds)
            return operation(data)
        except (TimeoutError, socket.timeout) as exc:  # Distinct before Python 3.10.
            # wsgiref drops an aborted connection quietly instead of logging it and answering 500.
            raise ConnectionAbortedError("The client was too slow.") from exc


class QuietHandler(WSGIRequestHandler):
    # Seconds the client may stall a read or write, and seconds for its whole request to arrive.
    timeout, deadline = 60, 60

    def setup(self):
        super().setup()
        self.rfile.close()
        self.wfile = Exchange(self.connection, self.timeout, self.deadline)
        self.rfile = io.BufferedReader(self.wfile)

    def handle(self):
        try:
            super().handle()
        except ConnectionError:
            pass  # The client left or was too slow before its request arrived. Nothing is answered.

    def log_message(self, *args):
        pass


class LocalServer(socketserver.ThreadingMixIn, WSGIServer):
    # Browsers open connections ahead of their requests and may leave one idle.
    # A thread per connection keeps it from holding up every other request.
    daemon_threads = True
    # Past this many connections the server stops accepting, so further ones wait in the listen
    # queue instead of each taking a thread.
    connections = 64

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.slots = threading.BoundedSemaphore(self.connections)

    def process_request(self, request, client_address):
        self.slots.acquire()
        try:
            super().process_request(request, client_address)
        except Exception:
            self.slots.release()  # No thread started to give it back.
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()

    def server_bind(self):
        # HTTPServer looks up a host name for the address first, which can
        # stall startup for seconds where reverse DNS is slow.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]
        self.setup_environ()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--db", required=True)
    setup = parser.add_mutually_exclusive_group()
    setup.add_argument("--init", metavar="WORKSPACE")
    setup.add_argument("--enable-totp", metavar="MEMBER")
    setup.add_argument("--disable-totp", metavar="MEMBER")
    setup.add_argument("--bind-sso", nargs=2, metavar=("MEMBER","SUBJECT"))
    setup.add_argument("--unbind-sso", metavar="MEMBER")
    parser.add_argument("--owner", default="Owner")
    parser.add_argument("--port", type=int, default=8745)
    setup.add_argument("--reset-owner", action="store_true")
    setup.add_argument("--seal-audit", action="store_true", help="Trust and seal an existing audit history offline.")
    args = parser.parse_args()
    ws = Workspace(args.db, seal_audit=args.seal_audit)
    if args.init:
        print(ws.initialize(args.init, args.owner))
    elif args.seal_audit:
        print(audit.verify(ws.db, ws.audit_key)[0])
    elif args.enable_totp or args.disable_totp:
        print(ws.set_factor(args.enable_totp or args.disable_totp, bool(args.enable_totp)) or "Removed.")
    elif args.bind_sso or args.unbind_sso:
        name = args.bind_sso[0] if args.bind_sso else args.unbind_sso
        with ws.db:
            member = ws.db.execute("SELECT id FROM members WHERE name=? AND hash IS NOT NULL",(name,)).fetchone()
            require(member and ws.identity.issuer, "Configure an issuer and choose an active local member.")
            uid = member["id"]
            require(not ws.db.execute("SELECT 1 FROM identities WHERE uid=? AND managed=1",(uid,)).fetchone(),
                    "This account is managed by SCIM.")
            if args.bind_sso:
                ws.db.execute("INSERT INTO identities VALUES (?,?,?,0)",(uid,ws.identity.issuer,subject(args.bind_sso[1])))
            else:
                ws.db.execute("DELETE FROM identities WHERE uid=?",(uid,))
                ws.invalidate(uid)
            ws.log(uid, "SSO linked" if args.bind_sso else "SSO removed", "offline administration")
    elif args.reset_owner:
        with ws.db:
            token = secrets.token_urlsafe(32)
            row = ws.db.execute("SELECT id FROM members WHERE role='owner'").fetchone()
            require(row, "Initialize a workspace first.")
            ws.db.execute("UPDATE members SET hash=? WHERE id=?", (digest(token), row["id"]))
            ws.invalidate(row["id"])
            ws.log(row["id"], "rotated owner key", "offline")
        print(token)
    else:
        require(ws.db.execute("SELECT 1 FROM settings").fetchone(), "Initialize a workspace first.")
        # Optional features deliver mail, calendar and service desk updates in the background.
        worker = Background(ws)
        worker.start()
        with make_server("127.0.0.1", args.port, ws.application, LocalServer, QuietHandler) as server:
            print(f"FluxDesk Teams at 127.0.0.1:{server.server_port}", flush=True)
            try:
                server.serve_forever()
            finally:
                worker.stop()


if __name__ == "__main__":
    main()
