"""Managed desktop settings profiles assigned to groups and enrolled devices.

The desktop enforces exactly the keys below and reports what it applied. A
device assignment wins over the nearest group of its owner, then a profile
named Default. A modified client can ignore a profile, so treat this as
configuration management rather than a security boundary.
"""
import hashlib
import json
import re

if __package__:
    from .identity import https, require
    from .operations import integer
    from .fleet import enrolled
else:
    from identity import https, require
    from operations import integer
    from fleet import enrolled

LABEL = re.compile(r"[\w .@()+-]{1,48}")
VERSION = re.compile(r"[0-9a-f]{64}")
SWITCHES = ("allowInternet", "savedAccess", "fileSharing", "clipboardSync", "history", "recordingIndex",
            "archiveRecordings", "recordSessions", "personal", "fleetReports")
JOBS = ("off", "diagnostics", "maintenance")
KEYS = {*SWITCHES, "relays", "invitationMinutes", "watermark", "jobs", "locked"}


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS rollout_profiles(name TEXT PRIMARY KEY COLLATE NOCASE, settings TEXT, updated INTEGER);
        CREATE TABLE IF NOT EXISTS rollout_groups(team TEXT PRIMARY KEY, profile TEXT);
        CREATE TABLE IF NOT EXISTS rollout_devices(device INTEGER PRIMARY KEY, profile TEXT);
        CREATE TABLE IF NOT EXISTS rollout_applied(device INTEGER PRIMARY KEY, version TEXT, ok INTEGER,
            errors TEXT, at INTEGER);
    """)


def label(value, field="name"):
    require(isinstance(value, str) and LABEL.fullmatch(value.strip()), f"Invalid {field}.", 400)
    return value.strip()


def origin(value):
    require(isinstance(value, str), "Use HTTPS relay origins without a path.", 400)
    value = value[:-1] if value.endswith("/") else value
    require(len(value) <= 300 and https(value, True), "Use HTTPS relay origins without a path.", 400)
    return value


def check(settings):
    """A validated copy of one profile. Unknown keys are refused."""
    require(isinstance(settings, dict) and set(settings) <= KEYS, "Use only supported settings.", 400)
    result = {}
    for key, value in settings.items():
        if key in SWITCHES:
            require(type(value) is bool, f"Invalid {key}.", 400)
        elif key == "relays":
            require(isinstance(value, list) and len(value) <= 8, "Use up to eight relay origins.", 400)
            value = [origin(v) for v in value]
            require(len(set(value)) == len(value), "Remove the duplicate relay origin.", 400)
        elif key == "invitationMinutes":
            value = integer(value, 1, 10)
        elif key == "watermark":
            require(isinstance(value, str) and len(value) <= 48 and value.isprintable(), "Invalid watermark.", 400)
            value = value.strip()
        elif key == "jobs":
            require(isinstance(value, str) and value in JOBS, "Invalid jobs level.", 400)
        else:
            continue
        result[key] = value
    if "locked" in settings:
        locked = settings["locked"]
        require(isinstance(locked, list) and len(set(map(str, locked))) == len(locked)
                and all(isinstance(k, str) and k in result for k in locked),
                "Lock only settings that this profile sets.", 400)
        result["locked"] = sorted(locked)
    return result


def version(settings):
    canonical = json.dumps(settings, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    return hashlib.sha256(canonical.encode()).hexdigest()


class Assignments:
    """Profiles and their assignments, read once per request."""

    def __init__(self, ws):
        self.ws = ws
        rows = ws.db.execute("SELECT name,settings,updated FROM rollout_profiles").fetchall()
        self.profiles = {r["name"]: json.loads(r["settings"]) for r in rows}
        self.updated = {r["name"]: r["updated"] for r in rows}
        self.groups = dict(ws.db.execute("SELECT team,profile FROM rollout_groups").fetchall())
        self.devices = dict(ws.db.execute("SELECT device,profile FROM rollout_devices").fetchall())

    def resolve(self, device, owner):
        name = self.devices.get(device["id"])
        if name is None and owner is not None:
            access = self.ws.access
            # The nearest group has the longest ancestry of the owner's groups.
            for group in sorted(access.groups(owner), key=lambda g: (-len(access.groups({"team": g})), g)):
                if group in self.groups:
                    name = self.groups[group]
                    break
        if name is None:
            name = next((n for n in self.profiles if n.casefold() == "default"), None)
        return (name, self.profiles[name]) if name in self.profiles else (None, {})


def effective(ws, device, owner):
    """(profile name or None, settings) for a device row and its owner's member record."""
    return Assignments(ws).resolve(device, owner)


def profiles_action(ctx):
    ctx.require_admin()
    plan = Assignments(ctx.ws)
    owners = dict(ctx.db.execute("SELECT id,owner FROM devices").fetchall())
    return {"profiles": [dict(name=name, settings=settings, version=version(settings), updated=plan.updated[name],
                              groups=sorted(g for g, p in plan.groups.items() if p == name),
                              devices=sorted(d for d, p in plan.devices.items()
                                             if p == name and d in owners and ctx.oversees(owners[d])))
                         for name, settings in sorted(plan.profiles.items(), key=lambda item: item[0].casefold())]}


def save_action(ctx):
    ctx.require_admin(workspace=True)
    require(set(ctx.body) == {"name", "settings"}, "Send a profile name and settings.", 400)
    name = label(ctx.body["name"])
    settings = check(ctx.body["settings"])
    existing = ctx.db.execute("SELECT name FROM rollout_profiles WHERE name=?", (name,)).fetchone()
    if not existing:
        require(ctx.db.execute("SELECT COUNT(*) FROM rollout_profiles").fetchone()[0] < 200,
                "Remove an unused profile first.", 409)
    name = existing["name"] if existing else name
    ctx.db.execute("INSERT OR REPLACE INTO rollout_profiles VALUES (?,?,?)", (name, json.dumps(settings), ctx.now))
    ctx.log("settings profile saved", f"{name} · {version(settings)[:12]}")
    return {"name": name, "version": version(settings)}


def delete_action(ctx):
    ctx.require_admin(workspace=True)
    require(set(ctx.body) == {"name"}, "Choose a profile.", 400)
    row = ctx.db.execute("SELECT name FROM rollout_profiles WHERE name=?", (label(ctx.body["name"]),)).fetchone()
    require(row, "Profile not found.", 404)
    for table in ("rollout_groups", "rollout_devices"):
        ctx.db.execute(f"DELETE FROM {table} WHERE profile=?", (row["name"],))
    ctx.db.execute("DELETE FROM rollout_profiles WHERE name=?", (row["name"],))
    ctx.log("settings profile deleted", row["name"])
    return {}


def assign_action(ctx):
    ctx.require_admin(workspace=True)
    body, db = ctx.body, ctx.db
    require("profile" in body and set(body) <= {"profile", "groups", "devices"},
            "Choose a profile or null, and groups or devices.", 400)
    name = None
    if body["profile"] is not None:
        row = db.execute("SELECT name FROM rollout_profiles WHERE name=?", (label(body["profile"], "profile"),)).fetchone()
        require(row, "Profile not found.", 404)
        name = row["name"]
    groups, devices = body.get("groups", []), body.get("devices", [])
    require(isinstance(groups, list) and len(groups) <= 100 and isinstance(devices, list) and len(devices) <= 500,
            "Choose up to 100 groups and 500 devices.", 400)
    groups = [label(g, "group") for g in groups]
    devices = [integer(d) for d in devices]
    known = {d for d, in db.execute("SELECT id FROM devices")}
    require(all(d in known for d in devices), "Device not found.", 404)
    for table, column, values in (("rollout_groups", "team", groups), ("rollout_devices", "device", devices)):
        for value in values:
            if name:
                db.execute(f"INSERT OR REPLACE INTO {table} VALUES (?,?)", (value, name))
            else:
                db.execute(f"DELETE FROM {table} WHERE {column}=?", (value,))
    ctx.log("settings profile assigned", f"{name or 'none'} · {len(groups)} groups · {len(devices)} devices")
    plan = Assignments(ctx.ws)
    return {"profile": name, "groups": sorted(g for g, p in plan.groups.items() if name and p == name),
            "devices": sorted(d for d, p in plan.devices.items() if name and p == name)}


def settings_action(ctx):
    require(set(ctx.body) == {"installation"}, "Send the installation identifier.", 400)
    name, settings = effective(ctx.ws, enrolled(ctx), ctx.me)
    return {"profile": name, "version": version(settings), "settings": settings}


def applied_action(ctx):
    body = ctx.body
    require({"installation", "version", "ok"} <= set(body) <= {"installation", "version", "ok", "errors"},
            "Send the installation, version and result.", 400)
    device = enrolled(ctx)
    require(isinstance(body["version"], str) and VERSION.fullmatch(body["version"]), "Invalid version.", 400)
    require(type(body["ok"]) is bool, "Invalid result.", 400)
    errors = body.get("errors", [])
    require(isinstance(errors, list) and len(errors) <= 20 and all(isinstance(e, str) and len(e) <= 200
                                                                   and e.isprintable() for e in errors),
            "Send up to 20 short error messages.", 400)
    ctx.db.execute("INSERT OR REPLACE INTO rollout_applied VALUES (?,?,?,?,?)",
                   (device["id"], body["version"], int(body["ok"]), json.dumps(errors), ctx.now))
    return {}


def status_action(ctx):
    ctx.require_admin()
    plan = Assignments(ctx.ws)
    applied = {r["device"]: r for r in ctx.db.execute("SELECT * FROM rollout_applied")}
    rows = []
    for device in ctx.db.execute("SELECT * FROM devices ORDER BY name COLLATE NOCASE").fetchall():
        if device["owner"] not in ctx.members or not ctx.oversees(device["owner"]):
            continue
        name, settings = plan.resolve(device, ctx.members[device["owner"]])
        expected, report = version(settings), applied.get(device["id"])
        rows.append(dict(device=device["id"], name=device["name"], owner=device["owner"], profile=name,
                         expected=expected, applied=report["version"] if report else None,
                         ok=bool(report["ok"]) if report else None, errors=json.loads(report["errors"]) if report else [],
                         at=report["at"] if report else 0, current=bool(report) and report["version"] == expected))
    return {"devices": rows}


def event(ws, kind, data):
    if (kind == "device" and data["action"] == "forget") or (kind == "member" and data["action"] == "revoke"):
        for table in ("rollout_devices", "rollout_applied"):
            ws.db.execute(f"DELETE FROM {table} WHERE device NOT IN (SELECT id FROM devices)")


def directory(ctx):
    return {"active": bool(ctx.db.execute("SELECT 1 FROM rollout_profiles LIMIT 1").fetchone())}


ACTIONS = {"rollout-profiles": profiles_action, "rollout-save": save_action, "rollout-delete": delete_action,
           "rollout-assign": assign_action, "rollout-settings": settings_action, "rollout-applied": applied_action,
           "rollout-status": status_action}
LIMITS = {"rollout-save": 16384, "rollout-assign": 16384}
