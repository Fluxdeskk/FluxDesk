import base64
import hashlib
import hmac
import concurrent.futures
import io
import json
import pathlib
import socket
import ssl
import sys
import tempfile
import threading
import time
import types
import unittest
from unittest.mock import patch
from urllib.request import Request

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team import service
from team.service import Workspace, DEFAULT, Error, CHAT, CONTROL, FILES, totp
from team import operations, reports, audit


class Teams(unittest.TestCase):
    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.db = pathlib.Path(temp.name) / "test.sqlite"
        self.ws = Workspace(self.db, lambda: self.now)
        self.addCleanup(self.ws.db.close)
        self.master = self.ws.initialize("Artists", "Chris")
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.bob = self.issue("Bob", "member")
        self.sue = self.issue("Sue", "guest")
        self.invite = "flux://127.0.0.1:43132/" + "x" * 43

    def issue(self, name, role, group="Audio"):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=group, days=1))
        user["key"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)

    def publish(self, host=None, viewer=None, **extra):
        body = dict(viewer=(viewer or self.sue)["id"], link=self.invite, flags=CHAT,
                    ttl=300, displays=1, policy=DEFAULT)
        body.update(extra)
        return self.call(host or self.bob, "publish", **body)["id"]

    def test_auto_invitation(self):
        raw = b"t"*48 + bytes.fromhex("01c0a80001a123")
        def url(data):
            return "flux://auto/" + base64.urlsafe_b64encode(data).decode().rstrip("=")
        self.assertRaises(Error,self.publish,link=url(raw[:49]+bytes.fromhex("08080808a123")))
        self.assertRaises(Error,self.publish,link=url(raw[:-2]+bytes([0,1])))
        sid = self.publish(link=url(raw))
        self.assertFalse(self.call(self.sue,"directory")["inbox"][0]["lan"])
        self.assertEqual(self.call(self.sue,"claim",id=sid)["link"],url(raw))
        self.call(self.bob,"end",id=sid)
        local = url(raw[:48]+bytes([255])+raw[49:])
        sid = self.publish(link=local)
        self.assertTrue(self.call(self.sue,"directory")["inbox"][0]["lan"])
        self.call(self.bob,"end",id=sid)
        rule=dict(DEFAULT,lan=True)
        self.call(self.owner,"policy",**rule)
        self.assertRaises(Error,self.publish,link=url(raw),policy=rule)
        self.assertRaises(Error,self.publish,link="flux://internet/"+"x"*66,policy=rule)
        # Without a relay it can only be reached on its own networks, as the policy asks.
        sid = self.publish(link=local,policy=rule)
        self.assertTrue(self.call(self.sue,"directory")["inbox"][0]["lan"])
        self.call(self.bob,"end",id=sid)
        self.assertRaises(Error,self.publish,link=url(raw[:48]+bytes([255])),policy=rule)

    def test_browser(self):
        self.assertRaises(Error,self.call,self.owner,"web-create")
        self.ws.browser_guests=True
        self.assertRaises(Error,self.call,self.bob,"web-create")
        self.ws.step_up=True
        self.assertRaises(Error,self.call,self.owner,"web-create")
        self.ws.step_up=False
        offer=self.call(self.owner,"web-create")
        sid=offer["id"]
        self.assertRaises(Error,self.call,self.sue,"web-claim",id=sid)
        guest=self.call(offer["token"],"web-claim",id=sid)
        self.assertRaises(Error,self.call,offer["token"],"web-claim",id=sid)
        self.assertRaises(Error,self.call,self.owner,"approve",id=sid)
        self.assertRaises(Error,self.call,self.owner,"web-approve",id=sid,code="wrong")
        self.assertRaises(Error,self.call,self.owner,"web-frame",id=sid,seq=1,frame="A"*40)
        self.assertRaises(Error,self.call,self.sue,"web-read",id=sid,after=0)
        self.assertNotIn("frame",self.call(guest["session"],"web-read",id=sid,after=0))
        host=self.call(self.owner,"web-poll",id=sid)
        self.assertEqual(guest["code"],host["code"])
        self.now+=12
        self.call(guest["session"],"web-read",id=sid,after=0)
        self.now+=12
        self.call(self.owner,"web-approve",id=sid,code=host["code"])
        self.assertRaises(Error,self.call,self.owner,"web-frame",id=sid,seq=1,frame="A"*393220)
        self.call(self.owner,"web-frame",id=sid,seq=1,frame="A"*40)
        self.assertRaises(Error,self.call,self.owner,"web-frame",id=sid,seq=1,frame="A"*40)
        self.assertEqual(self.call(guest["session"],"web-read",id=sid,after=0)["frame"],"A"*40)
        self.assertNotIn("frame",self.call(guest["session"],"web-read",id=sid,after=1))
        self.now+=2
        self.call(self.owner,"web-poll",id=sid)
        self.assertEqual(self.ws.db.execute("SELECT last_seen FROM usage WHERE sid=?",(sid,)).fetchone()[0],self.now)
        self.assertNotIn("frame",self.call(guest["session"],"web-read",id=sid,after=1))
        self.call(self.owner,"end",id=sid)
        self.assertRaises(Error,self.call,guest["session"],"web-read",id=sid,after=0)
        self.assertNotIn(offer["token"].encode(),self.db.read_bytes())
        self.assertNotIn(guest["session"].encode(),self.db.read_bytes())
        other=self.call(self.owner,"web-create")
        self.now+=17
        self.assertRaises(Error,self.call,other["token"],"web-claim",id=other["id"])

    def test_browser_pruning_and_live_membership(self):
        self.ws.browser_guests=True
        desktop=self.publish()
        offer=self.call(self.owner,"web-create")
        guest=self.call(offer["token"],"web-claim",id=offer["id"])
        self.assertIn(desktop,self.ws.active)
        self.ws.db.execute("UPDATE members SET expires=? WHERE role='owner'",(self.now,))
        self.assertRaises(Error,self.call,guest["session"],"web-read",id=offer["id"],after=0)
        self.assertNotIn(offer["id"],self.ws.active)
        self.assertIn(desktop,self.ws.active)

    @staticmethod
    def sealed(size):
        """The server sees only the length of sealed data."""
        return base64.b64encode(b"\1" * (size + 28)).decode()

    def browser_session(self):
        from team.browser import SOUND
        self.ws.browser_guests = True
        self.call(self.owner, "policy", **dict(DEFAULT, allow=DEFAULT["allow"] | CONTROL | SOUND | FILES))
        offer = self.call(self.owner, "web-create")
        guest = self.call(offer["token"], "web-claim", id=offer["id"])["session"]
        code = self.call(self.owner, "web-poll", id=offer["id"])["code"]
        self.call(self.owner, "web-approve", id=offer["id"], code=code)
        return offer["id"], guest

    def status(self, token, action, **body):
        try:
            self.call(token, action, **body)
        except Error as error:
            return error.status
        return 200

    def test_browser_grants_follow_policy_and_revocation(self):
        from team.browser import INPUTS
        self.ws.browser_guests = True
        offer = self.call(self.owner, "web-create")
        sid = offer["id"]
        guest = self.call(offer["token"], "web-claim", id=sid)["session"]
        grants = dict(id=sid, control=True, sound=False, files=False)
        self.assertEqual(self.status(self.owner, "web-allow", **grants), 409)
        self.call(self.owner, "web-approve", id=sid, code=self.call(self.owner, "web-poll", id=sid)["code"])
        # The default policy forbids input, so neither the host nor the guest can start it.
        self.assertEqual(self.status(self.owner, "web-allow", **grants), 403)
        self.assertEqual(self.status(guest, "web-input", id=sid, seq=1, data=self.sealed(10)), 403)
        self.assertEqual(self.call(guest, "web-read", id=sid, after=0)["allow"], 0)
        sid, guest = self.browser_session()
        grants["id"] = sid
        for bad in (dict(grants, control="yes"), dict(id=sid, control=True), dict(grants, files=1)):
            self.assertEqual(self.status(self.owner, "web-allow", **bad), 400)
        # A group limit below the policy also applies to the host.
        self.ws.access.limits["General"] = CHAT
        self.assertEqual(self.status(self.owner, "web-allow", **grants), 403)
        del self.ws.access.limits["General"]
        self.assertEqual(self.call(self.owner, "web-allow", **grants)["allow"], CONTROL)
        data = self.sealed(40)
        self.call(guest, "web-input", id=sid, seq=1, data=data)
        self.call(guest, "web-input", id=sid, seq=3, data=data)
        self.assertEqual(self.status(guest, "web-input", id=sid, seq=3, data=data), 409)
        for bad in (dict(seq=4, data="A" * 3004), dict(seq=4, data="!" * 40), dict(seq=4, data="A" * 36),
                    dict(seq="4", data=data), dict(seq=0, data=data), dict(seq=2**31, data=data), dict(seq=4)):
            self.assertEqual(self.status(guest, "web-input", id=sid, **bad), 400)
        # Only the guest's viewing credential sends input, and only the host's session reads it.
        self.assertEqual(self.status(self.owner, "web-input", id=sid, seq=4, data=data), 403)
        self.assertEqual(self.status(guest, "web-poll", id=sid), 401)
        self.assertNotIn("input", self.call(self.owner, "web-allow", **grants))
        self.assertEqual([m["seq"] for m in self.call(self.owner, "web-poll", id=sid)["input"]], [1, 3])
        self.assertNotIn("input", self.call(self.owner, "web-poll", id=sid))
        for seq in range(4, 4 + INPUTS):
            if seq % 30 == 0:
                self.now += 1
            self.call(guest, "web-input", id=sid, seq=seq, data=data)
        self.assertEqual(self.status(guest, "web-input", id=sid, seq=4 + INPUTS, data=data), 429)
        self.assertEqual(len(self.call(self.owner, "web-poll", id=sid)["input"]), INPUTS)
        self.now += 1
        for seq in range(100, 140):
            self.call(guest, "web-input", id=sid, seq=seq, data=data)
        self.assertEqual(self.status(guest, "web-input", id=sid, seq=140, data=data), 429)
        # Revoking drops what is queued and refuses more at once.
        self.call(self.owner, "web-allow", **dict(grants, control=False))
        self.assertNotIn("input", self.call(self.owner, "web-poll", id=sid))
        self.now += 1
        self.assertEqual(self.status(guest, "web-input", id=sid, seq=141, data=data), 403)
        # Taking a grant back works even after the host's own limits shrank, and drops what they no longer allow.
        self.call(self.owner, "web-allow", **dict(grants, files=True))
        self.ws.access.limits["General"] = FILES
        self.assertEqual(self.call(self.owner, "web-allow", **dict(grants, files=False))["allow"], 0)
        del self.ws.access.limits["General"]
        events = [r[0] for r in self.ws.db.execute("SELECT detail FROM events WHERE action='browser permissions'")]
        self.assertEqual(events, [f"{sid} · control on · sound off · files off", f"{sid} · control off · sound off · files off",
                                  f"{sid} · control on · sound off · files on", f"{sid} · control off · sound off · files off"])
        self.assertEqual(self.ws.db.execute("SELECT flags FROM usage WHERE sid=?", (sid,)).fetchone()[0], CONTROL | FILES)

    def test_browser_sound_keeps_only_recent_chunks(self):
        from team.browser import SOUNDS
        sid, guest = self.browser_session()
        grants = dict(id=sid, control=False, sound=True, files=False)
        data = self.sealed(100)
        self.assertEqual(self.status(self.owner, "web-sound", id=sid, seq=1, data=data), 403)
        self.call(self.owner, "web-allow", **grants)
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["listen"], "")
        self.assertNotIn("sound", self.call(guest, "web-read", id=sid, after=0))
        # Refused requests count toward the rate as well.
        self.now += 1
        for seq in range(1, SOUNDS + 5):
            self.call(self.owner, "web-sound", id=sid, seq=seq, data=data)
        self.now += 1
        self.assertEqual(self.status(self.owner, "web-sound", id=sid, seq=SOUNDS + 4, data=data), 409)
        self.assertEqual(self.status(self.owner, "web-sound", id=sid, seq=SOUNDS + 5, data="A" * 12292), 400)
        self.assertEqual(self.status(guest, "web-sound", id=sid, seq=SOUNDS + 5, data=data), 401)
        read = self.call(guest, "web-read", id=sid, after=0, heard=0, codec="pcm")
        self.assertEqual([c["seq"] for c in read["sound"]], list(range(5, SOUNDS + 5)))
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["listen"], "pcm")
        read = self.call(guest, "web-read", id=sid, after=0, heard=SOUNDS + 3, codec="opus")
        self.assertEqual([c["seq"] for c in read["sound"]], [SOUNDS + 4])
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["listen"], "opus")
        for bad in (dict(heard=-1, codec="pcm"), dict(heard=0, codec="mp3"), dict(heard="0", codec="pcm"), dict(heard=0)):
            self.assertEqual(self.status(guest, "web-read", id=sid, after=0, **bad), 400)
        # The host stops capturing when nobody listens.
        self.now += 6
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["listen"], "")
        self.call(guest, "web-read", id=sid, after=0, heard=0, codec="pcm")
        self.call(guest, "web-read", id=sid, after=0)
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["listen"], "")
        self.call(self.owner, "web-allow", **dict(grants, sound=False))
        self.assertNotIn("listen", self.call(self.owner, "web-poll", id=sid))
        self.assertNotIn("sound", self.call(guest, "web-read", id=sid, after=0, heard=0, codec="pcm"))
        self.call(self.owner, "web-allow", **grants)
        self.assertEqual(self.call(guest, "web-read", id=sid, after=0, heard=0, codec="pcm")["sound"], [])

    def test_browser_files_are_bounded_and_audited_without_names(self):
        from team.browser import CHUNK, QUEUE, BUDGET, MAX_FILE
        sid, guest = self.browser_session()
        grants = dict(id=sid, control=False, sound=False, files=True)
        meta = self.sealed(200)
        self.assertEqual(self.status(self.owner, "web-offer", id=sid, file=1, size=10, meta=meta), 403)
        self.assertEqual(self.status(guest, "web-upload", id=sid, file=1, size=10, meta=meta), 403)
        self.call(self.owner, "web-allow", **grants)
        size = QUEUE * CHUNK + 10
        for bad in (dict(size=0, meta=meta), dict(size=MAX_FILE + 1, meta=meta), dict(size=size, meta="A" * 1028),
                    dict(size=size), dict(size="10", meta=meta)):
            self.now += 1
            self.assertEqual(self.status(self.owner, "web-offer", id=sid, file=1, **bad), 400)
        self.assertEqual(self.status(self.owner, "web-offer", id=sid, file=2, size=size, meta=meta), 409)
        self.call(self.owner, "web-offer", id=sid, file=1, size=size, meta=meta)
        self.assertEqual(self.status(self.owner, "web-offer", id=sid, file=2, size=10, meta=meta), 409)
        self.assertEqual(self.call(guest, "web-read", id=sid, after=0)["incoming"],
                         dict(file=1, state="offered", size=size, meta=meta))
        chunk = self.sealed(CHUNK)
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=0, data=chunk), 409)
        self.assertEqual(self.status(guest, "web-receive", id=sid, file=2, accept=True), 400)
        self.assertEqual(self.status(guest, "web-receive", id=sid, file=1, accept="yes"), 400)
        self.call(guest, "web-receive", id=sid, file=1, accept=True)
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=1, data=chunk), 409)
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=0, data=self.sealed(CHUNK - 1)), 400)
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=QUEUE + 1, data=chunk), 400)
        self.assertEqual(self.status(guest, "web-chunk", id=sid, file=1, index=0, data=chunk), 401)
        for index in range(QUEUE):
            room = self.call(self.owner, "web-chunk", id=sid, file=1, index=index, data=chunk)["outgoing"]["room"]
        self.assertEqual(room, 0)
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=QUEUE, data=self.sealed(10)), 429)
        delivered = self.call(guest, "web-read", id=sid, after=0)["incoming"]
        self.assertEqual(([c["index"] for c in delivered["chunks"]], delivered["state"]), (list(range(QUEUE)), "accepted"))
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=1, index=QUEUE, data=self.sealed(11)), 400)
        self.call(self.owner, "web-chunk", id=sid, file=1, index=QUEUE, data=self.sealed(10))
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["outgoing"]["state"], "sent")
        done = self.call(guest, "web-read", id=sid, after=0)["incoming"]
        self.assertEqual((done["state"], [c["index"] for c in done["chunks"]]), ("done", [QUEUE]))
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["outgoing"]["state"], "done")
        # Each upload needs the host's decision. Declining frees the direction for the next file.
        self.now += 1
        self.call(guest, "web-upload", id=sid, file=1, size=10, meta=meta)
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["incoming"]["state"], "offered")
        self.assertEqual(self.status(guest, "web-part", id=sid, file=1, index=0, data=self.sealed(10)), 409)
        self.assertEqual(self.status(guest, "web-accept", id=sid, file=1, accept=True), 401)
        self.call(self.owner, "web-accept", id=sid, file=1, accept=False)
        self.assertEqual(self.call(guest, "web-read", id=sid, after=0)["outgoing"]["state"], "declined")
        self.call(guest, "web-upload", id=sid, file=2, size=10, meta=meta)
        self.call(self.owner, "web-accept", id=sid, file=2, accept=True)
        self.call(guest, "web-part", id=sid, file=2, index=0, data=self.sealed(10))
        received = self.call(self.owner, "web-poll", id=sid)["incoming"]
        self.assertEqual((received["state"], len(received["chunks"])), ("done", 1))
        # A sender can stop, and revoking files cancels whatever is open.
        self.call(guest, "web-upload", id=sid, file=3, size=10, meta=meta)
        self.call(guest, "web-upload", id=sid, file=3, cancel=True)
        self.assertEqual(self.call(self.owner, "web-poll", id=sid)["incoming"]["state"], "cancelled")
        self.call(self.owner, "web-offer", id=sid, file=2, size=10, meta=meta)
        self.call(self.owner, "web-allow", **dict(grants, files=False))
        self.assertEqual(self.ws.active[sid]["down"]["state"], "cancelled")
        self.assertNotIn("incoming", self.call(guest, "web-read", id=sid, after=0))
        self.assertEqual(self.status(self.owner, "web-chunk", id=sid, file=2, index=0, data=self.sealed(10)), 403)
        self.call(self.owner, "web-allow", **grants)
        self.ws.active[sid]["bytes"] = BUDGET - 5
        self.assertEqual(self.status(self.owner, "web-offer", id=sid, file=3, size=10, meta=meta), 413)
        # The audit names directions and sizes, never names or contents.
        events = [tuple(r) for r in self.ws.db.execute("SELECT action,detail FROM events WHERE action LIKE 'browser file%'")]
        self.assertIn(("browser file delivered", f"{sid} · host to guest · {size} bytes"), events)
        self.assertIn(("browser file delivered", f"{sid} · guest to host · 10 bytes"), events)
        self.assertIn(("browser file declined", f"{sid} · guest to host"), events)
        self.assertFalse(any(meta[:24] in detail for _, detail in events))
        self.call(self.owner, "end", id=sid)
        self.assertNotIn(sid, self.ws.active)

    def test_browser_request_limits(self):
        def status(action, length):
            body = b'{"p":"' + b"x" * (length - 8) + b'"}'
            result = []
            env = dict(REQUEST_METHOD="POST", PATH_INFO="/v1/" + action, HTTP_AUTHORIZATION="Bearer " + self.owner,
                       CONTENT_TYPE="application/json", CONTENT_LENGTH=str(len(body)))
            env["wsgi.input"] = io.BytesIO(body)
            b"".join(self.ws.application(env, lambda line, _: result.append(line)))
            return int(result[0][:3])
        for action, limit in (("web-chunk", 88064), ("web-part", 88064), ("web-sound", 16384), ("web-input", 4096),
                              ("web-frame", 394240)):
            self.assertEqual(status(action, limit + 1), 413)
            self.assertNotEqual(status(action, limit), 413)

    def test_case_page_includes_only_visible_bookings(self):
        with self.ws.db as db:
            for i in range(105):
                who=self.bob if i%2 else self.sue
                rid=db.execute("INSERT INTO requests(at,author,subject) VALUES (?,?,?)",
                               (self.now,who["id"],str(i))).lastrowid
                db.executemany("INSERT INTO bookings VALUES (?,?)",[(rid,self.now+k) for k in (7200,3600)])
            queries=[]
            db.set_trace_callback(queries.append)
            try:
                page=operations.cases(db,True,1,False,self.now)
            finally:
                db.set_trace_callback(None)
            self.assertEqual(len(queries),1)
            self.assertEqual([int(r["subject"]) for r in page],list(range(104,4,-1)))
            self.assertTrue(all(r["bookings"]==[self.now+3600,self.now+7200] for r in page))
            mine=operations.cases(db,False,self.bob["id"],False,self.now)
            self.assertEqual(len(mine),52)
            self.assertTrue(all(r["author"]==self.bob["id"] for r in mine))

    def test_roles(self):
        for action in ("audit", "issue", "revoke"):
            with self.assertRaises(Error):
                self.call(self.bob, action, id=1)
        admin = self.issue("Lead", "admin")
        with self.assertRaises(Error):
            self.call(admin, "update", id=self.bob["id"], role="admin", team="Audio", days=0)
        with self.assertRaises(Error):
            self.publish(host=self.sue, viewer=self.bob)
        with self.assertRaises(Error):
            self.publish(viewer=self.issue("Alex", "member", "Art"))
        with self.assertRaises(Error):
            self.publish(flags=CONTROL)
        with self.assertRaises(Error):
            self.publish(displays=10)
        with self.assertRaises(Error):
            self.publish(link="flux://1.1.1.1:80/" + "x"*43)
        self.call(self.owner, "policy", **dict(DEFAULT, allow=255))
        with self.assertRaises(Error):
            self.publish(flags=CONTROL, policy=dict(DEFAULT, allow=255))

    def test_nested_groups_and_custom_roles(self):
        config = dict(FLUX_GROUP_PARENTS='{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}',
                      FLUX_GROUP_ROUTES='[["Studio","Help"]]', FLUX_SUPPORT_GROUPS="Studio",
                      FLUX_GROUP_LIMITS='{"Studio":9,"Audio":1}',
                      FLUX_CUSTOM_ROLES='{"Assistant":{"base":"member","allow":8},"Observer":{"base":"viewer","allow":511}}')
        self.ws = Workspace(self.db,lambda:self.now,config)
        self.addCleanup(self.ws.db.close)
        self.owner = self.ws.call(self.master, "login", {})["session"]
        assistant = self.issue("Assistant A","Assistant","Mix")
        observer = self.issue("Observer A","Observer","Help")
        self.issue("Editor","member","Edit")
        self.issue("Studio Head","member","Studio")
        data = self.call(assistant,"directory")
        visible = {m["name"]:m for m in data["members"]}
        self.assertIn("Studio Head",visible)
        self.assertNotIn("Editor",visible)
        self.assertEqual(visible["Assistant A"]["allow"],0)
        self.assertEqual(visible["Assistant A"]["role"],"member")
        self.assertEqual(visible["Observer A"]["allow"],73)
        self.assertTrue(data["supportEnabled"])
        self.assertEqual(data["customRoles"],{})
        self.assertIn("Assistant",self.call(self.owner,"directory")["customRoles"])
        self.assertRaises(Error,self.call,assistant,"message",member=observer["id"],message="forbidden")
        self.assertRaises(Error,self.publish,host=assistant,viewer=observer,flags=CHAT)
        self.assertRaises(Error,self.publish,host=observer,viewer=assistant,flags=0)
        self.assertRaises(Error,self.publish,host=self.owner,viewer=assistant,flags=CHAT)
        self.assertTrue(self.publish(host=assistant,viewer=observer,flags=0))
        self.assertRaises(Error,Workspace,self.db,config={})
        for bad in (dict(FLUX_GROUP_PARENTS='{"A":"B","B":"A"}'),
                    dict(FLUX_GROUP_LIMITS='{"Team":true}'),
                    dict(FLUX_CUSTOM_ROLES='{"Agent":{"base":"admin","allow":511}}'),
                    dict(FLUX_CUSTOM_ROLES='{"owner":{"base":"member","allow":1}}')):
            self.assertRaises(Error,Workspace,":memory:",config=bad)

    def test_departments(self):
        self.ws = Workspace(self.db, lambda:self.now,
                            dict(FLUX_GROUP_PARENTS='{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'))
        self.addCleanup(self.ws.db.close)
        self.owner = self.ws.call(self.master, "login", {})["session"]
        admin = self.issue("Admin", "admin", "Studio")
        self.assertRaises(Error, self.call, self.owner, "issue", name="X", role="member", team="Mix", days=1, scope="Mix")
        self.assertRaises(Error, self.call, admin, "issue", name="Y", role="admin", team="Mix", days=1, scope="Mix")
        lead = self.ws.call(self.owner, "issue", dict(name="Audio Lead", role="admin", team="Audio", days=0, scope="Audio"))
        lead["key"] = self.ws.call(lead["key"], "login", {})["session"]
        mixer = self.issue("Mixer", "member", "Mix")
        editor = self.issue("Editor", "member", "Edit")
        self.assertRaises(Error, self.call, lead, "issue", name="Cutter", role="member", team="Edit", days=1)
        helper = self.call(lead, "issue", name="Helper", role="viewer", team="Mix", days=1)
        self.assertEqual(self.call(lead, "directory")["department"], "Audio")
        for action in ("rotate", "revoke"):
            self.assertRaises(Error, self.call, lead, action, id=editor["id"])
            self.assertRaises(Error, self.call, lead, action, id=admin["id"])
        self.assertRaises(Error, self.call, lead, "update", id=mixer["id"], role="member", team="Edit", days=0)
        self.call(lead, "update", id=mixer["id"], role="member", team="Audio", days=0)
        self.call(lead, "rotate", id=helper["id"])
        self.assertRaises(Error, self.call, lead, "wake", target="Studio")
        self.assertFalse(self.call(lead, "directory")["wakeTargets"])
        # Sessions, requests and devices outside the department stay hidden.
        outside = self.publish(host=editor, viewer=self.issue("Watcher", "member", "Edit"))
        listener = self.issue("Listener", "viewer", "Audio")
        inside = self.publish(host=mixer, viewer=listener)
        self.assertEqual([s["id"] for s in self.call(lead, "directory")["sessions"]], [inside])
        self.assertEqual(len(self.call(admin, "directory")["sessions"]), 2)
        theirs = self.call(editor, "request", subject="Edit bay")["id"]
        ours = self.call(mixer, "request", subject="Audio desk")["id"]
        self.assertEqual([r["id"] for r in self.call(lead, "directory")["requests"]], [ours])
        self.assertRaises(Error, self.call, lead, "conversation", id=theirs)
        self.call(lead, "reply", id=ours, message="On it")
        self.call(self.owner, "assign", id=theirs, member=lead["id"])
        self.assertIn(theirs, [r["id"] for r in self.call(lead, "directory")["requests"]])
        values = dict(installation="b"*32, name="Bay", platform="Windows", arch="x64", version="1.0.0", cores=4, screens=1)
        device = self.call(editor, "enroll", **values)["id"]
        self.assertRaises(Error, self.call, lead, "forget", id=device)
        actors = {e["actor"] for e in self.call(lead, "audit")["events"]}
        self.assertTrue(actors and actors <= {"Audio Lead", "Bob", "Sue", "Mixer", "Helper", "Listener"})
        self.assertIn("Editor", {e["actor"] for e in self.call(admin, "audit")["events"]})
        self.call(mixer, "end", id=inside)
        self.assertEqual(self.call(lead, "usage", days=1)["rows"], [])
        logins = self.call(lead, "logins")["logins"]
        self.assertNotIn(editor["id"], {r["member"] for r in logins})
        target = next(r["id"] for r in self.call(self.owner, "logins")["logins"] if r["member"] == editor["id"])
        self.assertRaises(Error, self.call, lead, "terminate", id=target)
        # Editing without a scope keeps the department. An empty scope removes it.
        self.call(self.owner, "update", id=lead["id"], role="admin", team="Audio", days=0)
        self.assertEqual(self.call(lead, "directory")["department"], "Audio")
        self.call(self.owner, "update", id=lead["id"], role="admin", team="Audio", days=0, scope="")
        self.assertIsNone(self.call(lead, "directory")["department"])
        self.call(lead, "end", id=outside)

    def test_department_does_not_oversee_administrators(self):
        self.ws = Workspace(self.db, lambda:self.now, dict(FLUX_GROUP_PARENTS='{"Mix":"Audio"}'))
        self.addCleanup(self.ws.db.close)
        self.owner = self.ws.call(self.master, "login", {})["session"]
        boss = self.issue("Boss", "admin", "Mix")
        lead = self.ws.call(self.owner, "issue", dict(name="Lead", role="admin", team="Audio", days=0, scope="Audio"))
        lead["key"] = self.ws.call(lead["key"], "login", {})["session"]
        peer = self.ws.call(self.owner, "issue", dict(name="Peer", role="admin", team="Mix", days=0, scope="Audio"))
        peer["key"] = self.ws.call(peer["key"], "login", {})["session"]
        mixer = self.issue("Mixer", "member", "Mix")
        self.call(boss, "issue", name="Cutter", role="member", team="Edit", days=1)
        shared = self.publish(host=boss, viewer=self.issue("Watcher", "member", "Edit"))
        members = self.ws.members(self.now)
        self.assertEqual(sorted(self.ws.department(members[lead["id"]], members)), sorted([lead["id"], mixer["id"], self.bob["id"], self.sue["id"]]))
        actors = {e["actor"] for e in self.call(lead, "audit")["events"]}
        self.assertIn("Mixer", actors)
        self.assertFalse(actors & {"Boss", "Peer"})
        logins = {r["member"] for r in self.call(lead, "logins")["logins"]}
        self.assertEqual(logins & {boss["id"], peer["id"], mixer["id"], lead["id"]}, {mixer["id"], lead["id"]})
        self.assertNotIn(shared, [s["id"] for s in self.call(lead, "directory")["sessions"]])
        self.assertIn(shared, [s["id"] for s in self.call(self.owner, "directory")["sessions"]])

    def test_extension_framework(self):
        from team import extensions
        from team.service import BUILTIN
        seen = []
        module = types.ModuleType("team.sample")
        def echo(ctx):
            ctx.require_admin()
            return {"me": ctx.uid, "remote": ctx.remote, "workspace": ctx.workspace_admin}
        def later(ctx):
            def work():
                self.assertFalse(self.ws.lock.locked())
                return {"done": True}
            return work
        module.ACTIONS = {"sample-echo": echo, "sample-later": later}
        module.LIMITS = {"sample-echo": 8192}
        module.ROUTES = {("GET", "/sample"): lambda ws, env: (200, [("Content-Type", "text/plain")], ([b"a", b"bc"], 3))}
        module.event = lambda ws, kind, data: seen.append((kind, data["action"]))
        module.directory = lambda ctx: {"on": True}
        self.ws.extensions = extensions.Registry([module], BUILTIN)
        self.assertEqual(self.ws.call(self.owner, "sample-echo", {}, remote="10.0.0.2"),
                         {"me": 1, "remote": "10.0.0.2", "workspace": True})
        self.assertRaises(Error, self.call, self.bob, "sample-echo")
        self.assertEqual(self.call(self.owner, "sample-later"), {"done": True})
        self.assertEqual(self.call(self.owner, "directory")["features"], {"sample": {"on": True}})
        self.call(self.sue, "request", subject="Hello")
        self.assertIn(("ticket", "request"), seen)
        status = []
        body = self.ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": "/sample"},
                                   lambda s, headers: status.append((s, dict(headers))))
        self.assertEqual((status[0][0], b"".join(body)), ("200 OK", b"abc"))
        self.assertEqual(status[0][1]["Content-Type"], "text/plain")
        self.assertIn("frame-ancestors 'none'", status[0][1]["Content-Security-Policy"])
        clash = types.ModuleType("team.clash")
        clash.ACTIONS = {"directory": echo}
        self.assertRaises(RuntimeError, extensions.Registry, [clash], BUILTIN)

    def test_branding(self):
        def get(ws, path):
            out = []
            body = b"".join(ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": path},
                                           lambda status, headers: out.append((status, dict(headers)))))
            return out[0][0], out[0][1], body
        self.assertEqual(get(self.ws, "/brand.css")[2], b"")
        self.assertEqual(json.loads(get(self.ws, "/brand.json")[2]), {})
        self.assertIn("404", get(self.ws, "/brand-logo")[0])
        logo = self.db.parent / "logo.svg"
        logo.write_text('<svg xmlns="http://www.w3.org/2000/svg"><script>alert(1)</script></svg>')
        ws = Workspace(self.db, lambda: self.now, {"FLUX_BRAND_NAME": "Acme Remote", "FLUX_BRAND_ACCENT": "#FF6600",
                                                   "FLUX_BRAND_LOGO": str(logo)})
        self.addCleanup(ws.db.close)
        info = json.loads(get(ws, "/brand.json")[2])
        self.assertEqual((info["name"], info["accent"], info["logo"]), ("Acme Remote", "#ff6600", True))
        self.assertIn(b"--accent:#ff6600", get(ws, "/brand.css")[2])
        status, headers, body = get(ws, "/brand-logo")
        self.assertEqual((status, headers["Content-Type"]), ("200 OK", "image/svg+xml"))
        self.assertIn("sandbox", headers["Content-Security-Policy"])
        self.assertIn("img-src 'self'", get(ws, "/")[1]["Content-Security-Policy"])
        self.assertEqual(get(ws, "/brand.js")[0], "200 OK")
        owner = ws.call(self.master, "login", {})["session"]
        self.assertEqual(ws.call(owner, "directory", {})["features"]["branding"]["name"], "Acme Remote")
        for bad in ({"FLUX_BRAND_NAME": "<b>x</b>"}, {"FLUX_BRAND_ACCENT": "orange"},
                    {"FLUX_BRAND_LOGO": "relative.png"}):
            self.assertRaises(Error, Workspace, ":memory:", config=bad)

    def test_additional_file_grants(self):
        policy = dict(DEFAULT, allow=CHAT | FILES)
        self.call(self.owner, "policy", **policy)
        first = self.issue("First", "member")
        second = self.issue("Second", "member")
        for flags in (CHAT, FILES):
            session = self.publish(viewer=first, flags=flags, policy=policy)
            self.call(first, "claim", id=session)
            self.call(self.bob, "approve", id=session)
            self.assertRaises(Error, self.publish, viewer=self.sue, flags=FILES, policy=policy)
            if flags == CHAT:
                self.assertRaises(Error, self.publish, viewer=second, flags=FILES, policy=policy)
            else:
                self.assertTrue(self.publish(viewer=second, flags=FILES, policy=policy))
            self.call(self.bob, "end", id=session)

    def test_invitation(self):
        sid = self.publish()
        self.assertNotIn(self.invite, str(self.call(self.sue, "directory")))
        self.assertRaises(Error, self.call, self.owner, "claim", id=sid)
        self.assertRaises(Error, self.call, self.bob, "approve", id=sid)
        def claim(_):
            try:
                return self.call(self.sue, "claim", id=sid)["link"]
            except Error:
                return None
        with concurrent.futures.ThreadPoolExecutor(5) as pool:
            self.assertEqual(list(pool.map(claim, range(5))).count(self.invite), 1)
        self.assertRaises(Error, self.call, self.sue, "approve", id=sid)
        self.assertEqual(self.call(self.bob, "approve", id=sid)["seconds"], 15)
        self.call(self.bob, "lease", id=sid)
        usage = self.call(self.owner, "usage", days=7)["rows"]
        self.assertEqual(usage[0]["approvals"], 1)
        self.assertRaises(Error, self.call, self.sue, "usage", days=7)
        self.call(self.owner, "revoke", id=self.sue["id"])
        self.assertRaises(Error, self.call, self.bob, "lease", id=sid)
        self.assertRaises(Error, self.call, self.sue, "directory")
        audit = self.call(self.owner, "audit")["events"]
        self.assertIn("withdrawn", [e["action"] for e in audit])
        for secret in (self.invite, self.master, self.owner, self.sue["key"]):
            self.assertNotIn(secret.encode(), self.db.read_bytes())

    def test_limits(self):
        sid = self.publish()
        self.now += 301
        self.assertRaises(Error, self.call, self.sue, "claim", id=sid)
        sid = self.publish()
        self.call(self.sue, "claim", id=sid)
        self.call(self.bob, "approve", id=sid)
        self.now += 17
        self.assertRaises(Error, self.call, self.bob, "lease", id=sid)
        sid = self.publish()
        rule = dict(DEFAULT, start=12, end=18)
        self.call(self.owner, "policy", **rule)
        self.assertRaises(Error, self.call, self.sue, "claim", id=sid)
        self.assertRaises(Error, self.publish, policy=rule)
        self.assertRaises(Error, self.publish)
        self.now += 86400
        self.assertRaises(Error, self.call, self.sue, "directory")

    def test_support_and_keys(self):
        rid = self.call(self.sue, "request", subject="Fix audio")["id"]
        self.assertEqual(self.call(self.bob, "directory")["requests"], [])
        self.assertRaises(Error, self.call, self.bob, "take", id=rid)
        self.call(self.owner, "take", id=rid)
        self.assertEqual(self.call(self.sue, "directory")["requests"][0]["assigned"], 1)
        self.call(self.sue, "close", id=rid)
        key = self.call(self.owner, "rotate", id=self.bob["id"])
        self.assertRaises(Error, self.call, self.bob, "directory")
        bearer = self.call(key, "login")["session"]
        self.assertEqual(self.call(bearer, "directory")["me"], self.bob["id"])

    def test_names_come_free_again(self):
        def add(user, name, **extra):
            return self.call(user, "issue", **dict(dict(name=name, role="member", team="Audio", days=1), **extra))
        names = lambda: {m["name"]: m["id"] for m in self.call(self.owner, "directory")["members"]}
        for name in ("D'Angelo", "O’Brien", "José Muñoz"):
            self.assertEqual(add(self.owner, name)["id"], names()[name])
        for name in ("", " ", "a<b", "a [1]", "x" * 49):
            self.assertRaises(Error, add, self.owner, name)
        self.assertRaises(Error, add, self.owner, "Dot", team="D'Angelo")

        first = add(self.owner, "Robin")
        self.assertRaises(Error, add, self.owner, "Robin")
        self.assertRaises(Error, add, self.owner, "robin")
        self.call(self.owner, "revoke", id=first["id"])
        self.assertNotIn("Robin", names())
        second = add(self.owner, "robin")
        self.assertNotEqual(first["id"], second["id"])
        self.assertEqual(names()["robin"], second["id"])
        self.assertRaises(Error, self.call, first, "login")
        self.assertEqual(self.call(self.call(second, "login")["session"], "directory")["me"], second["id"])

        # The same after the access ran out.
        session = self.call(second, "login")["session"]
        self.ws.db.execute("UPDATE members SET expires=1 WHERE id=?", (second["id"],))
        third = add(self.owner, "Robin", days=0)
        self.assertEqual(names()["Robin"], third["id"])
        self.assertRaises(Error, self.call, second, "login")
        self.assertRaises(Error, self.call, session, "directory")

        # Not for accounts of an identity provider, nor beyond what an administrator manages.
        self.call(self.owner, "revoke", id=third["id"])
        self.ws.db.execute("INSERT INTO identities VALUES (?,'https://id.test','robin',1)", (third["id"],))
        self.assertRaises(Error, add, self.owner, "Robin")
        lead, chief = self.issue("Lead", "admin"), self.issue("Chief", "admin")
        self.call(self.owner, "revoke", id=chief["id"])
        with self.assertRaisesRegex(Error, "former member"):
            add(lead, "Chief")
        self.assertTrue(add(self.owner, "Chief"))
        # An account that only signs in through one is like any other, but its link stays with the former member.
        linked = add(self.owner, "Linked")
        self.ws.db.execute("INSERT INTO identities VALUES (?,'https://id.test','linked',0)", (linked["id"],))
        self.call(self.owner, "revoke", id=linked["id"])
        self.assertTrue(add(self.owner, "Linked"))
        self.assertEqual(self.ws.db.execute("SELECT uid FROM identities WHERE sub='linked'").fetchone()[0], linked["id"])

    def test_operations(self):
        self.ws.automatic=True
        rid=self.call(self.sue,"request",subject="Review image",priority="Urgent")["id"]
        self.now += 901
        item=self.call(self.owner,"directory")["requests"][0]
        self.assertTrue(item["overdue"])
        self.assertEqual(item["assigned"],1)
        self.assertRaises(Error,self.call,self.bob,"conversation",id=rid)
        self.assertRaises(Error,self.call,self.sue,"schedule",id=rid,when=self.now+400)
        self.call(self.sue,"reply",id=rid,message="Ready")
        self.call(self.owner,"reply",id=rid,message="Confirmed")
        self.assertEqual(len(self.call(self.sue,"conversation",id=rid)["replies"]),2)
        for message in ["Still blocked","Checking network","Looking at the monitor","Back online"]:
            self.call(self.sue,"reply",id=rid,message=message)
        thread=self.call(self.owner,"conversation",id=rid)
        self.assertEqual(len(thread["replies"]),6)
        self.assertEqual(len(thread["highlights"]),4)
        self.assertEqual(thread["highlights"][-1]["message"],"Back online")
        self.assertTrue(all(item in thread["replies"] for item in thread["highlights"]))
        self.assertFalse(self.call(self.sue,"directory")["requests"][0]["overdue"])
        self.call(self.owner,"schedule",id=rid,when=self.now+3600)
        other=self.call(self.sue,"request",subject="Second")["id"]
        self.assertRaises(Error,self.call,self.owner,"schedule",id=other,when=self.now+3700)
        self.call(self.owner,"assign",id=rid,member=1)
        self.call(self.owner,"schedule",id=other,when=self.now+3700)
        self.call(self.owner,"close",id=rid)
        self.assertRaises(Error,self.call,self.owner,"survey",id=rid,rating=5)
        self.call(self.sue,"survey",id=rid,rating=4)
        self.assertRaises(Error,self.call,self.sue,"survey",id=rid,rating=5)
        self.assertEqual(self.call(self.owner,"directory")["closed"][0]["rating"],4)
        self.assertNotIn("Confirmed",str(self.call(self.owner,"audit")))

    def test_configured_wake(self):
        self.ws.wake_targets=operations.wake_config('{"Studio":"020000000001"}')
        self.assertRaises(Error,operations.wake_config,'{"all":"ffffffffffff"}')
        self.assertEqual(self.call(self.bob,"directory")["wakeTargets"],[])
        self.assertEqual(self.call(self.owner,"directory")["wakeTargets"],["Studio"])
        with patch.object(operations,"broadcast",return_value=102) as sender:
            self.assertRaises(Error,self.call,self.bob,"wake",target="Studio")
            self.assertRaises(Error,self.call,self.owner,"wake",target="Elsewhere")
            self.assertTrue(self.call(self.owner,"wake",target="Studio")["sent"])
            self.assertRaises(Error,self.call,self.owner,"wake",target="Studio")
            sender.assert_called_once_with(bytes([255])*6+bytes.fromhex("020000000001")*16)

    def test_wake_sends_without_lock(self):
        self.ws.wake_targets=operations.wake_config('{"Studio":"020000000001"}')
        held=[]
        def send(packet):
            held.append(self.ws.lock.locked())
            return len(packet)
        actions=lambda n: [e["action"] for e in self.call(self.owner,"audit")["events"][:n]]
        with patch.object(operations,"broadcast",side_effect=send):
            self.assertTrue(self.call(self.owner,"wake",target="Studio")["sent"])
        # The packet leaves after the workspace lock is released. The request was audited before.
        self.assertEqual((held,actions(1)),([False],["wake requested"]))
        self.now+=61
        with patch.object(operations,"broadcast",side_effect=OSError("unreachable")):
            with self.assertRaises(Error) as err:
                self.call(self.owner,"wake",target="Studio")
        self.assertEqual((err.exception.status,actions(2)),(503,["wake failed","wake requested"]))
        # Nothing left the server, so a second try need not wait a minute.
        with patch.object(operations,"broadcast",side_effect=send):
            self.assertTrue(self.call(self.owner,"wake",target="Studio")["sent"])
        self.assertEqual(held,[False,False])

    def test_contact_groups(self):
        other=self.issue("Taylor","member","Sales")
        self.assertRaises(Error,self.call,other,"messages",member=self.sue["id"])
        self.call(self.bob,"message",member=self.sue["id"],message="private test message")
        stored=self.call(self.sue,"messages",member=self.bob["id"])["messages"]
        self.assertEqual(stored[0]["message"],"private test message")
        self.assertNotIn("private test message",str(self.call(self.owner,"audit")))
        self.assertEqual(self.call(self.owner,"messages",member=self.bob["id"])["messages"],[])
        self.call(self.owner,"policy",**dict(DEFAULT,allow=0))
        self.assertRaises(Error,self.call,self.bob,"messages",member=self.sue["id"])

    def test_entitlement_and_recurrence(self):
        self.ws.automatic=True
        self.ws.support_groups={"Design"}
        self.assertFalse(self.call(self.bob,"directory")["supportEnabled"])
        self.assertRaises(Error,self.call,self.bob,"request",subject="test")
        self.ws.support_groups={"Audio"}
        self.ws.case_limit=2
        rid=self.call(self.bob,"request",subject="first")["id"]
        other=self.call(self.bob,"request",subject="another")["id"]
        self.assertRaises(Error,self.call,self.bob,"request",subject="limit")
        first=self.now+3600
        self.call(self.owner,"schedule",id=rid,when=first,weeks=3)
        self.assertRaises(Error,self.call,self.owner,"schedule",id=other,when=first+604800+10)
        self.call(self.owner,"schedule",id=other,when=first+1800,weeks=2)
        self.assertRaises(Error,self.call,self.owner,"schedule",id=rid,when=first+2000,weeks=4)
        first_case=self.call(self.bob,"directory")["requests"][1]
        self.assertEqual(first_case["bookings"],[first,first+604800,first+2*604800])
        previous=first_case["bookings"]
        edited=[first,first+2*604800,first+3*604800]
        self.assertRaises(Error,self.call,self.bob,"schedule",id=rid,bookings=edited,previous=previous)
        for invalid in ([first], [first,first+2,first+86400], [first+1,first+86400,first+172800],
                        [False,first,first+3600], [self.now,first,first+3600]):
            self.assertRaises(Error,self.call,self.owner,"schedule",id=rid,bookings=invalid,previous=previous)
        self.call(self.owner,"schedule",id=rid,bookings=edited,previous=previous)
        self.assertRaises(Error,self.call,self.owner,"schedule",id=rid,bookings=previous,previous=previous)
        self.assertEqual(self.call(self.bob,"directory")["requests"][1]["bookings"],edited)
        self.call(self.owner,"schedule",id=rid,when=0)
        self.assertEqual(self.call(self.bob,"directory")["requests"][1]["bookings"],[])

    def test_inventory(self):
        self.ws.endpoints=1
        values=dict(installation="a"*32,name="Suite",platform="Windows",arch="x64",version="0.6.0",cores=8,screens=2)
        who=self.issue("Chris2","member","Sales")
        did=self.call(self.bob,"enroll",**values)["id"]
        self.assertEqual(self.call(self.bob,"enroll",**values)["id"],did)
        self.assertRaises(Error,self.call,who,"enroll",**values)
        self.assertEqual(self.call(who,"devices")["devices"],[])
        self.assertTrue(self.call(self.sue,"devices")["devices"][0]["recent"])
        self.now+=151
        self.assertFalse(self.call(self.owner,"devices")["devices"][0]["recent"])
        self.call(self.bob,"heartbeat",installation=values["installation"])
        self.assertRaises(Error,self.call,self.sue,"forget",id=did)
        self.call(self.owner,"forget",id=did)
        self.assertRaises(Error,self.call,self.bob,"heartbeat",installation=values["installation"])

    def test_opt_in_device_health(self):
        values=dict(installation="e"*32,name="Desk",platform="Windows",arch="x64",version="0.8.0",cores=8,screens=2)
        health=dict(totalMiB=1000,freeMiB=99,kernel="10",qt="6.8.3",edition="Lite")
        self.call(self.bob,"enroll",**values)
        heartbeat=lambda report:self.call(self.bob,"heartbeat",installation=values["installation"],health=report)
        self.assertRaises(Error,heartbeat,health)
        self.call(self.bob,"enroll",**values,health=health)
        heartbeat(health)
        self.assertNotIn("health",self.call(self.sue,"devices")["devices"][0])
        self.assertTrue(self.call(self.owner,"devices")["devices"][0]["health"]["lowSpace"])
        self.assertRaises(Error,heartbeat,dict(health,freeMiB=1001))
        self.assertRaises(Error,heartbeat,dict(health,path="private"))
        self.assertRaises(Error,heartbeat,dict(health,edition="unknown"))
        self.now+=151
        device=reports.snapshot(self.ws.db,self.now,7)["devices"][0]
        self.assertEqual(device["alerts"],["stale","low disk space"])
        heartbeat(dict(health,freeMiB=100))
        actions=[row["action"] for row in self.call(self.owner,"audit")["events"]]
        self.assertEqual(actions.count("low disk space"),1)
        self.assertEqual(actions.count("disk space recovered"),1)
        self.call(self.bob,"enroll",**values)
        self.assertNotIn("health",self.call(self.owner,"devices")["devices"][0])

    def test_preapproval(self):
        seed=base64.b32decode(self.ws.set_factor("Bob",True))
        def publish(flags=0):
            return self.publish(host=self.owner,viewer=self.bob,preapproved=True,flags=flags)
        self.assertRaises(Error,publish)
        self.ws.preapproval=self.ws.step_up=True
        self.assertRaises(Error,publish,CHAT)
        sid=publish()
        key=self.call(self.owner,"rotate",id=self.bob["id"])["key"]
        self.assertNotIn(sid,self.ws.active)
        session=self.call(key,"login",code=totp(seed,self.now//30))["session"]
        sid=publish()
        self.assertRaises(Error,self.call,self.owner,"approve",id=sid)
        self.assertRaises(Error,self.call,session,"claim",id=sid)
        self.now+=30
        self.call(session,"claim",id=sid,code=totp(seed,self.now//30))
        self.call(self.owner,"approve",id=sid)
        self.assertEqual(self.ws.active[sid]["until"],self.now+900)
        self.assertRaises(Error,self.publish,host=self.owner)

    def test_audit_seal_migration_and_tampering(self):
        config = {"FLUX_AUDIT_SECRET":"x" * 40}
        self.assertRaises(ValueError, Workspace, self.db, config=config)
        ws = Workspace(self.db, lambda:self.now, config, seal_audit=True)
        self.addCleanup(ws.db.close)
        key = ws.audit_key
        checkpoint = audit.verify(ws.db, key)[0]
        owner = ws.call(self.master, "login", {})["session"]
        later = audit.verify(ws.db, key, checkpoint)[0]
        self.assertNotEqual(checkpoint, later)
        self.assertRaises(audit.IntegrityError, Workspace, self.db, config={})
        self.assertRaises(audit.IntegrityError, Workspace, self.db, config={"FLUX_AUDIT_SECRET":"y"*40})
        self.assertRaises(ValueError, Workspace, self.db, config=config, seal_audit=True)
        older = ("UPDATE events SET actor=9 WHERE id=1", "DELETE FROM events WHERE id=2")
        for change in (*older, "UPDATE events SET action='other'", "DELETE FROM events WHERE id=(SELECT MAX(id) FROM events)",
                       "UPDATE audit_seal SET base=6", "DELETE FROM audit_seal"):
            ws.db.execute(change)
            self.assertRaises(audit.IntegrityError, audit.verify, ws.db, key, full=True)
            # The audit view reads the events after the newest one it checked, and that one. Older events
            # changed through the service's own connection need the full check: startup, pruning, team/audit.py.
            if change not in older:
                self.assertRaises(audit.IntegrityError, ws.call, owner, "audit", {})
            ws.db.rollback()
            self.assertEqual(audit.verify(ws.db, key, later)[0], later)
        with self.assertRaises(RuntimeError), ws.db:
            ws.log(1,"test","rollback")
            raise RuntimeError()
        self.assertEqual(audit.verify(ws.db, key)[0], later)

    def test_audit_retention_and_restart(self):
        path = self.db.parent/"sealed.sqlite"
        config = {"FLUX_AUDIT_SECRET":"s"*40,"FLUX_AUDIT_DAYS":"2"}
        ws = Workspace(path,lambda:self.now,config)
        master = ws.initialize("New", "Owner")
        first = audit.verify(ws.db, ws.audit_key)[0]
        self.now += 86400
        ws.call(master, "login", {})
        second = audit.verify(ws.db, ws.audit_key, first)[0]
        ws.db.close()
        ws = Workspace(path,lambda:self.now,config)
        self.addCleanup(ws.db.close)
        self.now += 2*86400
        owner = ws.call(master, "login", {})["session"]
        ids = [r["id"] for r in ws.call(owner,"audit",{})["events"]]
        self.assertEqual(ids,[3,2])
        self.assertEqual(audit.verify(ws.db, ws.audit_key, first)[1],1)
        self.now += 4*86400
        ws.call(master,"login",{})
        self.assertEqual([r[0] for r in ws.db.execute("SELECT id FROM events")],[4])
        self.assertEqual(audit.verify(ws.db,ws.audit_key)[1],3)
        self.assertRaises(audit.IntegrityError,audit.verify,ws.db,ws.audit_key,second)
        self.assertRaises(ValueError,Workspace,":memory:",config={"FLUX_AUDIT_DAYS":"7"})

    def test_reports(self):
        old=reports.export(self.ws.db,self.db.parent,self.now,7,0)
        report=reports.export(self.ws.db,self.db.parent,self.now+86400,7,1)
        self.assertFalse(old.exists())
        self.assertTrue(json.loads(report.read_text())["events"])
        self.assertNotIn(self.master,report.read_text())
        env={"FLUX_WEBHOOK":"https://events.test/incoming","FLUX_WEBHOOK_SECRET":"k"*43}
        def failed(_):
            raise OSError("offline")
        self.assertRaises(OSError,reports.forward,self.ws.db,self.db.parent,self.now,env,failed)
        events=[]
        self.assertGreater(reports.forward(self.ws.db,self.db.parent,self.now,env,events.append),0)
        self.assertEqual(reports.forward(self.ws.db,self.db.parent,self.now,env,events.append),0)
        signature=hmac.new(b"k"*43,str(self.now).encode()+b"."+events[0].data,hashlib.sha256).hexdigest()
        self.assertEqual(events[0].get_header("X-flux-signature"),"sha256="+signature)
        self.assertNotIn(self.master.encode(),events[0].data)
        self.assertEqual(len(events),1)

    def test_terminate_login(self):
        other=self.call(self.master,"login")["session"]
        self.assertEqual(len(self.call(self.bob,"logins")["logins"]),1)
        records=self.call(self.owner,"logins")["logins"]
        target=next(r["id"] for r in records if r["member"]==self.sue["id"])
        sid=self.publish()
        self.call(self.sue,"claim",id=sid)
        self.call(self.bob,"approve",id=sid)
        self.assertRaises(Error,self.call,self.bob,"terminate",id=target)
        self.call(other,"terminate",id=target)
        self.assertRaises(Error,self.call,self.sue,"directory")
        self.assertRaises(Error,self.call,self.bob,"lease",id=sid)
        self.assertEqual(self.call(self.owner,"directory")["me"],1)

    def test_authenticator(self):
        self.assertEqual(totp(b"12345678901234567890", 1), "287082")
        seed = base64.b32decode(self.ws.set_factor("Chris", True))
        self.assertRaises(Error, self.call, self.owner, "directory")
        self.assertRaises(Error, self.call, self.master, "directory")
        self.assertRaises(Error, self.call, self.master, "login")
        code = totp(seed, self.now // 30)
        session = self.call(self.master, "login", code=code)["session"]
        self.assertRaises(Error, self.call, self.master, "login", code=code)
        self.call(session, "logout")
        self.assertRaises(Error, self.call, session, "directory")
        for _ in range(4):
            self.assertRaises(Error, self.call, self.master, "login", code="x")
        with self.assertRaises(Error) as err:
            self.call(self.master, "login", code=code)
        self.assertEqual(err.exception.status, 429)
        self.now += 65
        session = self.call(self.master, "login", code=totp(seed, self.now // 30))["session"]
        self.now += 43201
        self.assertRaises(Error, self.call, session, "directory")

    def test_trusted_tls_device_binding(self):
        first, other = b"verified certificate fixture", b"other certificate fixture"
        pins = [hashlib.sha256(cert).hexdigest() for cert in (first, other)]
        ws = Workspace(self.db, lambda:self.now, {"FLUX_DEVICE_CERTS":json.dumps({"1":pins}),
                                                "FLUX_BROWSER_GUESTS":"1","FLUX_NETWORKS":"10.25.0.0/16"})
        self.addCleanup(ws.db.close)
        self.assertFalse(ws.browser_guests)
        def post(action,token,cert=None,network="10.25.0.2",verified="SUCCESS"):
            result=[]
            env=dict(REQUEST_METHOD="POST",PATH_INFO="/v1/"+action,HTTP_AUTHORIZATION="Bearer "+token,
                     CONTENT_TYPE="application/json",CONTENT_LENGTH="2",REMOTE_ADDR=network,
                     HTTP_SSL_CLIENT_CERT=ssl.DER_cert_to_PEM_cert(first),HTTP_SSL_CLIENT_VERIFY="SUCCESS")
            env["wsgi.input"]=io.BytesIO(b"{}")
            env["wsgi.url_scheme"]="https"
            if cert:
                env["SSL_CLIENT_CERT"]=ssl.DER_cert_to_PEM_cert(cert)
                env["SSL_CLIENT_VERIFY"]=verified
            payload=b"".join(ws.application(env,lambda status,_:result.append(status)))
            return int(result[0][:3]),json.loads(payload)
        self.assertEqual(post("login",self.master)[0],403)
        self.assertEqual(post("login",self.master,b"unlisted")[0],403)
        self.assertEqual(post("login",self.master,first,verified="FAILED")[0],403)
        self.assertEqual(post("login",self.master,first,"192.168.1.1")[0],403)
        token=post("login",self.master,first)[1]["session"]
        self.assertEqual(post("directory",token,other)[0],403)
        self.assertEqual(post("directory",token,first)[0],200)
        # A device that is no longer in the list is out after the next start, however long it was signed in for.
        def pinned(*fingerprints):
            again=Workspace(self.db,lambda:self.now,{"FLUX_DEVICE_CERTS":json.dumps({"1":list(fingerprints)})})
            self.addCleanup(again.db.close)
            return len(again.sessions)
        self.assertEqual(pinned(*pins),1)
        self.assertEqual(pinned(pins[1]),0)
        self.assertEqual(pinned(*pins),0)
        self.assertEqual(post("logout",token,first)[0],200)
        self.assertFalse(ws.login_certs)
        self.assertRaises(Error,Workspace,":memory:",config={"FLUX_DEVICE_CERTS":'{}'})

    def test_idle_connection(self):
        # Browsers open connections ahead of their requests. One left idle must not hold up the rest.
        import http.client, socket, threading
        from wsgiref.simple_server import make_server
        from team.service import LocalServer, QuietHandler
        server = make_server("127.0.0.1", 0, self.ws.application, LocalServer, QuietHandler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with socket.create_connection(("127.0.0.1", server.server_port)):
                page = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=5)
                page.request("GET", "/watch")
                self.assertEqual(page.getresponse().status, 200)
                page.close()
        finally:
            server.shutdown()
            server.server_close()

    def start_local_server(self, app=None, server=None, handler=None):
        import threading
        from wsgiref.simple_server import make_server
        from team.service import LocalServer, QuietHandler
        httpd = make_server("127.0.0.1", 0, app or self.ws.application, server or LocalServer, handler or QuietHandler)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        self.addCleanup(httpd.server_close)
        self.addCleanup(httpd.shutdown)  # Cleanups run in reverse, so clients registered later close first.
        return httpd

    def test_slow_clients_are_disconnected(self):
        # Sending nothing or a byte at a time must not hold a connection. An incomplete request gets no answer.
        import socket, time
        from team.service import QuietHandler
        server = self.start_local_server(handler=type("Handler", (QuietHandler,), {"deadline": 0.5}))
        body = ("POST /v1/directory HTTP/1.0\r\nAuthorization: Bearer " + self.owner +
                "\r\nContent-Type: application/json\r\nContent-Length: 64\r\n\r\n").encode()
        for start in (b"", b"GET /watch HTTP/1.0\r\nX-Slow: ", body):
            with self.subTest(start), socket.create_connection(("127.0.0.1", server.server_port)) as client:
                client.sendall(start)
                client.settimeout(0.1)
                began, reply = time.monotonic(), None
                while reply is None and time.monotonic() - began < 3:
                    try:
                        if start:
                            client.send(b"x")
                        reply = client.recv(4096)
                    except socket.timeout:
                        pass
                    except OSError:
                        reply = b""
                self.assertEqual(reply, b"")
                self.assertLess(time.monotonic() - began, 2)
        self.assertTrue(0 < QuietHandler.deadline <= 120 and 0 < QuietHandler.timeout <= 120)

    def test_connection_cap(self):
        # Connections past the cap wait unaccepted for a slot instead of each starting a thread.
        import http.client, socket, struct, threading, time
        from team.service import LocalServer, QuietHandler
        server = self.start_local_server(server=type("Server", (LocalServer,), {"connections": 2}))
        address = ("127.0.0.1", server.server_port)

        def connect():
            client = socket.create_connection(address, timeout=5)
            self.addCleanup(client.close)
            return client

        def handlers():
            time.sleep(0.3)
            return {thread for thread in threading.enumerate() if "process_request_thread" in thread.name}
        idle = [connect(), connect()]
        busy = handlers()
        late = connect()
        self.assertFalse(handlers() - busy)
        late.sendall(b"GET /watch HTTP/1.0\r\n\r\n")
        late.settimeout(0.3)
        self.assertRaises(socket.timeout, late.recv, 1)
        idle.pop().close()
        late.settimeout(5)
        self.assertTrue(late.recv(4096).startswith(b"HTTP/1.0 200"))
        # One slot is left. Malformed requests and clients that reset must give it back.
        malformed = connect()
        malformed.sendall(b"NONSENSE\r\n\r\n")
        self.assertIn(b"400", malformed.recv(4096))
        reset = connect()
        reset.sendall(b"GET /watch HTTP/1.0\r\n")
        reset.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        reset.close()
        for _ in range(3):
            page = http.client.HTTPConnection(*address, timeout=5)
            page.request("POST", "/v1/directory", b"{}", {"Authorization": "Bearer " + self.owner,
                                                          "Content-Type": "application/json"})
            self.assertEqual(json.loads(page.getresponse().read())["title"], "Artists")
            page.close()
        # A handler that fails gives its slot back too.
        failing = self.start_local_server(
            server=type("Server", (LocalServer,), {"connections": 1, "handle_error": lambda *_: None}),
            handler=type("Handler", (QuietHandler,), {"handle": lambda _: 1 / 0}))
        for _ in range(3):
            with socket.create_connection(("127.0.0.1", failing.server_port), timeout=5) as client:
                self.assertEqual(client.recv(1), b"")
        self.assertTrue(0 < LocalServer.connections <= 1024)

    def test_slow_download_is_not_cut_off(self):
        # Only a client that accepts nothing for the timeout is dropped. A download may outlast both limits.
        import socket, time
        from team.service import QuietHandler
        # Give a loaded VM scheduling headroom between reads. Each block
        # still needs at least 64 reads, longer than one sendall timeout.
        block = 4 << 20

        class Handler(QuietHandler):
            timeout = deadline = 2.0

            def setup(self):
                self.request.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 65536)
                super().setup()

        def app(env, start_response):
            start_response("200 OK", [("Content-Length", str(2 * block))])
            return iter([b"x" * block] * 2)
        server = self.start_local_server(app, handler=Handler)
        client = socket.socket()
        self.addCleanup(client.close)
        client.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
        client.settimeout(5)
        client.connect(("127.0.0.1", server.server_port))
        client.sendall(b"GET / HTTP/1.0\r\n\r\n")
        began, received = time.monotonic(), bytearray()
        while chunk := client.recv(65536):
            received += chunk
            time.sleep(0.04)
        self.assertGreater(time.monotonic() - began, Handler.timeout)
        head, _, payload = bytes(received).partition(b"\r\n\r\n")
        self.assertTrue(head.startswith(b"HTTP/1.0 200"))
        self.assertEqual(len(payload), 2 * block, "slow download truncated")
        self.assertEqual(payload, b"x" * 2 * block)

    def test_http(self):
        for path in ("/", "/support", "/console.js", "/console.css", "/watch", "/watch.js", "/watch.css",
                     "/appearance.js", "/appearance.css", "/geist.woff2"):
            responses = []
            payload = self.ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": path},
                                          lambda status, headers: responses.append((status, dict(headers))))
            self.assertEqual(responses[0][0], "200 OK")
            self.assertIn("frame-ancestors 'none'", responses[0][1]["Content-Security-Policy"])
            self.assertNotIn(self.master.encode(), payload[0])
        responses = []
        self.ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": "/service.py"},
                            lambda status, _: responses.append(status))
        self.assertIn("405", responses[0])
        # Browsers request an icon on their own. An error would show in the console of every page.
        responses = []
        self.assertEqual(self.ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": "/favicon.ico"},
                                             lambda status, headers: responses.append((status, headers))), [])
        self.assertEqual(responses[0][0], "204 No Content")
        # A server may add headers to the list it gets, so it must not be the shared defaults.
        from team.service import HEADERS
        self.assertIsNot(responses[0][1], HEADERS)

        def post(body=b"{}", token=self.owner):
            result = []
            env = dict(REQUEST_METHOD="POST", PATH_INFO="/v1/directory", HTTP_AUTHORIZATION="Bearer "+token,
                       CONTENT_TYPE="application/json", CONTENT_LENGTH=str(len(body)))
            env["wsgi.input"] = io.BytesIO(body)
            payload = b"".join(self.ws.application(env, lambda status, _: result.append(status)))
            return int(result[0][:3]), json.loads(payload)
        self.assertEqual(post(token="wrong")[0], 401)
        self.assertEqual(post(b"3")[0], 400)
        self.assertEqual(post(b"x"*4097)[0], 413)
        self.assertEqual(post()[1]["title"], "Artists")


class Outbound(unittest.TestCase):
    """Outbound calls end at their total time limit, even when a server sends one byte at a time."""

    def serve(self, reply, filler, read=True):
        """A local server that sends reply at once, then filler every 0.2 seconds for up to six seconds."""
        listener = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(listener.close)

        def answer():
            try:
                conn, _ = listener.accept()
                with conn:
                    if read:
                        conn.recv(65536)
                    conn.sendall(reply)
                    end = time.monotonic() + 6
                    while filler and time.monotonic() < end:
                        time.sleep(0.2)
                        conn.sendall(filler)
            except OSError:  # The client gave up.
                pass
        threading.Thread(target=answer, daemon=True).start()
        return listener.getsockname()[1]

    def cut(self, module, total, call):
        """call raises TimeoutError at a 0.6-second limit that stands in for its own total."""
        from team import identity
        asked, real = [], identity.Deadline

        def short(seconds):
            asked.append(seconds)
            return real(0.6)
        start = time.monotonic()
        with patch.object(module, "Deadline", short), self.assertRaises(TimeoutError):
            call()
        self.assertLess(time.monotonic() - start, 3)
        self.assertEqual(asked, [total])

    def test_slow_servers_are_cut_off(self):
        from team import assistant, calsync, directory, fleet, identity, itsm, mailer, vulns, witness
        head = b"HTTP/1.1 200 OK\r\nX-Slow: "
        body = b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 5000\r\n\r\n["
        endless = b"HTTP/1.1 200 OK\r\nContent-Type: application/xml\r\n\r\n<"  # Read until the server closes.
        post = {"Content-Type": "application/json"}
        for name, total, reply, call in [
                ("itsm", 20, head, lambda url: itsm.transport("POST", url, post, b"{}")),
                ("fleet", 10, head, lambda url: fleet.deliver(Request(url, b"{}", post))),
                ("witness", 10, head, lambda url: witness.post(url, b"{}", "")),
                ("calsync", 30, endless, lambda url: calsync.fetch("REPORT", url, {}, b"<x/>")),
                ("vulns", 60, body, lambda url: vulns.download(vulns.Settings({"FLUX_VULNS": "1"}), url, "")),
                ("identity", 10, head, identity.fetch),
                ("directory", 10, endless, directory.well_known),
                ("reports", 10, head, lambda url: reports.deliver(Request(url, b"{}", post))),
                ("assistant", 10, body, lambda url: assistant.post(url, {}, "", 5, True))]:
            with self.subTest(name):
                port = self.serve(reply, b"a")
                self.cut(identity, total, lambda: call(f"http://127.0.0.1:{port}/"))
        with self.subTest("tls"):
            port = self.serve(b"\x16\x03\x03\x40\x00", b"\x00")  # A handshake record that never completes.
            self.cut(identity, 10, lambda: identity.fetch(f"https://127.0.0.1:{port}/"))
        with self.subTest("smtp"):
            port = self.serve(b"220-", b"a", read=False)
            sender = mailer.Mailer(dict(FLUX_SMTP_HOST="smtp.example.org", FLUX_SMTP_FROM="desk@example.org"))
            sender.host, sender.port = "127.0.0.1", port
            self.cut(mailer, 60, lambda: sender.smtp([]))
        with self.subTest("imap"):
            port = self.serve(b"\x16\x03\x03\x40\x00", b"\x00")
            inbox = dict(host="127.0.0.1", port=port, user="desk", password="x", folder="INBOX")
            self.cut(mailer, 120, lambda: mailer.Imap(inbox))

    def test_quick_servers_still_answer(self):
        from team import itsm
        for reply, expected in [(b"HTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\n{}", (201, b"{}")),
                                (b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n", (404, b""))]:
            port = self.serve(reply, b"")
            self.assertEqual(itsm.transport("GET", f"http://127.0.0.1:{port}/", {}, None), expected)

    def test_features_tick_apart(self):
        from team import extensions
        release, ticks = threading.Event(), []
        slow, quick = types.ModuleType("team.slow"), types.ModuleType("team.quick")
        slow.tick = lambda ws: ticks.append("slow") or release.wait(5)
        quick.tick = lambda ws: ticks.append("quick")
        worker = extensions.Background(types.SimpleNamespace(extensions=extensions.Registry([slow, quick], ())), 0.05)
        self.addCleanup(release.set)
        worker.start()
        self.addCleanup(worker.stop)
        end = time.monotonic() + 3
        while ticks.count("quick") < 3 and time.monotonic() < end:
            time.sleep(0.02)
        # A stalled feature leaves the others running, and its next tick waits for the one still running.
        self.assertGreaterEqual(ticks.count("quick"), 3)
        self.assertEqual(ticks.count("slow"), 1)



class SignIns(unittest.TestCase):
    """How long a sign-in lasts, how many there are, and what a restart does to them."""

    def setUp(self):
        self.now = 1_800_000_000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = pathlib.Path(temp.name) / "signins.sqlite"
        self.ws = None
        self.addCleanup(lambda: self.ws.db.close())
        self.open()
        self.key = self.ws.initialize("Studio", "Chris")

    def open(self, **config):
        if self.ws:
            self.ws.db.close()
        self.ws = Workspace(self.path, lambda: self.now, config)

    def login(self, **body):
        return self.ws.call(self.key, "login", body)

    def works(self, session):
        try:
            self.ws.call(session, "directory", {})
            return True
        except Error as error:
            self.assertEqual(error.status, 401)
            return False

    def test_a_restart_keeps_sign_ins(self):
        short, long = self.login(), self.login(remember=True)
        self.assertEqual((short["seconds"], long["seconds"]), (43200, 30 * 86400))
        self.open()
        self.assertTrue(self.works(short["session"]) and self.works(long["session"]))
        self.now += 43201
        self.assertFalse(self.works(short["session"]))
        self.assertTrue(self.works(long["session"]))
        self.now += 30 * 86400
        self.assertFalse(self.works(long["session"]))
        # Only digests are kept, and signing out is for good.
        again = self.login(remember=True)["session"]
        self.assertNotIn(again.encode(), self.path.read_bytes())
        self.ws.call(again, "logout", {})
        self.open()
        self.assertFalse(self.works(again))
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM sign_ins").fetchone()[0], 0)

    def test_how_long_is_a_setting(self):
        self.open(FLUX_SIGNIN_HOURS="0", FLUX_REMEMBER_DAYS="7")
        forever = self.login()
        self.assertEqual(forever["seconds"], 0)
        self.assertEqual(self.ws.call(forever["session"], "logins", {})["logins"][0]["expires"], 0)
        self.now += 5 * 365 * 86400
        self.assertTrue(self.works(forever["session"]))
        self.open(FLUX_SIGNIN_HOURS="1", FLUX_REMEMBER_DAYS="0")
        self.assertEqual((self.login()["seconds"], self.login(remember=True)["seconds"]), (3600, 0))
        # A shorter time counts for those who are signed in already.
        self.open(FLUX_SIGNIN_HOURS="0", FLUX_REMEMBER_DAYS="7")
        old = self.login()["session"]
        self.now += 7200
        self.open(FLUX_SIGNIN_HOURS="3", FLUX_REMEMBER_DAYS="off")
        self.assertTrue(self.works(old))
        self.assertEqual(self.login(remember=True)["seconds"], 10800)
        self.now += 3601
        self.assertFalse(self.works(old))
        for wrong in (dict(FLUX_SIGNIN_HOURS="-1"), dict(FLUX_SIGNIN_HOURS="x"), dict(FLUX_REMEMBER_DAYS="99999"), dict(FLUX_SIGNIN_LIMIT="0")):
            with self.assertRaises(Error):
                Workspace(self.path, lambda: self.now, wrong)
        with self.assertRaises(Error):
            self.login(remember="yes")

    def test_many_devices_of_one_person(self):
        first = [self.login()["session"] for _ in range(32)]
        self.assertTrue(all(map(self.works, first)))
        self.login()
        self.assertFalse(self.works(first[0]))
        self.assertTrue(self.works(first[1]))
        self.open(FLUX_SIGNIN_LIMIT="2")
        self.login()
        self.assertFalse(self.works(first[1]))

    def test_administration_ends_them(self):
        session = self.login(remember=True)["session"]
        self.ws.set_factor("Chris", True)
        self.open()
        self.assertFalse(self.works(session))

    def test_links_to_tailscale(self):
        for good in ("100.101.102.103", "[fd7a:115c:a1e0::5]", "192.168.1.4", "10.1.1.1"):
            self.assertTrue(service.check_invite(f"flux://{good}:43132/" + "x" * 43, True), good)
        for bad in ("100.128.0.1", "8.8.8.8", "[2001:db8::1]", "[fe80::1]", "[::]", "169.254.1.1", "0.0.0.0"):
            with self.assertRaises(Error, msg=bad):
                service.check_invite(f"flux://{bad}:43132/" + "x" * 43, True)

if __name__ == "__main__":
    unittest.main()
