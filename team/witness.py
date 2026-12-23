"""Signed audit checkpoints kept by witnesses outside the database.

While audit protection is on, the background worker appends a checkpoint of the
chain head to an append-only file and posts it to an HTTPS endpoint: at most
every FLUX_AUDIT_CHECKPOINT_MINUTES while the chain changes, and at least once a
day. team/audit.py --witness compares such a log with the database and reports
rollback, truncation and forks. A restored or rewritten database cannot change
what a witness already holds.
"""
import json
import os
import re
from urllib.request import Request

if __package__:
    from .identity import https, opened, require
    from . import audit
else:
    from identity import https, opened, require
    import audit

DAY = 86400


def post(url, data, token):
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = "Bearer " + token
    with opened(Request(url, data, headers), 5, 10) as response:
        if not 200 <= response.status < 300:
            raise OSError("The witness refused the checkpoint.")


def append(path, data):
    # One write on an O_APPEND descriptor keeps lines whole when hosted workspaces share a file.
    fd = os.open(path, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
    try:
        os.write(fd, data + b"\n")
        os.fsync(fd)
    finally:
        os.close(fd)


class Witness:
    def __init__(self, config, key, prefix="FLUX_AUDIT_", name=""):
        self.path = config.get(prefix + "WITNESS_FILE", "")
        self.url = config.get(prefix + "WITNESS_URL", "")
        self.token = config.get(prefix + "WITNESS_TOKEN", "")
        self.name = config.get(prefix + "WITNESS_NAME", name)
        minutes = config.get(prefix + "CHECKPOINT_MINUTES", "60")
        self.enabled = bool(self.path or self.url)
        self.sent = {}
        self.send, self.write = post, append  # Tests substitute offline witnesses.
        if not self.enabled:
            return
        require(key, "Audit checkpoints need audit protection. Set the audit key first.")
        require(minutes.isdigit() and 1 <= int(minutes) <= 1440, f"Set {prefix}CHECKPOINT_MINUTES between 1 and 1440.")
        self.every = int(minutes) * 60
        require(not self.path or (os.path.isabs(self.path) and os.path.isdir(os.path.dirname(self.path))),
                f"Set {prefix}WITNESS_FILE to an absolute path in an existing directory.")
        require(not self.url or https(self.url), f"Set {prefix}WITNESS_URL to an HTTPS address without a query.")
        require(not self.token or re.fullmatch(r"[\x21-\x7e]{16,512}", self.token),
                f"Set {prefix}WITNESS_TOKEN to 16–512 printable characters.")
        require(re.fullmatch(r"[\w.-]{0,64}", self.name, re.ASCII), f"Set {prefix}WITNESS_NAME to a short label.")

    def due(self, db, key, now):
        """Read under the database's lock: the targets that need a checkpoint and the signed record, or None."""
        if not self.enabled:
            return None
        nonce, _, _, last, head, _ = audit.state(db, key)
        targets = []
        for target, place in (("file", self.path), ("url", self.url)):
            stamp, seen = self.sent.get(target, (None, None))
            if place and (stamp is None or now >= stamp + DAY or (seen != (nonce, last, head) and now >= stamp + self.every)):
                targets.append(target)
        return (targets, audit.witnessed(key, self.name, nonce, last, head, now)) if targets else None

    def deliver(self, targets, record):
        """Without the lock. A target that fails is tried again on the next run."""
        data = json.dumps(record, sort_keys=True, separators=(",", ":")).encode()
        failure = None
        for target, send in (("file", lambda: self.write(self.path, data)), ("url", lambda: self.send(self.url, data, self.token))):
            if target in targets:
                try:
                    send()
                    self.sent[target] = (record["at"], (record["nonce"], record["last"], record["head"]))
                except Exception as exc:  # Sockets, TLS and HTTP raise many kinds. Keep the other witness going.
                    failure = failure or exc
        if failure:
            raise failure


def configure(ws, config):
    ws.witness = Witness(config, ws.audit_key)


def tick(ws):
    with ws.lock:
        due = ws.witness.due(ws.db, ws.audit_key, int(ws.clock()))
    if due:
        ws.witness.deliver(*due)
