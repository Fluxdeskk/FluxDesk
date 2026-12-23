import hashlib
import io
import json
import pathlib
import sys
import tempfile
import tracemalloc
import unittest
from urllib.error import HTTPError

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import fleet, vulns

PARENTS = '{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'
PUBLIC = (b"-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEAGb9ECWmEzf6FQbrBZ9w7lshQhqowtrbLDFw4rXAxZuE=\n"
          b"-----END PUBLIC KEY-----\n")
CRITICAL = "CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:U/C:H/I:H/A:H"
OSV = [
    {"id": "GHSA-1111-2222-3333", "summary": "Remote code execution in Example Viewer", "aliases": ["CVE-2026-0001"],
     "severity": [{"type": "CVSS_V3", "score": CRITICAL}],
     "references": [{"type": "WEB", "url": "http://insecure.example/x"}, {"type": "ADVISORY", "url": "https://advisories.example/1"}],
     "affected": [{"package": {"ecosystem": "Windows", "name": "Example Viewer"},
                   "ranges": [{"type": "ECOSYSTEM", "events": [{"introduced": "4.0"}, {"fixed": "4.2.1"}]},
                              {"type": "GIT", "repo": "https://git.example/viewer", "events": [{"introduced": "abc123"}]}]}]},
    {"id": "OSV-2026-2", "details": "Heap overflow\nin the parser.", "database_specific": {"severity": "MODERATE"},
     "affected": [{"package": {"ecosystem": "npm", "name": "Steam"},
                   "ranges": [{"type": "SEMVER", "events": [{"introduced": "0"}, {"fixed": "2.0.0-rc.2"}]}]}]},
    {"id": "OSV-OS-1", "summary": "Kernel flaw", "affected": [{"package": {"ecosystem": "OS", "name": "macOS"},
     "ranges": [{"type": "ECOSYSTEM", "events": [{"introduced": "14.0"}, {"fixed": "14.6.1"}]}]}]},
    {"id": "OSV-OLD", "withdrawn": "2026-01-01T00:00:00Z", "affected": [{"package": {"name": "Steam"}, "versions": ["1.9.0"]}]},
    {"id": "bad id", "affected": [{"package": {"name": "Steam"}, "versions": ["1.9.0"]}]},
    {"id": "NO-AFFECTED"},
    {"id": "NO-START", "affected": [{"package": {"name": "Tool"}, "ranges": [{"type": "ECOSYSTEM", "events": [{"fixed": "1"}]}]}]},
    {"id": "BAD-VERSION", "affected": [{"package": {"name": "Tool"}, "ranges": [{"type": "ECOSYSTEM",
                                                                                  "events": [{"introduced": "$(reboot)"}]}]}]},
    {"id": "BAD-TYPE", "severity": 5, "affected": []}]
SIMPLE = {"advisories": [
    {"id": "ACME-1", "software": "Office", "fixed": "16.0.2", "severity": "critical", "summary": "Macro bypass",
     "aliases": ["CVE-2026-0002"], "url": "https://acme.example/1"},
    {"id": "ACME-2", "os": "Windows", "lastAffected": "10.0.19045", "severity": "low", "summary": "Old build"},
    {"id": "ACME-3", "software": "Office", "colour": "red"},
    {"id": "ACME-4", "software": "Office", "os": "Windows", "fixed": "1"},
    {"id": "ACME-5", "software": "Office"}]}


class Versions(unittest.TestCase):
    def order(self, *values, scheme="dotted"):
        parsed = [vulns.version(v) for v in values]
        for older, newer in zip(parsed, parsed[1:]):
            self.assertEqual(vulns.compare(older, newer, scheme), -1, (values, scheme))
            self.assertEqual(vulns.compare(newer, older, scheme), 1, (values, scheme))

    def test_comparison(self):
        self.order("10.0.19045", "10.0.22631", "10.0.22631.4602")
        self.order("1.9", "1.10", "1.10.1")
        self.order("1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11",
                   "1.0.0-rc.1", "1.0.0", scheme="semver")
        self.order("2.0.0-rc.1", "2.0.0", "2.0.1")
        self.order("1.0.dev1", "1.0a1", "1.0b2", "1.0rc1", "1.0", "1.0.post1")
        self.order("1.1.1", "1.1.1a", "1.1.1w", "3.0.0")
        self.order("9.3", "9.3p1", "9.3p2", "9.4")
        self.order("2.0~rc1", "2.0", "2.0+deb12u1", "1:0.5")
        self.order("3.0.2-0ubuntu1.10", "3.0.2-0ubuntu1.12")
        self.order("115.12.0", "115.12.0esr", "128.0.3")
        self.order("v1.2.0", "1.2.1")
        same = lambda a, b: vulns.compare(vulns.version(a), vulns.version(b))
        self.assertEqual(same("14.0", "14"), 0)
        self.assertEqual(same("1.0.0+build.5", "1.0.0"), 1)
        self.assertEqual(vulns.compare(vulns.version("1.0.0+build.5"), vulns.version("1.0.0"), "semver"), 0)
        for invalid in ("", "beta", "1" * 70, "1;rm -rf /", None, 7, "1.0\x00"):
            self.assertIsNone(vulns.version(invalid), invalid)

    def test_ranges(self):
        events = lambda *pairs: [(kind, vulns.ZERO if kind == "introduced" and value == "0" else vulns.version(value), value)
                                 for kind, value in pairs]
        check = lambda value, spans, versions=(): vulns.affected(vulns.version(value), spans,
                                                                [vulns.version(v) for v in versions])
        two = [("dotted", events(("fixed", "2.5"), ("introduced", "2.0"), ("introduced", "0"), ("fixed", "1.0")))]
        self.assertEqual(check("0.5", two), (True, "1.0"))
        self.assertEqual(check("1.5", two), (False, ""))
        self.assertEqual(check("2.1", two), (True, "2.5"))
        self.assertEqual(check("2.5", two), (False, ""))
        last = [("dotted", events(("introduced", "1.0"), ("last_affected", "1.4")))]
        self.assertEqual([check(v, last)[0] for v in ("0.9", "1.0", "1.4", "1.4.1")], [False, True, True, False])
        limit = [("dotted", events(("introduced", "0"), ("limit", "3.0")))]
        self.assertEqual([check(v, limit)[0] for v in ("2.9", "3.0", "4")], [True, False, False])
        semver = [("semver", events(("introduced", "0"), ("fixed", "2.0.0-rc.2")))]
        self.assertEqual([check(v, semver)[0] for v in ("1.9.0", "2.0.0-rc.1", "2.0.0-rc.2", "2.0.0")],
                         [True, True, False, False])
        self.assertEqual(check("5.1", [], ["5.0", "5.1.0"]), (True, ""))

    def test_severity(self):
        self.assertEqual(vulns.cvss3(CRITICAL), 9.8)
        self.assertEqual(vulns.cvss3("CVSS:3.1/AV:N/AC:L/PR:N/UI:R/S:C/C:L/I:L/A:N"), 6.1)
        self.assertEqual(vulns.cvss3("CVSS:3.0/AV:P/AC:H/PR:H/UI:R/S:U/C:N/I:N/A:N"), 0.0)
        for invalid in ("CVSS:2.0/AV:N", "CVSS:3.1/AV:X/AC:L/PR:N/UI:N/S:U/C:H/I:H/A:H", None, "CVSS:3.1/AV:N"):
            self.assertIsNone(vulns.cvss3(invalid), invalid)
        self.assertEqual([vulns.level(s) for s in (0, 3.9, 4, 6.9, 7, 8.9, 9, 10)],
                         ["none", "low", "medium", "medium", "high", "high", "critical", "critical"])

    def test_parsing(self):
        advisories, skipped = vulns.parse(json.dumps(OSV).encode())
        self.assertEqual(skipped, 5)
        found = {a["id"]: a for a in advisories}
        self.assertEqual(sorted(found), ["GHSA-1111-2222-3333", "OSV-2026-2", "OSV-OS-1"])
        viewer = found["GHSA-1111-2222-3333"]
        self.assertEqual((viewer["severity"], viewer["score"], viewer["url"]), ("critical", 9.8, "https://advisories.example/1"))
        self.assertEqual(viewer["products"][0]["ranges"], [["dotted", [["introduced", "4.0"], ["fixed", "4.2.1"]]]])
        self.assertEqual((found["OSV-2026-2"]["severity"], found["OSV-2026-2"]["summary"]), ("medium", "Heap overflow"))
        self.assertEqual((found["OSV-OS-1"]["severity"], found["OSV-OS-1"]["products"][0]["target"]), ("unknown", "os"))
        advisories, skipped = vulns.parse(json.dumps(SIMPLE).encode())
        self.assertEqual(([a["id"] for a in advisories], skipped), (["ACME-1", "ACME-2"], 3))
        self.assertEqual(vulns.parse(json.dumps({"vulns": OSV[:1]}).encode())[0][0]["id"], "GHSA-1111-2222-3333")
        self.assertEqual(vulns.parse(json.dumps(OSV[2]).encode())[0][0]["id"], "OSV-OS-1")
        self.assertRaises(vulns.Problem, vulns.parse, json.dumps({"advisories": [{}] * 20001}).encode())
        self.assertRaises(ValueError, vulns.parse, b"{not json")
        self.assertEqual(vulns.parse(b'{"advisories": "none"}'.replace(b'"none"', b"[]")), ([], 0))


class Limits(unittest.TestCase):
    def build(self, items, *room):
        advisories, _ = vulns.parse(json.dumps({"advisories": items}).encode())
        rows = [(a["id"], p["target"], p["key"], json.dumps({"ranges": p["ranges"], "versions": p["versions"]}),
                 a["severity"]) for a in advisories for p in a["products"]]
        tracemalloc.start()
        try:
            index = vulns.build(rows, [], *room)
            return index, tracemalloc.get_traced_memory()[0]
        finally:
            tracemalloc.stop()

    def test_listed_versions_stay_compact(self):
        # One name with 20 advisories that list 5,000 versions each: 100,000 versions in 0.6 MiB of JSON.
        index, size = self.build([dict(id=f"X-{i}", software="a", versions=[str(n) for n in range(5000)])
                                  for i in range(20)])
        self.assertLess(size, 2 * vulns.MIB)  # The previous index took about 28 MiB.

    def test_index_size_is_capped(self):
        wide = "2." + ".".join(["1234"] * 12)
        # Long range bounds, many product names and many listed versions each take more than 1 MiB unbounded.
        for items in ([dict(id=f"L-{i}", software="a", introduced="1.0", fixed=wide) for i in range(1500)],
                      [dict(id=f"P-{i}", software=f"p{i}", fixed=f"{i}.1") for i in range(3000)],
                      [dict(id=f"V-{i}", software="v", versions=[f"{i}.{n}" for n in range(200)]) for i in range(1000)]):
            index, size = self.build(items, vulns.MIB)
            self.assertLessEqual(size, vulns.MIB, items[0]["id"])
            self.assertGreater(index[2][0], 0, items[0]["id"])


class Feeds(unittest.TestCase):
    def setUp(self):
        self.now = 1_700_000_000
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)
        self.osv, self.simple = self.root / "osv.json", self.root / "advisories.json"
        self.osv.write_text(json.dumps(OSV))
        self.simple.write_text(json.dumps(SIMPLE))
        self.config = {"FLUX_VULNS": "1", "FLUX_VULN_FEEDS": f"{self.osv},{self.simple}", "FLUX_FLEET_ALERTS": "1",
                       "FLUX_GROUP_PARENTS": PARENTS}
        self.count = 0
        self.open()

    def open(self, **config):
        self.count += 1
        self.ws = Workspace(self.root / f"w{self.count}.sqlite", lambda: self.now, dict(self.config, **config))
        self.addCleanup(self.ws.db.close)
        self.owner = dict(session=self.ws.call(self.ws.initialize("Studio", "Owner"), "login", {})["session"], id=1)
        self.admin = self.issue("Admin", "admin", "Studio")
        self.second = self.issue("Second", "admin", "Studio")
        self.lead = self.issue("Lead", "admin", "Audio", scope="Audio")
        self.bob = self.issue("Bob", "member", "Mix")
        self.eve = self.issue("Eve", "member", "Edit")

    def issue(self, name, role, team, **extra):
        user = self.ws.call(self.owner["session"], "issue", dict(name=name, role=role, team=team, days=0, **extra))
        user["session"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["session"], action, body)

    def enroll(self, user, installation, platform="Windows 11 Pro"):
        return self.call(user, "enroll", installation=installation, name="Desk " + installation[:2], platform=platform,
                         arch="x86_64", version="1.0.0", cores=8, screens=1)["id"]

    def report(self, user, installation, software=None, **updates):
        self.now += 11
        body = dict(installation=installation, updates=dict(dict(os="Windows", version="10.0.22631"), **updates))
        if software is not None:
            body["software"] = [dict(name=n, version=v) for n, v in software]
        return self.call(user, "fleet-report", **body)

    def tick(self):
        vulns.tick(self.ws)

    def findings(self, user, **body):
        return [(f["product"], f["advisory"]) for f in self.call(user, "vuln-findings", **body)["findings"]]

    def test_disabled_by_default_and_settings(self):
        self.open(FLUX_VULNS="0")
        self.assertNotIn("vulns", self.call(self.admin, "directory")["features"])
        for action in ("vuln-status", "vuln-findings", "vuln-refresh", "patch-catalog", "patch-run"):
            with self.assertRaises(Error) as err:
                self.call(self.owner, action)
            self.assertEqual(err.exception.status, 404, action)
        self.tick()
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM vuln_advisories").fetchone()[0], 0)
        for bad in ({"FLUX_VULN_FEEDS": "http://feeds.example/osv.json"}, {"FLUX_VULN_FEEDS": "https://feeds.example/x?key=1"},
                    {"FLUX_VULN_FEEDS": str(self.root / "missing.json")}, {"FLUX_VULN_FEEDS": ",".join([str(self.osv)] * 9)},
                    {"FLUX_VULN_MAX_MB": "0"}, {"FLUX_VULN_REFRESH_HOURS": "x"}, {"FLUX_VULN_ALERT_SEVERITY": "none"}):
            self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, **bad))

    def test_findings_visibility_and_alerts(self):
        mine = self.enroll(self.bob, "a" * 32)
        theirs = self.enroll(self.eve, "b" * 32, platform="macOS Sonoma (14.5)")
        self.report(self.bob, "a" * 32, software=[("Example Viewer (x64)", "4.1.0"), ("Steam", "1.9.0"), ("Office", "16.0.1"),
                                                  ("Example Viewer Plugin", "1.0"), ("Unversioned", "")],
                    version="10.0.19045")
        self.report(self.eve, "b" * 32, software=[("Example Viewer", "4.2.1")], os="macOS", version="14.5")
        self.assertEqual(self.call(self.admin, "vuln-findings")["findings"], [])
        # Reading the feeds never holds the workspace lock.
        reads = []
        original = vulns.read

        def read(*args):
            reads.append(self.ws.lock.locked())
            return original(*args)
        vulns.read = read
        self.addCleanup(setattr, vulns, "read", original)
        self.tick()
        first = self.now
        self.assertEqual(reads, [False, False])
        everything = self.findings(self.admin)
        self.assertEqual(everything, [("Example Viewer (x64)", "GHSA-1111-2222-3333"), ("Office", "ACME-1"),
                                      ("macOS", "OSV-OS-1"), ("Steam", "OSV-2026-2"), ("Windows", "ACME-2")])
        self.assertEqual(set(self.findings(self.lead)), set(everything) - {("macOS", "OSV-OS-1")})
        self.assertEqual(self.findings(self.eve), [("macOS", "OSV-OS-1")])
        self.assertEqual(self.findings(self.bob, severity="critical"), [("Example Viewer (x64)", "GHSA-1111-2222-3333"),
                                                                        ("Office", "ACME-1")])
        self.assertEqual(self.findings(self.admin, device=theirs), [("macOS", "OSV-OS-1")])
        self.assertRaises(Error, self.call, self.admin, "vuln-findings", severity="severe")
        viewer = self.call(self.admin, "vuln-findings", device=mine)["findings"][0]
        self.assertEqual((viewer["fixed"], viewer["aliases"], viewer["url"], viewer["summary"], viewer["found"]),
                         ("4.2.1", ["CVE-2026-0001"], "https://advisories.example/1",
                          "Remote code execution in Example Viewer", self.now))
        status = self.call(self.admin, "vuln-status")
        self.assertEqual([(s["source"], s["advisories"], s["skipped"], s["error"]) for s in status["sources"]],
                         [("osv.json", 3, 5, ""), ("advisories.json", 2, 3, "")])
        self.assertNotIn(self.temp.name, json.dumps(status))
        self.assertRaises(Error, self.call, self.bob, "vuln-status")
        alerts = {(a["device"], a["kind"], a["key"]): a["detail"] for a in self.call(self.admin, "fleet-alerts")["alerts"]}
        # Steam (medium) and the Windows build (low) stay below the default alert severity. Unknown counts as high.
        self.assertEqual(alerts, {(mine, "vulnerability", "Example Viewer (x64)"):
                                  "Example Viewer (x64) 4.1.0: GHSA-1111-2222-3333 · critical · fixed in 4.2.1",
                                  (mine, "vulnerability", "Office"): "Office 16.0.1: ACME-1 · critical · fixed in 16.0.2",
                                  (theirs, "vulnerability", "macOS"): "macOS 14.5: OSV-OS-1 · unknown · fixed in 14.6.1"})
        fleet.tick(self.ws)
        self.assertEqual(len(self.call(self.admin, "fleet-alerts")["alerts"]), 3)
        # Updating the program clears its finding and resolves its alert. The first-seen time of the rest stays.
        self.now += 60
        self.report(self.bob, "a" * 32, software=[("Example Viewer (x64)", "4.2.1"), ("Office", "16.0.1")])
        self.tick()
        self.assertEqual([a["key"] for a in self.call(self.admin, "fleet-alerts")["alerts"] if a["device"] == mine], ["Office"])
        office = self.call(self.admin, "vuln-findings", device=mine)["findings"][0]
        self.assertEqual((office["product"], office["found"]), ("Office", first))
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        self.assertIn("alert opened", actions)
        self.assertIn("alert resolved", actions)
        # Removing a device removes its findings.
        self.call(self.eve, "forget", id=theirs)
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM vuln_findings WHERE device=?", (theirs,)).fetchone()[0], 0)

    def test_feed_errors_keep_previous_advisories(self):
        self.enroll(self.bob, "c" * 32)
        self.report(self.bob, "c" * 32, software=[("Office", "16.0.1")])
        self.tick()
        self.assertEqual(self.findings(self.admin), [("Office", "ACME-1")])
        self.simple.write_text("{broken")
        self.tick()
        status = {s["source"]: s for s in self.call(self.admin, "vuln-status")["sources"]}
        self.assertEqual((status["advisories.json"]["error"], status["advisories.json"]["failures"]),
                         ("The feed is not valid JSON.", 1))
        self.assertEqual(self.findings(self.admin), [("Office", "ACME-1")])
        self.simple.write_text(json.dumps({"advisories": [dict(SIMPLE["advisories"][0], fixed="16.0.0")]}))
        self.now += 601
        self.tick()
        self.assertEqual(self.findings(self.admin), [])
        self.simple.write_bytes(b" " * (1024 * 1024 + 1))
        self.open(FLUX_VULN_MAX_MB="1")
        self.tick()
        status = {s["source"]: s for s in self.call(self.admin, "vuln-status")["sources"]}
        self.assertEqual(status["advisories.json"]["error"], "The feed is larger than FLUX_VULN_MAX_MB.")

    def test_https_feed(self):
        url = "https://feeds.example/private-token/osv.json"
        self.open(FLUX_VULN_FEEDS=url)
        requests, replies = [], []

        class Reply(io.BytesIO):
            def __init__(self, data, headers):
                super().__init__(data)
                self.headers = headers

        def fake(request, timeout):
            requests.append((request, timeout, self.ws.lock.locked()))
            reply = replies.pop(0)
            if isinstance(reply, Exception):
                raise reply
            return reply
        self.ws.vulns.open = fake
        body = json.dumps(OSV).encode()
        replies.append(Reply(body, {"ETag": '"v1"', "Content-Length": str(len(body))}))
        self.enroll(self.bob, "d" * 32)
        self.report(self.bob, "d" * 32, software=[("Steam", "1.0.0")])
        self.tick()
        self.assertEqual(self.findings(self.admin), [("Steam", "OSV-2026-2")])
        request, timeout, locked = requests[0]
        self.assertEqual((request.full_url, timeout, locked, request.get_header("User-agent")),
                         (url, 20, False, "FluxDesk-Teams"))
        self.tick()
        self.assertEqual(len(requests), 1)
        status = self.call(self.admin, "vuln-status")["sources"][0]
        self.assertEqual((status["source"], status["kind"], status["next"]), ("https://feeds.example", "url", self.now + 86400))
        self.assertNotIn("private-token", json.dumps(self.call(self.admin, "vuln-status")))
        self.assertRaises(Error, self.call, self.lead, "vuln-refresh")
        self.assertEqual(self.call(self.owner, "vuln-refresh"), {"feeds": 1})
        with self.assertRaises(Error) as err:
            self.call(self.owner, "vuln-refresh")
        self.assertEqual(err.exception.status, 429)
        replies.append(HTTPError(url, 304, "Not Modified", {}, io.BytesIO()))
        self.tick()
        self.assertEqual(requests[-1][0].get_header("If-none-match"), '"v1"')
        self.assertEqual(self.findings(self.admin), [("Steam", "OSV-2026-2")])
        for reply, problem in ((Reply(body, {"Content-Length": str(64 * 1024 * 1024)}), "The feed is larger than FLUX_VULN_MAX_MB."),
                               (HTTPError(url, 500, "Error", {}, io.BytesIO()), "The feed server answered 500."),
                               (TimeoutError("timed out"), "The feed could not be read (TimeoutError)."),
                               # Python versions differ in how they reject deep nesting.
                               (Reply(b"[" * 100000, {}), ("The feed could not be read (RecursionError).",
                                                           "The feed is not valid JSON."))):
            with self.ws.lock, self.ws.db:
                self.ws.db.execute("UPDATE vuln_sources SET due=0")
            replies.append(reply)
            self.tick()
            self.assertIn(self.call(self.admin, "vuln-status")["sources"][0]["error"],
                          problem if isinstance(problem, tuple) else (problem,))
        self.assertEqual(self.findings(self.admin), [("Steam", "OSV-2026-2")])

    def test_patch_catalog_and_fixes(self):
        library = self.root / "library"
        library.mkdir()
        (library / "manifest.json").write_text(json.dumps({"packages": [
            dict(id="viewer-update", title="Update Example Viewer", manager="winget", package="Example.Viewer",
                 action="upgrade", timeout=600),
            dict(id="viewer-mac", title="Update Example Viewer", manager="brew", package="example-viewer", cask=True,
                 timeout=600)]}))
        (library / "manifest.json.sig").write_bytes(b"signature")
        (self.root / "library.pem").write_bytes(PUBLIC)
        catalog = [dict(id="viewer", software="Example Viewer", minimum="4.2.1", platforms=["windows"], fix="viewer-update",
                        severity="high"),
                   dict(id="office", software="Office", minimum="16.0.0")]
        mine, other, quiet = (self.enroll(self.bob, "e" * 32), self.enroll(self.bob, "f" * 32),
                              self.enroll(self.eve, "1" * 32))
        mac = self.enroll(self.bob, "2" * 32, platform="macOS Sonoma (14.5)")
        for installation, owner in (("e" * 32, self.bob), ("f" * 32, self.bob), ("1" * 32, self.eve), ("2" * 32, self.bob)):
            self.report(owner, installation, software=[("Example Viewer", "4.1.0"), ("Office", "16.0.1")])
        self.assertRaises(Error, self.call, self.lead, "patch-catalog", catalog=catalog)
        self.assertRaises(Error, self.call, self.bob, "patch-catalog")
        for invalid in ([dict(catalog[0], id="Viewer")], [catalog[0], catalog[0]], [dict(catalog[0], minimum="latest")],
                        [dict(catalog[0], platforms=["ios"])], [dict(catalog[0], fix="../x")], [dict(catalog[0], colour=1)],
                        [dict(catalog[0], severity="none")], [dict(catalog[0], software="a\nb")], {"id": "x"}, [catalog[0]] * 501):
            self.assertRaises(Error, self.call, self.owner, "patch-catalog", catalog=invalid)
        saved = self.call(self.owner, "patch-catalog", catalog=catalog)["catalog"]
        self.assertEqual([(e["id"], e["platforms"], e["severity"], e["devices"]) for e in saved],
                         [("viewer", ["windows"], "high", 0), ("office", ["windows", "macos", "linux"], "medium", 0)])
        self.tick()
        counts = lambda user: {e["id"]: e["devices"] for e in self.call(user, "patch-catalog")["catalog"]}
        self.assertEqual((counts(self.admin), counts(self.lead)), ({"viewer": 3, "office": 0}, {"viewer": 2, "office": 0}))
        found = {(f["device"], f["advisory"]): f for f in self.call(self.admin, "vuln-findings")["findings"]}
        self.assertEqual(found[(mine, "catalog:viewer")]["summary"], "Older than the workspace minimum 4.2.1")
        self.assertNotIn((mac, "catalog:viewer"), found)
        self.assertEqual((found[(mine, "GHSA-1111-2222-3333")]["patch"], found[(mac, "GHSA-1111-2222-3333")]["patch"]),
                         ("viewer", None))
        alerts = {(a["device"], a["kind"], a["key"]) for a in self.call(self.admin, "fleet-alerts")["alerts"]}
        self.assertIn((mine, "outdated", "Example Viewer"), alerts)
        # Fixes need background jobs, a library fix and devices that allow maintenance.
        with self.assertRaises(Error) as err:
            self.call(self.admin, "patch-run", id="viewer")
        self.assertEqual(err.exception.status, 404)
        self.open(FLUX_JOBS="1", FLUX_JOB_LIBRARY=str(library), FLUX_JOB_PUBLIC_KEY=str(self.root / "library.pem"))
        mine, other, quiet = self.enroll(self.bob, "e" * 32), self.enroll(self.bob, "f" * 32), self.enroll(self.eve, "1" * 32)
        for installation, owner in (("e" * 32, self.bob), ("f" * 32, self.bob), ("1" * 32, self.eve)):
            self.report(owner, installation, software=[("Example Viewer", "4.1.0")])
        self.call(self.owner, "patch-catalog", catalog=catalog)
        self.tick()
        self.call(self.bob, "jobs-enroll", installation="e" * 32, consent="maintenance")
        self.call(self.eve, "jobs-enroll", installation="1" * 32, consent="diagnostics")
        with self.assertRaises(Error) as err:
            self.call(self.admin, "patch-run", id="office")
        self.assertEqual(err.exception.status, 409)
        self.assertRaises(Error, self.call, self.admin, "patch-run", id="missing")
        self.assertRaises(Error, self.call, self.admin, "patch-run", id="viewer", devices=[9999])
        self.assertRaises(Error, self.call, self.bob, "patch-run", id="viewer")
        result = self.call(self.admin, "patch-run", id="viewer")
        self.assertEqual((result["fix"], result["state"], result["runs"] != []), ("viewer-update", "queued", True))
        self.assertEqual(sorted((s["device"], s["reason"]) for s in result["skipped"]),
                         [(other, "not enrolled for background jobs"), (quiet, "device consent")])
        lead = self.call(self.lead, "patch-run", id="viewer", devices=[mine])
        self.assertEqual(len(lead["runs"]), 1)
        self.assertRaises(Error, self.call, self.lead, "patch-run", id="viewer", devices=[quiet])
        events = self.call(self.owner, "audit")["events"]
        self.assertIn("patch queued", [e["action"] for e in events])
        self.assertIn("patch catalogue", [e["action"] for e in events])

    def limit(self, name, value):
        self.addCleanup(setattr, vulns, name, getattr(vulns, name, None))
        setattr(vulns, name, value)

    def test_matching_leaves_the_lock_free(self):
        self.enroll(self.bob, "3" * 32)
        self.report(self.bob, "3" * 32, software=[("Office", "16.0.1")] + [(f"Tool {n}", "1.0") for n in range(2999)])
        free, original = [], vulns.prefixes

        def prefixes(name):
            # Requests can take the lock during matching. One sends a newer report, so this result is stale.
            if self.ws.lock.acquire(blocking=False):
                self.ws.lock.release()
                if not free:
                    self.report(self.bob, "3" * 32, software=[("Steam", "1.0.0")])
                free.append(True)
            else:
                free.append(False)
            return original(name)
        vulns.prefixes = prefixes
        self.addCleanup(setattr, vulns, "prefixes", original)
        self.tick()
        vulns.prefixes = original
        self.assertTrue(free and all(free))
        self.assertEqual((self.findings(self.admin), self.call(self.admin, "vuln-status")["pending"]), ([], 1))
        self.tick()
        self.assertEqual(self.findings(self.admin), [("Steam", "OSV-2026-2")])

    def test_matching_work_is_budgeted(self):
        self.simple.write_text(json.dumps({"advisories": [dict(id=f"B-{n}", software="Batch", introduced="1.0")
                                                          for n in range(10)]}))
        # Each program named Batch costs 21 comparisons: one for the row and 20 for ten advisories with one bound.
        self.limit("WORK", 300)
        devices = [self.enroll(self.bob, f"{n}" * 32) for n in range(4, 7)]
        for n, rows in zip(range(4, 7), (30, 5, 5)):
            self.report(self.bob, f"{n}" * 32, software=[(f"Batch {i}".replace(" 0", ""), "2.0") for i in range(rows)])
        count = lambda device: self.ws.db.execute("SELECT COUNT(*) FROM vuln_findings WHERE device=?",
                                                  (device,)).fetchone()[0]
        self.tick()
        status = self.call(self.admin, "vuln-status")
        self.assertEqual([count(d) for d in devices] + [status["pending"], status["incomplete"]], [140, 0, 0, 2, 1])
        self.tick()
        status = self.call(self.admin, "vuln-status")
        self.assertEqual([count(d) for d in devices] + [status["pending"], status["incomplete"]], [140, 50, 50, 0, 1])

    def test_index_limits_are_reported(self):
        default = vulns.PRODUCT
        self.limit("PRODUCT", 30)
        self.simple.write_text(json.dumps({"advisories": [dict(id=f"B-{n}", software="Batch", introduced="1.0")
                                                          for n in range(20)]}))
        self.enroll(self.bob, "7" * 32)
        self.report(self.bob, "7" * 32, software=[("Batch", "2.0")])
        self.tick()
        status = self.call(self.admin, "vuln-status")
        self.assertEqual((status["dropped"], status["droppedProducts"], len(self.findings(self.admin))), (5, ["batch"], 15))
        # The whole index takes at most twice FLUX_VULN_MAX_MB. Long range bounds fill it first.
        vulns.PRODUCT, wide = default, "2." + ".".join(["1234"] * 12)
        self.simple.write_text(json.dumps({"advisories": [dict(id=f"W-{n}", software="Wide", introduced="1.0", fixed=wide)
                                                          for n in range(1500)]}))
        self.open(FLUX_VULN_MAX_MB="1")
        self.enroll(self.bob, "8" * 32)
        self.report(self.bob, "8" * 32, software=[("Wide", "1.5")])
        self.tick()
        status = self.call(self.admin, "vuln-status")
        kept = self.ws.db.execute("SELECT COUNT(*) FROM vuln_findings").fetchone()[0]
        self.assertEqual((status["droppedProducts"], kept + status["dropped"]), (["wide"], 1500))
        self.assertGreater(kept, 100)


if __name__ == "__main__":
    unittest.main()
