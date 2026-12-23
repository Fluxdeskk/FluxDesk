import email
import email.policy
import hashlib
import io
import json
import pathlib
import re
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import intake, mailer

MAIL = dict(FLUX_SMTP_HOST="smtp.example.org", FLUX_SMTP_FROM="desk@example.org", FLUX_SMTP_SECURITY="tls",
            FLUX_MAIL_SECRET="m" * 40, FLUX_PUBLIC_ORIGIN="https://team.example.org")
PUBLIC = dict(FLUX_PUBLIC_SUPPORT="1", FLUX_PUBLIC_WORK="12", FLUX_WIDGET_ORIGINS="https://www.example.com")
IMAP = dict(FLUX_IMAP_HOST="imap.example.org", FLUX_IMAP_USER="desk", FLUX_IMAP_PASSWORD="imap-secret")


class Inbox:
    """Stands in for an IMAPS session."""

    def __init__(self, messages):
        self.messages, self.marked, self.closed = messages, [], False

    def fetch(self, limit):
        return self.messages[:limit]

    def seen(self, uids):
        self.marked.extend(uids)

    def close(self):
        self.closed = True


def letter(sender, subject, body, **headers):
    message = email.message.EmailMessage()
    message["From"], message["To"], message["Subject"] = sender, "desk@example.org", subject
    for name, value in headers.items():
        message[name.replace("_", "-")] = value
    message.set_content(body)
    return bytes(message)


class Base(unittest.TestCase):
    config = {}

    def setUp(self):
        self.now = 100000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = pathlib.Path(temp.name)
        self.db = self.folder / "test.sqlite"
        self.ws = Workspace(self.db, lambda: self.now, dict(self.config))
        self.addCleanup(self.ws.db.close)
        self.master = self.ws.initialize("Studio", "Chris")
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.bob = self.issue("Bob", "member")
        self.sent = []
        if self.ws.mailer:
            self.ws.mailer.deliver = self.deliver

    def deliver(self, messages):
        self.sent.extend(messages)
        return [None] * len(messages)

    def issue(self, name, role, group="Audio"):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=group, days=1))
        user["key"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)

    def http(self, method, path, body=None, query="", ip="203.0.113.5"):
        payload = json.dumps(body).encode() if body is not None else b""
        env = dict(REQUEST_METHOD=method, PATH_INFO=path, QUERY_STRING=query, REMOTE_ADDR=ip,
                   CONTENT_TYPE="application/json", CONTENT_LENGTH=str(len(payload)))
        env["wsgi.input"] = io.BytesIO(payload)
        result = []
        data = b"".join(self.ws.application(env, lambda status, headers: result.append((status, dict(headers)))))
        return int(result[0][0][:3]), result[0][1], data

    def api(self, path, body=None, status=200, ip="203.0.113.5"):
        code, _, data = self.http("POST" if body is not None else "GET", "/public/v1/" + path, body, ip=ip)
        self.assertEqual(code, status, data)
        return json.loads(data)

    def proof(self, ip="203.0.113.5"):
        puzzle = self.api("challenge", ip=ip)
        for nonce in range(1 << 22):
            value = int.from_bytes(hashlib.sha256(f'{puzzle["challenge"]}:{nonce}'.encode()).digest(), "big")
            if value >> (256 - puzzle["bits"]) == 0:
                return dict(challenge=puzzle["challenge"], nonce=str(nonce))

    def form(self, ip="203.0.113.5", **fields):
        body = dict(name="Pat Doe", email="Pat@Example.com", subject="Laptop", message="Screen stays black",
                    **self.proof(ip))
        body.update(fields)
        return body

    def code(self, address):
        message = next(m for m in reversed(self.sent) if m["To"] == address)
        return re.search(r"code is (\d{6})", message.get_body().get_content())[1]

    def verify(self, user, address):
        self.call(user, "mail-address", address=address)
        self.call(user, "mail-verify", code=self.code(address))
        self.now += 61


class Disabled(Base):
    def test_routes_are_off(self):
        for method, path in (("GET", "/help"), ("GET", "/widget.js"), ("GET", "/public/v1/challenge"),
                             ("POST", "/public/v1/request")):
            self.assertEqual(self.http(method, path, {} if method == "POST" else None)[0], 404)
        self.assertRaises(Error, self.call, self.owner, "mail-address", address="a@b.example")
        self.assertEqual(self.call(self.owner, "mail-status"), {"configured": False})
        self.assertNotIn("intake", self.call(self.owner, "directory")["features"])


class Public(Base):
    config = PUBLIC

    def test_pages(self):
        status, headers, page = self.http("GET", "/help")
        self.assertEqual(status, 200)
        self.assertIn("frame-ancestors 'none'", headers["Content-Security-Policy"])
        self.assertIn(b"/help.js", page)
        headers = self.http("GET", "/help", query="embed=1")[1]
        self.assertIn("frame-ancestors https://www.example.com;", headers["Content-Security-Policy"])
        status, headers, script = self.http("GET", "/widget.js")
        self.assertEqual((status, headers["Content-Type"]), (200, "text/javascript; charset=utf-8"))
        self.assertIn(b"/help?embed=1", script)
        for asset in ("/help.js", "/help.css"):
            self.assertEqual(self.http("GET", asset)[0], 200)
        self.assertEqual(self.call(self.owner, "directory")["features"]["intake"],
                         {"public": True, "verify": False, "widget": True})
        self.assertNotIn("intake", self.call(self.bob, "directory")["features"])

    def test_request_conversation_and_survey(self):
        created = self.api("request", self.form())
        rid, token = created["ticket"], created["token"]
        row = self.ws.db.execute("SELECT * FROM requests WHERE id=?", (rid,)).fetchone()
        self.assertEqual((row["author"], row["subject"]), (0, "Laptop"))
        self.assertIn(rid, [r["id"] for r in self.call(self.owner, "directory")["requests"]])
        self.assertEqual(self.call(self.bob, "directory")["requests"], [])
        self.api("thread", dict(ticket=rid, token="x" * 43), 403)
        self.api("thread", dict(ticket=rid + 1, token=token), 403)
        thread = self.api("thread", dict(ticket=rid, token=token))
        self.assertEqual([(r["name"], r["staff"], r["message"]) for r in thread["replies"]],
                         [("You", False, "Screen stays black")])
        self.call(self.owner, "reply", id=rid, message="Please restart it")
        self.api("reply", dict(ticket=rid, token=token, message="Restarted, still black"))
        thread = self.api("thread", dict(ticket=rid, token=token))
        self.assertEqual([r["name"] for r in thread["replies"]], ["You", "Chris", "You"])
        self.assertFalse(thread["closed"])
        self.api("survey", dict(ticket=rid, token=token, rating=4), 409)
        self.call(self.owner, "take", id=rid)
        self.call(self.owner, "schedule", id=rid, when=self.now + 3600)
        self.assertEqual(self.api("thread", dict(ticket=rid, token=token))["bookings"], [self.now + 3600])
        self.call(self.owner, "close", id=rid)
        self.api("reply", dict(ticket=rid, token=token, message="late"), 409)
        self.api("survey", dict(ticket=rid, token=token, rating=4, comment="Quick help"))
        self.api("survey", dict(ticket=rid, token=token, rating=5), 409)
        self.assertEqual(self.call(self.owner, "directory")["closed"][0]["rating"], 4)
        found = self.call(self.owner, "intake-requesters", tickets=[rid, 999])["requesters"]
        self.assertEqual(found, {str(rid): dict(name="Pat Doe", email="pat@example.com", channel="web",
                                                comment="Quick help")})
        self.assertRaises(Error, self.call, self.bob, "intake-requesters", tickets=[rid])
        stored = self.db.read_bytes()
        self.assertNotIn(token.encode(), stored)
        audit = str(self.call(self.owner, "audit"))
        for private in ("Screen stays black", "pat@example.com", token, "Quick help"):
            self.assertNotIn(private, audit)

    def test_abuse_controls(self):
        self.api("request", self.form(website="spam"), 400)
        body = self.form()
        self.api("request", dict(body, nonce="not-a-solution"), 400)
        self.api("request", body, 400)  # The challenge was used up by the wrong answer.
        self.api("request", self.form(priority="Urgent"), 400)
        self.api("request", self.form(email="not an address"), 400)
        self.api("request", self.form(message="x" * 501), 400)
        self.now += 3601
        for i in range(5):
            self.api("request", self.form(email=f"user{i}@example.com"))
        self.api("request", self.form(email="other@example.com"), 429)
        self.ws.case_limit = 1
        self.api("request", self.form(ip="198.51.100.7", email="user0@example.com"), 409, ip="198.51.100.7")
        for _ in range(30):
            self.api("challenge", ip="192.0.2.9")
        self.api("challenge", status=429, ip="192.0.2.9")
        self.now += 601
        intake.tick(self.ws)
        self.assertFalse(self.ws.intake.challenges)

    def test_unsolved_requests_spend_no_budget(self):
        # Without a solved puzzle a request is refused before it counts against a client or the form.
        bogus = dict(name="Pat Doe", email="pat@example.com", subject="Laptop", message="Hello",
                     challenge="unknown", nonce="1")
        for i in range(intake.RATES["all"][0] + 1):
            self.api("request", bogus, 400, ip=f"2001:db8::{i:x}")
        for _ in range(intake.RATES["request"][0] + 1):
            self.api("request", bogus, 400)
        self.assertIn("ticket", self.api("request", self.form()))

    def test_automatic_assignment(self):
        self.ws.automatic = True
        busy = self.issue("Busy", "admin")
        self.call(self.bob, "request", subject="Earlier")
        self.call(self.owner, "assign", id=1, member=busy["id"])
        rid = self.api("request", self.form())["ticket"]
        self.assertEqual(self.ws.db.execute("SELECT assigned FROM requests WHERE id=?", (rid,)).fetchone()[0], 1)


class Confirmed(Base):
    config = dict(PUBLIC, **MAIL, FLUX_PUBLIC_VERIFY="1")

    def test_requires_mail(self):
        self.assertRaises(Error, Workspace, ":memory:", config=dict(PUBLIC, FLUX_PUBLIC_VERIFY="1"))

    def test_code_before_ticket(self):
        pending = self.api("request", self.form())
        self.assertNotIn("ticket", pending)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM requests").fetchone()[0], 0)
        code = self.code("pat@example.com")
        self.assertNotIn(code.encode(), self.db.read_bytes())
        wrong = "000000" if code != "000000" else "111111"
        body = dict(pending=pending["pending"], token=pending["token"], code=wrong)
        self.api("confirm", body, 403)
        self.assertEqual(self.ws.db.execute("SELECT attempts FROM pending_requests").fetchone()[0], 1)
        self.api("confirm", dict(body, token="y" * 43), 410)
        rid = self.api("confirm", dict(body, code=code))["ticket"]
        self.assertEqual(self.api("thread", dict(ticket=rid, token=pending["token"]))["subject"], "Laptop")
        self.api("confirm", dict(body, code=code), 410)
        again = self.api("request", self.form(ip="198.51.100.2"))
        for _ in range(5):
            self.api("confirm", dict(pending=again["pending"], token=again["token"], code=wrong), 403, ip="198.51.100.2")
        self.api("confirm", dict(pending=again["pending"], token=again["token"], code=self.code("pat@example.com")),
                 429, ip="198.51.100.3")
        self.now += 901
        intake.tick(self.ws)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM pending_requests").fetchone()[0], 0)


class Mail(Base):
    config = MAIL

    def test_configuration(self):
        for change in (dict(FLUX_SMTP_SECURITY="plain"), dict(FLUX_SMTP_FROM="nobody"), dict(FLUX_MAIL_SECRET="short"),
                       dict(FLUX_SMTP_USER="only-user"), dict(FLUX_MAIL_BRAND="[Desk]"), dict(FLUX_SMTP_HOST="bad host"),
                       dict(IMAP, FLUX_MAIL_SECRET=""), dict(IMAP, FLUX_IMAP_REQUIRE_DMARC="1"),
                       dict(IMAP, FLUX_IMAP_FOLDER="../x\n"), dict(IMAP, FLUX_IMAP_FOLDER="Rückfragen")):
            self.assertRaises(Error, Workspace, ":memory:", config=dict(MAIL, **change))

    def test_imap_folder_is_one_argument(self):
        # imaplib sends a mailbox name as it is: a name with a space must arrive quoted (found with GreenMail).
        commands = []

        class Client:
            def __init__(self, *args, **kwargs):
                pass

            def login(self, user, password):
                commands.append(("LOGIN", user))

            def select(self, mailbox):
                commands.append(("SELECT", mailbox))
                return "OK", [b"0"]

        with unittest.mock.patch.object(mailer, "Mailbox", Client):
            mailer.Imap(dict(host="imap.example.org", port=993, user="desk", password="x", folder="Support Requests"))
        self.assertEqual(commands, [("LOGIN", "desk"), ("SELECT", '"Support Requests"')])

    def test_address_confirmation(self):
        self.call(self.bob, "mail-address", address="Bob@Example.org")
        self.assertEqual(self.sent[-1]["To"], "bob@example.org")
        self.assertEqual(self.sent[-1]["Auto-Submitted"], "auto-generated")
        code = self.code("bob@example.org")
        self.assertNotIn(code.encode(), self.db.read_bytes())
        self.assertRaises(Error, self.call, self.bob, "mail-address", address="bob@example.org")
        wrong = "000000" if code != "000000" else "111111"
        self.assertRaises(Error, self.call, self.bob, "mail-verify", code=wrong)
        self.assertEqual(self.ws.db.execute("SELECT attempts FROM mail_addresses").fetchone()[0], 1)
        self.assertEqual(self.call(self.bob, "mail-verify", code=code), {"address": "bob@example.org", "verified": True})
        self.assertEqual(self.call(self.bob, "directory")["features"]["mailer"],
                         {"address": "bob@example.org", "verified": True, "intake": False})
        self.now += 61
        self.call(self.owner, "mail-address", address="bob@example.org")
        self.assertRaises(Error, self.call, self.owner, "mail-verify", code=self.code("bob@example.org"))
        self.now += 61
        self.call(self.owner, "mail-address", address="chris@example.org")
        for _ in range(5):
            self.assertRaises(Error, self.call, self.owner, "mail-verify", code=wrong)
        with self.assertRaises(Error) as err:
            self.call(self.owner, "mail-verify", code=self.code("chris@example.org"))
        self.assertEqual(err.exception.status, 429)
        self.now += 901
        self.assertRaises(Error, self.call, self.owner, "mail-verify", code=self.code("chris@example.org"))
        self.call(self.bob, "mail-address", address="")
        self.assertEqual(self.call(self.bob, "directory")["features"]["mailer"]["address"], "")
        self.assertNotIn("example.org", str(self.call(self.owner, "audit")))

    def test_ticket_notifications(self):
        self.verify(self.owner, "chris@example.org")
        self.verify(self.bob, "bob@example.org")
        quiet = self.issue("Quiet", "member")
        self.sent.clear()
        rid = self.call(self.bob, "request", subject="Printer")["id"]
        self.call(quiet, "request", subject="Unseen")
        mailer.flush(self.ws)
        self.assertEqual([m["To"] for m in self.sent], ["chris@example.org", "chris@example.org"])
        first = self.sent[0]
        token = self.ws.mailer.token(rid)
        self.assertTrue(re.fullmatch(r"\[FluxDesk #1-[0-9a-f]{8}\]", token))
        self.assertEqual(first["Subject"], token + " New request: Printer")
        self.assertIn("https://team.example.org/", first.get_body().get_content())
        self.sent.clear()
        self.call(self.owner, "reply", id=rid, message="Which floor?")
        self.call(self.bob, "reply", id=rid, message="Second floor")
        self.call(self.owner, "take", id=rid)
        self.call(self.owner, "schedule", id=rid, when=self.now + 7200)
        self.call(self.owner, "close", id=rid)
        mailer.flush(self.ws)
        self.assertEqual([(m["To"], m["Subject"].split(" ", 2)[-1]) for m in self.sent], [
            ("bob@example.org", "Printer"), ("chris@example.org", "Printer"),
            ("bob@example.org", "Appointment: Printer"), ("bob@example.org", "Resolved: Printer")])
        self.assertIn("Which floor?", self.sent[0].get_body().get_content())
        self.assertEqual(self.sent[0]["In-Reply-To"], first["Message-ID"])
        invite = next(self.sent[2].iter_attachments())
        self.assertEqual(invite.get_content_type(), "text/calendar")
        host = hashlib.sha256(b"https://team.example.org").hexdigest()[:16]
        self.assertIn(f"UID:{host}-{rid}-", invite.get_content())
        self.assertIn("https://team.example.org/support", self.sent[3].get_body().get_content())
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM mail_outbox").fetchone()[0], 0)
        self.assertNotIn("Which floor?", str(self.call(self.owner, "audit")))

    def test_retry_templates_and_status(self):
        self.verify(self.owner, "chris@example.org")
        self.sent.clear()

        def offline(messages):
            raise OSError("down")
        self.ws.mailer.deliver = offline
        self.call(self.bob, "request", subject="Network")
        self.assertEqual(mailer.flush(self.ws), 0)
        row = self.ws.db.execute("SELECT attempts,next_try FROM mail_outbox").fetchone()
        self.assertEqual(tuple(row), (1, self.now + 60))
        status = self.call(self.owner, "mail-status")
        self.assertEqual((status["queue"], status["failing"], status["lastError"]), (1, 1, "OSError"))
        self.assertRaises(Error, self.call, self.bob, "mail-status")
        self.assertRaises(Error, self.call, self.owner, "mail-test", address="ops@example.org")
        for _ in range(7):
            self.now += 3600
            mailer.flush(self.ws)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM mail_outbox").fetchone()[0], 0)
        self.assertIn("mail undeliverable", [r[0] for r in self.ws.db.execute("SELECT action FROM events")])
        self.ws.mailer.deliver = self.deliver
        self.assertEqual(self.call(self.owner, "mail-test", address="ops@example.org"), {"sent": True})
        self.assertEqual(self.sent[-1]["Subject"], "Test message from Studio")
        folder = self.folder / "templates"
        folder.mkdir()
        (folder / "ticket-created.txt").write_text("Help needed: $subject\n\nHello, $author asked for help.\n")
        ws = Workspace(self.db, lambda: self.now, dict(MAIL, FLUX_MAIL_TEMPLATES=str(folder)))
        self.addCleanup(ws.db.close)
        owner = ws.call(self.master, "login", {})["session"]
        preview = ws.call(owner, "mail-preview", {"template": "ticket-created"})
        self.assertEqual(preview, {"subject": "Help needed: Printer offline", "custom": True,
                                   "body": "Hello, Sam Example asked for help.\n"})
        self.assertRaises(Error, ws.call, owner, "mail-preview", {"template": "../service"})


class Intake(Base):
    config = dict(MAIL, **IMAP, **PUBLIC)

    def receive(self, *messages):
        inbox = Inbox([(str(i).encode(), raw) for i, raw in enumerate(messages, 1)])
        self.ws.mailer.connect = lambda: inbox
        outcomes = mailer.receive(self.ws)
        self.assertTrue(inbox.closed)
        self.assertEqual(inbox.marked, [uid for uid, _ in inbox.messages])
        return outcomes

    def replies(self, rid):
        return [r[0] for r in self.ws.db.execute("SELECT message FROM replies WHERE ticket=? ORDER BY id", (rid,))]

    def test_mail_to_tickets(self):
        self.verify(self.owner, "chris@example.org")
        self.verify(self.bob, "bob@example.org")
        outcomes = self.receive(
            letter("Bob <bob@example.org>", "Printer jam", "It jams on page two.\n\nOn Mon, Chris wrote:\n> old text"),
            letter("Robot <bob@example.org>", "Out of office", "Away", Auto_Submitted="auto-replied"),
            letter("List <news@example.net>", "Weekly news", "Digest", Precedence="bulk"),
            letter("Desk <desk@example.org>", "Loop", "Our own message"),
            None)
        self.assertEqual(outcomes, ["request"])
        rid = self.ws.db.execute("SELECT id FROM requests WHERE author=?", (self.bob["id"],)).fetchone()[0]
        self.assertEqual(self.replies(rid), ["It jams on page two."])
        token = self.ws.mailer.token(rid)
        forged = f"[FluxDesk #{rid}-00000000]"
        outcomes = self.receive(
            letter("bob@example.org", "Re: " + token + " Printer jam", "Still jams.\n-- \nBob"),
            letter("Mallory <mallory@example.net>", "Re: " + token, "Let me in"),
            letter("Chris <chris@example.org>", "Re: " + token, "Try tray two."))
        self.assertEqual(outcomes, ["reply", "not a participant", "reply"])
        self.assertEqual(self.replies(rid), ["It jams on page two.", "Still jams.", "Try tray two."])
        self.receive(letter("Bob <bob@example.org>", forged + " Printer jam", "Forged token"))
        self.assertEqual(len(self.replies(rid)), 3)
        self.assertEqual(self.ws.db.execute("SELECT responded>0 FROM case_info WHERE id=?", (rid,)).fetchone()[0], 1)
        # Someone without an account opens a public ticket by mail and answers our reply.
        html = email.message.EmailMessage()
        html["From"], html["Subject"] = "Pat Doe <pat@example.com>", "Login fails"
        html.set_content("<p>I cannot sign in.</p><blockquote>quoted</blockquote>", subtype="html")
        html.add_attachment(b"PNG", maintype="image", subtype="png", filename="shot.png")
        self.assertEqual(self.receive(bytes(html)), ["request"])
        public = self.ws.db.execute("SELECT ticket FROM request_origin WHERE channel='email'").fetchone()[0]
        self.assertEqual(self.replies(public), ["I cannot sign in. [1 attachment not imported]"])
        self.assertEqual(intake.requester(self.ws.db, public)["name"], "Pat Doe")
        self.sent.clear()
        self.call(self.owner, "reply", id=public, message="Reset your password")
        mailer.flush(self.ws)
        answer = next(m for m in self.sent if m["To"] == "pat@example.com")
        self.assertEqual(self.receive(letter("pat@example.com", "Re: login", "It works now",
                                             In_Reply_To=answer["Message-ID"])), ["reply"])
        self.assertEqual(self.replies(public)[-1], "It works now")
        self.call(self.owner, "close", id=public)
        self.assertEqual(self.receive(letter("pat@example.com", "Re: " + self.ws.mailer.token(public), "Thanks")),
                         ["closed"])

    def test_dmarc_requirement(self):
        ws = Workspace(self.db, lambda: self.now, dict(self.config, FLUX_IMAP_REQUIRE_DMARC="1",
                                                       FLUX_IMAP_AUTHSERV="mx.example.org"))
        self.addCleanup(ws.db.close)
        self.ws = ws
        outcomes = self.receive(
            letter("a@example.com", "One", "No result"),
            letter("b@example.com", "Two", "Other server", Authentication_Results="mx.evil.test; dmarc=pass"),
            letter("c@example.com", "Three", "Failed", Authentication_Results="mx.example.org; dmarc=fail"),
            letter("d@example.com", "Four", "Passed", Authentication_Results="mx.example.org 1; spf=pass; dmarc=pass"))
        self.assertEqual(outcomes, ["request"])
        self.assertEqual(intake.requester(ws.db, 1)["email"], "d@example.com")


class Members(Base):
    config = dict(MAIL, **IMAP)

    def test_unknown_senders_without_public_support(self):
        inbox = Inbox([(b"1", letter("x@example.com", "Hello", "Hi"))])
        self.ws.mailer.connect = lambda: inbox
        self.assertEqual(mailer.receive(self.ws), ["unknown sender"])
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM requests").fetchone()[0], 0)
        self.assertEqual(mailer.parse(self.ws.mailer, letter("x@example.com", "A", "B\n-- \nsig")).get("body"), "B")
        self.assertEqual(mailer.topic("RE: Fwd: [FluxDesk #4-0011aabb]  Broken   screen"), "Broken screen")


if __name__ == "__main__":
    unittest.main()
