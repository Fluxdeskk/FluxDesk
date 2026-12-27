"""Host several FluxDesk workspaces in one process, each with its own database.

The Host header selects a tenant: <slug>.<FLUX_PROVIDER_DOMAIN> or an entry in
FLUX_PROVIDER_HOSTS. Desktop clients need an origin without a path, so every
tenant gets its own hostname. Provider operators sign in at the bare domain,
where the operator console lists every tenant. Operator keys never open a
tenant: an optional inspection shows one tenant's support queue and devices,
read-only and for a limited time, and both audit logs record it.
Run behind a TLS reverse proxy that forwards the original Host header.
"""
import argparse
import base64
import hmac
import ipaddress
import json
import os
import re
import secrets
import sqlite3
import sys
import threading
import time
import traceback
from http import HTTPStatus
from pathlib import Path
from wsgiref.simple_server import make_server

if __package__:
    from .service import HEADERS, KEY, LABEL, LocalServer, QuietHandler, Workspace, digest, number, totp
    from .identity import Error, require
    from .extensions import Background
    from . import audit, operations, reports, witness
else:
    from service import HEADERS, KEY, LABEL, LocalServer, QuietHandler, Workspace, digest, number, totp
    from identity import Error, require
    from extensions import Background
    import audit, operations, reports, witness

SLUG = re.compile(r"[a-z0-9-]{3,32}")
HOST = re.compile(r"(?=.{1,253}$)[a-z0-9](?:[a-z0-9.-]*[a-z0-9])?")
RESERVED = {"provider"}  # provider.sqlite holds the operators and tenant list.
# Sign-in and directory settings name the operator's own accounts, so a tenant only gets those that
# FLUX_PROVIDER_TENANT_SETTINGS lists for it. Hosted vaults never change directory passwords.
SIGN_IN = ("FLUX_OIDC_", "FLUX_SCIM_", "FLUX_SAML_", "FLUX_LDAP_")
WITHHELD = ("FLUX_PROVIDER_", "FLUX_VAULT_LDAP", *SIGN_IN)
CONSOLE = {"/": ("operator.html", "text/html"), "/operator.js": ("operator.js", "text/javascript"),
           "/operator.css": ("operator.css", "text/css"), "/appearance.css": ("appearance.css", "text/css"),
           "/geist.woff2": ("geist.woff2", "font/woff2"),
           "/appearance.js": ("appearance.js", "text/javascript")}


def host_name(value):
    host = value.strip().lower().rstrip(".") if isinstance(value, str) else ""
    require(HOST.fullmatch(host) and "." in host and ".." not in host, "Use a DNS host name.")
    return host


def request_host(env):
    host = re.sub(r":\d{1,5}$", "", (env.get("HTTP_HOST") or "").strip().lower()).rstrip(".")
    require(HOST.fullmatch(host), "Unknown workspace.", 404)
    return host


def name_of(value, field):
    require(isinstance(value, str) and LABEL.fullmatch(value.strip()), "Invalid " + field + ".", 400)
    return value.strip()


def slug_of(value):
    require(isinstance(value, str) and SLUG.fullmatch(value) and value not in RESERVED
            and not value.startswith("-") and not value.endswith("-"), "Use 3–32 lowercase letters, digits or hyphens.", 400)
    return value


class Provider:
    def __init__(self, root, clock=time.time, config=None, *, seal_audit=False):
        config = os.environ if config is None else config
        self.root, self.clock = Path(root), clock
        require(self.root.is_dir(), "Create the provider directory first.")
        self.domain = host_name(config["FLUX_PROVIDER_DOMAIN"]) if config.get("FLUX_PROVIDER_DOMAIN") else ""
        hosts = json.loads(config.get("FLUX_PROVIDER_HOSTS", "{}"))
        require(isinstance(hosts, dict) and len(hosts) <= 1000, "Invalid FLUX_PROVIDER_HOSTS.")
        self.hosts = {host_name(h): slug_of(s) for h, s in hosts.items()}
        require(self.domain not in self.hosts, "The provider domain cannot also be a workspace host.")
        self.networks = [ipaddress.ip_network(x.strip()) for x in config.get("FLUX_PROVIDER_NETWORKS", "").split(",") if x.strip()]
        # Tenants share the rest of the environment, but each gets its own origin and limits.
        self.base = {k: v for k, v in config.items() if not k.startswith(WITHHELD)}
        own = json.loads(config.get("FLUX_PROVIDER_TENANT_SETTINGS", "{}"))
        require(isinstance(own, dict) and len(own) <= 1000 and all(isinstance(s, dict) and all(
            k.startswith(SIGN_IN) and isinstance(v, str) for k, v in s.items()) for s in own.values()),
            "Set FLUX_PROVIDER_TENANT_SETTINGS to a JSON object from slugs to FLUX_OIDC_, FLUX_SCIM_, FLUX_SAML_ "
            "and FLUX_LDAP_ settings.")
        self.own = {slug_of(s): v for s, v in own.items()}
        self.lock = threading.Lock()
        self.loaded, self.workers, self.sessions, self.failures, self.grants = {}, {}, {}, {}, {}
        self.serving, self.halt = False, threading.Event()
        self.inspect = int(config.get("FLUX_PROVIDER_INSPECT_MINUTES", "0"))
        require(0 <= self.inspect <= 240, "Set FLUX_PROVIDER_INSPECT_MINUTES between 0 (off) and 240.")
        self.db = sqlite3.connect(self.root / "provider.sqlite", check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS settings(id INTEGER PRIMARY KEY, title TEXT);
            CREATE TABLE IF NOT EXISTS operators(id INTEGER PRIMARY KEY, name TEXT UNIQUE COLLATE NOCASE, hash TEXT UNIQUE);
            CREATE TABLE IF NOT EXISTS factors(uid INTEGER PRIMARY KEY, seed BLOB, last_step INTEGER);
            CREATE TABLE IF NOT EXISTS tenants(slug TEXT PRIMARY KEY, title TEXT, created INTEGER,
                suspended INTEGER DEFAULT 0, seats INTEGER, devices INTEGER, concurrency INTEGER);
            CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY, at INTEGER, actor INTEGER, action TEXT, detail TEXT);
        """)
        try:
            with self.db:
                self.db.execute("BEGIN IMMEDIATE")
                self.audit_key, self.audit_days = audit.configure(self.db, {
                    "FLUX_AUDIT_SECRET": config.get("FLUX_PROVIDER_AUDIT_SECRET", ""),
                    "FLUX_AUDIT_KEY_FILE": config.get("FLUX_PROVIDER_AUDIT_KEY_FILE", ""),
                    "FLUX_AUDIT_DAYS": config.get("FLUX_PROVIDER_AUDIT_DAYS", "0")}, seal_audit)
            self.witness = witness.Witness(config, self.audit_key, "FLUX_PROVIDER_AUDIT_", "provider")
            self.suspended = {r[0] for r in self.db.execute("SELECT slug FROM tenants WHERE suspended=1")}
        except Exception:
            self.db.close()
            raise

    def log(self, uid, action, detail):
        audit.append(self.db, self.audit_key, self.audit_days, int(self.clock()), uid, action, detail)

    def defaults(self):
        return [int(self.base.get(k, 1000)) for k in ("FLUX_SEATS", "FLUX_DEVICES", "FLUX_CONCURRENCY")]

    def address(self, slug):
        return next((h for h, s in self.hosts.items() if s == slug), f"{slug}.{self.domain}" if self.domain else slug)

    def settings(self, slug, row):
        # Tenants may share one witness file. The slug tells their checkpoints apart. FLUX_PROVIDER_TENANT tells
        # features that the workspace is hosted. The environment cannot set it, as base drops every FLUX_PROVIDER_.
        return dict(self.base, **self.own.get(slug, {}), FLUX_SEATS=str(row["seats"]), FLUX_DEVICES=str(row["devices"]),
                    FLUX_CONCURRENCY=str(row["concurrency"]), FLUX_PUBLIC_ORIGIN="https://" + self.address(slug),
                    FLUX_AUDIT_WITNESS_NAME=slug, FLUX_PROVIDER_TENANT=slug)

    def add_operator(self, name):
        token = secrets.token_urlsafe(32)
        try:
            uid = self.db.execute("INSERT INTO operators(name,hash) VALUES (?,?)", (name, digest(token))).lastrowid
        except sqlite3.IntegrityError as exc:
            raise Error("Name already exists.", 409) from exc
        return uid, token

    def initialize(self, title, owner):
        with self.lock, self.db:
            require(not self.db.execute("SELECT 1 FROM settings").fetchone(), "Already initialized.", 409)
            self.db.execute("INSERT INTO settings VALUES (1,?)", (name_of(title, "title"),))
            uid, token = self.add_operator(name_of(owner, "owner"))
            self.log(uid, "created", title)
            return token

    def set_factor(self, name, enable):
        with self.lock, self.db:
            row = self.db.execute("SELECT id FROM operators WHERE name=? AND hash IS NOT NULL", (name,)).fetchone()
            require(row, "Operator not found.", 404)
            self.db.execute("DELETE FROM factors WHERE uid=?", (row["id"],))
            self.sessions = {k: v for k, v in self.sessions.items() if v[0] != row["id"]}
            self.log(row["id"], "authenticator enabled" if enable else "authenticator removed", "offline administration")
            if enable:
                seed = secrets.token_bytes(20)
                self.db.execute("INSERT INTO factors VALUES (?,?,-1)", (row["id"], seed))
                return base64.b32encode(seed).decode("ascii")

    def check_factor(self, uid, body, now):
        factor = self.db.execute("SELECT * FROM factors WHERE uid=?", (uid,)).fetchone()
        if not factor:
            return False
        failures = [t for t in self.failures.get(uid, ()) if t > now - 60]
        require(len(failures) < 5, "Try again in a minute.", 429)
        code, step = body.get("code"), now // 30
        matched = next((s for s in (step, step - 1, step + 1) if isinstance(code, str) and re.fullmatch(r"[0-9]{6}", code)
                        and s > factor["last_step"] and hmac.compare_digest(totp(factor["seed"], s), code)), None)
        if matched is None:
            self.failures[uid] = failures + [now]
            raise Error("A fresh authenticator code is required.", 401)
        self.db.execute("UPDATE factors SET last_step=? WHERE uid=?", (matched, uid))
        self.failures.pop(uid, None)
        return True

    # Tenants

    def open(self, slug, row):
        try:
            ws = Workspace(self.root / f"{slug}.sqlite", self.clock, self.settings(slug, row))
        except (Error, ValueError, sqlite3.Error) as exc:
            raise Error("Workspace unavailable.", 503) from exc
        self.loaded[slug] = ws
        if self.serving and slug not in self.suspended:
            self.start(slug, ws)
        return ws

    def start(self, slug, ws):
        if slug not in self.workers:
            self.workers[slug] = worker = Background(ws)
            worker.start()

    def stop(self, slug):
        worker = self.workers.pop(slug, None)
        if worker:
            worker.stop()

    def tenant(self, host):
        slug = self.hosts.get(host)
        if slug is None and self.domain and host.endswith("." + self.domain):
            label = host[:-len(self.domain) - 1]
            slug = label if SLUG.fullmatch(label) and label not in RESERVED else None
        require(slug, "Unknown workspace.", 404)
        # The provider lock only guards this map. Each tenant then runs under its own lock.
        with self.lock:
            require(slug not in self.suspended, "This workspace is suspended.", 503)
            ws = self.loaded.get(slug)
            if ws is None:
                row = self.db.execute("SELECT * FROM tenants WHERE slug=?", (slug,)).fetchone()
                require(row, "Unknown workspace.", 404)
                ws = self.open(slug, row)
            return ws

    def stats(self, row, now):
        slug = row["slug"]
        item = dict(slug=slug, title=row["title"], origin="https://" + self.address(slug), created=row["created"],
                    suspended=bool(row["suspended"]), seats=row["seats"], devices=row["devices"],
                    concurrency=row["concurrency"], seatsUsed=0, devicesEnrolled=0, approvals30d=0,
                    openRequests=0, lastActivity=0)
        try:
            db = sqlite3.connect((self.root / f"{slug}.sqlite").resolve().as_uri() + "?mode=ro", uri=True)
            try:
                item["seatsUsed"] = db.execute("""SELECT COUNT(*) FROM members WHERE hash IS NOT NULL
                    AND (expires=0 OR expires>?)""", (now,)).fetchone()[0]
                item["devicesEnrolled"] = db.execute("SELECT COUNT(*) FROM devices").fetchone()[0]
                item["approvals30d"] = db.execute("SELECT COUNT(*) FROM usage WHERE approved>=?",
                                                  (now - 30 * 86400,)).fetchone()[0]
                item["openRequests"] = db.execute("SELECT COUNT(*) FROM requests WHERE closed=0").fetchone()[0]
                item["lastActivity"] = db.execute("SELECT COALESCE(MAX(at),0) FROM events").fetchone()[0]
            finally:
                db.close()
        except sqlite3.Error:
            item["unavailable"] = True
        ws = self.loaded.get(slug)
        item["activeShares"] = len(ws.active) if ws else 0
        return item

    def workspace(self, slug, row):
        """A tenant for inspection. A suspended tenant opens without its background work."""
        return self.loaded.get(slug) or self.open(slug, row)

    def operator(self, uid):
        return self.db.execute("SELECT name FROM operators WHERE id=?", (uid,)).fetchone()[0]

    def finish(self, key, uid, now, why):
        """End a session's inspection in the tenant's log and the provider's log."""
        grant = self.grants.pop(key, None)
        ws = self.loaded.get(grant[0]) if grant and grant[1] > now else None
        if ws:
            with ws.lock, ws.db:
                ws.log(0, "provider inspection ended", f"operator {self.operator(uid)} · {why}")
            self.log(uid, "tenant inspection ended", f"{grant[0]} · {why}")

    def inspect_tenant(self, key, uid, slug, row, view, now):
        """Read one view of a tenant during an inspection. The tenant's log records each view first,
        so a failed write there shows nothing."""
        grant = self.grants.get(key)
        require(grant and grant[0] == slug and grant[1] > now, "Start an inspection of this workspace first.", 403)
        ws = self.workspace(slug, row)
        with ws.lock, ws.db:
            ws.log(0, "provider viewed", f"operator {self.operator(uid)} · {view}")
            names = {r[0]: r[1] for r in ws.db.execute("SELECT id,name FROM members")}
            if view == "support queue":
                # Public requesters stay anonymous. Conversations stay closed.
                items = [dict(id=c["id"], opened=c["at"], requester=names.get(c["author"], "External requester"),
                              subject=c["subject"], assigned=names.get(c["assigned"]), priority=c["priority"], due=c["due"],
                              overdue=c["overdue"], responded=bool(c["responded"]))
                         for c in operations.cases(ws.db, True, 0, False, now)]
            else:
                items = [dict(r, owner=names.get(r["owner"]), recent=r["seen"] > now - 150) for r in ws.db.execute(
                    "SELECT id,owner,name,platform,arch,version,seen FROM devices ORDER BY seen DESC LIMIT 500")]
        self.log(uid, "tenant viewed", f"{slug} · {view}")
        return {"slug": slug, "until": grant[1], "items": items}

    def suspend(self, slug, suspended, row):
        ws = self.loaded.get(slug)
        if suspended:
            self.suspended.add(slug)
            self.stop(slug)
            if not ws:
                try:
                    ws = self.open(slug, row)  # Its sign-ins are in its file.
                except Error:
                    ws = None
            if ws:
                with ws.lock, ws.db:
                    for sid, share in list(ws.active.items()):
                        ws.remove(sid, share["host"], "suspended")
                    # People sign in again after that. The keys of enrolled computers are worth nothing
                    # meanwhile either, but nobody may be there to enroll those once more.
                    for key in list(ws.sessions):
                        if key not in ws.computers:
                            ws.drop_login(key, 0)
                    ws.identity.tickets.clear()
                    ws.identity.pending.clear()
        else:
            self.suspended.discard(slug)
            if ws and self.serving:
                self.start(slug, ws)

    def call(self, token, action, body):
        require(isinstance(body, dict), "Expected an object.", 400)
        require(isinstance(token, str) and KEY.fullmatch(token), "Sign in again.", 401)
        with self.lock, self.db:
            now = int(self.clock())
            if action == "login":
                row = self.db.execute("SELECT id FROM operators WHERE hash=?", (digest(token),)).fetchone()
                require(row, "Invalid provider key.", 401)
                uid = row["id"]
                factor = self.check_factor(uid, body, now)
                self.sessions = {k: v for k, v in self.sessions.items() if v[1] > now}
                mine = [k for k, v in self.sessions.items() if v[0] == uid]
                if len(mine) >= 8:
                    del self.sessions[mine[0]]
                session = secrets.token_urlsafe(32)
                self.sessions[digest(session)] = (uid, now + 43200)
                self.log(uid, "signed in", "key" + (" + authenticator" if factor else ""))
                return {"session": session}
            key = digest(token)
            session = self.sessions.get(key)
            require(session and session[1] > now, "Provider session expired. Sign in again.", 401)
            uid = session[0]
            require(self.db.execute("SELECT 1 FROM operators WHERE id=? AND hash IS NOT NULL", (uid,)).fetchone(),
                    "Sign in again.", 401)
            if action == "logout":
                self.finish(key, uid, now, "signed out")
                self.sessions.pop(key, None)
                self.log(uid, "signed out", "provider")
                return {}
            if action == "tenants":
                grant = self.grants.get(key)
                return {"title": self.db.execute("SELECT title FROM settings WHERE id=1").fetchone()[0],
                        "operator": self.operator(uid), "inspectMinutes": self.inspect,
                        "inspection": dict(slug=grant[0], until=grant[1]) if grant and grant[1] > now else None,
                        "tenants": [self.stats(r, now) for r in self.db.execute("SELECT * FROM tenants ORDER BY slug")]}
            if action == "events":
                if self.audit_key:
                    audit.verify(self.db, self.audit_key)
                return {"events": [dict(r) for r in self.db.execute("""SELECT e.id,e.at,o.name AS actor,e.action,e.detail
                    FROM events e JOIN operators o ON o.id=e.actor ORDER BY e.id DESC LIMIT 500""")]}
            slug = slug_of(body.get("slug"))
            path = self.root / f"{slug}.sqlite"
            if action == "tenant-create":
                title, owner = name_of(body.get("title"), "title"), name_of(body.get("owner"), "owner")
                require(not self.db.execute("SELECT 1 FROM tenants WHERE slug=?", (slug,)).fetchone()
                        and not path.exists(), "This workspace name is taken.", 409)
                seats, devices, concurrency = self.defaults()
                row = dict(slug=slug, seats=seats, devices=devices, concurrency=concurrency)
                try:
                    ws = Workspace(path, self.clock, self.settings(slug, row))
                except Exception:
                    path.unlink(missing_ok=True)
                    raise
                try:
                    owner_key = ws.initialize(title, owner)
                except Exception:
                    ws.db.close()
                    path.unlink(missing_ok=True)
                    raise
                self.db.execute("INSERT INTO tenants VALUES (?,?,?,0,?,?,?)", (slug, title, now, seats, devices, concurrency))
                self.loaded[slug] = ws
                if self.serving:
                    self.start(slug, ws)
                self.log(uid, "tenant created", f"{slug} · {title}")
                return {"ownerKey": owner_key, "origin": "https://" + self.address(slug)}
            row = self.db.execute("SELECT * FROM tenants WHERE slug=?", (slug,)).fetchone()
            require(row, "Unknown workspace.", 404)
            if action == "tenant-limits":
                seats, devices = number(body, "seats", 1, 1000), number(body, "devices", 1, 2000)
                concurrency = number(body, "concurrency", 1, 3000)
                self.db.execute("UPDATE tenants SET seats=?,devices=?,concurrency=? WHERE slug=?",
                                (seats, devices, concurrency, slug))
                ws = self.loaded.get(slug)
                if ws:
                    with ws.lock:
                        ws.seats, ws.endpoints, ws.limit = seats, devices, concurrency
                self.log(uid, "tenant limits", f"{slug} · {seats} seats · {devices} devices · {concurrency} shares")
                return {}
            if action == "tenant-suspend":
                suspended = body.get("suspended")
                require(type(suspended) is bool, "Invalid suspension flag.", 400)
                self.db.execute("UPDATE tenants SET suspended=? WHERE slug=?", (int(suspended), slug))
                self.suspend(slug, suspended, row)
                self.log(uid, "tenant suspended" if suspended else "tenant resumed", slug)
                return {}
            if action == "tenant-export":
                db = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True)
                db.row_factory = sqlite3.Row
                try:
                    report = reports.snapshot(db, now, 30)
                finally:
                    db.close()
                self.log(uid, "tenant export", slug)
                return {"slug": slug, "report": report}
            if action == "tenant-inspect":
                require(self.inspect, "Tenant inspection is off.", 404)
                reason = body.get("reason")
                require(isinstance(reason, str) and 0 < len(reason.strip()) <= 200 and reason.isprintable(),
                        "Give a reason of up to 200 characters.", 400)
                self.finish(key, uid, now, "replaced")
                self.grants = {k: v for k, v in self.grants.items() if v[1] > now}
                until = now + self.inspect * 60
                ws = self.workspace(slug, row)
                # The tenant's log first: if it cannot record the inspection, none starts.
                with ws.lock, ws.db:
                    ws.log(0, "provider inspection", f"operator {self.operator(uid)} · read-only until "
                                                     f"{audit.utc(until)} · {reason.strip()}")
                self.grants[key] = (slug, until)
                self.log(uid, "tenant inspection", f"{slug} · {self.inspect} min · {reason.strip()}")
                return {"slug": slug, "until": until}
            if action in ("tenant-support", "tenant-devices"):
                return self.inspect_tenant(key, uid, slug, row, "support queue" if action == "tenant-support" else "devices", now)
            if action == "tenant-inspect-end":
                require(self.grants.get(key, ("",))[0] == slug, "No inspection of this workspace.", 404)
                self.finish(key, uid, now, "ended")
                return {}
            raise Error("Unknown method.", 404)

    def admit(self, env):
        if self.networks:
            try:
                addr = ipaddress.ip_address(env.get("REMOTE_ADDR", ""))
            except ValueError as exc:
                raise Error("Unknown client network.", 403) from exc
            require(any(addr in net for net in self.networks), "Network is outside the allowlist.")

    def administer(self, env):
        path = env.get("PATH_INFO", "")
        require(path.startswith("/provider/v1/"), "Unknown route.", 404)
        require(env["REQUEST_METHOD"] == "POST", "POST required.", 405)
        require(env.get("CONTENT_TYPE", "").split(";")[0] == "application/json", "JSON required.", 415)
        length = env.get("CONTENT_LENGTH", "")
        require(length.isdigit() and len(length) < 6 and int(length) <= 4096, "Request too large.", 413)
        auth = env.get("HTTP_AUTHORIZATION", "")
        require(auth.startswith("Bearer "), "Provider key required.", 401)
        return self.call(auth[7:], path[len("/provider/v1/"):], json.loads(env["wsgi.input"].read(int(length))))

    def application(self, env, start_response):
        try:
            require(self.domain, "Set FLUX_PROVIDER_DOMAIN.", 503)
            host = request_host(env)
            if host != self.domain:
                return self.tenant(host).application(env, start_response)
            self.admit(env)
            if env["REQUEST_METHOD"] == "GET" and env.get("PATH_INFO") == "/favicon.ico":
                # As in a workspace: no icon, and no error in the console of the operator's browser.
                start_response("204 No Content", list(HEADERS))
                return []
            page = CONSOLE.get(env.get("PATH_INFO", "")) if env["REQUEST_METHOD"] == "GET" else None
            if page:
                try:
                    content = Path(__file__).with_name(page[0]).read_bytes()
                except OSError as exc:
                    raise Error("Console assets missing.", 404) from exc
                start_response("200 OK", HEADERS + [("Content-Type", page[1] + "; charset=utf-8"),
                                                     ("Content-Length", str(len(content)))])
                return [content]
            result, status = self.administer(env), 200
        except Error as exc:
            result, status = {"error": str(exc)}, exc.status
        except audit.IntegrityError:
            result, status = {"error": "Audit integrity check failed."}, 503
        except (ValueError, UnicodeError, RecursionError):
            result, status = {"error": "Invalid JSON."}, 400
        except sqlite3.Error:
            result, status = {"error": "Provider storage unavailable."}, 503
        output = json.dumps(result).encode()
        start_response(f"{status} {HTTPStatus(status).phrase}", HEADERS + [
            ("Content-Type", "application/json"), ("Content-Length", str(len(output)))])
        return [output]

    def checkpoint(self):
        """Give the provider log's witnesses a checkpoint when one is due. Tenants do so in their own workers."""
        with self.lock:
            due = self.witness.due(self.db, self.audit_key, int(self.clock()))
        if due:
            self.witness.deliver(*due)

    def watch(self):
        while not self.halt.is_set():
            try:
                self.checkpoint()
            except Exception:  # Report and retry on the next run, as workspace workers do.
                print("Provider audit checkpoint failed:", file=sys.stderr)
                traceback.print_exc(file=sys.stderr)
            self.halt.wait(30)

    def serve(self):
        """Open every active tenant and start its background work."""
        with self.lock:
            self.serving = True
            for row in self.db.execute("SELECT * FROM tenants WHERE suspended=0").fetchall():
                ws = self.loaded.get(row["slug"]) or self.open(row["slug"], row)
                self.start(row["slug"], ws)
        if self.witness.enabled:
            threading.Thread(target=self.watch, name="flux-provider-audit", daemon=True).start()

    def close(self):
        self.halt.set()
        with self.lock:
            self.serving = False
            for slug in list(self.workers):
                self.stop(slug)
            for ws in self.loaded.values():
                ws.db.close()
            self.loaded.clear()
        self.db.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=os.environ.get("FLUX_PROVIDER_DIR"), help="Private directory for all databases.")
    task = parser.add_mutually_exclusive_group(required=True)
    task.add_argument("--init", metavar="PROVIDER")
    task.add_argument("--enable-totp", metavar="OPERATOR")
    task.add_argument("--disable-totp", metavar="OPERATOR")
    task.add_argument("--seal-audit", action="store_true", help="Trust and seal an existing provider history offline.")
    task.add_argument("--serve", action="store_true")
    parser.add_argument("--owner", default="Operator")
    parser.add_argument("--port", type=int, default=8746)
    args = parser.parse_args()
    if not args.root:
        parser.error("Set --root or FLUX_PROVIDER_DIR.")
    Path(args.root).mkdir(mode=0o700, parents=True, exist_ok=True)
    provider = Provider(args.root, seal_audit=args.seal_audit)
    if args.init:
        print(provider.initialize(args.init, args.owner))
    elif args.seal_audit:
        print(audit.verify(provider.db, provider.audit_key)[0])
    elif args.enable_totp or args.disable_totp:
        print(provider.set_factor(args.enable_totp or args.disable_totp, bool(args.enable_totp)) or "Removed.")
    else:
        require(provider.domain, "Set FLUX_PROVIDER_DOMAIN to the provider's DNS name.")
        require(provider.db.execute("SELECT 1 FROM settings").fetchone(), "Initialize the provider first.")
        provider.serve()
        with make_server("127.0.0.1", args.port, provider.application, LocalServer, QuietHandler) as server:
            print(f"FluxDesk provider at 127.0.0.1:{server.server_port}", flush=True)
            try:
                server.serve_forever()
            finally:
                provider.close()


if __name__ == "__main__":
    main()
