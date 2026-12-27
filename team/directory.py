"""LDAP directory sign-in, organization domain verification and the accounts
of listed OpenID Connect providers.

A directory password never becomes a workspace credential. A successful bind
yields a 90-second single-use key that the login action redeems with the
usual authenticator and device certificate checks.
"""
import hashlib
import json
import os
import re
import secrets
import sqlite3
from collections import namedtuple
from urllib.parse import urlsplit
from urllib.request import Request

if __package__:
    from .identity import Error, domain_of, ldap_tls, opened, require
    from .extensions import read_json, respond
    from .operations import integer
else:
    from identity import Error, domain_of, ldap_tls, opened, require
    from extensions import read_json, respond
    from operations import integer

GROUP = re.compile(r"[\w .@()+-]{1,48}")
SUBJECT = re.compile(r"[\x21-\x7e]{1,255}")
DOMAIN = re.compile(r"(?=.{4,253}$)(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+(?:[a-z]{2,63}|xn--[a-z0-9-]{1,59})")
FAILED = "Directory sign-in failed. Check your username and password."
Account = namedtuple("Account", "dn sub mapping disabled")


def escape(value):
    """RFC 4515 assertion value. Bytes are escaped one octet at a time."""
    if isinstance(value, bytes):
        return "".join(f"\\{b:02x}" for b in value)
    return "".join(f"\\{ord(c):02x}" if c in "\\*()\x00" else c for c in value)


def dn_key(dn):
    # Compare distinguished names without case or spacing around separators.
    return re.sub(r"\s*([,=+])\s*", r"\1", dn.strip()).lower()


def immutable(values):
    """A stable identifier, such as entryUUID or a binary objectGUID."""
    if not values:
        return None
    raw = values[0].encode() if isinstance(values[0], str) else bytes(values[0])
    try:
        text = raw.decode("ascii")
        if SUBJECT.fullmatch(text):
            return text
    except UnicodeDecodeError:
        pass
    return "hex:" + raw.hex() if 0 < len(raw) <= 120 else None


def ldap3_module():
    try:
        import ldap3
    except ImportError as exc:
        raise Error("Install the server's LDAP dependencies.", 503) from exc
    return ldap3


def issue_key(ws, uid, now):
    """Hand the browser or desktop a 90-second key for the normal login action."""
    tickets = ws.identity.tickets
    for stale in [k for k, (_, expiry) in tickets.items() if expiry <= now]:
        del tickets[stale]
    require(len(tickets) < 1024, "Try later.", 429)
    key = secrets.token_urlsafe(32)
    tickets[hashlib.sha256(key.encode()).hexdigest()] = (uid, now + 90)
    return key


def free_name(db, preferred, fallback="Directory user"):
    base = re.sub(r"[^\w .@()+-]+", " ", preferred).strip()[:48] if isinstance(preferred, str) else ""
    base = base if GROUP.fullmatch(base or "-") else None
    for n in range(1, 50):
        name = base if n == 1 and base else f"{(base or fallback)[:40]} ({n})"
        if name and not db.execute("SELECT 1 FROM members WHERE name=?", (name,)).fetchone():
            return name
    raise Error("Choose a different directory name.", 409)


def create_member(ws, name, role, team, marker, issuer, sub):
    """A directory account like a SCIM user: no workspace key, only directory sign-in."""
    uid = ws.db.execute("INSERT INTO members(name,role,team,expires,hash) VALUES (?,?,?,0,NULL)",
                        (name, role, team)).lastrowid
    ws.db.execute("UPDATE members SET hash=? WHERE id=?", (marker + str(uid), uid))
    ws.db.execute("INSERT INTO identities VALUES (?,?,?,1)", (uid, issuer, sub))
    ws.emit("member", action="issued", id=uid, actor=uid)
    return uid


def withdraw_shares(ws, uid):
    for sid, share in list(ws.active.items()):
        if uid in (share["host"], share["viewer"]):
            ws.remove(sid, uid, "withdrawn")


def end_sign_ins(ws, uid, why):
    """End the sign-ins and shares of an account the directory no longer admits."""
    if any(user == uid for user, _ in ws.sessions.values()) or any(v[0] == uid for v in ws.identity.tickets.values()):
        ws.invalidate(uid)
        ws.log(uid, "directory access removed", why)


class Directory:
    def __init__(self, config):
        self.url = config.get("FLUX_LDAP_URL", "")
        self.enabled = bool(self.url)
        self.failures = {}
        self.next_sync = 0
        if not self.enabled:
            return
        u = urlsplit(self.url)
        self.starttls = config.get("FLUX_LDAP_STARTTLS", "0") == "1"
        require(u.scheme in ("ldaps", "ldap") and u.hostname and not u.username and not u.password
                and u.path in ("", "/") and not u.query and not u.fragment
                and (u.scheme == "ldaps") != self.starttls,
                "Set FLUX_LDAP_URL to ldaps://host, or ldap://host with FLUX_LDAP_STARTTLS=1.")
        self.host, self.port = u.hostname, u.port or (636 if u.scheme == "ldaps" else 389)
        self.issuer = "ldap:" + self.host
        self.ca = config.get("FLUX_LDAP_CA") or None
        require(not self.ca or os.path.isfile(self.ca), "FLUX_LDAP_CA must name a CA certificate file.")
        self.base = config.get("FLUX_LDAP_BASE", "")
        self.filter = config.get("FLUX_LDAP_FILTER", "(&(objectClass=person)(uid={username}))")
        require(0 < len(self.base) <= 1024 and self.base.isprintable(), "Set FLUX_LDAP_BASE.")
        require(self.filter.count("{username}") >= 1 and self.filter.startswith("(") and self.filter.endswith(")")
                and len(self.filter) <= 1024 and self.filter.isprintable(), "FLUX_LDAP_FILTER needs a {username} placeholder.")
        self.bind_dn = config.get("FLUX_LDAP_BIND_DN", "")
        secret = config.get("FLUX_LDAP_BIND_PASSWORD_ENV", "")
        self.bind_password = config.get(secret, "") if secret else ""
        require(self.bind_dn and self.bind_password,
                "Set FLUX_LDAP_BIND_DN and the variable named by FLUX_LDAP_BIND_PASSWORD_ENV.")
        self.id_attribute = config.get("FLUX_LDAP_ID_ATTRIBUTE", "entryUUID")
        require(re.fullmatch(r"[A-Za-z][A-Za-z0-9-]{0,63}", self.id_attribute), "Invalid FLUX_LDAP_ID_ATTRIBUTE.")
        self.group_base = config.get("FLUX_LDAP_GROUP_BASE", "")
        require(len(self.group_base) <= 1024 and self.group_base.isprintable(), "Invalid FLUX_LDAP_GROUP_BASE.")
        mapping = json.loads(config.get("FLUX_LDAP_GROUPS", "{}"))
        require(isinstance(mapping, dict) and 0 < len(mapping) <= 100,
                "Map at least one directory group in FLUX_LDAP_GROUPS.")
        self.groups = []
        for dn, rule in mapping.items():
            # Directory groups grant member or viewer access only. Administrators stay local, as with SCIM.
            require(isinstance(dn, str) and 0 < len(dn) <= 1024 and dn.isprintable() and isinstance(rule, dict)
                    and set(rule) == {"role", "team"} and rule["role"] in ("member", "viewer")
                    and isinstance(rule["team"], str) and GROUP.fullmatch(rule["team"])
                    and rule["team"].strip() == rule["team"],
                    "Map each directory group to a member or viewer role and a group name.")
            self.groups.append((dn_key(dn), rule["role"], rule["team"]))
        self.jit = config.get("FLUX_LDAP_JIT", "0") == "1"
        minutes = int(config.get("FLUX_LDAP_SYNC_MINUTES", "60" if self.jit else "0"))
        require(0 <= minutes <= 10080, "Set FLUX_LDAP_SYNC_MINUTES between 0 and 10080.")
        self.sync = minutes * 60
        self.connect = self.open  # Tests substitute an offline directory.

    def open(self, user, password):
        ldap3 = ldap3_module()
        tls = ldap_tls(ldap3, self.ca, self.host)
        server = ldap3.Server(self.host, port=self.port, use_ssl=not self.starttls, tls=tls,
                              get_info=ldap3.NONE, connect_timeout=5)
        conn = ldap3.Connection(server, user=user, password=password, read_only=True, receive_timeout=10,
                                raise_exceptions=False, auto_referrals=False)
        if self.starttls:
            conn.open(read_server_info=False)
            require(conn.start_tls(read_server_info=False), "Directory unavailable.", 503)
        return conn

    def attempt(self, now, user, address):
        """Count an attempt before contacting the directory, so parallel guesses share one budget."""
        for key in list(self.failures):
            recent = [t for t in self.failures[key] if t > now - 60]
            if recent:
                self.failures[key] = recent
            else:
                del self.failures[key]
        require(len(self.failures) < 50000, "Try later.", 429)
        names = self.failures.get(("user", user), [])
        places = self.failures.get(("address", address), [])
        require(len(names) < 5 and len(places) < 20, "Too many sign-in attempts. Try again in a minute.", 429)
        self.failures[("user", user)] = names + [now]
        self.failures[("address", address)] = places + [now]
        return now

    def forgive(self, user, address, stamp):
        for key in (("user", user), ("address", address)):
            if stamp in self.failures.get(key, ()):
                self.failures[key].remove(stamp)

    def match(self, groups):
        have = {dn_key(g) for g in groups}
        return next(((role, team) for key, role, team in self.groups if key in have), None)

    def search(self, conn, flt):
        ldap3 = ldap3_module()
        conn.search(self.base, flt, search_scope=ldap3.SUBTREE, size_limit=2, time_limit=10,
                    attributes=[self.id_attribute, "memberOf", "userAccountControl"])
        entries = [e for e in conn.response or () if e.get("type") == "searchResEntry"]
        if len(entries) != 1:
            return None
        entry = entries[0]
        raw = {k.lower(): v for k, v in (entry.get("raw_attributes") or {}).items()}
        sub = immutable(raw.get(self.id_attribute.lower()))
        if not sub:
            return None
        groups = [g.decode("utf-8", "replace") if isinstance(g, bytes) else g for g in raw.get("memberof", ())]
        if self.group_base:
            ldap3 = ldap3_module()
            conn.search(self.group_base, "(|(member={0})(uniqueMember={0}))".format(escape(entry["dn"])),
                        search_scope=ldap3.SUBTREE, size_limit=500, time_limit=10, attributes=[])
            groups += [e["dn"] for e in conn.response or () if e.get("type") == "searchResEntry"]
        control = raw.get("useraccountcontrol")
        try:
            disabled = bool(control) and bool(int(control[0]) & 2)  # Active Directory ACCOUNTDISABLE
        except ValueError:
            disabled = True
        return Account(entry["dn"], sub, self.match(groups), disabled)

    def service(self):
        conn = self.connect(self.bind_dn, self.bind_password)
        if not conn.bind():
            conn.unbind()
            raise Error("Directory unavailable.", 503)
        return conn

    def lookup(self, username):
        conn = self.service()
        try:
            return self.search(conn, self.filter.replace("{username}", escape(username)))
        finally:
            conn.unbind()

    def find(self, subjects):
        """Look up accounts again by their stable identifiers over one connection."""
        conn = self.service()
        try:
            return {sub: self.search(conn, f"({self.id_attribute}="
                                     f"{escape(bytes.fromhex(sub[4:]) if sub.startswith('hex:') else sub)})")
                    for sub in subjects}
        finally:
            conn.unbind()

    def verify(self, dn, password):
        conn = self.connect(dn, password)
        try:
            return bool(conn.bind())
        finally:
            conn.unbind()

    def account(self, db, sub):
        return db.execute("""SELECT m.id,m.role,m.team,m.expires,m.hash,i.managed FROM identities i
            JOIN members m ON m.id=i.uid WHERE i.issuer=? AND i.sub=?""", (self.issuer, sub)).fetchone()

    def refresh(self, ws, row, found):
        """Apply the directory's current view of a provisioned account."""
        if found is None or found.disabled or found.mapping is None:
            end_sign_ins(ws, row["id"], "disabled, unmapped or missing in the directory")
        elif row["hash"] is not None and (row["role"], row["team"]) != found.mapping:
            role, team = found.mapping
            ws.db.execute("UPDATE members SET role=?,team=? WHERE id=?", (role, team, row["id"]))
            withdraw_shares(ws, row["id"])
            ws.log(row["id"], "LDAP updated", f"{role} · {team}")
            ws.emit("member", action="update", id=row["id"], actor=row["id"])


def login(ws, env):
    d = ws.ldap
    require(d.enabled, "Directory sign-in unavailable.", 404)
    body = read_json(env, 4096)
    username, password = body.get("username"), body.get("password")
    require(isinstance(username, str) and 0 < len(username) <= 128 and username == username.strip()
            and username.isprintable(), "Enter your directory username.", 400)
    # An empty password is an unauthenticated bind that many directories accept.
    require(isinstance(password, str) and 0 < len(password) <= 256 and "\x00" not in password,
            "Enter your directory password.", 400)
    user, address = username.casefold(), env.get("REMOTE_ADDR") or "unknown"
    with ws.lock:
        stamp = d.attempt(int(ws.clock()), user, address)
    try:
        found = d.lookup(username)
        valid = bool(found) and not found.disabled and found.mapping is not None and d.verify(found.dn, password)
    except Exception as exc:  # Directory clients raise many socket, TLS and protocol errors.
        with ws.lock:
            d.forgive(user, address, stamp)
        if isinstance(exc, Error):
            raise
        raise Error("Directory unavailable.", 503) from exc
    failure = key = None
    with ws.lock, ws.db:
        now = int(ws.clock())
        row = d.account(ws.db, found.sub) if found else None
        if row and row["managed"] and (found.disabled or found.mapping is None):
            d.refresh(ws, row, found)
        if not valid:
            failure = Error(FAILED, 401)
        elif row is None:
            if d.jit:
                ws.check_capacity()
                role, team = found.mapping
                uid = create_member(ws, free_name(ws.db, username), role, team, "ldap", d.issuer, found.sub)
                ws.log(uid, "LDAP created", f"{role} · {team}")
            else:
                failure = Error(FAILED, 401)
        elif row["hash"] is None or (row["expires"] and row["expires"] <= now):
            failure = Error(FAILED, 401)
        else:
            uid = row["id"]
            if row["managed"]:
                d.refresh(ws, row, found)
        if not failure:
            d.forgive(user, address, stamp)
            key = issue_key(ws, uid, now)
            ws.log(uid, "verified LDAP", "directory")
    if failure:
        raise failure
    return respond(200, {"key": key})


def tick(ws):
    """Re-check provisioned accounts so the directory can withdraw access between sign-ins."""
    d = getattr(ws, "ldap", None)
    if not d or not d.enabled or not d.sync:
        return
    with ws.lock:
        now = int(ws.clock())
        if now < d.next_sync:
            return
        d.next_sync = now + d.sync
        accounts = [tuple(r) for r in ws.db.execute("""SELECT i.uid,i.sub FROM identities i JOIN members m
            ON m.id=i.uid WHERE i.issuer=? AND i.managed=1 AND m.hash IS NOT NULL ORDER BY i.uid LIMIT 2000""",
            (d.issuer,))]
    # An unreachable directory raises here and changes nothing.
    current = d.find([sub for _, sub in accounts]) if accounts else {}
    with ws.lock, ws.db:
        for sub, found in current.items():
            row = d.account(ws.db, sub)
            if row and row["managed"]:
                d.refresh(ws, row, found)


def configure(ws, config):
    ws.ldap = Directory(config)
    ws.org_domains = Domains()


def setup(db):
    db.execute("""CREATE TABLE IF NOT EXISTS org_domains(name TEXT PRIMARY KEY, token TEXT,
                  verified INTEGER DEFAULT 0, added INTEGER, checked INTEGER DEFAULT 0)""")
    # SCIM Groups (identity.py). Names are unique and case-sensitive, like workspace groups.
    db.execute("CREATE TABLE IF NOT EXISTS scim_groups(id INTEGER PRIMARY KEY, name TEXT UNIQUE, external TEXT)")
    db.execute("CREATE TABLE IF NOT EXISTS scim_members(gid INTEGER, uid INTEGER, PRIMARY KEY(gid,uid))")
    db.execute("CREATE INDEX IF NOT EXISTS scim_members_by_user ON scim_members(uid,gid)")


def domain_name(value):
    require(isinstance(value, str) and 0 < len(value) <= 253, "Enter a domain name.", 400)
    try:
        name = value.strip().rstrip(".").encode("idna").decode("ascii").lower()
    except UnicodeError as exc:
        raise Error("Enter a domain name.", 400) from exc
    require(DOMAIN.fullmatch(name), "Enter a domain name such as example.com.", 400)
    return name


def txt_records(name):
    """TXT values through the system resolver, or None without dnspython."""
    try:
        import dns.exception
        import dns.resolver
    except ImportError:
        return None
    try:
        answer = dns.resolver.resolve(name, "TXT", lifetime=4)
    except dns.exception.DNSException:
        return []
    return [b"".join(r.strings).decode("utf-8", "replace") for r in answer][:50]


def well_known(url):
    with opened(Request(url, headers={"Accept": "text/plain"}), 4, 10) as response:
        return response.read(1025)


class Domains:
    def __init__(self):
        self.resolve, self.fetch = txt_records, well_known


def verified(ws, domain):
    """Whether the workspace owner proved control of this email domain."""
    try:
        name = domain_name(domain)
    except Error:
        return False
    row = ws.db.execute("SELECT verified FROM org_domains WHERE name=?", (name,)).fetchone()
    return bool(row and row[0])


def instructions(name, token):
    value = "fluxdesk-verify=" + token
    return dict(domain=name, record="_fluxdesk." + name, type="TXT", value=value,
                url=f"https://{name}/.well-known/fluxdesk-domain.txt")


def domain_add(ctx):
    require(ctx.owner)
    name = domain_name(ctx.body.get("domain"))
    row = ctx.db.execute("SELECT token FROM org_domains WHERE name=?", (name,)).fetchone()
    if row:
        return instructions(name, row["token"])
    require(ctx.db.execute("SELECT COUNT(*) FROM org_domains").fetchone()[0] < 100, "Remove an unused domain first.", 409)
    token = secrets.token_urlsafe(24)
    ctx.db.execute("INSERT INTO org_domains(name,token,added) VALUES (?,?,?)", (name, token, ctx.now))
    ctx.log("domain added", name)
    return instructions(name, token)


def domain_verify(ctx):
    require(ctx.owner)
    name = domain_name(ctx.body.get("domain"))
    row = ctx.db.execute("SELECT token FROM org_domains WHERE name=?", (name,)).fetchone()
    require(row, "Add the domain first.", 404)
    ws, uid, token = ctx.ws, ctx.uid, row["token"]
    expected = instructions(name, token)

    def work():
        found = False
        try:
            records = ws.org_domains.resolve(expected["record"]) or []
            found = expected["value"] in (r.strip() for r in records)
        except Exception:  # A resolver failure leaves the web proof to try.
            found = False
        if not found:
            try:
                content = ws.org_domains.fetch(expected["url"])
                found = len(content) <= 1024 and expected["value"] in content.decode("utf-8", "replace").split()
            except (OSError, ValueError):
                found = False
        with ws.lock, ws.db:
            current = ws.db.execute("SELECT token FROM org_domains WHERE name=?", (name,)).fetchone()
            if current and current["token"] == token:
                ws.db.execute("UPDATE org_domains SET verified=?,checked=? WHERE name=?",
                              (int(found), int(ws.clock()), name))
                ws.log(uid, "domain verified" if found else "domain check failed", name)
        return {"verified": found}
    return work


def domain_list(ctx):
    require(ctx.workspace_admin)
    return {"domains": [dict(r, verified=bool(r["verified"])) for r in ctx.db.execute(
        "SELECT name,verified,added,checked FROM org_domains ORDER BY name")]}


def domain_remove(ctx):
    require(ctx.owner)
    name = domain_name(ctx.body.get("domain"))
    require(ctx.db.execute("DELETE FROM org_domains WHERE name=?", (name,)).rowcount, "Domain not found.", 404)
    ctx.log("domain removed", name)
    return {}


def ldap_bind(ctx):
    """Link an existing local member to a directory account found by username."""
    d = ctx.ws.ldap
    require(d.enabled, "Directory sign-in unavailable.", 404)
    require(ctx.owner)
    uid = integer(ctx.body.get("member"))
    username = ctx.body.get("username")
    require(uid in ctx.members, "Member not found.", 404)
    require(isinstance(username, str) and 0 < len(username) <= 128 and username.isprintable(),
            "Enter a directory username.", 400)
    require(not ctx.db.execute("SELECT 1 FROM identities WHERE uid=?", (uid,)).fetchone(),
            "This member already has a linked identity.", 409)
    ws, actor = ctx.ws, ctx.uid

    def work():
        try:
            found = d.lookup(username)
        except Error:
            raise
        except Exception as exc:  # Directory clients raise many socket, TLS and protocol errors.
            raise Error("Directory unavailable.", 503) from exc
        require(found, "No single directory account matches that username.", 404)
        with ws.lock, ws.db:
            require(not ws.db.execute("SELECT 1 FROM identities WHERE uid=? OR (issuer=? AND sub=?)",
                                      (uid, d.issuer, found.sub)).fetchone(),
                    "This member or directory account is already linked.", 409)
            ws.db.execute("INSERT INTO identities VALUES (?,?,?,0)", (uid, d.issuer, found.sub))
            ws.log(actor, "LDAP linked", str(uid))
        return {"mapped": found.mapping is not None}
    return work


def ldap_unbind(ctx):
    d = ctx.ws.ldap
    require(d.enabled and ctx.owner)
    uid = integer(ctx.body.get("member"))
    require(ctx.db.execute("DELETE FROM identities WHERE uid=? AND issuer=? AND managed=0",
                           (uid, d.issuer)).rowcount, "No linked local account.", 404)
    # Whoever had that account is signed in with it, perhaps for a long time and on several computers.
    ctx.ws.invalidate(uid)
    ctx.log("LDAP removed", str(uid))
    return {}


def claimed(provider, claims):
    """The role and group of the first mapped value in the provider's group claim."""
    values = claims.get(provider.claim)
    values = [values] if isinstance(values, str) else values if isinstance(values, list) else []
    have = {v for v in values[:1000] if isinstance(v, str)}
    return next(((role, team) for group, role, team in provider.groups if group in have), None)


def federated(ws, provider, claims, now):
    """The (id, name) of the member for a verified OpenID Connect identity, or the Error to raise
    after the transaction. Accounts that a listed provider created follow its group claim."""
    refused = Error("No active workspace account for this identity.", 403)
    row = ws.db.execute("""SELECT m.id,m.name,m.role,m.team,m.hash,m.expires,i.managed FROM identities i
        JOIN members m ON m.id=i.uid WHERE i.issuer=? AND i.sub=?""", (provider.issuer, claims["sub"])).fetchone()
    mapping = claimed(provider, claims) if provider.groups else None
    if row:
        if row["managed"] and provider.groups and row["hash"] is not None:
            if mapping is None:
                end_sign_ins(ws, row["id"], "no mapped group from " + provider.id)
                return refused
            if (row["role"], row["team"]) != mapping:
                ws.db.execute("UPDATE members SET role=?,team=? WHERE id=?", (*mapping, row["id"]))
                withdraw_shares(ws, row["id"])
                ws.log(row["id"], "OIDC updated", " · ".join(mapping))
                ws.emit("member", action="update", id=row["id"], actor=row["id"])
        if row["hash"] is None or (row["expires"] and row["expires"] <= now):
            return refused
        return row["id"], row["name"]
    # A new account needs a verified address in a domain that both the provider lists and the owner verified.
    domain = domain_of(claims.get("email"))
    confirmed = claims.get("email_verified") is True or claims.get("email_verified") == "true"
    if not (provider.jit and confirmed and domain in provider.domains and verified(ws, domain)
            and (mapping or not provider.groups)):
        return refused
    ws.check_capacity()
    role, team = mapping or ("viewer", "Directory")
    name = free_name(ws.db, claims["email"])
    uid = create_member(ws, name, role, team, "oidc", provider.issuer, claims["sub"])
    ws.log(uid, "OIDC created", f"{provider.id} · {role} · {team}")
    return uid, name


def oidc_bind(ctx):
    """Link an existing local member to the exact subject of a configured OpenID Connect provider."""
    require(ctx.owner)
    choice, sub = ctx.body.get("provider"), ctx.body.get("subject")
    provider = ctx.ws.identity.providers.get(choice) if isinstance(choice, str) else None
    require(provider, "Unknown sign-in provider.", 404)
    uid = integer(ctx.body.get("member"))
    require(uid in ctx.members, "Member not found.", 404)
    require(isinstance(sub, str) and SUBJECT.fullmatch(sub), "Enter the exact immutable subject from the provider.", 400)
    require(not ctx.db.execute("SELECT 1 FROM identities WHERE uid=?", (uid,)).fetchone(),
            "This member already has a linked identity.", 409)
    try:
        ctx.db.execute("INSERT INTO identities VALUES (?,?,?,0)", (uid, provider.issuer, sub))
    except sqlite3.IntegrityError as exc:
        raise Error("This identity is linked to another member.", 409) from exc
    ctx.log("OIDC linked", f"{uid} · {provider.id}")
    return {}


def oidc_unbind(ctx):
    require(ctx.owner)
    uid = integer(ctx.body.get("member"))
    issuers = [p.issuer for p in ctx.ws.identity.providers.values()]
    require(ctx.db.execute("""DELETE FROM identities WHERE uid=? AND managed=0
        AND issuer IN (SELECT value FROM json_each(?))""", (uid, json.dumps(issuers))).rowcount,
            "No linked local account.", 404)
    ctx.ws.invalidate(uid)
    ctx.log("OIDC removed", str(uid))
    return {}


def provisioned(ctx):
    """A directory, SAML or OpenID Connect account created on first sign-in, administered by the caller.
    SCIM accounts belong to provisioning instead."""
    uid = integer(ctx.body.get("member"))
    identity = ctx.ws.identity
    issuers = [i for i in (ctx.ws.ldap.issuer if ctx.ws.ldap.enabled else None,
                           getattr(getattr(ctx.ws, "saml", None), "entity_id", None),
                           *(p.issuer for p in identity.providers.values() if p.issuer != identity.issuer)) if i]
    row = ctx.db.execute("""SELECT m.id,m.hash,m.role,m.team,i.issuer FROM identities i JOIN members m ON m.id=i.uid
        WHERE i.uid=? AND i.managed=1 AND i.issuer IN (SELECT value FROM json_each(?))""",
        (uid, json.dumps(issuers))).fetchone()
    require(row, "Not a directory account.", 404)
    require(ctx.admin and ctx.ws.manages(ctx.me, dict(row)))
    return row


def disable(ctx):
    row = provisioned(ctx)
    require(row["hash"] is not None, "Already disabled.", 409)
    ctx.ws.withdraw(row["id"], ctx.uid)
    ctx.db.execute("UPDATE members SET hash=NULL WHERE id=?", (row["id"],))
    ctx.log("directory account disabled", str(row["id"]))
    # As after a revoke, features drop what they keep for the account. directory-enable does not restore it.
    ctx.ws.emit("member", action="revoke", id=row["id"], actor=ctx.uid)
    return {}


def enable(ctx):
    row = provisioned(ctx)
    require(row["hash"] is None, "Already enabled.", 409)
    ctx.ws.check_capacity()
    oidc = {p.issuer for p in ctx.ws.identity.providers.values()}
    marker = "ldap" if row["issuer"].startswith("ldap:") else "oidc" if row["issuer"] in oidc else "saml"
    ctx.db.execute("UPDATE members SET hash=? WHERE id=?", (marker + str(row["id"]), row["id"]))
    ctx.log("directory account enabled", str(row["id"]))
    return {}


def directory(ctx):
    info = {}
    if ctx.ws.ldap.enabled:
        info["ldap"] = True
    if ctx.workspace_admin:
        names = [r[0] for r in ctx.db.execute("SELECT name FROM org_domains WHERE verified=1 ORDER BY name")]
        if names:
            info["domains"] = names
    return info or None


ACTIONS = {"domain-add": domain_add, "domain-verify": domain_verify, "domain-list": domain_list,
           "domain-remove": domain_remove, "ldap-bind": ldap_bind, "ldap-unbind": ldap_unbind,
           "directory-disable": disable, "directory-enable": enable, "oidc-bind": oidc_bind,
           "oidc-unbind": oidc_unbind}
ROUTES = {("POST", "/ldap/login"): login}
