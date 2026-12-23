import base64
import calendar
import hashlib
import hmac
import json
import pathlib
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from unittest.mock import patch
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import identity, itsm

SYS_ID = "0123456789abcdef0123456789abcdef"


class Service:
    """Records requests and answers them from a list of (status, body) or a function."""

    def __init__(self, answers=()):
        self.calls, self.answers = [], list(answers)

    def __call__(self, method, url, headers, body):
        self.calls.append(dict(method=method, url=url, headers=headers, body=json.loads(body) if body else None))
        answer = self.answers.pop(0) if self.answers else (200, {})
        if callable(answer):
            answer = answer(method, url)
        status, content = answer
        return status, json.dumps(content).encode() if content is not None else b""


class Base(unittest.TestCase):
    spec = {}
    secret = "itsm-secret-value"

    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.db = pathlib.Path(temp.name) / "test.sqlite"
        self.ws = self.workspace(self.spec)
        self.master = self.ws.initialize("Studio", "Chris")
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.bob = self.issue("Bob", "member")
        self.service = Service()
        self.ws.itsm.transport = self.service

    def workspace(self, spec, **extra):
        config = dict(FLUX_ITSM=json.dumps(spec), FLUX_ITSM_SECRET=self.secret, **extra)
        ws = Workspace(self.db, lambda: self.now, config)
        self.addCleanup(ws.db.close)
        return ws

    def issue(self, name, role, group="Audio", **extra):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=group, days=1, **extra))
        user["key"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)

    def deliver(self):
        outcomes = itsm.deliver(self.ws)
        return [(item["step"], error) for item, error, _ in outcomes]

    def link(self, ticket):
        row = self.ws.db.execute("SELECT * FROM itsm_links WHERE ticket=?", (ticket,)).fetchone()
        return dict(row) if row else None


class ServiceNow(Base):
    spec = dict(kind="servicenow", url="https://acme.service-now.com", user="flux", secretEnv="FLUX_ITSM_SECRET",
                group="Service Desk")

    def test_lifecycle(self):
        rid = self.call(self.bob, "request", subject="Printer", priority="High")["id"]
        self.call(self.owner, "reply", id=rid, message="Checking the queue")
        self.call(self.owner, "take", id=rid)
        self.call(self.owner, "close", id=rid)
        self.service.answers = [(201, {"result": {"sys_id": SYS_ID, "number": "INC0010001"}})]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None), ("note", None), ("close", None)])
        create, comment, note, close = self.service.calls
        self.assertEqual((create["method"], create["url"]), ("POST", "https://acme.service-now.com/api/now/table/incident"))
        self.assertEqual(create["headers"]["Authorization"], "Basic " + base64.b64encode(b"flux:itsm-secret-value").decode())
        self.assertEqual({k: create["body"][k] for k in ("short_description", "urgency", "impact", "assignment_group")},
                         dict(short_description="Printer", urgency="1", impact="2", assignment_group="Service Desk"))
        self.assertIn("FluxDesk request #1 from Bob", create["body"]["description"])
        self.assertEqual((comment["method"], comment["url"]), ("PATCH", f"https://acme.service-now.com/api/now/table/incident/{SYS_ID}"))
        self.assertEqual(comment["body"], {"work_notes": "Chris: Checking the queue"})
        self.assertEqual(note["body"], {"work_notes": "Assigned to Chris in FluxDesk."})
        self.assertEqual(close["body"]["state"], "6")
        self.assertEqual(self.link(rid)["key"], "INC0010001")
        self.assertEqual(self.link(rid)["closed"], 1)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM itsm_outbox").fetchone()[0], 0)
        status = self.call(self.owner, "itsm-status")
        self.assertEqual((status["kind"], status["queue"], status["links"][0]["url"]),
                         ("servicenow", 0, f"https://acme.service-now.com/incident.do?sys_id={SYS_ID}"))
        self.assertRaises(Error, self.call, self.bob, "itsm-status")
        self.assertNotIn(self.secret, str(self.call(self.owner, "audit")))

    def test_order_and_retry(self):
        rid = self.call(self.bob, "request", subject="VPN")["id"]
        self.call(self.bob, "reply", id=rid, message="Cannot connect")
        self.service.answers = [(503, None)]
        self.assertEqual(self.deliver(), [("create", "HTTP 503")])
        self.assertEqual(len(self.service.calls), 1)
        self.assertEqual(self.deliver(), [])  # Backing off.
        self.assertEqual(self.call(self.owner, "itsm-status")["failing"], 1)
        self.now += 30
        self.service.answers = [(201, {"result": {"sys_id": SYS_ID, "number": "INC2"}}), (500, None)]
        self.assertEqual(self.deliver(), [("create", None), ("comment", "HTTP 500")])
        self.now += 30
        self.assertEqual(self.deliver(), [("comment", None)])
        self.assertEqual(self.service.calls[-1]["body"], {"work_notes": "Bob: Cannot connect"})
        self.call(self.bob, "reply", id=rid, message="Works")
        self.service.answers = [(500, None)]
        self.deliver()
        self.assertEqual(self.call(self.owner, "itsm-retry", ticket=rid), {"queued": 1})
        self.assertEqual(self.deliver(), [("comment", None)])

    def test_manual_link_and_existing_tickets(self):
        self.call(self.bob, "request", subject="Printer")
        self.service.answers = [(201, {"result": {"sys_id": SYS_ID, "number": "INC1"}})]
        self.assertEqual(self.deliver(), [("create", None)])
        old = self.call(self.bob, "request", subject="Before")["id"]
        self.ws.db.execute("DELETE FROM itsm_outbox")
        self.ws.db.commit()
        self.call(self.owner, "reply", id=old, message="Later reply")
        self.assertEqual([r[0] for r in self.ws.db.execute("SELECT step FROM itsm_outbox ORDER BY id")],
                         ["create", "comment"])
        for bad in ("../x", "INC123", "A" * 32):
            self.assertRaises(Error, self.call, self.owner, "itsm-link", ticket=old, external=bad)
        self.assertRaises(Error, self.call, self.bob, "itsm-link", ticket=old, external=SYS_ID)
        linked = self.call(self.owner, "itsm-link", ticket=old, external=SYS_ID)
        self.assertEqual(linked["url"], f"https://acme.service-now.com/incident.do?sys_id={SYS_ID}")
        self.assertEqual(self.deliver(), [("comment", None)])
        self.assertEqual(self.service.calls[-1]["url"], f"https://acme.service-now.com/api/now/table/incident/{SYS_ID}")
        self.assertIn("ITSM linked", [e["action"] for e in self.call(self.owner, "audit")["events"]])

    def test_link_only_records_created_for_the_workspace(self):
        # Linked records receive comments and closure with the integration's credential.
        first = self.call(self.bob, "request", subject="Printer")["id"]
        self.service.answers = [(201, {"result": {"sys_id": SYS_ID, "number": "INC1"}})]
        self.deliver()
        second = self.call(self.bob, "request", subject="Printer again")["id"]
        lead = self.issue("Lead", "admin", scope="Audio")
        for user, external in ((lead, SYS_ID), (self.owner, "f" * 32)):
            with self.assertRaises(Error) as refused:
                self.call(user, "itsm-link", ticket=second, external=external)
            self.assertEqual(refused.exception.status, 403)
        self.assertIsNone(self.link(second))
        self.assertEqual(self.call(self.owner, "itsm-link", ticket=second, external=SYS_ID)["key"], SYS_ID)
        self.assertEqual((self.link(first)["external"], self.link(second)["external"]), (SYS_ID, SYS_ID))
        # The same identifier names another record once the service moves.
        moved = self.workspace(dict(self.spec, url="https://other.service-now.com"))
        owner = moved.call(self.master, "login", {})["session"]
        self.assertRaises(Error, moved.call, owner, "itsm-link", dict(ticket=first, external=SYS_ID))

    def test_link_made_during_delivery_is_kept(self):
        self.call(self.bob, "request", subject="Printer")
        self.service.answers = [(201, {"result": {"sys_id": SYS_ID, "number": "INC1"}})]
        self.deliver()
        rid = self.call(self.bob, "request", subject="Printer again")["id"]
        self.call(self.bob, "reply", id=rid, message="Still broken")
        other = "f" * 32

        def meanwhile(method, url):
            self.assertFalse(self.ws.lock.locked())
            self.call(self.owner, "itsm-link", ticket=rid, external=SYS_ID)
            return 201, {"result": {"sys_id": other, "number": "INC2"}}
        self.service.answers = [meanwhile]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None)])
        self.assertEqual({k: self.link(rid)[k] for k in ("external", "key", "url", "closed")},
                         dict(external=SYS_ID, key=SYS_ID, closed=0,
                              url=f"https://acme.service-now.com/incident.do?sys_id={SYS_ID}"))
        self.call(self.owner, "reply", id=rid, message="Merged with the first request")
        self.assertEqual(self.deliver(), [("comment", None)])
        self.assertTrue(self.service.calls[-1]["url"].endswith("/incident/" + SYS_ID))
        # The record created meanwhile still belongs to the workspace.
        self.assertEqual(self.call(self.owner, "itsm-link", ticket=rid, external=other)["key"], other)

    def test_configuration(self):
        for spec, env in ((dict(self.spec, kind="otrs"), {}), (dict(self.spec, url="http://acme.example"), {}),
                          (dict(self.spec, url="https://acme.example/path"), {}),
                          (dict(self.spec, secretEnv="MISSING_SECRET"), {}),
                          (dict(kind="jira", url="https://acme.atlassian.net", secretEnv="FLUX_ITSM_SECRET"), {}),
                          (dict(kind="freshservice", url="https://acme.freshservice.com", secretEnv="FLUX_ITSM_SECRET"), {}),
                          (dict(kind="webhook", url="https://hooks.example/x", secretEnv="FLUX_ITSM_SECRET"), {}),
                          (dict(self.spec, priorities={"Critical": "1/1"}), {})):
            self.assertRaises((Error, ValueError), Workspace, ":memory:",
                              config=dict(FLUX_ITSM=json.dumps(spec), FLUX_ITSM_SECRET=self.secret, **env))


class Jira(Base):
    spec = dict(kind="jira", url="https://acme.atlassian.net", user="bot@acme.example", secretEnv="FLUX_ITSM_SECRET",
                project="HELP", issueType="Task", transition="31", poll=True, priorities={"Urgent": "Highest"})

    def test_create_comment_and_inbound_close(self):
        rid = self.call(self.bob, "request", subject="Display", priority="Urgent")["id"]
        self.call(self.owner, "reply", id=rid, message="Checking the cable")
        self.service.answers = [(201, {"id": "10001", "key": "HELP-7"})]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None)])
        create, comment = self.service.calls
        fields = create["body"]["fields"]
        self.assertEqual((fields["project"], fields["issuetype"], fields["summary"], fields["priority"]),
                         ({"key": "HELP"}, {"name": "Task"}, "Display", {"name": "Highest"}))
        self.assertEqual(fields["description"]["type"], "doc")
        self.assertEqual(len(fields["description"]["content"]), 1)
        self.assertEqual(comment["url"], "https://acme.atlassian.net/rest/api/3/issue/HELP-7/comment")
        self.assertEqual(comment["body"]["properties"], [{"key": "sd.public.comment", "value": {"internal": True}}])
        self.assertEqual(self.link(rid)["url"], "https://acme.atlassian.net/browse/HELP-7")
        self.assertEqual(itsm.poll(self.ws), [])  # Checked at most every five minutes.
        self.now += 301
        self.service.answers = [(200, {"fields": {"status": {"statusCategory": {"key": "indeterminate"}}}})]
        self.assertEqual(itsm.poll(self.ws), [])
        self.now += 301
        self.service.answers = [(200, {"fields": {"status": {"statusCategory": {"key": "done"}}}})]
        self.assertEqual(itsm.poll(self.ws), [rid])
        self.assertEqual(self.call(self.owner, "directory")["closed"][0]["id"], rid)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM itsm_outbox").fetchone()[0], 0)
        self.assertIn("closed in ITSM", [r[0] for r in self.ws.db.execute("SELECT action FROM events")])
        self.now += 301
        calls = len(self.service.calls)
        itsm.poll(self.ws)
        self.assertEqual(len(self.service.calls), calls)

    def test_close_transition(self):
        rid = self.call(self.bob, "request", subject="Keyboard")["id"]
        self.call(self.owner, "close", id=rid)
        self.service.answers = [(201, {"id": "10002", "key": "HELP-8"}), (204, None)]
        self.assertEqual(self.deliver(), [("create", None), ("close", None)])
        self.assertEqual(self.service.calls[-1]["body"], {"transition": {"id": "31"}})
        self.assertEqual(self.link(rid)["closed"], 1)


class Zendesk(Base):
    spec = dict(kind="zendesk", url="https://acme.zendesk.com", user="agent@acme.example", secretEnv="FLUX_ITSM_SECRET",
                group="360001", public=True)

    def test_payloads(self):
        rid = self.call(self.bob, "request", subject="Mail", priority="Low")["id"]
        self.call(self.owner, "schedule", id=rid, when=0)
        self.call(self.owner, "close", id=rid)
        self.service.answers = [(201, {"ticket": {"id": 35436}})]
        self.assertEqual(self.deliver(), [("create", None), ("note", None), ("close", None)])
        create, note, close = self.service.calls
        self.assertEqual(create["headers"]["Authorization"],
                         "Basic " + base64.b64encode(b"agent@acme.example/token:itsm-secret-value").decode())
        ticket = create["body"]["ticket"]
        self.assertEqual((ticket["priority"], ticket["group_id"], ticket["external_id"], ticket["comment"]["public"]),
                         ("low", 360001, f"fluxdesk-{rid}", True))
        self.assertEqual(note["url"], "https://acme.zendesk.com/api/v2/tickets/35436.json")
        self.assertEqual(note["body"]["ticket"]["comment"]["body"], "FluxDesk appointments cleared.")
        self.assertEqual(close["body"]["ticket"]["status"], "solved")


class Freshservice(Base):
    spec = dict(kind="freshservice", url="https://acme.freshservice.com", secretEnv="FLUX_ITSM_SECRET",
                requester="helpdesk@acme.example")

    def test_payloads(self):
        rid = self.call(self.bob, "request", subject="Badge <reader>", priority="Urgent")["id"]
        self.call(self.bob, "reply", id=rid, message="Door & lock")
        self.call(self.owner, "close", id=rid)
        self.service.answers = [(201, {"ticket": {"id": 77}})]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None), ("close", None)])
        create, note, close = self.service.calls
        self.assertEqual(create["headers"]["Authorization"], "Basic " + base64.b64encode(b"itsm-secret-value:X").decode())
        self.assertEqual((create["body"]["priority"], create["body"]["email"], create["body"]["status"]),
                         (4, "helpdesk@acme.example", 2))
        self.assertEqual(note["url"], "https://acme.freshservice.com/api/v2/tickets/77/notes")
        self.assertEqual(note["body"], {"body": "Bob: Door &amp; lock", "private": True})
        self.assertEqual((close["method"], close["body"]), ("PUT", {"status": 4}))


class Webhook(Base):
    spec = dict(kind="webhook", url="https://hooks.example.org/fluxdesk", secretEnv="FLUX_ITSM_SECRET")
    secret = "w" * 40

    def test_signed_events(self):
        rid = self.call(self.bob, "request", subject="Chair")["id"]
        self.call(self.bob, "reply", id=rid, message="Broken wheel")
        self.assertEqual(self.deliver(), [("create", None), ("comment", None)])
        first = self.service.calls[0]
        body = json.dumps(first["body"]).encode()
        expected = hmac.new(self.secret.encode(), first["headers"]["X-Flux-Time"].encode() + b"." + body,
                            hashlib.sha256).hexdigest()
        self.assertEqual(first["headers"]["X-Flux-Signature"], "sha256=" + expected)
        self.assertEqual((first["body"]["event"], first["body"]["ticket"], first["body"]["workspace"]),
                         ("create", rid, "Studio"))
        self.assertEqual(self.service.calls[1]["body"]["data"]["text"], "Broken wheel")
        self.assertRaises(Error, self.call, self.owner, "itsm-link", ticket=rid, external="12")
        self.assertNotIn("Authorization", first["headers"])


# Answers shaped like the vendors' published schemas: the ConnectWise PSA 2026.11 OpenAPI document, the Autotask
# REST Swagger document and the Halo API OpenAPI document. None was recorded from a live account.
CW_TICKET = {"id": 4711, "summary": "Printer", "recordType": "ServiceTicket", "closedFlag": False,
             "board": {"id": 1, "name": "Help Desk"}, "status": {"id": 16, "name": "New"},
             "company": {"id": 250, "identifier": "Acme", "name": "Acme Inc."},
             "priority": {"id": 8, "name": "Priority 2 - High"}, "_info": {"lastUpdated": "2026-12-21T09:00:00Z"}}
CW_NOTE = {"id": 301, "ticketId": 4711, "text": "Note", "detailDescriptionFlag": False, "internalAnalysisFlag": True}
AT_TICKET = {"id": 9021, "ticketNumber": "T20261221.0001", "companyID": 174, "status": 8, "priority": 2, "title": "Display"}
HALO_TOKEN = {"access_token": "halo-access-token-1", "token_type": "Bearer", "expires_in": 3600, "scope": "all"}
HALO_TICKET = {"id": 1234, "summary": "Printer", "status_id": 1, "client_id": 12, "tickettype_id": 3, "priority_id": 2}
HALO_ACTION = {"id": 51, "ticket_id": 1234, "outcome": "Private Note", "hiddenfromuser": True}


class Stub(ThreadingHTTPServer):
    """A local HTTP server that records each request and answers with the next fixture: (status, JSON value or
    bytes), raw bytes sent instead of a reply, or a function that writes to the handler."""
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Answer)
        self.calls, self.answers, self.hosts = [], [], []
        threading.Thread(target=self.serve_forever, args=(0.05,), daemon=True).start()

    def transport(self, method, url, headers, body):
        """The adapter's own transport, sent here instead of to the service's HTTPS address."""
        parts = urlsplit(url)
        assert parts.scheme == "https", url
        self.hosts.append(parts.netloc)
        local = f"http://127.0.0.1:{self.server_port}{parts.path}" + ("?" + parts.query if parts.query else "")
        return itsm.transport(method, local, headers, body)

    def handle_error(self, request, address):
        pass  # The client hung up on purpose.


class Answer(BaseHTTPRequestHandler):
    def reply(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        self.server.calls.append(dict(method=self.command, path=self.path, headers=self.headers, body=body))
        answer = self.server.answers.pop(0) if self.server.answers else (500, b"")
        self.close_connection = True
        if callable(answer):
            return answer(self)
        if isinstance(answer, bytes):
            return self.wfile.write(answer)
        status, content = answer
        data = content if isinstance(content, bytes) else json.dumps(content).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = do_PUT = do_PATCH = reply

    def log_message(self, *args):
        pass


class Psa(Base):
    def setUp(self):
        super().setUp()
        self.stub = Stub()
        self.addCleanup(self.stub.server_close)
        self.addCleanup(self.stub.shutdown)
        self.ws.itsm.transport = self.unlocked

    def unlocked(self, *request):
        self.assertFalse(self.ws.lock.locked())  # Tokens, deliveries and polls go out without the workspace lock.
        return self.stub.transport(*request)

    def sent(self, index):
        call = self.stub.calls[index]
        return call["method"], call["path"], json.loads(call["body"]) if call["body"] else None

    def other(self, **changes):
        """Another adapter on the same database and stub, for one direct delivery."""
        adapter = self.workspace(dict(self.spec, **changes)).itsm
        adapter.transport = self.stub.transport
        return adapter


class ConnectWise(Psa):
    spec = dict(kind="connectwise", url="https://api-na.myconnectwise.net", user="acme+Pk1Abc2Def3Ghi4J",
                secretEnv="FLUX_ITSM_SECRET", clientId="0d5a1c2e-7b3f-4e8a-9c6d-1f2e3d4c5b6a", company="Acme",
                group="Help Desk", closeStatus=42, priorities={"High": 8}, poll=True)
    api = "/v4_6_release/apis/3.0/service/tickets"

    def test_lifecycle(self):
        rid = self.call(self.bob, "request", subject="Printer", priority="High")["id"]
        self.call(self.owner, "reply", id=rid, message="Checking the queue")
        self.call(self.owner, "take", id=rid)
        self.call(self.owner, "close", id=rid)
        self.stub.answers = [(201, CW_TICKET), (201, CW_NOTE), (201, CW_NOTE), (200, dict(CW_TICKET, closedFlag=True))]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None), ("note", None), ("close", None)])
        headers = self.stub.calls[0]["headers"]
        self.assertEqual(headers["Authorization"],
                         "Basic " + base64.b64encode(b"acme+Pk1Abc2Def3Ghi4J:itsm-secret-value").decode())
        self.assertEqual((headers["clientId"], headers["Content-Type"]), (self.spec["clientId"], "application/json"))
        self.assertEqual(self.sent(0), ("POST", self.api, {
            "summary": "Printer", "initialDescription": f"FluxDesk request #{rid} from Bob. Priority: High.",
            "company": {"identifier": "Acme"}, "board": {"name": "Help Desk"}, "priority": {"id": 8}}))
        self.assertEqual(self.sent(1), ("POST", self.api + "/4711/notes", {
            "text": "Chris: Checking the queue", "detailDescriptionFlag": False, "internalAnalysisFlag": True}))
        self.assertEqual(self.sent(2)[2]["text"], "Assigned to Chris in FluxDesk.")
        self.assertEqual(self.sent(3), ("PATCH", self.api + "/4711",
                                        [{"op": "replace", "path": "status", "value": {"id": 42}}]))
        self.assertEqual({k: self.link(rid)[k] for k in ("kind", "external", "key", "url", "closed")},
                         dict(kind="connectwise", external="4711", key="4711", url="", closed=1))
        self.assertEqual(set(self.stub.hosts), {"api-na.myconnectwise.net"})
        status = self.call(self.owner, "itsm-status")
        self.assertEqual((status["kind"], status["queue"], status["links"][0]["key"]), ("connectwise", 0, "4711"))
        self.assertNotIn(self.secret, json.dumps([status, self.call(self.owner, "audit")]))

    def test_ids_public_notes_and_closing_without_a_status(self):
        adapter = self.other(company="250", group="1", public=True, closeStatus=None, priorities={})
        self.stub.answers = [(201, CW_TICKET), (201, CW_NOTE)]
        link = adapter.perform("create", dict(ticket=1, subject="Mail", priority="Low", author="Bob"), None)
        adapter.perform("close", dict(ticket=1), link)
        self.assertEqual(self.sent(0)[2], {"summary": "Mail", "initialDescription": "FluxDesk request #1 from Bob. "
                                           "Priority: Low.", "company": {"id": 250}, "board": {"id": 1}})
        self.assertEqual(self.sent(1), ("POST", self.api + "/4711/notes", {
            "text": "Closed in FluxDesk.", "detailDescriptionFlag": True, "internalAnalysisFlag": False}))

    def test_resolved_there(self):
        rid = self.call(self.bob, "request", subject="Display")["id"]
        self.stub.answers = [(201, CW_TICKET)]
        self.deliver()
        for answer in ({"id": 4711, "closedFlag": False}, {"id": 4711, "closedFlag": "true"}, {"id": 4711},
                       {"id": "4711", "closedFlag": True}, [{"id": 4711, "closedFlag": True}],
                       {"id": 4712, "closedFlag": True}):
            self.now += 301
            self.stub.answers = [(200, answer)]
            self.assertEqual(itsm.poll(self.ws), [], answer)
        self.assertEqual((self.ws.itsm.error, self.sent(-1)[:2]),
                         ("Unexpected ticket", ("GET", self.api + "/4711?fields=id,closedFlag")))
        self.now += 301
        self.stub.answers = [(200, {"id": 4711, "closedFlag": True})]
        self.assertEqual(itsm.poll(self.ws), [rid])
        self.assertEqual(self.call(self.owner, "directory")["closed"][0]["id"], rid)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM itsm_outbox").fetchone()[0], 0)

    def test_link_needs_the_same_account(self):
        self.call(self.bob, "request", subject="Printer")
        self.stub.answers = [(201, CW_TICKET)]
        self.deliver()
        second = self.call(self.bob, "request", subject="Printer again")["id"]
        # Every ConnectWise cloud account shares the API host, and 4711 names another company's ticket there.
        other = self.workspace(dict(self.spec, user="globex+Pk1Abc2Def3Ghi4J"))
        with self.assertRaises(Error) as refused:
            other.call(other.call(self.master, "login", {})["session"], "itsm-link", dict(ticket=second, external="4711"))
        self.assertEqual(refused.exception.status, 403)
        self.assertEqual(self.call(self.owner, "itsm-link", ticket=second, external="4711"),
                         {"ticket": second, "key": "4711", "url": ""})
        self.call(self.owner, "reply", id=second, message="Same printer")
        self.stub.answers = [(201, CW_NOTE)]
        self.assertEqual(self.deliver(), [("comment", None)])
        self.assertEqual(self.sent(-1)[1], self.api + "/4711/notes")

    def test_hostile_answers(self):
        first = self.call(self.bob, "request", subject="Printer")["id"]
        second = self.call(self.bob, "request", subject="Scanner")["id"]
        # A garbled reply fails its own step. The ticket created before it in the same run stays linked.
        self.stub.answers = [(201, CW_TICKET), b"garbage\r\n\r\n"]
        self.assertEqual(self.deliver(), [("create", None), ("create", "Invalid response")])
        self.assertEqual((self.link(first)["external"], self.link(second)), ("4711", None))
        redirect = b"HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:9/service/tickets\r\nContent-Length: 0\r\n\r\n"
        cut = b'HTTP/1.1 201 Created\r\nTransfer-Encoding: chunked\r\n\r\n40\r\n{"id": 4712'
        for answer, error in [((201, {"id": "4712"}), "Missing ticket"), ((201, {"id": True}), "Missing ticket"),
                              ((201, {"id": 0}), "Missing ticket"), ((201, [CW_TICKET]), "Missing ticket"),
                              ((201, b""), "Missing ticket"), ((201, b'{"id": 4712'), "Invalid response"),
                              ((201, b"[" * 100000 + b"]" * 100000), "Invalid response"),
                              ((201, b'{"id": 4712}' + b" " * 1048576), "Response too large"),
                              (redirect, "HTTP 302"), (cut, "Invalid response"), ((400, {"errors": []}), "HTTP 400")]:
            self.now += 3600
            self.stub.answers = [answer]
            self.assertEqual(self.deliver(), [("create", error)], error)
        self.assertIsNone(self.link(second))
        self.owner = self.ws.call(self.master, "login", {})["session"]  # Hours of backoff ended the session.
        self.assertEqual(self.call(self.owner, "itsm-status")["lastError"], "HTTP 400")


class Autotask(Psa):
    spec = dict(kind="autotask", url="https://webservices2.autotask.net", user="fluxapi@acme.example",
                secretEnv="FLUX_ITSM_SECRET", integrationCode="FLUXDESKTRACKINGID", company="174", group="29683",
                status=1, closeStatus=5, noteType=1, publish=2, poll=True,
                priorities={"Urgent": 4, "High": 1, "Normal": 2, "Low": 3})
    api = "/ATServicesRest/V1.0/Tickets"

    def test_lifecycle(self):
        rid = self.call(self.bob, "request", subject="Printer", priority="High")["id"]
        self.call(self.owner, "reply", id=rid, message="Checking the queue")
        self.call(self.owner, "close", id=rid)
        self.stub.answers = [(200, {"itemId": 9021}), (200, {"itemId": 77}), (200, {"itemId": 9021})]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None), ("close", None)])
        headers = self.stub.calls[0]["headers"]
        self.assertEqual((headers["ApiIntegrationCode"], headers["UserName"], headers["Secret"], headers["Authorization"]),
                         ("FLUXDESKTRACKINGID", "fluxapi@acme.example", self.secret, None))
        method, path, body = self.sent(0)
        due = calendar.timegm(time.strptime(body.pop("dueDateTime"), "%Y-%m-%dT%H:%M:%SZ"))
        self.assertLess(abs(due - time.time() - 86400), 120)
        self.assertEqual((method, path, body), ("POST", self.api, {
            "companyID": 174, "title": "Printer", "description": f"FluxDesk request #{rid} from Bob. Priority: High.",
            "status": 1, "priority": 1, "queueID": 29683}))
        self.assertEqual(self.sent(1), ("POST", self.api + "/9021/Notes", {
            "ticketID": 9021, "title": "FluxDesk", "description": "Chris: Checking the queue", "noteType": 1, "publish": 2}))
        self.assertEqual(self.sent(2), ("PATCH", self.api, {"id": 9021, "status": 5}))
        self.assertEqual((self.link(rid)["key"], self.link(rid)["url"], self.link(rid)["closed"]), ("9021", "", 1))
        self.assertNotIn(self.secret, json.dumps([self.call(self.owner, "itsm-status"), self.call(self.owner, "audit")]))

    def test_long_descriptions_and_category_due_dates(self):
        adapter = self.other(dueHours=0)
        self.stub.answers = [(200, {"itemId": 9022})]
        data = dict(ticket=5, subject="Mail", priority="Urgent", author="Dana", message="x" * 9000)
        self.assertEqual(adapter.perform("create", data, None), dict(external="9022", key="9022", url=""))
        body = self.sent(0)[2]
        self.assertEqual((len(body["description"]), body["priority"], "dueDateTime" in body), (8000, 4, False))

    def test_resolved_there(self):
        rid = self.call(self.bob, "request", subject="Display")["id"]
        self.stub.answers = [(200, {"itemId": 9021})]
        self.deliver()
        for answer in ({"item": AT_TICKET}, {"item": dict(AT_TICKET, status="5")}, {"item": dict(AT_TICKET, status=True)},
                       {"item": None}, {"item": dict(AT_TICKET, id=9022, status=5)}):
            self.now += 301
            self.stub.answers = [(200, answer)]
            self.assertEqual(itsm.poll(self.ws), [], answer)
        self.assertEqual((self.ws.itsm.error, self.sent(-1)[:2]), ("Unexpected ticket", ("GET", self.api + "/9021")))
        self.now += 301
        self.stub.answers = [(200, {"item": dict(AT_TICKET, status=5)})]
        self.assertEqual(itsm.poll(self.ws), [rid])


class HaloPSA(Psa):
    spec = dict(kind="halopsa", url="https://acme.halopsa.com", user="6f1d2c3b-4a5e-4f60-8172-93a4b5c6d7e8",
                secretEnv="FLUX_ITSM_SECRET", tenant="acme", company="12", group="Service Desk", ticketType=3,
                closeStatus=9, outcome="Private Note", poll=True, priorities={"Urgent": 1, "High": 2, "Normal": 3, "Low": 4})
    token = "/auth/token?tenant=acme"

    def test_token_and_lifecycle(self):
        rid = self.call(self.bob, "request", subject="Printer", priority="High")["id"]
        self.call(self.owner, "reply", id=rid, message="Checking the queue")
        self.call(self.owner, "close", id=rid)
        self.stub.answers = [(200, HALO_TOKEN), (201, HALO_TICKET), (201, HALO_ACTION), (201, dict(HALO_TICKET, status_id=9))]
        self.assertEqual(self.deliver(), [("create", None), ("comment", None), ("close", None)])
        grant = self.stub.calls[0]
        self.assertEqual((grant["method"], grant["path"], grant["headers"]["Content-Type"], grant["headers"]["Authorization"]),
                         ("POST", self.token, "application/x-www-form-urlencoded", None))
        self.assertEqual(parse_qs(grant["body"].decode()), {"grant_type": ["client_credentials"], "scope": ["all"],
                                                            "client_id": [self.spec["user"]], "client_secret": [self.secret]})
        self.assertEqual({c["headers"]["Authorization"] for c in self.stub.calls[1:]}, {"Bearer halo-access-token-1"})
        self.assertEqual(self.sent(1), ("POST", "/api/Tickets", [{
            "summary": "Printer", "details": f"FluxDesk request #{rid} from Bob. Priority: High.", "client_id": 12,
            "team": "Service Desk", "tickettype_id": 3, "priority_id": 2}]))
        self.assertEqual(self.sent(2), ("POST", "/api/Actions", [{
            "ticket_id": 1234, "note": "Chris: Checking the queue", "hiddenfromuser": True, "outcome": "Private Note"}]))
        self.assertEqual(self.sent(3), ("POST", "/api/Tickets", [{"id": 1234, "status_id": 9}]))
        self.assertEqual((self.link(rid)["key"], self.link(rid)["closed"], set(self.stub.hosts)),
                         ("1234", 1, {"acme.halopsa.com"}))
        report = json.dumps([self.call(self.owner, "itsm-status"), self.call(self.owner, "audit")])
        self.assertNotIn(self.secret, report)
        self.assertNotIn("halo-access-token-1", report)

    def test_team_ids_and_public_notes(self):
        adapter = self.other(tenant="", auth="https://auth.example.net/auth/", group="7", public=True, outcome="",
                             company="", ticketType=None, priorities={})
        self.stub.answers = [(200, HALO_TOKEN), (201, HALO_TICKET), (201, HALO_ACTION)]
        link = adapter.perform("create", dict(ticket=1, subject="Mail", priority="Low", author="Bob"), None)
        adapter.perform("comment", dict(ticket=1, author="Bob", text="Thanks"), link)
        self.assertEqual((self.stub.calls[0]["path"], self.stub.hosts[0]), ("/auth/token", "auth.example.net"))
        self.assertEqual(self.sent(1)[2], [{"summary": "Mail", "details": "FluxDesk request #1 from Bob. Priority: Low.",
                                            "team_id": 7}])
        self.assertEqual(self.sent(2)[2], [{"ticket_id": 1234, "note": "Bob: Thanks", "hiddenfromuser": False}])

    def test_token_renewal(self):
        rid = self.call(self.bob, "request", subject="Printer")["id"]
        # A token revoked before its time is replaced once, and the step goes out with the new one.
        self.ws.itsm.token = ("revoked-token", time.monotonic() + 600)
        self.stub.answers = [(401, b""), (200, dict(HALO_TOKEN, access_token="halo-access-token-2")), (201, HALO_TICKET)]
        self.assertEqual(self.deliver(), [("create", None)])
        self.assertEqual([c["path"] for c in self.stub.calls], ["/api/Tickets", self.token, "/api/Tickets"])
        self.assertEqual(self.stub.calls[2]["headers"]["Authorization"], "Bearer halo-access-token-2")
        # A token at the end of its time is renewed before use.
        self.ws.itsm.token = (self.ws.itsm.token[0], time.monotonic() - 1)
        self.call(self.owner, "reply", id=rid, message="Checking")
        self.stub.answers = [(200, HALO_TOKEN), (201, HALO_ACTION)]
        self.assertEqual(self.deliver(), [("comment", None)])
        self.assertEqual(self.stub.calls[-1]["headers"]["Authorization"], "Bearer halo-access-token-1")
        # A second refusal fails the step.
        self.call(self.owner, "reply", id=rid, message="Again")
        self.stub.answers = [(401, b""), (200, HALO_TOKEN), (401, b"")]
        self.assertEqual(self.deliver(), [("comment", "HTTP 401")])

    def test_refused_and_malformed_tokens(self):
        rid = self.call(self.bob, "request", subject="Printer")["id"]
        for answer, error in [((400, {"error": "invalid_client"}), "Token HTTP 400"), ((201, HALO_TOKEN), "Token HTTP 201"),
                              ((200, {"token_type": "Bearer", "expires_in": 3600}), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, access_token="two words")), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, access_token="x\r\nX-Injected: 1")), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, access_token=7)), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, token_type="mac")), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, expires_in="3600")), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, expires_in=True)), "Invalid token response"),
                              ((200, dict(HALO_TOKEN, expires_in=0)), "Invalid token response"),
                              ((200, [HALO_TOKEN]), "Invalid token response"), ((200, b"<html>"), "Invalid token response"),
                              ((200, b"[" * 100000), "Invalid token response")]:
            self.now += 3600
            self.stub.answers = [answer]
            calls = len(self.stub.calls)
            self.assertEqual(self.deliver(), [("create", error)], answer)
            self.assertEqual([c["path"] for c in self.stub.calls[calls:]], [self.token])  # Nothing else went out.
        self.assertEqual((self.ws.itsm.token, self.link(rid)), (None, None))
        self.owner = self.ws.call(self.master, "login", {})["session"]  # Hours of backoff ended the session.
        self.assertNotIn(self.secret, json.dumps(self.call(self.owner, "itsm-status")))

    def test_token_request_has_a_total_time_limit(self):
        self.call(self.bob, "request", subject="Printer")

        def slow(handler):  # A status line, then one byte every 0.1 seconds.
            try:
                handler.wfile.write(b"HTTP/1.1 200 OK\r\nX-Slow: ")
                for _ in range(50):
                    time.sleep(0.1)
                    handler.wfile.write(b"a")
            except OSError:
                pass
        asked, real = [], identity.Deadline

        def short(seconds):
            asked.append(seconds)
            return real(0.5)
        self.stub.answers = [slow]
        start = time.monotonic()
        with patch.object(identity, "Deadline", short):
            self.assertEqual(self.deliver(), [("create", "TimeoutError")])
        self.assertLess(time.monotonic() - start, 3)
        self.assertEqual((asked, self.stub.calls[0]["path"]), ([20], self.token))

    def test_resolved_there(self):
        rid = self.call(self.bob, "request", subject="Display")["id"]
        self.stub.answers = [(200, HALO_TOKEN), (201, HALO_TICKET)]
        self.deliver()
        for answer in (dict(HALO_TICKET, status_id=2), dict(HALO_TICKET, status_id="9"),
                       dict(HALO_TICKET, id=1235, status_id=9)):
            self.now += 301
            self.stub.answers = [(200, answer)]
            self.assertEqual(itsm.poll(self.ws), [], answer)
        self.assertEqual((self.ws.itsm.error, self.sent(-1)[:2]), ("Unexpected ticket", ("GET", "/api/Tickets/1234")))
        self.now += 301
        self.stub.answers = [(200, dict(HALO_TICKET, status_id=9))]
        self.assertEqual(itsm.poll(self.ws), [rid])


class PsaSettings(unittest.TestCase):
    def build(self, spec, secret="itsm-secret-value"):
        ws = Workspace(":memory:", config=dict(FLUX_ITSM=json.dumps(spec), FLUX_ITSM_SECRET=secret))
        ws.db.close()
        return ws.itsm

    def test_configuration(self):
        cw, at, halo = ConnectWise.spec, Autotask.spec, HaloPSA.spec
        self.assertEqual([self.build(spec).origin for spec in (cw, at, halo, dict(halo, tenant=""))],
                         ["https://api-na.myconnectwise.net#acme", "https://webservices2.autotask.net#fluxapi@acme.example",
                          "https://acme.halopsa.com#acme", "https://acme.halopsa.com"])

        def without(spec, key):
            return {k: v for k, v in spec.items() if k != key}
        for spec in (dict(cw, user="acme"), dict(cw, user="acme+key:extra"), without(cw, "clientId"),
                     dict(cw, clientId="a b"), without(cw, "company"), dict(cw, priorities={"High": "8"}),
                     dict(cw, closeStatus="42"), dict(cw, closeStatus=0), dict(cw, closeStatus=True),
                     without(at, "integrationCode"), dict(at, company="Acme"), dict(at, company="²"), dict(at, group="Tier 1"),
                     without(at, "status"), without(at, "noteType"), without(at, "publish"), dict(at, priorities={"High": 1}),
                     without(at, "closeStatus"), dict(at, dueHours=-1), dict(at, dueHours=24.5),
                     dict(halo, auth="http://acme.halopsa.com/auth"), dict(halo, tenant="acme/x"), dict(halo, scope="all\nedit"),
                     dict(halo, scope=""), dict(halo, company="Acme"), without(halo, "closeStatus"), without(halo, "user"),
                     dict(halo, ticketType="3"), dict(halo, outcome=["Note"])):
            with self.subTest(spec=spec):
                self.assertRaises(Error, self.build, spec)
        self.assertRaises(Error, self.build, at, "a secret with spaces")  # Autotask sends it as a header.


if __name__ == "__main__":
    unittest.main()
