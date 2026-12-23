"""Optional OpenID Connect sign-in for one or more issuers, and SCIM 2.0 provisioning."""
import base64
import hashlib
import hmac
import html
import json
import re
import secrets
import socket
import sqlite3
import ssl
import threading
from contextlib import contextmanager
from functools import partial
from http.client import HTTPConnection, HTTPSConnection
from http.cookies import SimpleCookie, CookieError
from pathlib import Path
from types import SimpleNamespace
from urllib.parse import parse_qs, urlencode, urlsplit
from urllib.request import Request, build_opener, HTTPHandler, HTTPRedirectHandler, HTTPSHandler


class Error(Exception):
    def __init__(self, message, status=400):
        super().__init__(message)
        self.status = status


def require(condition, message="Access denied.", status=403):
    if not condition:
        raise Error(message, status)


def https(url, origin=False):
    u = urlsplit(url)
    return (u.scheme == "https" and u.hostname and not u.username and not u.password
            and not u.query and not u.fragment and (not origin or not u.path)
            and all(32 < ord(c) < 127 for c in url) and "\\" not in url)


def subject(value):
    require(isinstance(value, str) and re.fullmatch(r"[\x21-\x7e]{1,255}", value),
            "Set externalId to the exact immutable OIDC subject.", 400)
    return value


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


LATE = "The other service took too long."


class Deadline:
    """A total time limit for one outbound exchange. Socket timeouts apply to each receive, so a server
    that sends a byte every few seconds could otherwise hold a call, and the background work behind it,
    forever. When the time is up, a timer shuts the watched connections down to end any blocked I/O.
    The time runs from creation. Use it as a context manager or call close() at the end."""

    def __init__(self, seconds):
        self.lock, self.copies, self.expired = threading.Lock(), [], False
        self.timer = threading.Timer(seconds, self.expire)
        self.timer.daemon = True
        self.timer.start()

    def watch(self, sock):
        # A duplicate stays valid when TLS wraps the socket, and the timer can never shut down
        # a descriptor number that the system has given to another connection in the meantime.
        with self.lock:
            if self.expired:
                sock.close()
                raise TimeoutError(LATE)
            self.copies.append(sock.dup())
        return sock

    def expire(self):
        with self.lock:
            self.expired = True
            for copy in self.copies:
                try:
                    copy.shutdown(socket.SHUT_RDWR)
                except OSError:  # The peer closed it already.
                    pass

    def close(self):
        self.timer.cancel()
        with self.lock:
            for copy in self.copies:
                copy.close()
            self.copies = []

    def __enter__(self):
        return self

    def __exit__(self, kind, error, trace):
        self.close()
        # A cut connection fails in many ways, such as an incomplete read or an unexpected close.
        if self.expired and isinstance(error, Exception) and not isinstance(error, TimeoutError):
            raise TimeoutError(LATE) from error


class Watched(HTTPHandler, HTTPSHandler):
    """HTTP and HTTPS connections that a Deadline watches from the TCP connect on, so a slow
    TLS handshake, proxy tunnel or status line counts as well."""

    def __init__(self, deadline):
        super().__init__()
        self.deadline = deadline

    def connection(self, kind, *args, **kwargs):
        made = kind(*args, **kwargs)
        made._create_connection = lambda *address: self.deadline.watch(socket.create_connection(*address))
        return made

    def http_open(self, req):
        return self.do_open(partial(self.connection, HTTPConnection), req)

    def https_open(self, req):
        return self.do_open(partial(self.connection, HTTPSConnection), req, context=self._context)


@contextmanager
def opened(request, timeout, total, *handlers):
    """Opens request without redirects. timeout limits each connect and receive, total the whole exchange
    until the with block ends."""
    with Deadline(total) as deadline:
        with build_opener(NoRedirect(), *handlers, Watched(deadline)).open(request, timeout=timeout) as response:
            yield response
        if deadline.expired:  # A cut connection can end like a complete reply.
            raise TimeoutError(LATE)


def ldap_tls(ldap3, ca, host):
    """ldap3 TLS settings for directory sign-in and the vault. ldap3 checks the server's name itself,
    and from Python 3.12 only DNS names, so a directory reached by its IP address always failed.
    The standard library verifies the certificate and the name or address during the handshake."""
    class Verified(ldap3.Tls):
        def wrap_socket(self, connection, do_handshake=False):
            context = ssl.create_default_context(cafile=ca)
            connection.socket = context.wrap_socket(connection.socket, server_hostname=host,
                                                    do_handshake_on_connect=do_handshake)
    return Verified(validate=ssl.CERT_REQUIRED, ca_certs_file=ca, sni=host)


def fetch(url, fields=None):
    request = Request(url, urlencode(fields).encode() if fields else None, {"Accept": "application/json"})
    with opened(request, 4, 10) as response:
        content = response.read(262145)
        if len(content) > 262144:
            raise ValueError()
        return json.loads(content)


def b64(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode()


SLUG = re.compile(r"[a-z0-9][a-z0-9-]{0,31}")
TEAM = re.compile(r"[\w .@()+-]{1,48}")
HOST = re.compile(r"[A-Za-z0-9.-]{1,253}(?::\d{1,5})?")
DOMAIN = re.compile(r"(?=.{4,253}$)(?:[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?\.)+(?:[a-z]{2,63}|xn--[a-z0-9-]{1,59})")
EMAIL = re.compile(r"[^@\s]{1,64}@([^@\s]{1,253})")
TOKEN = re.compile(r"[\x21-\x7e]{1,255}")
FIELDS = {"id", "name", "issuer", "client", "secretEnv", "authorize", "token", "jwks", "scopes", "domains",
          "groupClaim", "groups", "jit", "scim"}
EXPIRED = "Invalid or expired browser sign-in. Start again."


def domain_of(email):
    """The lowercase ASCII domain of an email address, or an empty string."""
    found = EMAIL.fullmatch(email) if isinstance(email, str) and len(email) <= 254 else None
    try:
        return found[1].rstrip(".").encode("idna").decode("ascii").lower() if found else ""
    except UnicodeError:
        return ""


def accounts():
    # directory.py builds on this module, so it is imported on first use.
    if __package__:
        from . import directory
    else:
        import directory
    return directory


def attribute(label, kind="string", required=False, unique="none", case=False, mutability="readWrite",
              multi=False, **more):
    """A SCIM schema attribute (RFC 7643 section 7)."""
    return dict(name=label, type=kind, multiValued=multi, required=required, caseExact=case,
                mutability=mutability, returned="default", uniqueness=unique, **more)


def setting(condition, ident, what):
    require(condition, f"Check {what} of OpenID Connect provider {ident} in FLUX_OIDC_PROVIDERS.")


def load(config, origin, legacy):
    """Further issuers from the JSON file named by FLUX_OIDC_PROVIDERS, checked field by field."""
    path = config.get("FLUX_OIDC_PROVIDERS", "")
    if not path:
        return []
    try:
        data = Path(path).read_bytes()
        items = json.loads(data) if len(data) <= 65536 else None
    except (OSError, ValueError) as exc:
        raise Error("FLUX_OIDC_PROVIDERS must name a readable JSON file.") from exc
    require(isinstance(items, list) and 0 < len(items) <= 20, "List 1–20 providers in the FLUX_OIDC_PROVIDERS file.")
    require(https(origin, True), "Set FLUX_PUBLIC_ORIGIN to the workspace's HTTPS origin for OpenID Connect.")
    found, issuers, domains = [], {legacy} - {""}, set()
    for item in items:
        require(isinstance(item, dict) and isinstance(item.get("id"), str) and SLUG.fullmatch(item["id"])
                and item["id"] != "default" and item["id"] not in [p.id for p in found],
                "Give each OpenID Connect provider a unique id of 1–32 lowercase letters, digits or hyphens.")
        ident, get = item["id"], item.get
        setting(set(item) <= FIELDS, ident, "the field names")
        setting(isinstance(get("issuer"), str) and https(item["issuer"]) and item["issuer"] not in issuers, ident,
                "the issuer, which must be a unique HTTPS URL")
        setting(all(isinstance(get(k), str) and https(item[k]) and HOST.fullmatch(urlsplit(item[k]).netloc)
                    for k in ("authorize", "token", "jwks")), ident, "the HTTPS endpoints")
        setting(isinstance(get("client"), str) and TOKEN.fullmatch(item["client"]), ident, "the client id")
        variable = get("secretEnv")
        setting(isinstance(variable, str) and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,63}", variable)
                and config.get(variable), ident, "secretEnv, the variable that holds the client secret")
        label = get("name", ident)
        setting(isinstance(label, str) and TEAM.fullmatch(label) and label.strip() == label, ident, "the name")
        scopes = get("scopes", [])
        setting(isinstance(scopes, list) and len(scopes) <= 10 and all(
            isinstance(s, str) and re.fullmatch(r"[\x21\x23-\x5b\x5d-\x7e]{1,64}", s) for s in scopes), ident, "scopes")
        names = get("domains", [])
        setting(isinstance(names, list) and len(names) <= 50 and len(set(names)) == len(names)
                and all(isinstance(d, str) and DOMAIN.fullmatch(d) for d in names) and not domains & set(names),
                ident, "the email domains, which must be lowercase and belong to one provider")
        claim, mapping = get("groupClaim", "groups"), get("groups", {})
        setting(isinstance(claim, str) and re.fullmatch(r"[\x21-\x7e]{1,128}", claim), ident, "groupClaim")
        # Like LDAP groups, a claim grants member or viewer access only. Administrators stay local.
        setting(isinstance(mapping, dict) and len(mapping) <= 100 and all(
            isinstance(g, str) and 0 < len(g) <= 256 and g.isprintable() and isinstance(r, dict)
            and set(r) == {"role", "team"} and r["role"] in ("member", "viewer") and isinstance(r["team"], str)
            and TEAM.fullmatch(r["team"]) and r["team"].strip() == r["team"] for g, r in mapping.items()),
            ident, "the group mapping")
        jit, scim = get("jit", False), get("scim", False)
        setting(type(jit) is bool and (not jit or names), ident, "jit, which needs email domains")
        setting(type(scim) is bool and (not scim or not (legacy or jit or mapping or any(p.scim for p in found))),
                ident, "scim, which one provider without jit or groups may set when FLUX_OIDC_ISSUER is unset")
        issuers.add(item["issuer"])
        domains.update(names)
        found.append(SimpleNamespace(
            id=ident, name=label, issuer=item["issuer"], client=item["client"], secret=config[variable],
            auth=item["authorize"], token=item["token"], jwks=item["jwks"], redirect=f"{origin}/sso/{ident}/callback",
            scope=" ".join(dict.fromkeys(["openid", *(["email"] if jit else []), *scopes])),
            domains=frozenset(names), claim=claim, groups=[(g, r["role"], r["team"]) for g, r in mapping.items()],
            jit=jit, scim=scim))
    return found


class Identity:
    def __init__(self, ws, config, request=fetch):
        self.ws, self.request = ws, request
        self.pending, self.tickets, self.providers = {}, {}, {}
        self.issuer = config.get("FLUX_OIDC_ISSUER", "")
        self.scim = config.get("FLUX_SCIM_TOKEN", "")
        self.origin = config.get("FLUX_PUBLIC_ORIGIN", "").rstrip("/")
        self.client = config.get("FLUX_OIDC_CLIENT", "")
        self.secret = config.get("FLUX_OIDC_SECRET", "")
        if self.issuer:
            require(https(self.issuer) and https(self.origin, True) and self.client and self.secret,
                    "Check the OIDC issuer, origin and client credentials.")
            self.redirect = self.origin + "/sso/callback"
            self.auth, self.token, self.jwks = [config.get("FLUX_OIDC_" + k, "") for k in ("AUTHORIZE","TOKEN","JWKS")]
            require(all(https(url) for url in (self.auth, self.token, self.jwks)), "Set HTTPS OIDC endpoints.")
            self.providers["default"] = SimpleNamespace(
                id="default", name="Single sign-on", issuer=self.issuer, client=self.client, secret=self.secret,
                auth=self.auth, token=self.token, jwks=self.jwks, redirect=self.redirect, scope="openid",
                domains=frozenset(), claim=None, groups=[], jit=False, scim=True)
        listed = load(config, self.origin, self.issuer)
        self.listed = bool(listed)
        for provider in listed:
            self.providers[provider.id] = provider
            if provider.scim:
                self.issuer = provider.issuer
        # SCIM provisions the accounts of exactly one issuer: FLUX_OIDC_ISSUER or the listed provider marked scim.
        if self.scim:
            require(re.fullmatch(r"[\w-]{43,128}", self.scim, flags=re.ASCII) and self.issuer,
                    "SCIM requires an issuer and an independent provisioning token.")
        self.groups = config.get("FLUX_SCIM_GROUPS", "0") == "1"
        require(not self.groups or self.scim, "FLUX_SCIM_GROUPS needs FLUX_SCIM_TOKEN.")

    def clear(self, uid):
        self.tickets = {k:v for k,v in self.tickets.items() if v[0] != uid}

    def ticket(self, uid, now):
        self.tickets = {k:v for k,v in self.tickets.items() if v[1] > now}
        require(len(self.tickets) < 1024, "Try later.", 429)
        key = secrets.token_urlsafe(32)
        self.tickets[hashlib.sha256(key.encode()).hexdigest()] = (uid, now + 90)
        return key

    def exchange(self, provider, code, verifier, nonce):
        import jwt
        response = self.request(provider.token, dict(grant_type="authorization_code", code=code,
                                redirect_uri=provider.redirect, client_id=provider.client,
                                client_secret=provider.secret, code_verifier=verifier))
        token = response["id_token"]
        header = jwt.get_unverified_header(token)
        require(header["alg"] == "RS256" and bool(header["kid"]) and not header.get("crit"))
        keys = [k for k in self.request(provider.jwks)["keys"] if k.get("kid") == header["kid"]
                and k.get("use","sig") == "sig" and k.get("alg","RS256") == "RS256" and k.get("kty") == "RSA"]
        require(len(keys) == 1)
        key = jwt.PyJWK.from_dict(keys[0], algorithm="RS256").key
        require(key.key_size >= 2048)
        claims = jwt.decode(token, key, algorithms=["RS256"], issuer=provider.issuer, audience=provider.client,
                            options={"require":["sub","exp","iat","iss","aud","nonce"]})
        require(claims["nonce"] == nonce and claims.get("azp", provider.client) == provider.client)
        require(claims["aud"] in (provider.client, [provider.client]))
        subject(claims["sub"])
        return claims

    def saml(self):
        settings = getattr(self.ws, "saml", None)
        return bool(settings and settings.enabled)

    def route(self, email):
        """The provider for this address, if it lists the domain and the workspace verified it."""
        domain = domain_of(email)
        provider = next((p for p in self.providers.values() if domain and domain in p.domains), None)
        if provider:
            with self.ws.lock:
                if self.ws.db.execute("SELECT 1 FROM org_domains WHERE name=? AND verified=1", (domain,)).fetchone():
                    return provider
        return None

    def chooser(self, notice=""):
        links = [(f"/sso/start?provider={p.id}", p.name) for p in self.providers.values()]
        if self.saml():
            links.append(("/saml/start", "SAML single sign-on"))
        form = ("<form method=get action='/sso/start'><label for=email>Work email</label> <input id=email name=email"
                " type=email maxlength=254 required autocomplete=email> <button>Continue</button></form>"
                if any(p.domains for p in self.providers.values()) else "")
        page = ("<!doctype html><meta charset=utf-8><title>FluxDesk sign-in</title><main><h1>FluxDesk</h1>"
                + (f"<p role=status>{html.escape(notice)}</p>" if notice else "") + form
                + "<p>Choose how your organization signs in.</p><ul>"
                + "".join(f"<li><a href='{href}'>{html.escape(name)}</a></li>" for href, name in links) + "</ul></main>")
        # Some browsers apply form-action to the redirect after a submission, so list each provider's origin.
        hosts = sorted({"https://" + urlsplit(p.auth).netloc for p in self.providers.values()
                        if HOST.fullmatch(urlsplit(p.auth).netloc)})
        policy = ("default-src 'none'; style-src 'self'; img-src 'self'; font-src 'self'; frame-ancestors 'none'; base-uri 'none'; "
                  "form-action 'self' " + " ".join(hosts))
        return 200, [("Content-Security-Policy", policy.strip())], page.encode()

    def browser(self, env):
        require(self.providers and env["REQUEST_METHOD"] == "GET", "Single sign-on unavailable.", 404)
        path = env["PATH_INFO"]
        if path == "/sso/start":
            return self.start(env)
        # Each provider answers at its own callback, so a code or state can never reach another issuer (RFC 9700).
        found = re.fullmatch(r"/sso/(?:([a-z0-9][a-z0-9-]{0,31})/)?callback", path)
        provider = self.providers.get(found[1] or "default") if found else None
        require(provider and provider.redirect == self.origin + path, "Unknown route.", 404)
        return self.callback(provider, env)

    def start(self, env):
        try:
            args = parse_qs(env.get("QUERY_STRING",""), max_num_fields=4)
        except ValueError as exc:
            raise Error("Invalid sign-in request.", 400) from exc
        choice, email = args.get("provider", [None])[-1], args.get("email", [None])[-1]
        hint = {}
        if choice is not None:
            provider = self.providers.get(choice)
            require(provider, "Unknown sign-in provider.", 404)
        elif email is not None:
            provider = self.route(email)
            if provider is None:
                return self.chooser("No sign-in is set up for that email domain. Choose your organization.")
            hint = {"login_hint": email}
        elif len(self.providers) == 1 and not (self.listed and self.saml()):
            provider, = self.providers.values()
        else:
            return self.chooser()
        cookie = "__Host-FluxLogin"
        state, session, nonce, verifier = [secrets.token_urlsafe(32) for _ in range(4)]
        now, client = int(self.ws.clock()), env.get("REMOTE_ADDR") or "unknown"
        with self.ws.lock:
            self.pending = {k:v for k,v in self.pending.items() if v[0] > now}
            # Anyone may start a sign-in, so one address gets a small share and cannot lock everyone else out.
            require(len(self.pending) < 512 and sum(v[-1] == client for v in self.pending.values()) < 32, "Try later.", 429)
            self.pending[state] = (now + 300, session, nonce, verifier, provider.id, client)
        params = dict(response_type="code", scope=provider.scope, client_id=provider.client,
                      redirect_uri=provider.redirect, state=state, nonce=nonce, code_challenge_method="S256",
                      code_challenge=b64(hashlib.sha256(verifier.encode()).digest()), **hint)
        return 302, [("Location", provider.auth + "?" + urlencode(params)),
                     ("Set-Cookie", cookie + "=" + session + "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=300")], b""

    def callback(self, provider, env):
        cookie = "__Host-FluxLogin"
        suffix = "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age="
        now = int(self.ws.clock())
        try:
            args = parse_qs(env.get("QUERY_STRING",""), max_num_fields=12)
            state, = args["state"]
            code, = args["code"]
            session = SimpleCookie(env.get("HTTP_COOKIE",""))[cookie].value
            require(len(code) <= 4096 and args.get("iss", [provider.issuer]) == [provider.issuer])
            with self.ws.lock:
                expires, expected, nonce, verifier, chosen, _ = self.pending[state]
                if chosen != provider.id:
                    del self.pending[state]  # Answered at another issuer's callback: a mix-up. Spend the state.
                require(chosen == provider.id and expires > now and hmac.compare_digest(session, expected))
                del self.pending[state]
        except (ValueError, CookieError, KeyError, TypeError) as exc:
            raise Error(EXPIRED, 401) from exc
        try:
            claims = self.exchange(provider, code, verifier, nonce)
        except ImportError as exc:
            raise Error("Install the server's OIDC dependencies.", 503) from exc
        except Exception as exc:
            raise Error("Identity verification failed. Start again.", 401) from exc
        with self.ws.lock, self.ws.db:
            now = int(self.ws.clock())
            # A refusal is raised after the commit so that ending a withdrawn account's sign-ins sticks.
            member = accounts().federated(self.ws, provider, claims, now)
            if not isinstance(member, Error):
                key = self.ticket(member[0], now)
                self.ws.log(member[0], "verified SSO", "browser" + ("" if provider.id == "default" else " · " + provider.id))
        if isinstance(member, Error):
            raise member
        page = ("<!doctype html><meta charset=utf-8><title>FluxDesk sign-in</title>"
                "<main><h1>FluxDesk</h1><p>Verified as <strong>" + html.escape(member[1]) +
                "</strong>. Paste this single-use key into the workspace key field within 90 seconds.</p>"
                "<input readonly size=46 aria-label='Single-use key' value='" + key + "'>"
                "<p>Never share this key. Close this tab after signing in.</p></main>")
        return 200, [("Set-Cookie", cookie + "=" + suffix + "0")], page.encode()

    USER = "urn:ietf:params:scim:schemas:core:2.0:User"
    GROUP = "urn:ietf:params:scim:schemas:core:2.0:Group"
    CORE = "urn:ietf:params:scim:schemas:core:2.0:"
    BASE = "urn:ietf:params:scim:api:messages:2.0:"
    SQL = """SELECT uid,name,sub,hash FROM identities JOIN members ON id=uid WHERE managed=1 AND issuer=?"""
    TEAMS = "SELECT id,name,external FROM scim_groups"

    def resource(self, row):
        return dict(schemas=[self.USER], id=str(row["uid"]), externalId=row["sub"], userName=row["name"],
                    active=row["hash"] is not None, meta=dict(resourceType="User",
                    location=self.origin + "/scim/v2/Users/" + str(row["uid"])))

    def scim_request(self, env):
        require(self.scim, "Provisioning disabled.", 404)
        auth = env.get("HTTP_AUTHORIZATION","")
        require(auth.isascii() and hmac.compare_digest(auth, "Bearer " + self.scim), "Unauthorized.", 401)
        method = env["REQUEST_METHOD"]
        path = re.fullmatch(r"/scim/v2/(Users|Groups|ServiceProviderConfig|ResourceTypes|Schemas)(?:/([\w:.-]{1,96}))?/?",
                            env["PATH_INFO"])
        require(path and (path[1] != "Groups" or self.groups), "Resource not found.", 404)
        if path[1] not in ("Users", "Groups"):
            require(method == "GET", "Method not allowed.", 405)
            return self.discovery(path[1], path[2])
        require(not path[2] or re.fullmatch(r"[1-9][0-9]{0,8}", path[2]), "Resource not found.", 404)
        uid = int(path[2]) if path[2] else None
        obj = {}
        if method in ("POST","PUT","PATCH"):
            # A group replacement lists every member, up to the seat limit of 1000.
            limit = 262144 if path[1] == "Groups" else 32768
            length = env.get("CONTENT_LENGTH","")
            require(length.isdigit() and len(length) <= 6 and int(length) <= limit, "Request too large.", 413)
            require(env.get("CONTENT_TYPE","").split(";")[0] in ("application/json","application/scim+json"),
                    "SCIM JSON required.", 415)
            obj = json.loads(env["wsgi.input"].read(int(length)))
            require(isinstance(obj,dict), "Expected an object.", 400)
        with self.ws.lock, self.ws.db:
            try:
                if path[1] == "Groups":
                    return self.group(method, uid, obj, env.get("QUERY_STRING",""))
                return self.provision(method, uid, obj, env.get("QUERY_STRING",""))
            except sqlite3.IntegrityError as exc:
                raise Error("Account or identity already exists.", 409) from exc

    def provision(self, method, uid, obj, query):
        db = self.ws.db
        row = db.execute(self.SQL + " AND uid=?", (self.issuer, uid)).fetchone() if uid else None
        require(not uid or row, "User not found.", 404)
        if method == "GET":
            if row:
                return 200, self.resource(row)
            args = parse_qs(query, max_num_fields=10)
            start = max(1, min(int(args.get("startIndex",["1"])[0]), 2147483647))
            count = min(200, max(0, int(args.get("count",["100"])[0])))
            sql, values = self.SQL, [self.issuer]
            if "filter" in args:
                match = re.fullmatch(r'(userName|externalId|id) +eq +"([^"\\]{1,255})"', args["filter"][0], re.I)
                require(match, "Unsupported filter.", 400)
                sql += " AND " + dict(username="name", externalid="sub", id="uid")[match[1].lower()] + "=?"
                values.append(match[2])
            total = db.execute("SELECT COUNT(*) FROM (" + sql + ")", values).fetchone()[0]
            users = [self.resource(r) for r in db.execute(sql + " ORDER BY uid LIMIT ? OFFSET ?", values+[count,start-1])]
            return 200, dict(schemas=[self.BASE+"ListResponse"], totalResults=total,
                             startIndex=start, itemsPerPage=len(users), Resources=users)
        if method == "DELETE" and row:
            db.execute("DELETE FROM identities WHERE uid=?", (uid,))
            db.execute("DELETE FROM scim_members WHERE uid=?", (uid,))
            db.execute("UPDATE members SET hash=NULL, name=? WHERE id=?", ("[removed] "+str(uid),uid))
            self.ws.withdraw(uid, uid)
            self.ws.log(uid, "SCIM deleted", str(uid))
            # Features drop what they keep for the account, as after a revoke. Deactivation did so already.
            if row["hash"] is not None:
                self.ws.emit("member", action="revoke", id=uid, actor=uid)
            return 204, {}
        require((method == "POST" and not uid) or (uid and method in ("PUT","PATCH")), "Method not allowed.", 405)
        if method == "PATCH":
            ops = obj.get("Operations")
            require(isinstance(ops,list) and 1 <= len(ops) <= 32, "Invalid operations.", 400)
            obj = {}
            for op in ops:
                require(isinstance(op,dict) and str(op.get("op")).lower() in ("replace","add"),
                        "Use add or replace.", 400)
                fields = {str(op["path"]):op.get("value")} if "path" in op else op.get("value")
                require(isinstance(fields,dict), "Invalid operation.", 400)
                for k,v in fields.items():
                    key = {"username":"userName","active":"active","externalid":"externalId"}.get(k.lower())
                    require(key, "Unsupported attribute.", 400)
                    obj[key] = v
        require(not any(k.lower() in ("password","roles","groups","entitlements") for k in obj),
                "Privileges are managed locally.", 400)
        name = obj.get("userName", row["name"] if row else None)
        require(isinstance(name,str) and re.fullmatch(r"[\w.@()+-]{1,48}", name), "Invalid userName.", 400)
        sub = subject(obj.get("externalId", row["sub"] if row else None))
        require(not row or sub == row["sub"], "Immutable externalId.", 400)
        active = obj.get("active", row["hash"] is not None if row else True)
        if isinstance(active, str) and active.lower() in ("true","false"):
            active = active.lower() == "true"
        require(type(active) is bool, "Invalid active flag.", 400)
        if active and (not row or row["hash"] is None):
            self.ws.check_capacity()
        marker = "oidc" if active else None
        if not row:
            uid = db.execute("""INSERT INTO members(name,role,team,expires,hash) VALUES (?,'viewer','Directory',0,NULL)""",
                             (name,)).lastrowid
            db.execute("INSERT INTO identities VALUES (?,?,?,1)", (uid,self.issuer,sub))
        if row and row["hash"] is None and active:
            db.execute("UPDATE members SET role='viewer',team='Directory',expires=0 WHERE id=?", (uid,))
        db.execute("UPDATE members SET name=?,hash=? WHERE id=?", (name,marker+str(uid) if active else None,uid))
        if row and (not active or name != row["name"]):
            self.ws.withdraw(uid, uid)
        self.ws.log(uid, "SCIM "+method, "active" if active else "disabled")
        if row and row["hash"] is not None and not active:
            self.ws.emit("member", action="revoke", id=uid, actor=uid)
        if self.groups and row and row["hash"] is None and active:
            self.regroup([uid])
        return (200 if row else 201), self.resource(db.execute(self.SQL + " AND uid=?", (self.issuer,uid)).fetchone())

    # SCIM Groups map onto workspace groups. A provisioned user takes the name of its oldest SCIM group as
    # its workspace group, or Directory without one. Members are users of the SCIM collection only.

    def members_of(self, gid):
        return self.ws.db.execute("""SELECT s.uid,m.name FROM scim_members s JOIN members m ON m.id=s.uid
            JOIN identities i ON i.uid=s.uid WHERE s.gid=? AND i.managed=1 AND i.issuer=? ORDER BY s.uid""",
            (gid, self.issuer)).fetchall()

    def team(self, row, members=True):
        item = dict(schemas=[self.GROUP], id=str(row["id"]), displayName=row["name"],
                    meta=dict(resourceType="Group", location=self.origin + "/scim/v2/Groups/" + str(row["id"])))
        if row["external"]:
            item["externalId"] = row["external"]
        if members:
            item["members"] = [{"value": str(r["uid"]), "display": r["name"], "type": "User",
                                "$ref": self.origin + "/scim/v2/Users/" + str(r["uid"])} for r in self.members_of(row["id"])]
        return item

    def regroup(self, uids):
        ws = self.ws
        for uid in sorted(uids):
            row = ws.db.execute("""SELECT m.team,(SELECT g.name FROM scim_members s JOIN scim_groups g ON g.id=s.gid
                WHERE s.uid=m.id ORDER BY g.id LIMIT 1) AS oldest FROM members m JOIN identities i ON i.uid=m.id
                WHERE m.id=? AND i.managed=1 AND i.issuer=?""", (uid, self.issuer)).fetchone()
            if row and row["team"] != (row["oldest"] or "Directory"):
                team = row["oldest"] or "Directory"
                ws.db.execute("UPDATE members SET team=? WHERE id=?", (team, uid))
                for sid, share in list(ws.active.items()):
                    if uid in (share["host"], share["viewer"]):
                        ws.remove(sid, uid, "withdrawn")
                ws.log(uid, "SCIM group assigned", team)
                ws.emit("member", action="update", id=uid, actor=uid)

    @staticmethod
    def member_ids(value):
        require(isinstance(value, list) and len(value) <= 1000, "Invalid members.", 400)
        found = set()
        for item in value:
            require(isinstance(item, dict) and isinstance(item.get("value"), str)
                    and re.fullmatch(r"[1-9][0-9]{0,8}", item["value"]) and str(item.get("type", "User")).lower() == "user",
                    "Group members must be users given by id.", 400)
            found.add(int(item["value"]))
        return found

    def patch(self, gid, obj, name, external, members):
        ops = obj.get("Operations")
        require(isinstance(ops, list) and 1 <= len(ops) <= 64, "Invalid operations.", 400)
        for op in ops:
            kind = op.get("op") if isinstance(op, dict) else None
            require(isinstance(kind, str) and kind.lower() in ("add", "remove", "replace"), "Use add, remove or replace.", 400)
            kind, path, value = kind.lower(), op.get("path"), op.get("value")
            if path is None:
                require(kind != "remove" and isinstance(value, dict), "Invalid operation.", 400)
                fields = value
            else:
                require(isinstance(path, str) and len(path) <= 128, "Invalid path.", 400)
                one = re.fullmatch(r'members\[value eq "([1-9][0-9]{0,8})"\]', path, re.I)
                if one:
                    require(kind == "remove", "Invalid operation.", 400)
                    members = members - {int(one[1])}
                    continue
                fields = {path: value}
            for key, value in fields.items():
                key = str(key).lower()
                if key == "members":
                    if kind == "remove" and value is None:
                        members = set()
                    elif kind == "replace":
                        members = self.member_ids(value)
                    else:
                        members = members | self.member_ids(value) if kind == "add" else members - self.member_ids(value)
                elif key == "displayname" and kind != "remove":
                    name = value
                elif key == "externalid":
                    external = None if kind == "remove" else value
                elif key == "id" and kind != "remove":
                    require(value == str(gid), "Immutable id.", 400)
                else:
                    raise Error("Unsupported attribute.", 400)
        return name, external, members

    def group(self, method, gid, obj, query):
        db = self.ws.db
        row = db.execute(self.TEAMS + " WHERE id=?", (gid,)).fetchone() if gid else None
        require(not gid or row, "Group not found.", 404)
        args = parse_qs(query, max_num_fields=10)
        full = "members" not in args.get("excludedAttributes", [""])[0].replace(" ", "").lower().split(",")
        if method == "GET":
            if row:
                return 200, self.team(row, full)
            start = max(1, min(int(args.get("startIndex",["1"])[0]), 2147483647))
            count = min(200, max(0, int(args.get("count",["100"])[0])))
            sql, values = self.TEAMS + " WHERE 1=1", []
            if "filter" in args:
                clause = r'(displayName|externalId|id|members(?:\.value)?) +eq +"([^"\\]{1,255})"'
                match = re.fullmatch(clause + "(?: +and +" + clause + ")?", args["filter"][0], re.I)
                require(match, "Unsupported filter.", 400)
                for attribute, value in ((match[1], match[2]), (match[3], match[4])):
                    if attribute:
                        sql += {"displayname": " AND name=?", "externalid": " AND external=?",
                                "id": " AND CAST(id AS TEXT)=?"}.get(attribute.lower(),
                                " AND id IN (SELECT gid FROM scim_members WHERE CAST(uid AS TEXT)=?)")
                        values.append(value)
            total = db.execute("SELECT COUNT(*) FROM (" + sql + ")", values).fetchone()[0]
            groups = [self.team(r, full) for r in db.execute(sql + " ORDER BY id LIMIT ? OFFSET ?", values+[count,start-1])]
            return 200, dict(schemas=[self.BASE+"ListResponse"], totalResults=total,
                             startIndex=start, itemsPerPage=len(groups), Resources=groups)
        current = {r["uid"] for r in self.members_of(gid)} if row else set()
        if method == "DELETE" and row:
            db.execute("DELETE FROM scim_members WHERE gid=?", (gid,))
            db.execute("DELETE FROM scim_groups WHERE id=?", (gid,))
            self.regroup(current)
            self.ws.log(0, "SCIM group deleted", f"{gid} · {row['name']}")
            return 204, {}
        require((method == "POST" and not gid) or (gid and method in ("PUT","PATCH")), "Method not allowed.", 405)
        if method == "PATCH":
            name, external, members = self.patch(gid, obj, row["name"], row["external"], set(current))
        else:
            name, external, members = obj.get("displayName"), obj.get("externalId"), self.member_ids(obj.get("members", []))
        require(isinstance(name, str) and TEAM.fullmatch(name) and name.strip() == name,
                "Use a displayName of 1–48 letters, digits, spaces or . @ ( ) + - _ characters.", 400)
        require(external is None or (isinstance(external, str) and TOKEN.fullmatch(external)), "Invalid externalId.", 400)
        added, removed = members - current, current - members
        known = {r[0] for r in db.execute("""SELECT uid FROM identities WHERE managed=1 AND issuer=?
            AND uid IN (SELECT value FROM json_each(?))""", (self.issuer, json.dumps(sorted(added))))}
        require(known == added, "Group members must be users provisioned through SCIM.", 400)
        clash = db.execute("SELECT id FROM scim_groups WHERE name=?", (name,)).fetchone()
        require(not clash or clash[0] == gid, "A group with this displayName exists.", 409)
        if row:
            db.execute("UPDATE scim_groups SET name=?,external=? WHERE id=?", (name, external, gid))
        else:
            require(db.execute("SELECT COUNT(*) FROM scim_groups").fetchone()[0] < 1000, "Remove unused groups first.", 409)
            gid = db.execute("INSERT INTO scim_groups(name,external) VALUES (?,?)", (name, external)).lastrowid
        db.executemany("INSERT OR IGNORE INTO scim_members VALUES (?,?)", [(gid, uid) for uid in sorted(added)])
        db.executemany("DELETE FROM scim_members WHERE gid=? AND uid=?", [(gid, uid) for uid in sorted(removed)])
        self.regroup(added | removed | (current if row and name != row["name"] else set()))
        self.ws.log(0, "SCIM group " + ("updated" if row else "created"),
                    f"{gid} · {name} · {len(added)} added · {len(removed)} removed")
        return (200 if row else 201), self.team(db.execute(self.TEAMS + " WHERE id=?", (gid,)).fetchone())

    def discovery(self, kind, name):
        base = self.origin + "/scim/v2/"
        if kind == "ServiceProviderConfig":
            require(not name, "Resource not found.", 404)
            return 200, dict(schemas=[self.CORE + "ServiceProviderConfig"], patch=dict(supported=True),
                             bulk=dict(supported=False, maxOperations=0, maxPayloadSize=0),
                             filter=dict(supported=True, maxResults=200), changePassword=dict(supported=False),
                             sort=dict(supported=False), etag=dict(supported=False),
                             authenticationSchemes=[dict(type="oauthbearertoken", name="OAuth Bearer Token", primary=True,
                                                         description="The workspace's SCIM provisioning token.")],
                             meta=dict(resourceType="ServiceProviderConfig", location=base + "ServiceProviderConfig"))
        types = [("User", "/Users", self.USER, "Workspace member", [
            attribute("userName", required=True, unique="server"), attribute("active", "boolean")])]
        if self.groups:
            reference = dict(mutability="immutable")
            types.append(("Group", "/Groups", self.GROUP, "Workspace group", [
                attribute("displayName", required=True, unique="server", case=True),
                attribute("members", "complex", multi=True, subAttributes=[
                    attribute("value", **reference), attribute("$ref", "reference", referenceTypes=["User"], **reference),
                    attribute("display", mutability="readOnly"), attribute("type", canonicalValues=["User"], **reference)])]))
        if kind == "ResourceTypes":
            items = [dict(schemas=[self.CORE + "ResourceType"], id=label, name=label, endpoint=endpoint,
                          description=text, schema=urn, meta=dict(resourceType="ResourceType",
                          location=base + "ResourceTypes/" + label)) for label, endpoint, urn, text, _ in types]
        else:
            items = [dict(schemas=[self.CORE + "Schema"], id=urn, name=label, description=text, attributes=fields,
                          meta=dict(resourceType="Schema", location=base + "Schemas/" + urn))
                     for label, _, urn, text, fields in types]
        if name:
            item = next((i for i in items if i["id"] == name), None)
            require(item, "Resource not found.", 404)
            return 200, item
        return 200, dict(schemas=[self.BASE + "ListResponse"], totalResults=len(items), startIndex=1,
                         itemsPerPage=len(items), Resources=items)
