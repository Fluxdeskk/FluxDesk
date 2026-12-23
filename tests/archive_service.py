import base64
import hashlib
import os
import pathlib
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import archive

GROUPS = '{"Mix":"Audio","Audio":"Studio","Edit":"Studio"}'
DAY = 86400


def encode(data):
    return base64.b64encode(data).decode()


class Archive(unittest.TestCase):
    def setUp(self):
        self.now = 1766000000
        temp, store = tempfile.TemporaryDirectory(), tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.addCleanup(store.cleanup)
        self.path = pathlib.Path(temp.name) / "archive.sqlite"
        self.store = pathlib.Path(store.name).resolve()
        self.config = dict(FLUX_GROUP_PARENTS=GROUPS, FLUX_ARCHIVE_DIR=str(self.store), FLUX_ARCHIVE_DAYS="2",
                           FLUX_ARCHIVE_QUOTA_GB="1")
        self.ws = self.open(self.config)
        self.master = self.ws.initialize("Studio", "Owner")
        self.owner = self.login(self.master)
        self.keys = {}

    def open(self, config):
        ws = Workspace(self.path, lambda: self.now, config)
        self.addCleanup(ws.db.close)
        return ws

    def login(self, key):
        return self.ws.call(key, "login", {})["session"]

    def issue(self, name, role="member", team="Audio", **extra):
        user = self.ws.call(self.owner, "issue", dict(name=name, role=role, team=team, days=0, **extra))
        self.keys[name] = user["key"]
        user["key"] = self.login(user["key"])
        return user

    def call(self, user, action, **body):
        return self.ws.call(user["key"] if isinstance(user, dict) else user, action, body)

    def begin(self, user, data, name="Session.avi", kind="avi", digest=None, **extra):
        return self.call(user, "archive-begin", name=name, size=len(data), kind=kind, recorded=self.now - 60,
                         sha256=digest or hashlib.sha256(data).hexdigest(), **extra)["id"]

    def upload(self, user, data, **extra):
        upload = self.begin(user, data, **extra)
        for offset in range(0, len(data), archive.CHUNK):
            self.call(user, "archive-chunk", id=upload, offset=offset, data=encode(data[offset:offset + archive.CHUNK]))
        return self.call(user, "archive-finish", id=upload)["item"]

    def download(self, url):
        status = []
        body = self.ws.application({"REQUEST_METHOD": "GET", "PATH_INFO": url.split("?")[0],
                                    "QUERY_STRING": url.split("?", 1)[1] if "?" in url else ""},
                                   lambda line, headers: status.append((int(line[:3]), dict(headers))))
        return status[0][0], status[0][1], b"".join(body)

    def stored(self, item):
        return self.store / self.ws.db.execute("SELECT path FROM archive_items WHERE id=?", (item["id"],)).fetchone()[0]

    def test_settings(self):
        team = pathlib.Path(archive.__file__).resolve().parent
        for bad in (dict(FLUX_ARCHIVE_DIR="relative/path"), dict(FLUX_ARCHIVE_DIR=str(self.store / "missing")),
                    dict(FLUX_ARCHIVE_DIR=str(team)), dict(FLUX_ARCHIVE_DIR=str(team.parent)),
                    dict(self.config, FLUX_ARCHIVE_DAYS="9999"), dict(self.config, FLUX_ARCHIVE_QUOTA_GB="0"),
                    dict(self.config, FLUX_ARCHIVE_DAYS="-1")):
            self.assertRaises(Error, Workspace, ":memory:", config=bad)
        self.assertEqual(self.call(self.owner, "directory")["features"]["archive"]["collect"], False)
        self.assertTrue((self.store / "staging").is_dir())
        if os.name == "posix":
            self.assertEqual((self.store / "staging").stat().st_mode & 0o777, 0o700)
        ws = Workspace(":memory:", config=dict(self.config, FLUX_ARCHIVE_COLLECT="1"))
        self.addCleanup(ws.db.close)
        self.assertTrue(ws.archive.collect)
        plain = Workspace(":memory:", config={})
        self.addCleanup(plain.db.close)
        owner = plain.call(plain.initialize("Plain", "Owner"), "login", {})["session"]
        self.assertNotIn("archive", plain.call(owner, "directory", {})["features"])
        with self.assertRaises(Error) as missing:
            plain.call(owner, "archive-search", {})
        self.assertEqual(missing.exception.status, 404)

    def test_upload_retry_and_search(self):
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        data = os.urandom(archive.CHUNK * 2 + 500)
        upload = self.begin(mixer, data, notes="Color grading review", peer="Grading Suite")
        first, second = encode(data[:archive.CHUNK]), encode(data[archive.CHUNK:2 * archive.CHUNK])
        self.assertEqual(self.call(mixer, "archive-chunk", id=upload, offset=0, data=first)["received"], archive.CHUNK)
        self.assertEqual(self.call(mixer, "archive-chunk", id=upload, offset=0, data=first)["received"], archive.CHUNK)
        self.assertRaises(Error, self.call, mixer, "archive-chunk", id=upload, offset=0, data=second)
        self.assertRaises(Error, self.call, mixer, "archive-chunk", id=upload, offset=archive.CHUNK * 2, data=first)
        self.assertRaises(Error, self.call, editor, "archive-chunk", id=upload, offset=archive.CHUNK, data=second)
        self.assertRaises(Error, self.call, mixer, "archive-chunk", id=upload, offset=archive.CHUNK, data="***")
        self.call(mixer, "archive-chunk", id=upload, offset=archive.CHUNK, data=second)
        self.assertRaises(Error, self.call, mixer, "archive-finish", id=upload)
        self.call(mixer, "archive-chunk", id=upload, offset=2 * archive.CHUNK, data=encode(data[2 * archive.CHUNK:]))
        item = self.call(mixer, "archive-finish", id=upload)["item"]
        self.assertEqual((item["id"], item["size"], item["ownerName"]), (upload, len(data), "Mixer"))
        path = self.stored(item)
        self.assertEqual(path.read_bytes(), data)
        self.assertRegex(path.relative_to(self.store).as_posix(), r"^2025/12/[0-9a-f]{32}\.avi$")
        self.assertEqual(list((self.store / "staging").iterdir()), [])
        self.assertRaises(Error, self.call, mixer, "archive-finish", id=upload)
        other = self.upload(editor, b"edit bay", name="Edit.wav", kind="wav")["id"]
        ids = lambda user, **query: [i["id"] for i in self.call(user, "archive-search", **query)["items"]]
        self.assertEqual(ids(mixer), [upload])
        self.assertEqual(ids(editor), [other])
        self.assertEqual(ids(self.owner), [other, upload])
        self.assertEqual(ids(lead), [upload])
        self.assertEqual(ids(self.owner, query="grading"), [upload])
        self.assertEqual(ids(self.owner, query="editor"), [other])
        self.assertEqual(ids(self.owner, kind="wav"), [other])
        self.assertEqual(ids(self.owner, before=item["seq"] + 1), [upload])
        self.assertEqual(ids(self.owner, held=True), [])
        self.assertEqual(ids(self.owner, owner=mixer["id"]), [upload])
        self.assertRaises(Error, self.call, self.owner, "archive-search", kind="exe")
        self.assertIn("recording archived", [e["action"] for e in self.call(self.owner, "audit")["events"]])

    def test_mismatch_and_validation(self):
        member = self.issue("Member")
        data = b"recording bytes"
        upload = self.begin(member, data, digest="0" * 64)
        self.call(member, "archive-chunk", id=upload, offset=0, data=encode(data))
        with self.assertRaises(Error) as wrong:
            self.call(member, "archive-finish", id=upload)
        self.assertEqual(wrong.exception.status, 409)
        self.assertEqual(list((self.store / "staging").iterdir()), [])
        self.assertEqual(self.call(member, "archive-search")["items"], [])
        self.assertIn("archive upload rejected", [e["action"] for e in self.call(self.owner, "audit")["events"]])
        for bad in (dict(name="Line\nbreak"), dict(kind="exe"), dict(digest="xyz"), dict(name="x" * 121),
                    dict(notes="n" * 501), dict(peer="p" * 49)):
            self.assertRaises(Error, self.begin, member, data, **bad)
        self.assertRaises(Error, self.call, member, "archive-begin", name="Empty", size=0, kind="avi",
                          sha256="0" * 64, recorded=self.now)
        self.assertRaises(Error, self.call, member, "archive-chunk", id="../../../etc", offset=0, data="AA==")
        viewer = self.issue("Viewer", role="viewer")
        self.assertRaises(Error, self.begin, viewer, data)
        self.assertFalse(self.call(viewer, "directory")["features"]["archive"]["upload"])

    def test_quota_and_parallel_uploads(self):
        member = self.issue("Member")
        big = dict(name="Big", kind="mp4", sha256="1" * 64, recorded=self.now)
        with self.assertRaises(Error) as full:
            self.call(member, "archive-begin", size=1024 ** 3 + 1, **big)
        self.assertEqual(full.exception.status, 409)
        self.call(member, "archive-begin", size=600 * 1024 ** 2, **big)
        self.assertRaises(Error, self.call, member, "archive-begin", size=600 * 1024 ** 2, **big)
        for _ in range(3):
            self.call(member, "archive-begin", size=1, **big)
        self.assertRaises(Error, self.call, member, "archive-begin", size=1, **big)
        upload = self.call(member, "archive-search")  # Uploads in progress are not listed.
        self.assertEqual(upload["items"], [])

    def test_free_space_owed_to_open_uploads(self):
        # Hosted workspaces share the folder. What open uploads in any workspace or process still have to write is
        # not free, so eight 7.9 GiB uploads cannot all begin with 8 GiB free. The free space below never changes.
        other = Workspace(self.path.with_name("other.sqlite"), lambda: self.now, self.config)
        self.addCleanup(other.db.close)
        boss = other.call(other.initialize("Other", "Owner"), "login", {})["session"]
        stranger = other.call(other.call(boss, "issue", dict(name="Stranger", role="member", team="Audio", days=0))["key"],
                              "login", {})["session"]
        member, data = self.issue("Member")["key"], os.urandom(600)
        usage = shutil.disk_usage(self.store)

        def begin(ws, user, sha256=hashlib.sha256(data).hexdigest()):
            try:
                return ws.call(user, "archive-begin", dict(name="Take", kind="avi", size=len(data), sha256=sha256,
                                                           recorded=self.now))["id"]
            except Error as exc:
                self.assertEqual(exc.status, 507, exc)
        with patch.object(archive.shutil, "disk_usage", lambda path: usage._replace(free=64 * 1024 ** 2 + 1000)):
            first = begin(self.ws, member)
            self.assertEqual((bool(first), begin(other, stranger), begin(self.ws, member)), (True, None, None))
            self.ws.call(member, "archive-abort", {"id": first})
            failing = begin(other, stranger, "0" * 64)
            self.assertIsNone(begin(self.ws, member))
            other.call(stranger, "archive-chunk", dict(id=failing, offset=0, data=encode(data)))
            self.assertRaises(Error, other.call, stranger, "archive-finish", {"id": failing})
            # Written bytes left the free space already. Only the rest of an upload counts.
            done = begin(self.ws, member)
            self.assertIsNone(begin(other, stranger))
            self.ws.call(member, "archive-chunk", dict(id=done, offset=0, data=encode(data)))
            idle = begin(other, stranger)
            self.assertIsNone(begin(self.ws, member))
            self.ws.call(member, "archive-finish", {"id": done})
            self.now += archive.IDLE_SECONDS + 1
            archive.tick(other)
            self.assertTrue(idle and begin(self.ws, member))
            # A part file of another process, which names its size, counts as well.
            for part in (self.store / "staging").glob("*.part"):
                part.rename(part.with_name("a" * 24 + f".{len(data)}.part"))
            self.assertIsNone(begin(other, stranger))

    def test_hold_delete_and_retention(self):
        mixer = self.issue("Mixer", team="Mix")
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        kept = self.upload(mixer, b"evidence", name="Kept.avi")
        dropped = self.upload(mixer, b"routine", name="Dropped.avi")
        removed = self.upload(mixer, b"mistake", name="Removed.avi")
        self.assertRaises(Error, self.call, lead, "archive-hold", id=kept["id"], held=True, reason="Case 7")
        self.assertRaises(Error, self.call, mixer, "archive-hold", id=kept["id"], held=True, reason="Case 7")
        held = self.call(self.owner, "archive-hold", id=kept["id"], held=True, reason="Case 7")["item"]
        self.assertTrue(held["held"] and held["holdReason"] == "Case 7")
        self.assertRaises(Error, self.call, mixer, "archive-delete", id=kept["id"])
        self.assertRaises(Error, self.call, self.owner, "archive-delete", id=kept["id"])
        path = self.stored(removed)
        self.call(lead, "archive-delete", id=removed["id"])
        self.assertFalse(path.exists())
        files = {item["id"]: self.stored(item) for item in (kept, dropped)}
        self.now += 2 * DAY + 1
        archive.tick(self.ws)
        self.assertTrue(files[kept["id"]].exists())
        self.assertFalse(files[dropped["id"]].exists())
        self.owner = self.login(self.master)
        self.assertEqual([i["id"] for i in self.call(self.owner, "archive-search")["items"]], [kept["id"]])
        self.call(self.owner, "archive-hold", id=kept["id"], held=False, reason="Case closed")
        archive.tick(self.ws)
        self.assertFalse(files[kept["id"]].exists())
        actions = [e["action"] for e in self.call(self.owner, "audit")["events"]]
        for action in ("legal hold placed", "legal hold released", "archived recording deleted"):
            self.assertIn(action, actions)
        self.assertEqual(actions.count("archive retention deleted"), 2)

    def test_department_skips_administrators(self):
        boss = self.issue("Boss", role="admin", team="Mix")
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        item = self.upload(boss, b"review", name="Review.avi")
        self.assertRaises(Error, self.call, lead, "archive-link", id=item["id"])
        self.assertRaises(Error, self.call, lead, "archive-delete", id=item["id"])
        self.assertEqual(self.call(lead, "archive-search")["items"], [])
        self.assertEqual([i["id"] for i in self.call(self.owner, "archive-search")["items"]], [item["id"]])

    def test_download_links(self):
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        data = os.urandom(archive.CHUNK + 7)
        item = self.upload(mixer, data, name='../../etc/"passwd"')
        self.assertEqual(item["name"], '../../etc/"passwd"')
        self.assertRaises(Error, self.call, editor, "archive-link", id=item["id"])
        url = self.call(mixer, "archive-link", id=item["id"])["url"]
        status, headers, body = self.download(url)
        self.assertEqual((status, body), (200, data))
        self.assertEqual(headers["Content-Disposition"], 'attachment; filename="etc_passwd.avi"')
        self.assertEqual(headers["Content-Type"], "video/x-msvideo")
        self.assertEqual(int(headers["Content-Length"]), len(data))
        self.assertEqual(self.download(url)[0], 410)
        self.assertEqual(self.download("/archive/download?token=short")[0], 400)
        self.assertEqual(self.download("/archive/download")[0], 400)
        late = self.call(lead, "archive-link", id=item["id"])["url"]
        self.now += archive.LINK_SECONDS + 1
        self.assertEqual(self.download(late)[0], 410)
        revoked = self.call(mixer, "archive-link", id=item["id"])["url"]
        self.call(self.owner, "revoke", id=mixer["id"])
        self.assertEqual(self.download(revoked)[0], 410)
        self.assertIn("archive download link", [e["action"] for e in self.call(self.owner, "audit")["events"]])

    def test_idle_uploads_and_orphans(self):
        member = self.issue("Member")
        upload = self.begin(member, b"partial data")
        self.call(member, "archive-chunk", id=upload, offset=0, data=encode(b"partial"))
        orphan = self.store / "staging" / ("f" * 24 + ".part")
        orphan.write_bytes(b"left behind")
        os.utime(orphan, (self.now - archive.IDLE_SECONDS - 5,) * 2)
        aborted = self.begin(member, b"cancel")
        self.assertTrue((self.store / "staging" / (aborted + ".6.part")).exists())
        self.call(member, "archive-abort", id=aborted)
        self.assertFalse((self.store / "staging" / (aborted + ".6.part")).exists())
        self.now += archive.IDLE_SECONDS + 1
        archive.tick(self.ws)
        self.assertEqual(list((self.store / "staging").iterdir()), [])
        self.assertRaises(Error, self.call, member, "archive-chunk", id=upload, offset=7, data=encode(b" data"))

    def test_full_chunk_over_http(self):
        import io
        import json
        member = self.issue("Member")
        data = os.urandom(archive.CHUNK)
        upload = self.begin(member, data)
        def post(payload):
            status = []
            env = dict(REQUEST_METHOD="POST", PATH_INFO="/v1/archive-chunk", HTTP_AUTHORIZATION="Bearer " + member["key"],
                       CONTENT_TYPE="application/json", CONTENT_LENGTH=str(len(payload)))
            env["wsgi.input"] = io.BytesIO(payload)
            body = b"".join(self.ws.application(env, lambda line, headers: status.append(int(line[:3]))))
            return status[0], json.loads(body)
        payload = json.dumps(dict(id=upload, offset=0, data=encode(data))).encode()
        self.assertEqual(post(payload), (200, {"received": archive.CHUNK}))
        self.assertEqual(post(b" " * (archive.LIMITS["archive-chunk"] + 1))[0], 413)
        self.assertEqual(self.call(member, "archive-finish", id=upload)["item"]["size"], archive.CHUNK)

    def test_collection_policy(self):
        self.assertRaises(Error, self.call, self.owner, "archive-collect", group="Audio", collect=True)
        self.ws.db.close()
        self.ws = self.open(dict(self.config, FLUX_ARCHIVE_COLLECT="1"))
        self.owner = self.login(self.master)
        mixer, editor = self.issue("Mixer", team="Mix"), self.issue("Editor", team="Edit")
        listener = self.issue("Listener", role="viewer", team="Audio")
        lead = self.issue("Audio Lead", role="admin", team="Leads", scope="Audio")
        collects = lambda user: self.call(user, "directory")["features"]["archive"]["collect"]
        self.assertEqual(self.call(self.owner, "directory")["features"]["archive"]["collection"], [])
        self.assertNotIn("collection", self.call(lead, "directory")["features"]["archive"])
        self.assertFalse(collects(mixer))
        self.assertRaises(Error, self.begin, mixer, b"take", automatic=True)
        self.assertRaises(Error, self.call, lead, "archive-collect", group="Audio", collect=True)
        for bad in (dict(group="Audio/../x", collect=True), dict(group=" Audio", collect=True), dict(group="x" * 49, collect=True),
                    dict(group="Audio\n", collect=True), dict(group=5, collect=True), dict(group="Audio", collect="yes"),
                    dict(group="Audio")):
            with self.assertRaises(Error) as invalid:
                self.call(self.owner, "archive-collect", **bad)
            self.assertEqual(invalid.exception.status, 400)
        groups = self.call(self.owner, "archive-collect", group="Audio", collect=True)["groups"]
        self.assertEqual([(g["group"], g["since"], g["actor"]) for g in groups], [("Audio", self.now, 1)])
        self.call(self.owner, "archive-collect", group="Audio", collect=True)
        self.assertEqual((collects(mixer), collects(editor), collects(listener), collects(self.owner)), (True, False, False, False))
        item = self.upload(mixer, b"automatic take", automatic=True)
        self.assertTrue(item["automatic"])
        self.assertFalse(self.upload(mixer, b"chosen take")["automatic"])
        with self.assertRaises(Error) as outside:
            self.begin(editor, b"edit take", automatic=True)
        self.assertEqual(outside.exception.status, 403)
        self.assertRaises(Error, self.begin, mixer, b"x", automatic="yes")
        self.call(self.owner, "archive-collect", group="Audio", collect=False)
        self.assertFalse(collects(mixer))
        self.assertRaises(Error, self.begin, mixer, b"late take", automatic=True)
        events = [(e["action"], e["detail"]) for e in self.call(self.owner, "audit")["events"]]
        self.assertEqual([d for a, d in events if a.startswith("archive collection")], ["Audio", "Audio"])
        self.assertTrue(any(a == "recording archived" and d.endswith(" · automatic") for a, d in events))

    def test_resume(self):
        member, other = self.issue("Member"), self.issue("Other")
        data = os.urandom(archive.CHUNK + 99)
        upload = self.begin(member, data)
        self.call(member, "archive-chunk", id=upload, offset=0, data=encode(data[:archive.CHUNK]))
        state = self.call(member, "archive-resume", id=upload)
        self.assertEqual(state, {"received": archive.CHUNK, "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                                 "chunk": archive.CHUNK})
        for user, value in ((other, upload), (member, "../" + upload[3:]), (member, upload.upper()), (member, 7)):
            self.assertRaises(Error, self.call, user, "archive-resume", id=value)
        # A desktop or service that restarted continues at the offset the service reported.
        self.ws.archive.hashes.clear()
        self.call(member, "archive-chunk", id=upload, offset=state["received"], data=encode(data[archive.CHUNK:]))
        self.assertEqual(self.call(member, "archive-finish", id=upload)["item"]["sha256"], hashlib.sha256(data).hexdigest())
        with self.assertRaises(Error) as gone:
            self.call(member, "archive-resume", id=upload)
        self.assertEqual(gone.exception.status, 404)

    def test_verify(self):
        member = self.issue("Member")
        item = self.upload(member, b"original")
        self.assertRaises(Error, self.call, member, "archive-verify", id=item["id"])
        self.assertTrue(self.call(self.owner, "archive-verify", id=item["id"])["ok"])
        self.stored(item).write_bytes(b"modified")
        result = self.call(self.owner, "archive-verify", id=item["id"])
        self.assertEqual((result["ok"], result["sha256"]), (False, hashlib.sha256(b"modified").hexdigest()))
        found = self.call(self.owner, "archive-search")["items"][0]
        self.assertEqual((found["verified"], found["verifiedOk"]), (self.now, False))
        self.assertIn("archive verification failed", [e["action"] for e in self.call(self.owner, "audit")["events"]])


if __name__ == "__main__":
    unittest.main()
