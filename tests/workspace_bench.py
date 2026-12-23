"""Measure workspace hot paths on local temporary data without network calls."""
import pathlib
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.operations import cases
from team.service import Workspace


def measure(name, operation):
    samples = []
    for i in range(220):
        start = time.perf_counter_ns()
        operation()
        if i >= 20:
            samples.append((time.perf_counter_ns() - start) / 1000)
    print(name, "median / p95 us", round(statistics.median(samples), 1),
          round(sorted(samples)[189], 1))


def run(workspace):
    owner = workspace.call(workspace.initialize("example", "owner"), "login", {})["session"]
    db = workspace.db
    with db:
        db.executemany("INSERT INTO members(name,role,team,expires,hash) VALUES (?,'member','g',0,?)",
                       [(f"person{x}", f"key{x}") for x in range(999)])
        db.executemany("INSERT INTO requests(at,author,subject,closed) VALUES (5,?,'ticket',0)",
                       [(2 + x % 999,) for x in range(10000)])
        db.executemany("INSERT INTO bookings(ticket,stamp) VALUES (?,?)",
                       [(n, 100000 + idx * 604800) for n in range(9901, 10001) for idx in range(12)])
    invitation = workspace.call(owner, "web-create", {})
    share_id = invitation["id"]
    guest = workspace.call(invitation["token"], "web-claim", dict(id=share_id))
    workspace.call(owner, "web-approve", dict(id=share_id, code=guest["code"]))
    measure("poll", lambda: workspace.call(guest["session"], "web-read", dict(id=share_id, after=0)))
    measure("admin", lambda: cases(db, True, 1, False, 100000))
    measure("member", lambda: cases(db, False, 2, False, 100000))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as root:
        ws = Workspace(pathlib.Path(root) / "temp.db", lambda: 100000,
                       config={"FLUX_BROWSER_GUESTS": "1"})
        try:
            run(ws)
        finally:
            ws.db.close()
