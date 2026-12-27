"""Central recording archive on operator-chosen storage with search and legal hold.

Desktops upload finished recordings in sequential chunks. The service stores
them under random names in FLUX_ARCHIVE_DIR. Names, notes and peers are labels
only and never become paths. Retention counts from the time of archiving.
With FLUX_ARCHIVE_COLLECT=1, workspace administrators can ask the desktops of
chosen groups to upload every finished recording, which those desktops announce
to the person recording.
"""
import base64
import hashlib
import json
import os
import re
import secrets
import shutil
import sys
import time
from pathlib import Path
from urllib.parse import parse_qs

if __package__:
    from .identity import Error, require
    from .operations import integer, text
else:
    from identity import Error, require
    from operations import integer, text

CHUNK = 1048576
MAXIMUM = 64 * 1024 ** 3
ENCODED = 4 * ((CHUNK + 2) // 3)
KINDS = {"avi": "video/x-msvideo", "apng": "image/apng", "wav": "audio/wav", "mp4": "video/mp4", "webm": "video/webm"}
LINK_SECONDS = 300
IDLE_SECONDS = 3600
IDENTIFIER = re.compile(r"[0-9a-f]{24}")
PART = re.compile(r"([0-9a-f]{24})\.([0-9]{1,11})\.part")  # Upload and declared size.
GROUP = re.compile(r"[\w .@()+-]{1,48}")
UPLOADERS = ("owner", "admin", "member")


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS archive_items(seq INTEGER PRIMARY KEY, id TEXT UNIQUE, owner INTEGER,
            name TEXT, kind TEXT, size INTEGER, sha256 TEXT, recorded INTEGER, archived INTEGER, notes TEXT,
            peer TEXT, path TEXT, held INTEGER DEFAULT 0, hold_reason TEXT, held_by INTEGER, held_at INTEGER,
            verified INTEGER DEFAULT 0, verified_ok INTEGER);
        CREATE INDEX IF NOT EXISTS archive_by_owner ON archive_items(owner,seq);
        CREATE INDEX IF NOT EXISTS archive_by_age ON archive_items(held,archived);
        CREATE TABLE IF NOT EXISTS archive_uploads(id TEXT PRIMARY KEY, owner INTEGER, name TEXT, kind TEXT,
            size INTEGER, sha256 TEXT, recorded INTEGER, notes TEXT, peer TEXT, received INTEGER DEFAULT 0,
            last_offset INTEGER, last_digest TEXT, started INTEGER, touched INTEGER, state TEXT);
        CREATE TABLE IF NOT EXISTS archive_collect(team TEXT PRIMARY KEY, since INTEGER, actor INTEGER);
    """)
    for table in ("archive_items", "archive_uploads"):
        if "automatic" not in {r[1] for r in db.execute(f"PRAGMA table_info({table})")}:
            db.execute(f"ALTER TABLE {table} ADD COLUMN automatic INTEGER DEFAULT 0")


class Store:
    def __init__(self, root, days, quota, collect):
        self.root, self.days, self.quota, self.collect = root, days, quota, collect
        self.staging = root / "staging"
        self.links = {}   # SHA-256 of a one-use token -> (item, member, expiry)
        self.hashes = {}  # Upload -> [bytes hashed, running SHA-256] while the service runs

    def part(self, upload, size):
        # The name carries the declared size, so every workspace and process sharing the folder can count it.
        return self.staging / f"{upload}.{size}.part"

    def path(self, relative):
        path = (self.root / relative).resolve()
        require(path.is_relative_to(self.root) and path != self.root, "Recording unavailable.", 404)
        return path

    def prune(self, now):
        self.links = {k: v for k, v in self.links.items() if v[2] > now}


def setting(config, name, default, low, high):
    value = config.get(name, "").strip()
    if not value:
        return default
    require(value.isdigit() and low <= int(value) <= high, f"Set {name} to a whole number from {low} to {high}.")
    return int(value)


def configure(ws, config):
    ws.archive = None
    folder = config.get("FLUX_ARCHIVE_DIR", "")
    if not folder:
        return
    root = Path(folder)
    require(root.is_absolute() and root.is_dir() and os.access(root, os.W_OK),
            "Set FLUX_ARCHIVE_DIR to an existing, writable absolute directory.")
    root, code = root.resolve(), Path(__file__).resolve().parent
    require(not root.is_relative_to(code) and not code.is_relative_to(root),
            "Keep the recording archive apart from the FluxDesk team folder.")
    days = setting(config, "FLUX_ARCHIVE_DAYS", 0, 0, 3650)
    quota = setting(config, "FLUX_ARCHIVE_QUOTA_GB", 100, 1, 1048576) * 1024 ** 3
    (root / "staging").mkdir(mode=0o700, exist_ok=True)
    ws.archive = Store(root, days, quota, config.get("FLUX_ARCHIVE_COLLECT", "0") == "1")


def enabled(ws):
    store = getattr(ws, "archive", None)
    require(store, "The recording archive is not configured.", 404)
    return store


def optional(body, field, size):
    value = body.get(field, "")
    return "" if value in ("", None) else text(value, size)


def sha256_file(path):
    running = hashlib.sha256()
    with open(path, "rb") as source:
        while block := source.read(CHUNK):
            running.update(block)
    return running.hexdigest()


def durable(path):
    descriptor = os.open(path, os.O_RDWR)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def sync_folder(folder):
    # Best effort. Some systems cannot open a directory for fsync.
    try:
        descriptor = os.open(folder, os.O_RDONLY)
    except OSError:
        return
    try:
        os.fsync(descriptor)
    except OSError:
        pass
    finally:
        os.close(descriptor)


def owed(staging):
    """Bytes that the open uploads in this folder still have to write, whichever workspace or process holds them.
    Free space already lacks what they wrote, so only the rest counts."""
    total = 0
    with os.scandir(staging) as entries:
        for entry in entries:
            found = PART.fullmatch(entry.name)
            try:
                total += max(0, min(int(found[2]), MAXIMUM) - entry.stat().st_size) if found else 0
            except OSError:  # Finished or removed meanwhile.
                pass
    return total


def discard(paths):
    for path in paths:
        try:
            path.unlink(missing_ok=True)
        except OSError as exc:
            print(f"Archive cleanup could not remove {path.name}: {exc}", file=sys.stderr)


def describe(row):
    return dict(id=row["id"], seq=row["seq"], owner=row["owner"], ownerName=row["owner_name"], name=row["name"],
                kind=row["kind"], size=row["size"], sha256=row["sha256"], recorded=row["recorded"],
                archived=row["archived"], notes=row["notes"], peer=row["peer"], held=bool(row["held"]),
                holdReason=row["hold_reason"], heldBy=row["held_by"], heldAt=row["held_at"],
                verified=row["verified"], verifiedOk=None if row["verified_ok"] is None else bool(row["verified_ok"]),
                automatic=bool(row["automatic"]))


def collected(ws, member):
    """Whether the workspace asks this member's desktops to upload every finished recording.
    A group on the list covers the groups below it."""
    store = getattr(ws, "archive", None)
    if not store or not store.collect or member["role"] not in UPLOADERS:
        return False
    return bool(ws.db.execute("SELECT 1 FROM archive_collect WHERE team IN (SELECT value FROM json_each(?))",
                              (json.dumps(sorted(ws.access.groups(member))),)).fetchone())


def collection(db):
    return [dict(group=r["team"], since=r["since"], actor=r["actor"])
            for r in db.execute("SELECT * FROM archive_collect ORDER BY team")]


ITEM = "SELECT a.*,m.name AS owner_name FROM archive_items a LEFT JOIN members m ON m.id=a.owner"


def sees(ctx, owner):
    return owner == ctx.uid or ctx.workspace_admin or (ctx.admin and ctx.oversees(owner))


def item(ctx):
    value = ctx.body.get("id")
    require(isinstance(value, str) and IDENTIFIER.fullmatch(value), "Invalid recording.", 400)
    row = ctx.db.execute(ITEM + " WHERE a.id=?", (value,)).fetchone()
    # Recordings outside the caller's view look the same as missing ones.
    require(row and sees(ctx, row["owner"]), "Recording not found.", 404)
    return row


def upload(ctx, state="receiving"):
    value = ctx.body.get("id")
    require(isinstance(value, str) and IDENTIFIER.fullmatch(value), "Invalid upload.", 400)
    row = ctx.db.execute("SELECT * FROM archive_uploads WHERE id=? AND owner=?", (value, ctx.uid)).fetchone()
    require(row, "Upload not found or expired. Start again.", 404)
    require(not state or row["state"] == state, "The upload is being finished.", 409)
    return row


def begin(ctx):
    store = enabled(ctx.ws)
    require(ctx.me["role"] in UPLOADERS, "Your role cannot archive recordings.")
    body, db, now = ctx.body, ctx.db, ctx.now
    name = text(body.get("name"), 120)
    size = integer(body.get("size"), 1, MAXIMUM)
    digest = body.get("sha256")
    require(isinstance(digest, str) and re.fullmatch(r"[0-9a-fA-F]{64}", digest), "Invalid SHA-256 digest.", 400)
    kind = body.get("kind")
    require(kind in KINDS, "Unsupported recording type.", 400)
    recorded = integer(body.get("recorded"), 0, now + 86400)
    notes, peer = optional(body, "notes", 500), optional(body, "peer", 48)
    automatic = body.get("automatic", False)
    require(type(automatic) is bool, "Invalid automatic flag.", 400)
    # A desktop that missed a policy change stops here instead of uploading on its own.
    require(not automatic or collected(ctx.ws, ctx.me), "Automatic collection is off for your group.", 403)
    require(db.execute("SELECT COUNT(*) FROM archive_uploads WHERE owner=?", (ctx.uid,)).fetchone()[0] < 4,
            "Finish or cancel your other uploads first.", 409)
    require(db.execute("SELECT COUNT(*) FROM archive_uploads").fetchone()[0] < 64,
            "Too many uploads are in progress. Try again later.", 429)
    used = db.execute("""SELECT (SELECT COALESCE(SUM(size),0) FROM archive_items)
                         + (SELECT COALESCE(SUM(size),0) FROM archive_uploads)""").fetchone()[0]
    require(used + size <= store.quota, "The recording archive is full.", 409)
    identifier = secrets.token_hex(12)
    part = store.part(identifier, size)
    try:
        store.staging.mkdir(mode=0o700, exist_ok=True)
        os.close(os.open(part, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600))
        # Counted after the part file exists, so uploads that begin at the same time in other workspaces or
        # processes see each other. Both may be refused then, but never both accepted.
        room = shutil.disk_usage(store.root).free - owed(store.staging)
    except OSError as exc:
        discard([part])
        raise Error("Archive storage unavailable.", 503) from exc
    if room <= 64 * 1024 ** 2:
        discard([part])
        raise Error("Not enough free space for this recording.", 507)
    db.execute("""INSERT INTO archive_uploads(id,owner,name,kind,size,sha256,recorded,notes,peer,started,touched,state,
                  automatic) VALUES (?,?,?,?,?,?,?,?,?,?,?,'receiving',?)""",
               (identifier, ctx.uid, name, kind, size, digest.lower(), recorded, notes, peer, now, now, int(automatic)))
    store.hashes[identifier] = [0, hashlib.sha256()]
    return {"id": identifier, "chunk": CHUNK}


def chunk(ctx):
    store = enabled(ctx.ws)
    row = upload(ctx)
    body = ctx.body
    offset = integer(body.get("offset"), 0, row["size"])
    data = body.get("data")
    require(isinstance(data, str) and 0 < len(data) <= ENCODED, "Invalid chunk.", 400)
    try:
        raw = base64.b64decode(data, validate=True)
    except ValueError as exc:
        raise Error("Invalid chunk encoding.", 400) from exc
    require(0 < len(raw) <= CHUNK and offset + len(raw) <= row["size"], "Invalid chunk size.", 400)
    digest = hashlib.sha256(raw).hexdigest()
    if row["last_offset"] == offset and offset + len(raw) == row["received"]:
        # A retry of the last chunk after a lost response.
        require(digest == row["last_digest"], "This chunk differs from the one already received.", 409)
        return {"received": row["received"]}
    require(offset == row["received"], f"Send the chunk at offset {row['received']}.", 409)
    try:
        with open(store.part(row["id"], row["size"]), "r+b") as target:
            target.seek(offset)
            target.write(raw)
    except FileNotFoundError as exc:
        raise Error("Upload not found or expired. Start again.", 404) from exc
    except OSError as exc:
        raise Error("Archive storage unavailable.", 503) from exc
    running = store.hashes.get(row["id"])
    if running and running[0] == offset:
        running[1].update(raw)
        running[0] += len(raw)
    else:
        store.hashes.pop(row["id"], None)
    ctx.db.execute("UPDATE archive_uploads SET received=?,last_offset=?,last_digest=?,touched=? WHERE id=?",
                   (offset + len(raw), offset, digest, ctx.now, row["id"]))
    return {"received": offset + len(raw)}


def finish(ctx):
    store = enabled(ctx.ws)
    row = upload(ctx)
    require(row["received"] == row["size"], "Send the rest of the recording first.", 409)
    ctx.db.execute("UPDATE archive_uploads SET state='finishing',touched=? WHERE id=?", (ctx.now, row["id"]))
    running = store.hashes.pop(row["id"], None)
    ws, uid, now, upload_id = ctx.ws, ctx.uid, ctx.now, row["id"]
    stamp = time.gmtime(now)
    folder = (f"{stamp.tm_year:04d}", f"{stamp.tm_mon:02d}")
    relative = f"{folder[0]}/{folder[1]}/{secrets.token_hex(16)}.{row['kind']}"

    def work():
        part = store.part(upload_id, row["size"])
        # The bytes received over the network and the bytes on disk must both match.
        quick = not running or running[0] != row["size"] or running[1].hexdigest() == row["sha256"]
        try:
            matches = quick and sha256_file(part) == row["sha256"]
            if matches:
                durable(part)
                target = store.root
                for name in folder:
                    target = target / name
                    target.mkdir(mode=0o700, exist_ok=True)
                os.replace(part, store.root / relative)
                sync_folder(target)
            else:
                part.unlink(missing_ok=True)
        except FileNotFoundError as exc:
            with ws.lock, ws.db:
                ws.db.execute("DELETE FROM archive_uploads WHERE id=?", (upload_id,))
            raise Error("Upload not found or expired. Start again.", 404) from exc
        except OSError as exc:
            with ws.lock, ws.db:
                ws.db.execute("UPDATE archive_uploads SET state='receiving' WHERE id=?", (upload_id,))
            raise Error("Archive storage unavailable. Try again.", 503) from exc
        with ws.lock, ws.db:
            ws.db.execute("DELETE FROM archive_uploads WHERE id=?", (upload_id,))
            if matches:
                ws.db.execute("""INSERT INTO archive_items(id,owner,name,kind,size,sha256,recorded,archived,notes,peer,path,
                                 automatic) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)""",
                              (upload_id, uid, row["name"], row["kind"], row["size"], row["sha256"], row["recorded"],
                               now, row["notes"], row["peer"], relative, row["automatic"]))
                ws.log(uid, "recording archived", f"{upload_id} · {row['kind']} · {row['size']} bytes"
                       + (" · automatic" if row["automatic"] else ""))
                stored = describe(ws.db.execute(ITEM + " WHERE a.id=?", (upload_id,)).fetchone())
            else:
                ws.log(uid, "archive upload rejected", f"{upload_id} · digest mismatch")
        require(matches, "The recording does not match its SHA-256 digest. Upload it again.", 409)
        return {"item": stored}
    return work


def resume(ctx):
    """Where a desktop continues an interrupted upload. It compares the digest with its file first."""
    enabled(ctx.ws)
    row = upload(ctx)
    return {"received": row["received"], "size": row["size"], "sha256": row["sha256"], "chunk": CHUNK}


def collect(ctx):
    store = enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    require(store.collect, "Set FLUX_ARCHIVE_COLLECT=1 on the server to allow automatic collection.", 409)
    group, on = ctx.body.get("group"), ctx.body.get("collect")
    require(isinstance(group, str) and GROUP.fullmatch(group) and group.strip() == group, "Invalid group.", 400)
    require(type(on) is bool, "Invalid collection setting.", 400)
    if on:
        require(ctx.db.execute("SELECT COUNT(*) FROM archive_collect").fetchone()[0] < 200,
                "Collect from at most 200 groups.", 409)
        changed = ctx.db.execute("INSERT OR IGNORE INTO archive_collect VALUES (?,?,?)", (group, ctx.now, ctx.uid)).rowcount
    else:
        changed = ctx.db.execute("DELETE FROM archive_collect WHERE team=?", (group,)).rowcount
    if changed:
        ctx.log("archive collection on" if on else "archive collection off", group)
    return {"groups": collection(ctx.db)}


def abort(ctx):
    store = enabled(ctx.ws)
    row = upload(ctx)
    ctx.db.execute("DELETE FROM archive_uploads WHERE id=?", (row["id"],))
    store.hashes.pop(row["id"], None)
    part = store.part(row["id"], row["size"])
    return lambda: discard([part]) or {}


def search(ctx):
    enabled(ctx.ws)
    body, clauses, args = ctx.body, [], []
    if not ctx.workspace_admin:
        scope = ctx.ws.department(ctx.me, ctx.members) if ctx.admin else [ctx.uid]
        clauses.append("a.owner IN (SELECT value FROM json_each(?))")
        args.append(json.dumps(scope))
    if body.get("query") not in (None, ""):
        clauses.append("instr(lower(a.name||' '||a.notes||' '||a.peer||' '||COALESCE(m.name,'')),lower(?))>0")
        args.append(text(body["query"], 100))
    if body.get("kind") not in (None, ""):
        require(body["kind"] in KINDS, "Unsupported recording type.", 400)
        clauses.append("a.kind=?")
        args.append(body["kind"])
    for field, clause in (("since", "a.recorded>=?"), ("until", "a.recorded<?"), ("owner", "a.owner=?"),
                          ("before", "a.seq<?")):
        if field in body:
            clauses.append(clause)
            args.append(integer(body[field], 0))
    if "held" in body:
        require(type(body["held"]) is bool, "Invalid held filter.", 400)
        clauses.append("a.held=?")
        args.append(int(body["held"]))
    rows = ctx.db.execute(ITEM + " WHERE " + (" AND ".join(clauses) or "1") + " ORDER BY a.seq DESC LIMIT 100", args)
    return {"items": [describe(r) for r in rows]}


def hold(ctx):
    enabled(ctx.ws)
    ctx.require_admin(workspace=True)
    row = item(ctx)
    held = ctx.body.get("held")
    require(type(held) is bool, "Invalid hold.", 400)
    reason = text(ctx.body.get("reason"), 200)
    ctx.db.execute("UPDATE archive_items SET held=?,hold_reason=?,held_by=?,held_at=? WHERE id=?",
                   (int(held), reason, ctx.uid, ctx.now, row["id"]))
    ctx.log("legal hold placed" if held else "legal hold released", f"{row['id']} · {reason}")
    return {"item": describe(ctx.db.execute(ITEM + " WHERE a.id=?", (row["id"],)).fetchone())}


def delete(ctx):
    store = enabled(ctx.ws)
    row = item(ctx)
    require(row["owner"] == ctx.uid or ctx.workspace_admin or ctx.manages(row["owner"]))
    require(not row["held"], "This recording is on legal hold.", 409)
    path = store.path(row["path"])
    ctx.db.execute("DELETE FROM archive_items WHERE id=?", (row["id"],))
    store.links = {k: v for k, v in store.links.items() if v[0] != row["id"]}
    ctx.log("archived recording deleted", row["id"])
    return lambda: discard([path]) or {}


def link(ctx):
    store = enabled(ctx.ws)
    row = item(ctx)
    store.prune(ctx.now)
    require(len(store.links) < 1024, "Too many download links are open. Try again later.", 429)
    token = secrets.token_urlsafe(32)
    store.links[hashlib.sha256(token.encode()).hexdigest()] = (row["id"], ctx.uid, ctx.now + LINK_SECONDS)
    ctx.log("archive download link", row["id"])
    return {"url": "/archive/download?token=" + token, "expires": ctx.now + LINK_SECONDS}


def verify(ctx):
    store = enabled(ctx.ws)
    ctx.require_admin()
    row = item(ctx)
    ws, uid, identifier, expected, path = ctx.ws, ctx.uid, row["id"], row["sha256"], store.path(row["path"])

    def work():
        try:
            actual = sha256_file(path)
        except OSError:
            actual = ""
        ok = actual == expected
        with ws.lock, ws.db:
            if ws.db.execute("UPDATE archive_items SET verified=?,verified_ok=? WHERE id=?",
                             (int(ws.clock()), int(ok), identifier)).rowcount:
                ws.log(uid, "archive verified" if ok else "archive verification failed", identifier)
        return {"ok": ok, "sha256": actual}
    return work


def attachment(name, kind):
    base = re.sub(r"[^A-Za-z0-9 ._()-]+", "_", name).strip(" ._")[:100] or "recording"
    return base if base.lower().endswith("." + kind) else base + "." + kind


def download(ws, env):
    store = enabled(ws)
    try:
        token, = parse_qs(env.get("QUERY_STRING", ""), max_num_fields=2, strict_parsing=True)["token"]
    except (KeyError, ValueError) as exc:
        raise Error("Invalid download link.", 400) from exc
    require(re.fullmatch(r"[\w-]{43}", token, flags=re.ASCII), "Invalid download link.", 400)
    with ws.lock:
        now = int(ws.clock())
        found = store.links.pop(hashlib.sha256(token.encode()).hexdigest(), None)
        store.prune(now)
        row = found and found[2] > now and ws.db.execute(ITEM + " WHERE a.id=?", (found[0],)).fetchone()
        member = row and ws.db.execute("""SELECT 1 FROM members WHERE id=? AND hash IS NOT NULL
                                          AND (expires=0 OR expires>?)""", (found[1], now)).fetchone()
        require(member, "This download link expired or was already used.", 410)
    path = store.path(row["path"])
    try:
        size = path.stat().st_size
    except OSError as exc:
        raise Error("Recording unavailable.", 404) from exc

    def stream():
        with open(path, "rb") as source:
            while block := source.read(CHUNK):
                yield block
    return 200, [("Content-Type", KINDS[row["kind"]]),
                 ("Content-Disposition", f'attachment; filename="{attachment(row["name"], row["kind"])}"')], (stream(), size)


def tick(ws):
    store = getattr(ws, "archive", None)
    if not store:
        return
    removals = []
    with ws.lock, ws.db:
        now = int(ws.clock())
        for row in ws.db.execute("SELECT id,size FROM archive_uploads WHERE touched<=?", (now - IDLE_SECONDS,)).fetchall():
            ws.db.execute("DELETE FROM archive_uploads WHERE id=?", (row["id"],))
            store.hashes.pop(row["id"], None)
            removals.append(store.part(row["id"], row["size"]))
        if store.days:
            for row in ws.db.execute("SELECT id,owner,path FROM archive_items WHERE held=0 AND archived<=?",
                                     (now - store.days * 86400,)).fetchall():
                ws.db.execute("DELETE FROM archive_items WHERE id=?", (row["id"],))
                ws.log(row["owner"], "archive retention deleted", row["id"])
                try:
                    removals.append(store.path(row["path"]))
                except Error:
                    print(f"Archive retention skipped an invalid path for {row['id']}.", file=sys.stderr)
        store.prune(now)
        known = {row[0] for row in ws.db.execute("SELECT id FROM archive_uploads")}
    # Disk work happens after the transaction committed.
    discard(removals)
    for part in store.staging.glob("*.part"):
        try:
            stale = part.name.split(".")[0] not in known and part.stat().st_mtime <= now - IDLE_SECONDS
        except OSError:
            continue
        if stale:
            discard([part])


def directory(ctx):
    store = getattr(ctx.ws, "archive", None)
    if store:
        info = {"enabled": True, "collect": collected(ctx.ws, ctx.me), "upload": ctx.me["role"] in UPLOADERS,
                "chunk": CHUNK, "maxBytes": MAXIMUM, "kinds": sorted(KINDS), "days": store.days}
        if store.collect and ctx.workspace_admin:
            info["collection"] = collection(ctx.db)
        return info


ACTIONS = {"archive-begin": begin, "archive-chunk": chunk, "archive-finish": finish, "archive-abort": abort,
           "archive-resume": resume, "archive-collect": collect, "archive-search": search, "archive-hold": hold,
           "archive-delete": delete, "archive-link": link, "archive-verify": verify}
LIMITS = {"archive-chunk": ENCODED + 1024}
ROUTES = {("GET", "/archive/download"): download}
ASSETS = {"/player.js": ("player.js", "text/javascript")}
