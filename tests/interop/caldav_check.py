"""Calendar synchronization against Radicale, edited from both sides.

The calendar side uses plain CalDAV requests, as a calendar app would: it
lists, reads, moves, resizes, deletes and re-zones events with ETags."""
import base64
import importlib.util
import json
import re
import ssl
import sys
import time
import urllib.error
import urllib.request
import zoneinfo
from datetime import datetime
from xml.etree import ElementTree

from harness import LOOPBACK, Clock, Skip, free_port, owner_session

from team import calsync

DAV, CAL = "{DAV:}", "{urn:ietf:params:xml:ns:caldav}"
BERLIN = "\r\n".join(["BEGIN:VTIMEZONE", "TZID:Europe/Berlin", "BEGIN:DAYLIGHT", "TZOFFSETFROM:+0100",
                      "TZOFFSETTO:+0200", "TZNAME:CEST", "DTSTART:19700329T020000",
                      "RRULE:FREQ=YEARLY;BYMONTH=3;BYDAY=-1SU", "END:DAYLIGHT", "BEGIN:STANDARD",
                      "TZOFFSETFROM:+0200", "TZOFFSETTO:+0100", "TZNAME:CET", "DTSTART:19701025T030000",
                      "RRULE:FREQ=YEARLY;BYMONTH=10;BYDAY=-1SU", "END:STANDARD", "END:VTIMEZONE"])


class Dav:
    """A CalDAV client like the one in a calendar app."""

    def __init__(self, origin, user, password, cafile):
        self.origin = origin
        self.auth = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()
        self.context = ssl.create_default_context(cafile=str(cafile))

    def request(self, method, path, body=None, headers=None):
        request = urllib.request.Request(self.origin + path, body.encode() if isinstance(body, str) else body,
                                         {"Authorization": self.auth, **(headers or {})}, method=method)
        try:
            with urllib.request.urlopen(request, timeout=15, context=self.context) as response:
                return response.status, response.headers, response.read()
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.headers, error.read()

    def mkcalendar(self, path, name):
        body = ('<?xml version="1.0" encoding="utf-8"?><C:mkcalendar xmlns:D="DAV:" '
                'xmlns:C="urn:ietf:params:xml:ns:caldav"><D:set><D:prop><D:displayname>' + name +
                '</D:displayname><C:supported-calendar-component-set><C:comp name="VEVENT"/>'
                '</C:supported-calendar-component-set></D:prop></D:set></C:mkcalendar>')
        status, _, data = self.request("MKCALENDAR", path, body, {"Content-Type": "application/xml"})
        assert status == 201, (status, data)

    def events(self, path):
        """{href: (etag, calendar data)} of every event in a collection."""
        body = ('<?xml version="1.0" encoding="utf-8"?><C:calendar-query xmlns:D="DAV:" '
                'xmlns:C="urn:ietf:params:xml:ns:caldav"><D:prop><D:getetag/><C:calendar-data/></D:prop>'
                '<C:filter><C:comp-filter name="VCALENDAR"><C:comp-filter name="VEVENT"/></C:comp-filter>'
                '</C:filter></C:calendar-query>')
        status, _, data = self.request("REPORT", path, body, {"Depth": "1", "Content-Type": "application/xml"})
        assert status == 207, (status, data)
        found = {}
        for response in ElementTree.fromstring(data).iter(DAV + "response"):
            prop = response.find(f"{DAV}propstat/{DAV}prop")
            if prop is not None and prop.findtext(CAL + "calendar-data"):
                found[urllib.request.unquote(response.findtext(DAV + "href"))] = (
                    prop.findtext(DAV + "getetag"), prop.findtext(CAL + "calendar-data"))
        return found

    def get(self, href):
        status, headers, data = self.request("GET", href)
        assert status == 200, (status, href)
        return headers["ETag"], data.decode()

    def put(self, href, text, etag):
        status, headers, data = self.request("PUT", href, text, {"Content-Type": "text/calendar; charset=utf-8",
                                                                  "If-Match": etag})
        assert status in (200, 201, 204), (status, data)
        return headers.get("ETag")

    def delete(self, href, etag):
        status, _, data = self.request("DELETE", href, None, {"If-Match": etag})
        assert status in (200, 204), (status, data)


def utc_line(name, seconds):
    return f"{name}:{calsync.stamp(seconds)}"


def moved(text, start, end=None):
    """A plain UTC move, the way apps rewrite DTSTART and DTEND and keep the rest."""
    text = re.sub(r"DTSTART[^\r\n]*", utc_line("DTSTART", start), text, count=1)
    return re.sub(r"DTEND[^\r\n]*", utc_line("DTEND", end or start + 1800), text, count=1)


def berlin(text, start):
    """A move saved in local time with a VTIMEZONE, as Apple Calendar and Thunderbird write it."""
    local = lambda s: datetime.fromtimestamp(s, zoneinfo.ZoneInfo("Europe/Berlin")).strftime("%Y%m%dT%H%M%S")
    text = re.sub(r"DTSTART[^\r\n]*", "DTSTART;TZID=Europe/Berlin:" + local(start), text, count=1)
    text = re.sub(r"DTEND[^\r\n]*", "DTEND;TZID=Europe/Berlin:" + local(start + 1800), text, count=1)
    return text.replace("BEGIN:VEVENT", BERLIN + "\r\nBEGIN:VEVENT", 1)


def added(text, *lines):
    return text.replace("END:VEVENT", "\r\n".join(lines) + "\r\nEND:VEVENT", 1)


def starts(events):
    return sorted(calsync.utc(m) for _, data in events.values() for m in re.findall(r"DTSTART:(\d{8}T\d{6}Z)", data))


def check(run):
    if importlib.util.find_spec("radicale") is None:
        raise Skip("Radicale is not installed for this Python (pip install radicale)")
    import radicale
    authority = run.authority
    port = free_port()
    storage = run.folder / "collections"
    users = run.folder / "users"
    users.write_text("tech@desk.example:tech-calendar-secret\nteam:team-calendar-secret\n")

    def config(cert, key):
        path = run.folder / "radicale.ini"
        path.write_text(f"""[server]
hosts = {LOOPBACK}:{port}
ssl = True
certificate = {cert}
key = {key}
[auth]
type = htpasswd
htpasswd_filename = {users}
htpasswd_encryption = plain
delay = 0
[rights]
type = owner_only
[storage]
filesystem_folder = {storage}
# Refuse writes to existing events without If-Match, as stricter servers do.
strict_preconditions = True
[logging]
level = warning
""")
        return path

    args = lambda cert, key: [sys.executable, "-m", "radicale", "--config", config(cert, key)]
    radicale_server = run.server("radicale", args(authority.server, authority.server_key), [port])
    run.step(f"Radicale {radicale.VERSION} on https://{LOOPBACK}:{port} (TLS with a test CA)")

    origin = f"https://{LOOPBACK}:{port}"
    tech = Dav(origin, "tech@desk.example", "tech-calendar-secret", authority.ca)
    team = Dav(origin, "team", "team-calendar-secret", authority.ca)
    tech.mkcalendar("/tech@desk.example/support/", "Support")
    team.mkcalendar("/team/shared/", "Team")
    mine, shared = "/tech@desk.example/support/", "/team/shared/"
    # The technician's collection path holds an @, as with Nextcloud or SOGo. The team URL lacks its final slash.
    settings = {"FLUX_PUBLIC_ORIGIN": "https://desk.example",
                "FLUX_CALDAV": json.dumps({"1": {"url": origin + mine, "user": "tech@desk.example",
                                                 "passwordEnv": "CAL_TECH"},
                                           "*": {"url": origin + "/team/shared", "user": "team",
                                                 "passwordEnv": "CAL_TEAM"}}),
                "CAL_TECH": "tech-calendar-secret", "CAL_TEAM": "team-calendar-secret"}
    clock = Clock()
    ws = run.workspace(settings, clock)
    owner = ws.call(ws.initialize("Studio", "Chris"), "login", {})["session"]
    member = ws.call(owner, "issue", dict(name="Sam", role="member", team="Audio", days=0))
    sam = ws.call(member["key"], "login", {})["session"]

    def sync(*keys):
        for key in keys or ("1", "*"):
            result = ws.call(owner, "calsync-now", {"calendar": key})
            run.assertTrue(result["ran"], result)
            run.assertEqual(result["error"], "", result)

    def bookings(rid):
        return [s for s, in ws.db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp", (rid,))]

    def conflicts():
        return ws.call(owner, "calsync-conflicts", {})["conflicts"]

    def book(start, weeks=1, subject="Audio interface drops out"):
        rid = ws.call(sam, "request", {"subject": subject})["id"]
        ws.call(owner, "take", {"id": rid})
        ws.call(owner, "schedule", {"id": rid, "when": start, "weeks": weeks})
        return rid

    def href(folder, rid, start, copy=1):
        return folder + calsync.uid(ws.calsync, rid, start, copy).split("@")[0] + ".ics"

    base = (int(time.time()) // 86400 + 3) * 86400 + 10 * 3600  # 10:00 UTC, far from any clock change.

    run.step("bookings appear in both calendars with the desktop export's UIDs")
    first = book(base, weeks=2)
    sync()
    for dav, folder in ((tech, mine), (team, shared)):
        events = dav.events(folder)
        run.assertEqual(starts(events), [base, base + 7 * 86400])
        run.assertEqual(set(events), {href(folder, first, base), href(folder, first, base + 7 * 86400)})
        for _, data in events.values():
            run.assertIn(f"SUMMARY:FluxDesk support #{first}", data)
            run.assertNotIn("Audio interface", data)
    run.assertEqual([c["error"] for c in ws.call(owner, "calsync-status", {})["calendars"]], ["", ""])

    run.step("a plain UTC move in the calendar app is applied and copied to the team calendar")
    event = href(mine, first, base)
    etag, data = tech.get(event)
    tech.put(event, added(moved(data, base + 3600), "LOCATION:Desk 4", "SEQUENCE:1"), etag)
    sync("1")
    run.assertEqual(bookings(first), [base + 3600, base + 7 * 86400])
    sync("*")
    run.assertEqual(starts(team.events(shared)), [base + 3600, base + 7 * 86400])
    run.assertIn("calendar edit applied", [e["action"] for e in ws.call(owner, "audit", {})["events"]])
    run.assertEqual(conflicts(), [])
    sync()  # Nothing changed since: no conflicts and no writes.
    run.assertEqual(conflicts(), [])

    run.step("a move written with DURATION instead of DTEND is applied too")
    etag, data = tech.get(event)
    data = re.sub(r"DTEND[^\r\n]*", "DURATION:PT30M", moved(data, base + 7200), count=1)
    tech.put(event, data, etag)
    sync("1")
    run.assertEqual(bookings(first)[0], base + 7200)
    run.assertEqual(conflicts(), [])
    etag, data = tech.get(event)
    tech.put(event, re.sub(r"DURATION[^\r\n]*", utc_line("DTEND", base + 5400), moved(data, base + 3600)), etag)
    sync()
    run.assertEqual(bookings(first)[0], base + 3600)

    run.step("an all-day move and a move onto another visit wait for review")
    etag, data = tech.get(event)
    day = lambda s: time.strftime("%Y%m%d", time.gmtime(s))
    data = re.sub(r"DTSTART[^\r\n]*", "DTSTART;VALUE=DATE:" + day(base), data, count=1)
    tech.put(event, re.sub(r"DTEND[^\r\n]*", "DTEND;VALUE=DATE:" + day(base + 86400), data, count=1), etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["proposed"], c["applicable"]) for c in found], [("time", None, False)])
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "workspace"})
    sync("1")
    other_visit = book(base + 6 * 3600, subject="Second request")
    sync("1")
    etag, data = tech.get(event)
    tech.put(event, moved(data, base + 6 * 3600 + 900), etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["proposed"], c["applicable"]) for c in found],
                    [("overlap", base + 6 * 3600 + 900, True)])
    with run.assertRaises(Exception):  # Still overlapping, so the calendar version cannot be applied.
        ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "calendar"})
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "workspace"})
    ws.call(owner, "close", {"id": other_visit})
    sync()
    run.assertEqual(calsync.inspect(tech.get(event)[1], calsync.uid(ws.calsync, first, base)), ("ok", base + 3600))
    run.assertEqual(conflicts(), [])

    run.step("a move saved in local time with a VTIMEZONE waits for review with the right UTC proposal")
    etag, data = tech.get(event)
    tech.put(event, berlin(data, base + 5400), etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["proposed"], c["applicable"]) for c in found], [("zone", base + 5400, True)])
    run.assertEqual(bookings(first)[0], base + 3600)
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "calendar"})
    run.assertEqual(bookings(first)[0], base + 5400)
    sync()
    run.assertEqual(starts(team.events(shared))[0], base + 5400)
    run.assertEqual(conflicts(), [])

    run.step("a longer visit waits for review and keeping the workspace rewrites the event")
    etag, data = tech.get(event)
    tech.put(event, moved(data, base + 5400, base + 9000), etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["applicable"]) for c in found], [("resized", False)])
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "workspace"})
    sync("1")
    run.assertEqual(calsync.inspect(tech.get(event)[1], calsync.uid(ws.calsync, first, base)), ("ok", base + 5400))
    run.assertEqual(conflicts(), [])

    run.step("recurrence and cancellation in the calendar wait for review")
    second_href = href(mine, first, base + 7 * 86400)
    etag, data = tech.get(second_href)
    tech.put(second_href, added(data, "RRULE:FREQ=DAILY;COUNT=3"), etag)
    sync("1")
    run.assertEqual([c["reason"] for c in conflicts()], ["recurrence"])
    ws.call(owner, "calsync-resolve", {"id": conflicts()[0]["id"], "keep": "workspace"})
    sync("1")
    etag, data = tech.get(second_href)
    run.assertNotIn("RRULE", data)
    tech.put(second_href, added(data, "STATUS:CANCELLED"), etag)
    sync("1")
    run.assertEqual([c["reason"] for c in conflicts()], ["cancelled"])
    ws.call(owner, "calsync-resolve", {"id": conflicts()[0]["id"], "keep": "workspace"})
    sync("1")
    run.assertNotIn("CANCELLED", tech.get(second_href)[1])

    run.step("a deletion in the calendar removes the booking only after review")
    etag, _ = tech.get(second_href)
    tech.delete(second_href, etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["applicable"]) for c in found], [("deleted", True)])
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "workspace"})
    sync("1")
    etag, data = tech.get(second_href)  # Written again with If-None-Match.
    run.assertEqual(calsync.inspect(data, calsync.uid(ws.calsync, first, base + 7 * 86400)),
                    ("ok", base + 7 * 86400))
    tech.delete(second_href, etag)
    sync("1")
    found = conflicts()
    run.assertEqual([(c["reason"], c["applicable"]) for c in found], [("deleted", True)])
    run.assertEqual(len(bookings(first)), 2)
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "calendar"})
    run.assertEqual(bookings(first), [base + 5400])
    sync()
    run.assertEqual(starts(team.events(shared)), [base + 5400])

    run.step("edits on both sides: the second calendar's ETag no longer matches and it waits for review")
    team_event = href(shared, first, base)
    etag, data = tech.get(event)
    tech.put(event, moved(data, base + 9000), etag)
    etag, data = team.get(team_event)
    team.put(team_event, moved(data, base + 12600), etag)
    sync("1")
    run.assertEqual(bookings(first), [base + 9000])
    sync("*")
    found = conflicts()
    run.assertEqual([(c["calendar"], c["reason"], c["proposed"]) for c in found], [("*", "both", base + 12600)])
    ws.call(owner, "calsync-resolve", {"id": found[0]["id"], "keep": "workspace"})
    sync("*")
    run.assertEqual(starts(team.events(shared)), [base + 9000])

    run.step("an interrupted run whose event already exists is written again with If-Match")
    second = book(base + 2 * 86400)
    sync()
    with ws.lock, ws.db:
        ws.db.execute("UPDATE calendar_events SET present=0, etag='', state='push' WHERE ticket=?", (second,))
    sync()
    run.assertEqual(conflicts(), [])
    run.assertEqual(starts(tech.events(mine)), [base + 9000, base + 2 * 86400])
    run.assertEqual(ws.db.execute("SELECT COUNT(*) FROM calendar_events WHERE ticket=? AND present=1 AND etag!=''",
                                  (second,)).fetchone()[0], 2)

    run.step("while the calendar server is down, changes wait and the error is reported")
    radicale_server.stop()
    ws.call(owner, "schedule", {"id": second, "when": base + 3 * 86400, "weeks": 1})
    result = ws.call(owner, "calsync-now", {"calendar": "1"})
    run.assertFalse(result["ran"])
    run.assertEqual((result["error"], result["failures"]),
                    ("The calendar is unreachable or sent an invalid response.", 1))
    run.assertGreater(result["next"], int(clock()) + 60)
    calsync.tick(ws)  # Not due yet: nothing happens.
    run.assertEqual(ws.call(owner, "calsync-status", {})["calendars"][0]["failures"], 1)

    run.step("after a restart of the calendar server and of the workspace, the backlog is written")
    radicale_server.start()
    ws.db.close()
    ws = run.workspace(settings, clock)
    owner = owner_session(ws)
    clock.offset += 400
    calsync.tick(ws)
    statuses = {c["calendar"]: c for c in ws.call(owner, "calsync-status", {})["calendars"]}
    run.assertEqual({k: (c["error"], c["failures"], c["pending"]) for k, c in statuses.items()},
                    {"1": ("", 0, 0), "*": ("", 0, 0)})
    run.assertEqual(starts(tech.events(mine)), [base + 9000, base + 3 * 86400])
    run.assertEqual(starts(team.events(shared)), [base + 9000, base + 3 * 86400])
    run.assertEqual(conflicts(), [])

    run.step("a wrong calendar password and an untrusted certificate are reported, never ignored")
    bad = dict(settings, CAL_TECH="wrong-password")
    other = run.workspace(bad, clock, path="other.sqlite")
    other_owner = other.call(other.initialize("Other", "Olga"), "login", {})["session"]
    result = other.call(other_owner, "calsync-now", {"calendar": "1"})
    run.assertEqual((result["ran"], result["error"]), (True, ""))  # Nothing to write or read yet: no request.
    other_member = other.call(other_owner, "issue", dict(name="Kim", role="member", team="Audio", days=0))
    rid = other.call(other.call(other_member["key"], "login", {})["session"], "request", {"subject": "Mic"})["id"]
    other.call(other_owner, "take", {"id": rid})
    other.call(other_owner, "schedule", {"id": rid, "when": base + 5 * 86400, "weeks": 1})
    result = other.call(other_owner, "calsync-now", {"calendar": "1"})
    run.assertEqual((result["ran"], result["error"], result["pending"]),
                    (False, "The calendar answered HTTP 401.", 1))
    stranger = authority.stranger()
    cert, key = authority.issue("untrusted", ["localhost"], [LOOPBACK], authority=stranger)
    radicale_server.args = [str(a) for a in args(cert, key)]
    radicale_server.restart()
    result = ws.call(owner, "calsync-now", {"calendar": "1"})
    run.assertEqual(result["error"], "The calendar is unreachable or sent an invalid response.")
    radicale_server.args = [str(a) for a in args(authority.server, authority.server_key)]
    radicale_server.restart()

    run.step("closing the ticket removes its events from both calendars")
    ws.call(owner, "close", {"id": first})
    ws.call(owner, "close", {"id": second})
    clock.offset += 4000
    calsync.tick(ws)
    sync()
    run.assertEqual(tech.events(mine), {})
    run.assertEqual(team.events(shared), {})
    run.assertEqual(ws.db.execute("SELECT COUNT(*) FROM calendar_events").fetchone()[0], 0)
