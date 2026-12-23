"""OpenID Connect sign-in against two Dex instances.

Dex A is the single issuer of FLUX_OIDC_ISSUER. Dex B is a listed provider in
FLUX_OIDC_PROVIDERS with email domains, accounts on first sign-in and a
group claim. A scripted browser keeps cookies and follows redirects through
the workspace's /sso routes and Dex's password form, both over HTTPS."""
import base64
import importlib.util
import json
import ssl
import types
import urllib.error
import urllib.parse
import urllib.request

from harness import LOOPBACK, TOOLS, Browser, Skip, forms, free_port, owner_session, tool

# The bcrypt hash of "password" from Dex's own example configuration.
HASH = "$2a$10$2b2cU8CPhOTaGrs1HRQuAueS7JTT5ZHsHSzYiFPm1leZck7Mc8T4W"
PASSWORD = "password"
ADA = "08a8684b-db88-4b73-90a9-3cd1661f5466"


def subject(user_id, connector="local"):
    """Dex's sub claim: base64url of the protobuf message {1: user_id, 2: connector_id}."""
    field = lambda number, value: bytes([number << 3 | 2, len(value)]) + value.encode()
    return base64.urlsafe_b64encode(field(1, user_id) + field(2, connector)).rstrip(b"=").decode()


def user(email, user_id, groups=(), verified=True):
    return {"email": email, "hash": HASH, "username": email.split("@")[0], "userID": user_id,
            "groups": list(groups), "emailVerified": verified}


class Dex:
    def __init__(self, run, binary, name, client, secret, redirect, users):
        self.run, self.binary, self.name = run, binary, name
        self.port = free_port()
        self.issuer = f"https://{LOOPBACK}:{self.port}/dex"
        self.client, self.secret, self.redirect = client, secret, redirect
        self.context = ssl.create_default_context(cafile=str(run.authority.ca))
        self.config = run.folder / f"{name}.json"
        self.write(users)
        self.server = run.server(name, [binary, "serve", self.config], [self.port], ready=self.ready)

    def write(self, users):
        self.config.write_text(json.dumps({
            "issuer": self.issuer, "storage": {"type": "memory"},
            "web": {"https": f"{LOOPBACK}:{self.port}", "tlsCert": str(self.run.authority.server),
                    "tlsKey": str(self.run.authority.server_key)},
            "logger": {"level": "error"}, "oauth2": {"skipApprovalScreen": True, "responseTypes": ["code"]},
            "staticClients": [{"id": self.client, "name": "FluxDesk", "secret": self.secret,
                               "redirectURIs": [self.redirect]}],
            "enablePasswordDB": True, "staticPasswords": users}))

    def ready(self):
        try:
            return bool(self.discovery()["issuer"])
        except (OSError, ValueError, KeyError):
            return False

    def discovery(self):
        with urllib.request.urlopen(self.issuer + "/.well-known/openid-configuration", timeout=5,
                                    context=self.context) as response:
            return json.load(response)

    def restart(self, users):
        self.write(users)
        self.server.restart()

    def redeem(self, code, verifier):
        """A token request as a client that holds the code, to see whether PKCE binds it."""
        fields = dict(grant_type="authorization_code", code=code, redirect_uri=self.redirect, client_id=self.client,
                      client_secret=self.secret, **({"code_verifier": verifier} if verifier else {}))
        request = urllib.request.Request(self.discovery()["token_endpoint"], urllib.parse.urlencode(fields).encode())
        try:
            with urllib.request.urlopen(request, timeout=5, context=self.context) as response:
                return response.status, json.load(response)
        except urllib.error.HTTPError as error:
            with error:
                return error.code, json.load(error)


def check(run):
    binary = tool("FLUX_INTEROP_DEX", TOOLS / "bin" / "dex")
    if not binary:
        raise Skip("Dex is not built (go build -o build-tools/interop/bin/dex ./cmd/dex)")
    if importlib.util.find_spec("jwt") is None:
        raise Skip("PyJWT is missing")
    port = free_port()
    origin = f"https://{LOOPBACK}:{port}"
    staff = Dex(run, binary, "dex-staff", "fluxdesk", "staff-client-secret-for-interop",
                origin + "/sso/callback", [user("ada@corp.example", ADA, ["desk-admins"])])
    people = [user("kim@partner.example", "kim-0001", ["desk-support"]),
              user("lee@partner.example", "lee-0002", ["marketing"]),
              user("max@partner.example", "max-0003", ["desk-support"], verified=False),
              user("eve@partner.example", ADA, ["desk-all"])]  # The same subject as Ada at the other issuer.
    partner = Dex(run, binary, "dex-partner", "fluxdesk-partner", "partner-client-secret-for-interop",
                  origin + "/sso/partner/callback", people)
    run.step(f"two Dex issuers: {staff.issuer} and {partner.issuer}")
    endpoints = {}
    for dex in (staff, partner):
        found = dex.discovery()
        run.assertEqual(found["issuer"], dex.issuer)
        run.assertIn("S256", found["code_challenge_methods_supported"])
        run.assertIn("client_secret_post", found["token_endpoint_auth_methods_supported"])
        run.assertIn("RS256", found["id_token_signing_alg_values_supported"])
        endpoints[dex.name] = found

    single = {"FLUX_PUBLIC_ORIGIN": origin, "FLUX_OIDC_ISSUER": staff.issuer,
              "FLUX_OIDC_AUTHORIZE": endpoints["dex-staff"]["authorization_endpoint"],
              "FLUX_OIDC_TOKEN": endpoints["dex-staff"]["token_endpoint"],
              "FLUX_OIDC_JWKS": endpoints["dex-staff"]["jwks_uri"],
              "FLUX_OIDC_CLIENT": staff.client, "FLUX_OIDC_SECRET": staff.secret}
    front = types.SimpleNamespace(ws=run.workspace(single))
    owner = front.ws.call(front.ws.initialize("Studio", "Owner"), "login", {})["session"]
    ada = front.ws.call(owner, "issue", dict(name="Ada", role="admin", team="IT", days=0))
    run.serve(front, port)
    callbacks = lambda url: url.startswith(origin + "/sso/")

    def authorize(browser, start):
        """Opens a sign-in start page and stops at the redirect to the provider."""
        status, location, page = browser.open(start, stop_at=lambda url: "/dex/auth?" in url)
        run.assertIsNone(status, page)
        return location, dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(location).query))

    def password(browser, location, login, stop=False):
        """Signs in at Dex's password form. Returns the workspace's answer or the callback URL when stopped."""
        status, url, page = browser.open(location)
        run.assertEqual(status, 200, page)
        form = forms(page).forms[0]
        run.assertEqual(set(form["fields"]) >= {"login", "password"}, True, form)
        return browser.open(urllib.parse.urljoin(url, form["action"]), {"login": login, "password": PASSWORD},
                            stop_at=callbacks if stop else None)

    def key_of(page):
        found = forms(page).inputs.get("single-use key")
        run.assertTrue(found, page)
        return found

    run.step("single issuer: S256 PKCE, nonce and state in the request; an unlinked subject is refused")
    browser = Browser(run.authority.ca)
    location, query = authorize(browser, origin + "/sso/start")
    run.assertTrue(location.startswith(endpoints["dex-staff"]["authorization_endpoint"] + "?"))
    run.assertEqual((query["response_type"], query["client_id"], query["redirect_uri"], query["scope"],
                     query["code_challenge_method"]), ("code", "fluxdesk", origin + "/sso/callback", "openid", "S256"))
    run.assertEqual([len(query[k]) for k in ("state", "nonce", "code_challenge")], [43, 43, 43])
    run.assertTrue(browser.cookie("__Host-FluxLogin"))
    status, _, page = password(browser, location, "ada@corp.example")
    run.assertEqual((status, json.loads(page)["error"]), (403, "No active workspace account for this identity."))

    run.step("the owner links Ada to her exact subject; she signs in and redeems the single-use key")
    front.ws.call(owner, "oidc-bind", {"member": ada["id"], "provider": "default", "subject": subject(ADA)})
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start")
    status, _, page = password(browser, location, "ada@corp.example")
    run.assertEqual(status, 200, page)
    session = front.ws.call(key_of(page), "login", {})["session"]
    me = front.ws.call(session, "directory", {})
    run.assertEqual(me["members"][[m["id"] for m in me["members"]].index(me["me"])]["name"], "Ada")
    run.assertIsNone(browser.cookie("__Host-FluxLogin"))  # Max-Age=0 removed it after use.

    run.step("PKCE binds the code: Dex refuses it without the workspace's verifier; replays and lost cookies fail")
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start")
    _, callback, _ = password(browser, location, "ada@corp.example", stop=True)
    code = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(callback).query))["code"]
    run.assertEqual(staff.redeem(code, "x" * 43)[0], 400)
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start")
    _, callback, _ = password(browser, location, "ada@corp.example", stop=True)
    cookie = "__Host-FluxLogin=" + browser.cookie("__Host-FluxLogin")
    run.assertEqual(Browser(run.authority.ca).open(callback)[0], 401)  # Another browser without the cookie.
    status, _, page = browser.open(callback)
    run.assertEqual(status, 200, page)  # A stranger's attempt does not spend the state of the rightful browser.
    run.assertEqual(Browser(run.authority.ca).open(callback, headers={"Cookie": cookie})[0], 401)  # Used once only.

    run.step("Dex restarts with new signing keys: the next sign-in fetches the new key set")
    staff.restart([user("ada@corp.example", ADA, ["desk-admins"])])
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start")
    status, _, page = password(browser, location, "ada@corp.example")
    run.assertEqual(status, 200, page)

    run.step("several issuers: the chooser lists both providers and routes verified email domains")
    providers = run.folder / "providers.json"
    providers.write_text(json.dumps([{
        "id": "partner", "name": "Partner organization", "issuer": partner.issuer,
        "authorize": endpoints["dex-partner"]["authorization_endpoint"],
        "token": endpoints["dex-partner"]["token_endpoint"], "jwks": endpoints["dex-partner"]["jwks_uri"],
        "client": partner.client, "secretEnv": "FLUX_OIDC_PARTNER_SECRET", "domains": ["partner.example"],
        "jit": True, "scopes": ["groups", "profile"], "groupClaim": "groups",
        "groups": {"desk-support": {"role": "member", "team": "Support"},
                   "desk-all": {"role": "viewer", "team": "Partners"}}}]))
    providers.chmod(0o600)
    front.ws.db.close()
    several = dict(single, FLUX_OIDC_PROVIDERS=str(providers), FLUX_OIDC_PARTNER_SECRET=partner.secret)
    front.ws = run.workspace(several)
    owner = owner_session(front.ws)
    browser = Browser(run.authority.ca)
    status, _, page = browser.open(origin + "/sso/start")
    run.assertEqual(status, 200)
    links = [a for a in ("/sso/start?provider=default", "/sso/start?provider=partner") if a in page]
    run.assertEqual(len(links), 2, page)
    run.assertIn('name=email', page)
    status, _, page = browser.open(origin + "/sso/start?email=kim@partner.example")
    run.assertIn("No sign-in is set up for that email domain", page)
    record = front.ws.call(owner, "domain-add", {"domain": "partner.example"})
    front.ws.org_domains.resolve = lambda name: [record["value"]] if name == record["record"] else []
    run.assertEqual(front.ws.call(owner, "domain-verify", {"domain": "partner.example"}), {"verified": True})

    run.step("a partner account is created at the first sign-in with the role and group of its claim")
    browser = Browser(run.authority.ca)
    location, query = authorize(browser, origin + "/sso/start?email=kim@partner.example")
    run.assertTrue(location.startswith(endpoints["dex-partner"]["authorization_endpoint"] + "?"))
    run.assertEqual((query["scope"], query["login_hint"], query["redirect_uri"]),
                    ("openid email groups profile", "kim@partner.example", origin + "/sso/partner/callback"))
    status, _, page = password(browser, location, "kim@partner.example")
    run.assertEqual(status, 200, page)
    kim = front.ws.call(key_of(page), "login", {})["session"]

    def me(session):
        found = front.ws.call(session, "directory", {})
        return next((m["name"], m["role"], m["team"]) for m in found["members"] if m["id"] == found["me"])
    run.assertEqual(me(kim), ("kim@partner.example", "member", "Support"))

    run.step("a changed group claim changes role and group at the next sign-in; unmapped and unverified are refused")
    people[0]["groups"] = ["desk-all"]
    partner.restart(people)
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start?provider=partner")
    status, _, page = password(browser, location, "kim@partner.example")
    run.assertEqual(status, 200, page)
    run.assertEqual(me(front.ws.call(key_of(page), "login", {})["session"]), ("kim@partner.example", "viewer", "Partners"))
    for login in ("lee@partner.example", "max@partner.example"):
        browser = Browser(run.authority.ca)
        location, _ = authorize(browser, origin + "/sso/start?provider=partner")
        status, _, page = password(browser, location, login)
        run.assertEqual((status, json.loads(page)["error"]), (403, "No active workspace account for this identity."))
    names = {m["name"] for m in front.ws.call(owner, "directory", {})["members"]}
    run.assertFalse({"lee@partner.example", "max@partner.example"} & names)
    people[0]["groups"] = ["marketing"]
    partner.restart(people)
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start?provider=partner")
    status, _, page = password(browser, location, "kim@partner.example")
    run.assertEqual(status, 403, page)
    with run.assertRaises(Exception):  # Leaving every mapped group ended Kim's sign-ins.
        front.ws.call(kim, "directory", {})
    people[0]["groups"] = ["desk-support"]
    partner.restart(people)

    run.step("the same subject at another issuer is another person")
    run.assertEqual(subject(ADA), subject(people[3]["userID"]))
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start?provider=partner")
    status, _, page = password(browser, location, "eve@partner.example")
    run.assertEqual(status, 200, page)
    eve = front.ws.call(key_of(page), "login", {})["session"]
    run.assertEqual(me(eve), ("eve@partner.example", "viewer", "Partners"))
    issuers = dict(front.ws.db.execute("SELECT m.name, i.issuer FROM identities i JOIN members m ON m.id=i.uid"))
    run.assertEqual((issuers["Ada"], issuers["eve@partner.example"]), (staff.issuer, partner.issuer))

    run.step("a state or code that returns to another issuer's callback is refused and spent")
    browser = Browser(run.authority.ca)
    location, _ = authorize(browser, origin + "/sso/start?provider=partner")
    _, callback, _ = password(browser, location, "kim@partner.example", stop=True)
    run.assertTrue(callback.startswith(origin + "/sso/partner/callback?"))
    query = urllib.parse.urlsplit(callback).query
    run.assertEqual(browser.open(origin + "/sso/callback?" + query)[0], 403)  # Answered at the wrong issuer.
    run.assertEqual(browser.open(callback)[0], 401)
    first, second = Browser(run.authority.ca), Browser(run.authority.ca)
    location, _ = authorize(first, origin + "/sso/start?provider=default")
    _, staff_callback, _ = password(first, location, "ada@corp.example", stop=True)
    location, _ = authorize(second, origin + "/sso/start?provider=partner")
    _, partner_callback, _ = password(second, location, "kim@partner.example", stop=True)
    staff_code = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(staff_callback).query))["code"]
    swapped = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(partner_callback).query), code=staff_code)
    status, _, page = second.open(origin + "/sso/partner/callback?" + urllib.parse.urlencode(swapped))
    run.assertEqual((status, json.loads(page)["error"]), (401, "Identity verification failed. Start again."))
    location, _ = authorize(second, origin + "/sso/start?provider=partner")
    _, partner_callback, _ = password(second, location, "kim@partner.example", stop=True)
    mixed = partner_callback + "&iss=" + urllib.parse.quote(staff.issuer, safe="")
    run.assertEqual(second.open(mixed)[0], 403)  # RFC 9207 iss of another issuer.
    status, _, page = first.open(staff_callback)
    run.assertEqual(status, 200, page)  # The untouched flow still completes.
