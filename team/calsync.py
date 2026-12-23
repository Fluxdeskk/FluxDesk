"""Two-way synchronization of support appointments with operator-selected CalDAV calendars.

FLUX_CALDAV maps technician member IDs, or "*" for a shared team calendar, to
calendar collections. Each 30-minute visit becomes an event with the UID and
fields of the desktop calendar export. Edits made in a calendar app return
only as a plain 30-minute UTC visit in the future without overlaps. Everything
else waits for an administrator. Bookings are never removed without one.
"""
import base64
import calendar as gregorian
import hashlib
import json
import re
import threading
import time
import zoneinfo
from datetime import datetime
from urllib.error import HTTPError
from urllib.parse import unquote, urlsplit
from urllib.request import Request
from xml.etree import ElementTree
from xml.parsers import expat
from xml.sax.saxutils import escape

if __package__:
    from .identity import Error, https, opened, require
    from .operations import integer, supervises
else:
    from identity import Error, https, opened, require
    from operations import integer, supervises

VISIT = 1800
YEAR = 365 * 86400
PULL = 300           # Seconds between reads of each calendar.
BATCH = 200          # Writes per calendar and run.
LIMIT = 2 * 1024 * 1024
DAV, CALDAV = "{DAV:}", "{urn:ietf:params:xml:ns:caldav}"
REASONS = {
    "deleted": "Deleted in the calendar.",
    "cancelled": "Cancelled in the calendar.",
    "recurrence": "Made recurring in the calendar.",
    "resized": "Length changed in the calendar. Visits last 30 minutes.",
    "zone": "Saved in a local time zone. Check the proposed UTC time.",
    "time": "Saved without a usable UTC time.",
    "invalid": "The calendar returned an event FluxDesk cannot read.",
    "window": "Moved into the past or more than a year ahead.",
    "overlap": "Overlaps another appointment.",
    "both": "Changed in the calendar and in the workspace.",
}
MOVABLE = ("zone", "window", "overlap", "both")


class Unavailable(Exception):
    pass


class State:
    def __init__(self, origin, calendars):
        # The desktop export derives event UIDs from the workspace origin it signed in to.
        self.host = hashlib.sha256(origin.encode()).hexdigest()[:16]
        self.calendars = calendars
        self.transport = fetch
        self.busy = {key: threading.Lock() for key in calendars}


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS calendar_events(calendar TEXT, uid TEXT, ticket INTEGER, stamp INTEGER,
            remote INTEGER, href TEXT, etag TEXT DEFAULT '', present INTEGER DEFAULT 0, state TEXT,
            PRIMARY KEY(calendar, uid));
        CREATE TABLE IF NOT EXISTS calendar_conflicts(id INTEGER PRIMARY KEY, calendar TEXT, uid TEXT,
            ticket INTEGER, stamp INTEGER, proposed INTEGER, reason TEXT, etag TEXT, at INTEGER,
            resolved INTEGER DEFAULT 0, outcome TEXT);
        CREATE INDEX IF NOT EXISTS calendar_conflicts_open ON calendar_conflicts(resolved, calendar, uid);
        CREATE TABLE IF NOT EXISTS calendar_sync(calendar TEXT PRIMARY KEY, synced INTEGER DEFAULT 0,
            pulled INTEGER DEFAULT 0, due INTEGER DEFAULT 0, failures INTEGER DEFAULT 0, error TEXT DEFAULT '');
    """)


def configure(ws, config):
    ws.calsync = None
    encoded = config.get("FLUX_CALDAV", "")
    if not encoded:
        return
    origin = config.get("FLUX_PUBLIC_ORIGIN", "").rstrip("/")
    require(https(origin, True) or re.fullmatch(r"http://127\.0\.0\.1(?::\d{1,5})?", origin),
            "Set FLUX_PUBLIC_ORIGIN to the workspace origin that desktops use.")
    try:
        entries = json.loads(encoded)
    except ValueError as exc:
        raise Error("Invalid FLUX_CALDAV.") from exc
    require(isinstance(entries, dict) and 0 < len(entries) <= 100, "Invalid FLUX_CALDAV.")
    calendars = {}
    for key, entry in entries.items():
        require(re.fullmatch(r"\*|[1-9][0-9]{0,9}", key) and isinstance(entry, dict)
                and set(entry) == {"url", "user", "passwordEnv"}, "Map member IDs or * to url, user and passwordEnv.")
        url, user, variable = entry["url"], entry["user"], entry["passwordEnv"]
        require(isinstance(url, str) and len(url) <= 512 and https(url), "Use an HTTPS calendar collection URL.")
        require(isinstance(user, str) and 0 < len(user) <= 256 and user.isprintable() and ":" not in user,
                "Invalid calendar user.")
        require(isinstance(variable, str) and re.fullmatch(r"[A-Z][A-Z0-9_]{0,63}", variable) and config.get(variable),
                "Set each calendar password in the environment variable named by passwordEnv.")
        parts = urlsplit(url if url.endswith("/") else url + "/")
        secret = base64.b64encode(f"{user}:{config[variable]}".encode()).decode()
        calendars[key] = dict(base=f"{parts.scheme}://{parts.netloc}", path=parts.path, auth="Basic " + secret)
    require(len({c["base"] + c["path"] for c in calendars.values()}) == len(calendars),
            "Give each calendar its own collection.")
    ws.calsync = State(origin, calendars)


def stamp(seconds):
    return time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(seconds))


def uid(state, ticket, start, copy=1):
    return f"{state.host}-{ticket}-{stamp(start)}" + (f"-{copy}" if copy > 1 else "") + "@fluxdesk"


def vevent(name, ticket, start, now):
    # The same fields as the desktop export, one appointment per resource.
    return "\r\n".join(["BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//FluxDesk//Support//EN", "BEGIN:VEVENT",
                        "UID:" + name, "DTSTAMP:" + stamp(now), "DTSTART:" + stamp(start),
                        "DTEND:" + stamp(start + VISIT), f"SUMMARY:FluxDesk support #{ticket}",
                        "END:VEVENT", "END:VCALENDAR", ""]).encode()


def utc(value):
    if not re.fullmatch(r"\d{8}T\d{6}Z", value):
        return None
    try:
        seconds = gregorian.timegm(time.strptime(value, "%Y%m%dT%H%M%SZ"))
    except (ValueError, OverflowError):
        return None
    return seconds if stamp(seconds) == value else None


def zoned(zone, value):
    """UTC seconds of an unambiguous local time in an IANA time zone."""
    if not re.fullmatch(r"\d{8}T\d{6}", value) or not re.fullmatch(r"[A-Za-z0-9_+-]+(?:/[A-Za-z0-9_+-]+){0,3}", zone):
        return None
    try:
        local = datetime.strptime(value, "%Y%m%dT%H%M%S").replace(tzinfo=zoneinfo.ZoneInfo(zone))
    except (ValueError, OSError, KeyError):
        return None
    # Times repeated or skipped by a clock change have no single answer.
    if local.utcoffset() != local.replace(fold=1).utcoffset():
        return None
    return int(local.timestamp())


def lines(text):
    for line in text.replace("\r\n", "\n").replace("\n ", "").replace("\n\t", "").split("\n"):
        if not line:
            continue
        quoted, split = False, -1
        for i, c in enumerate(line):
            if c == '"':
                quoted = not quoted
            elif c == ":" and not quoted:
                split = i
                break
        if split < 1:
            raise ValueError("Invalid content line.")
        name, *pairs = line[:split].split(";")
        params = {}
        for pair in pairs:
            key, sep, value = pair.partition("=")
            if not sep:
                raise ValueError("Invalid parameter.")
            params[key.upper()] = value.strip('"')
        yield name.upper(), params, line[split + 1:]


def moment(entries):
    """UTC seconds of a DTSTART or DTEND and whether it named a time zone."""
    if not entries or len(entries) != 1:
        return None, False
    params, value = entries[0]
    if params.get("VALUE", "DATE-TIME").upper() != "DATE-TIME":
        return None, False
    if "TZID" not in params:
        return utc(value), False
    return zoned(params["TZID"], value), True


def duration(entries):
    match = len(entries) == 1 and re.fullmatch(
        r"\+?P(?:(\d{1,3})W)?(?:(\d{1,3})D)?(?:T(?:(\d{1,3})H)?(?:(\d{1,4})M)?(?:(\d{1,5})S)?)?", entries[0][1])
    if not match:
        return None
    weeks, days, hours, minutes, seconds = (int(x or 0) for x in match.groups())
    return (((weeks * 7 + days) * 24 + hours) * 60 + minutes) * 60 + seconds or None


def inspect(data, expected):
    """("ok", start) for a plain 30-minute UTC appointment. Otherwise a
    conflict reason with a proposed start where the calendar has one."""
    try:
        text = data.decode("utf-8") if isinstance(data, bytes) else data
        if len(text) > 65536 or "\0" in text:
            raise ValueError("Event too large.")
        depth, events, found = [], 0, {}
        for name, params, value in lines(text):
            if name in ("BEGIN", "END"):
                if name == "BEGIN":
                    depth.append(value.upper())
                    events += depth == ["VCALENDAR", "VEVENT"]
                elif not depth or depth.pop() != value.upper():
                    raise ValueError("Unbalanced component.")
            elif not depth:
                raise ValueError("Content outside the calendar.")
            elif depth == ["VCALENDAR", "VEVENT"] and events == 1:
                found.setdefault(name, []).append((params, value))
        if depth or not events or text.lstrip()[:15].upper() != "BEGIN:VCALENDAR":
            raise ValueError("Incomplete calendar.")
    except (ValueError, UnicodeError):
        return "invalid", None
    if [value for _, value in found.get("UID", [])] != [expected]:
        return "invalid", None
    start, local = moment(found.get("DTSTART"))
    if "DTEND" in found:
        end, later = moment(found["DTEND"])
        local = local or later
    else:
        length = duration(found.get("DURATION", []))
        end = start + length if start is not None and length else None
    if any(value.upper() == "CANCELLED" for _, value in found.get("STATUS", [])):
        return "cancelled", None
    if events > 1 or found.keys() & {"RRULE", "RDATE", "EXDATE", "RECURRENCE-ID"}:
        return "recurrence", start
    if start is None or end is None:
        return ("zone" if local else "time"), None
    if end - start != VISIT:
        return "resized", start
    return ("zone" if local else "ok"), start


def multiget(hrefs):
    items = "".join("<D:href>" + escape(href) + "</D:href>" for href in hrefs)
    return ('<?xml version="1.0" encoding="utf-8"?><C:calendar-multiget xmlns:D="DAV:" '
            'xmlns:C="urn:ietf:params:xml:ns:caldav"><D:prop><D:getetag/><C:calendar-data/></D:prop>'
            + items + "</C:calendar-multiget>").encode()


def code(status):
    match = re.match(r"HTTP/\d(?:\.\d)? (\d{3})", (status or "").strip())
    return int(match[1]) if match else 0


def multistatus(data):
    """{path: (etag, calendar data)} with None for resources the server no longer has."""
    if len(data) > LIMIT:
        raise ValueError("Unexpected calendar response.")
    tree, parser = ElementTree.TreeBuilder(), expat.ParserCreate(namespace_separator="}")

    def refuse(*_):
        raise ValueError("Unexpected calendar response.")
    # Responses never need a DTD. Expat reports one after decoding UTF-16 or any other encoding it
    # reads, where a search of the bytes fails, and stops there. The same parse builds the tree.
    parser.StartDoctypeDeclHandler = parser.EntityDeclHandler = refuse
    name = lambda tag: "{" + tag if "}" in tag else tag
    parser.StartElementHandler = lambda tag, _: tree.start(name(tag), {})
    parser.EndElementHandler = lambda tag: tree.end(name(tag))
    parser.CharacterDataHandler, parser.buffer_text = tree.data, True
    try:
        parser.Parse(data, True)
    except (expat.ExpatError, LookupError) as exc:  # LookupError: an encoding Python does not know.
        raise ValueError("Unexpected calendar response.") from exc
    found = {}
    for response in tree.close().iter(DAV + "response"):
        href = (response.findtext(DAV + "href") or "").strip()
        if not href:
            continue
        result, missing = None, code(response.findtext(DAV + "status")) in (404, 410)
        for propstat in response.findall(DAV + "propstat"):
            status = code(propstat.findtext(DAV + "status"))
            prop = propstat.find(DAV + "prop")
            if status == 200 and prop is not None:
                etag, content = prop.findtext(DAV + "getetag"), prop.findtext(CALDAV + "calendar-data")
                if etag and content:
                    result = (etag.strip(), content)
            missing = missing or status in (404, 410)
        if result or missing:
            found[unquote(urlsplit(href).path)] = result
    return found


def fetch(method, url, headers, body=None):
    request = Request(url, body, headers, method=method)
    try:
        with opened(request, 15, 30) as response:
            data = response.read(LIMIT + 1)
            if len(data) > LIMIT:
                raise ValueError("Calendar response too large.")
            return response.status, {k.lower(): v for k, v in response.headers.items()}, data
    except HTTPError as error:
        headers = {k.lower(): v for k, v in (error.headers or {}).items()}
        error.close()
        return error.code, headers, b""


def precondition(etag):
    # Weak validators never match If-Match, which would block every write.
    return {"If-Match": etag} if etag and not etag.startswith("W/") else {}


def plan(ws, key, force):
    """Match the calendar's events to the current bookings. Runs under the lock."""
    state, db, now = ws.calsync, ws.db, int(ws.clock())
    db.execute("INSERT OR IGNORE INTO calendar_sync(calendar) VALUES (?)", (key,))
    query = """SELECT b.ticket, b.stamp FROM bookings b JOIN requests r ON r.id=b.ticket
               WHERE r.closed=0 AND r.assigned IS NOT NULL"""
    if key == "*":
        desired = {(t, s) for t, s in db.execute(query)}
    else:
        if not db.execute("""SELECT 1 FROM members WHERE id=? AND role IN ('owner','admin') AND hash IS NOT NULL
                             AND (expires=0 OR expires>?)""", (int(key), now)).fetchone():
            db.execute("UPDATE calendar_sync SET error=?, due=? WHERE calendar=?",
                       ("Technician unavailable.", now + PULL, key))
            return None
        desired = {(t, s) for t, s in db.execute(query + " AND r.assigned=?", (int(key),))}
    rows = {r["uid"]: dict(r) for r in db.execute("SELECT * FROM calendar_events WHERE calendar=?", (key,))}
    live = {(r["ticket"], r["stamp"]): name for name, r in rows.items() if r["state"] != "delete"}
    stale = {name for booking, name in live.items() if booking not in desired}
    for ticket, start in sorted(desired - live.keys()):
        name, copy = uid(state, ticket, start), 1
        while name in rows and name not in stale and rows[name]["state"] != "delete":
            copy += 1
            name = uid(state, ticket, start, copy)
        if name in rows:
            # A booking returned to the time of an earlier event. Rewrite that event.
            stale.discard(name)
            db.execute("UPDATE calendar_events SET ticket=?, stamp=?, state='push' WHERE calendar=? AND uid=?",
                       (ticket, start, key, name))
            settled(db, key, name, now, "workspace changed")
        else:
            href = state.calendars[key]["path"] + name.split("@")[0] + ".ics"
            db.execute("INSERT INTO calendar_events(calendar, uid, ticket, stamp, href, state) VALUES (?,?,?,?,?,'push')",
                       (key, name, ticket, start, href))
        rows[name] = dict(ticket=ticket, stamp=start, state="push", present=0)
    for name in stale:
        # A booking that no longer exists leaves the calendar, whatever happened there.
        if rows[name]["present"]:
            db.execute("UPDATE calendar_events SET state='delete' WHERE calendar=? AND uid=?", (key, name))
        else:
            db.execute("DELETE FROM calendar_events WHERE calendar=? AND uid=?", (key, name))
        settled(db, key, name, now, "booking removed")
    pulled = db.execute("SELECT pulled FROM calendar_sync WHERE calendar=?", (key,)).fetchone()[0]
    pull = force or now - pulled >= PULL
    pending = [dict(r) for r in db.execute("""SELECT * FROM calendar_events WHERE calendar=? AND state IN ('push','delete')
                                              ORDER BY ticket, stamp LIMIT ?""", (key, BATCH))]
    synced = [dict(r) for r in db.execute("SELECT * FROM calendar_events WHERE calendar=? AND state='synced' AND present=1",
                                          (key,))] if pull else []
    return dict(now=now, pull=pull, pending=pending, synced=synced)


def exchange(state, key, work):
    """Write and read one calendar. Runs without the workspace lock."""
    entry, now = state.calendars[key], work["now"]
    done = dict(deleted=[], pushed=[], found=[], error="")

    def send(method, path, headers=None, body=None):
        status, reply, data = state.transport(method, entry["base"] + path,
                                              {"Authorization": entry["auth"], **(headers or {})}, body)
        if status in (401, 403) or status >= 500 or 300 <= status < 400:
            raise Unavailable(f"The calendar answered HTTP {status}.")
        return status, reply, data
    try:
        for row in work["pending"]:
            if row["state"] == "delete":
                status, reply, _ = send("DELETE", row["href"], precondition(row["etag"]))
                if status == 412:
                    status, reply, _ = send("GET", row["href"])
                    if status == 200:
                        status, reply, _ = send("DELETE", row["href"], precondition(reply.get("etag", "")))
                if status in (200, 204, 404, 410):
                    done["deleted"].append(row["uid"])
                continue
            body = vevent(row["uid"], row["ticket"], row["stamp"], now)
            kind = {"Content-Type": "text/calendar; charset=utf-8"}
            guard = precondition(row["etag"]) if row["present"] else {"If-None-Match": "*"}
            status, reply, _ = send("PUT", row["href"], {**kind, **guard}, body)
            if status == 412:
                status, reply, data = send("GET", row["href"])
                if status in (404, 410) and row["present"]:
                    done["found"].append((row, "deleted", None, ""))
                    continue
                if status == 200:
                    found, start = inspect(data, row["uid"])
                    if row["present"] and not (found == "ok" and start == row["remote"]):
                        done["found"].append((row, "both", start, reply.get("etag", "")))
                        continue
                    # Only other details changed, or an interrupted run created it. Write the booking.
                    status, reply, _ = send("PUT", row["href"], {**kind, **precondition(reply.get("etag", ""))}, body)
            if status in (200, 201, 204):
                done["pushed"].append((row["uid"], row["stamp"], reply.get("etag", "")))
        for first in range(0, len(work["synced"]), 100):
            rows = work["synced"][first:first + 100]
            status, _, data = send("REPORT", entry["path"], {"Depth": "1", "Content-Type": "application/xml; charset=utf-8"},
                                   multiget(row["href"] for row in rows))
            if status != 207:
                raise Unavailable(f"The calendar answered HTTP {status}.")
            current = multistatus(data)
            for row in rows:
                path = unquote(row["href"])
                if path not in current:
                    continue
                if current[path] is None:
                    done["found"].append((row, "deleted", None, ""))
                elif current[path][0] != row["etag"]:
                    done["found"].append((row, *inspect(current[path][1], row["uid"]), current[path][0]))
    except Unavailable as exc:
        done["error"] = str(exc)
    except (OSError, ValueError, ElementTree.ParseError):
        done["error"] = "The calendar is unreachable or sent an invalid response."
    return done


def settled(db, key, name, now, outcome):
    db.execute("UPDATE calendar_conflicts SET resolved=?, outcome=? WHERE calendar=? AND uid=? AND resolved=0",
               (now, outcome, key, name))


def move(ws, key, row, start, etag):
    """Apply a calendar time to its booking. None when applied, a conflict
    reason, or False when the booking changed and the next run catches up."""
    db, now = ws.db, int(ws.clock())
    ticket = db.execute("SELECT author, assigned, closed FROM requests WHERE id=?", (row["ticket"],)).fetchone()
    if not ticket or ticket["closed"] or not ticket["assigned"]:
        return False
    if not now < start <= now + YEAR:
        return "window"
    # The same rules as scheduling in the workspace: 30-minute visits for the
    # technician and the requester across open tickets.
    if any(abs(start - other) < VISIT for other, in db.execute(
            "SELECT stamp FROM bookings WHERE ticket=? AND stamp!=?", (row["ticket"], row["stamp"]))):
        return "overlap"
    if db.execute("""SELECT 1 FROM bookings b JOIN requests r ON b.ticket=r.id
                     WHERE r.closed=0 AND r.id!=? AND b.stamp>? AND b.stamp<?
                     AND (r.assigned IN (?,?) OR (r.author!=0 AND r.author IN (?,?)))""",
                  (row["ticket"], start - VISIT, start + VISIT, ticket["assigned"], ticket["author"],
                   ticket["assigned"], ticket["author"])).fetchone():
        return "overlap"
    if not db.execute("UPDATE bookings SET stamp=? WHERE ticket=? AND stamp=?",
                      (start, row["ticket"], row["stamp"])).rowcount:
        return False
    db.execute("UPDATE case_info SET appointment=(SELECT MIN(stamp) FROM bookings WHERE ticket=?) WHERE id=?",
               (row["ticket"], row["ticket"]))
    # The event keeps its UID and now stands for the new time. Copies in other calendars follow.
    db.execute("UPDATE calendar_events SET stamp=?, remote=?, etag=?, state='synced' WHERE calendar=? AND uid=?",
               (start, start, etag, key, row["uid"]))
    db.execute("""UPDATE calendar_events SET stamp=?, state='push' WHERE calendar!=? AND ticket=? AND stamp=?
                  AND state IN ('synced','push')""", (start, key, row["ticket"], row["stamp"]))
    ws.log(ticket["assigned"], "calendar edit applied", f"{row['ticket']} · {row['stamp']} → {start} · calendar {key}")
    ws.emit("ticket", action="schedule", id=row["ticket"], actor=ticket["assigned"], author=ticket["author"],
            assigned=ticket["assigned"])
    return None


def settle(ws, key, work, done):
    """Record what the calendar said. Runs under the lock."""
    db, now = ws.db, int(ws.clock())
    for name in done["deleted"]:
        db.execute("DELETE FROM calendar_events WHERE calendar=? AND uid=? AND state='delete'", (key, name))
    for name, start, etag in done["pushed"]:
        db.execute("UPDATE calendar_events SET present=1, etag=?, remote=? WHERE calendar=? AND uid=?",
                   (etag, start, key, name))
        db.execute("UPDATE calendar_events SET state='synced' WHERE calendar=? AND uid=? AND state='push' AND stamp=?",
                   (key, name, start))
    for row, reason, proposed, etag in done["found"]:
        current = db.execute("SELECT * FROM calendar_events WHERE calendar=? AND uid=?", (key, row["uid"])).fetchone()
        if not current or any(current[k] != row[k] for k in ("stamp", "state", "etag")):
            continue  # Changed while the calendar was read. Look again next time.
        if reason == "ok" and proposed == current["remote"]:
            db.execute("UPDATE calendar_events SET etag=? WHERE calendar=? AND uid=?", (etag, key, row["uid"]))
            continue
        if reason == "ok":
            reason = move(ws, key, dict(current), proposed, etag)
            if not reason:
                continue
        db.execute("UPDATE calendar_events SET state='conflict', present=?, etag=? WHERE calendar=? AND uid=?",
                   (int(reason != "deleted"), etag, key, row["uid"]))
        db.execute("""INSERT INTO calendar_conflicts(calendar, uid, ticket, stamp, proposed, reason, etag, at)
                      VALUES (?,?,?,?,?,?,?,?)""", (key, row["uid"], row["ticket"], row["stamp"], proposed, reason, etag, now))
    if done["error"]:
        failures = db.execute("SELECT failures FROM calendar_sync WHERE calendar=?", (key,)).fetchone()[0] + 1
        db.execute("UPDATE calendar_sync SET failures=?, error=?, due=? WHERE calendar=?",
                   (failures, done["error"], now + min(3600, 60 << min(failures, 6)), key))
    else:
        db.execute("""UPDATE calendar_sync SET failures=0, error='', synced=?, due=?,
                      pulled=CASE WHEN ? THEN ? ELSE pulled END WHERE calendar=?""",
                   (now, now if len(work["pending"]) >= BATCH else now + PULL, work["pull"], now, key))


def sync(ws, key, force=False):
    """One run for one calendar. False if another run is busy or it failed."""
    state = ws.calsync
    if not state.busy[key].acquire(blocking=False):
        return False
    try:
        with ws.lock, ws.db:
            work = plan(ws, key, force)
        if work is None:
            return False
        done = exchange(state, key, work)
        with ws.lock, ws.db:
            settle(ws, key, work, done)
        return not done["error"]
    finally:
        state.busy[key].release()


def tick(ws):
    state = getattr(ws, "calsync", None)
    if not state:
        return
    with ws.lock, ws.db:
        now = int(ws.clock())
        due = dict(ws.db.execute("SELECT calendar, due FROM calendar_sync"))
    for key in state.calendars:
        if due.get(key, 0) <= now:
            sync(ws, key)


def event(ws, kind, data):
    if getattr(ws, "calsync", None) and kind == "ticket" and data["action"] in ("schedule", "take", "assign", "close"):
        ws.db.execute("UPDATE calendar_sync SET due=0")


def configured(ctx):
    state = getattr(ctx.ws, "calsync", None)
    require(state, "Calendar sync is not configured.", 404)
    return state


def decides(ctx, row):
    return ctx.admin and (row["assigned"] == ctx.uid or supervises(ctx.ws, ctx.members, ctx.uid, row["author"]))


def report(db, key):
    row = db.execute("SELECT * FROM calendar_sync WHERE calendar=?", (key,)).fetchone()
    count = lambda sql: db.execute(sql, (key,)).fetchone()[0]
    return dict(calendar=key, member=None if key == "*" else int(key), synced=row["synced"] if row else 0,
                next=row["due"] if row else 0, error=row["error"] if row else "", failures=row["failures"] if row else 0,
                events=count("SELECT COUNT(*) FROM calendar_events WHERE calendar=? AND state!='delete'"),
                pending=count("SELECT COUNT(*) FROM calendar_events WHERE calendar=? AND state IN ('push','delete')"),
                conflicts=count("SELECT COUNT(*) FROM calendar_conflicts WHERE calendar=? AND resolved=0"))


def status(ctx):
    state = configured(ctx)
    mine = str(ctx.uid) in state.calendars
    require(ctx.workspace_admin or mine)
    return {"calendars": [report(ctx.db, key) for key in (state.calendars if ctx.workspace_admin else [str(ctx.uid)])]}


def conflicts(ctx):
    configured(ctx)
    require(ctx.admin)
    rows = ctx.db.execute("""SELECT c.*, r.author, r.assigned FROM calendar_conflicts c JOIN requests r ON r.id=c.ticket
                             WHERE c.resolved=0 ORDER BY c.id LIMIT 500""")
    return {"conflicts": [dict(id=r["id"], calendar=r["calendar"], ticket=r["ticket"], stamp=r["stamp"],
                               proposed=r["proposed"], reason=r["reason"], message=REASONS[r["reason"]], at=r["at"],
                               applicable=r["reason"] == "deleted" or (r["proposed"] is not None and r["reason"] in MOVABLE))
                          for r in rows if decides(ctx, r) or r["calendar"] == str(ctx.uid)]}


def resolve(ctx):
    configured(ctx)
    require(ctx.admin)
    db, ws = ctx.db, ctx.ws
    keep = ctx.body.get("keep")
    require(keep in ("workspace", "calendar"), "Keep the workspace or the calendar version.", 400)
    c = db.execute("""SELECT c.*, r.author, r.assigned, r.closed FROM calendar_conflicts c JOIN requests r ON r.id=c.ticket
                      WHERE c.id=? AND c.resolved=0""", (integer(ctx.body.get("id")),)).fetchone()
    require(c, "Conflict already resolved.", 404)
    require(decides(ctx, c))
    row = db.execute("SELECT * FROM calendar_events WHERE calendar=? AND uid=?", (c["calendar"], c["uid"])).fetchone()
    booked = db.execute("SELECT 1 FROM bookings WHERE ticket=? AND stamp=?", (c["ticket"], c["stamp"])).fetchone()
    if not row or not booked or c["closed"] or row["stamp"] != c["stamp"] or row["state"] != "conflict":
        outcome = "booking changed"
    elif keep == "workspace":
        # Overwrite the calendar copy that the administrator reviewed.
        db.execute("UPDATE calendar_events SET state='push', etag=?, remote=?, present=? WHERE calendar=? AND uid=?",
                   (c["etag"], c["proposed"], int(c["reason"] != "deleted"), c["calendar"], c["uid"]))
        outcome = "workspace"
    elif c["reason"] == "deleted":
        db.execute("DELETE FROM bookings WHERE ticket=? AND stamp=?", (c["ticket"], c["stamp"]))
        db.execute("UPDATE case_info SET appointment=COALESCE((SELECT MIN(stamp) FROM bookings WHERE ticket=?),0) WHERE id=?",
                   (c["ticket"], c["ticket"]))
        db.execute("DELETE FROM calendar_events WHERE calendar=? AND uid=?", (c["calendar"], c["uid"]))
        ctx.log("calendar deletion accepted", f"{c['ticket']} · {c['stamp']} · calendar {c['calendar']}")
        ws.emit("ticket", action="schedule", id=c["ticket"], actor=ctx.uid, author=c["author"], assigned=c["assigned"])
        outcome = "calendar"
    else:
        require(c["proposed"] is not None and c["reason"] in MOVABLE,
                "This calendar version cannot be applied. Keep the workspace version or reschedule the ticket.", 409)
        problem = move(ws, c["calendar"], dict(row), c["proposed"], c["etag"])
        require(problem is None, REASONS.get(problem, "The booking changed. Refresh and try again."), 409)
        outcome = "calendar"
    settled(db, c["calendar"], c["uid"], ctx.now, outcome)
    db.execute("UPDATE calendar_sync SET due=0")
    ctx.log("calendar conflict resolved", f"{c['id']} · {c['ticket']} · {outcome}")
    return {"outcome": outcome}


def run(ctx):
    state = configured(ctx)
    key = ctx.body.get("calendar", str(ctx.uid))
    require(isinstance(key, str) and key in state.calendars, "No calendar is configured for you.", 404)
    require(key == str(ctx.uid) or ctx.workspace_admin)
    ws = ctx.ws

    def work():
        ran = sync(ws, key, force=True)
        with ws.lock, ws.db:
            return dict(report(ws.db, key), ran=ran)
    return work


def directory(ctx):
    state = getattr(ctx.ws, "calsync", None)
    if not state or not ctx.admin:
        return None
    open_conflicts = conflicts(ctx)["conflicts"]
    return {"calendar": str(ctx.uid) in state.calendars, "shared": "*" in state.calendars,
            "conflicts": len(open_conflicts)}


ACTIONS = {"calsync-status": status, "calsync-conflicts": conflicts, "calsync-resolve": resolve,
           "calsync-now": run}
