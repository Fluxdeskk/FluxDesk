"""Device credentials, approved background diagnostics and signed maintenance jobs.

Off unless FLUX_JOBS=1. The owner of an enrolled device opts it in from that
device and chooses a ceiling: diagnostics or maintenance. A device key then
lets the desktop app or service poll without a workspace sign-in. Built-in
collectors run code that ships with FluxDesk. Maintenance scripts, software
packages and multi-step workflows come from an operator library whose manifest
is signed offline with Ed25519. Devices verify that signature and each payload
digest before running anything; this service only validates requests against
the manifest and never executes jobs itself.
"""
import hashlib
import json
import os
import re
import secrets
import stat
from pathlib import Path
from urllib.parse import parse_qs

if __package__:
    from .identity import Error, require
    from .operations import integer
    from .extensions import read_json, respond
    from .fleet import enrolled, family
    from . import rollout
else:
    from identity import Error, require
    from operations import integer
    from extensions import read_json, respond
    from fleet import enrolled, family
    import rollout

KEY = re.compile(r"[A-Za-z0-9_-]{43}")
BATCH = re.compile(r"[0-9a-f]{12}")
JOB = re.compile(r"[a-z0-9][a-z0-9._-]{0,63}")
FILE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}")
ARGUMENT = re.compile(r"[A-Za-z][A-Za-z0-9_]{0,31}")
LABEL = re.compile(r"[\w .@()+-]{1,48}")
LEVELS = {"off": 0, "diagnostics": 1, "maintenance": 2}
NEEDS = {"diagnostic": 1, "maintenance": 2}
PLATFORMS = ("windows", "macos", "linux")
INTERPRETERS = ("powershell", "sh", "zsh", "bash")
STATES = ("approval", "queued", "sent", "done", "failed", "refused", "cancelled", "expired")
OPEN = ("approval", "queued", "sent")
BUILTINS = {"builtin:system": "System summary", "builtin:disks": "Disks and volumes",
            "builtin:network": "Network adapters", "builtin:software": "Installed software",
            "builtin:processes": "Running processes", "builtin:updates": "Update status"}
# Package managers and the platform each one serves. msi and pkg install a library file.
MANAGERS = {"winget": "windows", "msi": "windows", "pkg": "macos", "brew": "macos",
            "apt": "linux", "dnf": "linux", "flatpak": "linux"}
FILED = ("msi", "pkg")
# Names start with a letter or digit, so a package can never be read as an option.
PACKAGES = {"winget": re.compile(r"[A-Za-z0-9][A-Za-z0-9.+_-]{0,127}"),
            "brew": re.compile(r"(?:[a-z0-9][a-z0-9_-]{0,63}/[a-z0-9][a-z0-9_-]{0,63}/)?[a-z0-9][a-z0-9@._+-]{0,99}"),
            "apt": re.compile(r"[a-z0-9][a-z0-9+.-]{1,99}"),
            "dnf": re.compile(r"[A-Za-z0-9][A-Za-z0-9._+-]{0,99}"),
            "flatpak": re.compile(r"[A-Za-z][A-Za-z0-9_-]{0,63}(?:\.[A-Za-z0-9_-]{1,63}){2,7}")}
REMOTE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}")
STEP_STATES = ("done", "failed", "refused", "skipped")
WEEK = 7 * 86400
MIB = 1024 * 1024


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS job_devices(device INTEGER PRIMARY KEY, key TEXT UNIQUE, consent TEXT,
            owner INTEGER, enrolled INTEGER, seen INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS job_runs(id INTEGER PRIMARY KEY, batch TEXT, device INTEGER, job TEXT, kind TEXT,
            args TEXT, sha256 TEXT, creator INTEGER, approver INTEGER, state TEXT, created INTEGER,
            not_before INTEGER, expires INTEGER, timeout INTEGER DEFAULT 0, delivered INTEGER DEFAULT 0,
            started INTEGER DEFAULT 0, finished INTEGER DEFAULT 0, exit INTEGER, output TEXT, error TEXT);
        CREATE INDEX IF NOT EXISTS job_runs_by_device ON job_runs(device,state,id);
        CREATE INDEX IF NOT EXISTS job_runs_by_batch ON job_runs(batch);
    """)
    # Packages and workflows arrived after the first release of this table.
    columns = {row[1] for row in db.execute("PRAGMA table_info(job_runs)")}
    for column in ("type", "steps"):
        if column not in columns:
            db.execute(f"ALTER TABLE job_runs ADD COLUMN {column} TEXT")


def digest(token):
    return hashlib.sha256(token.encode()).hexdigest()


def fingerprint(definition):
    """A digest of a definition, so a queued run notices when the library changes it."""
    return hashlib.sha256(json.dumps(definition, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def file_digest(path):
    value = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(MIB), b""):
            value.update(chunk)
    return value.hexdigest()


def builtin(job):
    if isinstance(job, str) and job in BUILTINS:
        return dict(id=job, title=BUILTINS[job], type="builtin", kind="diagnostic", platforms=list(PLATFORMS), args={},
                    timeout=120, digest="", approval=False)
    return None


class Library:
    """The operator's manifest, its detached signature and the payloads it lists."""

    def __init__(self, folder):
        self.folder = Path(folder).resolve()
        self.stamp = None
        self.raw, self.signature, self.entries, self.errors = b"", None, {}, []
        # waiting holds the keys of files without a digest yet, pending the IDs of the jobs that use them.
        self.digests, self.waiting, self.pending = {}, set(), set()
        # Nothing waits for the workspace lock during startup, so the first listing is complete.
        self.warm()

    @staticmethod
    def version(path):
        """The key of a payload candidate's digest: a regular file of up to 2 GiB."""
        info = path.lstat()
        if stat.S_ISREG(info.st_mode) and info.st_size <= 2048 * MIB and not path.name.startswith("manifest.json"):
            return path.name, info.st_mtime_ns, info.st_size, info.st_ino
        return None

    def warm(self):
        """Hashes new or changed files from the background worker, outside the workspace lock.
        refresh() runs under the lock and only uses these digests, so requests never wait for a large file."""
        try:
            files = sorted(self.folder.iterdir())[:2000]
        except OSError:
            return
        for path in files:
            try:
                key = self.version(path)
                if key and key not in self.digests:
                    value = file_digest(path)
                    # A file that changed meanwhile, such as an installer still being copied, waits for the next run.
                    if self.version(path) == key:
                        self.digests[key] = value
            except OSError:
                continue

    def payload(self, entry, limit, budget):
        """The size of a listed script or package file after checking its digest."""
        path = self.folder / entry["file"]
        require(path.is_file() and not path.is_symlink(), "Payload file missing")
        info = path.lstat()
        require(info.st_size <= min(limit, budget), "Payload too large")
        key = (path.name, info.st_mtime_ns, info.st_size, info.st_ino)
        if key not in self.digests:
            self.waiting.add(key)
            self.pending.add(entry["id"])
            raise Error("Payload not hashed yet. The background worker reads new and changed files")
        require(self.digests[key] == entry["sha256"], "Payload digest does not match")
        return info.st_size

    def refresh(self):
        try:
            files = sorted(self.folder.iterdir())[:2000]
            stamp = tuple((p.name, s.st_mtime_ns, s.st_size, s.st_ino) for p in files for s in (p.lstat(),))
        except OSError:
            stamp = None
        # Read again when the folder changed or the background worker hashed a file that an entry waits for.
        if stamp is not None and stamp == self.stamp and not any(key in self.digests for key in self.waiting):
            return
        self.stamp, current, self.waiting, self.pending = stamp, set(stamp or ()), set(), set()
        self.digests = {key: value for key, value in list(self.digests.items()) if key in current}
        self.raw, self.signature, self.entries, self.errors = b"", None, {}, []
        manifest, signature = self.folder / "manifest.json", self.folder / "manifest.json.sig"
        try:
            if manifest.is_symlink() or not manifest.is_file() or manifest.stat().st_size > MIB:
                raise ValueError()
            self.raw = manifest.read_bytes()
            data = json.loads(self.raw)
        except (OSError, ValueError):
            self.raw = b""
            self.errors.append("manifest.json is missing, too large or not valid JSON.")
            return
        if signature.is_file() and not signature.is_symlink() and signature.stat().st_size <= 4096:
            self.signature = signature.read_bytes()
        else:
            self.errors.append("manifest.json.sig is missing. Devices refuse an unsigned library.")
        lists = [data.get(name, []) if isinstance(data, dict) else None for name in ("entries", "packages", "workflows")]
        if not all(isinstance(items, list) and len(items) <= 500 for items in lists):
            self.errors.append("The manifest needs entries, packages and workflows lists with up to 500 items each.")
            return
        # Scripts share 256 MiB. Package installers may reach 2 GiB each and 16 GiB together.
        budget = {"script": 256 * MIB, "package": 16384 * MIB}
        # Workflows come last because their steps name scripts and packages.
        for label, items, check in (("Entry", lists[0], self.check), ("Package", lists[1], self.package),
                                    ("Workflow", lists[2], self.workflow)):
            for number, item in enumerate(items, 1):
                try:
                    entry = check(item)
                    require(entry["id"] not in self.entries, "Duplicate job ID")
                    if "file" in entry:
                        entry["size"] = self.payload(entry, 16 * MIB if entry["type"] == "script" else 2048 * MIB,
                                                     budget[entry["type"]])
                        budget[entry["type"]] -= entry["size"]
                    self.entries[entry["id"]] = entry
                except (Error, OSError) as exc:
                    self.errors.append(f"{label} {number}: {exc}")

    @staticmethod
    def identity(item):
        require(isinstance(item["id"], str) and JOB.fullmatch(item["id"]), "Invalid job ID")
        require(isinstance(item["title"], str) and 0 < len(item["title"].strip()) <= 100
                and item["title"].isprintable(), "Invalid title")
        require(type(item.get("approval", False)) is bool, "Invalid approval")

    @classmethod
    def package(cls, item):
        fields = {"id", "title", "manager", "timeout"}
        require(isinstance(item, dict) and fields <= set(item) <= fields | {"package", "file", "sha256", "action", "cask",
                                                                            "source", "remote", "approval"},
                "Invalid package fields")
        cls.identity(item)
        manager, action = item["manager"], item.get("action", "install")
        require(isinstance(manager, str) and manager in MANAGERS, "Invalid package manager")
        require(action in ("install", "upgrade") and (action == "install" or manager not in FILED), "Invalid action")
        require(type(item["timeout"]) is int and 1 <= item["timeout"] <= 7200, "Invalid timeout")
        if manager in FILED:
            require("package" not in item and isinstance(item.get("file"), str) and FILE.fullmatch(item["file"])
                    and item["file"].lower().endswith("." + manager), "Invalid file name")
            require(isinstance(item.get("sha256"), str) and re.fullmatch(r"[0-9a-f]{64}", item["sha256"]), "Invalid digest")
        else:
            require("file" not in item and "sha256" not in item and isinstance(item.get("package"), str)
                    and PACKAGES[manager].fullmatch(item["package"]), "Invalid package name")
        require(item.get("cask", False) is False or (manager == "brew" and item["cask"] is True), "Invalid cask")
        require("source" not in item or (manager == "winget" and item["source"] in ("winget", "msstore")), "Invalid source")
        require("remote" not in item or (manager == "flatpak" and isinstance(item["remote"], str)
                                         and REMOTE.fullmatch(item["remote"])), "Invalid remote")
        require(manager != "flatpak" or action == "upgrade" or "remote" in item, "Name the flatpak remote")
        entry = dict(item, title=item["title"].strip(), type="package", kind="maintenance", action=action,
                     platforms=[MANAGERS[manager]], args={}, approval=item.get("approval", False))
        entry["digest"] = fingerprint({k: v for k, v in entry.items() if k != "title"})
        return entry

    def workflow(self, item):
        fields = {"id", "title", "steps"}
        require(isinstance(item, dict) and fields <= set(item) <= fields | {"onFailure", "approval"},
                "Invalid workflow fields")
        self.identity(item)
        failure = item.get("onFailure", "stop")
        require(failure in ("stop", "continue"), "Invalid onFailure")
        require(isinstance(item["steps"], list) and 1 <= len(item["steps"]) <= 20, "A workflow needs 1 to 20 steps")
        platforms, needs, timeout, steps, parts = set(PLATFORMS), 1, 0, [], []
        for number, step in enumerate(item["steps"], 1):
            require(isinstance(step, dict) and "job" in step and set(step) <= {"job", "args"}, f"Invalid step {number}")
            target = builtin(step["job"]) or (self.entries.get(step["job"]) if isinstance(step["job"], str) else None)
            if not target and isinstance(step["job"], str) and step["job"] in self.pending:
                self.pending.add(item["id"])
                raise Error(f"Step {number} waits for its payload to be hashed")
            require(target and target["type"] != "workflow",
                    f"Step {number} names no script, package or built-in diagnostic")
            try:
                args = arguments(target, step.get("args", {}))
            except Error as exc:
                raise Error(f"Step {number}: {exc}") from exc
            platforms &= set(target["platforms"])
            needs, timeout = max(needs, NEEDS[target["kind"]]), timeout + target["timeout"]
            steps.append(dict(job=target["id"], args=args))
            parts.append(target["digest"])
        require(platforms, "The steps share no platform")
        require(timeout <= 14400, "The steps may run longer than four hours")
        entry = dict(id=item["id"], title=item["title"].strip(), type="workflow", steps=steps, onFailure=failure,
                     kind="maintenance" if needs == 2 else "diagnostic", platforms=[p for p in PLATFORMS if p in platforms],
                     timeout=timeout, args={}, approval=item.get("approval", False))
        # A changed step changes the workflow, so queued runs of the old version are not delivered.
        entry["digest"] = fingerprint([{k: v for k, v in entry.items() if k != "title"}, parts])
        return entry

    @classmethod
    def check(cls, item):
        required = {"id", "title", "kind", "platforms", "file", "sha256", "interpreter", "timeout"}
        require(isinstance(item, dict) and required <= set(item) <= required | {"args", "approval"}, "Invalid entry fields")
        cls.identity(item)
        require(isinstance(item["kind"], str) and item["kind"] in NEEDS, "Invalid kind")
        platforms = item["platforms"]
        require(isinstance(platforms, list) and platforms and len(set(map(str, platforms))) == len(platforms)
                and all(p in PLATFORMS for p in platforms), "Invalid platforms")
        require(isinstance(item["file"], str) and FILE.fullmatch(item["file"])
                and not item["file"].startswith("manifest.json"), "Invalid file name")
        require(isinstance(item["sha256"], str) and re.fullmatch(r"[0-9a-f]{64}", item["sha256"]), "Invalid digest")
        require(item["interpreter"] in INTERPRETERS, "Invalid interpreter")
        require(type(item["timeout"]) is int and 1 <= item["timeout"] <= 3600, "Invalid timeout")
        args = item.get("args", {})
        require(isinstance(args, dict) and len(args) <= 16, "Invalid arguments")
        for name, spec in args.items():
            require(ARGUMENT.fullmatch(name) and isinstance(spec, dict) and set(spec) <= {"type", "max", "choices"}
                    and spec.get("type") in ("string", "integer", "boolean"), f"Invalid argument {name}")
            if "max" in spec:
                limit = 4096 if spec["type"] == "string" else 2**31 - 1
                require(spec["type"] != "boolean" and type(spec["max"]) is int and 1 <= spec["max"] <= limit,
                        f"Invalid maximum for {name}")
            if "choices" in spec:
                choices = spec["choices"]
                require(spec["type"] == "string" and isinstance(choices, list) and 0 < len(choices) <= 32
                        and all(isinstance(c, str) and 0 < len(c) <= 64 and c.isprintable() for c in choices),
                        f"Invalid choices for {name}")
        return dict(item, title=item["title"].strip(), args=args, type="script", digest=item["sha256"],
                    approval=item.get("approval", False))


class Settings:
    def __init__(self, config):
        self.enabled = config.get("FLUX_JOBS", "0") == "1"
        self.approval = config.get("FLUX_JOB_APPROVAL", "0") == "1"
        self.public_key = None
        key = config.get("FLUX_JOB_PUBLIC_KEY", "")
        if key:
            try:
                data = Path(key).read_bytes()
            except OSError as exc:
                raise Error("Cannot read FLUX_JOB_PUBLIC_KEY.", 400) from exc
            require(len(data) <= 8192 and data.isascii() and b"-----BEGIN PUBLIC KEY-----" in data
                    and b"-----END PUBLIC KEY-----" in data, "FLUX_JOB_PUBLIC_KEY must be a PEM public key.", 400)
            self.public_key = data.decode("ascii")
        folder = config.get("FLUX_JOB_LIBRARY", "")
        require(not folder or os.path.isdir(folder), "FLUX_JOB_LIBRARY must be a directory.", 400)
        require(not folder or self.public_key, "Set FLUX_JOB_PUBLIC_KEY so that devices can verify the library.", 400)
        self.library = Library(folder) if folder else None
        if self.library:
            self.library.refresh()
        self.hits, self.failures = {}, {}


def configure(ws, config):
    ws.jobs = Settings(config)


def active(ws):
    require(ws.jobs.enabled, "Background jobs are disabled on this workspace.", 404)
    return ws.jobs


def lookup(settings, job):
    """The built-in or library definition of a job, or None."""
    if not isinstance(job, str):
        return None
    if job in BUILTINS:
        return builtin(job)
    if not settings.library:
        return None
    settings.library.refresh()
    return settings.library.entries.get(job)


def arguments(entry, args):
    specs = entry["args"]
    require(isinstance(args, dict) and set(args) <= set(specs), "Unknown job argument.", 400)
    result = {}
    for name, value in args.items():
        spec = specs[name]
        if spec["type"] == "boolean":
            require(type(value) is bool, f"Invalid {name}.", 400)
        elif spec["type"] == "integer":
            value = integer(value, 0, spec.get("max", 2**31 - 1))
        else:
            require(isinstance(value, str) and len(value) <= spec.get("max", 256) and value.isprintable(),
                    f"Invalid {name}.", 400)
            require("choices" not in spec or value in spec["choices"], f"Choose a listed value for {name}.", 400)
        result[name] = value
    return result


def ceiling(ws, device_id, owner):
    """Consent allowed by the device's managed settings profile, if any."""
    _, settings = rollout.effective(ws, {"id": device_id}, owner)
    return LEVELS[settings.get("jobs", "maintenance")]


def drop(db, device, reason):
    db.execute("DELETE FROM job_devices WHERE device=?", (device,))
    db.execute(f"UPDATE job_runs SET state='cancelled',error=? WHERE device=? AND state IN {OPEN}", (reason, device))


def enroll_action(ctx):
    settings = active(ctx.ws)
    require(set(ctx.body) == {"installation", "consent"}, "Send the installation and consent.", 400)
    consent = ctx.body["consent"]
    require(consent in ("diagnostics", "maintenance"), "Choose diagnostics or maintenance.", 400)
    device = enrolled(ctx)
    key = secrets.token_urlsafe(32)
    ctx.db.execute("INSERT OR REPLACE INTO job_devices VALUES (?,?,?,?,?,0)",
                   (device["id"], digest(key), consent, ctx.uid, ctx.now))
    ctx.log("jobs enrolled", f"{device['id']} · {consent}")
    return {"device": device["id"], "deviceKey": key, "libraryKey": settings.public_key, "consent": consent}


def revoke_action(ctx):
    active(ctx.ws)
    device = integer(ctx.body.get("device"))
    row = ctx.db.execute("SELECT d.owner FROM job_devices j JOIN devices d ON d.id=j.device WHERE j.device=?",
                         (device,)).fetchone()
    require(row and (row["owner"] == ctx.uid or ctx.manages(row["owner"])), "Device not found.", 404)
    drop(ctx.db, device, "Background jobs were turned off for this device.")
    ctx.log("jobs revoked", str(device))
    return {}


def targets(ctx, body):
    """Selected devices with their job consent, each overseen by the caller."""
    rows = "SELECT d.*,j.consent FROM devices d LEFT JOIN job_devices j ON j.device=d.id AND j.owner=d.owner"
    if "devices" in body:
        ids = body["devices"]
        require(isinstance(ids, list) and 0 < len(ids) <= 500 and len(set(map(str, ids))) == len(ids),
                "Choose up to 500 devices.", 400)
        ids = [integer(i) for i in ids]
        found = {r["id"]: r for r in ctx.db.execute(rows + " WHERE d.id IN (SELECT value FROM json_each(?))",
                                                    (json.dumps(ids),))}
        require(all(i in found and ctx.oversees(found[i]["owner"]) for i in ids), "Device not found.", 404)
        return [found[i] for i in ids]
    group = body["group"]
    require(isinstance(group, str) and LABEL.fullmatch(group.strip()), "Invalid group.", 400)
    return [r for r in ctx.db.execute(rows + " WHERE j.device IS NOT NULL ORDER BY d.id")
            if r["owner"] in ctx.members and group.strip() in ctx.ws.access.groups(ctx.members[r["owner"]])
            and ctx.oversees(r["owner"])][:2000]


def queue(ctx, entry, args, devices, start):
    """Queues entry for each eligible device from targets() and returns the batch."""
    settings, db, now = ctx.ws.jobs, ctx.db, ctx.now
    require(db.execute(f"SELECT COUNT(*) FROM job_runs WHERE state IN {OPEN}").fetchone()[0] < 20000,
            "Too many queued jobs. Wait for them to finish.", 409)
    queued = dict(db.execute(f"SELECT device,COUNT(*) FROM job_runs WHERE state IN {OPEN} GROUP BY device").fetchall())
    # A library item can ask for four-eyes approval even when the workspace does not require it.
    state = "approval" if entry["approval"] or (entry["kind"] == "maintenance" and settings.approval) else "queued"
    batch, runs, skipped = secrets.token_hex(6), [], []
    for device in devices:
        owner = ctx.members.get(device["owner"])
        reason = None
        if device["consent"] is None:
            reason = "not enrolled for background jobs"
        elif owner is None:
            reason = "owner inactive"
        elif min(LEVELS[device["consent"]], ceiling(ctx.ws, device["id"], owner)) < NEEDS[entry["kind"]]:
            reason = "device consent"
        elif family(device["platform"]) not in entry["platforms"]:
            reason = "platform"
        elif queued.get(device["id"], 0) >= 50:
            reason = "queue full"
        if reason:
            skipped.append({"device": device["id"], "reason": reason})
            continue
        runs.append(db.execute("""INSERT INTO job_runs(batch,device,job,kind,type,args,sha256,creator,state,created,
                not_before,expires) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)""",
                (batch, device["id"], entry["id"], entry["kind"], entry["type"], json.dumps(args), entry["digest"],
                 ctx.uid, state, now, start, start + WEEK)).lastrowid)
    reasons = sorted({s["reason"] for s in skipped})
    require(runs, "No selected device can run this job" + (": " + ", ".join(reasons) if reasons else "") + ".", 409)
    ctx.log("jobs run", f"{entry['id']} · {len(runs)} devices · batch {batch}"
                        + (" · awaiting approval" if state == "approval" else ""))
    return {"batch": batch, "runs": runs, "skipped": skipped, "state": state}


def run_action(ctx):
    settings = active(ctx.ws)
    ctx.require_admin()
    body, now = ctx.body, ctx.now
    require("job" in body and set(body) <= {"devices", "group", "job", "args", "notBefore"}
            and ("devices" in body) != ("group" in body), "Choose devices or a group and a job.", 400)
    entry = lookup(settings, body["job"])
    require(entry, "Job not found.", 404)
    args = arguments(entry, body.get("args", {}))
    start = max(now, integer(body.get("notBefore", now), 0, now + 30 * 86400))
    return queue(ctx, entry, args, targets(ctx, body), start)


def selected(ctx, states):
    """Runs named by run or batch whose devices the caller oversees as an administrator."""
    body = ctx.body
    require(len(body) == 1 and ("run" in body or "batch" in body), "Choose a run or a batch.", 400)
    if "run" in body:
        where, value = "r.id=?", integer(body["run"])
    else:
        require(isinstance(body["batch"], str) and BATCH.fullmatch(body["batch"]), "Invalid batch.", 400)
        where, value = "r.batch=?", body["batch"]
    return [r for r in ctx.db.execute(f"""SELECT r.*,d.owner FROM job_runs r JOIN devices d ON d.id=r.device
                                          WHERE {where} AND r.state IN ({",".join("?" * len(states))})""",
                                       (value, *states)).fetchall() if ctx.oversees(r["owner"])]


def approve_action(ctx):
    active(ctx.ws)
    ctx.require_admin()
    runs = selected(ctx, ("approval",))
    require(runs, "Nothing awaits your approval.", 404)
    require(all(r["creator"] != ctx.uid for r in runs), "Another administrator must approve this job.", 403)
    ids = [r["id"] for r in runs]
    ctx.db.execute("UPDATE job_runs SET state='queued',approver=? WHERE id IN (SELECT value FROM json_each(?))",
                   (ctx.uid, json.dumps(ids)))
    ctx.log("jobs approved", f"{runs[0]['job']} · {len(ids)} runs · batch {runs[0]['batch']}")
    return {"approved": ids}


def cancel_action(ctx):
    active(ctx.ws)
    ctx.require_admin()
    runs = selected(ctx, ("approval", "queued"))
    require(runs, "No waiting job to cancel.", 404)
    ids = [r["id"] for r in runs]
    ctx.db.execute("""UPDATE job_runs SET state='cancelled',error='Cancelled by an administrator.'
                      WHERE id IN (SELECT value FROM json_each(?))""", (json.dumps(ids),))
    ctx.log("jobs cancelled", f"{runs[0]['job']} · {len(ids)} runs · batch {runs[0]['batch']}")
    return {"cancelled": ids}


def readable(ctx, owner):
    return owner == ctx.uid or (ctx.admin and ctx.oversees(owner))


def runs_action(ctx):
    active(ctx.ws)
    body = ctx.body
    require(set(body) <= {"device", "state", "batch"}, "Invalid filter.", 400)
    where, values = [], []
    if "device" in body:
        where.append("r.device=?")
        values.append(integer(body["device"]))
    if "state" in body:
        require(body["state"] in STATES, "Invalid state.", 400)
        where.append("r.state=?")
        values.append(body["state"])
    if "batch" in body:
        require(isinstance(body["batch"], str) and BATCH.fullmatch(body["batch"]), "Invalid batch.", 400)
        where.append("r.batch=?")
        values.append(body["batch"])
    rows = []
    for row in ctx.db.execute("""SELECT r.id,r.batch,r.device,d.name AS deviceName,d.owner,r.job,r.kind,r.args,
            r.state,r.creator,r.approver,r.created,r.not_before AS notBefore,r.expires,r.delivered,r.started,
            r.finished,r.exit,r.error,r.type,r.steps FROM job_runs r JOIN devices d ON d.id=r.device"""
                              + (" WHERE " + " AND ".join(where) if where else "") + " ORDER BY r.id DESC", values):
        if readable(ctx, row["owner"]):
            # Workflow steps without their output, which jobs-output returns.
            steps = [dict(job=s["job"], status=s["status"]) for s in json.loads(row["steps"])] if row["steps"] else None
            rows.append(dict(row, args=json.loads(row["args"]), type=row["type"] or "script", steps=steps))
            if len(rows) == 500:
                break
    return {"runs": rows}


def output_action(ctx):
    active(ctx.ws)
    row = ctx.db.execute("""SELECT r.output,r.error,r.state,r.exit,r.steps,d.owner FROM job_runs r
                            JOIN devices d ON d.id=r.device WHERE r.id=?""", (integer(ctx.body.get("run")),)).fetchone()
    require(row and readable(ctx, row["owner"]), "Run not found.", 404)
    return {"state": row["state"], "exit": row["exit"], "output": row["output"] or "", "error": row["error"] or "",
            "steps": json.loads(row["steps"]) if row["steps"] else None}


def catalog_action(ctx):
    settings = active(ctx.ws)
    ctx.require_admin()
    jobs = [dict(id=job, title=title, kind="diagnostic", platforms=list(PLATFORMS), args={}, timeout=120, builtin=True,
                 type="builtin", approval=False) for job, title in BUILTINS.items()]
    library = None
    if settings.library:
        settings.library.refresh()
        for e in sorted(settings.library.entries.values(), key=lambda e: e["id"]):
            job = dict(id=e["id"], title=e["title"], kind=e["kind"], platforms=e["platforms"], args=e["args"],
                       timeout=e["timeout"], builtin=False, type=e["type"], approval=e["approval"])
            if e["type"] == "package":
                job.update(manager=e["manager"], action=e["action"], package=e.get("package") or e["file"])
            elif e["type"] == "workflow":
                job.update(steps=[s["job"] for s in e["steps"]], onFailure=e["onFailure"])
            jobs.append(job)
        library = dict(entries=len(settings.library.entries), signed=settings.library.signature is not None,
                       errors=settings.library.errors[:50])
    return {"jobs": jobs, "library": library, "publicKey": settings.public_key is not None,
            "approval": settings.approval}


def devices_action(ctx):
    active(ctx.ws)
    rows = [dict(device=r["device"], name=r["name"], platform=r["platform"], owner=r["owner"], consent=r["consent"],
                 enrolled=r["enrolled"], seen=r["seen"])
            for r in ctx.db.execute("""SELECT j.*,d.name,d.platform FROM job_devices j JOIN devices d
                                       ON d.id=j.device AND d.owner=j.owner ORDER BY d.name COLLATE NOCASE""")
            if readable(ctx, r["owner"])]
    return {"devices": rows}


def authenticate(ws, env, now):
    """The device behind a Device key. Keys stop working once the device, its
    owner's membership or the owner's key goes away."""
    settings = ws.jobs
    remote = env.get("REMOTE_ADDR", "")
    failures = [t for t in settings.failures.get(remote, ()) if t > now - 60]
    require(len(failures) < 30, "Too many failed attempts. Try again in a minute.", 429)
    auth = env.get("HTTP_AUTHORIZATION", "")
    token = auth[7:] if auth.startswith("Device ") else ""
    row = None
    if KEY.fullmatch(token):
        row = ws.db.execute("""SELECT j.device AS id,j.device,j.consent,j.owner,d.platform FROM job_devices j
                JOIN devices d ON d.id=j.device AND d.owner=j.owner
                JOIN members m ON m.id=j.owner AND m.hash IS NOT NULL AND (m.expires=0 OR m.expires>?)
                WHERE j.key=?""", (now, digest(token))).fetchone()
    if not row:
        settings.failures[remote] = failures + [now]
        raise Error("Device key revoked or invalid.", 401)
    if ws.device_certs:
        require(ws.client_fingerprint(env) in ws.device_certs.get(row["owner"], ()),
                "Device not authorized for this member.", 403)
    hits = [t for t in settings.hits.get(row["device"], ()) if t > now - 60]
    require(len(hits) < 60, "Poll less often.", 429)
    settings.hits[row["device"]] = hits + [now]
    return row


def device_route(handler, limit=4096):
    def route(ws, env):
        active(ws)
        # Read the body before taking the lock, like the /v1/ operations.
        body = read_json(env, limit) if env["REQUEST_METHOD"] == "POST" else None
        with ws.lock, ws.db:
            now = int(ws.clock())
            return handler(ws, env, authenticate(ws, env, now), now, body)
    return route


def poll(ws, env, device, now, body):
    require(set(body) <= {"consent"}, "Invalid request.", 400)
    db, consent = ws.db, device["consent"]
    if "consent" in body:
        require(isinstance(body["consent"], str) and body["consent"] in LEVELS, "Invalid consent.", 400)
        if LEVELS[body["consent"]] < LEVELS[consent]:
            consent = body["consent"]
            if consent == "off":
                drop(db, device["device"], "The device left background jobs.")
                ws.log(device["owner"], "jobs revoked", f"{device['device']} · from the device")
                return respond(200, {"runs": [], "consent": "off"})
            db.execute("UPDATE job_devices SET consent=? WHERE device=?", (consent, device["device"]))
            ws.log(device["owner"], "jobs consent lowered", f"{device['device']} · {consent}")
    db.execute("UPDATE job_devices SET seen=? WHERE device=?", (now, device["device"]))
    # A device holds at most 50 open runs. Read them all, so runs that wait cannot hold back the others.
    queued = db.execute("""SELECT * FROM job_runs WHERE device=? AND state='queued' AND not_before<=? AND expires>?
                           ORDER BY id LIMIT 50""", (device["device"], now, now)).fetchall()
    runs = []
    if queued:
        members = ws.members(now)
        owner = members.get(device["owner"])
        limit = min(LEVELS[consent], ceiling(ws, device["device"], owner)) if owner else 0
        for run in queued:
            if len(runs) == 10:
                break
            # Recheck at delivery. Rights, consent or the library may have changed since the job was queued.
            people = [members.get(run["creator"])] + ([members.get(run["approver"])] if run["approver"] else [])
            entry = lookup(ws.jobs, run["job"])
            reason = None
            if not owner or not all(p and p["role"] in ("owner", "admin") and ws.oversees(p, owner) for p in people):
                reason = "The administrators of this job can no longer manage the device."
            elif NEEDS[run["kind"]] > limit:
                reason = "The device does not allow this kind of job."
            elif not entry and ws.jobs.library and run["job"] in ws.jobs.library.pending:
                # A changed file has no digest yet. The run waits in the queue, which still expires.
                continue
            elif not entry or entry["kind"] != run["kind"] or entry["digest"] != run["sha256"]:
                reason = "The job changed or left the library after it was queued."
            if reason:
                db.execute("UPDATE job_runs SET state='cancelled',error=? WHERE id=?", (reason, run["id"]))
                continue
            db.execute("UPDATE job_runs SET state='sent',delivered=?,timeout=? WHERE id=?",
                       (now, entry["timeout"], run["id"]))
            item = dict(id=run["id"], job=run["job"], kind=run["kind"], args=json.loads(run["args"]),
                        timeout=entry["timeout"])
            if entry["type"] == "script":
                item.update(file=entry["file"], sha256=entry["sha256"], interpreter=entry["interpreter"])
            elif entry["type"] != "builtin":
                # Devices take packages and workflow steps from the signed manifest, never from this response.
                # Earlier clients find no file here and refuse the run.
                item["type"] = entry["type"]
            runs.append(item)
    return respond(200, {"runs": runs, "consent": consent})


def times(item, now):
    started, finished = item.get("started", 0), item.get("finished", 0)
    require(type(started) is int and type(finished) is int and 0 <= started <= finished <= now + 300,
            "Invalid run times.", 400)
    return started, finished


def steps(value, now):
    """Per-step results of a workflow run, each with up to 16 KiB of output."""
    require(isinstance(value, list) and 0 < len(value) <= 20, "Send up to 20 workflow steps.", 400)
    result = []
    for step in value:
        require(isinstance(step, dict) and {"job", "status"} <= set(step)
                <= {"job", "status", "exit", "output", "error", "started", "finished"}, "Invalid workflow step.", 400)
        job, code = step["job"], step.get("exit")
        require(isinstance(job, str) and (job in BUILTINS or JOB.fullmatch(job)), "Invalid workflow step.", 400)
        require(step["status"] in STEP_STATES, "Invalid step status.", 400)
        require(code is None or (type(code) is int and -2**31 <= code < 2**32), "Invalid exit code.", 400)
        output, error = step.get("output", ""), step.get("error", "")
        require(isinstance(output, str) and len(output.encode()) <= 16384, "Step output is limited to 16 KiB.", 413)
        require(isinstance(error, str) and len(error.encode()) <= 2048, "Error text is limited to 2 KiB.", 413)
        started, finished = times(step, now)
        result.append(dict(job=job, status=step["status"], exit=code, output=output, error=error, started=started,
                           finished=finished))
    return result


def result(ws, env, device, now, body):
    require({"run", "status"} <= set(body) <= {"run", "status", "exit", "output", "error", "started", "finished", "steps"},
            "Send the run, its status and optional output.", 400)
    run = ws.db.execute("SELECT * FROM job_runs WHERE id=? AND device=?", (integer(body["run"]), device["device"])).fetchone()
    require(run, "Run not found.", 404)
    require(run["state"] == "sent", "This run no longer expects a result.", 409)
    status, code = body["status"], body.get("exit")
    require(status in ("done", "failed", "refused"), "Invalid status.", 400)
    require(code is None or (type(code) is int and -2**31 <= code < 2**32), "Invalid exit code.", 400)
    output, error = body.get("output", ""), body.get("error", "")
    require(isinstance(output, str) and len(output.encode()) <= 65536, "Output is limited to 64 KiB.", 413)
    require(isinstance(error, str) and len(error.encode()) <= 2048, "Error text is limited to 2 KiB.", 413)
    started, finished = times(body, now)
    require("steps" not in body or run["type"] == "workflow", "Only workflows report steps.", 400)
    report = json.dumps(steps(body["steps"], now)) if "steps" in body else None
    ws.db.execute("UPDATE job_runs SET state=?,exit=?,output=?,error=?,started=?,finished=?,steps=? WHERE id=?",
                  (status, code, output, error, started, finished, report, run["id"]))
    ws.log(device["owner"], "job result", f"{run['id']} · {run['job']} · {status}"
                                          + (f" · exit {code}" if code is not None else ""))
    return respond(200, {})


def library(ws):
    settings = ws.jobs
    require(settings.library, "No job library is configured.", 404)
    settings.library.refresh()
    require(settings.library.raw, "The job library is unavailable.", 503)
    return settings.library


def manifest(ws, env, device, now, body):
    return 200, [("Content-Type", "application/json")], library(ws).raw


def signature(ws, env, device, now, body):
    signed = library(ws).signature
    require(signed is not None, "The job library is not signed.", 404)
    return 200, [("Content-Type", "application/octet-stream")], signed


def chunks(handle, size):
    with handle:
        while size > 0:
            data = handle.read(min(65536, size))
            if not data:
                break
            size -= len(data)
            yield data


def payload(ws, env, device, now, body):
    shelf = library(ws)
    names = parse_qs(env.get("QUERY_STRING", ""), max_num_fields=2).get("name", [])
    require(len(names) == 1, "Choose one library file.", 400)
    # Only names listed in the manifest are served, never a path from the request.
    entry = next((e for e in shelf.entries.values() if e.get("file") == names[0]), None)
    require(entry, "File not found.", 404)
    try:
        handle = open(shelf.folder / entry["file"], "rb")
    except OSError as exc:
        raise Error("File not found.", 404) from exc
    size = os.fstat(handle.fileno()).st_size
    return 200, [("Content-Type", "application/octet-stream"),
                 ("Content-Disposition", f'attachment; filename="{entry["file"]}"')], (chunks(handle, size), size)


def event(ws, kind, data):
    if kind == "device" and data["action"] == "forget":
        drop(ws.db, data["id"], "The device was removed from the workspace.")
    elif kind == "member" and data["action"] in ("revoke", "rotate"):
        for device, in ws.db.execute("SELECT device FROM job_devices WHERE owner=?", (data["id"],)).fetchall():
            drop(ws.db, device, "The owner's workspace key changed.")


def tick(ws):
    settings = ws.jobs
    if settings.library:
        settings.library.warm()
    with ws.lock, ws.db:
        now = int(ws.clock())
        db = ws.db
        db.execute("""UPDATE job_runs SET state='expired',error='Not delivered within seven days.'
                      WHERE state IN ('approval','queued') AND expires<=?""", (now,))
        # Give a delivered job its time limit and ten minutes before it counts as failed.
        db.execute("""UPDATE job_runs SET state='failed',error='No result from the device.'
                      WHERE state='sent' AND delivered+timeout+600<=?""", (now,))
        for device, in db.execute("""SELECT j.device FROM job_devices j
                LEFT JOIN devices d ON d.id=j.device AND d.owner=j.owner
                LEFT JOIN members m ON m.id=j.owner AND m.hash IS NOT NULL AND (m.expires=0 OR m.expires>?)
                WHERE d.id IS NULL OR m.id IS NULL""", (now,)).fetchall():
            drop(db, device, "The device or its owner's membership ended.")
        db.execute(f"""DELETE FROM job_runs WHERE state NOT IN {OPEN}
                       AND MAX(finished,delivered,created)<?""", (now - 90 * 86400,))
        for table in (settings.hits, settings.failures):
            for key in [k for k, times in table.items() if not times or times[-1] <= now - 60]:
                del table[key]


def directory(ctx):
    settings = ctx.ws.jobs
    if not settings.enabled:
        return {}
    return {"enabled": True, "approval": settings.approval, "library": bool(settings.library),
            "signed": settings.public_key is not None}


ACTIONS = {"jobs-enroll": enroll_action, "jobs-revoke": revoke_action, "jobs-run": run_action,
           "jobs-approve": approve_action, "jobs-cancel": cancel_action, "jobs-runs": runs_action,
           "jobs-output": output_action, "jobs-catalog": catalog_action, "jobs-devices": devices_action}
LIMITS = {"jobs-run": 131072}
ROUTES = {("POST", "/device/v1/poll"): device_route(poll),
          ("POST", "/device/v1/result"): device_route(result, 512 * 1024),
          ("GET", "/device/v1/library"): device_route(manifest),
          ("GET", "/device/v1/library.sig"): device_route(signature),
          ("GET", "/device/v1/file"): device_route(payload)}
