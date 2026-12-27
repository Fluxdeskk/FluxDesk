import io
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import directory

try:
    import ldap3
except ImportError:
    ldap3 = None

DESK, OBSERVE = "cn=Desk Users,ou=groups,dc=test", "cn=Observers,ou=groups,dc=test"
GROUPS = {DESK: {"role": "member", "team": "Support"}, OBSERVE: {"role": "viewer", "team": "Guests"}}


class Base(unittest.TestCase):
    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.db = pathlib.Path(temp.name) / "test.sqlite"
        self.ws = self.workspace({})
        self.master = self.ws.initialize("Studio", "Owner")
        self.owner = self.ws.call(self.master, "login", {})["session"]

    def workspace(self, config):
        ws = Workspace(self.db, lambda: self.now, config)
        self.addCleanup(ws.db.close)
        return ws

    def issue(self, name, role, team="Audio"):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=team, days=0))
        return user["id"], self.ws.call(user["key"], "login", {})["session"]


class Domains(Base):
    def test_verification(self):
        _, admin = self.issue("Admin", "admin")
        self.assertRaises(Error, self.ws.call, admin, "domain-add", {"domain": "example.com"})
        for bad in ("localhost", "1.2.3.4", "-bad.example", "a" * 300, "", "exa mple.com", 7):
            self.assertRaises(Error, self.ws.call, self.owner, "domain-add", {"domain": bad})
        record = self.ws.call(self.owner, "domain-add", {"domain": "Example.COM."})
        self.assertEqual((record["domain"], record["record"], record["type"]), ("example.com", "_fluxdesk.example.com", "TXT"))
        self.assertTrue(record["value"].startswith("fluxdesk-verify="))
        self.assertEqual(self.ws.call(self.owner, "domain-add", {"domain": "example.com"}), record)
        self.assertEqual(self.ws.call(self.owner, "domain-add", {"domain": "bücher.example"})["domain"], "xn--bcher-kva.example")
        asked = []

        def resolve(name):
            self.assertFalse(self.ws.lock.locked())
            asked.append(name)
            return ["unrelated", "fluxdesk-verify=wrong"]

        def offline(url):
            asked.append(url)
            raise OSError("offline")
        self.ws.org_domains.resolve, self.ws.org_domains.fetch = resolve, offline
        self.assertEqual(self.ws.call(self.owner, "domain-verify", {"domain": "example.com"}), {"verified": False})
        self.assertEqual(asked, ["_fluxdesk.example.com", "https://example.com/.well-known/fluxdesk-domain.txt"])
        self.assertFalse(directory.verified(self.ws, "example.com"))
        self.ws.org_domains.resolve = lambda name: [" " + record["value"] + " "]
        self.assertTrue(self.ws.call(self.owner, "domain-verify", {"domain": "example.com"})["verified"])
        self.assertTrue(directory.verified(self.ws, "EXAMPLE.com"))
        self.assertFalse(directory.verified(self.ws, "other.com"))
        # Without dnspython the web file proves control instead.
        self.ws.org_domains.resolve = lambda name: None
        other = self.ws.call(self.owner, "domain-add", {"domain": "other.example"})
        self.ws.org_domains.fetch = lambda url: b"x" * 1100 + other["value"].encode()
        self.assertFalse(self.ws.call(self.owner, "domain-verify", {"domain": "other.example"})["verified"])
        self.ws.org_domains.fetch = lambda url: ("comment\n" + other["value"] + "\n").encode()
        self.assertTrue(self.ws.call(self.owner, "domain-verify", {"domain": "other.example"})["verified"])
        self.assertRaises(Error, self.ws.call, self.owner, "domain-verify", {"domain": "missing.example"})
        listed = self.ws.call(admin, "domain-list", {})["domains"]
        self.assertEqual([(d["name"], d["verified"]) for d in listed],
                         [("example.com", True), ("other.example", True), ("xn--bcher-kva.example", False)])
        self.assertEqual(self.ws.call(self.owner, "directory", {})["features"]["directory"]["domains"],
                         ["example.com", "other.example"])
        self.assertRaises(Error, self.ws.call, admin, "domain-remove", {"domain": "example.com"})
        self.ws.call(self.owner, "domain-remove", {"domain": "example.com"})
        self.assertFalse(directory.verified(self.ws, "example.com"))
        actions = [e["action"] for e in self.ws.call(self.owner, "audit", {})["events"]]
        self.assertEqual(actions.count("domain verified"), 2)
        self.assertIn("domain check failed", actions)

    def test_escaping_and_names(self):
        self.assertEqual(directory.escape("a*(b)\\\x00"), "a\\2a\\28b\\29\\5c\\00")
        self.assertEqual(directory.escape(b"\x01\xff"), "\\01\\ff")
        self.assertEqual(directory.dn_key("CN=Desk Users , OU=Groups,dc=Test"), "cn=desk users,ou=groups,dc=test")
        self.assertEqual(directory.immutable([b"\x00\x01"]), "hex:0001")
        self.assertEqual(directory.immutable([b"abc-123"]), "abc-123")
        self.assertIsNone(directory.immutable([]))
        self.assertEqual(directory.free_name(self.ws.db, "Owner"), "Owner (2)")
        self.assertEqual(directory.free_name(self.ws.db, "CORP\\ann"), "CORP ann")
        self.assertEqual(directory.free_name(self.ws.db, "\\\\"), "Directory user (1)")


@unittest.skipIf(ldap3 is None, "Install ldap3 to test directory sign-in.")
class Ldap(Base):
    def setUp(self):
        super().setUp()
        self.config = dict(FLUX_LDAP_URL="ldaps://ldap.test", FLUX_LDAP_BASE="ou=people,dc=test",
                           FLUX_LDAP_BIND_DN="cn=svc,dc=test", FLUX_LDAP_BIND_PASSWORD_ENV="LDAP_SECRET",
                           LDAP_SECRET="service-secret", FLUX_LDAP_GROUPS=json.dumps(GROUPS), FLUX_LDAP_JIT="1")
        self.server = ldap3.Server("ldap.test", get_info=ldap3.NONE)
        self.seed = ldap3.Connection(self.server, user="cn=svc,dc=test", password="service-secret",
                                     client_strategy=ldap3.MOCK_SYNC)
        add = self.seed.strategy.add_entry
        add("cn=svc,dc=test", {"userPassword": "service-secret", "objectClass": ["person"]})
        for uid, groups, extra in (("ann", ["cn=Desk Users, ou=groups, dc=test"], {}),
                                   ("bob", ["cn=Other,ou=groups,dc=test"], {}),
                                   ("cy", [DESK], {"userAccountControl": "514"}),
                                   ("ab", [DESK], {})):
            add(f"uid={uid},ou=people,dc=test", dict(userPassword=uid + "-pw", uid=uid, objectClass=["person"],
                                                     entryUUID=f"uuid-{uid}", memberOf=groups, **extra))
        self.seed.bind()
        self.ws = self.workspace(self.config)
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.ws.ldap.connect = self.connect
        self.binds = []

    def connect(self, user, password):
        self.binds.append(user)
        return ldap3.Connection(self.server, user=user, password=password, client_strategy=ldap3.MOCK_SYNC)

    def sign_in(self, username, password, address="10.1.1.1", raw=None):
        payload = raw or json.dumps(dict(username=username, password=password)).encode()
        env = dict(REQUEST_METHOD="POST", PATH_INFO="/ldap/login", CONTENT_TYPE="application/json",
                   CONTENT_LENGTH=str(len(payload)), REMOTE_ADDR=address)
        env["wsgi.input"] = io.BytesIO(payload)
        status = []
        output = b"".join(self.ws.application(env, lambda s, headers: status.append(s)))
        return int(status[0][:3]), json.loads(output)

    def member(self, name):
        return next(m for m in self.ws.call(self.owner, "directory", {})["members"] if m["name"] == name)

    def change(self, uid, **values):
        self.seed.modify(f"uid={uid},ou=people,dc=test", {k: [(ldap3.MODIFY_REPLACE, v)] for k, v in values.items()})

    def test_provisioning_and_remapping(self):
        status, result = self.sign_in("ann", "ann-pw")
        self.assertEqual(status, 200, result)
        session = self.ws.call(result["key"], "login", {})["session"]
        self.assertRaises(Error, self.ws.call, result["key"], "login", {})
        ann = self.member("ann")
        self.assertEqual((ann["role"], ann["team"], ann["scim"], ann["directory"]), ("member", "Support", False, True))
        self.assertEqual(self.ws.call(session, "directory", {})["me"], ann["id"])
        self.assertEqual(self.ws.call(session, "directory", {})["features"]["directory"], {"ldap": True})
        row = self.ws.db.execute("SELECT issuer,sub,managed FROM identities WHERE uid=?", (ann["id"],)).fetchone()
        self.assertEqual(tuple(row), ("ldap:ldap.test", "uuid-ann", 1))
        self.assertEqual(self.binds[-2:], ["cn=svc,dc=test", "uid=ann,ou=people,dc=test"])
        self.change("ann", memberOf=[OBSERVE])
        self.ws.call(self.sign_in("ann", "ann-pw")[1]["key"], "login", {})
        self.assertEqual((self.member("ann")["role"], self.member("ann")["team"]), ("viewer", "Guests"))
        # Leaving every mapped group ends the account's sign-ins at the next attempt.
        self.change("ann", memberOf=["cn=Other,ou=groups,dc=test"])
        self.assertEqual(self.sign_in("ann", "ann-pw")[0], 401)
        self.assertRaises(Error, self.ws.call, session, "directory", {})
        events = self.ws.call(self.owner, "audit", {})["events"]
        self.assertIn("directory access removed", [e["action"] for e in events])
        self.assertIn("LDAP updated", [e["action"] for e in events])
        self.assertNotIn(b"ann-pw", self.db.read_bytes())
        self.assertNotIn("ann-pw", json.dumps(events))

    def test_failures_and_throttling(self):
        self.assertEqual(self.sign_in("ann", "wrong")[0], 401)
        self.assertEqual(self.sign_in("nobody", "x")[0], 401)
        self.assertEqual(self.sign_in("bob", "bob-pw")[0], 401)
        self.assertEqual(self.sign_in("cy", "cy-pw")[0], 401)
        self.assertNotIn("uid=cy,ou=people,dc=test", self.binds)
        self.assertEqual(self.sign_in("a*", "ab-pw")[0], 401)
        self.assertEqual(self.sign_in("ann", "")[0], 400)
        self.assertEqual(self.sign_in(" ann", "ann-pw")[0], 400)
        self.assertEqual(self.sign_in("ann", "ann-pw", raw=b"[]")[0], 400)
        self.assertEqual([m["name"] for m in self.ws.call(self.owner, "directory", {})["members"]], ["Owner"])
        for _ in range(4):
            self.assertEqual(self.sign_in("ann", "wrong", "10.2.2.2")[0], 401)
        self.assertEqual(self.sign_in("ANN", "ann-pw", "10.3.3.3")[0], 429)
        self.assertEqual(self.sign_in("ab", "ab-pw", "10.3.3.3")[0], 200)
        for n in range(20):
            self.sign_in(f"user{n}", "wrong", "10.9.9.9")
        self.assertEqual(self.sign_in("ab", "ab-pw", "10.9.9.9")[0], 429)
        self.now += 61
        self.assertEqual(self.sign_in("ann", "ann-pw", "10.9.9.9")[0], 200)

    def test_directory_outage_is_not_a_failure(self):
        def down(user, password):
            raise OSError("unreachable")
        self.ws.ldap.connect = down
        for _ in range(6):
            self.assertEqual(self.sign_in("ann", "ann-pw")[0], 503)
        self.ws.ldap.connect = self.connect
        self.assertEqual(self.sign_in("ann", "ann-pw")[0], 200)

    def test_linked_local_member(self):
        self.ws = self.workspace(dict(self.config, FLUX_LDAP_JIT="0"))
        self.ws.ldap.connect = self.connect
        self.owner = self.ws.call(self.master, "login", {})["session"]
        local, _ = self.issue("Ann Local", "member", "Audio")
        self.assertEqual(self.sign_in("ann", "ann-pw")[0], 401)
        self.assertRaises(Error, self.ws.call, self.owner, "ldap-bind", {"member": local, "username": "nobody"})
        self.assertEqual(self.ws.call(self.owner, "ldap-bind", {"member": local, "username": "ann"}), {"mapped": True})
        self.assertRaises(Error, self.ws.call, self.owner, "ldap-bind", {"member": local, "username": "ann"})
        status, result = self.sign_in("ann", "ann-pw")
        ann = self.ws.call(result["key"], "login", {"remember": True})["session"]
        self.assertEqual(self.ws.call(ann, "directory", {})["me"], local)
        self.assertEqual(self.member("Ann Local")["team"], "Audio")
        self.ws.call(self.owner, "ldap-unbind", {"member": local})
        self.assertRaises(Error, self.ws.call, ann, "directory", {})
        self.assertEqual(self.sign_in("ann", "ann-pw")[0], 401)

    def test_admin_disable_and_sync(self):
        self.ws = self.workspace(dict(self.config, FLUX_LDAP_SYNC_MINUTES="1"))
        self.ws.ldap.connect = self.connect
        self.owner = self.ws.call(self.master, "login", {})["session"]
        session = self.ws.call(self.sign_in("ann", "ann-pw")[1]["key"], "login", {})["session"]
        ann = self.member("ann")["id"]
        _, member = self.issue("Plain", "member", "Support")
        self.assertRaises(Error, self.ws.call, member, "directory-disable", {"member": ann})
        self.ws.call(self.owner, "directory-disable", {"member": ann})
        self.assertRaises(Error, self.ws.call, session, "directory", {})
        self.assertEqual(self.sign_in("ann", "ann-pw")[0], 401)
        self.ws.call(self.owner, "directory-enable", {"member": ann})
        session = self.ws.call(self.sign_in("ann", "ann-pw")[1]["key"], "login", {})["session"]
        # Background checks apply directory changes between sign-ins.
        self.change("ann", memberOf=[OBSERVE])
        directory.tick(self.ws)
        self.assertEqual(self.member("ann")["role"], "viewer")
        self.change("ann", userAccountControl=["514"])
        directory.tick(self.ws)
        self.ws.call(session, "directory", {})
        self.now += 61
        directory.tick(self.ws)
        self.assertRaises(Error, self.ws.call, session, "directory", {})

    def test_disable_revokes(self):
        # directory-disable ends the account like a revoke, so features drop what they keep for it.
        self.ws = self.workspace(dict(self.config, FLUX_LDAP_SYNC_MINUTES="1"))
        self.ws.ldap.connect = self.connect
        self.owner = self.ws.call(self.master, "login", {})["session"]
        revoked, emit = [], self.ws.extensions.emit
        def record(ws, kind, data):
            if kind == "member" and data["action"] == "revoke":
                revoked.append(data["id"])
            emit(ws, kind, data)
        self.ws.extensions.emit = record
        self.ws.call(self.owner, "unattended-policy", {"enabled": True, "mfa": False})
        session = self.ws.call(self.sign_in("ann", "ann-pw")[1]["key"], "login", {})["session"]
        ann = self.member("ann")["id"]
        self.ws.call(session, "unattended-report", dict(installation="ab" * 16, enabled=True, name="Laptop",
                                                        groups=["Support"], members=[], control=False))
        computers = lambda: self.ws.db.execute("SELECT COUNT(*) FROM unattended_hosts WHERE owner=?",
                                               (ann,)).fetchone()[0]
        # A background check only ends the sign-ins of an account that the directory disabled. It stays a member.
        self.change("ann", userAccountControl=["514"])
        directory.tick(self.ws)
        self.assertRaises(Error, self.ws.call, session, "directory", {})
        self.assertEqual((computers(), revoked), (1, []))
        self.ws.call(self.owner, "directory-disable", {"member": ann})
        self.assertEqual((computers(), revoked), (0, [ann]))
        # Later checks skip the disabled account, so it is revoked once.
        self.now += 61
        directory.tick(self.ws)
        self.assertEqual(revoked, [ann])

    def test_configuration(self):
        for bad in (dict(FLUX_LDAP_URL="ldap://ldap.test"), dict(FLUX_LDAP_STARTTLS="1"),
                    dict(FLUX_LDAP_URL="ldaps://user@ldap.test"), dict(LDAP_SECRET=""),
                    dict(FLUX_LDAP_GROUPS="{}"), dict(FLUX_LDAP_GROUPS=json.dumps({DESK: {"role": "admin", "team": "X"}})),
                    dict(FLUX_LDAP_FILTER="(uid=fixed)"), dict(FLUX_LDAP_ID_ATTRIBUTE="bad attr"),
                    dict(FLUX_LDAP_CA="/missing/ca.pem")):
            self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, **bad))
        started = Workspace(":memory:", config=dict(self.config, FLUX_LDAP_URL="ldap://ldap.test:1389", FLUX_LDAP_STARTTLS="1"))
        self.addCleanup(started.db.close)
        self.assertEqual((started.ldap.port, started.ldap.starttls), (1389, True))


@unittest.skipIf(ldap3 is None, "ldap3 is not installed")
class Certificates(unittest.TestCase):
    def test_addresses_and_names_are_verified(self):
        # From Python 3.12 ldap3 compares DNS names only, so ldaps://<address> always failed (found with GLAuth).
        try:
            from cryptography import x509
            from cryptography.hazmat.primitives import hashes, serialization
            from cryptography.hazmat.primitives.asymmetric import ec
        except ImportError:
            self.skipTest("cryptography is not installed")
        import datetime, ipaddress, socket, ssl, threading
        from team.identity import ldap_tls
        key = ec.generate_private_key(ec.SECP256R1())
        name = x509.Name([x509.NameAttribute(x509.oid.NameOID.COMMON_NAME, "directory")])
        now = datetime.datetime.now(datetime.timezone.utc)
        cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
                .serial_number(1).not_valid_before(now - datetime.timedelta(hours=1))
                .not_valid_after(now + datetime.timedelta(hours=1))
                .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]), False)
                .add_extension(x509.BasicConstraints(ca=True, path_length=None), True).sign(key, hashes.SHA256()))
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        pem, private = pathlib.Path(temp.name, "cert.pem"), pathlib.Path(temp.name, "key.pem")
        pem.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
        private.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                              serialization.NoEncryption()))
        server = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH)
        server.load_cert_chain(pem, private)
        listener = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(listener.close)

        def answer():
            for _ in range(2):
                raw, _ = listener.accept()
                try:
                    server.wrap_socket(raw, server_side=True).close()
                except (OSError, ssl.SSLError):
                    raw.close()
        threading.Thread(target=answer, daemon=True).start()
        results = []
        for expected in ("127.0.0.1", "127.0.0.2"):
            conn = ldap3.Connection(ldap3.Server("127.0.0.1", port=listener.getsockname()[1], use_ssl=True,
                                                 tls=ldap_tls(ldap3, str(pem), expected), get_info=ldap3.NONE,
                                                 connect_timeout=5))
            try:
                conn.open()
                results.append(True)
            except ldap3.core.exceptions.LDAPException:
                results.append(False)
            finally:
                conn.unbind()
        self.assertEqual(results, [True, False])


if __name__ == "__main__":
    unittest.main()
