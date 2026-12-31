"""Unattended support for computers whose signed-in person opted them in.

Off until a workspace administrator turns it on with unattended-policy. The
person signed in on a computer opts it in there and chooses the groups, and
optionally the members of those groups, that may connect and whether they may
use the keyboard and mouse or record. The computer keeps that list and checks the
person named in every lease against it, so the copy reported here cannot widen it.
The copy lets members find the computer, narrows requests and is audited.

A member asks with unattended-connect. The computer polls with unattended-poll
and answers with an ordinary publish that names the request. The member waits
with unattended-status and claims the share as usual. Claim, approval, leases,
team hours, duration, idle limits, step-up and admission rules are those of
every team share. Online computers and requests live in memory, like
invitations, and end with the process.
"""
import json
import re
import secrets
import time

if __package__:
    from .identity import require
    from .operations import integer
else:
    from identity import require
    from operations import integer

INSTALLATION = re.compile(r"[0-9a-f]{32}")
REQUEST = re.compile(r"[0-9a-f]{16}")
LABEL = re.compile(r"[\w .@()+-]{1,48}")
CHAT, CLIPBOARD, FILES, BOARD, RECORD, CONTROL = 1, 2, 4, 8, 16, 32
# What an enrolled computer may ask for with its own key, see enroll_action.
COMPUTER = ("unattended-poll", "unattended-refuse", "approve", "lease", "end", "logout")
HOSTS = ("owner", "admin", "member")      # Roles that may share their own computer.
ONLINE, WAIT, REFUSED, TTL = 15, 60, 30, 120  # Seconds a poll counts, a request waits, a refusal shows, an answer lasts.
GROUPS, NAMED, COMPUTERS, ASKS = 32, 64, 20, 6


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS unattended_state(name TEXT PRIMARY KEY, value TEXT);
        CREATE TABLE IF NOT EXISTS unattended_hosts(id INTEGER PRIMARY KEY, owner INTEGER, installation TEXT,
            name TEXT, groups TEXT, members TEXT, control INTEGER, since INTEGER, UNIQUE(owner,installation));
    """)
    # Its owner's own sign-ins, and what else a visit may use. Computers from before allowed none of it.
    known = {r[1] for r in db.execute("PRAGMA table_info(unattended_hosts)")}
    for name in ("own", "clipboard", "files", "recording"):
        if name not in known:
            db.execute(f"ALTER TABLE unattended_hosts ADD COLUMN {name} INTEGER NOT NULL DEFAULT 0")


class State:
    def __init__(self):
        self.online, self.requests, self.asked = {}, {}, {}


def configure(ws, config):
    ws.unattended = State()


def load_policy(db):
    row = db.execute("SELECT value FROM unattended_state WHERE name='policy'").fetchone()
    policy = dict(enabled=False, mfa=False)
    if row:
        policy.update(json.loads(row[0]))
    return policy


def active(db):
    policy = load_policy(db)
    require(policy["enabled"], "Unattended support is off in this workspace.", 404)
    return policy


def installation(body):
    value = body.get("installation")
    require(isinstance(value, str) and INSTALLATION.fullmatch(value), "Invalid installation.", 400)
    return value


def request_id(body):
    value = body.get("id")
    require(isinstance(value, str) and REQUEST.fullmatch(value), "Invalid request.", 400)
    return value


def groups_of(values, least=1):
    require(isinstance(values, list) and least <= len(values) <= GROUPS, "Choose 1 to 32 groups.", 400)
    found = []
    for value in values:
        require(isinstance(value, str) and LABEL.fullmatch(value) and value.strip() == value, "Invalid group.", 400)
        if value not in found:
            found.append(value)
    return found


def people(values):
    require(isinstance(values, list) and len(values) <= NAMED, "Name up to 64 members.", 400)
    return sorted({integer(value) for value in values})


def admits(groups, named, member):
    """The member's own group, not its parents: a parent added on the server
    must not reach a computer whose person chose a group below it."""
    return member["team"] in groups and (not named or member["id"] in named)


def welcome(row, member):
    """Whether this computer lets that person in: its owner, if they said so, or someone on its list."""
    return bool(row["own"]) if member["id"] == row["owner"] else admits(*listing(row), member)


def permits(row):
    return (CONTROL if row["control"] else 0) | (CLIPBOARD if row["clipboard"] else 0) | (FILES if row["files"] else 0)


def may(action, body):
    """Whether an enrolled computer may do that: answer a request, or take itself out."""
    return (action in COMPUTER or (action == "publish" and "unattended" in body)
            or (action == "unattended-report" and body.get("enabled") is False))


def drop_computer(ws, uid, place):
    for key in [k for k, installed in ws.computers.items() if installed == place and ws.sessions.get(k, (0,))[0] == uid]:
        ws.drop_login(key, uid)


def listing(row):
    return json.loads(row["groups"]), json.loads(row["members"])


def end(ws, actor, reason, match):
    """Withdraws the requests that match and ends the visits answering them."""
    for rid, r in list(ws.unattended.requests.items()):
        if match(r):
            if r["sid"] in ws.active:
                ws.remove(r["sid"], actor, reason)
            ws.unattended.requests.pop(rid, None)


def prune(ws, now):
    state = ws.unattended
    for rid, r in list(state.requests.items()):
        # A request that became a share lasts as long as the share and its lease rules.
        if r["sid"] not in ws.active and (r["sid"] or r["until"] <= now):
            del state.requests[rid]
    for key in [k for k, until in state.online.items() if until <= now]:
        del state.online[key]
    for uid in [u for u, times in state.asked.items() if not times or times[-1] <= now - 60]:
        del state.asked[uid]


def policy_action(ctx):
    ctx.require_admin()
    body = ctx.body
    if body:
        ctx.require_admin(workspace=True)
        require(set(body) == {"enabled", "mfa"} and type(body["enabled"]) is bool and type(body["mfa"]) is bool,
                "Send enabled and mfa as true or false.", 400)
        policy = dict(enabled=body["enabled"], mfa=body["mfa"])
        if policy != load_policy(ctx.db):
            ctx.db.execute("INSERT OR REPLACE INTO unattended_state VALUES ('policy',?)", (json.dumps(policy),))
            # Visits never continue under rules they did not start with.
            end(ctx.ws, ctx.uid, "policy change", lambda r: True)
            ctx.log("unattended policy", ("on" if policy["enabled"] else "off")
                    + (" · authenticator required" if policy["mfa"] else ""))
    return load_policy(ctx.db)


def report_action(ctx):
    body, db, state = ctx.body, ctx.db, ctx.ws.unattended
    place, switch = installation(body), body.get("enabled")
    require(type(switch) is bool, "Invalid report.", 400)
    require(ctx.ws.computers.get(ctx.key, place) == place, "This key belongs to another computer.")
    row = db.execute("SELECT * FROM unattended_hosts WHERE owner=? AND installation=?", (ctx.uid, place)).fetchone()
    if not switch:
        # Turning it off always works, also when the workspace policy is off.
        require(set(body) == {"installation", "enabled"}, "Invalid report.", 400)
        if row:
            state.online.pop(row["id"], None)
            end(ctx.ws, ctx.uid, "turned off on the computer", lambda r: r["computer"] == row["id"])
            db.execute("DELETE FROM unattended_hosts WHERE id=?", (row["id"],))
            ctx.log("unattended opt-out", row["name"])
        drop_computer(ctx.ws, ctx.uid, place)
        return {"enabled": False}
    active(db)
    more = {"own", "clipboard", "files", "recording"}
    require(set(body) - more == {"installation", "enabled", "name", "groups", "members", "control"}
            and all(type(body.get(name, False)) is bool for name in more), "Invalid report.", 400)
    own, clipboard, files, recording = (body.get(name, False) for name in ("own", "clipboard", "files", "recording"))
    require(ctx.me["role"] in HOSTS, "Your role cannot share this computer.")
    name, control = body["name"], body["control"]
    require(isinstance(name, str) and LABEL.fullmatch(name) and name.strip() == name, "Invalid computer name.", 400)
    require(type(control) is bool, "Invalid report.", 400)
    groups, named = groups_of(body["groups"], 0 if own else 1), people(body["members"])
    if not row:
        require(db.execute("SELECT COUNT(*) FROM unattended_hosts WHERE owner=?", (ctx.uid,)).fetchone()[0] < COMPUTERS,
                "Turn off unattended support on another computer first.", 409)
        require(db.execute("SELECT COUNT(*) FROM unattended_hosts").fetchone()[0] < ctx.ws.endpoints,
                "Workspace device limit reached.", 409)
    columns = ("name", "groups", "members", "control", "own", "clipboard", "files", "recording")
    values = (name, json.dumps(groups), json.dumps(named), int(control), int(own), int(clipboard and control), int(files and control),
              int(recording))
    if not row or tuple(row[c] for c in columns) != values:
        db.execute("""INSERT INTO unattended_hosts(owner,installation,name,groups,members,control,own,clipboard,files,recording,since)
            VALUES (?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(owner,installation) DO UPDATE SET name=excluded.name,
            groups=excluded.groups,members=excluded.members,control=excluded.control,own=excluded.own,
            clipboard=excluded.clipboard,files=excluded.files,recording=excluded.recording""", (ctx.uid, place, *values, ctx.now))
        ctx.log("unattended opt-in", name + (f" · groups {', '.join(groups)}" if groups else "")
                + (f" · members {', '.join(map(str, named))}" if named else "") + (" · its owner" if own else "")
                + (" · control" if control else " · view only")
                + "".join(f" · {word}" for word, on in (("clipboard", clipboard), ("files", files)) if on and control)
                + (" · recording" if recording else ""))
        if row:
            # A narrower list ends what it no longer covers, as the computer does.
            # Recording alone the computer takes back within the visit.
            now = db.execute("SELECT * FROM unattended_hosts WHERE id=?", (row["id"],)).fetchone()
            end(ctx.ws, ctx.uid, "computer list changed", lambda r: r["computer"] == row["id"] and (
                r["viewer"] not in ctx.members or not welcome(now, ctx.members[r["viewer"]])
                or ctx.ws.active.get(r["sid"], {}).get("flags", 0) & (CONTROL | CLIPBOARD | FILES) & ~permits(now)))
    computer = db.execute("SELECT id FROM unattended_hosts WHERE owner=? AND installation=?", (ctx.uid, place)).fetchone()
    state.online[computer["id"]] = ctx.now + ONLINE
    return {"enabled": True, "computer": computer["id"],
            "enrolled": any(k for k, installed in ctx.ws.computers.items() if installed == place and ctx.ws.sessions[k][0] == ctx.uid)}


def enroll_action(ctx):
    """A key for this computer alone, so that it is there after a restart when
    nobody has signed in. Its owner ends it with unattended-report, with a new
    team key or in the list of sign-ins, and an administrator by removing them."""
    require(set(ctx.body) == {"installation"}, "Invalid enrollment.", 400)
    row = own_computer(ctx)
    drop_computer(ctx.ws, ctx.uid, row["installation"])
    key = ctx.ws.add_login(ctx.uid, ctx.now, ctx.now + 3155760000, ctx.ws.login_certs.get(ctx.key), row["installation"])
    ctx.log("unattended enrolled", row["name"])
    return {"key": key}


def own_computer(ctx):
    place = installation(ctx.body)
    require(ctx.ws.computers.get(ctx.key, place) == place, "This key belongs to another computer.")
    active(ctx.db)
    row = ctx.db.execute("SELECT * FROM unattended_hosts WHERE owner=? AND installation=?", (ctx.uid, place)).fetchone()
    require(row and ctx.me["role"] in HOSTS, "Unattended support is off for this computer.", 410)
    return row


def plain(name):
    """FluxDesk up to 1.0.2 on the computer passes over a request from a name with an apostrophe."""
    return re.sub("['\u2019]", " ", name).strip() or "-"


def poll_action(ctx):
    require(set(ctx.body) == {"installation"}, "Invalid poll.", 400)
    row = own_computer(ctx)
    state = ctx.ws.unattended
    prune(ctx.ws, ctx.now)
    state.online[row["id"]] = ctx.now + ONLINE
    # Requests carry the name and group from when they were made. The lease names the
    # person again when the share starts, and the computer checks both.
    waiting = [(rid, r) for rid, r in state.requests.items() if r["computer"] == row["id"] and r["state"] == "waiting"]
    answer = {"requests": [dict(id=rid, viewer=r["viewer"], name=plain(r["name"]), team=r["team"], control=r["control"]) for rid, r in waiting]}
    if ctx.key in ctx.ws.computers:
        # Nobody there can look anything up, so it gets all that a share needs.
        answer["policy"] = ctx.rules
        for item, (rid, r) in zip(answer["requests"], waiting):
            item["flags"] = granted(row, r) & ctx.rules["allow"] & ctx.me["allow"] & r["allow"]
    return answer


def granted(row, request):
    return CHAT | BOARD | (RECORD if row["recording"] else 0) | (permits(row) if request["control"] else 0)


def refuse_action(ctx):
    require(set(ctx.body) == {"id", "installation"}, "Invalid request.", 400)
    rid = request_id(ctx.body)
    row = own_computer(ctx)
    r = ctx.ws.unattended.requests.get(rid)
    require(r and r["computer"] == row["id"] and r["state"] == "waiting", "Request ended.", 410)
    r.update(state="refused", until=ctx.now + REFUSED)
    ctx.log("unattended refused", f"{rid} · {row['name']} · viewer {r['viewer']}")
    return {}


def connect_action(ctx):
    body, state, me = ctx.body, ctx.ws.unattended, ctx.me
    require(set(body) == {"computer", "control"} and type(body["control"]) is bool, "Invalid request.", 400)
    computer = integer(body["computer"])
    policy = active(ctx.db)
    require(ctx.rules["start"] <= time.gmtime(ctx.now).tm_hour < ctx.rules["end"], "Outside team access hours.")
    row = ctx.db.execute("SELECT * FROM unattended_hosts WHERE id=?", (computer,)).fetchone()
    owner = ctx.members.get(row["owner"]) if row else None
    require(owner and owner["role"] in HOSTS and me["role"] != "guest" and (row["own"] if owner["id"] == ctx.uid else ctx.ws.visible(owner, me)),
            "Computer not found.", 404)
    require(welcome(row, me), "This computer does not allow unattended support from you.")
    require(not body["control"] or (row["control"] and ctx.rules["allow"] & me["allow"] & owner["allow"] & CONTROL),
            "This computer allows viewing only.")
    if policy["mfa"] or ctx.ws.step_up:
        require(ctx.db.execute("SELECT 1 FROM factors WHERE uid=?", (ctx.uid,)).fetchone(),
                "Enroll a workspace authenticator before connecting.")
    prune(ctx.ws, ctx.now)
    require(state.online.get(computer, 0) > ctx.now, "This computer is offline.", 409)
    require(len(ctx.ws.active) < ctx.ws.limit, "Workspace concurrency limit reached.", 409)
    require(not any(r["computer"] == computer and r["state"] != "refused" for r in state.requests.values()),
            "Someone else is connecting to this computer.", 409)
    asked = state.asked.get(ctx.uid, [])
    require(len([t for t in asked if t > ctx.now - 60]) < ASKS, "Wait a minute before asking again.", 429)
    state.asked[ctx.uid] = [t for t in asked if t > ctx.now - 60] + [ctx.now]
    rid = secrets.token_hex(8)
    state.requests[rid] = dict(computer=computer, host=owner["id"], label=row["name"], viewer=ctx.uid, key=ctx.key,
                               name=me["name"], team=me["team"], allow=me["allow"], control=body["control"], mfa=policy["mfa"],
                               state="waiting", until=ctx.now + WAIT, sid=None)
    ctx.log("unattended requested", f"{rid} · {row['name']} · host {owner['id']}"
            + (" · control" if body["control"] else " · view only"))
    return {"id": rid, "code": policy["mfa"] or ctx.ws.step_up, "seconds": WAIT}


def status_action(ctx):
    require(set(ctx.body) == {"id"}, "Invalid request.", 400)
    rid = request_id(ctx.body)
    prune(ctx.ws, ctx.now)
    r = ctx.ws.unattended.requests.get(rid)
    if not r or r["viewer"] != ctx.uid or r["key"] != ctx.key:
        return {"state": "ended"}
    if r["state"] == "ready":
        return {"state": "ready", "session": r["sid"]}
    return {"state": r["state"], "seconds": max(0, r["until"] - ctx.now)}


def cancel_action(ctx):
    require(set(ctx.body) == {"id"}, "Invalid request.", 400)
    rid = request_id(ctx.body)
    r = ctx.ws.unattended.requests.get(rid)
    require(r and r["viewer"] == ctx.uid, "Request ended.", 410)
    end(ctx.ws, ctx.uid, "withdrawn", lambda other: other is r)
    return {}


def publish(ws, sid, body, uid, viewer, flags, peers, ttl, now):
    """Checks a publish that answers a request and returns the fields to add to the share.
    The core publish calls it after its own checks and before anything changes."""
    rid = body["unattended"]
    r = ws.unattended.requests.get(rid) if isinstance(rid, str) else None
    require(r and r["host"] == uid and r["state"] == "waiting" and r["until"] > now, "The request ended.", 410)
    row = ws.db.execute("SELECT * FROM unattended_hosts WHERE id=?", (r["computer"],)).fetchone()
    require(row and load_policy(ws.db)["enabled"], "Unattended support is off for this computer.", 410)
    require(r["viewer"] == viewer and not peers and not body.get("preapproved") and ttl <= TTL,
            "Answer the request with a new share for the person who asked.", 409)
    require(not flags & ~granted(row, r), "This computer does not offer that for unattended support.")
    r.update(state="ready", sid=sid)
    # Only the sign-in that asked may claim, with the authenticator code the policy requires.
    return dict(unattended=rid, mfa=r["mfa"], requester=r["key"])


def claimer(s, members):
    """Who claimed an unattended share, for the computer to check against its own list."""
    member = members.get(s["viewer"])
    return dict(id=member["id"], name=plain(member["name"]), team=member["team"]) if member else {}


def event(ws, kind, data):
    state = ws.unattended
    if kind == "share":
        found = next(((rid, r) for rid, r in state.requests.items() if r["sid"] == data["id"]), None)
        if not found:
            return
        rid, r = found
        if data["action"] == "approve":
            r["started"] = True
            control = ws.active[data["id"]]["flags"] & CONTROL
            ws.log(r["host"], "unattended started", f"{data['id']} · {r['label']} · viewer {r['viewer']}"
                   + (" · control" if control else " · view only"))
        elif data["action"] == "ended":
            state.requests.pop(rid, None)
            if r.get("started"):
                ws.log(r["host"], "unattended ended", f"{data['id']} · {r['label']} · {data['reason']}")
    elif kind == "member":
        # The core withdraws the member's shares. Requests that are not shares yet go too.
        for rid, r in list(state.requests.items()):
            if data["id"] in (r["host"], r["viewer"]) and r["sid"] not in ws.active:
                del state.requests[rid]
        if data["action"] == "revoke":
            ws.db.execute("DELETE FROM unattended_hosts WHERE owner=?", (data["id"],))


def tick(ws):
    with ws.lock:
        prune(ws, int(ws.clock()))


def directory(ctx):
    policy = load_policy(ctx.db)
    info = dict(enabled=policy["enabled"], mfa=policy["mfa"], version=3)
    if not policy["enabled"]:
        return info
    me, online, computers = ctx.me, ctx.ws.unattended.online, []
    if me["role"] != "guest":
        for row in ctx.db.execute("SELECT * FROM unattended_hosts ORDER BY name LIMIT 2000"):
            owner = ctx.members.get(row["owner"])
            if owner and owner["role"] in HOSTS and (owner["id"] == ctx.uid or ctx.ws.visible(owner, me)) and welcome(row, me):
                may = permits(row) & ctx.rules["allow"] & me["allow"] & owner["allow"] if row["control"] else 0
                may = may if may & CONTROL else 0
                computers.append(dict(id=row["id"], name=row["name"], owner=owner["id"], online=online.get(row["id"], 0) > ctx.now,
                                      control=bool(may & CONTROL), clipboard=bool(may & CLIPBOARD), files=bool(may & FILES),
                                      recording=bool(row["recording"] and ctx.rules["allow"] & me["allow"] & owner["allow"] & RECORD)))
    info["computers"] = computers[:500]
    return info


ACTIONS = {"unattended-enroll": enroll_action, "unattended-policy": policy_action, "unattended-report": report_action, "unattended-poll": poll_action,
           "unattended-refuse": refuse_action, "unattended-connect": connect_action,
           "unattended-status": status_action, "unattended-cancel": cancel_action}
