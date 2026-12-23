"""Email notifications and IMAP ticket intake through operator-selected servers.

Members confirm an address before they receive mail. Notifications wait in an
outbox and leave from the background task, never under the workspace lock.
Confirmation codes stay in memory until sent and only their keyed digest is
stored. Incoming mail becomes a reply only with a valid ticket token or a
reference to one of our messages, and only from a participant of that ticket.
"""
import email
import email.policy
import hashlib
import hmac
import html.parser
import imaplib
import re
import secrets
import smtplib
import ssl
import string
import sys
import time
import traceback
from email.message import EmailMessage
from email.utils import formataddr, formatdate
from pathlib import Path

if __package__:
    from .identity import LATE, Deadline, Error, https, require
    from . import intake
else:
    from identity import LATE, Deadline, Error, https, require
    import intake

HOST = re.compile(r"[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?")
LARGEST = 262144
TEMPLATES = {
    "verify-address": ("Confirm your email address for $workspace",
                       "Your confirmation code is $code.\n\nEnter it in FluxDesk within 15 minutes. "
                       "If you did not ask for this, ignore this message."),
    "public-verify": ("Confirm your request to $workspace",
                      "Your confirmation code is $code.\n\nEnter it on the support page within 15 minutes to send "
                      "your request \"$subject\". If you did not ask for help, ignore this message."),
    "ticket-created": ("$token New request: $subject",
                       "$author opened request #$ticket with $priority priority.\n\n$message\n\n$respond\n$link"),
    "ticket-reply": ("$token $subject", "$author replied to request #$ticket:\n\n$message\n\n$respond\n$link"),
    "ticket-assigned": ("$token Assigned to you: $subject",
                        "Request #$ticket \"$subject\" is now assigned to you.\n\n$link"),
    "ticket-scheduled": ("$token Appointment: $subject",
                         "Appointments for request #$ticket in UTC: $when\n\n"
                         "The attached calendar file contains each 30-minute visit.\n\n$link"),
    "ticket-closed": ("$token Resolved: $subject",
                      "Request #$ticket \"$subject\" was closed. You can rate the support once.\n\n$link"),
    "test": ("Test message from $workspace", "Email delivery from $workspace works."),
}
SAMPLE = dict(workspace="Studio", ticket=42, subject="Printer offline", priority="Normal", author="Sam Example",
              message="The printer on the second floor shows an error.", code="123456", token="[FluxDesk #42-0a1b2c3d]",
              when="2026-12-21 10:00", link="https://team.example.org/support", respond="Reply to this email to answer.")
# Cut imported mail at the first line that starts quoted history or a signature.
QUOTED = re.compile(r"(On .{1,200} wrote:|-{2,} ?Original Message ?-{2,}|_{10,}|From: .+|Sent from my .+|--)",
                    re.IGNORECASE)
TICKET = re.compile(r"\[[^\[\]#]{0,48}#(\d{1,10})-([0-9a-f]{8})\]")


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS mail_addresses(uid INTEGER PRIMARY KEY, address TEXT, verified INTEGER DEFAULT 0,
            code TEXT, expires INTEGER DEFAULT 0, attempts INTEGER DEFAULT 0);
        CREATE INDEX IF NOT EXISTS mail_by_address ON mail_addresses(address,verified);
        CREATE TABLE IF NOT EXISTS mail_outbox(id INTEGER PRIMARY KEY, created INTEGER, address TEXT, ticket INTEGER,
            template TEXT, subject TEXT, body TEXT, calendar TEXT, message_id TEXT, reference TEXT,
            attempts INTEGER DEFAULT 0, next_try INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS mail_threads(message_id TEXT PRIMARY KEY, ticket INTEGER, created INTEGER,
            outbound INTEGER);
        CREATE INDEX IF NOT EXISTS mail_threads_by_ticket ON mail_threads(ticket,created);
    """)


def hostname(value, field):
    require(isinstance(value, str) and HOST.fullmatch(value.strip()), "Check " + field + ".")
    return value.strip()


def port(config, field, default):
    value = int(config.get(field, default))
    require(0 < value < 65536, "Check " + field + ".")
    return value


def stamp(seconds):
    return time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(seconds))


def calendar(origin, brand, ticket, times, now):
    # The same UIDs as the desktop export, so its review and import still match.
    host = hashlib.sha256(origin.encode()).hexdigest()[:16]
    lines = ["BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//FluxDesk//Support//EN"]
    for start in times:
        lines += ["BEGIN:VEVENT", f"UID:{host}-{ticket}-{stamp(start)}@fluxdesk", f"DTSTAMP:{stamp(now)}",
                  f"DTSTART:{stamp(start)}", f"DTEND:{stamp(start + 1800)}", f"SUMMARY:{brand} support #{ticket}",
                  "END:VEVENT"]
    return "\r\n".join(lines + ["END:VCALENDAR", ""])


class Mailer:
    def __init__(self, config):
        self.host = hostname(config.get("FLUX_SMTP_HOST", ""), "FLUX_SMTP_HOST")
        self.security = config.get("FLUX_SMTP_SECURITY", "starttls")
        require(self.security in ("starttls", "tls"), "Set FLUX_SMTP_SECURITY to starttls or tls.")
        self.port = port(config, "FLUX_SMTP_PORT", 465 if self.security == "tls" else 587)
        self.user, self.password = config.get("FLUX_SMTP_USER", ""), config.get("FLUX_SMTP_PASSWORD", "")
        require(bool(self.user) == bool(self.password), "Set both FLUX_SMTP_USER and FLUX_SMTP_PASSWORD, or neither.")
        self.sender = intake.email_address(config.get("FLUX_SMTP_FROM", ""))
        self.domain = self.sender.rsplit("@", 1)[1]
        self.brand = config.get("FLUX_MAIL_BRAND", "FluxDesk").strip()
        require(0 < len(self.brand) <= 48 and self.brand.isprintable() and not set("[]#<>\"") & set(self.brand),
                "Use a short single-line FLUX_MAIL_BRAND without brackets or quotes.")
        secret = config.get("FLUX_MAIL_SECRET", "")
        require(not secret or len(secret) >= 32, "FLUX_MAIL_SECRET needs at least 32 characters.")
        self.key = hmac.digest(secret.encode(), b"fluxdesk-mail-v1", "sha256") if secret else None
        self.codes_key = self.key or secrets.token_bytes(32)
        origin = config.get("FLUX_PUBLIC_ORIGIN", "").rstrip("/")
        self.origin = origin if https(origin, True) else ""
        self.templates = {}
        folder = config.get("FLUX_MAIL_TEMPLATES", "")
        if folder:
            for name in TEMPLATES:
                path = Path(folder) / (name + ".txt")
                if path.is_file():
                    content = path.read_bytes()
                    require(len(content) <= 16384, "Keep mail templates under 16 KiB.")
                    subject, _, body = content.decode("utf-8").replace("\r\n", "\n").partition("\n")
                    self.templates[name] = (subject, body.removeprefix("\n"))
        self.imap = None
        if config.get("FLUX_IMAP_HOST"):
            require(self.key, "Mail intake needs FLUX_MAIL_SECRET.")
            self.imap = dict(host=hostname(config["FLUX_IMAP_HOST"], "FLUX_IMAP_HOST"),
                             port=port(config, "FLUX_IMAP_PORT", 993), user=config.get("FLUX_IMAP_USER", ""),
                             password=config.get("FLUX_IMAP_PASSWORD", ""),
                             folder=config.get("FLUX_IMAP_FOLDER", "INBOX"))
            require(self.imap["user"] and self.imap["password"], "Set FLUX_IMAP_USER and FLUX_IMAP_PASSWORD.")
            # imaplib sends commands in ASCII. Other names would need modified UTF-7 (RFC 3501 section 5.1.3).
            require(re.fullmatch(r"[\w ./-]{1,64}", self.imap["folder"], re.ASCII), "Check FLUX_IMAP_FOLDER.")
        self.dmarc = None
        if config.get("FLUX_IMAP_REQUIRE_DMARC", "0") == "1":
            self.dmarc = hostname(config.get("FLUX_IMAP_AUTHSERV", ""), "FLUX_IMAP_AUTHSERV").lower()
        self.deliver = self.smtp      # Tests replace these two transports.
        self.connect = lambda: Imap(self.imap)
        self.transient = []
        self.recent = {}
        self.error, self.sent, self.received = "", 0, 0

    def token(self, ticket):
        if not self.key:
            return f"[{self.brand} #{ticket}]"
        return f"[{self.brand} #{ticket}-{self.mac(ticket)}]"

    def mac(self, ticket):
        return hmac.new(self.key, f"ticket:{ticket}".encode(), "sha256").hexdigest()[:8]

    def render(self, name, fields):
        subject, body = self.templates.get(name) or TEMPLATES[name]
        values = {k: str(v) for k, v in fields.items()}
        subject = string.Template(subject).safe_substitute(values)
        body = string.Template(body).safe_substitute(values)
        return " ".join(subject.split())[:200] or self.brand, body[:20000]

    def build(self, address, subject, body, message_id, ticket=0, calendar_text=None, reference=None, now=None):
        message = EmailMessage()
        message["From"] = formataddr((self.brand, self.sender))
        message["To"] = address
        message["Subject"] = subject
        message["Date"] = formatdate(now, usegmt=True)
        message["Message-ID"] = message_id
        message["Auto-Submitted"] = "auto-generated"
        if reference:
            message["In-Reply-To"] = message["References"] = reference
        message.set_content(body)
        if calendar_text:
            message.add_attachment(calendar_text.encode(), maintype="text", subtype="calendar",
                                   filename=f"support-{ticket}.ics", params={"method": "PUBLISH"})
        return message

    def new_id(self, ticket):
        return f"<{secrets.token_hex(16)}.{ticket}@{self.domain}>"

    def transient_mail(self, ws, address, template, expires, **fields):
        """A message that must never be stored, such as a confirmation code."""
        fields.setdefault("workspace", title(ws.db))
        subject, body = self.render(template, fields)
        self.transient.append((expires, self.build(address, subject, body, self.new_id(0), now=int(ws.clock()))))

    def flush(self, ws):
        return flush(ws)

    def smtp(self, messages):
        context = ssl.create_default_context()
        # Results stand if the time runs out during QUIT, after the server accepted every message.
        with Deadline(60) as deadline:
            server = Mail(deadline, self.host, self.port, context if self.security == "tls" else None)
            if self.security != "tls":
                server.starttls(context=context)
            try:
                if self.user:
                    server.login(self.user, self.password)
                results = []
                for message in messages:
                    try:
                        server.send_message(message)
                        results.append(None)
                    except (smtplib.SMTPRecipientsRefused, smtplib.SMTPDataError, smtplib.SMTPSenderRefused) as exc:
                        results.append(describe(exc))
                return results
            finally:
                try:
                    server.quit()
                except (OSError, smtplib.SMTPException):
                    server.close()


class Mail(smtplib.SMTP):
    """SMTP that a Deadline watches from the TCP connect on, so the TLS handshake counts as well.
    STARTTLS wraps the same connection. With a context the session starts in TLS, as with SMTP_SSL."""

    def __init__(self, deadline, host, port, context=None):
        self.deadline, self.tls = deadline, context
        super().__init__(host, port, timeout=15)

    def _get_socket(self, host, port, timeout):
        sock = self.deadline.watch(super()._get_socket(host, port, timeout))
        return self.tls.wrap_socket(sock, server_hostname=host) if self.tls else sock


class Mailbox(imaplib.IMAP4_SSL):
    """IMAPS that a Deadline watches from the TCP connect on, so the TLS handshake counts as well."""

    def __init__(self, deadline, host, port, context):
        self.deadline = deadline
        super().__init__(host, port, ssl_context=context, timeout=20)

    def _create_socket(self, timeout):
        sock = self.deadline.watch(imaplib.IMAP4._create_socket(self, timeout))
        return self.ssl_context.wrap_socket(sock, server_hostname=self.host)


class Imap:
    """IMAPS session that reads unseen messages without marking them first."""

    def __init__(self, settings):
        # One limit covers the session until the logout, since polling shares the tick with sending.
        # Up to 50 messages of 256 KiB need room on a slow link.
        self.client, self.deadline = None, Deadline(120)
        try:
            self.client = Mailbox(self.deadline, settings["host"], settings["port"], ssl.create_default_context())
            self.client.login(settings["user"], settings["password"])
            # imaplib passes the name as it is. A quoted string keeps a name with a space one argument.
            status, _ = self.client.select('"' + settings["folder"] + '"')
            if status != "OK":
                raise OSError("Mail folder unavailable")
        except Exception as exc:
            self.close()
            if self.deadline.expired:  # The cut connection surfaces as an EOF or a protocol error.
                raise TimeoutError(LATE) from exc
            raise

    def fetch(self, limit):
        status, data = self.client.uid("SEARCH", None, "UNSEEN")
        if status != "OK":
            raise OSError("Mail search failed")
        found = []
        for uid in data[0].split()[:limit]:
            status, data = self.client.uid("FETCH", uid, "(RFC822.SIZE)")
            size = re.search(rb"RFC822\.SIZE (\d+)", data[0] if isinstance(data[0], bytes) else b"")
            if status != "OK" or not size or int(size[1]) > LARGEST:
                found.append((uid, None))
                continue
            status, data = self.client.uid("FETCH", uid, "(BODY.PEEK[])")
            raw = next((part[1] for part in data if isinstance(part, tuple)), None) if status == "OK" else None
            found.append((uid, raw if raw and len(raw) <= LARGEST else None))
        return found

    def seen(self, uids):
        for uid in uids:
            self.client.uid("STORE", uid, "+FLAGS", "(\\Seen)")

    def close(self):
        for step in (self.client.close, self.client.logout) if self.client else ():
            try:
                step()
            except (OSError, imaplib.IMAP4.error):
                pass
        self.deadline.close()


def describe(exc):
    # Never echo credentials. Server replies and exception names are enough.
    code = getattr(exc, "smtp_code", None)
    return (type(exc).__name__ + (f" {code}" if code else ""))[:120]


def configure(ws, config):
    ws.mailer = Mailer(config) if config.get("FLUX_SMTP_HOST") else None


def enabled(ws):
    mailer = getattr(ws, "mailer", None)
    require(mailer, "Email is not configured for this workspace.", 404)
    return mailer


def title(db):
    row = db.execute("SELECT title FROM settings WHERE id=1").fetchone()
    return row[0] if row else ""


def queue(ws, address, template, fields, ticket=0, calendar_text=None):
    """Store one notification inside the caller's transaction."""
    mailer, db = ws.mailer, ws.db
    now = int(ws.clock())
    fields = dict(fields, workspace=fields.get("workspace") or title(db))
    subject, body = mailer.render(template, fields)
    message_id = mailer.new_id(ticket)
    reference = None
    if ticket:
        root = db.execute("""SELECT message_id FROM mail_threads WHERE ticket=? AND outbound=1
            ORDER BY created,rowid LIMIT 1""", (ticket,)).fetchone()
        reference = root[0] if root else None
        db.execute("INSERT OR IGNORE INTO mail_threads VALUES (?,?,?,1)", (message_id, ticket, now))
    db.execute("""INSERT INTO mail_outbox(created,address,ticket,template,subject,body,calendar,message_id,reference)
        VALUES (?,?,?,?,?,?,?,?,?)""", (now, address, ticket, template, subject, body, calendar_text, message_id, reference))


def notify(ws, address, template, **fields):
    """Queue mail for other features. Does nothing without outgoing mail."""
    if getattr(ws, "mailer", None):
        queue(ws, intake.email_address(address), template, fields, fields.get("ticket", 0))


def flush(ws):
    """Deliver due mail outside the workspace lock. Returns how many left."""
    mailer, db = ws.mailer, ws.db
    with ws.lock, db:
        now = int(ws.clock())
        rows = [dict(r) for r in db.execute("SELECT * FROM mail_outbox WHERE next_try<=? ORDER BY id LIMIT 20", (now,))]
        # Claim them so that a concurrent flush cannot send them twice.
        db.executemany("UPDATE mail_outbox SET next_try=? WHERE id=?", [(now + 600, r["id"]) for r in rows])
        transient = [(expires, message) for expires, message in mailer.transient if expires > now]
        mailer.transient = []
    messages = [mailer.build(r["address"], r["subject"], r["body"], r["message_id"], r["ticket"], r["calendar"],
                             r["reference"], now) for r in rows] + [message for _, message in transient]
    if not messages:
        return 0
    try:
        results = mailer.deliver(messages)
        mailer.error = ""
    except (OSError, smtplib.SMTPException) as exc:
        results = [describe(exc)] * len(messages)
        mailer.error = results[0]
    with ws.lock, db:
        for row, result in zip(rows, results):
            if result is None:
                db.execute("DELETE FROM mail_outbox WHERE id=?", (row["id"],))
            elif row["attempts"] >= 7:
                db.execute("DELETE FROM mail_outbox WHERE id=?", (row["id"],))
                ws.log(0, "mail undeliverable", f'{row["template"]} · ticket {row["ticket"]}')
            else:
                db.execute("UPDATE mail_outbox SET attempts=attempts+1,next_try=? WHERE id=?",
                           (now + min(3600, 60 * 2 ** row["attempts"]), row["id"]))
        for (expires, message), result in zip(transient, results[len(rows):]):
            if result is not None:
                mailer.transient.append((expires, message))
    delivered = sum(result is None for result in results)
    mailer.sent += delivered
    return delivered


def verified(db, uid, members):
    if uid not in members:
        return None
    row = db.execute("SELECT address FROM mail_addresses WHERE uid=? AND verified=1", (uid,)).fetchone()
    return row[0] if row else None


def staff(ws, row, members):
    """The assignee, otherwise administrators responsible for the requester."""
    if row["assigned"] in members:
        return [row["assigned"]]
    author = members.get(row["author"])
    chosen = [n for n, m in members.items() if m["role"] in ("owner", "admin")
              and (not m.get("scope") or (author and ws.oversees(m, author)))]
    return sorted(chosen)[:10]


def event(ws, kind, data):
    mailer = getattr(ws, "mailer", None)
    if not mailer:
        return
    db = ws.db
    if kind == "member" and data["action"] == "revoke":
        db.execute("DELETE FROM mail_addresses WHERE uid=?", (data["id"],))
    if kind != "ticket":
        return
    rid, action, actor = data["id"], data["action"], data.get("actor", 0)
    row = db.execute("""SELECT r.*,COALESCE(c.priority,'Normal') AS priority FROM requests r
        LEFT JOIN case_info c ON c.id=r.id WHERE r.id=?""", (rid,)).fetchone()
    if not row:
        return
    now = int(ws.clock())
    members = ws.members(now)
    external = intake.requester(db, rid) if row["author"] == 0 else None
    if actor:
        author_name = members[actor]["name"] if actor in members else "Support"
    else:
        author_name = external["name"] if external else "Requester"
    fields = dict(workspace=title(db), ticket=rid, subject=row["subject"], priority=row["priority"],
                  author=author_name, token=mailer.token(rid), message=data.get("message", ""),
                  respond="Reply to this email to answer." if mailer.imap else "")
    origin = mailer.origin
    # Actor 0 is either the external requester (web or email) or the system, such as an ITSM update.
    by_requester = (actor and actor == row["author"]) or (
        not actor and external is not None and data.get("channel") in ("web", "email"))

    def requester():
        address = external["email"] if external else verified(db, row["author"], members)
        if not address or by_requester:
            return []
        return [(address, f"{origin}/help" if external else f"{origin}/support")]

    def team(exclude):
        return [(a, f"{origin}/") for a in (verified(db, n, members) for n in staff(ws, row, members) if n != exclude) if a]

    if action == "request":
        targets, template = team(actor), "ticket-created"
    elif action == "reply":
        targets, template = (team(actor) if by_requester else requester()), "ticket-reply"
    elif action in ("take", "assign"):
        targets = [] if row["assigned"] == actor else team(actor)
        template = "ticket-assigned"
    elif action == "schedule":
        times = [t for t, in db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp", (rid,))]
        if not times:
            return
        fields["when"] = ", ".join(time.strftime("%Y-%m-%d %H:%M", time.gmtime(t)) for t in times)
        targets, template = requester() + team(actor), "ticket-scheduled"
        attachment = calendar(origin, mailer.brand, rid, times, now)
    elif action == "close":
        targets, template = requester(), "ticket-closed"
    else:
        return
    for address, link in dict(targets).items():
        values = dict(fields, link=link if origin else "")
        queue(ws, address, template, values, rid, attachment if action == "schedule" else None)


class Text(html.parser.HTMLParser):
    """Visible text of an HTML-only message without quoted history."""

    def __init__(self):
        super().__init__()
        self.parts, self.skip = [], 0

    def handle_starttag(self, tag, attrs):
        if tag in ("script", "style", "blockquote", "head"):
            self.skip += 1
        elif tag in ("br", "p", "div", "li", "tr"):
            self.parts.append("\n")

    def handle_endtag(self, tag):
        if tag in ("script", "style", "blockquote", "head") and self.skip:
            self.skip -= 1

    def handle_data(self, data):
        if not self.skip:
            self.parts.append(data)


def summary(content, attachments):
    lines = []
    for line in content.replace("\r\n", "\n").split("\n"):
        stripped = line.strip()
        if QUOTED.fullmatch(stripped):
            break
        if not stripped.startswith(">"):
            lines.append(stripped)
    value = "".join(c for c in " ".join(" ".join(lines).split()) if c.isprintable())
    note = f" [{attachments} attachment{'s' if attachments != 1 else ''} not imported]" if attachments else ""
    room = 500 - len(note)
    if len(value) > room:
        value = value[:room - 1].rstrip() + "…"
    return (value + note).strip()


def dmarc(message, authserv):
    # Trust only the receiving server's own result, which it must strip from
    # incoming mail. The authserv-id may be followed by a version number.
    for header in message.get_all("Authentication-Results", []):
        server, _, results = str(header).partition(";")
        if server.split()[:1] == [authserv]:
            return bool(re.search(r"\bdmarc=pass\b", results, re.IGNORECASE))
    return False


def parse(mailer, raw):
    """The parts of an incoming message we use, or None to ignore it."""
    message = email.message_from_bytes(raw, policy=email.policy.default)
    if (str(message.get("Auto-Submitted", "no")).strip().lower() not in ("", "no")
            or str(message.get("Precedence", "")).strip().lower() in ("bulk", "list", "junk", "auto_reply")
            or message.get("X-Autoreply") or message.get("X-Autorespond") or message.get("List-Id")):
        return None
    senders = message["From"].addresses if message["From"] else ()
    if len(senders) != 1:
        return None
    try:
        sender = intake.email_address(senders[0].addr_spec)
    except Error:
        return None
    if sender == mailer.sender or (mailer.dmarc and not dmarc(message, mailer.dmarc)):
        return None
    references = " ".join(str(message.get(h, "") or "") for h in ("In-Reply-To", "References"))
    part = message.get_body(preferencelist=("plain", "html"))
    content = ""
    if part:
        try:
            content = part.get_content()
        except (LookupError, ValueError):
            content = ""
        if part.get_content_subtype() == "html":
            reader = Text()
            reader.feed(content)
            content = "".join(reader.parts)
    name = "".join(c for c in " ".join(str(senders[0].display_name or "").split()) if c.isprintable())[:48]
    return dict(sender=sender, name=name or sender.split("@")[0][:48], subject=str(message.get("Subject", "") or ""),
                ids=re.findall(r"<[^<>\s]{1,250}>", references)[:20],
                message_id=(re.findall(r"<[^<>\s]{1,250}>", str(message.get("Message-ID", "") or "")) or [None])[0],
                body=summary(content, sum(1 for _ in message.iter_attachments())))


def topic(subject):
    value = TICKET.sub(" ", subject)
    value = re.sub(r"^(\s*(re|fwd?|aw|sv|wg)\s*:\s*)+", "", value, flags=re.IGNORECASE)
    value = "".join(c for c in " ".join(value.split()) if c.isprintable())
    return (value[:47] + "…" if len(value) > 48 else value) or "Email request"


def thread(ws, mailer, item):
    for found in TICKET.finditer(item["subject"]):
        if hmac.compare_digest(found[2], mailer.mac(int(found[1]))):
            return int(found[1])
    if item["ids"]:
        row = ws.db.execute("SELECT ticket FROM mail_threads WHERE message_id IN (" + ",".join("?" * len(item["ids"]))
                            + ") ORDER BY created LIMIT 1", item["ids"]).fetchone()
        return row[0] if row else None
    return None


def remember(ws, item, rid, now):
    if item["message_id"]:
        ws.db.execute("INSERT OR IGNORE INTO mail_threads VALUES (?,?,?,0)", (item["message_id"], rid, now))


def accept(ws, mailer, item, now, members):
    """Import one parsed message. Runs with the lock held inside a transaction."""
    db = ws.db
    found = db.execute("SELECT uid FROM mail_addresses WHERE address=? AND verified=1", (item["sender"],)).fetchall()
    member = next((members[r[0]] for r in found if r[0] in members), None)
    rid = thread(ws, mailer, item)
    if rid:
        row = db.execute("SELECT * FROM requests WHERE id=?", (rid,)).fetchone()
        if not row or row["closed"]:
            return "closed"
        external = intake.requester(db, rid) if row["author"] == 0 else None
        if member and (member["id"] == row["author"] or (member["role"] in ("owner", "admin") and (
                row["assigned"] == member["id"] or not member.get("scope")
                or (row["author"] in members and ws.oversees(member, members[row["author"]]))))):
            actor = member["id"]
        elif external and external["email"] == item["sender"]:
            actor = 0
        else:
            return "not a participant"
        if not item["body"]:
            return "empty"
        if db.execute("SELECT COUNT(*) FROM replies WHERE ticket=?", (rid,)).fetchone()[0] >= 100:
            return "full"
        db.execute("INSERT INTO replies(ticket,author,stamp,message) VALUES (?,?,?,?)", (rid, actor, now, item["body"]))
        if actor and actor != row["author"] and member["role"] in ("owner", "admin"):
            db.execute("UPDATE case_info SET responded=? WHERE id=? AND responded=0", (now, rid))
        ws.log(actor, "email reply", str(rid))
        remember(ws, item, rid, now)
        ws.emit("ticket", action="reply", id=rid, actor=actor, author=row["author"], assigned=row["assigned"],
                message=item["body"], channel="email")
        return "reply"
    subject = topic(item["subject"])
    if member:
        uid = member["id"]
        if not ws.support_allowed(member) or db.execute(
                "SELECT COUNT(*) FROM requests WHERE author=? AND closed=0", (uid,)).fetchone()[0] >= ws.case_limit:
            return "limit"
        assigned = None
        if ws.automatic:
            candidates = [n for n, m in members.items() if n != uid and m["role"] in ("owner", "admin")
                          and ws.oversees(m, member)]
            workload = dict(db.execute("SELECT assigned,COUNT(*) FROM requests WHERE closed=0 GROUP BY assigned"))
            if candidates:
                assigned = min(candidates, key=lambda n: (workload.get(n, 0), n))
        rid = db.execute("INSERT INTO requests(at,author,subject,assigned) VALUES (?,?,?,?)",
                         (now, uid, subject, assigned)).lastrowid
        db.execute("INSERT INTO case_info(id,priority,appointment) VALUES (?,'Normal',0)", (rid,))
        if item["body"]:
            db.execute("INSERT INTO replies(ticket,author,stamp,message) VALUES (?,?,?,?)", (rid, uid, now, item["body"]))
        ws.log(uid, "request", f"{rid} · Normal · assigned {assigned or 0} · email")
        remember(ws, item, rid, now)
        ws.emit("ticket", action="request", id=rid, actor=uid, author=uid, assigned=assigned,
                message=item["body"], channel="email")
        return "request"
    if getattr(ws, "intake", None):
        rid = intake.create_external(ws, item["sender"], item["name"], subject, item["body"], "Normal", "email", now)
        remember(ws, item, rid, now)
        return "request"
    return "unknown sender"


def receive(ws):
    mailer = ws.mailer
    try:
        session = mailer.connect()
    except (OSError, imaplib.IMAP4.error) as exc:
        mailer.error = "IMAP " + type(exc).__name__
        return []
    outcomes = []
    try:
        fetched = session.fetch(50)
        items = []
        for uid, raw in fetched:
            try:
                item = parse(mailer, raw) if raw else None
            except Exception:  # A malformed message must not block the rest.
                item = None
            if item:
                items.append(item)
        with ws.lock:
            now = int(ws.clock())
            members = ws.members(now)
            for item in items:
                try:
                    with ws.db:
                        outcomes.append(accept(ws, mailer, item, now, members))
                except Error:
                    outcomes.append("rejected")
                except Exception:
                    traceback.print_exc(file=sys.stderr)
                    outcomes.append("failed")
        session.seen([uid for uid, _ in fetched])
        mailer.received += sum(o in ("reply", "request") for o in outcomes)
    finally:
        session.close()
    return outcomes


def tick(ws):
    mailer = getattr(ws, "mailer", None)
    if not mailer:
        return
    flush(ws)
    if mailer.imap:
        receive(ws)
    with ws.lock, ws.db:
        ws.db.execute("DELETE FROM mail_threads WHERE created<?", (int(ws.clock()) - 180 * 86400,))


def code_digest(mailer, uid, address, code):
    return hmac.new(mailer.codes_key, f"{uid}:{address}:{code}".encode(), "sha256").hexdigest()


def failure(message, status):
    def report():
        raise Error(message, status)
    return report


def address(ctx):
    mailer = enabled(ctx.ws)
    value = ctx.body.get("address")
    if value in ("", None):
        ctx.db.execute("DELETE FROM mail_addresses WHERE uid=?", (ctx.uid,))
        ctx.log("email address removed", str(ctx.uid))
        return {"address": "", "verified": False}
    target = intake.email_address(value)
    sent = [t for t in mailer.recent.get(ctx.uid, []) if t > ctx.now - 3600]
    require(not sent or sent[-1] <= ctx.now - 60, "Wait a minute before asking for another code.", 429)
    require(len(sent) < 5, "Too many codes. Try again later.", 429)
    code = f"{secrets.randbelow(1000000):06d}"
    ctx.db.execute("""INSERT OR REPLACE INTO mail_addresses(uid,address,verified,code,expires,attempts)
        VALUES (?,?,0,?,?,0)""", (ctx.uid, target, code_digest(mailer, ctx.uid, target, code), ctx.now + 900))
    mailer.recent[ctx.uid] = sent + [ctx.now]
    mailer.transient_mail(ctx.ws, target, "verify-address", ctx.now + 900, code=code)
    ctx.log("email address added", str(ctx.uid))

    def send():
        flush(ctx.ws)
        return {"address": target, "verified": False}
    return send


def confirm(ctx):
    mailer = enabled(ctx.ws)
    code = ctx.body.get("code")
    require(isinstance(code, str) and re.fullmatch(r"[0-9]{6}", code), "Enter the six-digit code.", 400)
    row = ctx.db.execute("SELECT * FROM mail_addresses WHERE uid=?", (ctx.uid,)).fetchone()
    require(row and not row["verified"] and row["expires"] > ctx.now, "Request a new code.", 410)
    require(row["attempts"] < 5, "Too many attempts. Request a new code.", 429)
    if not hmac.compare_digest(row["code"], code_digest(mailer, ctx.uid, row["address"], code)):
        ctx.db.execute("UPDATE mail_addresses SET attempts=attempts+1 WHERE uid=?", (ctx.uid,))
        return failure("Check the code and try again.", 403)
    taken = ctx.db.execute("SELECT uid FROM mail_addresses WHERE address=? AND verified=1 AND uid!=?",
                           (row["address"], ctx.uid)).fetchall()
    require(not any(uid in ctx.members for uid, in taken), "Another member uses this address.", 409)
    ctx.db.execute("UPDATE mail_addresses SET verified=1,code=NULL,expires=0,attempts=0 WHERE uid=?", (ctx.uid,))
    ctx.log("email address verified", str(ctx.uid))
    return {"address": row["address"], "verified": True}


def status(ctx):
    ctx.require_admin(workspace=True)
    mailer = getattr(ctx.ws, "mailer", None)
    if not mailer:
        return {"configured": False}
    queued, failing = ctx.db.execute("SELECT COUNT(*),SUM(attempts>0) FROM mail_outbox").fetchone()
    return dict(configured=True, host=mailer.host, port=mailer.port, security=mailer.security, sender=mailer.sender,
                intake=bool(mailer.imap), dmarc=bool(mailer.dmarc), queue=queued, failing=failing or 0,
                sent=mailer.sent, received=mailer.received, lastError=mailer.error,
                templates=sorted(mailer.templates), links=bool(mailer.origin))


def test(ctx):
    ctx.require_admin(workspace=True)
    mailer = enabled(ctx.ws)
    target = intake.email_address(ctx.body.get("address"))
    subject, body = mailer.render("test", {"workspace": title(ctx.db)})
    message = mailer.build(target, subject, body, mailer.new_id(0), now=ctx.now)
    ctx.log("mail test", "requested")

    def send():
        try:
            result = mailer.deliver([message])[0]
        except (OSError, smtplib.SMTPException) as exc:
            result = describe(exc)
        require(result is None, "Mail delivery failed: " + str(result), 502)
        return {"sent": True}
    return send


def preview(ctx):
    ctx.require_admin()
    mailer = enabled(ctx.ws)
    name = ctx.body.get("template")
    require(isinstance(name, str) and name in TEMPLATES, "Unknown template.", 404)
    subject, body = mailer.render(name, dict(SAMPLE, workspace=title(ctx.db) or SAMPLE["workspace"]))
    return {"subject": subject, "body": body, "custom": name in mailer.templates}


def directory(ctx):
    mailer = getattr(ctx.ws, "mailer", None)
    if not mailer:
        return None
    row = ctx.db.execute("SELECT address,verified FROM mail_addresses WHERE uid=?", (ctx.uid,)).fetchone()
    return {"address": row[0] if row else "", "verified": bool(row and row[1]), "intake": bool(mailer.imap)}


ACTIONS = {"mail-address": address, "mail-verify": confirm, "mail-status": status, "mail-test": test,
           "mail-preview": preview}
