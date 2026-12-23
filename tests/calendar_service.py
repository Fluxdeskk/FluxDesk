import hashlib
import itertools
import json
import pathlib
import re
import sys
import tempfile
import time
import unittest
import zoneinfo
from datetime import datetime
from urllib.parse import unquote, urlsplit
from xml.etree import ElementTree
from xml.sax.saxutils import escape

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import calsync

CONFIG = {"FLUX_PUBLIC_ORIGIN": "https://desk.test",
          "FLUX_CALDAV": json.dumps({"1": {"url": "https://cal.test/dav/chris", "user": "chris", "passwordEnv": "CAL_CHRIS"},
                                     "*": {"url": "https://cal.test/dav/team/", "user": "team", "passwordEnv": "CAL_TEAM"}}),
          "CAL_CHRIS": "first-secret-value", "CAL_TEAM": "second-secret-value",
          "FLUX_GROUP_PARENTS": '{"Mix":"Audio"}'}


def stamp(seconds):
    return time.strftime("%Y%m%dT%H%M%SZ", time.gmtime(seconds))


def desktop_uid(origin, ticket, start):
    # src/calendar.cpp: SHA-256 of the origin, first 16 hex digits, ticket and UTC start.
    return hashlib.sha256(origin.encode()).hexdigest()[:16] + f"-{ticket}-{stamp(start)}@fluxdesk"


class FakeCalDAV:
    """Calendar collections in memory with strong ETags and conditional writes."""

    def __init__(self, ws):
        self.ws, self.items, self.calls, self.version, self.down = ws, {}, [], 0, None

    def tag(self):
        self.version += 1
        return f'"v{self.version}"'

    def __call__(self, method, url, headers, body=None):
        assert not self.ws.lock.locked(), "Calendar I/O while holding the workspace lock"
        assert headers["Authorization"].startswith("Basic ") and url.startswith("https://cal.test/dav/")
        if self.down == "offline":
            raise OSError("offline")
        if self.down:
            return self.down, {}, b""
        path = unquote(urlsplit(url).path)
        self.calls.append((method, path, headers))
        current = self.items.get(path)
        if method == "PUT":
            if headers.get("If-None-Match") == "*" and current:
                return 412, {}, b""
            if "If-Match" in headers and (not current or current[0] != headers["If-Match"]):
                return 412, {}, b""
            self.items[path] = (self.tag(), body.decode())
            return (204 if current else 201), {"etag": self.items[path][0]}, b""
        if method == "DELETE":
            if not current:
                return 404, {}, b""
            if "If-Match" in headers and current[0] != headers["If-Match"]:
                return 412, {}, b""
            del self.items[path]
            return 204, {}, b""
        if method == "GET":
            return (200, {"etag": current[0]}, current[1].encode()) if current else (404, {}, b"")
        assert method == "REPORT" and headers["Depth"] == "1"
        parts = []
        for href in ElementTree.fromstring(body).iter("{DAV:}href"):
            item = self.items.get(unquote(href.text))
            if item:
                parts.append(f"<D:response><D:href>{escape(href.text)}</D:href><D:propstat><D:prop><D:getetag>"
                             f"{escape(item[0])}</D:getetag><C:calendar-data>{escape(item[1])}</C:calendar-data>"
                             "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>")
            else:
                parts.append(f"<D:response><D:href>{escape(href.text)}</D:href>"
                             "<D:status>HTTP/1.1 404 Not Found</D:status></D:response>")
        return 207, {}, ('<?xml version="1.0" encoding="utf-8"?><D:multistatus xmlns:D="DAV:" '
                         'xmlns:C="urn:ietf:params:xml:ns:caldav">' + "".join(parts) + "</D:multistatus>").encode()

    def edit(self, path, start=None, end=None, *, add=(), replace=()):
        """Change an event as a calendar app would and give it a new ETag."""
        text = self.items[path][1]
        if start is not None:
            text = re.sub(r"DTSTART:\d{8}T\d{6}Z", "DTSTART:" + stamp(start), text)
            text = re.sub(r"DTEND:\d{8}T\d{6}Z", "DTEND:" + stamp(start + 1800 if end is None else end), text)
        for old, new in replace:
            text = re.sub(old, new, text)
        for line in add:
            text = text.replace("END:VEVENT", line + "\r\nEND:VEVENT")
        self.items[path] = (self.tag(), text)

    def writes(self, path):
        return [(m, h.get("If-Match"), h.get("If-None-Match")) for m, p, h in self.calls if p == path and m != "REPORT"]


class Calendars(unittest.TestCase):
    def setUp(self):
        self.now = 1800000000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.db = pathlib.Path(temp.name) / "calendar.sqlite"
        self.ws = Workspace(self.db, lambda: self.now, CONFIG)
        self.addCleanup(self.ws.db.close)
        self.fake = FakeCalDAV(self.ws)
        self.ws.calsync.transport = self.fake
        self.master = self.ws.initialize("Studio", "Chris")
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.sue = self.issue("Sue", "guest", "Audio")
        self.bob = self.issue("Bob", "member", "Audio")

    def issue(self, name, role, group, **extra):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=group, days=1, **extra))
        user["key"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)

    def book(self, requester, when, weeks=1):
        rid = self.call(requester, "request", subject="Fix audio")["id"]
        self.call(self.owner, "take", id=rid)
        self.call(self.owner, "schedule", id=rid, when=when, weeks=weeks)
        return rid

    def bookings(self, rid):
        return [s for s, in self.ws.db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp", (rid,))]

    def events(self, folder):
        return {p: data for p, (_, data) in self.fake.items.items() if p.startswith(folder)}

    def path(self, folder, rid, start):
        return folder + desktop_uid("https://desk.test", rid, start).split("@")[0] + ".ics"

    def starts(self, folder):
        return sorted(int(calsync.utc(m)) for data in self.events(folder).values()
                      for m in re.findall(r"DTSTART:(\d{8}T\d{6}Z)", data))

    def later(self, seconds=301):
        self.now += seconds
        calsync.tick(self.ws)

    def test_push_reschedule_and_close(self):
        start = self.now + 3600
        rid = self.book(self.sue, start, 2)
        calsync.tick(self.ws)
        self.assertEqual(self.starts("/dav/chris/"), [start, start + 604800])
        self.assertEqual(self.starts("/dav/team/"), [start, start + 604800])
        body = self.events("/dav/chris/")[self.path("/dav/chris/", rid, start)]
        for line in ("BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//FluxDesk//Support//EN",
                     "UID:" + desktop_uid("https://desk.test", rid, start), "DTSTART:" + stamp(start),
                     "DTEND:" + stamp(start + 1800), f"SUMMARY:FluxDesk support #{rid}", "END:VCALENDAR"):
            self.assertIn(line + "\r\n", body)
        self.assertNotIn("Fix audio", body)
        self.assertTrue(all(nomatch == "*" for m, _, nomatch in self.fake.writes(self.path("/dav/chris/", rid, start))))
        self.call(self.owner, "schedule", id=rid, when=start + 7200, weeks=1)
        calsync.tick(self.ws)
        self.assertEqual(self.starts("/dav/chris/"), [start + 7200])
        self.assertEqual(self.starts("/dav/team/"), [start + 7200])
        self.assertIn(("DELETE", '"v1"', None), self.fake.writes(self.path("/dav/chris/", rid, start)))
        self.call(self.owner, "close", id=rid)
        calsync.tick(self.ws)
        self.assertFalse(self.events("/dav/"))
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM calendar_events").fetchone()[0], 0)
        for secret in (b"first-secret-value", b"second-secret-value"):
            self.assertNotIn(secret, self.db.read_bytes())

    def test_calendar_move_is_applied(self):
        start = self.now + 3600
        rid = self.book(self.sue, start)
        calsync.tick(self.ws)
        mine, team = self.path("/dav/chris/", rid, start), self.path("/dav/team/", rid, start)
        self.fake.edit(mine, start + 5400, add=["LOCATION:Desk 4", "BEGIN:VALARM", "TRIGGER:-PT15M",
                                               "ACTION:DISPLAY", "DESCRIPTION:Soon", "END:VALARM"])
        self.later()
        self.assertEqual(self.bookings(rid), [start + 5400])
        self.assertEqual(self.starts("/dav/team/"), [start + 5400])
        self.assertIn(mine, self.fake.items)
        self.assertEqual(self.fake.writes(team)[-1][0:2], ("PUT", '"v2"'))
        self.assertEqual(self.call(self.sue, "directory")["requests"][0]["appointment"], start + 5400)
        events = [e for e in self.call(self.owner, "audit")["events"] if e["action"] == "calendar edit applied"]
        self.assertEqual(events[0]["detail"], f"{rid} · {start} → {start + 5400} · calendar 1")
        self.assertEqual(events[0]["actor"], "Chris")
        calls = len(self.fake.calls)
        self.later()
        self.assertEqual({m for m, _, _ in self.fake.calls[calls:]}, {"REPORT"})
        # Back to the original time: the same event moves again instead of a delete and a copy.
        self.call(self.owner, "schedule", id=rid, when=start, weeks=1)
        calsync.tick(self.ws)
        self.assertEqual(self.starts("/dav/chris/"), [start])
        self.assertNotIn("DELETE", [m for m, _, _ in self.fake.writes(mine)])
        self.assertFalse(self.call(self.owner, "calsync-conflicts")["conflicts"])

    def test_conflicting_move_waits_for_review(self):
        start = self.now + 3600
        first = self.book(self.sue, start)
        second = self.book(self.bob, start + 7200)
        calsync.tick(self.ws)
        mine = self.path("/dav/chris/", first, start)
        self.fake.edit(mine, start + 7800)
        self.later()
        self.assertEqual(self.bookings(first), [start])
        items = self.call(self.owner, "calsync-conflicts")["conflicts"]
        self.assertEqual([(c["ticket"], c["reason"], c["proposed"], c["applicable"]) for c in items],
                         [(first, "overlap", start + 7800, True)])
        self.assertRaises(Error, self.call, self.bob, "calsync-conflicts")
        calls = len(self.fake.calls)
        self.later()
        self.assertNotIn(mine, [p for m, p, _ in self.fake.calls[calls:] if m != "REPORT"])
        self.call(self.owner, "calsync-resolve", id=items[0]["id"], keep="workspace")
        calsync.tick(self.ws)
        self.assertIn("DTSTART:" + stamp(start) + "\r\n", self.fake.items[mine][1])
        self.assertFalse(self.call(self.owner, "calsync-conflicts")["conflicts"])
        self.assertRaises(Error, self.call, self.owner, "calsync-resolve", id=items[0]["id"], keep="workspace")
        # Once the other visit is gone, the calendar time can be accepted.
        self.fake.edit(mine, start + 7800)
        self.later()
        conflict = self.call(self.owner, "calsync-conflicts")["conflicts"][0]
        self.assertRaises(Error, self.call, self.owner, "calsync-resolve", id=conflict["id"], keep="calendar")
        self.call(self.owner, "close", id=second)
        self.assertEqual(self.call(self.owner, "calsync-resolve", id=conflict["id"], keep="calendar")["outcome"], "calendar")
        self.assertEqual(self.bookings(first), [start + 7800])
        calsync.tick(self.ws)
        self.assertEqual(self.starts("/dav/team/"), [start + 7800])
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        self.assertEqual(actions.count("calendar conflict resolved"), 2)

    def test_deleted_event_needs_review(self):
        start = self.now + 3600
        rid = self.book(self.sue, start)
        calsync.tick(self.ws)
        mine = self.path("/dav/chris/", rid, start)
        del self.fake.items[mine]
        self.later()
        self.assertEqual(self.bookings(rid), [start])
        conflict = self.call(self.owner, "calsync-conflicts")["conflicts"][0]
        self.assertEqual((conflict["reason"], conflict["proposed"], conflict["applicable"]), ("deleted", None, True))
        self.call(self.owner, "calsync-resolve", id=conflict["id"], keep="workspace")
        calsync.tick(self.ws)
        self.assertIn(mine, self.fake.items)
        self.assertEqual(self.fake.writes(mine)[-1], ("PUT", None, "*"))
        del self.fake.items[mine]
        self.later()
        conflict = self.call(self.owner, "calsync-conflicts")["conflicts"][0]
        self.call(self.owner, "calsync-resolve", id=conflict["id"], keep="calendar")
        self.assertEqual(self.bookings(rid), [])
        calsync.tick(self.ws)
        self.assertFalse(self.events("/dav/"))
        self.assertIn("calendar deletion accepted", [e["action"] for e in self.call(self.owner, "audit")["events"]])

    def test_changed_details_are_refreshed_before_writing(self):
        start = self.now + 3600
        rid = self.book(self.sue, start)
        calsync.tick(self.ws)
        mine, team = self.path("/dav/chris/", rid, start), self.path("/dav/team/", rid, start)
        self.fake.edit(mine, start + 3600)
        self.fake.edit(team, add=["LOCATION:Room 4"])
        self.now += 301
        self.assertTrue(calsync.sync(self.ws, "1"))
        self.assertTrue(calsync.sync(self.ws, "*"))
        self.assertEqual([m for m, _, _ in self.fake.writes(team)][-3:], ["PUT", "GET", "PUT"])
        self.assertIn("DTSTART:" + stamp(start + 3600) + "\r\n", self.fake.items[team][1])
        self.assertFalse(self.call(self.owner, "calsync-conflicts")["conflicts"])
        # A time changed in both places waits for a decision.
        self.fake.edit(mine, start + 5400)
        self.fake.edit(team, start + 9000)
        self.now += 301
        self.assertTrue(calsync.sync(self.ws, "1"))
        self.assertTrue(calsync.sync(self.ws, "*"))
        conflict = self.call(self.owner, "calsync-conflicts")["conflicts"][0]
        self.assertEqual((conflict["calendar"], conflict["reason"], conflict["proposed"]), ("*", "both", start + 9000))
        self.assertEqual(self.bookings(rid), [start + 5400])

    def test_unusual_edits_wait_for_review(self):
        start = self.now + 3600
        rid = self.book(self.sue, start)
        calsync.tick(self.ws)
        mine = self.path("/dav/chris/", rid, start)
        edits = []
        try:
            # Windows has no time zone database unless the tzdata package is installed.
            berlin = zoneinfo.ZoneInfo("Europe/Berlin")
            local = lambda t: datetime.fromtimestamp(t, berlin).strftime("%Y%m%dT%H%M%S")
            edits.append(("zone", start + 3600, dict(replace=[
                (r"DTSTART:\S+", "DTSTART;TZID=Europe/Berlin:" + local(start + 3600)),
                (r"DTEND:\S+", "DTEND;TZID=Europe/Berlin:" + local(start + 5400))])))
        except zoneinfo.ZoneInfoNotFoundError:
            pass
        edits += [
            ("recurrence", start, dict(add=["RRULE:FREQ=WEEKLY;COUNT=3"])),
            ("resized", start, dict(replace=[(r"DTEND:\S+", "DTEND:" + stamp(start + 3600))])),
            ("time", None, dict(replace=[(r"DTSTART:\S+", "DTSTART:" + stamp(start)[:-1])])),
            ("time", None, dict(replace=[(r"DTSTART:\S+", "DTSTART;VALUE=DATE:" + stamp(start)[:8])])),
            ("cancelled", None, dict(add=["STATUS:CANCELLED"])),
            ("invalid", None, dict(replace=[(r"UID:\S+", "UID:someone-else")])),
            ("window", start - 7200, dict(replace=[(r"DTSTART:\S+", "DTSTART:" + stamp(start - 7200)),
                                                   (r"DTEND:\S+", "DTEND:" + stamp(start - 5400))])),
        ]
        for reason, proposed, change in edits:
            with self.subTest(reason=reason):
                self.fake.edit(mine, **change)
                self.later()
                conflict = self.call(self.owner, "calsync-conflicts")["conflicts"][0]
                self.assertEqual((conflict["reason"], conflict["proposed"]), (reason, proposed))
                self.assertEqual(self.bookings(rid), [start])
                if reason == "zone":
                    self.call(self.owner, "calsync-resolve", id=conflict["id"], keep="calendar")
                    self.assertEqual(self.bookings(rid), [start + 3600])
                    self.call(self.owner, "schedule", id=rid, when=start, weeks=1)
                else:
                    if reason != "window":
                        self.assertRaises(Error, self.call, self.owner, "calsync-resolve", id=conflict["id"], keep="calendar")
                    self.call(self.owner, "calsync-resolve", id=conflict["id"], keep="workspace")
                calsync.tick(self.ws)
                self.assertEqual(calsync.inspect(self.fake.items[mine][1], desktop_uid("https://desk.test", rid, start)),
                                 ("ok", start))

    def test_access_status_and_manual_sync(self):
        start = self.now + 3600
        rid = self.book(self.sue, start)
        self.assertRaises(Error, self.call, self.bob, "calsync-status")
        outside = self.issue("Mix Lead", "admin", "Mix", scope="Mix")
        inside = self.issue("Audio Lead", "admin", "Audio", scope="Audio")
        self.assertRaises(Error, self.call, outside, "calsync-status")
        self.assertRaises(Error, self.call, outside, "calsync-now", calendar="*")
        result = self.call(self.owner, "calsync-now")
        self.assertEqual((result["calendar"], result["ran"], result["events"], result["pending"]), ("1", True, 1, 0))
        self.assertEqual(self.call(self.owner, "calsync-now", calendar="*")["events"], 1)
        self.assertEqual({c["calendar"] for c in self.call(self.owner, "calsync-status")["calendars"]}, {"1", "*"})
        self.assertEqual(self.call(self.owner, "directory")["features"]["calsync"],
                         {"calendar": True, "shared": True, "conflicts": 0})
        del self.fake.items[self.path("/dav/chris/", rid, start)]
        self.call(self.owner, "calsync-now")
        self.assertEqual(self.call(outside, "calsync-conflicts")["conflicts"], [])
        conflict = self.call(inside, "calsync-conflicts")["conflicts"][0]
        self.assertRaises(Error, self.call, outside, "calsync-resolve", id=conflict["id"], keep="workspace")
        self.assertRaises(Error, self.call, inside, "calsync-resolve", id=conflict["id"], keep="later")
        self.assertEqual(self.call(inside, "calsync-resolve", id=conflict["id"], keep="workspace")["outcome"], "workspace")
        self.assertNotIn("calsync", self.call(self.sue, "directory")["features"])

    def test_unreachable_calendar_backs_off(self):
        start = self.now + 3600
        self.book(self.sue, start)
        self.fake.down = "offline"
        calsync.tick(self.ws)
        status = {c["calendar"]: c for c in self.call(self.owner, "calsync-status")["calendars"]}
        self.assertEqual((status["1"]["failures"], status["1"]["next"]), (1, self.now + 120))
        self.assertIn("unreachable", status["1"]["error"])
        self.fake.down = None
        calsync.tick(self.ws)
        self.assertFalse(self.fake.calls)
        self.fake.down = 401
        self.now += 121
        calsync.tick(self.ws)
        self.assertEqual(self.call(self.owner, "calsync-status")["calendars"][0]["error"], "The calendar answered HTTP 401.")
        self.fake.down = None
        self.now += 241
        calsync.tick(self.ws)
        status = self.call(self.owner, "calsync-status")["calendars"]
        self.assertEqual([(c["error"], c["failures"], c["events"]) for c in status], [("", 0, 1), ("", 0, 1)])

    def test_responses_and_configuration(self):
        self.assertRaises(ValueError, calsync.multistatus,
                          b'<?xml version="1.0"?><!DOCTYPE x [<!ENTITY a "b">]><D:multistatus xmlns:D="DAV:"/>')
        found = calsync.multistatus(b'<D:multistatus xmlns:D="DAV:"><D:response><D:href>https://cal.test/a%20b.ics</D:href>'
                                    b'<D:propstat><D:prop/><D:status>HTTP/1.1 404 Not Found</D:status></D:propstat>'
                                    b'</D:response></D:multistatus>')
        self.assertEqual(found, {"/a b.ics": None})
        for data in (b'<?xml version="1.0" encoding="x-unknown"?><D:multistatus xmlns:D="DAV:"/>',
                     b'<D:multistatus xmlns:D="DAV:"><D:response></D:multistatus>'):
            self.assertRaises(ValueError, calsync.multistatus, data)
        self.assertEqual(calsync.inspect(b"BEGIN:VEVENT\r\nEND:VEVENT\r\n", "x"), ("invalid", None))
        self.assertEqual(calsync.utc("20270230T100000Z"), None)
        self.assertIsNone(calsync.zoned("Europe/Berlin", "20270328T023000"))
        self.assertIsNone(calsync.zoned("../../etc/passwd", "20270101T100000"))
        ws = Workspace(":memory:", config={})
        self.addCleanup(ws.db.close)
        self.assertIsNone(ws.calsync)
        owner = ws.call(ws.initialize("Plain", "Owner"), "login", {})["session"]
        with self.assertRaises(Error) as missing:
            ws.call(owner, "calsync-status", {})
        self.assertEqual(missing.exception.status, 404)
        entry = {"url": "https://cal.test/dav/a/", "user": "a", "passwordEnv": "CAL_A"}
        for change in ({"FLUX_PUBLIC_ORIGIN": ""}, {"FLUX_PUBLIC_ORIGIN": "https://desk.test/path"},
                       {"FLUX_CALDAV": "{}"}, {"FLUX_CALDAV": "[1]"}, {"FLUX_CALDAV": "{"},
                       {"FLUX_CALDAV": json.dumps({"0": entry})},
                       {"FLUX_CALDAV": json.dumps({"2": dict(entry, url="http://cal.test/dav/a/")})},
                       {"FLUX_CALDAV": json.dumps({"2": dict(entry, user="a:b")})},
                       {"FLUX_CALDAV": json.dumps({"2": dict(entry, passwordEnv="CAL_MISSING")})},
                       {"FLUX_CALDAV": json.dumps({"2": dict(entry, extra=1)})},
                       {"FLUX_CALDAV": json.dumps({"2": entry, "3": dict(entry, url="https://cal.test/dav/a")})}):
            with self.subTest(change=change), self.assertRaises(Error):
                Workspace(":memory:", config=dict(CONFIG, CAL_A="secret", **change))

    def test_declarations_refused_in_any_encoding(self):
        body = ('<D:multistatus xmlns:D="DAV:" xmlns:C="urn:ietf:params:xml:ns:caldav"><D:response>'
                '<D:href>/dav/chris/a.ics</D:href><D:propstat><D:prop><D:getetag>"v1"</D:getetag>'
                '<C:calendar-data>{}</C:calendar-data></D:prop><D:status>HTTP/1.1 200 OK</D:status>'
                '</D:propstat></D:response></D:multistatus>')
        dtd = '<!DOCTYPE D:multistatus [<!ENTITY e "BEGIN:VCALENDAR">]>'
        for codec, bom, declared in itertools.product(("utf-8", "utf-16-le", "utf-16-be", "utf-32-le", "utf-32-be"),
                                                      ("", "\ufeff"), (False, True)):
            head = bom + (f'<?xml version="1.0" encoding="{codec[:6].upper()}"?>' if declared else "")
            with self.subTest(codec=codec, bom=bool(bom), declared=declared):
                self.assertRaises(ValueError, calsync.multistatus, (head + dtd + body.format("&e;")).encode(codec))
                if "32" not in codec:  # Expat reads no UTF-32 at all.
                    found = calsync.multistatus((head + body.format("<![CDATA[BEGIN:VCALENDAR]]>")).encode(codec))
                    self.assertEqual(found, {"/dav/chris/a.ics": ('"v1"', "BEGIN:VCALENDAR")})


if __name__ == "__main__":
    unittest.main()
