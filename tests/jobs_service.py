import hashlib
import io
import json
import os
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import jobs

PARENTS = '{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'
PUBLIC = (b"-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEAGb9ECWmEzf6FQbrBZ9w7lshQhqowtrbLDFw4rXAxZuE=\n"
          b"-----END PUBLIC KEY-----\n")
CLEANUP = b"Remove-Item $env:TEMP\\fluxdesk-test -Recurse -ErrorAction SilentlyContinue\n"
INVENTORY = b"#!/bin/sh\nuname -a\n"


class Base(unittest.TestCase):
    def setUp(self):
        self.now = 1_700_000_000
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = pathlib.Path(self.temp.name)
        self.library = root / "library"
        self.library.mkdir()
        (self.library / "cleanup.ps1").write_bytes(CLEANUP)
        (self.library / "inventory.sh").write_bytes(INVENTORY)
        (root / "secret.txt").write_text("outside the library")
        entry = lambda **fields: dict(dict(title="Job", kind="diagnostic", platforms=["windows", "macos", "linux"],
                                           interpreter="sh", timeout=30), **fields)
        sha = lambda data: hashlib.sha256(data).hexdigest()
        manifest = {"entries": [
            entry(id="cleanup", title="Clear temporary files", kind="maintenance", platforms=["windows"],
                  file="cleanup.ps1", sha256=sha(CLEANUP), interpreter="powershell", timeout=60,
                  args={"days": {"type": "integer", "max": 365}, "mode": {"type": "string", "choices": ["quick", "full"]},
                        "verbose": {"type": "boolean"}, "note": {"type": "string", "max": 20}}),
            entry(id="inventory", file="inventory.sh", sha256=sha(INVENTORY)),
            entry(id="../evil", file="inventory.sh", sha256=sha(INVENTORY)),
            entry(id="escape", file="../secret.txt", sha256=sha(b"outside the library")),
            entry(id="mismatch", file="inventory.sh", sha256="0" * 64),
            entry(id="inventory", file="inventory.sh", sha256=sha(INVENTORY)),
            entry(id="missing", file="gone.sh", sha256="1" * 64),
            entry(id="shell", file="inventory.sh", sha256=sha(INVENTORY), interpreter="python"),
            entry(id="sig", file="manifest.json.sig", sha256="2" * 64)]}
        self.manifest = json.dumps(manifest).encode()
        (self.library / "manifest.json").write_bytes(self.manifest)
        (self.library / "manifest.json.sig").write_bytes(b"signature bytes")
        key = root / "library.pem"
        key.write_bytes(PUBLIC)
        self.config = {"FLUX_JOBS": "1", "FLUX_JOB_LIBRARY": str(self.library), "FLUX_JOB_PUBLIC_KEY": str(key),
                       "FLUX_GROUP_PARENTS": PARENTS}
        self.count = 0
        self.open()

    def open(self, **config):
        self.count += 1
        self.ws = Workspace(pathlib.Path(self.temp.name) / f"w{self.count}.sqlite", lambda: self.now,
                            dict(self.config, **config))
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

    def device(self, user, installation, consent="maintenance", platform="Windows 11 Pro"):
        device = self.call(user, "enroll", installation=installation, name="Desk", platform=platform, arch="x86_64",
                           version="1.0.0", cores=4, screens=1)["id"]
        enrolled = self.call(user, "jobs-enroll", installation=installation, consent=consent)
        self.assertEqual(enrolled["device"], device)
        return device, enrolled["deviceKey"]

    def http(self, method, path, key, body=None, query="", remote="127.0.0.1", scheme="Device "):
        data = json.dumps(body).encode() if body is not None else b""
        env = dict(REQUEST_METHOD=method, PATH_INFO=path, QUERY_STRING=query, REMOTE_ADDR=remote,
                   HTTP_AUTHORIZATION=scheme + key, CONTENT_TYPE="application/json", CONTENT_LENGTH=str(len(data)))
        env["wsgi.input"] = io.BytesIO(data)
        status = []
        payload = b"".join(self.ws.application(env, lambda s, headers: status.append((s, dict(headers)))))
        return int(status[0][0][:3]), payload

    def poll(self, key, **body):
        status, payload = self.http("POST", "/device/v1/poll", key, body)
        self.assertEqual(status, 200, payload)
        return json.loads(payload)

    def report(self, key, run, **fields):
        return self.http("POST", "/device/v1/result", key, dict(dict(run=run, status="done", exit=0), **fields))


class Jobs(Base):
    def test_disabled_by_default(self):
        self.open(FLUX_JOBS="0")
        self.call(self.bob, "enroll", installation="a" * 32, name="Desk", platform="Windows", arch="x64",
                  version="1.0.0", cores=4, screens=1)
        with self.assertRaises(Error) as err:
            self.call(self.bob, "jobs-enroll", installation="a" * 32, consent="diagnostics")
        self.assertEqual(err.exception.status, 404)
        self.assertEqual(self.http("POST", "/device/v1/poll", "x" * 43, {})[0], 404)
        self.assertNotIn("jobs", self.call(self.bob, "directory")["features"])
        self.assertRaises(Error, Workspace, ":memory:", config={"FLUX_JOBS": "1", "FLUX_JOB_LIBRARY": str(self.library)})

    def test_device_keys(self):
        device, key = self.device(self.bob, "a" * 32, "diagnostics")
        self.assertRegex(key, r"^[A-Za-z0-9_-]{43}$")
        self.assertEqual(self.call(self.bob, "jobs-enroll", installation="a" * 32, consent="diagnostics")["libraryKey"],
                         PUBLIC.decode())
        self.assertEqual(self.call(self.bob, "directory")["features"]["jobs"],
                         {"enabled": True, "approval": False, "library": True, "signed": True})
        # Enrolling again issues a new key and retires the old one.
        _, key = self.device(self.bob, "a" * 32, "diagnostics")
        self.assertEqual(self.poll(key), {"runs": [], "consent": "diagnostics"})
        self.assertNotIn(key.encode(), pathlib.Path(self.temp.name, "w1.sqlite").read_bytes())
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {}, scheme="Bearer ")[0], 401)
        self.assertEqual(self.http("POST", "/device/v1/poll", "x" * 43, {})[0], 401)
        self.assertEqual(self.ws.db.execute("SELECT seen FROM job_devices WHERE device=?", (device,)).fetchone()[0], self.now)
        for _ in range(30):
            self.assertEqual(self.http("POST", "/device/v1/poll", "y" * 43, {}, remote="10.0.0.9")[0], 401)
        self.assertEqual(self.http("POST", "/device/v1/poll", "y" * 43, {}, remote="10.0.0.9")[0], 429)
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {}, remote="10.0.0.8")[0], 200)
        listed = self.call(self.bob, "jobs-devices")["devices"]
        self.assertEqual([(d["device"], d["consent"]) for d in listed], [(device, "diagnostics")])
        self.assertEqual(self.call(self.eve, "jobs-devices")["devices"], [])
        self.assertRaises(Error, self.call, self.bob, "jobs-enroll", installation="b" * 32, consent="diagnostics")
        self.assertRaises(Error, self.call, self.bob, "jobs-enroll", installation="a" * 32, consent="everything")

    def test_consent_ceilings(self):
        device, key = self.device(self.bob, "c" * 32, "diagnostics")
        with self.assertRaises(Error) as err:
            self.call(self.admin, "jobs-run", devices=[device], job="cleanup")
        self.assertEqual(err.exception.status, 409)
        run = self.call(self.admin, "jobs-run", devices=[device], job="builtin:system")
        self.assertEqual((run["state"], run["skipped"]), ("queued", []))
        self.assertEqual(self.poll(key, consent="maintenance")["consent"], "diagnostics")
        delivered = self.poll(key)
        self.assertEqual(delivered["runs"], [])
        # The run above was already delivered with the first poll.
        sent = self.ws.db.execute("SELECT state FROM job_runs WHERE id=?", (run["runs"][0],)).fetchone()[0]
        self.assertEqual(sent, "sent")
        _, key = self.device(self.bob, "c" * 32, "maintenance")
        self.call(self.owner, "rollout-save", name="Quiet", settings={"jobs": "diagnostics"})
        self.call(self.owner, "rollout-assign", profile="Quiet", devices=[device])
        self.assertEqual(self.call(self.admin, "jobs-run", devices=[device], job="builtin:disks")["skipped"], [])
        with self.assertRaises(Error):
            self.call(self.admin, "jobs-run", devices=[device], job="cleanup")
        self.call(self.owner, "rollout-save", name="Quiet", settings={"jobs": "off"})
        self.assertEqual(self.poll(key)["runs"], [])
        cancelled = self.ws.db.execute("SELECT state,error FROM job_runs WHERE job='builtin:disks'").fetchone()
        self.assertEqual(tuple(cancelled), ("cancelled", "The device does not allow this kind of job."))
        self.call(self.owner, "rollout-delete", name="Quiet")
        self.assertEqual(self.poll(key, consent="diagnostics")["consent"], "diagnostics")
        self.assertEqual(self.poll(key, consent="off"), {"runs": [], "consent": "off"})
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {})[0], 401)

    def test_four_eyes_and_departments(self):
        self.open(FLUX_JOB_APPROVAL="1")
        device, key = self.device(self.bob, "d" * 32)
        other, theirs = self.device(self.eve, "e" * 32)
        mac, apple = self.device(self.bob, "f" * 32, platform="macOS Sonoma (14.5)")
        request = self.call(self.admin, "jobs-run", devices=[device, mac], job="cleanup",
                            args={"days": 7, "mode": "quick"})
        self.assertEqual(request["state"], "approval")
        self.assertEqual(request["skipped"], [{"device": mac, "reason": "platform"}])
        self.assertEqual(self.poll(key)["runs"], [])
        self.assertRaises(Error, self.call, self.admin, "jobs-approve", batch=request["batch"])
        self.assertRaises(Error, self.call, self.lead, "jobs-run", devices=[other], job="builtin:system")
        self.assertRaises(Error, self.call, self.bob, "jobs-run", devices=[device], job="builtin:system")
        self.assertEqual(self.call(self.lead, "jobs-approve", batch=request["batch"])["approved"], request["runs"])
        runs = self.poll(key)["runs"]
        self.assertEqual(runs, [{"id": request["runs"][0], "job": "cleanup", "kind": "maintenance",
                                 "args": {"days": 7, "mode": "quick"}, "timeout": 60, "file": "cleanup.ps1",
                                 "sha256": hashlib.sha256(CLEANUP).hexdigest(), "interpreter": "powershell"}])
        diagnostics = self.call(self.admin, "jobs-run", group="Audio", job="builtin:network")
        self.assertEqual(diagnostics["state"], "queued")
        self.assertEqual(diagnostics["skipped"], [])
        self.assertEqual(sorted(r[0] for r in self.ws.db.execute("SELECT device FROM job_runs WHERE batch=?",
                                                                 (diagnostics["batch"],))), sorted([device, mac]))
        self.call(self.admin, "jobs-run", devices=[other], job="builtin:system")
        seen = lambda user: {r["device"] for r in self.call(user, "jobs-runs")["runs"]}
        self.assertEqual(seen(self.lead), {device, mac})
        self.assertEqual(seen(self.admin), {device, mac, other})
        self.assertEqual(seen(self.eve), {other})
        self.assertEqual(seen(self.bob), {device, mac})
        self.assertEqual(len(self.poll(theirs)["runs"]), 1)
        cancel = self.call(self.admin, "jobs-run", devices=[device], job="builtin:updates")
        self.assertRaises(Error, self.call, self.lead, "jobs-cancel", run=self.call(
            self.admin, "jobs-run", devices=[other], job="builtin:updates")["runs"][0])
        self.assertEqual(self.call(self.lead, "jobs-cancel", batch=cancel["batch"])["cancelled"], cancel["runs"])
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        for action in ("jobs enrolled", "jobs run", "jobs approved", "jobs cancelled"):
            self.assertIn(action, actions)

    def test_department_skips_administrators(self):
        self.open(FLUX_JOB_APPROVAL="1")
        boss = self.issue("Boss", "admin", "Mix")
        device, key = self.device(boss, "c" * 32)
        self.assertRaises(Error, self.call, self.lead, "jobs-run", devices=[device], job="cleanup", args={"days": 7})
        self.assertRaises(Error, self.call, self.lead, "jobs-revoke", device=device)
        request = self.call(self.admin, "jobs-run", devices=[device], job="cleanup", args={"days": 7})
        self.assertRaises(Error, self.call, self.lead, "jobs-approve", batch=request["batch"])
        self.assertEqual(self.call(self.lead, "jobs-runs")["runs"], [])
        self.assertEqual(self.poll(key)["runs"], [])

    def test_arguments_and_catalog(self):
        device, _ = self.device(self.bob, "1" * 32)
        run = lambda **args: self.call(self.admin, "jobs-run", devices=[device], job="cleanup", args=args)
        for bad in (dict(other=1), dict(days=400), dict(days=-1), dict(days="7"), dict(mode="other"),
                    dict(verbose="yes"), dict(note="x" * 21), dict(note="two\nlines")):
            with self.assertRaises(Error) as err:
                run(**bad)
            self.assertEqual(err.exception.status, 400, bad)
        self.assertTrue(run(days=0, mode="full", verbose=True, note="Nightly")["runs"])
        self.assertRaises(Error, self.call, self.admin, "jobs-run", devices=[device], job="builtin:system", args={"x": 1})
        for job in ("escape", "mismatch", "missing", "shell", "../evil", "sig", ["cleanup"], "unknown"):
            self.assertRaises(Error, self.call, self.admin, "jobs-run", devices=[device], job=job)
        self.assertRaises(Error, self.call, self.admin, "jobs-run", devices=[device], group="Audio", job="inventory")
        self.assertRaises(Error, self.call, self.admin, "jobs-run", devices=[device, device], job="inventory")
        catalog = self.call(self.admin, "jobs-catalog")
        self.assertEqual([j["id"] for j in catalog["jobs"] if not j["builtin"]], ["cleanup", "inventory"])
        self.assertEqual(len([j for j in catalog["jobs"] if j["builtin"]]), 6)
        self.assertEqual((catalog["library"]["entries"], catalog["library"]["signed"]), (2, True))
        self.assertEqual(len(catalog["library"]["errors"]), 7)
        self.assertRaises(Error, self.call, self.bob, "jobs-catalog")

    def test_expiry_and_missing_results(self):
        device, key = self.device(self.bob, "2" * 32)
        later = self.call(self.admin, "jobs-run", devices=[device], job="inventory", notBefore=self.now + 3600)
        self.assertEqual(self.poll(key)["runs"], [])
        self.now += 3600
        run = self.poll(key)["runs"][0]
        self.assertEqual(run["id"], later["runs"][0])
        queued = self.call(self.admin, "jobs-run", devices=[device], job="builtin:system", notBefore=self.now + 86400)
        self.now += 30 + 599
        jobs.tick(self.ws)
        state = lambda run: self.ws.db.execute("SELECT state FROM job_runs WHERE id=?", (run,)).fetchone()[0]
        self.assertEqual(state(run["id"]), "sent")
        self.now += 2
        jobs.tick(self.ws)
        self.assertEqual(state(run["id"]), "failed")
        self.assertEqual(self.report(key, run["id"])[0], 409)
        self.now += 8 * 86400
        jobs.tick(self.ws)
        self.assertEqual(state(queued["runs"][0]), "expired")

    def test_results(self):
        device, key = self.device(self.bob, "3" * 32)
        other, theirs = self.device(self.eve, "4" * 32)
        mine = self.call(self.admin, "jobs-run", devices=[device], job="inventory")["runs"][0]
        foreign = self.call(self.admin, "jobs-run", devices=[other], job="inventory")["runs"][0]
        self.poll(key)
        self.poll(theirs)
        self.assertEqual(self.report(key, foreign)[0], 404)
        self.assertEqual(self.report(key, mine, output="x" * 65537)[0], 413)
        self.assertEqual(self.report(key, mine, error="x" * 2049)[0], 413)
        self.assertEqual(self.report(key, mine, status="maybe")[0], 400)
        self.assertEqual(self.report(key, mine, exit=True)[0], 400)
        self.assertEqual(self.report(key, mine, started=10, finished=5)[0], 400)
        self.assertEqual(self.report(key, mine, started=1, finished=self.now + 301)[0], 400)
        self.assertEqual(self.report(key, mine, output="private output", started=self.now - 5,
                                     finished=self.now)[0], 200)
        self.assertEqual(self.report(key, mine)[0], 409)
        self.assertEqual(self.call(self.admin, "jobs-output", run=mine)["output"], "private output")
        self.assertEqual(self.call(self.bob, "jobs-output", run=mine)["output"], "private output")
        self.assertRaises(Error, self.call, self.eve, "jobs-output", run=mine)
        self.assertRaises(Error, self.call, self.lead, "jobs-output", run=foreign)
        self.assertNotIn("output", self.call(self.admin, "jobs-runs", device=device)["runs"][0])
        events = self.call(self.owner, "audit")["events"]
        self.assertIn(f"{mine} · inventory · done · exit 0", [e["detail"] for e in events])
        self.assertNotIn("private output", json.dumps(events))
        self.assertEqual(self.http("POST", "/device/v1/result", key, None)[0], 400)

    def test_revocation(self):
        device, key = self.device(self.bob, "5" * 32)
        other, theirs = self.device(self.eve, "6" * 32)
        waiting = self.call(self.admin, "jobs-run", devices=[device], job="inventory")["runs"][0]
        self.assertRaises(Error, self.call, self.eve, "jobs-revoke", device=device)
        self.assertRaises(Error, self.call, self.lead, "jobs-revoke", device=other)
        self.call(self.lead, "jobs-revoke", device=device)
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {})[0], 401)
        self.assertEqual(self.ws.db.execute("SELECT state FROM job_runs WHERE id=?", (waiting,)).fetchone()[0], "cancelled")
        _, key = self.device(self.bob, "5" * 32)
        self.call(self.owner, "rotate", id=self.bob["id"])
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {})[0], 401)
        self.call(self.eve, "forget", id=other)
        self.assertEqual(self.http("POST", "/device/v1/poll", theirs, {})[0], 401)
        third = self.issue("Third", "member", "Mix")
        device, key = self.device(third, "7" * 32)
        # Membership expiry or removal outside these events still disables the key.
        with self.ws.db:
            self.ws.db.execute("UPDATE members SET expires=? WHERE id=?", (self.now - 1, third["id"]))
        self.assertEqual(self.http("POST", "/device/v1/poll", key, {})[0], 401)
        jobs.tick(self.ws)
        self.assertIsNone(self.ws.db.execute("SELECT 1 FROM job_devices WHERE device=?", (device,)).fetchone())
        self.assertEqual(self.ws.db.execute("SELECT COUNT(*) FROM job_devices").fetchone()[0], 0)

    def test_library_routes(self):
        device, key = self.device(self.bob, "8" * 32)
        self.assertEqual(self.http("GET", "/device/v1/library", key), (200, self.manifest))
        self.assertEqual(self.http("GET", "/device/v1/library.sig", key), (200, b"signature bytes"))
        self.assertEqual(self.http("GET", "/device/v1/file", key, query="name=cleanup.ps1"), (200, CLEANUP))
        for query in ("name=../secret.txt", "name=%2e%2e%2fsecret.txt", "name=manifest.json", "name=gone.sh",
                      "name=/etc/passwd", "name=inventory.sh%00"):
            self.assertEqual(self.http("GET", "/device/v1/file", key, query=query)[0], 404, query)
        for query in ("", "name=cleanup.ps1&name=inventory.sh", "a=1&b=2&c=3"):
            self.assertEqual(self.http("GET", "/device/v1/file", key, query=query)[0], 400, query)
        self.assertEqual(self.http("GET", "/device/v1/library", "z" * 43)[0], 401)
        # A payload that changes after a job was queued is no longer delivered.
        run = self.call(self.admin, "jobs-run", devices=[device], job="inventory")["runs"][0]
        (self.library / "inventory.sh").write_bytes(INVENTORY + b"echo changed\n")
        self.assertEqual(self.poll(key)["runs"], [])
        jobs.tick(self.ws)
        self.assertEqual(self.poll(key)["runs"], [])
        self.assertEqual(self.ws.db.execute("SELECT state FROM job_runs WHERE id=?", (run,)).fetchone()[0], "cancelled")
        (self.library / "manifest.json.sig").unlink()
        self.assertEqual(self.http("GET", "/device/v1/library.sig", key)[0], 404)
        self.assertFalse(self.call(self.admin, "jobs-catalog")["library"]["signed"])



MSI, PKG = b"MSI installer bytes", b"xar! pkg bytes"


class Packages(Base):
    """Signed package manifests and workflows in the same library and trust root as scripts."""

    def setUp(self):
        super().setUp()
        (self.library / "agent.msi").write_bytes(MSI)
        (self.library / "agent.pkg").write_bytes(PKG)
        sha = lambda data: hashlib.sha256(data).hexdigest()
        package = lambda **fields: dict(dict(title="Package", timeout=600), **fields)
        manifest = json.loads(self.manifest)
        manifest["packages"] = [
            package(id="firefox-win", manager="winget", package="Mozilla.Firefox", source="winget", action="upgrade"),
            package(id="agent-msi", manager="msi", file="agent.msi", sha256=sha(MSI)),
            package(id="agent-pkg", manager="pkg", file="agent.pkg", sha256=sha(PKG), approval=True),
            package(id="wget", manager="brew", package="wget"),
            package(id="firefox-cask", manager="brew", package="firefox", cask=True),
            package(id="curl-apt", manager="apt", package="curl"),
            package(id="curl-dnf", manager="dnf", package="curl", action="upgrade"),
            package(id="firefox-flatpak", manager="flatpak", package="org.mozilla.firefox", remote="flathub"),
            package(id="choco", manager="choco", package="git"),
            package(id="dash", manager="winget", package="-v"),
            package(id="upper", manager="apt", package="Curl"),
            package(id="inject", manager="brew", package="wget;rm"),
            package(id="unsigned-msi", manager="msi", file="agent.msi"),
            package(id="mixed", manager="msi", file="agent.msi", sha256=sha(MSI), package="x"),
            package(id="no-remote", manager="flatpak", package="org.mozilla.firefox"),
            package(id="remove", manager="apt", package="curl", action="remove"),
            package(id="cask-apt", manager="apt", package="curl", cask=True),
            package(id="source-brew", manager="brew", package="wget", source="winget"),
            package(id="slow", manager="apt", package="curl", timeout=0),
            package(id="extra", manager="apt", package="curl", args={}),
            package(id="exe", manager="msi", file="agent.exe", sha256=sha(MSI)),
            package(id="wrong-digest", manager="pkg", file="agent.pkg", sha256="3" * 64),
            package(id="inventory", manager="apt", package="curl")]
        manifest["workflows"] = [
            dict(id="onboard", title="Onboard a PC", steps=[dict(job="builtin:system"), dict(job="cleanup", args={"days": 3}),
                                                            dict(job="firefox-win")], onFailure="continue"),
            dict(id="survey", title="Survey", steps=[dict(job="builtin:system"), dict(job="builtin:disks")]),
            dict(id="unknown-step", title="Bad", steps=[dict(job="nothing")]),
            dict(id="nested", title="Bad", steps=[dict(job="survey")]),
            dict(id="bad-args", title="Bad", steps=[dict(job="cleanup", args={"days": 999})]),
            dict(id="no-platform", title="Bad", steps=[dict(job="cleanup"), dict(job="wget")]),
            dict(id="long", title="Bad", steps=[dict(job="builtin:system")] * 21),
            dict(id="empty", title="Bad", steps=[]),
            dict(id="retry", title="Bad", steps=[dict(job="builtin:system")], onFailure="retry"),
            dict(id="builtin-args", title="Bad", steps=[dict(job="builtin:system", args={"x": 1})])]
        self.manifest = json.dumps(manifest).encode()
        (self.library / "manifest.json").write_bytes(self.manifest)
        self.open()

    def test_manifest_validation(self):
        catalog = self.call(self.admin, "jobs-catalog")
        library = {j["id"]: j for j in catalog["jobs"] if not j["builtin"]}
        self.assertEqual(sorted(library), sorted(["cleanup", "inventory", "firefox-win", "agent-msi", "agent-pkg", "wget",
                                                  "firefox-cask", "curl-apt", "curl-dnf", "firefox-flatpak", "onboard",
                                                  "survey"]))
        self.assertEqual(len(catalog["library"]["errors"]), 7 + 15 + 8)
        self.assertTrue(any("Duplicate job ID" in e for e in catalog["library"]["errors"] if e.startswith("Package 23")))
        self.assertEqual((library["firefox-win"]["type"], library["firefox-win"]["platforms"], library["firefox-win"]["kind"]),
                         ("package", ["windows"], "maintenance"))
        self.assertEqual((library["agent-pkg"]["package"], library["agent-pkg"]["approval"]), ("agent.pkg", True))
        onboard = library["onboard"]
        self.assertEqual((onboard["type"], onboard["kind"], onboard["platforms"], onboard["timeout"], onboard["steps"]),
                         ("workflow", "maintenance", ["windows"], 120 + 60 + 600,
                          ["builtin:system", "cleanup", "firefox-win"]))
        self.assertEqual((library["survey"]["kind"], library["survey"]["platforms"]), ("diagnostic", ["windows", "macos", "linux"]))
        self.assertEqual(self.http("GET", "/device/v1/file", self.device(self.bob, "9" * 32)[1], query="name=agent.msi"),
                         (200, MSI))

    def test_queue_and_delivery(self):
        device, key = self.device(self.bob, "a" * 32)
        mac, apple = self.device(self.bob, "b" * 32, platform="macOS Sonoma (14.5)")
        quiet, listener = self.device(self.eve, "c" * 32, consent="diagnostics")
        self.assertRaises(Error, self.call, self.admin, "jobs-run", devices=[device], job="firefox-win", args={"x": 1})
        run = self.call(self.admin, "jobs-run", devices=[device, mac], job="firefox-win")
        self.assertEqual((run["state"], run["skipped"]), ("queued", [{"device": mac, "reason": "platform"}]))
        with self.assertRaises(Error) as err:
            self.call(self.admin, "jobs-run", devices=[quiet], job="firefox-win")
        self.assertEqual((err.exception.status, str(err.exception)), (409, "No selected device can run this job: device consent."))
        self.assertEqual(self.poll(key)["runs"], [{"id": run["runs"][0], "job": "firefox-win", "kind": "maintenance",
                                                   "args": {}, "timeout": 600, "type": "package"}])
        # A package that asks for approval waits for another administrator, even without FLUX_JOB_APPROVAL.
        signed = self.call(self.admin, "jobs-run", devices=[mac], job="agent-pkg")
        self.assertEqual(signed["state"], "approval")
        self.assertRaises(Error, self.call, self.admin, "jobs-approve", batch=signed["batch"])
        self.call(self.second, "jobs-approve", batch=signed["batch"])
        self.assertEqual([r["type"] for r in self.poll(apple)["runs"]], ["package"])
        # The diagnostic workflow needs only diagnostics consent.
        survey = self.call(self.admin, "jobs-run", devices=[quiet], job="survey")
        self.assertEqual(self.poll(listener)["runs"][0]["type"], "workflow")
        # A package whose definition changes after queueing is not delivered.
        with self.assertRaises(Error) as err:
            self.call(self.admin, "jobs-run", devices=[device], job="curl-dnf")
        self.assertEqual(str(err.exception), "No selected device can run this job: platform.")
        waiting = self.call(self.admin, "jobs-run", devices=[device], job="agent-msi")
        manifest = json.loads(self.manifest)
        manifest["packages"][1]["timeout"] = 900
        (self.library / "manifest.json").write_bytes(json.dumps(manifest).encode())
        self.assertEqual(self.poll(key)["runs"], [])
        state = self.ws.db.execute("SELECT state,error FROM job_runs WHERE id=?", (waiting["runs"][0],)).fetchone()
        self.assertEqual(tuple(state), ("cancelled", "The job changed or left the library after it was queued."))
        self.assertEqual(survey["state"], "queued")

    def test_workflow_results(self):
        device, key = self.device(self.bob, "d" * 32)
        run = self.call(self.admin, "jobs-run", devices=[device], job="onboard")["runs"][0]
        script = self.call(self.admin, "jobs-run", devices=[device], job="cleanup")["runs"][0]
        self.assertEqual([r["type"] if "type" in r else r["file"] for r in self.poll(key)["runs"]], ["workflow", "cleanup.ps1"])
        step = lambda job, status="done", **extra: dict(dict(job=job, status=status, exit=0, output="ok",
                                                             started=self.now - 5, finished=self.now), **extra)
        good = [step("builtin:system"), step("cleanup", "failed", exit=1, error="Access denied"), step("firefox-win")]
        for steps, status in (([dict(good[0], status="maybe")], 400), ([dict(good[0], job="../x")], 400),
                              ([dict(good[0], output="x" * 16385)], 413), ([dict(good[0], error="x" * 2049)], 413),
                              ([good[0]] * 21, 400), ([], 400), ([dict(good[0], colour=1)], 400),
                              ([dict(good[0], started=10, finished=5)], 400), (good[0], 400)):
            self.assertEqual(self.report(key, run, status="failed", steps=steps)[0], status, steps)
        self.assertEqual(self.report(key, script, steps=good)[0], 400)
        self.assertEqual(self.report(key, run, status="failed", exit=1, output="2 of 3 steps done", steps=good)[0], 200)
        output = self.call(self.admin, "jobs-output", run=run)
        self.assertEqual([(s["job"], s["status"], s["error"]) for s in output["steps"]],
                         [("builtin:system", "done", ""), ("cleanup", "failed", "Access denied"), ("firefox-win", "done", "")])
        listed = next(r for r in self.call(self.admin, "jobs-runs")["runs"] if r["id"] == run)
        self.assertEqual((listed["type"], listed["steps"][1]), ("workflow", {"job": "cleanup", "status": "failed"}))
        self.assertIsNone(self.call(self.bob, "jobs-output", run=script)["steps"])
        self.assertNotIn("Access denied", json.dumps(self.call(self.owner, "audit")["events"]))

    def test_background_hashing(self):
        hashed = []
        original = jobs.file_digest
        jobs.file_digest = lambda path: hashed.append(path.name) or original(path)
        self.addCleanup(setattr, jobs, "file_digest", original)
        (self.library / "new.pkg").write_bytes(PKG + b"new")
        manifest = json.loads(self.manifest)
        manifest["packages"].append(dict(id="new", title="New", manager="pkg", file="new.pkg", timeout=60,
                                         sha256=hashlib.sha256(PKG + b"new").hexdigest()))
        (self.library / "manifest.json").write_bytes(json.dumps(manifest).encode())
        # The background worker hashes the new installer, so the lookup under the workspace lock does not.
        jobs.tick(self.ws)
        self.assertEqual(hashed, ["new.pkg"])
        self.assertEqual(jobs.lookup(self.ws.jobs, "new")["size"], len(PKG) + 3)
        self.assertEqual(hashed, ["new.pkg"])

    def test_runs_wait_for_rehashed_files(self):
        device, key = self.device(self.bob, "e" * 32)
        script = self.call(self.admin, "jobs-run", devices=[device], job="cleanup")["runs"][0]
        flow = self.call(self.admin, "jobs-run", devices=[device], job="onboard")["runs"][0]
        state = lambda run: self.ws.db.execute("SELECT state FROM job_runs WHERE id=?", (run,)).fetchone()[0]
        # Copied again with the same contents. The script and the workflow that uses it wait for the worker.
        os.utime(self.library / "cleanup.ps1", ns=(1, 1))
        self.assertEqual(self.poll(key)["runs"], [])
        self.assertEqual((state(script), state(flow)), ("queued", "queued"))
        jobs.tick(self.ws)
        self.assertEqual(sorted(r["id"] for r in self.poll(key)["runs"]), sorted([script, flow]))

    def test_requests_never_hash(self):
        reads, original = [], jobs.file_digest

        def digest(path):
            reads.append((path.name, self.ws.lock.locked()))
            value = original(path)
            if len(reads) == 1:
                path.write_bytes(MSI + b"late")  # The copy finished while the worker read it.
            return value
        jobs.file_digest = digest
        self.addCleanup(setattr, jobs, "file_digest", original)
        (self.library / "late.msi").write_bytes(MSI)
        with open(self.library / "huge.msi", "wb") as handle:
            handle.truncate(2048 * jobs.MIB + 1)
        manifest = json.loads(self.manifest)
        manifest["packages"] += [dict(id=name, title="Late", manager="msi", file=f"{name}.msi", timeout=60,
                                      sha256=hashlib.sha256(MSI + b"late").hexdigest()) for name in ("late", "huge")]
        (self.library / "manifest.json").write_bytes(json.dumps(manifest).encode())
        listed = lambda: [j["id"] for j in self.call(self.admin, "jobs-catalog")["jobs"]]
        errors = lambda: self.call(self.admin, "jobs-catalog")["library"]["errors"]
        # Requests hold the workspace lock, so they only use digests from the background worker.
        self.assertNotIn("late", listed())
        self.assertTrue(any("not hashed yet" in e for e in errors()))
        self.assertEqual(reads, [])
        jobs.tick(self.ws)
        self.assertNotIn("late", listed())
        jobs.tick(self.ws)
        self.assertIn("late", listed())
        # An installer over 2 GiB is refused without being read.
        self.assertEqual(reads, [("late.msi", False)] * 2)
        self.assertTrue(any("Payload too large" in e for e in errors()))
        self.assertNotIn("huge", listed())

    def test_schema_migration(self):
        import sqlite3
        db = sqlite3.connect(":memory:")
        db.execute("""CREATE TABLE job_runs(id INTEGER PRIMARY KEY, batch TEXT, device INTEGER, job TEXT, kind TEXT,
            args TEXT, sha256 TEXT, creator INTEGER, approver INTEGER, state TEXT, created INTEGER,
            not_before INTEGER, expires INTEGER, timeout INTEGER DEFAULT 0, delivered INTEGER DEFAULT 0,
            started INTEGER DEFAULT 0, finished INTEGER DEFAULT 0, exit INTEGER, output TEXT, error TEXT)""")
        jobs.setup(db)
        jobs.setup(db)
        self.assertLessEqual({"type", "steps"}, {row[1] for row in db.execute("PRAGMA table_info(job_runs)")})


if __name__ == "__main__":
    unittest.main()
