"""Verify an opted-in workspace audit chain from a read-only SQLite connection, and compare it with
the signed checkpoints that witnesses outside the database kept."""
import argparse
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import sqlite3
import sys
import threading
import time

# Events per query. Outside a transaction each batch is a read of its own, so the service can
# commit between them while team/audit.py checks a long history.
BATCH = 4096
# The newest event that a check verified on each open connection, for recent(). Holding the
# connection keeps its id from being reused while the entry exists.
CHECKED, CHECKED_LOCK = {}, threading.Lock()


def sign(key, *fields):
    data = json.dumps(fields, ensure_ascii=True, separators=(",", ":")).encode("ascii")
    return hmac.digest(key, data, "sha256").hex()


class IntegrityError(ValueError):
    pass


def valid(condition):
    if not condition:
        raise IntegrityError("Audit verification failed. Check the database, secret and retained checkpoint.")


def secret(config):
    """The audit key from FLUX_AUDIT_SECRET or from the private file named by FLUX_AUDIT_KEY_FILE.
    The key never lives in the database that it protects."""
    value, path = config.get("FLUX_AUDIT_SECRET", ""), config.get("FLUX_AUDIT_KEY_FILE", "")
    if not path:
        return value.encode("utf-8")
    if value:
        raise ValueError("Set FLUX_AUDIT_SECRET or FLUX_AUDIT_KEY_FILE, not both.")
    try:
        info = os.stat(path)
        text = Path(path).read_bytes().decode("utf-8") if info.st_size <= 4096 else ""
    except (OSError, UnicodeError) as exc:
        raise ValueError("FLUX_AUDIT_KEY_FILE must name a readable text file.") from exc
    # Like an SSH key, the file belongs to the service account or root and stays private.
    if os.name == "posix" and (info.st_mode & 0o077 or info.st_uid not in (os.geteuid(), 0)):
        raise ValueError("Restrict the audit key file to the service account, for example with chmod 600.")
    text = text.removesuffix("\n").removesuffix("\r")
    if not text or not text.isprintable():
        raise ValueError("The audit key file must hold the key on a single line.")
    return text.encode("utf-8")


def state(db, key, bounds=False):
    """The signed chain state. With bounds, the same read also checks that the stored events
    are exactly those after base up to last."""
    extra = ",(SELECT MIN(id) FROM events),(SELECT MAX(id) FROM events)" if bounds else ""
    row = db.execute(f"SELECT nonce,base,anchor,last,head,swept,signature{extra} FROM audit_seal WHERE id=1").fetchone()
    valid(row and len(key) >= 32 and isinstance(row[6], str) and row[6].isascii()
          and hmac.compare_digest(row[6], sign(key, "state-v1", *row[:6])))
    valid(not bounds or (row[8] == (row[3] if row[3] > row[1] else None) and (row[7] is None or row[7] > row[1])))
    return tuple(row[:6])


def store(db, key, *fields):
    db.execute("INSERT OR REPLACE INTO audit_seal VALUES (1,?,?,?,?,?,?,?)",
               (*fields, sign(key, "state-v1", *fields)))


def checkpoint(nonce, last, head):
    return f"{nonce}:{last}:{head}"


def events(db, position, last):
    """The stored events after position up to last, read in batches."""
    while position < last:
        batch = db.execute("SELECT id,at,actor,action,detail FROM events WHERE id>? AND id<=? ORDER BY id LIMIT ?",
                           (position, last, BATCH)).fetchall()
        yield from batch
        if len(batch) < BATCH:
            return
        position = batch[-1][0]


def remember(db, key, nonce, position, before, digest):
    # The data version changes when another connection commits, such as an editor or a restore.
    entry = (db, key, nonce, db.execute("PRAGMA data_version").fetchone()[0], position, before, digest)
    with CHECKED_LOCK:
        CHECKED.pop(id(db), None)
        CHECKED[id(db)] = entry
        while len(CHECKED) > 256:
            CHECKED.pop(next(iter(CHECKED)))


def walk(db, key, previous=None, cutoff=None, probe=frozenset()):
    """Authenticate the whole retained segment before returning a new pruning boundary,
    with the chain digest at each probed event number."""
    for attempt in range(3):
        nonce, base, anchor, last, head, _ = state(db, key, bounds=True)
        position, before, digest, boundary, limit = base, None, anchor, (base, anchor), cutoff
        found = previous is None or previous == checkpoint(nonce, position, digest)
        seen = {position: digest} if position in probe else {}
        for row in events(db, position, last):
            before, digest, position = digest, sign(key, "event-v1", nonce, digest, *row), row[0]
            if position in probe:
                seen[position] = digest
            if previous and previous == checkpoint(nonce, position, digest):
                found = True
            # Never prune beyond a newer row if the system clock went backwards.
            if limit is not None and row[1] < limit:
                boundary = position, digest
            else:
                limit = None
        if found and position == last and hmac.compare_digest(head, digest):
            remember(db, key, nonce, position, before, digest)
            return checkpoint(nonce, last, head), *boundary, seen
        # Outside a transaction the service may prune events ahead of this walk. Then start again.
        valid(attempt < 2 and state(db, key)[1] != base)


def recent(db, key):
    """Checks the events after the newest one that a check on this connection verified, and that one
    again, while no other connection has written to the database since. Otherwise it reads the whole
    chain. Only the whole chain, read on startup, before pruning and by team/audit.py, finds a change
    that the service's own connection made to an older event."""
    nonce, base, anchor, last, head, _ = state(db, key, bounds=True)
    known = CHECKED.get(id(db))
    if (known and known[0] is db and known[1] == key and known[2] == nonce and base <= known[4] <= last
            and known[3] == db.execute("PRAGMA data_version").fetchone()[0]):
        position, before, digest = known[4:]
        row = db.execute("SELECT id,at,actor,action,detail FROM events WHERE id=?", (position,)).fetchone()
        if (hmac.compare_digest(sign(key, "event-v1", nonce, before, *row), digest) if row
                else position == base and hmac.compare_digest(digest, anchor)):
            for row in events(db, position, last):
                before, digest, position = digest, sign(key, "event-v1", nonce, digest, *row), row[0]
            valid(position == last and hmac.compare_digest(head, digest))
            remember(db, key, nonce, position, before, digest)
            return checkpoint(nonce, last, head), base, anchor
    return walk(db, key)[:3]


def verify(db, key, previous=None, cutoff=None, full=False):
    """The checkpoint of a verified chain and the pruning boundary for cutoff. Without a previous
    checkpoint, a cutoff or full, it reads only the events that recent() needs."""
    if previous is None and cutoff is None and not full:
        return recent(db, key)
    return walk(db, key, previous, cutoff)[:3]


def configure(db, config, migrate=False):
    key = secret(config)
    days = int(config.get("FLUX_AUDIT_DAYS", 0))
    if not 0 <= days <= 3650 or ((key or days or migrate) and len(key) < 32):
        raise ValueError("Set an independent 32+ byte FLUX_AUDIT_SECRET or FLUX_AUDIT_KEY_FILE and 0–3650 retention days.")
    sealed = db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='audit_seal'").fetchone()
    if sealed:
        verify(db, key, full=True)
        if migrate:
            raise ValueError("Audit is already sealed.")
    elif key:
        if not migrate and db.execute("SELECT 1 FROM settings UNION ALL SELECT 1 FROM events LIMIT 1").fetchone():
            raise ValueError("Review existing history and run --seal-audit offline before enabling audit protection.")
        nonce = secrets.token_hex(16)
        anchor = digest = sign(key, "genesis-v1", nonce)
        last = 0
        for row in db.execute("SELECT id,at,actor,action,detail FROM events ORDER BY id"):
            valid(row[0] > last)
            digest = sign(key, "event-v1", nonce, digest, *row)
            last = row[0]
        db.execute("""CREATE TABLE audit_seal(id INTEGER PRIMARY KEY CHECK(id=1),
                      nonce TEXT,base INTEGER,anchor TEXT,last INTEGER,head TEXT,swept INTEGER,signature TEXT)""")
        store(db, key, nonce, 0, anchor, last, digest, -1)
    return key, days


def append(db, key, days, now, actor, action, detail):
    # Called inside the same transaction as the operation being audited.
    if not key:
        db.execute("INSERT INTO events(at,actor,action,detail) VALUES (?,?,?,?)", (now,actor,action,detail))
        return
    nonce, base, anchor, last, head, swept = state(db, key)
    valid(db.execute("SELECT MAX(id) FROM events").fetchone()[0] == (last if last > base else None))
    if days and now // 86400 > swept:
        _, base, anchor = verify(db, key, cutoff=now-days*86400)
        db.execute("DELETE FROM events WHERE id<=?", (base,))
        swept = now // 86400
    row = (last + 1, now, actor, action, detail)
    db.execute("INSERT INTO events(id,at,actor,action,detail) VALUES (?,?,?,?,?)", row)
    store(db, key, nonce, base, anchor, last + 1, sign(key, "event-v1", nonce, head, *row), swept)


# Checkpoints record the chain head outside the database. The chain nonce changes when a database is
# replaced, the event number and head move forward with every audited change, and the name tells
# hosted workspaces that share one witness apart.

FIELDS = {"v", "name", "nonce", "last", "head", "at", "sig"}


def witnessed(key, name, nonce, last, head, at):
    """A signed checkpoint of the chain head for a witness."""
    return dict(v=1, name=name, nonce=nonce, last=last, head=head, at=at,
                sig=sign(key, "checkpoint-v1", name, nonce, last, head, at))


def entry(line, key):
    """A checkpoint with valid fields and signature, or None."""
    try:
        record = json.loads(line) if len(line) <= 1024 else None
    except ValueError:
        return None
    if not (isinstance(record, dict) and set(record) == FIELDS and type(record["v"]) is int and record["v"] == 1
            and isinstance(record["name"], str) and len(record["name"]) <= 64
            and all(type(record[k]) is int and 0 <= record[k] < 2 ** 53 for k in ("last", "at"))
            and all(isinstance(record[k], str) and re.fullmatch(r"[0-9a-f]{%d}" % n, record[k])
                    for k, n in (("nonce", 32), ("head", 64), ("sig", 64)))):
        return None
    expected = sign(key, "checkpoint-v1", *(record[k] for k in ("name", "nonce", "last", "head", "at")))
    return record if hmac.compare_digest(record["sig"], expected) else None


def utc(stamp):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(stamp))


def compare(db, key, lines, name=""):
    """Compare one witness log with the verified database chain and describe rollback, truncation and forks."""
    nonce, base, _, last, head, _ = state(db, key)
    records, invalid = [], 0
    for line in lines:
        if line.strip():
            record = entry(line.strip(), key)
            if record is None:
                invalid += 1
            elif record["name"] == name:
                records.append(record)
    # The walk's own first event, in case the service pruned since the state above was read.
    _, base, _, seen = walk(db, key, probe=frozenset(r["last"] for r in records if r["nonce"] == nonce))
    problems = [f"{invalid} witness lines are malformed or signed with another key."] if invalid else []
    if not records:
        problems.append("The witness holds no checkpoint for this database. Check --name and the witness settings.")
    matched = pruned = 0
    previous = ahead = None
    for r in records:
        when = utc(r["at"])
        if r["nonce"] != nonce:
            problems.append(f"Fork: the checkpoint of {when} belongs to another audit chain. The database was replaced.")
            continue
        if previous and r["last"] < previous["last"]:
            problems.append(f"Rollback: the witness saw event {previous['last']} at {utc(previous['at'])} "
                            f"and event {r['last']} later, at {when}.")
        elif previous and r["last"] == previous["last"] and r["head"] != previous["head"]:
            problems.append(f"Fork: the checkpoints of {utc(previous['at'])} and {when} differ for event {r['last']}.")
        previous = r
        if r["last"] > last:
            ahead = r
        elif r["last"] < base:
            pruned += 1
        elif hmac.compare_digest(seen.get(r["last"], ""), r["head"]):
            matched += 1
        else:
            problems.append(f"Fork: event {r['last']} in the database differs from the checkpoint of {when}.")
    if ahead:
        problems.append(f"Rollback or truncation: the database ends at event {last}, "
                        f"but the witness saw event {ahead['last']} at {utc(ahead['at'])}.")
    return dict(nonce=nonce, first=base, last=last, head=head, checkpoints=len(records), matched=matched,
                pruned=pruned, invalid=invalid, problems=problems)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--db", type=Path, required=True)
    parser.add_argument("--checkpoint", type=Path, help="Previously verified checkpoint kept outside the database.")
    parser.add_argument("--witness", type=Path, action="append", default=[],
                        help="Checkpoint log kept by a witness, one JSON object per line. Repeat for each witness.")
    parser.add_argument("--name", default="", help="Witness name of this database: a hosted workspace's slug or provider.")
    parser.add_argument("--key-file", help="Audit key file instead of FLUX_AUDIT_KEY_FILE or FLUX_AUDIT_SECRET.")
    args = parser.parse_args()
    config = dict(os.environ, FLUX_AUDIT_SECRET="", FLUX_AUDIT_KEY_FILE=args.key_file) if args.key_file else os.environ
    key = secret(config)
    previous = args.checkpoint.read_text(encoding="utf-8-sig").strip() if args.checkpoint else None
    db = sqlite3.connect(args.db.resolve().as_uri()+"?mode=ro", uri=True)
    try:
        # No surrounding transaction: the service keeps writing between the batches of a long check.
        result, _, _ = verify(db, key, previous, full=True)
        reports = [(path, compare(db, key, path.read_text(encoding="utf-8").splitlines(), args.name))
                   for path in args.witness]
    finally:
        db.close()
    print(result)
    failed = False
    for path, report in reports:
        print(f"{path}: {report['checkpoints']} checkpoints for events {report['first']} to {report['last']}, "
              f"{report['matched']} match, {report['pruned']} predate the retained events.")
        for problem in report["problems"][:50]:
            print("PROBLEM:", problem)
        failed = failed or bool(report["problems"])
    if reports and not failed:
        print("No rollback, truncation or fork found.")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
