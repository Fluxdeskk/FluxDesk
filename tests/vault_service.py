import base64
import json
import os
import pathlib
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import vault

try:
    import cryptography  # noqa: F401
except ImportError:
    cryptography = None
try:
    import ldap3
    from ldap3.core.exceptions import LDAPSocketOpenError, LDAPSocketReceiveError
except ImportError:
    ldap3 = None

GROUPS = '{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'


def new_key():
    return base64.urlsafe_b64encode(os.urandom(32)).decode().rstrip("=")


def encoded(password):
    # Active Directory stores unicodePwd as the quoted password in UTF-16LE.
    return ('"%s"' % password).encode("utf-16-le")


class Base(unittest.TestCase):
    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = pathlib.Path(temp.name) / "vault.sqlite"
        self.key = new_key()
        self.ws = self.open(FLUX_VAULT_KEY=self.key)
        self.master = self.ws.initialize("Studio", "Owner")
        self.owner = self.login(self.master)

    def open(self, **config):
        ws = Workspace(self.path, lambda: self.now, dict(FLUX_GROUP_PARENTS=GROUPS, **config))
        self.addCleanup(ws.db.close)
        return ws

    def login(self, key):
        return self.ws.call(key, "login", {})["session"]

    def issue(self, name, role="member", team="Audio", **extra):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=team, days=0, **extra))
        user["key"] = self.login(user["key"])
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)


class Configuration(Base):
    def test_settings(self):
        self.ws.db.close()
        for bad in ("short", self.key[:-2], new_key() + "!", base64.b64encode(os.urandom(31)).decode()):
            self.assertRaises(Error, Workspace, self.path, config=dict(FLUX_VAULT_KEY=bad))
        self.assertRaises(Error, Workspace, self.path, config=dict(FLUX_VAULT_OLD_KEYS=self.key))
        ws = Workspace(self.path, lambda: self.now, {})
        self.addCleanup(ws.db.close)
        owner = ws.call(self.master, "login", {})["session"]
        self.assertNotIn("vault", ws.call(owner, "directory", {})["features"])
        with self.assertRaises(Error) as missing:
            ws.call(owner, "vault-list", {})
        self.assertEqual(missing.exception.status, 404)

    def test_missing_dependency(self):
        self.assertEqual(self.call(self.owner, "directory")["features"]["vault"], {"enabled": True})
        with patch.dict(sys.modules, {"cryptography.hazmat.primitives.ciphers.aead": None}):
            with self.assertRaises(Error) as save:
                self.call(self.owner, "vault-save", name="Router", kind="password", secret="pw")
            self.assertEqual(save.exception.status, 503)
            self.assertIn("dependencies", str(save.exception))
            with self.assertRaises(Error) as checkout:
                self.call(self.owner, "vault-checkout", id=1, reason="Maintenance")
            self.assertIn(checkout.exception.status, (404, 503))
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM vault_entries").fetchone()[0], 0)


@unittest.skipUnless(cryptography, "cryptography is not installed")
class Vault(Base):
    def entry(self, secret="correct horse battery", **extra):
        body = dict(name="Router admin", kind="password", username="admin", target="10.0.0.1",
                    groups=["Audio"], minutes=30, secret=secret)
        body.update(extra)
        return self.call(self.owner, "vault-save", **body)["id"]

    def checkout(self, user, eid, reason="Fix the router", **extra):
        return self.call(user, "vault-checkout", id=eid, reason=reason, **extra)

    def test_roundtrip_storage_and_audit(self):
        secret = "correct horse battery staple 42"
        eid = self.entry(secret)
        mixer = self.issue("Mixer", team="Mix")
        listed = self.call(mixer, "vault-list")["entries"]
        self.assertEqual([e["id"] for e in listed], [eid])
        self.assertNotIn("members", listed[0])
        self.assertNotIn(secret, str(listed))
        released = self.checkout(mixer, eid)
        self.assertEqual((released["state"], released["secret"]), ("released", secret))
        self.assertEqual(released["until"], self.now + 1800)
        self.ws.db.commit()
        self.assertNotIn(secret.encode(), self.path.read_bytes())
        events = self.call(self.owner, "audit")["events"]
        self.assertIn("vault checkout", [e["action"] for e in events])
        self.assertIn("Fix the router", str(events))
        self.assertNotIn(secret, str(events))
        note = self.call(self.owner, "vault-save", name="Recovery", kind="ssh-key", members=[mixer["id"]],
                         secret="-----BEGIN KEY-----\nabc\n-----END KEY-----\n")["id"]
        self.assertIn("\n", self.checkout(mixer, note)["secret"])
        self.assertRaises(Error, self.call, self.owner, "vault-save", name="Bad", kind="password", secret="a\nb")
        self.assertRaises(Error, self.call, self.owner, "vault-save", name="Big", kind="note", secret="x" * 16385)
        self.assertRaises(Error, self.call, self.owner, "vault-save", name="router ADMIN", kind="password", secret="x")

    def test_tampering(self):
        eid = self.entry()
        with self.ws.db:
            blob = bytearray(self.ws.db.execute("SELECT secret FROM vault_entries WHERE id=?", (eid,)).fetchone()[0])
            blob[-1] ^= 1
            self.ws.db.execute("UPDATE vault_entries SET secret=? WHERE id=?", (bytes(blob), eid))
        with self.assertRaises(Error) as broken:
            self.checkout(self.owner, eid)
        self.assertEqual(broken.exception.status, 503)
        other = self.entry(name="Switch")
        with self.ws.db:
            # Moving a valid ciphertext to another entry or version must fail as well.
            moved = self.ws.db.execute("SELECT secret FROM vault_entries WHERE id=?", (other,)).fetchone()[0]
            self.ws.db.execute("UPDATE vault_entries SET secret=? WHERE id=?", (moved, eid))
        self.assertRaises(Error, self.checkout, self.owner, eid)
        with self.ws.db:
            self.ws.db.execute("UPDATE vault_entries SET version=2 WHERE id=?", (other,))
        self.assertRaises(Error, self.checkout, self.owner, other)

    def test_entries_stay_in_their_workspace(self):
        # The workspaces of a provider share FLUX_VAULT_KEY and number their entries from 1. A value copied from
        # another workspace's database must not open here.
        eid = self.entry("this workspace")
        other = Workspace(self.path.with_name("other.sqlite"), lambda: self.now, dict(FLUX_VAULT_KEY=self.key))
        self.addCleanup(other.db.close)
        boss = other.call(other.initialize("Other", "Owner"), "login", {})["session"]
        self.assertEqual(other.call(boss, "vault-save", dict(name="Router", kind="password", secret="elsewhere"))["id"], eid)
        copied = other.db.execute("SELECT key_id,secret FROM vault_entries WHERE id=?", (eid,)).fetchone()
        with self.ws.db:
            self.ws.db.execute("UPDATE vault_entries SET key_id=?,secret=? WHERE id=?", (*copied, eid))
        with self.assertRaises(Error) as moved:
            self.checkout(self.owner, eid)
        self.assertEqual(moved.exception.status, 503)

    def test_upgrade_reseals_once(self):
        # Values sealed before entries were bound to their workspace (format 1) are resealed at the next start.
        from cryptography.hazmat.primitives.ciphers.aead import AESGCM
        key = base64.urlsafe_b64decode(self.key + "=")
        first, second, broken = self.entry("first value"), self.entry("second value", name="Second"), self.entry(name="Broken")
        self.call(self.owner, "vault-rotate", id=second, secret="second rotated")
        with self.ws.db:
            for eid, version, column, value in ((first, 1, "secret", "first value"), (second, 1, "previous", "second value"),
                                                (second, 2, "secret", "second rotated"), (broken, 1, "secret", "lost")):
                nonce = os.urandom(12)
                blob = nonce + AESGCM(key).encrypt(nonce, value.encode(),
                                                   f"fluxdesk-vault-v1|{eid}|{version}|{vault.key_id(key)}".encode())
                blob = blob[:-1] + bytes([blob[-1] ^ (eid == broken)])
                self.ws.db.execute(f"UPDATE vault_entries SET {column}=? WHERE id=?", (blob, eid))
            self.ws.db.execute("DELETE FROM vault_scope")

        def restart():
            self.ws.db.close()
            self.ws = self.open(FLUX_VAULT_KEY=self.key)
            self.owner = self.login(self.master)
            return [e["detail"] for e in self.call(self.owner, "audit")["events"] if e["action"] == "vault entries resealed"]

        def value(eid, **extra):
            found = self.checkout(self.owner, eid, **extra)
            if "checkout" in found:
                self.call(self.owner, "vault-checkin", checkout=found["checkout"])
            return found["secret"]
        for _ in range(2):
            self.assertEqual(restart(), ["2 entries · 1 failed the integrity check"])
            self.assertEqual((value(first), value(second), value(second, previous=True)),
                             ("first value", "second rotated", "second value"))
            with self.assertRaises(Error) as tampered:
                value(broken)
            self.assertEqual(tampered.exception.status, 503)
        for secret in ("first value", "second value", "second rotated"):
            self.assertNotIn(secret, str(self.call(self.owner, "audit")))
        # Without its identity the database does not fall back to format 1. Nothing opens any more.
        with self.ws.db:
            self.ws.db.execute("DELETE FROM vault_scope")
        self.assertEqual(restart()[0], "0 entries · 3 failed the integrity check")
        for eid in (first, second):
            self.assertRaises(Error, value, eid)

    def test_access_by_group_and_member(self):
        eid = self.entry(groups=["Studio"])
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        outsider = self.issue("Sales", team="Sales")
        # A department administrator only gets entries granted to a group it belongs to.
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        self.assertEqual(self.checkout(mixer, eid)["state"], "released")
        self.call(mixer, "vault-checkin", id=eid)
        self.assertEqual(self.checkout(editor, eid)["state"], "released")
        for user in (outsider, lead):
            with self.assertRaises(Error) as hidden:
                self.checkout(user, eid)
            self.assertEqual(hidden.exception.status, 404)
            self.assertEqual(self.call(user, "vault-list")["entries"], [])
        direct = self.entry(name="Desk", groups=[], members=[outsider["id"]])
        self.assertEqual(self.checkout(outsider, direct)["state"], "released")
        self.assertRaises(Error, self.call, lead, "vault-save", name="Lead", kind="note", secret="x")
        self.assertRaises(Error, self.call, mixer, "vault-history")
        self.assertRaises(Error, self.call, self.owner, "vault-save", name="X", kind="note", secret="x", members=[999])

    def test_exclusive_and_checkin(self):
        eid = self.entry()
        first, second = self.issue("First"), self.issue("Second")
        self.checkout(first, eid)
        for user in (first, second):
            with self.assertRaises(Error) as busy:
                self.checkout(user, eid)
            self.assertEqual(busy.exception.status, 409)
        state = self.call(self.owner, "vault-list")["entries"][0]
        self.assertEqual((state["checkouts"], state["holders"][0]["member"]), (1, first["id"]))
        self.assertRaises(Error, self.call, second, "vault-checkin", id=eid)
        self.call(first, "vault-checkin", id=eid)
        self.assertEqual(self.checkout(second, eid)["state"], "released")
        checkout = self.call(self.owner, "vault-list")["entries"][0]["holders"][0]["checkout"]
        self.call(self.owner, "vault-checkin", checkout=checkout)
        shared = self.entry(name="Wiki", exclusive=False)
        self.checkout(first, shared)
        self.checkout(second, shared)
        self.assertEqual(self.call(first, "vault-list")["entries"][1]["checkouts"], 2)

    def test_approval_flow(self):
        eid = self.entry(approval=True, groups=["Studio"])
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        lead = self.issue("Audio Lead", role="admin", team="Audio", scope="Audio")
        admin = self.issue("Admin", role="admin", team="Studio")
        request = self.checkout(mixer, eid)
        self.assertEqual(request["state"], "requested")
        self.assertEqual(self.checkout(mixer, eid, reason="again")["request"], request["request"])
        self.assertEqual([a["id"] for a in self.call(lead, "vault-list")["approvals"]], [request["request"]])
        other = self.checkout(editor, eid)["request"]
        self.assertRaises(Error, self.call, lead, "vault-approve", request=other, approve=True)
        self.call(admin, "vault-approve", request=other, approve=False)
        self.assertRaises(Error, self.call, admin, "vault-approve", request=other, approve=True)
        own = self.checkout(admin, eid)["request"]
        self.assertRaises(Error, self.call, admin, "vault-approve", request=own, approve=True)
        self.call(self.owner, "vault-approve", request=own, approve=True)
        self.call(lead, "vault-approve", request=request["request"], approve=True)
        self.now += vault.APPROVAL_SECONDS + 1
        self.assertEqual(self.checkout(mixer, eid, reason="Fresh")["state"], "requested")
        fresh = self.call(mixer, "vault-list")["requests"][0]["id"]
        self.call(lead, "vault-approve", request=fresh, approve=True)
        released = self.checkout(mixer, eid)
        self.assertEqual((released["state"], released["checkout"]), ("released", fresh))
        again = self.checkout(admin, eid)["request"]
        self.call(self.owner, "vault-approve", request=again, approve=True)
        with self.assertRaises(Error) as busy:
            self.checkout(admin, eid)
        self.assertEqual(busy.exception.status, 409)
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        for action in ("vault checkout requested", "vault checkout approved", "vault checkout denied", "vault checkout"):
            self.assertIn(action, actions)

    def test_department_skips_administrators(self):
        eid = self.entry(approval=True, groups=["Studio"])
        boss = self.issue("Boss", role="admin", team="Audio")
        lead = self.issue("Audio Lead", role="admin", team="Audio", scope="Audio")
        request = self.checkout(boss, eid)["request"]
        self.assertEqual(self.call(lead, "vault-list")["approvals"], [])
        self.assertRaises(Error, self.call, lead, "vault-approve", request=request, approve=True)
        self.assertEqual(self.checkout(boss, eid)["state"], "requested")

    def test_expiry_and_due(self):
        eid = self.entry(rotateOnCheckin=True, minutes=5, rotateDays=30)
        mixer = self.issue("Mixer", team="Mix")
        self.checkout(mixer, eid)
        self.now += 301
        vault.tick(self.ws)
        row = self.ws.db.execute("SELECT state,ended FROM vault_checkouts").fetchone()
        self.assertEqual((row["state"], row["ended"]), ("expired", 100300))
        self.assertTrue(self.call(self.owner, "vault-list")["entries"][0]["due"])
        self.assertIn("vault checkout expired", [e["action"] for e in self.call(self.owner, "audit")["events"]])
        aging = self.entry(name="Aging", rotateDays=1)
        self.assertFalse(self.call(self.owner, "vault-list")["entries"][0]["due"])
        self.now += 86400
        self.owner = self.login(self.master)
        self.assertTrue(next(e for e in self.call(self.owner, "vault-list")["entries"] if e["id"] == aging)["due"])

    def test_rotation(self):
        eid = self.entry("old password value")
        mixer = self.issue("Mixer", team="Mix")
        self.assertRaises(Error, self.call, mixer, "vault-rotate", id=eid)
        self.assertRaises(Error, self.call, self.owner, "vault-rotate", id=eid, generate={"length": 8})
        self.assertRaises(Error, self.call, self.owner, "vault-rotate", id=eid, generate={"classes": ["emoji"]})
        rotated = self.call(self.owner, "vault-rotate", id=eid, generate={"length": 20, "classes": ["digits", "upper"]})
        value = rotated["secret"]
        self.assertEqual((rotated["version"], len(value)), (2, 20))
        self.assertTrue(value.isalnum() and any(c.isdigit() for c in value) and any(c.isupper() for c in value))
        self.assertRaises(Error, self.call, self.owner, "vault-rotate", id=eid, secret="again")
        self.assertTrue(self.call(self.owner, "vault-list")["entries"][0]["pending"])
        self.assertRaises(Error, self.checkout, mixer, eid, previous=True)
        earlier = self.checkout(self.owner, eid, previous=True)
        self.assertEqual((earlier["secret"], earlier["version"]), ("old password value", 1))
        self.assertEqual(self.checkout(mixer, eid)["secret"], value)
        self.call(self.owner, "vault-confirm", id=eid)
        self.assertRaises(Error, self.call, self.owner, "vault-confirm", id=eid)
        self.assertRaises(Error, self.checkout, self.owner, eid, previous=True)
        self.assertIsNone(self.ws.db.execute("SELECT previous FROM vault_entries").fetchone()[0])
        rotation = self.call(self.owner, "vault-history", id=eid)["rotations"][0]
        self.assertEqual((rotation["version"], rotation["method"], rotation["confirmer"]), (2, "generated", 1))
        key = self.call(self.owner, "vault-save", name="Deploy key", kind="ssh-key", secret="key one")["id"]
        self.assertRaises(Error, self.call, self.owner, "vault-rotate", id=key)
        self.assertEqual(self.call(self.owner, "vault-rotate", id=key, secret="key two"), {"version": 2})
        self.ws.db.commit()
        raw = self.path.read_bytes()
        for secret in (value, "old password value", "key two"):
            self.assertNotIn(secret.encode(), raw)
            self.assertNotIn(secret, str(self.call(self.owner, "audit")))

    def test_typed_into_session(self):
        eid = self.entry("typed secret value")
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        checkout = self.checkout(mixer, eid)["checkout"]
        self.assertEqual(self.call(mixer, "vault-type", checkout=checkout), {})
        for user, value in ((editor, checkout), (self.owner, checkout), (mixer, str(checkout)), (mixer, None),
                            (mixer, checkout + 99), (mixer, True)):
            self.assertRaises(Error, self.call, user, "vault-type", checkout=value)
        self.assertRaises(Error, self.call, mixer, "vault-type", id=eid)
        # Access that ends after the checkout also ends typing.
        self.call(self.owner, "vault-save", id=eid, name="Router admin", kind="password", groups=["Edit"], minutes=30)
        with self.assertRaises(Error) as withdrawn:
            self.call(mixer, "vault-type", checkout=checkout)
        self.assertEqual(withdrawn.exception.status, 404)
        self.call(self.owner, "vault-save", id=eid, name="Router admin", kind="password", groups=["Audio"], minutes=30)
        self.call(mixer, "vault-checkin", id=eid)
        self.assertRaises(Error, self.call, mixer, "vault-type", checkout=checkout)
        again = self.checkout(mixer, eid)["checkout"]
        self.now += 1801
        with self.assertRaises(Error) as expired:
            self.call(mixer, "vault-type", checkout=again)
        self.assertEqual(expired.exception.status, 409)
        events = self.call(self.owner, "audit")["events"]
        self.assertEqual([e["detail"] for e in events if e["action"] == "vault secret typed"], [f"{eid} · checkout {checkout}"])
        self.assertNotIn("typed secret value", str(events))

    def test_history_scope(self):
        eid = self.entry(groups=["Studio"])
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        lead = self.issue("Audio Lead", role="admin", team="Audio", scope="Audio")
        self.checkout(mixer, eid)
        self.call(mixer, "vault-checkin", id=eid)
        self.checkout(editor, eid)
        self.assertEqual([c["member"] for c in self.call(lead, "vault-history")["checkouts"]], [mixer["id"]])
        self.assertEqual(self.call(lead, "vault-history")["rotations"], [])
        self.assertEqual(len(self.call(self.owner, "vault-history")["checkouts"]), 2)
        self.call(self.owner, "vault-delete", id=eid)
        self.assertEqual(self.ws.db.execute("SELECT state FROM vault_checkouts ORDER BY id DESC").fetchone()[0], "cancelled")
        self.assertEqual(self.call(self.owner, "vault-history")["checkouts"][0]["name"], None)

    def test_rekey(self):
        first = self.entry("first secret")
        second = self.entry("second secret", name="Second")
        self.call(self.owner, "vault-rotate", id=second, secret="second rotated")
        self.ws.db.close()
        newer = new_key()
        self.assertRaises(Error, Workspace, self.path, config=dict(FLUX_VAULT_KEY=newer))
        self.ws = self.open(FLUX_VAULT_KEY=newer, FLUX_VAULT_OLD_KEYS=" " + self.key + " ")
        self.owner = self.login(self.master)
        self.assertEqual(self.checkout(self.owner, first)["secret"], "first secret")
        member = self.issue("Member")
        self.assertRaises(Error, self.call, member, "vault-rekey")
        self.assertEqual(self.call(self.owner, "vault-rekey"), {"updated": 2})
        self.assertEqual(self.call(self.owner, "vault-rekey"), {"updated": 0})
        self.ws.db.close()
        self.ws = self.open(FLUX_VAULT_KEY=newer)
        self.owner = self.login(self.master)
        self.call(self.owner, "vault-checkin", id=first)
        self.assertEqual(self.checkout(self.owner, first)["secret"], "first secret")
        self.assertEqual(self.checkout(self.owner, second, previous=True)["secret"], "second secret")
        self.assertEqual(self.checkout(self.owner, second)["secret"], "second rotated")


@unittest.skipUnless(cryptography and ldap3, "cryptography or ldap3 is not installed")
class Directory(Base):
    """Target rotation against ldap3's offline MOCK_SYNC directory. No real server is contacted."""
    ACCOUNT = "cn=Backup,ou=Service,dc=test"
    SPEC = {"corp": {"url": "ldaps://dc.test", "kind": "ad", "bindDn": "cn=rotator,dc=test", "passwordEnv": "ROTATOR"},
            "self": {"url": "ldap://dc.test", "starttls": True, "kind": "ad"},
            "openldap": {"url": "ldaps://ldap.test:1636", "kind": "ldap"}}
    BASES = {"corp": ["ou=Service,dc=test"], "self": ["OU=Service, DC=Test"], "openldap": ["ou=Service,dc=test"]}

    def setUp(self):
        super().setUp()
        self.reopen(FLUX_VAULT_LDAP_BASES=json.dumps(self.BASES))
        self.server = ldap3.Server("dc.test", get_info=ldap3.NONE)
        seed = ldap3.Connection(self.server, client_strategy=ldap3.MOCK_SYNC)
        seed.strategy.add_entry("cn=rotator,dc=test", {"userPassword": "rotator-secret", "objectClass": ["person"]})
        for dn in (self.ACCOUNT, "cn=Administrator,cn=Users,dc=test"):
            seed.strategy.add_entry(dn, {"userPassword": "old password", "unicodePwd": encoded("old password"),
                                         "objectClass": ["person"]})
        self.binds, self.down = [], False

    def reopen(self, **config):
        self.ws.db.close()
        self.ws = self.open(FLUX_VAULT_KEY=self.key, FLUX_VAULT_LDAP=json.dumps(self.SPEC), ROTATOR="rotator-secret",
                            **config)
        self.owner = self.login(self.master)
        for target in self.ws.vault.targets.values():
            target.connect = self.connect

    def connect(self, user, password):
        assert not self.ws.lock.locked(), "Directory request while holding the workspace lock"
        if self.down:
            raise LDAPSocketOpenError("unreachable")
        self.binds.append(user)
        return ldap3.Connection(self.server, user=user, password=password, client_strategy=ldap3.MOCK_SYNC)

    def entry(self, directory="corp", secret="old password", name="Backup"):
        return self.call(self.owner, "vault-save", name=name, kind="password", secret=secret,
                         account={"directory": directory, "dn": self.ACCOUNT})["id"]

    def secret(self, eid):
        value = self.call(self.owner, "vault-checkout", id=eid, reason="Check")["secret"]
        self.call(self.owner, "vault-checkin", id=eid)
        return value

    def account(self, attribute="unicodePwd"):
        return self.server.dit[self.ACCOUNT][attribute]

    def events(self, action):
        return [e["detail"] for e in self.call(self.owner, "audit")["events"] if e["action"] == action]

    def test_service_account_reset(self):
        eid = self.entry()
        listed = self.call(self.owner, "vault-list")["entries"][0]
        self.assertEqual((listed["directory"], listed["account"], listed["rotating"]),
                         (True, {"directory": "corp", "dn": self.ACCOUNT}, False))
        self.assertEqual(self.call(self.owner, "directory")["features"]["vault"]["directories"], ["corp", "openldap", "self"])
        member = self.issue("Member")
        self.assertNotIn("directories", self.call(member, "directory")["features"]["vault"])
        self.assertRaises(Error, self.call, member, "vault-rotate-target", id=eid)
        self.assertEqual(self.call(self.owner, "vault-rotate-target", id=eid, generate={"length": 24}),
                         {"version": 2, "rotated": self.now})
        value = self.secret(eid)
        self.assertEqual((len(value), self.account()), (24, [encoded(value)]))
        self.assertEqual(self.binds, ["cn=rotator,dc=test"])
        rotation = self.call(self.owner, "vault-history", id=eid)["rotations"][0]
        self.assertEqual((rotation["version"], rotation["method"], rotation["confirmed"]), (2, "directory", self.now))
        self.assertFalse(self.call(self.owner, "vault-list")["entries"][0]["pending"])
        self.assertEqual(self.events("vault target rotated"), [f"{eid} · version 2 · corp"])
        self.assertNotIn(value, str(self.call(self.owner, "audit")))
        self.ws.db.commit()
        self.assertNotIn(value.encode(), self.path.read_bytes())

    def test_self_service_change(self):
        eid = self.entry("self")
        self.call(self.owner, "vault-rotate-target", id=eid)
        value = self.secret(eid)
        self.assertEqual((self.account(), self.binds), ([encoded(value)], [self.ACCOUNT]))
        # The account no longer accepts the stored password, so nothing changes.
        self.server.dit[self.ACCOUNT]["userPassword"] = [b"changed elsewhere"]
        with self.assertRaises(Error) as refused:
            self.call(self.owner, "vault-rotate-target", id=eid)
        self.assertEqual(refused.exception.status, 409)
        self.assertIn("invalidCredentials", str(refused.exception))
        self.assertEqual((self.secret(eid), self.account()), (value, [encoded(value)]))
        self.assertEqual(self.events("vault target rotation failed"), [f"{eid} · self · stored password invalidCredentials"])

    def test_failures_keep_old_password(self):
        eid = self.entry()
        self.down = True
        with self.assertRaises(Error) as unavailable:
            self.call(self.owner, "vault-rotate-target", id=eid)
        self.assertEqual(unavailable.exception.status, 503)
        self.down = False
        # The offline directory does not implement RFC 3062, so it declines like a server without the extension.
        other = self.entry("openldap", name="Other")
        with self.assertRaises(Error) as declined:
            self.call(self.owner, "vault-rotate-target", id=other)
        self.assertEqual(declined.exception.status, 409)
        self.assertIn("unwillingToPerform", str(declined.exception))
        for item in (eid, other):
            self.assertEqual(self.secret(item), "old password")
        self.assertEqual(self.account(), [encoded("old password")])
        rows = self.ws.db.execute("SELECT version,staged,staged_key,pending FROM vault_entries").fetchall()
        self.assertEqual([tuple(r) for r in rows], [(1, None, None, 0)] * 2)
        self.assertEqual(self.events("vault target rotation failed"),
                         [f"{other} · openldap · unwillingToPerform", f"{eid} · corp · unavailable"])
        self.assertEqual(self.call(self.owner, "vault-history")["rotations"], [])

    def test_password_modify_operation(self):
        eid = self.entry("openldap")

        def modify(extend, user=None, old_password=None, new_password=None, **_):
            stored = self.server.dit[self.ACCOUNT]
            if user != self.ACCOUNT or [old_password.encode()] != stored["userPassword"]:
                return False
            stored["userPassword"] = [new_password.encode()]
            return True
        with patch("ldap3.extend.StandardExtendedOperations.modify_password", modify):
            self.call(self.owner, "vault-rotate-target", id=eid)
            first = self.secret(eid)
            self.assertEqual(self.account("userPassword"), [first.encode()])
            # Without a service account the next rotation signs in with the value the vault holds now.
            self.assertEqual(self.call(self.owner, "vault-rotate-target", id=eid)["version"], 3)
        self.assertEqual(self.account("userPassword"), [self.secret(eid).encode()])
        self.assertNotEqual(self.secret(eid), first)

    def test_lost_answer(self):
        eid = self.entry("self")

        def lost(extend, user, new_password, old_password=None, controls=None, probe=True):
            # The directory applies the change, then the connection drops before the answer.
            self.server.dit[self.ACCOUNT].update(unicodePwd=[encoded(new_password)], userPassword=[new_password.encode()])
            self.down = not probe
            raise LDAPSocketReceiveError("connection reset")
        with patch("ldap3.extend.MicrosoftExtendedOperations.modify_password", lost):
            self.assertEqual(self.call(self.owner, "vault-rotate-target", id=eid)["version"], 2)
        applied = self.secret(eid)
        self.assertEqual(self.account(), [encoded(applied)])
        with patch("ldap3.extend.MicrosoftExtendedOperations.modify_password",
                   lambda *args, **kw: lost(*args, probe=False, **kw)):
            with self.assertRaises(Error) as silent:
                self.call(self.owner, "vault-rotate-target", id=eid)
        self.assertEqual(silent.exception.status, 504)
        self.down = False
        # The old value stays current. The sealed new one is the other way in for the next attempt.
        self.assertEqual(self.secret(eid), applied)
        self.assertNotEqual(self.account(), [encoded(applied)])
        self.assertEqual(self.events("vault target rotation unconfirmed"), [f"{eid} · self"])
        self.assertEqual(self.call(self.owner, "vault-rotate-target", id=eid)["version"], 3)
        self.assertEqual(self.account(), [encoded(self.secret(eid))])

    def test_guards_and_crash(self):
        eid = self.entry()
        # The action committed its sealed value, but the network step has not run yet.
        pending = self.ws.dispatch(self.owner, "vault-rotate-target", {"id": eid}, None, None)
        self.assertTrue(callable(pending))
        self.assertTrue(self.call(self.owner, "vault-list")["entries"][0]["rotating"])
        for action, body in (("vault-rotate-target", {}), ("vault-rotate", {"secret": "manual"}), ("vault-delete", {}),
                             ("vault-rekey", {})):
            with self.assertRaises(Error) as busy:
                self.call(self.owner, action, id=eid, **body)
            self.assertEqual(busy.exception.status, 409)
        self.assertEqual(pending(), {"version": 2, "rotated": self.now})
        value = self.secret(eid)
        self.assertEqual(self.account(), [encoded(value)])
        # A service that stopped before the answer leaves a sealed value that a later rotation supersedes.
        self.ws.dispatch(self.owner, "vault-rotate-target", {"id": eid}, None, None)
        self.now += vault.STAGE_SECONDS + 1
        self.owner = self.login(self.master)
        self.assertEqual(self.secret(eid), value)
        self.assertEqual(self.call(self.owner, "vault-rotate-target", id=eid)["version"], 3)
        self.assertEqual(self.account(), [encoded(self.secret(eid))])

    def test_base_dns(self):
        # The service account may reset any password, a domain administrator's too. The vault changes only accounts
        # at or below a base in FLUX_VAULT_LDAP_BASES, compared RDN by RDN rather than as a string suffix.
        administrator = "cn=Administrator,cn=Users,dc=test"
        for dn in (administrator, "cn=Backup\\,ou=Service,dc=test", "cn=Backup,ou=Fakeou=Service,dc=test",
                   "cn=Backup,ou=Service,dc=test,dc=evil", "cn=Backup,ou=Service+l=x,dc=test", "cn=#0402,ou=Service,dc=test",
                   'cn="Backup",ou=Service,dc=test', "cn=Backup;ou=Service,dc=test", "<SID=S-1-5-21-1-500>,ou=Service,dc=test",
                   "cn=Backup,,ou=Service,dc=test", "cn=Backup,ou=Service,dc=test,", "cn=Backup,2.5.4.11=Service,dc=test"):
            with self.subTest(dn=dn):
                with self.assertRaises(Error) as outside:
                    self.call(self.owner, "vault-save", name="Outside", kind="password", secret="pw",
                              account={"directory": "corp", "dn": dn})
                self.assertEqual(outside.exception.status, 400)
        for number, dn in enumerate(("CN=Backup,OU=SERVICE,DC=Test", "cn=Backup, ou=Service , dc=test", "ou=Service,dc=test",
                                     "cn=Back\\2cup,ou=Serv\\69ce,dc=test", "uid=b+cn=Backup,ou=Service,dc=test")):
            self.call(self.owner, "vault-save", name=f"Inside {number}", kind="password", secret="pw",
                      account={"directory": "self", "dn": dn})
        # Entries saved earlier, or before the bases changed, are checked again before any connection.
        eid, admin = self.entry(), self.entry(name="Administrator")
        with self.ws.db:
            self.ws.db.execute("UPDATE vault_entries SET account=? WHERE id=?",
                               (json.dumps({"directory": "corp", "dn": administrator}), admin))
        with self.assertRaises(Error) as refused:
            self.call(self.owner, "vault-rotate-target", id=admin)
        self.assertEqual(refused.exception.status, 409)
        self.reopen(FLUX_VAULT_LDAP_BASES=json.dumps({"corp": ["ou=Other,dc=test"]}))
        self.assertRaises(Error, self.call, self.owner, "vault-rotate-target", id=eid)
        # Without the setting no account can be linked or changed.
        self.reopen()
        self.assertRaises(Error, self.call, self.owner, "vault-rotate-target", id=eid)
        self.assertRaises(Error, self.entry, name="Unlisted")
        self.assertEqual((self.binds, self.secret(eid)), ([], "old password"))
        self.assertEqual(self.server.dit[administrator]["unicodePwd"], [encoded("old password")])

    def test_validation(self):
        member = self.issue("Member")
        plain = self.call(self.owner, "vault-save", name="Plain", kind="password", secret="pw")["id"]
        self.assertRaises(Error, self.call, self.owner, "vault-rotate-target", id=plain)
        for account, kind in (({"directory": "corp", "dn": self.ACCOUNT}, "note"), ({"directory": "other", "dn": self.ACCOUNT}, "password"),
                              ({"directory": "corp", "dn": "cn=a\n,dc=test"}, "password"), ({"directory": "corp", "dn": "no equals"}, "password"),
                              ({"directory": "corp", "dn": " cn=a,dc=test"}, "password"), ({"directory": "corp"}, "password"),
                              ({"directory": "corp", "dn": "cn=" + "a" * 1022}, "password"), ("corp", "password"),
                              ({"directory": "corp", "dn": self.ACCOUNT, "extra": 1}, "password")):
            with self.assertRaises(Error) as invalid:
                self.call(self.owner, "vault-save", name="Bad", kind=kind, secret="pw", account=account)
            self.assertEqual(invalid.exception.status, 400)
        eid = self.entry()
        self.assertRaises(Error, self.call, self.owner, "vault-rotate-target", id=eid, generate={"length": 8})
        with patch.dict(sys.modules, {"ldap3": None}):
            with self.assertRaises(Error) as missing:
                self.call(self.owner, "vault-rotate-target", id=eid)
            self.assertEqual(missing.exception.status, 503)
        self.assertIsNone(self.ws.db.execute("SELECT staged FROM vault_entries WHERE id=?", (eid,)).fetchone()[0])
        self.assertRaises(Error, self.call, member, "vault-rotate-target", id=eid)
        key = dict(FLUX_VAULT_KEY=new_key(), ROTATOR="x")
        corp = self.SPEC["corp"]
        for bad in ("not json", "[]", "{}", json.dumps({"bad name!": corp}), json.dumps({f"d{i}": corp for i in range(21)}),
                    json.dumps({"x": dict(corp, url="http://dc.test")}), json.dumps({"x": dict(corp, url="ldap://dc.test")}),
                    json.dumps({"x": dict(corp, url="ldaps://dc.test", starttls=True)}),
                    json.dumps({"x": dict(corp, url="ldaps://user:pw@dc.test")}), json.dumps({"x": dict(corp, kind="nis")}),
                    json.dumps({"x": dict(corp, passwordEnv="MISSING")}), json.dumps({"x": dict(corp, ca="/missing/ca.pem")}),
                    json.dumps({"x": {"url": "ldaps://dc.test", "kind": "ad", "passwordEnv": "ROTATOR"}}),
                    json.dumps({"x": dict(corp, extra=1)}), json.dumps({"x": dict(corp, starttls="yes")})):
            with self.subTest(bad=bad):
                self.assertRaises(Error, Workspace, ":memory:", config=dict(key, FLUX_VAULT_LDAP=bad))
        self.assertRaises(Error, Workspace, ":memory:", config=dict(FLUX_VAULT_LDAP=json.dumps(self.SPEC)))
        spec, bases = json.dumps(self.SPEC), json.dumps(self.BASES)
        for bad in ("not json", "[]", json.dumps({"other": ["dc=test"]}), json.dumps({"corp": []}), json.dumps({"corp": "dc=test"}),
                    json.dumps({"corp": [5]}), json.dumps({"corp": ["no equals"]}), json.dumps({"corp": ["dc=test,"]}),
                    json.dumps({"corp": ["ou=#0101,dc=test"]}), json.dumps({"corp": ["ou=" + "a" * 1022]}),
                    json.dumps({"corp": [f"ou={i},dc=test" for i in range(21)]})):
            with self.subTest(bases=bad):
                self.assertRaises(Error, Workspace, ":memory:", config=dict(key, FLUX_VAULT_LDAP=spec, FLUX_VAULT_LDAP_BASES=bad))
        for config in (dict(key, FLUX_VAULT_LDAP_BASES=bases), dict(FLUX_VAULT_LDAP_BASES=bases)):
            self.assertRaises(Error, Workspace, ":memory:", config=config)
        # The workspaces of a provider (provider.py) belong to its customers, so none may change directory passwords.
        hosted = dict(key, FLUX_PROVIDER_TENANT="alpha")
        self.assertRaises(Error, Workspace, ":memory:", config=dict(hosted, FLUX_VAULT_LDAP=spec, FLUX_VAULT_LDAP_BASES=bases))
        ws = Workspace(":memory:", config=hosted)
        self.addCleanup(ws.db.close)
        self.assertEqual(ws.vault.targets, {})


if __name__ == "__main__":
    unittest.main()
