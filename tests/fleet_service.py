import hashlib
import hmac
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import fleet, rollout

PARENTS = {"FLUX_GROUP_PARENTS": '{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'}
HARDWARE = dict(cpu="Test CPU", cores=8, memoryMiB=16384, gpus=["Test GPU"],
                disks=[dict(name="C:", totalMiB=1000, freeMiB=500)], displays=["1920x1080@60", "2560x1440@59.94"])
UPDATES = dict(os="Windows", version="10.0.22631", build="22631.4602", lastInstalled=0, pending=0, automatic=True)
POSTURE = dict(firewall=True, diskEncryption=True, screenLock=True, antivirus=True, antivirusName="Defender", vpn=True)


class Base(unittest.TestCase):
    def setUp(self):
        self.now = 1_700_000_000
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.count = 0
        self.open()

    def open(self, **config):
        self.count += 1
        self.ws = Workspace(pathlib.Path(self.temp.name) / f"w{self.count}.sqlite", lambda: self.now,
                            dict(PARENTS, FLUX_FLEET_ALERTS="1", **config))
        self.addCleanup(self.ws.db.close)
        self.owner = dict(session=self.ws.call(self.ws.initialize("Studio", "Owner"), "login", {})["session"], id=1)
        self.admin = self.issue("Admin", "admin", "Studio")
        self.lead = self.issue("Lead", "admin", "Audio", scope="Audio")
        self.bob = self.issue("Bob", "member", "Mix")
        self.eve = self.issue("Eve", "member", "Edit")

    def issue(self, name, role, team, **extra):
        user = self.ws.call(self.owner["session"], "issue", dict(name=name, role=role, team=team, days=0, **extra))
        user["session"] = self.ws.call(user["key"], "login", {})["session"]
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["session"], action, body)

    def enroll(self, user, installation, platform="Windows 11 Pro", **extra):
        body = dict(installation=installation, name=user.get("name", "Desk") + installation[:2], platform=platform,
                    arch="x86_64", version="1.0.0", cores=8, screens=1, **extra)
        return self.call(user, "enroll", **body)["id"]

    def report(self, user, installation, **sections):
        self.now += 11
        return self.call(user, "fleet-report", installation=installation, **sections)["compliance"]


class Fleet(Base):
    def test_report_validation_and_storage(self):
        device = self.enroll(self.bob, "a" * 32)
        software = [dict(name="Steam", version="1.0", publisher="Valve"), dict(name="Office", version="16")]
        result = self.report(self.bob, "a" * 32, hardware=HARDWARE, updates=dict(UPDATES, lastInstalled=self.now),
                             posture=POSTURE, software=software)
        self.assertEqual(result, {"ok": True, "issues": []})
        self.assertRaises(Error, self.call, self.bob, "fleet-report", installation="a" * 32, posture=POSTURE)
        self.report(self.bob, "a" * 32, posture=dict(POSTURE, firewall=None))
        info = self.call(self.bob, "fleet-device", id=device)
        self.assertEqual(info["hardware"], HARDWARE)
        self.assertIsNone(info["posture"]["firewall"])
        self.assertEqual([s["name"] for s in info["software"]], ["Office", "Steam"])
        self.assertEqual(info["software"][0]["publisher"], "")
        self.assertEqual(self.ws.db.execute("SELECT seen FROM devices WHERE id=?", (device,)).fetchone()[0], self.now)
        bad = [dict(extra=1), dict(hardware=dict(HARDWARE, colour="red")), dict(hardware=dict(cores=True)),
               dict(hardware=dict(disks=[dict(name="D:", totalMiB=10, freeMiB=11)])),
               dict(hardware=dict(displays=["big"])), dict(hardware=dict(gpus=["x"] * 9)),
               dict(software=[dict(name="x")] * 3001), dict(software=[dict(name=" ")]),
               dict(software=[dict(name="a\nb")]), dict(updates=dict(UPDATES, pending=-1)),
               dict(updates=dict(UPDATES, automatic="yes")), dict(posture=dict(POSTURE, firewall="yes")),
               dict(posture=dict(POSTURE, antivirusName="x" * 65))]
        for body in bad:
            self.now += 11
            with self.assertRaises(Error) as err:
                self.call(self.bob, "fleet-report", installation="a" * 32, **body)
            self.assertEqual(err.exception.status, 400, body)
        self.now += 11
        with self.assertRaises(Error) as err:
            self.call(self.eve, "fleet-report", installation="a" * 32, posture=POSTURE)
        self.assertEqual(err.exception.status, 410)
        self.assertRaises(Error, self.call, self.bob, "fleet-report", installation="A" * 32)

    def test_policy_and_compliance(self):
        device = self.enroll(self.bob, "b" * 32)
        policy = dict(minimumVersions={"Windows": "10.0.22631", "macOS": "14.0"}, requireFirewall=True,
                      requireEncryption=True, maxUpdateAgeDays=30, maxPending=2, blockedSoftware=["steam", "Steam"],
                      requiredSoftware=["Defender ATP"], staleMinutes=10)
        self.assertRaises(Error, self.call, self.lead, "fleet-policy", policy=policy)
        self.assertRaises(Error, self.call, self.bob, "fleet-policy")
        saved = self.call(self.owner, "fleet-policy", policy=policy)["policy"]
        self.assertEqual(saved["blockedSoftware"], ["steam"])
        self.assertEqual(self.call(self.lead, "fleet-policy")["policy"], saved)
        for invalid in (dict(color=1), dict(minimumVersions={"Windows": "x"}), dict(vpnNetworks=["10.0.0.0/33"]),
                        dict(staleMinutes=0), dict(blockedSoftware=["x"] * 101), dict(requireFirewall=1),
                        dict(maxPending=-2)):
            self.assertRaises(Error, self.call, self.admin, "fleet-policy", policy=invalid)
        result = self.report(self.bob, "b" * 32, posture=dict(POSTURE, firewall=False, diskEncryption=None),
                             updates=dict(UPDATES, version="10.0.19045", lastInstalled=self.now - 40 * 86400, pending=3),
                             software=[dict(name="Steam Client"), dict(name="Office")])
        self.assertFalse(result["ok"])
        self.assertEqual(set(result["issues"]), {
            "Firewall is off", "Disk encryption status unknown", "Windows 10.0.19045 is older than 10.0.22631",
            "No updates installed for 40 days", "3 updates pending", "Blocked software installed: steam",
            "Required software missing: Defender ATP"})
        result = self.report(self.bob, "b" * 32, posture=POSTURE, software=[dict(name="Microsoft Defender ATP")],
                             updates=dict(UPDATES, version="10.0.22631.1", lastInstalled=self.now, pending=2))
        self.assertEqual(result, {"ok": True, "issues": []})
        self.now += 8 * 86400
        for user in (self.admin, self.bob):
            user["session"] = self.ws.call(user["key"], "login", {})["session"]
        stale = self.call(self.admin, "fleet-device", id=device)["compliance"]["issues"]
        self.assertIn("No check-in for 11520 minutes", stale)
        self.assertIn("Security status not reported in 7 days", stale)
        self.assertIn("Software inventory not reported in 7 days", stale)
        self.assertTrue(fleet.older((10, 0, 19045), (10, 0, 22631)))
        self.assertTrue(fleet.older((14,), (14, 0, 1)))
        self.assertFalse(fleet.older((14, 1), (14, 0, 9)))
        self.assertFalse(fleet.older((14, 0), (14,)))
        mac = self.enroll(self.bob, "c" * 32, platform="macOS Sonoma (14.5)")
        result = self.report(self.bob, "c" * 32, posture=POSTURE, software=[dict(name="Defender ATP")],
                             updates=dict(UPDATES, os="macOS", version="13.6", lastInstalled=self.now))
        self.assertEqual(result["issues"], ["macOS 13.6 is older than 14.0"])
        self.assertTrue(self.call(self.bob, "fleet-device", id=mac)["compliance"]["issues"])

    def test_policy_change_rechecks_software_in_background(self):
        device = self.enroll(self.bob, "d" * 32)
        self.report(self.bob, "d" * 32, software=[dict(name="Torrent Pro")])
        self.call(self.owner, "fleet-policy", policy=dict(blockedSoftware=["torrent"]))
        listed = self.call(self.admin, "fleet-devices")["devices"][0]["compliance"]
        self.assertEqual(listed, {"ok": True, "issues": [], "pending": True})
        self.assertEqual(self.call(self.admin, "fleet-device", id=device)["compliance"]["issues"],
                         ["Blocked software installed: torrent"])
        fleet.tick(self.ws)
        listed = self.call(self.admin, "fleet-devices")["devices"][0]
        self.assertEqual(listed["compliance"]["issues"], ["Blocked software installed: torrent"])
        self.assertEqual(listed["alerts"], 1)

    def test_visibility_and_search(self):
        mine = self.enroll(self.bob, "e" * 32)
        theirs = self.enroll(self.eve, "f" * 32)
        self.report(self.bob, "e" * 32, software=[dict(name="Steam"), dict(name="50% Off Tool"), dict(name="a_b")])
        self.report(self.eve, "f" * 32, software=[dict(name="Steam Beta"), dict(name="500 Off"), dict(name="axb")])
        ids = lambda user: {d["id"] for d in self.call(user, "fleet-devices")["devices"]}
        self.assertEqual(ids(self.admin), {mine, theirs})
        self.assertEqual(ids(self.lead), {mine})
        self.assertEqual(ids(self.bob), {mine})
        self.assertEqual(ids(self.eve), {theirs})
        self.assertRaises(Error, self.call, self.lead, "fleet-device", id=theirs)
        self.assertRaises(Error, self.call, self.bob, "fleet-device", id=theirs)
        search = lambda user, query: sorted(r["name"] for r in self.call(user, "fleet-software", query=query)["software"])
        self.assertEqual(search(self.admin, "steam"), ["Steam", "Steam Beta"])
        self.assertEqual(search(self.lead, "steam"), ["Steam"])
        self.assertEqual(search(self.admin, "%"), ["50% Off Tool"])
        self.assertEqual(search(self.admin, "_"), ["a_b"])
        self.assertRaises(Error, self.call, self.bob, "fleet-software", query="steam")

    def test_alerts_and_signed_delivery(self):
        secret = "s" * 40
        self.open(FLUX_ALERT_WEBHOOK="https://alerts.test/in", FLUX_ALERT_SECRET=secret)
        self.assertRaises(Error, Workspace, ":memory:", config={"FLUX_ALERT_WEBHOOK": "http://alerts.test/in",
                                                                "FLUX_ALERT_SECRET": secret})
        self.assertRaises(Error, Workspace, ":memory:", config={"FLUX_ALERT_WEBHOOK": "https://alerts.test/in",
                                                                "FLUX_ALERT_SECRET": "short"})
        sent = []
        self.ws.fleet.send = sent.append
        device = self.enroll(self.bob, "1" * 32)
        self.enroll(self.eve, "2" * 32)
        self.call(self.owner, "fleet-policy", policy=dict(requireFirewall=True, staleMinutes=10))
        self.report(self.bob, "1" * 32, posture=dict(POSTURE, firewall=False))
        self.report(self.eve, "2" * 32, posture=dict(POSTURE, firewall=False))
        fleet.tick(self.ws)
        fleet.tick(self.ws)
        alerts = self.call(self.admin, "fleet-alerts")["alerts"]
        self.assertEqual(len(alerts), 2)
        self.assertEqual([a["detail"] for a in self.call(self.lead, "fleet-alerts")["alerts"]], ["Firewall is off"])
        self.assertRaises(Error, self.call, self.bob, "fleet-alerts")
        self.assertEqual(len(sent), 1)
        request = sent[0]
        stamp = request.get_header("X-flux-time")
        expected = hmac.new(secret.encode(), stamp.encode() + b"." + request.data, hashlib.sha256).hexdigest()
        self.assertEqual(request.get_header("X-flux-signature"), "sha256=" + expected)
        self.assertEqual([a["state"] for a in json.loads(request.data)["alerts"]], ["opened", "opened"])
        mine = next(a for a in alerts if a["device"] == device)
        self.assertRaises(Error, self.call, self.lead, "fleet-resolve", id=next(a["id"] for a in alerts if a["device"] != device),
                          note="Not mine")
        self.call(self.lead, "fleet-resolve", id=mine["id"], note="Accepted for this week")
        self.assertRaises(Error, self.call, self.lead, "fleet-resolve", id=mine["id"], note="Again")
        fleet.tick(self.ws)
        # Resolved by hand while the firewall is still off, so it stays quiet.
        self.assertEqual(len(self.call(self.lead, "fleet-alerts")["alerts"]), 0)
        self.assertEqual([a["state"] for a in json.loads(sent[-1].data)["alerts"]], ["resolved"])

        def offline(_):
            raise OSError("offline")
        self.ws.fleet.send = offline
        self.report(self.bob, "1" * 32, posture=POSTURE)
        fleet.tick(self.ws)
        self.report(self.bob, "1" * 32, posture=dict(POSTURE, firewall=False))
        fleet.tick(self.ws)
        self.assertEqual(len(self.call(self.lead, "fleet-alerts")["alerts"]), 1)
        self.assertTrue(self.call(self.owner, "directory")["features"]["fleet"]["deliveryError"])
        count = len(sent)
        self.ws.fleet.send = sent.append
        fleet.tick(self.ws)
        self.assertEqual(len(sent), count + 1)
        self.assertEqual([a["state"] for a in json.loads(sent[-1].data)["alerts"]], ["opened"])
        self.assertFalse(self.call(self.owner, "directory")["features"]["fleet"]["deliveryError"])
        self.now += 11 * 60
        fleet.tick(self.ws)
        kinds = {a["kind"] for a in self.call(self.lead, "fleet-alerts")["alerts"]}
        self.assertEqual(kinds, {"posture", "stale"})
        self.call(self.bob, "heartbeat", installation="1" * 32)
        fleet.tick(self.ws)
        self.assertEqual({a["kind"] for a in self.call(self.lead, "fleet-alerts")["alerts"]}, {"posture"})
        events = fleet.alerts_since(self.ws, 0, 100)
        self.assertEqual([e["event"] for e in events], sorted(e["event"] for e in events))
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        self.assertIn("alert opened", actions)
        self.assertIn("alert resolved", actions)
        # Eve's device has both a posture and a stale alert, outside the lead's department.
        self.assertEqual(self.call(self.owner, "directory")["features"]["fleet"]["openAlerts"], 3)
        self.assertEqual(self.call(self.lead, "directory")["features"]["fleet"]["openAlerts"], 1)

    def test_low_disk_alert_without_fleet_report(self):
        health = dict(totalMiB=1000, freeMiB=50, kernel="10", qt="6.8.3", edition="Full")
        self.enroll(self.bob, "3" * 32, health=health)
        fleet.tick(self.ws)
        self.assertEqual([a["kind"] for a in self.call(self.admin, "fleet-alerts")["alerts"]], ["low-disk"])
        self.call(self.bob, "heartbeat", installation="3" * 32, health=dict(health, freeMiB=500))
        fleet.tick(self.ws)
        self.assertEqual(self.call(self.admin, "fleet-alerts")["alerts"], [])
        self.assertEqual(len(self.call(self.admin, "fleet-alerts", open=False)["alerts"]), 1)

    def test_admission(self):
        self.assertEqual(fleet.admit(self.ws, self.bob["id"], None, None, self.now), (True, ""))
        self.open(FLUX_VPN_NETWORKS="10.8.0.0/16, fd00::/8")
        for remote, allowed in (("10.8.1.5", True), ("::ffff:10.8.0.9", True), ("fd00::5", True),
                                ("192.168.1.1", False), ("garbage", False), (None, False)):
            self.assertEqual(fleet.admit(self.ws, self.bob["id"], remote, None, self.now)[0], allowed, remote)
        self.assertRaises(Error, Workspace, ":memory:", config={"FLUX_VPN_NETWORKS": "10.0.0.1/8"})
        self.open(FLUX_REQUIRE_COMPLIANT="1")
        admit = lambda installation, remote="10.0.0.2": fleet.admit(self.ws, self.bob["id"], remote, installation, self.now)
        self.assertFalse(admit(None)[0])
        self.assertFalse(admit("4" * 32)[0])
        self.enroll(self.bob, "4" * 32)
        self.assertEqual(admit("4" * 32), (False, "Send this device's status before joining."))
        self.call(self.owner, "fleet-policy", policy=dict(requireFirewall=True))
        self.report(self.bob, "4" * 32, posture=dict(POSTURE, firewall=False))
        self.assertEqual(admit("4" * 32), (False, "This device does not meet workspace requirements: Firewall is off."))
        self.report(self.bob, "4" * 32, posture=POSTURE)
        self.assertEqual(admit("4" * 32), (True, ""))
        self.assertFalse(fleet.admit(self.ws, self.eve["id"], "10.0.0.2", "4" * 32, self.now)[0])
        self.call(self.owner, "fleet-policy", policy=dict(requireFirewall=True, vpnNetworks=["10.9.0.0/16"]))
        self.assertEqual(admit("4" * 32)[1], "Connect through the organization's VPN to join.")
        self.assertTrue(admit("4" * 32, "10.9.3.3")[0])
        self.now += 11 * 60
        self.assertIn("No check-in", admit("4" * 32, "10.9.3.3")[1])

    def test_removed_devices_lose_their_records(self):
        device = self.enroll(self.bob, "5" * 32)
        other = self.enroll(self.eve, "6" * 32)
        self.call(self.owner, "fleet-policy", policy=dict(requireFirewall=True))
        self.report(self.bob, "5" * 32, posture=dict(POSTURE, firewall=False), software=[dict(name="Tool")])
        self.report(self.eve, "6" * 32, posture=dict(POSTURE, firewall=False), software=[dict(name="Tool")])
        fleet.tick(self.ws)
        self.call(self.owner, "forget", id=device)
        self.call(self.owner, "revoke", id=self.eve["id"])
        for table in ("fleet_reports", "fleet_software", "fleet_alerts"):
            self.assertEqual(self.ws.db.execute(f"SELECT COUNT(*) FROM {table} WHERE device IN (?,?)",
                                                (device, other)).fetchone()[0], 0, table)
        self.assertEqual(fleet.alerts_since(self.ws, 0), [])


class Rollout(Base):
    def save(self, name, settings, user=None):
        return self.call(user or self.owner, "rollout-save", name=name, settings=settings)

    def test_schema(self):
        full = dict(allowInternet=False, relays=["https://relay1.example.org", "https://relay2.example.org:8443/"],
                    savedAccess=False, fileSharing=True, clipboardSync=False, history=True, recordingIndex=True,
                    archiveRecordings=True, recordSessions=True, invitationMinutes=5, watermark=" Studio ", personal=False,
                    jobs="diagnostics", fleetReports=True, locked=["personal", "allowInternet"])
        self.save("Standard", full)
        stored = self.call(self.admin, "rollout-profiles")["profiles"][0]["settings"]
        self.assertEqual(stored["relays"], ["https://relay1.example.org", "https://relay2.example.org:8443"])
        self.assertEqual(stored["watermark"], "Studio")
        self.assertEqual(stored["locked"], ["allowInternet", "personal"])
        for invalid in (dict(colors=True), dict(relays=["http://relay.example.org"]),
                        dict(relays=["https://relay.example.org/path"]), dict(relays=["https://r.example"] * 2),
                        dict(relays=[f"https://r{i}.example" for i in range(9)]), dict(invitationMinutes=0),
                        dict(invitationMinutes=11), dict(invitationMinutes=True), dict(watermark="x" * 49),
                        dict(jobs="all"), dict(jobs=["off"]), dict(history=True, locked=["personal"]),
                        dict(history=True, locked=["locked"]), dict(history=True, locked=["history", "history"]),
                        dict(personal="yes"), dict(relays="https://r.example")):
            self.assertRaises(Error, self.save, "Bad", invalid)
        self.assertRaises(Error, self.save, "Lead", dict(history=True), self.lead)
        self.assertRaises(Error, self.save, "x\ny", dict(history=True))
        self.assertRaises(Error, self.call, self.bob, "rollout-profiles")
        self.assertRaises(Error, self.call, self.lead, "rollout-assign", profile="Standard", groups=["Audio"])
        self.save("standard", dict(history=False))
        self.assertEqual([p["name"] for p in self.call(self.admin, "rollout-profiles")["profiles"]], ["Standard"])

    def test_assignment_precedence_and_status(self):
        bob = self.enroll(self.bob, "7" * 32)
        eve = self.enroll(self.eve, "8" * 32)
        mine = self.enroll(self.owner, "9" * 32)
        settings = lambda user, installation: self.call(user, "rollout-settings", installation=installation)
        self.assertEqual(settings(self.bob, "7" * 32), {"profile": None, "settings": {},
                                                         "version": hashlib.sha256(b"{}").hexdigest()})
        self.save("Default", dict(history=True))
        self.save("Studio", dict(history=False))
        self.save("Audio", dict(fileSharing=False, history=False))
        self.save("Pinned", dict(personal=False))
        self.call(self.owner, "rollout-assign", profile="Studio", groups=["Studio"])
        self.assertEqual(settings(self.bob, "7" * 32)["profile"], "Studio")
        result = self.call(self.admin, "rollout-assign", profile="audio", groups=["Audio"])
        self.assertEqual(result, {"profile": "Audio", "groups": ["Audio"], "devices": []})
        self.assertEqual(settings(self.bob, "7" * 32)["profile"], "Audio")
        self.assertEqual(settings(self.eve, "8" * 32)["profile"], "Studio")
        self.assertEqual(settings(self.owner, "9" * 32)["profile"], "Default")
        self.call(self.owner, "rollout-assign", profile="Pinned", devices=[bob])
        pinned = settings(self.bob, "7" * 32)
        self.assertEqual(pinned["settings"], {"personal": False})
        self.assertEqual(pinned["version"], rollout.version({"personal": False}))
        self.assertEqual(rollout.version({"a": 1, "b": 2}), rollout.version({"b": 2, "a": 1}))
        self.assertRaises(Error, settings, self.eve, "7" * 32)
        self.assertRaises(Error, self.call, self.owner, "rollout-assign", profile="Pinned", devices=[9999])
        self.assertRaises(Error, self.call, self.owner, "rollout-assign", profile="Missing", groups=["Audio"])
        self.call(self.bob, "rollout-applied", installation="7" * 32, version=pinned["version"], ok=True)
        self.call(self.eve, "rollout-applied", installation="8" * 32, version="0" * 64, ok=False,
                  errors=["Relay list locked by the operating system policy"])
        for invalid in (dict(version="x"), dict(ok=1), dict(errors=["x" * 201]), dict(errors=["e"] * 21),
                        dict(extra=True)):
            self.assertRaises(Error, self.call, self.bob, "rollout-applied",
                              **dict(dict(installation="7" * 32, version=pinned["version"], ok=True), **invalid))
        status = {r["device"]: r for r in self.call(self.admin, "rollout-status")["devices"]}
        self.assertTrue(status[bob]["current"])
        self.assertEqual((status[eve]["ok"], status[eve]["current"]), (False, False))
        self.assertEqual(status[mine]["applied"], None)
        self.assertEqual({r["device"] for r in self.call(self.lead, "rollout-status")["devices"]}, {bob})
        self.assertRaises(Error, self.call, self.bob, "rollout-status")
        self.assertEqual(self.call(self.lead, "rollout-profiles")["profiles"][2]["devices"], [bob])
        self.call(self.owner, "rollout-assign", profile=None, devices=[bob])
        self.assertEqual(settings(self.bob, "7" * 32)["profile"], "Audio")
        self.call(self.owner, "rollout-delete", name="Audio")
        self.assertEqual(settings(self.bob, "7" * 32)["profile"], "Studio")
        self.call(self.owner, "rollout-delete", name="Default")
        self.assertEqual(settings(self.owner, "9" * 32)["profile"], None)
        self.assertRaises(Error, self.call, self.owner, "rollout-delete", name="Audio")
        self.assertTrue(self.call(self.bob, "directory")["features"]["rollout"]["active"])
        self.call(self.owner, "rollout-assign", profile="Pinned", devices=[bob])
        self.call(self.owner, "forget", id=bob)
        for table in ("rollout_devices", "rollout_applied"):
            self.assertEqual(self.ws.db.execute(f"SELECT COUNT(*) FROM {table} WHERE device=?", (bob,)).fetchone()[0], 0)
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        for action in ("settings profile saved", "settings profile assigned", "settings profile deleted"):
            self.assertIn(action, actions)


if __name__ == "__main__":
    unittest.main()
