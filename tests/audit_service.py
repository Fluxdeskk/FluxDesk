import contextlib
import io
import json
import os
import pathlib
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from team.service import Workspace, Error
from team import audit, witness


class Checkpoints(unittest.TestCase):
    def setUp(self):
        self.now = 1800000000
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = pathlib.Path(temp.name)
        self.keyfile = self.folder / "audit.key"
        self.keyfile.write_text("k" * 40 + "\n")
        self.keyfile.chmod(0o600)
        self.key = b"k" * 40
        self.log = self.folder / "witness" / "audit.jsonl"
        self.log.parent.mkdir()
        self.config = {"FLUX_AUDIT_KEY_FILE": str(self.keyfile), "FLUX_AUDIT_WITNESS_FILE": str(self.log),
                       "FLUX_AUDIT_WITNESS_URL": "https://witness.test/checkpoints", "FLUX_AUDIT_WITNESS_TOKEN": "w" * 32,
                       "FLUX_AUDIT_CHECKPOINT_MINUTES": "10"}
        self.path = self.folder / "desk.sqlite"
        self.posted = []
        self.ws = self.workspace()
        self.master = self.ws.initialize("Studio", "Owner")

    def workspace(self, path=None, **change):
        ws = Workspace(path or self.path, lambda: self.now, dict(self.config, **change))
        self.addCleanup(ws.db.close)

        def send(url, data, token):
            self.assertFalse(ws.lock.locked())
            self.posted.append((url, json.loads(data), token))
        ws.witness.send = send
        return ws

    def event(self, ws=None):
        (ws or self.ws).call(self.master, "login", {})

    def lines(self):
        return self.log.read_text().splitlines()

    def test_key_file(self):
        self.ws.db.close()
        for content in ("k" * 40, "k" * 40 + "\r\n"):
            self.keyfile.write_bytes(content.encode("utf-8"))
            self.workspace()
        self.workspace(FLUX_AUDIT_KEY_FILE="", FLUX_AUDIT_SECRET="k" * 40)
        self.assertNotIn(b"k" * 32, self.path.read_bytes())
        for content in ("", "k" * 40 + "\nmore", "k" * 20, "k" * 5000):
            self.keyfile.write_bytes(content.encode("utf-8"))
            self.assertRaises(ValueError, Workspace, self.path, config=self.config)
        self.keyfile.write_text("k" * 40)
        self.assertRaises(ValueError, Workspace, self.path, config=dict(self.config, FLUX_AUDIT_SECRET="k" * 40))
        self.assertRaises(ValueError, Workspace, self.path, config=dict(self.config, FLUX_AUDIT_KEY_FILE=str(self.folder / "none")))
        if os.name == "posix":
            self.keyfile.chmod(0o640)
            self.assertRaises(ValueError, Workspace, self.path, config=self.config)
        self.keyfile.chmod(0o600)
        self.keyfile.write_text("j" * 40)
        self.assertRaises(audit.IntegrityError, Workspace, self.path, config=self.config)

    def test_schedule_and_delivery(self):
        witness.tick(self.ws)
        first = json.loads(self.lines()[0])
        self.assertEqual((first["name"], first["last"], first["at"]), ("", 1, self.now))
        self.assertEqual(audit.entry(self.lines()[0], self.key), first)
        self.assertEqual(self.posted, [("https://witness.test/checkpoints", first, "w" * 32)])
        if os.name == "posix":
            self.assertEqual(self.log.stat().st_mode & 0o777, 0o600)
        # Nothing new without a change, and at most one checkpoint per interval while the chain changes.
        witness.tick(self.ws)
        self.event()
        self.now += 300
        witness.tick(self.ws)
        self.assertEqual(len(self.lines()), 1)
        self.now += 300
        witness.tick(self.ws)
        self.now += 3600
        witness.tick(self.ws)
        self.assertEqual([json.loads(line)["last"] for line in self.lines()], [1, 2])
        self.now += 86400
        witness.tick(self.ws)
        self.assertEqual(len(self.lines()), 3)
        # A failing endpoint is retried without writing the file again.
        self.event()
        self.now += 600

        def offline(url, data, token):
            raise OSError("down")
        self.ws.witness.send = offline
        self.assertRaises(OSError, witness.tick, self.ws)
        self.assertEqual(len(self.lines()), 4)
        self.ws.witness.send = lambda url, data, token: self.posted.append(json.loads(data))
        witness.tick(self.ws)
        self.assertEqual((len(self.lines()), self.posted[-1]["last"]), (4, 3))
        self.assertEqual(audit.compare(self.ws.db, self.key, self.lines())["problems"], [])

    def test_rollback_truncation_and_forks(self):
        witness.tick(self.ws)
        backup = sqlite3.connect(self.folder / "backup.sqlite")
        self.addCleanup(backup.close)
        self.ws.db.backup(backup)
        for _ in range(3):
            self.event()
        self.now += 600
        witness.tick(self.ws)
        report = audit.compare(self.ws.db, self.key, self.lines())
        self.assertEqual((report["problems"], report["matched"], report["last"]), ([], 2, 4))
        # The restored backup is consistent on its own, but the witness has seen later events.
        self.assertEqual(audit.verify(backup, self.key)[0].split(":")[1], "1")
        problems = audit.compare(backup, self.key, self.lines())["problems"]
        self.assertEqual(len(problems), 1)
        self.assertTrue(problems[0].startswith("Rollback or truncation: the database ends at event 1"))
        # New events on the restored copy rewrite history that the witness recorded.
        for n in range(3):
            with backup:
                audit.append(backup, self.key, 0, self.now, 1, "replayed", str(n))
        problems = audit.compare(backup, self.key, self.lines())["problems"]
        self.assertEqual(problems, [problems[0]])
        self.assertTrue(problems[0].startswith("Fork: event 4 in the database differs"))
        # A new database with the same key is another chain.
        other = self.workspace(self.folder / "other.sqlite")
        other.initialize("Studio", "Owner")
        self.assertIn("belongs to another audit chain", audit.compare(other.db, self.key, self.lines())["problems"][0])
        # The witness itself may see a rollback, or a line may be altered or signed with another key.
        nonce, _, _, last, head, _ = audit.state(self.ws.db, self.key)
        early = audit.compare(backup, self.key, [])
        older = audit.witnessed(self.key, "", nonce, 1, audit.walk(self.ws.db, self.key, probe={1})[3][1], self.now + 10)
        report = audit.compare(self.ws.db, self.key, self.lines() + [json.dumps(older)])
        self.assertTrue(report["problems"][0].startswith("Rollback: the witness saw event 4"))
        forged = dict(json.loads(self.lines()[1]), last=3)
        wrong = audit.witnessed(b"x" * 40, "", nonce, last, head, self.now)
        report = audit.compare(self.ws.db, self.key, self.lines() + [json.dumps(forged), json.dumps(wrong), "{", "[]", "x" * 2000])
        self.assertEqual((report["invalid"], report["matched"]), (5, 2))
        self.assertIn("no checkpoint", early["problems"][0])
        self.assertIn("no checkpoint", audit.compare(self.ws.db, self.key, self.lines(), "beta")["problems"][-1])

    def test_retention_and_command(self):
        ws = self.workspace(self.folder / "kept.sqlite", FLUX_AUDIT_DAYS="1", FLUX_AUDIT_WITNESS_NAME="kept")
        master = ws.initialize("Kept", "Owner")
        witness.tick(ws)
        ws.call(master, "login", {})
        self.now += 600
        witness.tick(ws)
        self.now += 3 * 86400
        ws.call(master, "login", {})
        witness.tick(ws)
        # The first checkpoint predates the retained events. The one at the boundary still verifies.
        report = audit.compare(ws.db, self.key, self.lines(), "kept")
        self.assertEqual((report["problems"], report["first"], report["pruned"], report["matched"]), ([], 2, 1, 2))
        backup = self.folder / "copy.sqlite"
        with contextlib.closing(sqlite3.connect(backup)) as copy:
            self.ws.db.backup(copy)
        self.event()
        self.now += 600
        witness.tick(self.ws)
        env = {k: v for k, v in os.environ.items() if not k.startswith("FLUX_")}
        command = [sys.executable, "-B", "-m", "team.audit", "--key-file", str(self.keyfile), "--witness", str(self.log)]
        good = subprocess.run(command + ["--db", str(self.path)], cwd=ROOT, env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(good.returncode, 0, good.stdout + good.stderr)
        self.assertIn("No rollback, truncation or fork found.", good.stdout)
        bad = subprocess.run(command + ["--db", str(backup)], cwd=ROOT, env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(bad.returncode, 1, bad.stderr)
        self.assertIn("PROBLEM: Rollback or truncation", bad.stdout)
        plain = subprocess.run([sys.executable, "-B", str(ROOT / "team" / "audit.py"), "--db", str(self.path)],
                               env=dict(env, FLUX_AUDIT_SECRET="k" * 40), capture_output=True, text=True, timeout=60)
        self.assertEqual((plain.returncode, plain.stdout.count(":")), (0, 2))

    def test_audit_view_checks_new_events(self):
        owner = self.ws.call(self.master, "login", {})["session"]
        with self.ws.lock, self.ws.db:
            for n in range(300):
                self.ws.log(1, "filler", str(n))
        self.ws.call(owner, "audit", {})
        self.event()
        self.event()
        kinds, sign = [], audit.sign
        with patch.object(audit, "sign", lambda key, kind, *fields: kinds.append(kind) or sign(key, kind, *fields)):
            self.ws.call(owner, "audit", {})
        # The two new events and the newest event of the previous check, not the whole history.
        self.assertEqual(kinds.count("event-v1"), 3)
        # When another program edits an older event, the view reads the whole chain again.
        editor = sqlite3.connect(self.path)
        self.addCleanup(editor.close)
        detail = editor.execute("SELECT detail FROM events WHERE id=5").fetchone()[0]
        with editor:
            editor.execute("UPDATE events SET detail='edited' WHERE id=5")
        self.assertRaises(audit.IntegrityError, self.ws.call, owner, "audit", {})
        with editor:
            editor.execute("UPDATE events SET detail=? WHERE id=5", (detail,))
        self.ws.call(owner, "audit", {})
        # Older events are always read by the full check: team/audit.py, startup and pruning.
        with self.ws.db:
            self.ws.db.execute("UPDATE events SET detail='edited' WHERE id=5")
        self.assertRaises(audit.IntegrityError, audit.verify, self.ws.db, self.key, full=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("FLUX_")}
        check = subprocess.run([sys.executable, "-B", str(ROOT / "team" / "audit.py"), "--db", str(self.path),
                                "--key-file", str(self.keyfile)], env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(check.returncode, 1)
        self.assertIn("IntegrityError", check.stderr)
        self.assertRaises(audit.IntegrityError, self.workspace)

    def test_check_lets_the_service_write(self):
        for _ in range(10):
            self.event()
        writer = sqlite3.connect(self.path, timeout=0)
        self.addCleanup(writer.close)
        kinds, sign = [], audit.sign

        def signing(key, kind, *fields):
            if kind == "event-v1":
                kinds.append(kind)
                if len(kinds) == 5:
                    with writer:  # Fails at once while the check holds the database.
                        writer.execute("UPDATE members SET seen=seen+1 WHERE id=1")
            return sign(key, kind, *fields)
        command = ["audit.py", "--db", str(self.path), "--key-file", str(self.keyfile)]
        with patch.object(sys, "argv", command), patch.object(audit, "sign", signing), \
                contextlib.redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as done:
            audit.main()
        self.assertEqual((done.exception.code, len(kinds)), (0, 11))

    def test_configuration(self):
        for change in (dict(FLUX_AUDIT_WITNESS_FILE="relative.jsonl"), dict(FLUX_AUDIT_WITNESS_FILE=str(self.folder / "no" / "w.jsonl")),
                       dict(FLUX_AUDIT_WITNESS_URL="http://witness.test/c"), dict(FLUX_AUDIT_WITNESS_URL="https://witness.test/c?k=1"),
                       dict(FLUX_AUDIT_WITNESS_TOKEN="short"), dict(FLUX_AUDIT_CHECKPOINT_MINUTES="0"),
                       dict(FLUX_AUDIT_CHECKPOINT_MINUTES="1441"), dict(FLUX_AUDIT_CHECKPOINT_MINUTES="x"),
                       dict(FLUX_AUDIT_WITNESS_NAME="a b"), dict(FLUX_AUDIT_KEY_FILE="")):
            self.assertRaises((Error, ValueError), Workspace, ":memory:", config=dict(self.config, **change))
        plain = Workspace(":memory:", config={})
        self.addCleanup(plain.db.close)
        self.assertFalse(plain.witness.enabled)
        witness.tick(plain)


if __name__ == "__main__":
    unittest.main()
