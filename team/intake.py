"""Public support requests and an embeddable help widget without workspace accounts.

A request from someone without a workspace identity becomes an ordinary ticket
with author 0, so administrators answer it in the usual queue. The requester
gets a bearer that reads and answers only that ticket. The database keeps its
SHA-256 digest. Routes take the workspace lock themselves and never contact
other services while holding it.
"""
import collections
import hashlib
import hmac
import re
import secrets
from pathlib import Path
from urllib.parse import parse_qs

if __package__:
    from .identity import Error, https, require
    from .operations import integer, text
    from .extensions import read_json, respond
else:
    from identity import Error, https, require
    from operations import integer, text
    from extensions import read_json, respond

EMAIL = re.compile(r"[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]{1,64}@[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"
                   r"(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)+")
TOKEN = re.compile(r"[\w-]{43}", re.ASCII)
# Anonymous requests cannot claim the 15-minute Urgent target.
PRIORITIES = ("Normal", "High", "Low")
CSP = ("default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self'; font-src 'self'; "
       "frame-ancestors {}; base-uri 'none'; form-action 'none'")
# Requests per client address and window in seconds. "*" counts every client.
RATES = {"challenge": (30, 60), "request": (5, 3600), "all": (100, 3600), "confirm": (10, 600),
         "thread": (60, 60), "reply": (20, 600), "survey": (5, 600)}


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS requesters(id INTEGER PRIMARY KEY, email TEXT UNIQUE, name TEXT, created INTEGER);
        CREATE TABLE IF NOT EXISTS request_origin(ticket INTEGER PRIMARY KEY, requester INTEGER, channel TEXT,
            token TEXT, comment TEXT);
        CREATE INDEX IF NOT EXISTS origin_by_requester ON request_origin(requester);
        CREATE TABLE IF NOT EXISTS pending_requests(id INTEGER PRIMARY KEY, created INTEGER, email TEXT, name TEXT,
            subject TEXT, message TEXT, priority TEXT, token TEXT, code TEXT, attempts INTEGER DEFAULT 0);
    """)


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def email_address(value):
    require(isinstance(value, str) and len(value.strip()) <= 254 and EMAIL.fullmatch(value.strip()),
            "Enter a valid email address.", 400)
    return value.strip().lower()


class Public:
    def __init__(self, config):
        self.origins = []
        for item in config.get("FLUX_WIDGET_ORIGINS", "").split(","):
            if item.strip():
                origin = item.strip().rstrip("/")
                require(https(origin, True), "Use HTTPS origins without paths in FLUX_WIDGET_ORIGINS.")
                self.origins.append(origin)
        require(len(self.origins) <= 20, "Use at most 20 widget origins.")
        self.verify = config.get("FLUX_PUBLIC_VERIFY", "0") == "1"
        self.bits = int(config.get("FLUX_PUBLIC_WORK", "16"))
        require(12 <= self.bits <= 24, "FLUX_PUBLIC_WORK must be 12 to 24 bits.")
        self.challenges = {}
        self.hits = collections.defaultdict(collections.deque)


def configure(ws, config):
    ws.intake = None
    if config.get("FLUX_PUBLIC_SUPPORT", "0") != "1":
        return
    state = Public(config)
    # Codes leave through outgoing mail, which must be configured first.
    require(not state.verify or getattr(ws, "mailer", None), "FLUX_PUBLIC_VERIFY needs outgoing email.")
    ws.intake = state


def throttle(state, bucket, client, now):
    count, window = RATES[bucket]
    hits = state.hits[(bucket, client)]
    while hits and hits[0] <= now - window:
        hits.popleft()
    require(len(hits) < count, "Too many requests. Try again later.", 429)
    hits.append(now)
    if len(state.hits) > 20000:
        for key in [k for k, v in state.hits.items() if not v or v[-1] <= now - 3600]:
            del state.hits[key]
        require(len(state.hits) <= 20000, "Support is busy. Try again later.", 429)


def solved(state, challenge, nonce, now):
    require(isinstance(challenge, str) and isinstance(nonce, str) and 0 < len(nonce) <= 64
            and nonce.isascii() and nonce.isprintable(), "Invalid proof of work.", 400)
    # One use only, even when the proof is wrong.
    expires = state.challenges.pop(challenge, 0)
    require(expires > now, "The form expired. Send it again.", 400)
    value = int.from_bytes(hashlib.sha256(f"{challenge}:{nonce}".encode()).digest(), "big")
    require(value >> (256 - state.bits) == 0, "Invalid proof of work.", 400)


def requester_id(db, email, name, now):
    row = db.execute("SELECT id FROM requesters WHERE email=?", (email,)).fetchone()
    if row:
        db.execute("UPDATE requesters SET name=? WHERE id=?", (name, row[0]))
        return row[0]
    return db.execute("INSERT INTO requesters(email,name,created) VALUES (?,?,?)", (email, name, now)).lastrowid


def open_cases(db, email):
    return db.execute("""SELECT COUNT(*) FROM request_origin o JOIN requesters q ON q.id=o.requester
        JOIN requests r ON r.id=o.ticket WHERE q.email=? AND r.closed=0""", (email,)).fetchone()[0]


def create_external(ws, requester_email, name, subject, message, priority, channel, now, token=None):
    """Open a ticket for someone without a workspace identity. Call with the
    workspace lock held inside a transaction. token is the bearer's digest."""
    db = ws.db
    email = email_address(requester_email)
    name, subject = text(name, 48), text(subject)
    require(priority in ("Urgent", *PRIORITIES), "Invalid priority.", 400)
    require(open_cases(db, email) < ws.case_limit, "Close an open request first.", 409)
    assigned = None
    if ws.automatic:
        # Public tickets belong to no department, so prefer workspace administrators.
        staff = [n for n, m in ws.members(now).items() if m["role"] in ("owner", "admin") and not m.get("scope")]
        workload = dict(db.execute("SELECT assigned,COUNT(*) FROM requests WHERE closed=0 GROUP BY assigned"))
        if staff:
            assigned = min(staff, key=lambda n: (workload.get(n, 0), n))
    rid = db.execute("INSERT INTO requests(at,author,subject,assigned) VALUES (?,0,?,?)",
                     (now, subject, assigned)).lastrowid
    db.execute("INSERT INTO case_info(id,priority,appointment) VALUES (?,?,0)", (rid, priority))
    if message:
        db.execute("INSERT INTO replies(ticket,author,stamp,message) VALUES (?,0,?,?)", (rid, now, text(message, 500)))
    db.execute("INSERT INTO request_origin(ticket,requester,channel,token) VALUES (?,?,?,?)",
               (rid, requester_id(db, email, name, now), channel, token))
    ws.log(0, "public request", f"{rid} · {priority} · {channel} · assigned {assigned or 0}")
    ws.emit("ticket", action="request", id=rid, actor=0, author=0, assigned=assigned,
            message=message or "", channel=channel)
    return rid


def requester(db, ticket):
    """Name, email and channel of an external ticket, or None for member tickets."""
    row = db.execute("""SELECT q.name,q.email,o.channel FROM request_origin o JOIN requesters q ON q.id=o.requester
        WHERE o.ticket=?""", (ticket,)).fetchone()
    return dict(row) if row else None


def public(handler):
    def route(ws, env):
        state = getattr(ws, "intake", None)
        require(state, "Not found.", 404)
        return handler(ws, state, env)
    return route


def client(env):
    return env.get("REMOTE_ADDR", "") or "unknown"


def asset(name):
    try:
        return Path(__file__).with_name(name).read_bytes()
    except OSError as exc:
        raise Error("Support page missing.", 404) from exc


@public
def page(ws, state, env):
    embed = parse_qs(env.get("QUERY_STRING", ""), max_num_fields=4).get("embed") == ["1"]
    ancestors = " ".join(state.origins) if embed and state.origins else "'none'"
    return 200, [("Content-Type", "text/html; charset=utf-8"),
                 ("Content-Security-Policy", CSP.format(ancestors))], asset("help.html")


@public
def widget(ws, state, env):
    require(state.origins, "Not found.", 404)
    return 200, [("Content-Type", "text/javascript; charset=utf-8"),
                 ("Cross-Origin-Resource-Policy", "cross-origin")], asset("widget.js")


@public
def challenge(ws, state, env):
    with ws.lock:
        now = int(ws.clock())
        throttle(state, "challenge", client(env), now)
        for key in [k for k, v in state.challenges.items() if v <= now]:
            del state.challenges[key]
        require(len(state.challenges) < 10000, "Support is busy. Try again later.", 429)
        value = secrets.token_urlsafe(16)
        state.challenges[value] = now + 600
    return respond(200, {"challenge": value, "bits": state.bits, "expires": now + 600})


def code_digest(token, code):
    # Only the requester holds the bearer, so the stored value reveals nothing.
    return digest(f"{token}:{code}")


@public
def request(ws, state, env):
    body = read_json(env, 4096)
    name, subject = text(body.get("name"), 48), text(body.get("subject"))
    email, message = email_address(body.get("email")), text(body.get("message"), 500)
    priority = body.get("priority", "Normal")
    require(priority in PRIORITIES, "Invalid priority.", 400)
    require(body.get("website", "") == "", "Invalid request.", 400)
    token = secrets.token_urlsafe(32)
    with ws.lock, ws.db:
        now = int(ws.clock())
        # The puzzle comes first, so requests without a solution cannot use up the limits of others.
        solved(state, body.get("challenge"), body.get("nonce"), now)
        throttle(state, "request", client(env), now)
        throttle(state, "all", "*", now)
        if not state.verify:
            rid = create_external(ws, email, name, subject, message, priority, "web", now, digest(token))
            return respond(200, {"ticket": rid, "token": token})
        waiting = ws.db.execute("SELECT COUNT(*) FROM pending_requests WHERE email=? AND created>?",
                                (email, now - 900)).fetchone()[0]
        require(open_cases(ws.db, email) + waiting < ws.case_limit, "Close an open request first.", 409)
        code = f"{secrets.randbelow(1000000):06d}"
        pid = ws.db.execute("""INSERT INTO pending_requests(created,email,name,subject,message,priority,token,code)
            VALUES (?,?,?,?,?,?,?,?)""", (now, email, name, subject, message, priority, digest(token),
                                         code_digest(token, code))).lastrowid
        ws.mailer.transient_mail(ws, email, "public-verify", now + 900, code=code, subject=subject)
        ws.log(0, "public request pending", str(pid))
    ws.mailer.flush(ws)
    return respond(200, {"pending": pid, "token": token})


@public
def confirm(ws, state, env):
    body = read_json(env, 4096)
    pid, token, code = integer(body.get("pending")), body.get("token"), body.get("code")
    require(isinstance(token, str) and TOKEN.fullmatch(token) and isinstance(code, str)
            and re.fullmatch(r"[0-9]{6}", code), "Enter the six-digit code.", 400)
    failed = False
    with ws.lock, ws.db:
        now = int(ws.clock())
        throttle(state, "confirm", client(env), now)
        row = ws.db.execute("SELECT * FROM pending_requests WHERE id=?", (pid,)).fetchone()
        require(row and row["created"] > now - 900 and hmac.compare_digest(row["token"], digest(token)),
                "This request expired. Send it again.", 410)
        require(row["attempts"] < 5, "Too many attempts. Send the request again.", 429)
        if hmac.compare_digest(row["code"], code_digest(token, code)):
            rid = create_external(ws, row["email"], row["name"], row["subject"], row["message"], row["priority"],
                                  "web", now, row["token"])
            ws.db.execute("DELETE FROM pending_requests WHERE id=?", (pid,))
        else:
            # Commit the failed attempt before reporting it.
            ws.db.execute("UPDATE pending_requests SET attempts=attempts+1 WHERE id=?", (pid,))
            failed = True
    require(not failed, "Check the code and try again.", 403)
    return respond(200, {"ticket": rid})


def authorized(ws, body):
    rid, token = integer(body.get("ticket")), body.get("token")
    row = ws.db.execute("""SELECT r.*,COALESCE(c.priority,'Normal') AS priority,COALESCE(c.rating,0) AS rating,
        o.token AS bearer FROM requests r JOIN request_origin o ON o.ticket=r.id LEFT JOIN case_info c ON c.id=r.id
        WHERE r.id=? AND r.author=0""", (rid,)).fetchone()
    require(row and isinstance(token, str) and TOKEN.fullmatch(token) and row["bearer"]
            and hmac.compare_digest(row["bearer"], digest(token)), "This link is invalid or expired.", 403)
    return row


@public
def thread(ws, state, env):
    body = read_json(env, 4096)
    with ws.lock, ws.db:
        throttle(state, "thread", client(env), int(ws.clock()))
        row = authorized(ws, body)
        replies = [dict(staff=bool(r["author"]), name=r["name"] if r["author"] else "You", stamp=r["stamp"],
                        message=r["message"]) for r in ws.db.execute(
            """SELECT r.author,r.stamp,r.message,COALESCE(m.name,'Support') AS name FROM replies r
               LEFT JOIN members m ON m.id=r.author WHERE r.ticket=? ORDER BY r.id LIMIT 100""", (row["id"],))]
        bookings = [t for t, in ws.db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp", (row["id"],))]
    return respond(200, dict(ticket=row["id"], subject=row["subject"], priority=row["priority"], opened=row["at"],
                             closed=bool(row["closed"]), rated=bool(row["rating"]), bookings=bookings, replies=replies))


@public
def reply(ws, state, env):
    body = read_json(env, 4096)
    message = text(body.get("message"), 500)
    with ws.lock, ws.db:
        now = int(ws.clock())
        throttle(state, "reply", client(env), now)
        row = authorized(ws, body)
        require(not row["closed"], "Request closed.", 409)
        require(ws.db.execute("SELECT COUNT(*) FROM replies WHERE ticket=?", (row["id"],)).fetchone()[0] < 100,
                "Conversation limit reached.", 409)
        ws.db.execute("INSERT INTO replies(ticket,author,stamp,message) VALUES (?,0,?,?)", (row["id"], now, message))
        ws.log(0, "public reply", str(row["id"]))
        ws.emit("ticket", action="reply", id=row["id"], actor=0, author=0, assigned=row["assigned"],
                message=message, channel="web")
    return respond(200, {})


@public
def survey(ws, state, env):
    body = read_json(env, 4096)
    rating = integer(body.get("rating"), 1, 5)
    comment = text(body["comment"], 500) if body.get("comment") else ""
    with ws.lock, ws.db:
        now = int(ws.clock())
        throttle(state, "survey", client(env), now)
        row = authorized(ws, body)
        require(row["closed"], "Rate the request after it is resolved.", 409)
        ws.db.execute("INSERT OR IGNORE INTO case_info(id,priority,appointment) VALUES (?,'Normal',0)", (row["id"],))
        require(ws.db.execute("UPDATE case_info SET rating=? WHERE id=? AND rating=0", (rating, row["id"])).rowcount,
                "Already rated.", 409)
        ws.db.execute("UPDATE request_origin SET comment=? WHERE ticket=?", (comment or None, row["id"]))
        ws.log(0, "public survey", f"{row['id']} · {rating}/5")
        ws.emit("ticket", action="survey", id=row["id"], actor=0, author=0, assigned=row["assigned"])
    return respond(200, {})


def requesters(ctx):
    ctx.require_admin()
    tickets = ctx.body.get("tickets")
    require(isinstance(tickets, list) and len(tickets) <= 100 and all(type(t) is int for t in tickets),
            "Send up to 100 ticket numbers.", 400)
    found = {}
    for rid in set(tickets):
        row = ctx.db.execute("SELECT assigned FROM requests WHERE id=? AND author=0", (rid,)).fetchone()
        who = requester(ctx.db, rid) if row else None
        if who and (ctx.workspace_admin or row["assigned"] == ctx.uid):
            survey = ctx.db.execute("SELECT comment FROM request_origin WHERE ticket=?", (rid,)).fetchone()[0]
            found[str(rid)] = dict(who, comment=survey or "")
    return {"requesters": found}


def directory(ctx):
    state = getattr(ctx.ws, "intake", None)
    if state and ctx.admin:
        return {"public": True, "verify": state.verify, "widget": bool(state.origins)}
    return None


def tick(ws):
    if getattr(ws, "intake", None) is None:
        return
    with ws.lock, ws.db:
        now = int(ws.clock())
        ws.db.execute("DELETE FROM pending_requests WHERE created<=?", (now - 900,))
        for key in [k for k, v in ws.intake.challenges.items() if v <= now]:
            del ws.intake.challenges[key]


ACTIONS = {"intake-requesters": requesters}
ROUTES = {("GET", "/help"): page, ("GET", "/widget.js"): widget, ("GET", "/public/v1/challenge"): challenge,
          ("POST", "/public/v1/request"): request, ("POST", "/public/v1/confirm"): confirm,
          ("POST", "/public/v1/thread"): thread, ("POST", "/public/v1/reply"): reply,
          ("POST", "/public/v1/survey"): survey}
ASSETS = {"/help.js": ("help.js", "text/javascript"), "/help.css": ("help.css", "text/css")}
