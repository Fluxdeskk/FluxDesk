import base64
import io
import json
import pathlib
import sys
import tempfile
import threading
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.provider import Provider
from team.service import Error, totp
from team import audit, witness


class Tenants(unittest.TestCase):
    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.config = {"FLUX_PROVIDER_DOMAIN": "Desk.Test", "FLUX_PROVIDER_HOSTS": '{"help.studio.example":"beta"}',
                       "FLUX_PROVIDER_AUDIT_SECRET": "p" * 40, "FLUX_SEATS": "50"}
        self.provider = Provider(self.root, lambda: self.now, self.config)
        self.addCleanup(self.provider.close)
        self.key = self.provider.initialize("Hosting", "Ops")
        self.session = self.admin("login", token=self.key)[1]["session"]

    def request(self, host, path, body=None, token=None, method="POST", raw=False):
        payload = json.dumps(body if body is not None else {}).encode()
        env = dict(REQUEST_METHOD=method, PATH_INFO=path, HTTP_HOST=host, CONTENT_TYPE="application/json",
                   CONTENT_LENGTH=str(len(payload)), REMOTE_ADDR="127.0.0.1")
        if token:
            env["HTTP_AUTHORIZATION"] = "Bearer " + token
        env["wsgi.input"] = io.BytesIO(payload)
        status = []
        output = b"".join(self.provider.application(env, lambda s, headers: status.append((s, dict(headers)))))
        if raw:
            return int(status[0][0][:3]), status[0][1], output
        return int(status[0][0][:3]), json.loads(output) if output else {}

    def admin(self, op, token=None, **body):
        return self.request("desk.test:443", "/provider/v1/" + op, body, token or self.session)

    def tenant(self, host, op, token, **body):
        return self.request(host, "/v1/" + op, body, token)

    def create(self, slug, title="Studio", owner="Owner"):
        status, result = self.admin("tenant-create", slug=slug, title=title, owner=owner)
        self.assertEqual(status, 200, result)
        return result["ownerKey"]

    def test_routing_and_isolation(self):
        alpha, beta = self.create("alpha", "Alpha"), self.create("beta", "Beta")
        self.assertEqual(self.admin("tenant-create", slug="alpha", title="Again", owner="X")[0], 409)
        for slug in ("ab", "UPPER", "a" * 33, "dots.x", "provider", "-edge", "has space"):
            self.assertEqual(self.admin("tenant-create", slug=slug, title="T", owner="O")[0], 400, slug)
        status, login = self.tenant("alpha.desk.test", "login", alpha)
        self.assertEqual(status, 200)
        self.assertEqual(self.tenant("alpha.desk.test", "directory", login["session"])[1]["title"], "Alpha")
        # Keys and sessions never cross tenants.
        self.assertEqual(self.tenant("beta.desk.test", "login", alpha)[0], 401)
        self.assertEqual(self.tenant("help.studio.example", "directory", login["session"])[0], 401)
        beta_session = self.tenant("help.studio.example:8443", "login", beta)[1]["session"]
        self.assertEqual(self.tenant("help.studio.example", "directory", beta_session)[1]["title"], "Beta")
        self.assertEqual(self.tenant("beta.desk.test", "directory", beta_session)[1]["title"], "Beta")
        for host in ("gamma.desk.test", "desk.test.evil", "x.alpha.desk.test", "provider.desk.test", ""):
            self.assertEqual(self.tenant(host, "login", alpha)[0], 404, host)
        self.assertEqual(self.request("desk.test", "/v1/login", {}, alpha)[0], 404)
        # One tenant's lock never holds up another.
        ws = self.provider.loaded["alpha"]
        with ws.lock:
            done = []
            worker = threading.Thread(target=lambda: done.append(self.tenant("beta.desk.test", "directory", beta_session)))
            worker.start()
            worker.join(5)
            self.assertEqual(done[0][0], 200)
        self.assertEqual(ws.identity.origin, "https://alpha.desk.test")
        self.assertEqual(self.provider.loaded["beta"].identity.origin, "https://help.studio.example")

    def test_limits_suspension_and_stats(self):
        key = self.create("alpha")
        owner = self.tenant("alpha.desk.test", "login", key)[1]["session"]
        self.assertEqual(self.provider.loaded["alpha"].seats, 50)
        self.assertEqual(self.admin("tenant-limits", slug="alpha", seats=2, devices=5, concurrency=3)[0], 200)
        ws = self.provider.loaded["alpha"]
        self.assertEqual((ws.seats, ws.endpoints, ws.limit), (2, 5, 3))
        self.assertEqual(self.tenant("alpha.desk.test", "issue", owner, name="Bo", role="member", team="T", days=1)[0], 200)
        self.assertEqual(self.tenant("alpha.desk.test", "issue", owner, name="Cy", role="member", team="T", days=1)[0], 409)
        for bad in (dict(seats=0, devices=5, concurrency=3), dict(seats=2, devices=5000, concurrency=3), dict(seats=2)):
            self.assertEqual(self.admin("tenant-limits", slug="alpha", **bad)[0], 400)
        self.assertEqual(self.admin("tenant-limits", slug="nobody", seats=2, devices=5, concurrency=3)[0], 404)
        ws.db.execute("INSERT INTO usage VALUES ('s1',1,2,?,?,0,1)", (self.now - 100, self.now))
        ws.db.commit()
        listed = {t["slug"]: t for t in self.admin("tenants")[1]["tenants"]}
        self.assertEqual((listed["alpha"]["seatsUsed"], listed["alpha"]["approvals30d"], listed["alpha"]["seats"]), (2, 1, 2))
        self.assertEqual(listed["alpha"]["origin"], "https://alpha.desk.test")
        report = self.admin("tenant-export", slug="alpha")[1]["report"]
        self.assertEqual(report["workspace"], "Studio")
        self.assertEqual(report["usage"][0]["approvals"], 1)
        # Suspension answers 503, ends sign-ins and survives a restart.
        self.assertEqual(self.admin("tenant-suspend", slug="alpha", suspended="yes")[0], 400)
        with ws.lock, ws.db:
            computer = ws.add_login(1, self.now, self.now + 10**9, computer="a" * 32)
        self.assertEqual(self.admin("tenant-suspend", slug="alpha", suspended=True)[0], 200)
        self.assertEqual(self.tenant("alpha.desk.test", "directory", owner)[0], 503)
        self.assertEqual(self.tenant("alpha.desk.test", "login", key)[0], 503)
        self.assertEqual(self.tenant("alpha.desk.test", "unattended-poll", computer)[0], 503)
        # Its computers keep their own keys, as nobody may be there to enroll them again.
        self.assertEqual(list(ws.sessions), list(ws.computers))
        self.assertEqual(len(ws.sessions), 1)
        restarted = Provider(self.root, lambda: self.now, self.config)
        self.addCleanup(restarted.close)
        self.assertIn("alpha", restarted.suspended)
        self.assertEqual(self.admin("tenant-suspend", slug="alpha", suspended=False)[0], 200)
        self.assertEqual(self.tenant("alpha.desk.test", "directory", owner)[0], 401)
        status, again = self.tenant("alpha.desk.test", "login", key)
        self.assertEqual(status, 200)
        # The same for a workspace that nobody used since the server started.
        fresh = Provider(self.root, lambda: self.now, self.config)
        self.addCleanup(fresh.close)
        self.assertNotIn("alpha", fresh.loaded)
        fresh.suspend("alpha", True, fresh.db.execute("SELECT * FROM tenants WHERE slug='alpha'").fetchone())
        self.assertEqual(list(fresh.loaded["alpha"].sessions), list(ws.computers))
        self.assertEqual(ws.db.execute("SELECT COUNT(*) FROM sign_ins WHERE computer IS NULL").fetchone()[0], 0)
        events = [e["action"] for e in self.admin("events")[1]["events"]]
        for action in ("tenant created", "tenant limits", "tenant suspended", "tenant resumed", "tenant export"):
            self.assertIn(action, events)

    def test_provider_authentication(self):
        self.assertEqual(self.admin("tenants", token="x" * 43)[0], 401)
        self.assertEqual(self.admin("tenants", token="short")[0], 401)
        self.assertEqual(self.request("desk.test", "/provider/v1/tenants", {}, self.session, "GET")[0], 405)
        self.assertEqual(self.request("desk.test", "/elsewhere", {}, self.session)[0], 404)
        self.assertEqual(self.request("desk.test", "/favicon.ico", method="GET", raw=True)[0], 204)
        self.assertEqual(self.admin("unknown")[0], 400)
        seed = base64.b32decode(self.provider.set_factor("Ops", True))
        self.assertEqual(self.admin("tenants")[0], 401)
        self.assertEqual(self.admin("login", token=self.key)[0], 401)
        code = totp(seed, self.now // 30)
        status, result = self.admin("login", token=self.key, code=code)
        self.assertEqual(status, 200)
        self.assertEqual(self.admin("login", token=self.key, code=code)[0], 401)
        for _ in range(4):
            self.assertEqual(self.admin("login", token=self.key, code="000000")[0], 401)
        self.assertEqual(self.admin("login", token=self.key, code="123456")[0], 429)
        session = result["session"]
        self.assertEqual(self.admin("logout", token=session)[0], 200)
        self.assertEqual(self.admin("tenants", token=session)[0], 401)
        self.now += 61
        self.assertEqual(self.admin("login", token=self.key, code=totp(seed, self.now // 30))[0], 200)
        restricted = Provider(self.root, lambda: self.now, dict(self.config, FLUX_PROVIDER_NETWORKS="10.0.0.0/8"))
        self.addCleanup(restricted.close)
        self.provider = restricted
        self.assertEqual(self.admin("login", token=self.key)[0], 403)

    def test_audit_and_configuration(self):
        self.create("alpha")
        self.provider.db.execute("UPDATE events SET action='edited' WHERE id=1")
        self.assertEqual(self.admin("events")[0], 503)
        self.provider.db.rollback()
        self.assertRaises(audit.IntegrityError, Provider, self.root, config=dict(self.config, FLUX_PROVIDER_AUDIT_SECRET="q" * 40))
        for bad in (dict(FLUX_PROVIDER_DOMAIN="localhost"), dict(FLUX_PROVIDER_HOSTS='{"x.test":"Bad Slug"}'),
                    dict(FLUX_PROVIDER_HOSTS='{"desk.test":"alpha"}')):
            self.assertRaises(Error, Provider, self.root, config=dict(self.config, **bad))
        self.assertRaises(Error, Provider, self.root / "missing", config=self.config)
        self.assertRaises(Error, self.provider.initialize, "Again", "Ops")

    def test_directory_settings_stay_with_the_operator(self):
        # The operator's sign-in and directory settings would let its accounts into every workspace, and with JIT
        # create them there. A workspace gets them only when FLUX_PROVIDER_TENANT_SETTINGS names it.
        cert = self.root / "idp.pem"
        cert.write_text("-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n")
        ldap = {"FLUX_LDAP_URL": "ldaps://dc.example", "FLUX_LDAP_BASE": "dc=example", "FLUX_LDAP_JIT": "1",
                "FLUX_LDAP_BIND_DN": "cn=svc,dc=example", "FLUX_LDAP_BIND_PASSWORD_ENV": "LDAP_PASSWORD",
                "FLUX_LDAP_GROUPS": json.dumps({"cn=staff,dc=example": {"role": "member", "team": "Staff"}})}
        shared = dict(ldap, LDAP_PASSWORD="directory-secret", FLUX_OIDC_ISSUER="https://login.example",
                      FLUX_OIDC_AUTHORIZE="https://login.example/authorize", FLUX_OIDC_TOKEN="https://login.example/token",
                      FLUX_OIDC_JWKS="https://login.example/keys", FLUX_OIDC_CLIENT="flux", FLUX_OIDC_SECRET="client-secret",
                      FLUX_SCIM_TOKEN="s" * 43, FLUX_SAML_IDP_ENTITY="https://idp.example", FLUX_SAML_IDP_CERT=str(cert),
                      FLUX_SAML_IDP_SSO_URL="https://idp.example/sso",
                      FLUX_VAULT_KEY=base64.urlsafe_b64encode(bytes(range(32))).decode().rstrip("="),
                      FLUX_VAULT_LDAP=json.dumps({"corp": {"url": "ldaps://dc.example", "kind": "ad"}}),
                      FLUX_VAULT_LDAP_BASES=json.dumps({"corp": ["dc=example"]}))
        self.provider.close()
        self.provider = Provider(self.root, lambda: self.now, dict(self.config, **shared,
                                                                   FLUX_PROVIDER_TENANT_SETTINGS=json.dumps({"beta": ldap})))
        self.addCleanup(self.provider.close)
        self.session = self.admin("login", token=self.key)[1]["session"]
        self.create("alpha")
        self.create("beta")
        alpha, beta = self.provider.loaded["alpha"], self.provider.loaded["beta"]
        self.assertEqual((alpha.ldap.enabled, alpha.identity.providers, alpha.identity.scim, alpha.saml.enabled), (False, {}, "", False))
        self.assertEqual(self.request("alpha.desk.test", "/ldap/login", {"username": "ada", "password": "x"})[0], 404)
        self.assertEqual((beta.ldap.enabled, beta.ldap.jit, beta.ldap.bind_password), (True, True, "directory-secret"))
        self.assertEqual((beta.identity.providers, beta.saml.enabled), ({}, False))
        # Hosted workspaces never change directory passwords, and the vault itself refuses to there.
        self.assertEqual((alpha.vault.targets, beta.vault.targets), ({}, {}))
        for bad in ([], {"beta": []}, {"Bad Slug": {}}, {"beta": {"FLUX_LDAP_URL": 5}}, {"beta": {"FLUX_VAULT_LDAP": "{}"}},
                    {"beta": {"FLUX_ARCHIVE_DIR": str(self.root)}}, {"beta": {"FLUX_PROVIDER_TENANT": "alpha"}}):
            with self.subTest(bad=bad):
                self.assertRaises(Error, Provider, self.root, config=dict(self.config, FLUX_PROVIDER_TENANT_SETTINGS=json.dumps(bad)))


    def test_console_assets(self):
        status, headers, page = self.request("desk.test", "/", method="GET", raw=True)
        self.assertEqual((status, headers["Content-Type"]), (200, "text/html; charset=utf-8"))
        self.assertIn("form-action 'none'", headers["Content-Security-Policy"])
        self.assertIn(b'src="/operator.js"', page)
        for path, mime in (("/operator.js", "text/javascript"), ("/operator.css", "text/css"), ("/appearance.css", "text/css")):
            status, headers, _ = self.request("desk.test", path, method="GET", raw=True)
            self.assertEqual((status, headers["Content-Type"]), (200, mime + "; charset=utf-8"))
        self.assertEqual(self.request("desk.test", "/console.js", method="GET")[0], 404)
        self.assertEqual(self.request("desk.test", "/", method="POST")[0], 404)
        self.create("alpha")
        status, _, page = self.request("alpha.desk.test", "/", method="GET", raw=True)
        self.assertEqual(status, 200)
        self.assertNotIn(b"operator.js", page)
        restricted = Provider(self.root, lambda: self.now, dict(self.config, FLUX_PROVIDER_NETWORKS="10.0.0.0/8"))
        self.addCleanup(restricted.close)
        self.provider = restricted
        self.assertEqual(self.request("desk.test", "/", method="GET")[0], 403)

    def test_inspection(self):
        self.assertEqual(self.admin("tenant-inspect", slug="nobody", reason="x")[0], 404)
        alpha = self.create("alpha")
        self.assertEqual(self.admin("tenant-inspect", slug="alpha", reason="Ticket 42")[0], 404)
        listed = self.admin("tenants")[1]
        self.assertEqual((listed["title"], listed["operator"], listed["inspectMinutes"], listed["inspection"]), ("Hosting", "Ops", 0, None))
        self.provider.close()
        self.provider = Provider(self.root, lambda: self.now, dict(self.config, FLUX_PROVIDER_INSPECT_MINUTES="15"))
        self.addCleanup(self.provider.close)
        self.session = self.admin("login", token=self.key)[1]["session"]
        self.create("beta")
        owner = self.tenant("alpha.desk.test", "login", alpha)[1]["session"]
        self.tenant("alpha.desk.test", "request", owner, subject="Printer jam", priority="High")
        self.tenant("alpha.desk.test", "enroll", owner, installation="a" * 32, name="Laptop", platform="macOS",
                    arch="arm64", version="1.0.0", cores=8, screens=1)
        stats = {t["slug"]: t for t in self.admin("tenants")[1]["tenants"]}["alpha"]
        self.assertEqual((stats["openRequests"], stats["devicesEnrolled"], stats["lastActivity"]), (1, 1, self.now))
        self.assertEqual(self.admin("tenant-support", slug="alpha")[0], 403)
        for reason in (None, "", "  ", "x" * 201, "line\nbreak", 7):
            self.assertEqual(self.admin("tenant-inspect", slug="alpha", reason=reason)[0], 400, reason)
        status, grant = self.admin("tenant-inspect", slug="alpha", reason="Ticket 42")
        self.assertEqual((status, grant), (200, {"slug": "alpha", "until": self.now + 900}))
        self.assertEqual(self.admin("tenants")[1]["inspection"], grant)
        queue = self.admin("tenant-support", slug="alpha")[1]
        self.assertEqual([(r["requester"], r["subject"], r["priority"]) for r in queue["items"]], [("Owner", "Printer jam", "High")])
        devices = self.admin("tenant-devices", slug="alpha")[1]["items"]
        self.assertEqual([(d["name"], d["owner"], d["recent"]) for d in devices], [("Laptop", "Owner", True)])
        # The grant covers one workspace and one operator sign-in. Operator sessions never open a workspace.
        self.assertEqual(self.admin("tenant-support", slug="beta")[0], 403)
        other = self.admin("login", token=self.key)[1]["session"]
        self.assertEqual(self.admin("tenant-devices", token=other, slug="alpha")[0], 403)
        self.assertEqual(self.tenant("alpha.desk.test", "directory", self.session)[0], 401)
        self.assertEqual(self.request("desk.test", "/provider/v1/tenants", {}, owner)[0], 401)
        tenant_log = [(e["action"], e["detail"]) for e in self.tenant("alpha.desk.test", "audit", owner)[1]["events"]]
        self.assertIn(("provider inspection", "operator Ops · read-only until 1970-01-02T04:01:40Z · Ticket 42"), tenant_log)
        self.assertIn(("provider viewed", "operator Ops · support queue"), tenant_log)
        self.assertIn(("provider viewed", "operator Ops · devices"), tenant_log)
        self.now += 901
        self.assertEqual(self.admin("tenant-support", slug="alpha")[0], 403)
        self.assertIsNone(self.admin("tenants")[1]["inspection"])
        self.admin("tenant-inspect", slug="alpha", reason="Follow-up")
        self.assertEqual(self.admin("tenant-inspect-end", slug="beta")[0], 404)
        self.assertEqual(self.admin("tenant-inspect-end", slug="alpha")[0], 200)
        self.assertEqual(self.admin("tenant-devices", slug="alpha")[0], 403)
        # A suspended workspace can be inspected, and signing out ends the inspection.
        self.assertEqual(self.admin("tenant-suspend", slug="beta", suspended=True)[0], 200)
        self.assertEqual(self.admin("tenant-inspect", slug="beta", reason="Suspension review")[0], 200)
        self.assertEqual(self.admin("tenant-support", slug="beta")[1]["items"], [])
        self.assertEqual(self.admin("logout")[0], 200)
        beta = self.provider.loaded["beta"]
        ended = [r[0] for r in beta.db.execute("SELECT detail FROM events WHERE action='provider inspection ended'")]
        self.assertEqual(ended, ["operator Ops · signed out"])
        actions = [e["action"] for e in self.admin("events", token=other)[1]["events"]]
        for action in ("tenant inspection", "tenant viewed", "tenant inspection ended"):
            self.assertIn(action, actions)
        tenant_log = [e["action"] for e in self.tenant("alpha.desk.test", "audit", owner)[1]["events"]]
        self.assertEqual(tenant_log.count("provider inspection"), 2)
        self.assertEqual(tenant_log.count("provider inspection ended"), 1)
        self.assertRaises(Error, Provider, self.root, config=dict(self.config, FLUX_PROVIDER_INSPECT_MINUTES="241"))

    def test_witnesses(self):
        folder = self.root / "witness"
        folder.mkdir()
        keyfile = self.root / "provider.key"
        keyfile.write_text("p" * 40)
        keyfile.chmod(0o600)
        config = dict(self.config, FLUX_PROVIDER_AUDIT_SECRET="", FLUX_PROVIDER_AUDIT_KEY_FILE=str(keyfile),
                      FLUX_PROVIDER_AUDIT_WITNESS_FILE=str(folder / "provider.jsonl"), FLUX_AUDIT_SECRET="t" * 40,
                      FLUX_AUDIT_WITNESS_FILE=str(folder / "tenants.jsonl"))
        self.provider.close()
        self.provider = Provider(self.root, lambda: self.now, config)
        self.addCleanup(self.provider.close)
        self.provider.checkpoint()
        record = json.loads((folder / "provider.jsonl").read_text())
        self.assertEqual((record["name"], record["last"]), ("provider", 2))
        self.assertEqual(audit.compare(self.provider.db, b"p" * 40, [json.dumps(record)], "provider")["problems"], [])
        self.session = self.admin("login", token=self.key)[1]["session"]
        self.create("alpha")
        ws = self.provider.loaded["alpha"]
        self.assertEqual(ws.witness.name, "alpha")
        witness.tick(ws)
        self.assertEqual(json.loads((folder / "tenants.jsonl").read_text())["name"], "alpha")
        self.assertRaises((Error, ValueError), Provider, self.root, config=dict(
            self.config, FLUX_PROVIDER_AUDIT_SECRET="", FLUX_PROVIDER_AUDIT_WITNESS_FILE=str(folder / "x.jsonl")))


if __name__ == "__main__":
    unittest.main()
