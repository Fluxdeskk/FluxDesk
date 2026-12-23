"""Notifications, replies by email and the public help form against GreenMail.

GreenMail serves SMTP with STARTTLS, SMTPS and IMAPS on loopback with a
certificate from the run's authority. Members read their mail over IMAPS and
answer with an ordinary mail client session, including forged senders."""
import email
import email.policy
import imaplib
import os
import re
import smtplib
import ssl
import time
from email.message import EmailMessage
from email.utils import make_msgid

from harness import LOOPBACK, TOOLS, Skip, free_port, java, owner_session

from team import calsync, mailer as mail

USERS = {"desk@desk.example": "desk-mailbox-secret", "ada@corp.example": "ada-mailbox-secret",
         "sam@corp.example": "sam-mailbox-secret", "pat@public.example": "pat-mailbox-secret",
         "mallory@evil.example": "mallory-mailbox-secret"}
SECRET = "interop-mail-secret-of-at-least-32-characters"


def greenmail_jar():
    if os.environ.get("FLUX_INTEROP_GREENMAIL"):
        return os.environ["FLUX_INTEROP_GREENMAIL"]
    found = sorted((TOOLS / "greenmail").glob("greenmail-standalone-*.jar"))
    return str(found[-1]) if found else None


class Mail:
    """A member's mail client: IMAPS to read, SMTP with STARTTLS and AUTH to send."""

    def __init__(self, ports, cafile):
        self.ports, self.context = ports, ssl.create_default_context(cafile=str(cafile))

    def inbox(self, user):
        client = imaplib.IMAP4_SSL(LOOPBACK, self.ports["imaps"], ssl_context=self.context, timeout=10)
        try:
            client.login(user, USERS[user])
            client.select("INBOX", readonly=True)
            _, data = client.uid("SEARCH", None, "ALL")
            found = []
            for uid in data[0].split():
                _, parts = client.uid("FETCH", uid, "(FLAGS BODY.PEEK[])")
                raw = next(p[1] for p in parts if isinstance(p, tuple))
                message = email.message_from_bytes(raw, policy=email.policy.default)
                message.flags = b" ".join(p[0] if isinstance(p, tuple) else p for p in parts).decode()
                found.append(message)
            return found
        finally:
            client.logout()

    def latest(self, user, subject):
        """The newest message whose subject contains the text."""
        found = [m for m in self.inbox(user) if subject in str(m["Subject"])]
        assert found, f"No message about {subject!r} for {user}: {[str(m['Subject']) for m in self.inbox(user)]}"
        return found[-1]

    def send(self, login, message):
        with smtplib.SMTP(LOOPBACK, self.ports["smtp"], timeout=10) as client:
            client.starttls(context=self.context)
            client.login(login, USERS[login])
            client.send_message(message, from_addr=login, to_addrs=["desk@desk.example"])

    def file(self, user, folder, message):
        """Puts a message into another folder of a mailbox, as a server-side rule would."""
        client = imaplib.IMAP4_SSL(LOOPBACK, self.ports["imaps"], ssl_context=self.context, timeout=10)
        try:
            client.login(user, USERS[user])
            quoted = '"' + folder + '"'  # imaplib sends mailbox names as they are.
            if client.select(quoted)[0] != "OK":
                assert client.create(quoted)[0] == "OK"
            assert client.append(quoted, None, None, message.as_bytes())[0] == "OK"
        finally:
            client.logout()


def compose(sender, subject, body, reply_to=None, headers=()):
    message = EmailMessage()
    message["From"] = sender
    message["To"] = "desk@desk.example"
    message["Subject"] = subject
    message["Message-ID"] = make_msgid(domain=sender.rsplit("@", 1)[-1].strip(">"))
    if reply_to is not None:
        message["In-Reply-To"] = reply_to["Message-ID"]
        message["References"] = " ".join(filter(None, [str(reply_to.get("References", "") or ""),
                                                        reply_to["Message-ID"]]))
    for name, value in headers:
        message[name] = value
    message.set_content(body)
    return message


def text(message):
    return message.get_body(preferencelist=("plain",)).get_content()


def check(run):
    jar, runtime = greenmail_jar(), java()
    if not jar or not runtime:
        raise Skip("GreenMail standalone or a Java runtime is missing")
    authority = run.authority
    ports = {name: free_port() for name in ("smtp", "smtps", "imaps", "api")}
    store = authority.pkcs12(run.folder / "greenmail.p12", "interop-store")

    def greenmail(starttls=True, keystore=store):
        return [runtime, *(f"-Dgreenmail.{p}.{k}={v}" for p in ("smtp", "smtps", "imaps", "api")
                           for k, v in (("hostname", LOOPBACK), ("port", ports[p]))),
                f"-Dgreenmail.setup.starttlsenabled={'true' if starttls else 'false'}",
                "-Dgreenmail.users=" + ",".join(f"{u.split('@')[0]}:{p}@{u.split('@')[1]}" for u, p in USERS.items()),
                "-Dgreenmail.users.login=email", f"-Dgreenmail.tls.keystore.file={keystore}",
                "-Dgreenmail.tls.keystore.password=interop-store", "-jar", jar]

    server = run.server("greenmail", greenmail(), [ports["smtp"], ports["smtps"], ports["imaps"]])
    version = re.search(r"greenmail-standalone-([\d.]+)\.jar", jar)
    run.step(f"GreenMail {version[1] if version else ''} with SMTP+STARTTLS, SMTPS and IMAPS on {LOOPBACK}")
    client = Mail(ports, authority.ca)

    templates = run.folder / "templates"
    templates.mkdir()
    (templates / "ticket-created.txt").write_text(
        "$token Neue Anfrage: $subject\n\nGrüße! $author hat Anfrage #$ticket mit Priorität $priority eröffnet.\n\n"
        "$message\n\n$respond\n$link\n", encoding="utf-8")
    (templates / "ticket-reply.txt").write_text(
        "$token Antwort: $subject\n\n$author schrieb zu #$ticket:\n\n$message\n\n$respond\n$link\n", encoding="utf-8")
    settings = {"FLUX_SMTP_HOST": LOOPBACK, "FLUX_SMTP_PORT": str(ports["smtp"]), "FLUX_SMTP_SECURITY": "starttls",
                "FLUX_SMTP_USER": "desk@desk.example", "FLUX_SMTP_PASSWORD": USERS["desk@desk.example"],
                "FLUX_SMTP_FROM": "desk@desk.example", "FLUX_MAIL_BRAND": "Studio Desk", "FLUX_MAIL_SECRET": SECRET,
                "FLUX_MAIL_TEMPLATES": str(templates), "FLUX_IMAP_HOST": LOOPBACK, "FLUX_IMAP_PORT": str(ports["imaps"]),
                "FLUX_IMAP_USER": "desk@desk.example", "FLUX_IMAP_PASSWORD": USERS["desk@desk.example"],
                "FLUX_PUBLIC_SUPPORT": "1", "FLUX_PUBLIC_ORIGIN": "https://desk.example"}
    ws = run.workspace(settings)
    owner = ws.call(ws.initialize("Studio", "Ada"), "login", {})["session"]
    issued = ws.call(owner, "issue", dict(name="Sam", role="member", team="Audio", days=0))
    sam = ws.call(issued["key"], "login", {})["session"]

    def flush():
        while mail.flush(ws):
            pass
        run.assertEqual(ws.mailer.error, "")
        run.assertEqual(ws.db.execute("SELECT COUNT(*) FROM mail_outbox").fetchone()[0], 0)

    def receive(*expected):
        run.assertEqual(mail.receive(ws), list(expected))
        run.assertEqual(ws.mailer.error, "")

    def thread(rid):
        return [(r["name"], r["message"]) for r in ws.call(owner, "conversation", {"id": rid})["replies"]]

    run.step("a test message and address confirmations arrive over STARTTLS with SMTP AUTH")
    run.assertEqual(ws.call(owner, "mail-test", {"address": "ada@corp.example"}), {"sent": True})
    run.assertIn("Email delivery from Studio works.", text(client.latest("ada@corp.example", "Test message from Studio")))
    for session, address in ((owner, "ada@corp.example"), (sam, "sam@corp.example")):
        run.assertEqual(ws.call(session, "mail-address", {"address": address}), {"address": address, "verified": False})
        code = re.search(r"\b(\d{6})\b", text(client.latest(address, "Confirm your email address")))[1]
        run.assertEqual(ws.call(session, "mail-verify", {"code": code}), {"address": address, "verified": True})
    run.assertNotIn(code.encode(), (run.folder / "workspace.sqlite").read_bytes())

    run.step("a new request reaches the administrator with the custom template, tag and thread headers")
    rid = ws.call(sam, "request", {"subject": "Drucker im 2. Stock"})["id"]
    ws.call(sam, "reply", {"id": rid, "message": "It shows error 41."})
    flush()
    created = client.latest("ada@corp.example", "Neue Anfrage")
    token = ws.mailer.token(rid)
    run.assertEqual(str(created["Subject"]), f"{token} Neue Anfrage: Drucker im 2. Stock")
    run.assertEqual(str(created["From"]), "Studio Desk <desk@desk.example>")
    run.assertEqual(str(created["Auto-Submitted"]), "auto-generated")
    body = text(created)
    for line in (f"Grüße! Sam hat Anfrage #{rid} mit Priorität Normal eröffnet.", "Reply to this email to answer.",
                 "https://desk.example/"):
        run.assertIn(line, body)
    root = str(created["Message-ID"])
    run.assertRegex(root, rf"^<[0-9a-f]{{32}}\.{rid}@desk\.example>$")
    run.assertIsNone(created["In-Reply-To"])
    sam_copy = [m for m in client.inbox("sam@corp.example") if "Neue Anfrage" in str(m["Subject"])]
    run.assertEqual(sam_copy, [])  # Nobody is told about their own action.

    run.step("an answer in the workspace reaches the requester in the same thread")
    ws.call(owner, "reply", {"id": rid, "message": "Please restart it and tell me if the error stays."})
    flush()
    answer = client.latest("sam@corp.example", "Antwort")
    run.assertEqual(str(answer["Subject"]), f"{token} Antwort: Drucker im 2. Stock")
    run.assertEqual((str(answer["In-Reply-To"]), str(answer["References"])), (root, root))
    run.assertIn("Ada schrieb zu #%d:" % rid, text(answer))
    run.assertIn("https://desk.example/support", text(answer))

    run.step("the requester answers from a mail client: the reply lands on the ticket without the quote")
    reply = compose("Sam Example <sam@corp.example>", "Re: " + str(answer["Subject"]),
                    "The error is gone after the restart.\n\nOn Mon, Ada wrote:\n> Please restart it", answer)
    client.send("sam@corp.example", reply)
    receive("reply")
    run.assertEqual(thread(rid)[-1], ("Sam", "The error is gone after the restart."))
    flush()
    notified = client.latest("ada@corp.example", "Antwort")
    run.assertIn("The error is gone after the restart.", text(notified))
    run.assertEqual(str(notified["In-Reply-To"]), root)
    receive()  # Every message was marked as seen: nothing is imported twice.
    seen = [m for m in client.inbox("desk@desk.example") if "\\Seen" in m.flags]
    run.assertEqual(len(seen), len(client.inbox("desk@desk.example")))

    run.step("a reply that only carries the subject tag is threaded too, from the administrator")
    client.send("ada@corp.example", compose("ada@corp.example", f"Re: {token} whatever the client wrote",
                                            "Closing this once you confirm.\n-- \nAda, IT"))
    receive("reply")
    run.assertEqual(thread(rid)[-1], ("Ada", "Closing this once you confirm."))

    run.step("strangers, forged tags and automatic replies never land on the ticket")
    before = thread(rid)
    client.send("mallory@evil.example", compose("mallory@evil.example", f"Re: {token} Drucker", "Send me the password."))
    receive("not a participant")
    forged_tag = re.sub(r"-[0-9a-f]{8}\]", "-00000000]", token)
    client.send("sam@corp.example", compose("sam@corp.example", f"Re: {forged_tag} Drucker", "Another problem."))
    receive("request")  # Without a valid tag or reference it is a new request from a confirmed member.
    client.send("sam@corp.example", compose("sam@corp.example", f"Re: {token} Out of office", "I am away.",
                                            headers=[("Auto-Submitted", "auto-replied")]))
    receive()
    run.assertEqual(thread(rid), before)
    newest = max(r["id"] for r in ws.call(sam, "directory", {})["requests"])
    run.assertEqual(ws.call(owner, "conversation", {"id": newest})["replies"][0]["message"], "Another problem.")
    ws.call(owner, "close", {"id": newest})
    flush()

    run.step("a forged From address is accepted without DMARC, as the guide warns")
    forged = compose("Sam Example <sam@corp.example>", "Re: " + str(answer["Subject"]), "Forged reply.", answer)
    client.send("mallory@evil.example", forged)
    receive("reply")
    run.assertEqual(thread(rid)[-1], ("Sam", "Forged reply."))
    flush()

    run.step("schedule and closure mail: the ICS attachment uses the desktop export's UIDs")
    start = (int(time.time()) // 1800 + 96) * 1800
    ws.call(owner, "take", {"id": rid})
    ws.call(owner, "schedule", {"id": rid, "when": start, "weeks": 2})
    flush()
    scheduled = client.latest("sam@corp.example", "Appointment")
    attachment = next(scheduled.iter_attachments())
    run.assertEqual((attachment.get_content_type(), attachment.get_param("method")), ("text/calendar", "PUBLISH"))
    run.assertEqual(attachment.get_filename(), f"support-{rid}.ics")
    ics = attachment.get_content()
    ics = ics.decode() if isinstance(ics, bytes) else ics
    host = calsync.State("https://desk.example", {}).host
    for when in (start, start + 7 * 86400):
        run.assertIn(f"UID:{host}-{rid}-{calsync.stamp(when)}@fluxdesk", ics)
    run.assertEqual(str(scheduled["In-Reply-To"]), root)
    ws.call(owner, "close", {"id": rid})
    flush()
    run.assertIn("was closed", text(client.latest("sam@corp.example", "Resolved")))

    run.step("someone without an account writes in: a public request, answered by mail both ways")
    client.send("pat@public.example", compose("Pat Public <pat@public.example>", "VPN broken",
                                              "I cannot connect since this morning."))
    receive("request")
    public = max(r["id"] for r in ws.call(owner, "directory", {})["requests"])
    run.assertEqual(ws.call(owner, "intake-requesters", {"tickets": [public]})["requesters"][str(public)]["email"],
                    "pat@public.example")
    flush()
    run.assertIn("VPN broken", str(client.latest("ada@corp.example", "Neue Anfrage")["Subject"]))
    ws.call(owner, "reply", {"id": public, "message": "Which VPN client do you use?"})
    flush()
    question = client.latest("pat@public.example", "Antwort")
    run.assertIn("https://desk.example/help", text(question))
    client.send("pat@public.example", compose("pat@public.example", "Re: " + str(question["Subject"]),
                                              "The built-in one.", question))
    receive("reply")
    run.assertEqual(thread(public)[-1], ("Requester", "The built-in one."))
    flush()

    run.step("a message over 256 KiB is skipped by its RFC822.SIZE and marked as seen")
    client.send("pat@public.example", compose("pat@public.example", "Huge log", "x" * 300000))
    receive()
    run.assertTrue(all("\\Seen" in m.flags for m in client.inbox("desk@desk.example")))

    run.step("intake reads a folder whose name has a space, such as one a mail rule files support mail into")
    filed = run.workspace(dict(settings, FLUX_IMAP_FOLDER="Support Requests"), path="folder.sqlite")
    filed.initialize("Filed", "Fay")
    client.file("desk@desk.example", "Support Requests",
                compose("Pat Public <pat@public.example>", "Printer jam", "Filed by a rule."))
    outcome = mail.receive(filed)
    run.assertEqual(filed.mailer.error, "")
    run.assertEqual(outcome, ["request"])
    with run.assertRaises(Exception):  # imaplib sends ASCII only, so other names are refused at startup.
        run.workspace(dict(settings, FLUX_IMAP_FOLDER="Rückfragen"), path="umlaut.sqlite")

    run.step("with FLUX_IMAP_REQUIRE_DMARC only the receiving server's dmarc=pass is trusted")
    ws.db.close()
    ws = run.workspace(dict(settings, FLUX_IMAP_REQUIRE_DMARC="1", FLUX_IMAP_AUTHSERV="mx.desk.example"))
    owner = owner_session(ws)
    client.send("mallory@evil.example", compose("pat@public.example", f"Re: {ws.mailer.token(public)}", "Forged."))
    client.send("mallory@evil.example", compose("pat@public.example", f"Re: {ws.mailer.token(public)}", "Forged.",
                                                headers=[("Authentication-Results", "evil.example; dmarc=pass")]))
    receive()
    client.send("pat@public.example", compose("pat@public.example", f"Re: {ws.mailer.token(public)}", "Signed.",
                                              headers=[("Authentication-Results",
                                                        "mx.desk.example 1; spf=pass; dkim=pass; dmarc=pass")]))
    receive("reply")
    run.assertEqual(thread(public)[-1], ("Requester", "Signed."))
    flush()

    run.step("SMTPS works, and STARTTLS never falls back to plain text or an untrusted certificate")
    tls = run.workspace(dict(settings, FLUX_SMTP_SECURITY="tls", FLUX_SMTP_PORT=str(ports["smtps"])), path="tls.sqlite")
    tls_owner = tls.call(tls.initialize("Studio TLS", "Tia"), "login", {})["session"]
    run.assertEqual(tls.call(tls_owner, "mail-test", {"address": "ada@corp.example"}), {"sent": True})
    server.args = [str(a) for a in greenmail(starttls=False)]
    server.restart()
    with run.assertRaises(Exception) as refused:
        ws.call(owner, "mail-test", {"address": "ada@corp.example"})
    run.assertIn("SMTPNotSupportedError", str(refused.exception))
    ws.call(owner, "reply", {"id": public, "message": "Waiting for mail."})
    mail.flush(ws)
    status = ws.call(owner, "mail-status", {})
    run.assertEqual((status["queue"], status["failing"], status["lastError"]), (1, 1, "SMTPNotSupportedError"))
    stranger = authority.stranger()
    cert, key = authority.issue("untrusted-mail", ["localhost"], [LOOPBACK], authority=stranger)
    untrusted = authority.pkcs12(run.folder / "untrusted.p12", "interop-store", cert, key)
    server.args = [str(a) for a in greenmail(keystore=untrusted)]
    server.restart()
    with run.assertRaises(Exception) as refused:
        ws.call(owner, "mail-test", {"address": "ada@corp.example"})
    run.assertIn("SSLCertVerificationError", str(refused.exception))
    run.assertEqual(mail.receive(ws), [])
    run.assertEqual(ws.mailer.error, "IMAP SSLCertVerificationError")
    server.args = [str(a) for a in greenmail()]
    server.restart()
    with ws.lock, ws.db:  # Due now instead of after the retry delay.
        ws.db.execute("UPDATE mail_outbox SET next_try=0")
    flush()
    run.assertIn("Waiting for mail.", text(client.latest("pat@public.example", "Antwort")))
    status = ws.call(owner, "mail-status", {})
    run.assertEqual((status["queue"], status["failing"], status["lastError"], status["templates"]),
                    (0, 0, "", ["ticket-created", "ticket-reply"]))
