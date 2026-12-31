import base64
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, DEFAULT, Error, BOARD, CHAT, CLIPBOARD, CONTROL, FILES, RECORD, totp

PLACE = "ab" * 16
ROUTES = {"FLUX_GROUP_ROUTES": '[["Desk","IT"],["Desk","Sales"],["Desk","Support"]]',
          "FLUX_GROUP_PARENTS": '{"IT":"Support"}'}


class Unattended(unittest.TestCase):
    def setUp(self):
        self.now = 100000  # 03:46 UTC
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = pathlib.Path(temp.name) / "test.sqlite"
        self.ws = Workspace(self.path, lambda: self.now, ROUTES)
        self.addCleanup(self.ws.db.close)
        self.master = self.ws.initialize("Studio", "Chris")
        self.owner = dict(id=1, session=self.ws.call(self.master, "login", {})["session"])
        self.hana = self.issue("Hana", "member", "Desk")
        self.tess = self.issue("Tess", "member", "IT")
        self.omar = self.issue("Omar", "member", "Sales")
        self.invite = "flux://127.0.0.1:43132/" + "x" * 43

    def issue(self, name, role, group, **extra):
        user = self.ws.call(self.owner["session"], "issue", dict(name=name, role=role, team=group, days=1, **extra))
        user["session"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["session"], action, body)

    def denied(self, status, user, action, **body):
        with self.assertRaises(Error) as caught:
            self.call(user, action, **body)
        self.assertEqual(caught.exception.status, status, str(caught.exception))
        return str(caught.exception)

    def policy(self, enabled=True, mfa=False):
        return self.call(self.owner, "unattended-policy", enabled=enabled, mfa=mfa)

    def opt_in(self, groups=("IT",), members=(), control=True, user=None, place=PLACE):
        return self.call(user or self.hana, "unattended-report", installation=place, enabled=True, name="Front desk",
                         groups=list(groups), members=list(members), control=control)["computer"]

    def ask(self, user=None, computer=1, control=False):
        return self.call(user or self.tess, "unattended-connect", computer=computer, control=control)["id"]

    def answer(self, rid, viewer=None, flags=CHAT, **extra):
        body = dict(viewer=(viewer or self.tess)["id"], link=self.invite, flags=flags, ttl=60, displays=1,
                    policy=DEFAULT, unattended=rid)
        body.update(extra)
        return self.call(self.hana, "publish", **body)["id"]

    def actions(self):
        return [e["action"] for e in self.call(self.owner, "audit")["events"]]

    ALL = CHAT | CLIPBOARD | FILES | BOARD | CONTROL

    def permit(self, allow):
        rules = dict(DEFAULT, allow=allow)
        with self.ws.db:
            self.ws.db.execute("UPDATE settings SET rules=?", (json.dumps(rules),))
        return rules

    def own(self, user=None, place=PLACE, **more):
        body = dict(installation=place, enabled=True, name="Studio PC", groups=[], members=[], control=True, own=True, clipboard=True, files=True)
        return self.call(user or self.hana, "unattended-report", **dict(body, **more))["computer"]

    def test_computers_get_names_they_know(self):
        from team import unattended
        for name, plain in (("Tess", "Tess"), ("Tess D'Angelo", "Tess D Angelo"), ("'t Hooft", "t Hooft"), ("'", "-")):
            self.assertEqual(unattended.plain(name), plain)
            self.assertTrue(unattended.LABEL.fullmatch(plain))

    def test_own_computer_with_the_same_account(self):
        self.policy()
        rules = self.permit(self.ALL)
        computer = self.own()
        second = dict(id=self.hana["id"], session=self.ws.call(self.hana["key"], "login", {})["session"])
        listed = self.call(second, "directory")["features"]["unattended"]["computers"]
        self.assertEqual(listed, [dict(id=computer, name="Studio PC", owner=self.hana["id"], online=True, control=True, clipboard=True, files=True,
                                       recording=False)])
        # Nobody else is on its list, and an owner who did not say so is no exception.
        self.assertEqual(self.call(self.tess, "directory")["features"]["unattended"]["computers"], [])
        self.denied(403, self.tess, "unattended-connect", computer=computer, control=False)
        rid = self.ask(second, computer, True)
        sid = self.answer(rid, viewer=self.hana, flags=self.ALL, policy=rules)
        self.denied(403, self.hana, "claim", id=sid)  # Only the sign-in that asked.
        self.call(second, "claim", id=sid)
        self.assertEqual(self.call(self.hana, "approve", id=sid)["claimer"]["id"], self.hana["id"])
        # Less than that ends the visit, and a share with oneself needs a request.
        self.own(files=False)
        self.assertNotIn(sid, self.ws.active)
        self.denied(403, self.hana, "publish", viewer=self.hana["id"], link=self.invite, flags=CHAT, ttl=60, displays=1, policy=rules)
        self.own(own=False, groups=["IT"])
        self.denied(404, second, "unattended-connect", computer=computer, control=False)

    def test_only_what_the_computer_and_the_workspace_offer(self):
        self.policy()
        rules = self.permit(self.ALL)
        computer = self.own(own=False, groups=["IT"], files=False)
        rid = self.ask(computer=computer, control=True)
        self.denied(403, self.hana, "publish", viewer=self.tess["id"], link=self.invite, flags=self.ALL, ttl=60, displays=1, policy=rules, unattended=rid)
        self.answer(rid, flags=CHAT | CLIPBOARD | CONTROL, policy=rules)
        # To look only means nothing else.
        self.own(own=False, groups=["IT"], control=False)
        row = self.ws.db.execute("SELECT * FROM unattended_hosts").fetchone()
        self.assertEqual((row["clipboard"], row["files"]), (0, 0))

    def test_recording_only_where_the_computer_agreed(self):
        self.policy()
        rules = self.permit(self.ALL | RECORD)
        computer = self.own(own=False, groups=["IT"])
        seen = lambda: self.call(self.tess, "directory")["features"]["unattended"]["computers"][0]["recording"]
        # A policy that allows it is no consent, and a computer from before says nothing about it.
        self.assertFalse(seen())
        rid = self.ask(computer=computer)
        self.denied(403, self.hana, "publish", viewer=self.tess["id"], link=self.invite, flags=CHAT | RECORD, ttl=60, displays=1, policy=rules, unattended=rid)
        self.call(self.tess, "unattended-cancel", id=rid)
        self.denied(400, self.hana, "unattended-report", installation=PLACE, enabled=True, name="Studio PC", groups=["IT"], members=[],
                    control=False, recording="yes")
        # Also for someone who only looks.
        self.own(own=False, groups=["IT"], control=False, recording=True)
        self.assertTrue(seen())
        self.now += 61
        self.call(self.hana, "unattended-poll", installation=PLACE)
        rid = self.ask(computer=computer)
        sid = self.answer(rid, flags=CHAT | RECORD, policy=rules)
        self.call(self.tess, "claim", id=sid)
        self.call(self.hana, "approve", id=sid)
        # The computer takes it back within the visit, which goes on.
        self.own(own=False, groups=["IT"], control=False)
        self.assertIn(sid, self.ws.active)
        self.assertFalse(seen())
        self.call(self.hana, "end", id=sid)
        # The policy can only take it away.
        self.own(own=False, groups=["IT"], recording=True)
        rules = self.permit(self.ALL)
        self.assertFalse(seen())
        self.now += 61
        self.call(self.hana, "unattended-poll", installation=PLACE)
        rid = self.ask(computer=computer)
        self.denied(403, self.hana, "publish", viewer=self.tess["id"], link=self.invite, flags=CHAT | RECORD, ttl=60, displays=1, policy=rules, unattended=rid)

    def test_enrolled_computer_answers_after_a_restart(self):
        self.policy()
        rules = self.permit(self.ALL)
        self.denied(410, self.hana, "unattended-enroll", installation=PLACE)
        computer = self.own(groups=["IT"])
        machine = dict(id=self.hana["id"], session=self.call(self.hana, "unattended-enroll", installation=PLACE)["key"])
        self.assertTrue(self.call(self.hana, "unattended-report", installation=PLACE, enabled=True, name="Studio PC", groups=["IT"], members=[],
                                  control=True, own=True, clipboard=True, files=True)["enrolled"])
        # Its key opens nothing else in the name of its owner.
        for action, body in (("directory", {}), ("unattended-connect", dict(computer=1, control=False)), ("logins", {}), ("unattended-enroll", dict(installation=PLACE)),
                             ("unattended-report", dict(installation="b" * 32, enabled=False)), ("unattended-poll", dict(installation="b" * 32)),
                             ("unattended-report", dict(installation=PLACE, enabled=True, name="Studio PC", groups=["IT"], members=[], control=True)),
                             ("publish", dict(viewer=self.tess["id"], link=self.invite, flags=1, ttl=60, displays=1, policy=rules))):
            self.denied(403, machine, action, **body)
        # Nobody signs in there again: the service restarts, and most of a day goes by.
        self.call(self.hana, "logout")
        self.ws.db.close()
        self.now += 80000
        self.ws = Workspace(self.path, lambda: self.now, ROUTES)
        tess = dict(id=self.tess["id"], session=self.ws.call(self.tess["key"], "login", {})["session"])
        self.denied(409, tess, "unattended-connect", computer=computer, control=True)
        self.assertEqual(self.call(machine, "unattended-poll", installation=PLACE), dict(requests=[], policy=rules))
        rid = self.ask(tess, computer, True)
        asked = self.call(machine, "unattended-poll", installation=PLACE)["requests"]
        self.assertEqual(asked, [dict(id=rid, viewer=tess["id"], name="Tess", team="IT", control=True, flags=self.ALL)])
        sid = self.call(machine, "publish", viewer=tess["id"], link=self.invite, flags=self.ALL, ttl=60, displays=1, policy=rules, unattended=rid)["id"]
        self.call(tess, "claim", id=sid)
        self.assertEqual(self.call(machine, "approve", id=sid)["claimer"]["name"], "Tess")
        self.call(machine, "lease", id=sid)
        # Another computer of the same person shares at the same time.
        hana = dict(id=self.hana["id"], session=self.ws.call(self.hana["key"], "login", {})["session"])
        other = self.own(hana, "c" * 32, groups=["IT"])
        again = self.ask(tess, other, False)
        self.call(hana, "publish", viewer=tess["id"], link=self.invite, flags=CHAT, ttl=60, displays=1, policy=rules, unattended=again)
        self.assertTrue(any(item["computer"] for item in self.call(hana, "logins")["logins"]))
        # Turned off there, its key is worth nothing, also after another restart.
        self.call(hana, "unattended-report", installation=PLACE, enabled=False)
        self.assertNotIn(sid, self.ws.active)
        self.denied(401, machine, "unattended-poll", installation=PLACE)
        self.own(hana, "d" * 32, groups=["IT"])
        fourth = dict(id=hana["id"], session=self.call(hana, "unattended-enroll", installation="d" * 32)["key"])
        # Someone at that computer turns it off there, whoever is signed in.
        self.assertEqual(self.call(fourth, "unattended-report", installation="d" * 32, enabled=False), dict(enabled=False))
        self.denied(401, fourth, "unattended-poll", installation="d" * 32)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM unattended_hosts WHERE installation=?", ("d" * 32,)).fetchone()[0], 0)
        third = dict(id=hana["id"], session=self.call(hana, "unattended-enroll", installation="c" * 32)["key"])
        self.call(self.owner_again(), "revoke", id=hana["id"])
        self.denied(401, third, "unattended-poll", installation="c" * 32)
        self.ws.db.close()
        self.ws = Workspace(self.path, lambda: self.now, ROUTES)
        self.addCleanup(self.ws.db.close)
        self.assertEqual(len(self.ws.computers), 0)

    def owner_again(self):
        return dict(id=1, session=self.ws.call(self.master, "login", {})["session"])

    def test_authorized_visit(self):
        self.policy()
        computer = self.opt_in(control=True)
        listed = self.call(self.tess, "directory")["features"]["unattended"]
        self.assertEqual(listed["computers"], [dict(id=computer, name="Front desk", owner=self.hana["id"],
                                                    online=True, control=False, clipboard=False, files=False, recording=False)])
        self.denied(403, self.tess, "unattended-connect", computer=computer, control=True)
        rules = dict(DEFAULT, allow=CHAT | CONTROL)
        self.call(self.owner, "policy", **rules)
        self.assertTrue(self.call(self.tess, "directory")["features"]["unattended"]["computers"][0]["control"])
        reply = self.call(self.tess, "unattended-connect", computer=computer, control=True)
        rid = reply["id"]
        self.assertFalse(reply["code"])
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid)["state"], "waiting")
        self.assertEqual(self.call(self.hana, "unattended-poll", installation=PLACE)["requests"],
                         [dict(id=rid, viewer=self.tess["id"], name="Tess", team="IT", control=True)])
        sid = self.answer(rid, flags=CHAT | CONTROL, policy=rules)
        self.assertEqual(self.call(self.hana, "unattended-poll", installation=PLACE)["requests"], [])
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid), dict(state="ready", session=sid))
        self.assertEqual(self.call(self.tess, "directory")["inbox"], [])
        # Only the sign-in that asked may claim the answer.
        other = self.ws.call(self.tess["key"], "login", {})["session"]
        self.assertEqual(self.ws.call(other, "unattended-status", {"id": rid}), {"state": "ended"})
        self.assertRaises(Error, self.ws.call, other, "claim", {"id": sid})
        self.assertRaises(Error, self.call, self.omar, "claim", id=sid)
        self.assertEqual(self.call(self.tess, "claim", id=sid)["link"], self.invite)
        approved = self.call(self.hana, "approve", id=sid)
        self.assertEqual(approved["claimer"], dict(id=self.tess["id"], name="Tess", team="IT"))
        self.assertEqual(self.call(self.hana, "lease", id=sid)["claimer"]["id"], self.tess["id"])
        self.assertIn("unattended started", self.actions())
        # The computer turns it off: the visit ends at the server as well.
        self.assertEqual(self.call(self.hana, "unattended-report", installation=PLACE, enabled=False), {"enabled": False})
        self.assertNotIn(sid, self.ws.active)
        events = self.call(self.owner, "audit")["events"]
        for action in ("unattended policy", "unattended opt-in", "unattended requested", "unattended started",
                       "unattended ended", "unattended opt-out"):
            self.assertIn(action, [e["action"] for e in events])
        self.assertEqual(self.call(self.tess, "directory")["features"]["unattended"]["computers"], [])
        stored = self.path.read_bytes()
        for secret in (self.invite, self.tess["session"], self.hana["session"], self.tess["key"]):
            self.assertNotIn(secret.encode(), stored)
        # A plain share keeps its usual lease without a claimer.
        plain = self.call(self.hana, "publish", viewer=self.tess["id"], link=self.invite, flags=CHAT, ttl=60,
                          displays=1, policy=rules)["id"]
        self.call(self.tess, "claim", id=plain)
        self.assertNotIn("claimer", self.call(self.hana, "approve", id=plain))

    def test_policy_off_denied(self):
        self.assertEqual(self.call(self.tess, "directory")["features"]["unattended"],
                         dict(enabled=False, mfa=False, version=3))
        self.denied(404, self.hana, "unattended-report", installation=PLACE, enabled=True, name="Front desk",
                    groups=["IT"], members=[], control=False)
        self.denied(404, self.tess, "unattended-connect", computer=1, control=False)
        self.denied(404, self.hana, "unattended-poll", installation=PLACE)
        # Only workspace administrators change the policy.
        lead = self.issue("Lead", "admin", "IT", scope="IT")
        self.denied(403, self.tess, "unattended-policy", enabled=True, mfa=False)
        self.denied(403, self.tess, "unattended-policy")
        self.denied(403, lead, "unattended-policy", enabled=True, mfa=False)
        self.assertEqual(self.call(lead, "unattended-policy"), dict(enabled=False, mfa=False))
        self.policy()
        self.opt_in()
        rid = self.ask()
        self.policy(enabled=False)
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid), {"state": "ended"})
        self.denied(404, self.hana, "unattended-poll", installation=PLACE)
        self.denied(404, self.tess, "unattended-connect", computer=1, control=False)
        self.assertEqual(self.actions().count("unattended policy"), 2)
        # Turning it off on the computer still works while the policy is off.
        self.call(self.hana, "unattended-report", installation=PLACE, enabled=False)
        self.assertIn("unattended opt-out", self.actions())
        # A policy change ends a visit in progress too.
        self.policy()
        self.opt_in()
        rid = self.ask()
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(rid)
        self.call(self.tess, "claim", id=sid)
        self.call(self.hana, "approve", id=sid)
        self.policy(mfa=True)
        self.assertNotIn(sid, self.ws.active)

    def test_wrong_group_denied(self):
        self.policy()
        computer = self.opt_in(groups=["IT"])
        self.assertEqual(self.call(self.omar, "directory")["features"]["unattended"]["computers"], [])
        self.assertIn("does not allow", self.denied(403, self.omar, "unattended-connect", computer=computer, control=False))
        guest = self.issue("Gus", "guest", "IT")
        self.denied(404, guest, "unattended-connect", computer=computer, control=False)
        self.assertEqual(self.call(guest, "directory")["features"]["unattended"]["computers"], [])
        self.denied(404, self.hana, "unattended-connect", computer=computer, control=False)
        self.denied(404, self.tess, "unattended-connect", computer=99, control=False)
        # A parent group set on the server does not reach a computer that named the parent only.
        self.opt_in(groups=["Support"])
        self.denied(403, self.tess, "unattended-connect", computer=computer, control=False)
        # Named members narrow the groups.
        self.opt_in(groups=["IT"], members=[self.omar["id"]])
        self.denied(403, self.tess, "unattended-connect", computer=computer, control=False)
        self.opt_in(groups=["IT"], members=[self.tess["id"]])
        rid = self.ask(computer=computer)
        # A request for the wrong person, or more than the computer allows, is refused at publish.
        self.call(self.hana, "unattended-poll", installation=PLACE)
        self.assertRaises(Error, self.answer, rid, viewer=self.omar)
        self.assertRaises(Error, self.answer, rid, flags=CHAT | FILES)
        # The computer narrows its list while a request waits: the request ends.
        self.opt_in(groups=["Sales"])
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid), {"state": "ended"})
        self.assertRaises(Error, self.answer, rid)
        # A computer that allows viewing only.
        self.opt_in(groups=["IT"], control=False)
        self.call(self.owner, "policy", **dict(DEFAULT, allow=CHAT | CONTROL))
        self.denied(403, self.tess, "unattended-connect", computer=computer, control=True)
        rid = self.ask(computer=computer)
        self.call(self.hana, "unattended-poll", installation=PLACE)
        self.assertRaises(Error, self.answer, rid, flags=CHAT | CONTROL, policy=dict(DEFAULT, allow=CHAT | CONTROL))
        self.answer(rid, flags=CHAT, policy=dict(DEFAULT, allow=CHAT | CONTROL))
        # A revoked member's computer is removed.
        self.call(self.owner, "revoke", id=self.hana["id"])
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM unattended_hosts").fetchone()[0], 0)

    def test_narrower_list_ends_visits(self):
        self.policy()
        rules = dict(DEFAULT, allow=CHAT | CONTROL)
        self.call(self.owner, "policy", **rules)
        computer = self.opt_in(control=True)
        rid = self.ask(computer=computer, control=True)
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(rid, flags=CHAT | CONTROL, policy=rules)
        self.call(self.tess, "claim", id=sid)
        self.call(self.hana, "approve", id=sid)
        # A wider list keeps the visit. Taking control away ends a visit that has it.
        self.assertEqual(self.opt_in(groups=["IT", "Sales"], control=True), computer)
        self.assertIn(sid, self.ws.active)
        self.opt_in(groups=["IT"], control=False)
        self.assertNotIn(sid, self.ws.active)
        # A view-only answer to a request for control goes on without control.
        self.opt_in(groups=["IT"], control=True)
        rid = self.ask(computer=computer, control=True)
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(rid, flags=CHAT, policy=rules)
        self.call(self.tess, "claim", id=sid)
        self.call(self.hana, "approve", id=sid)
        self.opt_in(groups=["IT"], control=False)
        self.assertIn(sid, self.ws.active)
        # Dropping the person's group ends it.
        self.opt_in(groups=["Sales"], control=False)
        self.assertNotIn(sid, self.ws.active)
        self.assertEqual(self.actions().count("unattended ended"), 2)

    def test_outside_hours_denied(self):
        self.policy()
        self.opt_in()
        self.call(self.owner, "policy", **dict(DEFAULT, start=8, end=18))
        self.assertIn("hours", self.denied(403, self.tess, "unattended-connect", computer=1, control=False))
        self.call(self.owner, "policy", **dict(DEFAULT, start=3, end=4))
        rid = self.ask()
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(rid, policy=dict(DEFAULT, start=3, end=4))
        self.call(self.tess, "claim", id=sid)
        self.call(self.hana, "approve", id=sid)
        # The visit ends with the access window like every team share.
        self.now = 4 * 3600 + 86400
        self.call(self.hana, "unattended-poll", installation=PLACE)
        self.assertNotIn(sid, self.ws.active)
        self.assertIn("unattended ended", self.actions())

    def test_missing_mfa_denied(self):
        self.policy(mfa=True)
        self.opt_in()
        self.assertIn("authenticator", self.denied(403, self.tess, "unattended-connect", computer=1, control=False))
        seed = base64.b32decode(self.ws.set_factor("Tess", True))
        self.tess["session"] = self.ws.call(self.tess["key"], "login", {"code": totp(seed, self.now // 30)})["session"]
        self.now += 30
        self.call(self.hana, "unattended-poll", installation=PLACE)
        reply = self.call(self.tess, "unattended-connect", computer=1, control=False)
        self.assertTrue(reply["code"])
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(reply["id"])
        self.denied(401, self.tess, "claim", id=sid)
        self.denied(401, self.tess, "claim", id=sid, code="000000" if totp(seed, self.now // 30) != "000000" else "111111")
        self.assertEqual(self.call(self.tess, "claim", id=sid, code=totp(seed, self.now // 30))["link"], self.invite)
        self.assertEqual(self.call(self.hana, "approve", id=sid)["claimer"]["id"], self.tess["id"])

    def test_requests_refusal_and_limits(self):
        self.policy()
        self.opt_in()
        # A computer that stopped polling is offline.
        self.now += 16
        self.assertFalse(self.call(self.tess, "directory")["features"]["unattended"]["computers"][0]["online"])
        self.assertIn("offline", self.denied(409, self.tess, "unattended-connect", computer=1, control=False))
        self.call(self.hana, "unattended-poll", installation=PLACE)
        rid = self.ask()
        self.assertIn("connecting", self.denied(409, self.issue("Ivy", "member", "IT"), "unattended-connect",
                                                  computer=1, control=False))
        self.call(self.hana, "unattended-refuse", id=rid, installation=PLACE)
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid)["state"], "refused")
        self.denied(410, self.hana, "unattended-refuse", id=rid, installation=PLACE)
        self.denied(410, self.tess, "unattended-refuse", id=rid, installation=PLACE)
        self.assertIn("unattended refused", self.actions())
        # The person who asked can withdraw, also after the computer answered.
        rid = self.ask()
        self.call(self.hana, "unattended-poll", installation=PLACE)
        sid = self.answer(rid)
        self.denied(410, self.omar, "unattended-cancel", id=rid)
        self.call(self.tess, "unattended-cancel", id=rid)
        self.assertNotIn(sid, self.ws.active)
        self.denied(410, self.tess, "unattended-cancel", id=rid)
        # An unanswered request expires.
        rid = self.ask()
        self.now += 61
        self.assertEqual(self.call(self.tess, "unattended-status", id=rid), {"state": "ended"})
        self.call(self.hana, "unattended-poll", installation=PLACE)
        for _ in range(6):
            self.call(self.tess, "unattended-cancel", id=self.ask())
        self.assertIn("minute", self.denied(429, self.tess, "unattended-connect", computer=1, control=False))
        # The technician's key changes: the request goes with the shares.
        self.now += 61
        self.call(self.hana, "unattended-poll", installation=PLACE)
        rid = self.ask()
        self.call(self.owner, "rotate", id=self.tess["id"])
        self.assertEqual(self.call(self.hana, "unattended-poll", installation=PLACE)["requests"], [])

    def test_malformed_input(self):
        self.policy()
        good = dict(installation=PLACE, enabled=True, name="Front desk", groups=["IT"], members=[], control=False)
        for change in (dict(installation="AB" * 16), dict(installation="ab" * 15), dict(installation=7),
                       dict(enabled="yes"), dict(enabled=1), dict(name=""), dict(name=" Desk"), dict(name="a/b"),
                       dict(name="x" * 49), dict(groups=[]), dict(groups="IT"), dict(groups=[1]), dict(groups=["I<T"]),
                       dict(groups=["IT "]), dict(groups=["G%d" % i for i in range(33)]), dict(members=[True]),
                       dict(members=["4"]), dict(members=[0]), dict(members=list(range(1, 66))), dict(members={}),
                       dict(control=1), dict(extra=True)):
            self.assertRaises(Error, self.call, self.hana, "unattended-report", **dict(good, **change))
        self.assertRaises(Error, self.call, self.hana, "unattended-report", installation=PLACE, enabled=False, name="x")
        viewer = self.issue("Val", "viewer", "Desk")
        self.denied(403, viewer, "unattended-report", **good)
        self.opt_in()
        for body in (dict(), dict(computer="1", control=False), dict(computer=1, control=0), dict(computer=1),
                     dict(computer=1, control=False, code="123456"), dict(computer=-1, control=False),
                     dict(computer=2**40, control=False)):
            self.assertRaises(Error, self.call, self.tess, "unattended-connect", **body)
        for action in ("unattended-status", "unattended-cancel"):
            for body in (dict(), dict(id=1), dict(id="ABCDEF0123456789"), dict(id="ab"), dict(id="0" * 16, x=1)):
                self.assertRaises(Error, self.call, self.tess, action, **body)
        self.assertEqual(self.call(self.tess, "unattended-status", id="0" * 16), {"state": "ended"})
        for body in (dict(), dict(installation=PLACE, extra=1), dict(installation="cd" * 16)):
            self.assertRaises(Error, self.call, self.hana, "unattended-poll", **body)
        for body in (dict(id="0" * 16), dict(id="0" * 16, installation=PLACE), dict(id=3, installation=PLACE)):
            self.assertRaises(Error, self.call, self.hana, "unattended-refuse", **body)
        for body in (dict(enabled=True), dict(enabled=1, mfa=False), dict(enabled=True, mfa="no"),
                     dict(enabled=True, mfa=False, groups=[])):
            self.assertRaises(Error, self.call, self.owner, "unattended-policy", **body)
        rid = self.ask()
        self.call(self.hana, "unattended-poll", installation=PLACE)
        for change in (dict(unattended="0" * 16), dict(unattended=1), dict(unattended=None), dict(ttl=121),
                       dict(preapproved=True)):
            self.assertRaises(Error, self.answer, rid, **change)
        self.assertRaises(Error, self.call, self.omar, "publish", viewer=self.tess["id"], link=self.invite, flags=CHAT,
                          ttl=60, displays=1, policy=DEFAULT, unattended=rid)
        sid = self.answer(rid)
        self.assertRaises(Error, self.answer, rid)
        self.assertIn(sid, self.ws.active)


if __name__ == "__main__":
    unittest.main()
