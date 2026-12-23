"""Device inventory, update status, security posture and alert delivery.

Members opt in per device. A report comes from the signed-in owner of a device
enrolled through the built-in "enroll" action. Everything is self-reported and
cannot attest a device. Only the request address check uses server-side data.
"""
import hashlib
import hmac
import ipaddress
import json
import re
from urllib.request import Request

if __package__:
    from .identity import Error, https, opened, require
    from .operations import integer, text
else:
    from identity import Error, https, opened, require
    from operations import integer, text

INSTALLATION = re.compile(r"[0-9a-f]{32}")
DISPLAY = re.compile(r"[1-9][0-9]{0,4}x[1-9][0-9]{0,4}(?:@[0-9]{1,3}(?:\.[0-9]{1,3})?)?")
DOTTED = re.compile(r"[0-9]{1,9}(?:\.[0-9]{1,9}){0,5}")
LARGE = 2**31 - 1
REPORT_DAYS = 7  # An older section counts as not reported.
SECTIONS = ("hardware", "updates", "posture")
POSTURE = (("firewall", "requireFirewall", "Firewall"), ("diskEncryption", "requireEncryption", "Disk encryption"),
           ("screenLock", "requireScreenLock", "Screen lock"), ("antivirus", "requireAntivirus", "Antivirus"))
DEFAULT = dict(minimumVersions={}, requireFirewall=False, requireEncryption=False, requireScreenLock=False,
               requireAntivirus=False, maxUpdateAgeDays=0, maxPending=-1, blockedSoftware=[],
               requiredSoftware=[], vpnNetworks=[], staleMinutes=10)
SOFTWARE_KINDS = {"blocked-software", "required-software"}
EXTERNAL = ("vulnerability", "outdated")  # Alert kinds that vulns.py opens and resolves itself.


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS fleet_reports(device INTEGER PRIMARY KEY, at INTEGER,
            hardware TEXT, hardware_at INTEGER DEFAULT 0, updates TEXT, updates_at INTEGER DEFAULT 0,
            posture TEXT, posture_at INTEGER DEFAULT 0, software_at INTEGER DEFAULT 0,
            software_count INTEGER DEFAULT 0, matches TEXT, matches_policy TEXT);
        CREATE TABLE IF NOT EXISTS fleet_software(device INTEGER, name TEXT, version TEXT, publisher TEXT);
        CREATE INDEX IF NOT EXISTS fleet_software_by_device ON fleet_software(device);
        CREATE TABLE IF NOT EXISTS fleet_alerts(id INTEGER PRIMARY KEY, device INTEGER, kind TEXT, key TEXT,
            detail TEXT, opened INTEGER, resolved INTEGER DEFAULT 0, cleared INTEGER DEFAULT 0, note TEXT);
        CREATE UNIQUE INDEX IF NOT EXISTS fleet_alerts_open ON fleet_alerts(device,kind,key) WHERE resolved=0;
        CREATE TABLE IF NOT EXISTS fleet_alert_events(id INTEGER PRIMARY KEY, alert INTEGER, state TEXT, at INTEGER);
        CREATE TABLE IF NOT EXISTS fleet_state(name TEXT PRIMARY KEY, value TEXT);
    """)


def networks(values, field):
    found = []
    for value in values:
        if value.strip():
            try:
                found.append(ipaddress.ip_network(value.strip()))
            except ValueError as exc:
                raise Error(f"Use CIDR networks in {field}.", 400) from exc
    require(len(found) <= 64, f"Too many networks in {field}.", 400)
    return found


def deliver(request):
    with opened(request, 5, 10) as response:
        if not 200 <= response.status < 300:
            raise ValueError("Delivery failed")


class Settings:
    def __init__(self, config):
        self.webhook = config.get("FLUX_ALERT_WEBHOOK", "")
        self.secret = config.get("FLUX_ALERT_SECRET", "")
        require(not self.webhook or (https(self.webhook) and len(self.secret) >= 32),
                "Set an HTTPS FLUX_ALERT_WEBHOOK and an independent 32+ character FLUX_ALERT_SECRET.", 400)
        self.require_compliant = config.get("FLUX_REQUIRE_COMPLIANT", "0") == "1"
        # Alerts add audit events for every device that reports health, so they start only on request.
        self.alerts = config.get("FLUX_FLEET_ALERTS", "0") == "1"
        self.vpn = networks(config.get("FLUX_VPN_NETWORKS", "").split(","), "FLUX_VPN_NETWORKS")
        self.send = deliver
        self.reported = {}
        self.error = ""


def configure(ws, config):
    ws.fleet = Settings(config)


def default():
    return json.loads(json.dumps(DEFAULT))


def load_policy(db):
    row = db.execute("SELECT value FROM fleet_state WHERE name='policy'").fetchone()
    policy = default()
    if row:
        policy.update(json.loads(row[0]))
    return policy


def names(values, field, limit, size):
    require(isinstance(values, list) and len(values) <= limit, f"Invalid {field}.", 400)
    found, seen = [], set()
    for value in values:
        require(isinstance(value, str) and 0 < len(value.strip()) <= size and value.isprintable(), f"Invalid {field}.", 400)
        if value.strip().casefold() not in seen:
            seen.add(value.strip().casefold())
            found.append(value.strip())
    return found


def check_policy(value):
    require(isinstance(value, dict) and set(value) <= set(DEFAULT), "Use only supported fleet policy fields.", 400)
    policy = default()
    versions = value.get("minimumVersions", {})
    require(isinstance(versions, dict) and len(versions) <= 32, "Invalid minimum versions.", 400)
    for platform, version in versions.items():
        require(0 < len(platform.strip()) <= 32 and platform.isprintable() and isinstance(version, str)
                and DOTTED.fullmatch(version), "Use platform names and dotted version numbers.", 400)
        policy["minimumVersions"][platform.strip()] = version
    for _, rule, _ in POSTURE:
        if rule in value:
            require(type(value[rule]) is bool, f"Invalid {rule}.", 400)
            policy[rule] = value[rule]
    for field, low, high in (("maxUpdateAgeDays", 0, 3650), ("maxPending", -1, 100000), ("staleMinutes", 1, 10080)):
        if field in value:
            policy[field] = integer(value[field], low, high)
    for field in ("blockedSoftware", "requiredSoftware"):
        policy[field] = names(value.get(field, []), field, 100, 128)
    vpn = value.get("vpnNetworks", [])
    require(isinstance(vpn, list) and len(vpn) <= 32 and all(isinstance(n, str) for n in vpn), "Invalid VPN networks.", 400)
    policy["vpnNetworks"] = [str(n) for n in networks(vpn, "vpnNetworks")]
    return policy


def line(value, size, field):
    require(isinstance(value, str) and len(value) <= size and value.isprintable(), f"Invalid {field}.", 400)
    return value.strip()


def flag(value, field):
    require(value is None or type(value) is bool, f"Invalid {field}.", 400)
    return value


def shape(value, allowed, field):
    require(isinstance(value, dict) and set(value) <= allowed, f"Invalid {field}.", 400)
    return value


def entries(value, limit, field):
    require(isinstance(value, list) and len(value) <= limit, f"Invalid {field}.", 400)
    return value


def hardware(value):
    shape(value, {"cpu", "cores", "memoryMiB", "gpus", "disks", "displays"}, "hardware")
    result = {}
    if "cpu" in value:
        result["cpu"] = line(value["cpu"], 100, "processor")
    if "cores" in value:
        result["cores"] = integer(value["cores"], 0, 4096)
    if "memoryMiB" in value:
        result["memoryMiB"] = integer(value["memoryMiB"], 0, LARGE)
    if "gpus" in value:
        result["gpus"] = [line(gpu, 100, "graphics adapter") for gpu in entries(value["gpus"], 8, "graphics adapters")]
    if "disks" in value:
        result["disks"] = []
        for disk in entries(value["disks"], 16, "disks"):
            require(isinstance(disk, dict) and set(disk) == {"name", "totalMiB", "freeMiB"}, "Invalid disk.", 400)
            total = integer(disk["totalMiB"], 0, LARGE)
            result["disks"].append(dict(name=line(disk["name"], 64, "disk"), totalMiB=total,
                                        freeMiB=integer(disk["freeMiB"], 0, total)))
    if "displays" in value:
        result["displays"] = []
        for display in entries(value["displays"], 31, "displays"):
            require(isinstance(display, str) and DISPLAY.fullmatch(display), "Use WxH@Hz for displays.", 400)
            result["displays"].append(display)
    return result


def software(value):
    rows = []
    for item in entries(value, 3000, "software"):
        shape(item, {"name", "version", "publisher"}, "software")
        name = line(item.get("name"), 128, "software name")
        require(name, "Invalid software name.", 400)
        rows.append((name, line(item.get("version", ""), 64, "version"), line(item.get("publisher", ""), 128, "publisher")))
    return rows


def updates(value):
    shape(value, {"os", "version", "build", "lastInstalled", "pending", "automatic"}, "update status")
    pending = value.get("pending")
    return dict(os=line(value.get("os", ""), 64, "OS"), version=line(value.get("version", ""), 32, "OS version"),
                build=line(value.get("build", ""), 64, "OS build"),
                lastInstalled=integer(value.get("lastInstalled", 0), 0, LARGE),
                pending=None if pending is None else integer(pending, 0, 100000),
                automatic=flag(value.get("automatic"), "automatic updates"))


def posture(value):
    shape(value, {"firewall", "diskEncryption", "screenLock", "antivirus", "antivirusName", "vpn"}, "security status")
    result = {field: flag(value.get(field), field) for field in ("firewall", "diskEncryption", "screenLock", "antivirus", "vpn")}
    result["antivirusName"] = line(value.get("antivirusName", ""), 64, "antivirus name")
    return result


def enrolled(ctx):
    """The caller's own enrolled device named by body["installation"]."""
    installation = ctx.body.get("installation")
    require(isinstance(installation, str) and INSTALLATION.fullmatch(installation), "Invalid installation.", 400)
    row = ctx.db.execute("SELECT * FROM devices WHERE owner=? AND installation=?", (ctx.uid, installation)).fetchone()
    require(row, "Enrollment ended.", 410)
    return row


def family(platform):
    """The library platform name for a self-reported OS description."""
    lower = (platform or "").casefold()
    if "windows" in lower:
        return "windows"
    return "macos" if any(word in lower for word in ("macos", "mac os", "os x")) else "linux"


def policy_hash(policy):
    lists = json.dumps([policy["blockedSoftware"], policy["requiredSoftware"]], separators=(",", ":"))
    return hashlib.sha256(lists.encode()).hexdigest()[:16]


def match_software(db, device, policy):
    # Policy names never contain a newline, so a match cannot span two entries.
    listed = "\n".join(n for n, in db.execute("SELECT name FROM fleet_software WHERE device=?", (device,))).casefold()
    return dict(policy=policy_hash(policy), blocked=[p for p in policy["blockedSoftware"] if p.casefold() in listed],
                present=[r for r in policy["requiredSoftware"] if r.casefold() in listed])


def as_report(db, row, policy, fresh=False):
    report = dict(stamps={}, hardware=None, updates=None, posture=None, software=None, matches=None, at=None)
    if not row:
        return report
    report["at"] = row["at"]
    for name in SECTIONS:
        if row[name] is not None:
            report[name] = json.loads(row[name])
            report["stamps"][name] = row[name + "_at"]
    if row["software_at"]:
        report["software"] = row["software_count"]
        report["stamps"]["software"] = row["software_at"]
        if fresh:
            report["matches"] = match_software(db, row["device"], policy)
        elif row["matches"]:
            report["matches"] = json.loads(row["matches"])
    return report


def load(db, device, policy, fresh=False):
    return as_report(db, db.execute("SELECT * FROM fleet_reports WHERE device=?", (device,)).fetchone(), policy, fresh)


def numbers(value):
    found = DOTTED.match(value or "")
    return tuple(map(int, found[0].split("."))) if found else None


def older(current, needed):
    size = max(len(current), len(needed))
    return current + (0,) * (size - len(current)) < needed + (0,) * (size - len(needed))


def minimum(policy, device, report):
    described = [device["platform"] or ""] + ([report["updates"]["os"]] if report.get("updates") else [])
    match = None
    for platform, version in policy["minimumVersions"].items():
        if any(d.casefold().startswith(platform.casefold()) for d in described):
            if not match or len(platform) > len(match[0]):
                match = (platform, version)
    return match


def findings(ws, device, report, policy, now):
    """Compliance problems as (kind, key, message), and whether software checks are pending."""
    found = []
    if device["seen"] <= now - policy["staleMinutes"] * 60:
        found.append(("stale", "", f"No check-in for {(now - device['seen']) // 60} minutes"))

    def section(name, label):
        if report.get(name) is not None and report["stamps"].get(name, 0) > now - REPORT_DAYS * 86400:
            return report[name]
        if ("missing-report", name) not in {(k, key) for k, key, _ in found}:
            found.append(("missing-report", name, f"{label} not reported in {REPORT_DAYS} days"))
        return None

    if any(policy[rule] for _, rule, _ in POSTURE):
        status = section("posture", "Security status")
        for field, rule, label in POSTURE:
            if status and policy[rule] and status.get(field) is not True:
                found.append(("posture", field, f"{label} is off" if status.get(field) is False else f"{label} status unknown"))
    if (policy["vpnNetworks"] or ws.fleet.vpn) and report.get("posture") and report["posture"].get("vpn") is False:
        found.append(("vpn", "", "VPN is not connected"))
    needed = minimum(policy, device, report)
    if needed or policy["maxUpdateAgeDays"] or policy["maxPending"] >= 0:
        status = section("updates", "Update status")
        if status and needed:
            current = numbers(status["version"])
            if current is None:
                found.append(("version", "", "Operating system version unknown"))
            elif older(current, numbers(needed[1])):
                found.append(("version", "", f"{needed[0]} {status['version']} is older than {needed[1]}"))
        if status and policy["maxUpdateAgeDays"]:
            if not status["lastInstalled"]:
                found.append(("update-age", "", "Last update time unknown"))
            elif status["lastInstalled"] < now - policy["maxUpdateAgeDays"] * 86400:
                found.append(("update-age", "", f"No updates installed for {(now - status['lastInstalled']) // 86400} days"))
        if status and policy["maxPending"] >= 0:
            if status["pending"] is None:
                found.append(("pending-updates", "", "Pending updates unknown"))
            elif status["pending"] > policy["maxPending"]:
                found.append(("pending-updates", "", f"{status['pending']} updates pending"))
    pending = False
    if policy["blockedSoftware"] or policy["requiredSoftware"]:
        if section("software", "Software inventory") is not None:
            matches = report.get("matches")
            if not matches or matches["policy"] != policy_hash(policy):
                pending = True
            else:
                found += [("blocked-software", p, f"Blocked software installed: {p}") for p in matches["blocked"]]
                found += [("required-software", r, f"Required software missing: {r}")
                          for r in policy["requiredSoftware"] if r not in matches["present"]]
    return found, pending


def compliance(ws, device_row, report, policy, now):
    found, pending = findings(ws, device_row, report, policy, now)
    result = {"ok": not found, "issues": [message for _, _, message in found]}
    if pending:
        result["pending"] = True
    return result


def admit(ws, uid, remote, installation, now):
    """Admission when claiming a share. Returns (ok, reason). Call with ws.lock held."""
    settings = ws.fleet
    allowed, policy = settings.vpn, None
    if settings.require_compliant:
        policy = load_policy(ws.db)
        allowed = allowed or networks(policy["vpnNetworks"], "vpnNetworks")
    if allowed:
        try:
            address = ipaddress.ip_address(remote or "")
        except ValueError:
            return False, "Connect through the organization's network to join."
        if address.version == 6 and address.ipv4_mapped:
            address = address.ipv4_mapped
        if not any(address in net for net in allowed):
            return False, "Connect through the organization's VPN to join."
    if settings.require_compliant:
        device = None
        if isinstance(installation, str) and INSTALLATION.fullmatch(installation):
            device = ws.db.execute("SELECT * FROM devices WHERE owner=? AND installation=?", (uid, installation)).fetchone()
        if not device:
            return False, "Enroll this device and send its status before joining."
        report = load(ws.db, device["id"], policy, fresh=True)
        if report["at"] is None:
            return False, "Send this device's status before joining."
        result = compliance(ws, device, report, policy, now)
        if not result["ok"]:
            return False, "This device does not meet workspace requirements: " + "; ".join(result["issues"][:3]) + "."
    return True, ""


def report_action(ctx):
    body, db, now = ctx.body, ctx.db, ctx.now
    require(set(body) <= {"installation", *SECTIONS, "software"}, "Invalid report fields.", 400)
    device = enrolled(ctx)
    require(ctx.ws.fleet.reported.get(device["id"], 0) <= now - 10, "Wait a few seconds before reporting again.", 429)
    values = {name: check(body[name]) for name, check in (("hardware", hardware), ("updates", updates),
                                                          ("posture", posture)) if name in body}
    rows = software(body["software"]) if "software" in body else None
    db.execute("""INSERT INTO fleet_reports(device,at) VALUES (?,?)
                  ON CONFLICT(device) DO UPDATE SET at=excluded.at""", (device["id"], now))
    for name, value in values.items():
        db.execute(f"UPDATE fleet_reports SET {name}=?,{name}_at=? WHERE device=?", (json.dumps(value), now, device["id"]))
    policy = load_policy(db)
    if rows is not None:
        db.execute("DELETE FROM fleet_software WHERE device=?", (device["id"],))
        db.executemany("INSERT INTO fleet_software VALUES (?,?,?,?)", [(device["id"], *r) for r in rows])
        matches = match_software(db, device["id"], policy)
        db.execute("UPDATE fleet_reports SET software_at=?,software_count=?,matches=?,matches_policy=? WHERE device=?",
                   (now, len(rows), json.dumps(matches), matches["policy"], device["id"]))
    db.execute("UPDATE devices SET seen=? WHERE id=?", (now, device["id"]))
    ctx.ws.fleet.reported[device["id"]] = now
    current = dict(device, seen=now)
    return {"compliance": compliance(ctx.ws, current, load(db, device["id"], policy), policy, now)}


def policy_action(ctx):
    ctx.require_admin()
    if ctx.body:
        require(set(ctx.body) == {"policy"}, "Send the complete fleet policy.", 400)
        ctx.require_admin(workspace=True)
        policy = check_policy(ctx.body["policy"])
        ctx.db.execute("INSERT OR REPLACE INTO fleet_state VALUES ('policy',?)", (json.dumps(policy),))
        summary = {k: v for k, v in policy.items() if k not in ("blockedSoftware", "requiredSoftware")}
        ctx.log("fleet policy", json.dumps(summary, sort_keys=True) +
                f" · {len(policy['blockedSoftware'])} blocked · {len(policy['requiredSoftware'])} required")
    return {"policy": load_policy(ctx.db), "requireCompliant": ctx.ws.fleet.require_compliant,
            "vpnNetworks": [str(n) for n in ctx.ws.fleet.vpn]}


def visible_device(ctx, device):
    row = ctx.db.execute("SELECT * FROM devices WHERE id=?", (device,)).fetchone()
    require(row and ctx.oversees(row["owner"]), "Device not found.", 404)
    return row


def devices_action(ctx):
    db, now = ctx.db, ctx.now
    policy = load_policy(db)
    reports = {r["device"]: r for r in db.execute("SELECT * FROM fleet_reports")}
    alerts = dict(db.execute("SELECT device,COUNT(*) FROM fleet_alerts WHERE resolved=0 GROUP BY device").fetchall())
    rows = []
    for device in db.execute("SELECT * FROM devices ORDER BY seen DESC").fetchall():
        if not ctx.oversees(device["owner"]):
            continue
        report = as_report(db, reports.get(device["id"]), policy)
        rows.append(dict(id=device["id"], owner=device["owner"], name=device["name"], platform=device["platform"],
                         arch=device["arch"], version=device["version"], seen=device["seen"],
                         recent=device["seen"] > now - policy["staleMinutes"] * 60, reported=report["at"] or 0,
                         compliance=compliance(ctx.ws, device, report, policy, now), alerts=alerts.get(device["id"], 0)))
    return {"devices": rows, "requireCompliant": ctx.ws.fleet.require_compliant}


def device_action(ctx):
    device = visible_device(ctx, integer(ctx.body.get("id")))
    policy = load_policy(ctx.db)
    report = load(ctx.db, device["id"], policy, fresh=True)
    items = [dict(r) for r in ctx.db.execute("""SELECT name,version,publisher FROM fleet_software WHERE device=?
                                                 ORDER BY name COLLATE NOCASE""", (device["id"],))]
    alerts = [dict(r) for r in ctx.db.execute("""SELECT id,kind,key,detail,opened,resolved,note FROM fleet_alerts
                                                  WHERE device=? ORDER BY id DESC LIMIT 100""", (device["id"],))]
    return dict(device=dict(id=device["id"], owner=device["owner"], name=device["name"], platform=device["platform"],
                            arch=device["arch"], version=device["version"], seen=device["seen"]),
                hardware=report["hardware"], updates=report["updates"], posture=report["posture"],
                software=items if report["software"] is not None else None, stamps=report["stamps"],
                compliance=compliance(ctx.ws, device, report, policy, ctx.now), alerts=alerts)


def like(value):
    return "%" + value.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_") + "%"


def software_action(ctx):
    ctx.require_admin()
    query = text(ctx.body.get("query"), 64)
    rows = []
    for row in ctx.db.execute("""SELECT s.device,d.name AS deviceName,d.owner,s.name,s.version,s.publisher
            FROM fleet_software s JOIN devices d ON d.id=s.device WHERE s.name LIKE ? ESCAPE '\\'
            ORDER BY s.name COLLATE NOCASE,d.name""", (like(query),)):
        if ctx.oversees(row["owner"]):
            rows.append(dict(row))
            if len(rows) == 500:
                break
    return {"software": rows, "truncated": len(rows) == 500}


def record(ws, alert, state, now):
    ws.db.execute("INSERT INTO fleet_alert_events(alert,state,at) VALUES (?,?,?)", (alert, state, now))


def describe(alert):
    return f"{alert['device']} · {alert['kind']}" + (f" {alert['key']}" if alert["key"] else "")


def alerts_action(ctx):
    ctx.require_admin()
    current = ctx.body.get("open", True)
    require(set(ctx.body) <= {"open"} and type(current) is bool, "Invalid alert filter.", 400)
    rows = []
    for row in ctx.db.execute("""SELECT a.*,d.name AS deviceName,d.owner FROM fleet_alerts a JOIN devices d
            ON d.id=a.device WHERE a.resolved=0 OR ? ORDER BY a.id DESC""", (not current,)):
        if ctx.oversees(row["owner"]):
            rows.append(dict(row))
            if len(rows) == 500:
                break
    return {"alerts": rows}


def resolve_action(ctx):
    ctx.require_admin()
    alert = integer(ctx.body.get("id"))
    note = text(ctx.body.get("note"), 200)
    row = ctx.db.execute("SELECT a.*,d.owner FROM fleet_alerts a JOIN devices d ON d.id=a.device WHERE a.id=?",
                         (alert,)).fetchone()
    require(row and ctx.oversees(row["owner"]), "Alert not found.", 404)
    require(not row["resolved"], "Alert already resolved.", 409)
    ctx.db.execute("UPDATE fleet_alerts SET resolved=?,note=? WHERE id=?", (ctx.now, note, alert))
    record(ctx.ws, alert, "resolved", ctx.now)
    ctx.log("alert resolved", f"{alert} · {describe(row)}")
    return {}


def alerts_since(ws, after, limit=100):
    """Alert openings and resolutions after an event ID, oldest first. Call with ws.lock held."""
    return [dict(r) for r in ws.db.execute("""SELECT e.id AS event,e.state,e.at,a.id AS alert,a.device,a.kind,a.key,
            a.detail,d.owner,d.name AS deviceName FROM fleet_alert_events e JOIN fleet_alerts a ON a.id=e.alert
            LEFT JOIN devices d ON d.id=a.device WHERE e.id>? ORDER BY e.id LIMIT ?""", (after, limit))]


def reconcile(ws, device, conditions, latest, now, unknown=()):
    """Open one alert per condition and resolve alerts whose condition cleared.
    An alert an administrator resolved stays quiet until its condition clears."""
    db = ws.db
    for (kind, key), message in conditions.items():
        last = latest.get((kind, key))
        if last and not last["resolved"]:
            if last["detail"] != message:
                db.execute("UPDATE fleet_alerts SET detail=? WHERE id=?", (message, last["id"]))
            continue
        if last and last["note"] is not None and not last["cleared"]:
            continue
        alert = db.execute("INSERT INTO fleet_alerts(device,kind,key,detail,opened) VALUES (?,?,?,?,?)",
                           (device["id"], kind, key, message, now)).lastrowid
        record(ws, alert, "opened", now)
        ws.log(device["owner"], "alert opened", describe(dict(device=device["id"], kind=kind, key=key)))
    for (kind, key), last in latest.items():
        if (kind, key) in conditions or kind in unknown:
            continue
        if not last["resolved"]:
            db.execute("UPDATE fleet_alerts SET resolved=?,cleared=? WHERE id=?", (now, now, last["id"]))
            record(ws, last["id"], "resolved", now)
            ws.log(device["owner"], "alert resolved", describe(last))
        elif not last["cleared"]:
            db.execute("UPDATE fleet_alerts SET cleared=? WHERE id=?", (now, last["id"]))


def forget_orphans(db):
    gone = "device NOT IN (SELECT id FROM devices)"
    db.execute(f"DELETE FROM fleet_alert_events WHERE alert IN (SELECT id FROM fleet_alerts WHERE {gone})")
    for table in ("fleet_alerts", "fleet_software", "fleet_reports"):
        db.execute(f"DELETE FROM {table} WHERE {gone}")


def evaluate(ws, now):
    db = ws.db
    policy = load_policy(db)
    current = policy_hash(policy)
    # Recheck software against a changed policy in bounded batches.
    budget = 0
    for row in db.execute("""SELECT device,software_count FROM fleet_reports
                             WHERE software_at>0 AND matches_policy IS NOT ?""", (current,)).fetchall():
        if budget > 300000:
            break
        budget += row["software_count"]
        db.execute("UPDATE fleet_reports SET matches=?,matches_policy=? WHERE device=?",
                   (json.dumps(match_software(db, row["device"], policy)), current, row["device"]))
    reports = {r["device"]: r for r in db.execute("SELECT * FROM fleet_reports")}
    latest = {}
    for row in db.execute(f"""SELECT * FROM fleet_alerts WHERE id IN
                              (SELECT MAX(id) FROM fleet_alerts WHERE kind NOT IN {EXTERNAL} GROUP BY device,kind,key)"""):
        latest.setdefault(row["device"], {})[(row["kind"], row["key"])] = row
    for device in db.execute("""SELECT d.* FROM devices d JOIN members m ON m.id=d.owner AND m.hash IS NOT NULL
                                AND (m.expires=0 OR m.expires>?)""", (now,)).fetchall():
        conditions, unknown = {}, ()
        if device["id"] in reports:
            found, pending = findings(ws, device, as_report(db, reports[device["id"]], policy), policy, now)
            conditions = {(kind, key): message for kind, key, message in found}
            unknown = SOFTWARE_KINDS if pending else ()
        health = json.loads(device["health"]) if device["health"] else {}
        if health.get("lowSpace"):
            conditions[("low-disk", "")] = "Low disk space"
        if conditions or device["id"] in latest:
            reconcile(ws, device, conditions, latest.get(device["id"], {}), now, unknown)


def outbox(ws):
    name = "cursor-" + hashlib.sha256(ws.fleet.webhook.encode()).hexdigest()[:16]
    row = ws.db.execute("SELECT value FROM fleet_state WHERE name=?", (name,)).fetchone()
    last = int(row[0]) if row else 0
    return name, last, alerts_since(ws, last)


def tick(ws):
    settings = ws.fleet
    with ws.lock, ws.db:
        now = int(ws.clock())
        forget_orphans(ws.db)
        if settings.alerts:
            evaluate(ws, now)
        settings.reported = {k: v for k, v in settings.reported.items() if v > now - 10}
    for _ in range(10):
        if not settings.webhook:
            return
        with ws.lock, ws.db:
            name, last, batch = outbox(ws)
        if not batch:
            return
        payload = json.dumps({"alerts": batch}, separators=(",", ":")).encode()
        signature = hmac.new(settings.secret.encode(), str(now).encode() + b"." + payload, "sha256").hexdigest()
        request = Request(settings.webhook, payload, {"Content-Type": "application/json", "X-Flux-Time": str(now),
                                                      "X-Flux-Signature": "sha256=" + signature})
        try:
            settings.send(request)
        except (OSError, ValueError) as exc:
            # Retry from the last acknowledged alert on the next tick.
            settings.error = f"Alert delivery failed: {exc.__class__.__name__}"
            return
        settings.error = ""
        with ws.lock, ws.db:
            row = ws.db.execute("SELECT value FROM fleet_state WHERE name=?", (name,)).fetchone()
            if (int(row[0]) if row else 0) == last:
                ws.db.execute("INSERT OR REPLACE INTO fleet_state VALUES (?,?)", (name, str(batch[-1]["event"])))


def event(ws, kind, data):
    if (kind == "device" and data["action"] == "forget") or (kind == "member" and data["action"] == "revoke"):
        forget_orphans(ws.db)


def directory(ctx):
    info = {"reports": True, "requireCompliant": ctx.ws.fleet.require_compliant, "vpn": bool(ctx.ws.fleet.vpn)}
    if ctx.admin:
        owners = ctx.db.execute("""SELECT d.owner FROM fleet_alerts a JOIN devices d ON d.id=a.device
                                   WHERE a.resolved=0""").fetchall()
        info["openAlerts"] = sum(1 for (owner,) in owners if ctx.oversees(owner))
        info["deliveryError"] = ctx.ws.fleet.error if ctx.workspace_admin else ""
    return info


ACTIONS = {"fleet-report": report_action, "fleet-policy": policy_action, "fleet-devices": devices_action,
           "fleet-device": device_action, "fleet-software": software_action, "fleet-alerts": alerts_action,
           "fleet-resolve": resolve_action}
LIMITS = {"fleet-report": 2 * 1024 * 1024, "fleet-policy": 65536}
