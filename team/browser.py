"""One-use browser guest links. Called under the same lock as desktop leases.

After approval the host can grant control, sound and files separately and take
each grant back at any time. The server relays only sealed data of granted
kinds through small queues and drops what is queued when a grant ends. It
never holds the key, so names, keys pressed, copied text, sound and file
contents stay private. Audit entries record grants and file sizes only."""
import base64
import hashlib
import hmac
import secrets
import time

if __package__:
    from .identity import require
else:
    from identity import require

# The same bits as files, control and audio in the workspace policy.
FILES, CONTROL, SOUND = 4, 32, 64
CLIPBOARD = 2                             # Copied text goes with control where the policy allows both.
GRANTS = (("control", CONTROL), ("sound", SOUND), ("files", FILES))
HOST = ("web-create", "web-poll", "web-approve", "web-frame", "web-allow", "web-sound", "web-offer",
        "web-chunk", "web-accept", "web-clip")
GUEST = ("web-claim", "web-read", "web-leave", "web-input", "web-upload", "web-part", "web-receive",
         "web-paste")
# Request bodies larger than the usual 4096 bytes.
LIMITS = {"web-frame": 394240, "web-chunk": 88064, "web-part": 88064, "web-sound": 16384,
          "web-clip": 88064, "web-paste": 88064}
CHUNK, SEALED = 65536, 28                 # File bytes per message, and the nonce and tag around each.
MAX_FILE, BUDGET, MAX_FILES = 64 << 20, 256 << 20, 100
QUEUE, INPUTS, SOUNDS = 4, 64, 16         # File chunks per direction, input messages, about 3 s of sound.
RATES = {"web-input": 40, "web-sound": 20, "web-chunk": 32, "web-part": 32, "web-offer": 4, "web-upload": 4,
         "web-paste": 4}
OPEN = ("offered", "accepted", "sent")
DIRECTION = {"down": "host to guest", "up": "guest to host"}


def digest(token):
    return hashlib.sha256(token.encode()).hexdigest()


def enabled(ws, rules):
    return ws.browser_guests and not rules["lan"] and not ws.step_up


def integer(body, field, low, high, status=400):
    value = body.get(field)
    require(type(value) is int and low <= value <= high, "Invalid " + field + ".", status)
    return value


def sealed(body, field, high, plain=None):
    """Base64 of a nonce, ciphertext and tag, optionally of an exact plaintext size."""
    text = body.get(field)
    require(isinstance(text, str) and 40 <= len(text) <= high, "Invalid sealed data.", 400)
    try:
        raw = base64.b64decode(text, validate=True)
    except ValueError:
        raw = b""
    require(len(raw) > SEALED and (plain is None or len(raw) == plain + SEALED), "Invalid sealed data.", 400)
    return text


def throttle(s, action, now):
    calls = s.setdefault("calls", {})
    second, count = calls.get(action, (now, 0))
    count = count + 1 if second == now else 1
    require(count <= RATES.get(action, 30), "Too many requests.", 429)
    calls[action] = (now, count)


def withdraw(s, mask):
    """Forget queued data of grants that ended."""
    if mask & CONTROL:
        s.update(input=[], clip=None)
    if mask & SOUND:
        s.update(sound=[], listen="", listening=0)
    if mask & FILES:
        for side in DIRECTION:
            if s[side] and s[side]["state"] in OPEN:
                s[side].update(state="cancelled", queue=[])


def offer(ws, s, side, body, actor, sid):
    t = s[side]
    if body.get("cancel") is True:
        require(t and body.get("file") == t["file"] and t["state"] in OPEN, "No file to cancel.", 409)
        t.update(state="cancelled", queue=[])
        ws.log(actor, "browser file cancelled", f"{sid} · {DIRECTION[side]}")
        return
    require(not t or t["state"] not in OPEN, "Finish the current file first.", 409)
    number = (t["file"] if t else 0) + 1
    integer(body, "file", number, number, 409)
    size = integer(body, "size", 1, MAX_FILE)
    require(s["bytes"] + size <= BUDGET and s["files"] < MAX_FILES, "This session reached its file limit.", 413)
    s["files"] += 1
    s[side] = dict(file=number, state="offered", size=size, meta=sealed(body, "meta", 1024),
                   count=-(-size // CHUNK), next=0, queue=[])
    ws.log(actor, "browser file offered", f"{sid} · {DIRECTION[side]} · {size} bytes")


def decide(ws, s, side, body, actor, sid):
    t, accept = s[side], body.get("accept")
    require(t and body.get("file") == t["file"] and type(accept) is bool, "Invalid file decision.", 400)
    require(t["state"] == "offered" if accept else t["state"] in OPEN, "This file is no longer offered.", 409)
    t.update(state="accepted") if accept else t.update(state="declined", queue=[])
    ws.log(actor, "browser file accepted" if accept else "browser file declined", f"{sid} · {DIRECTION[side]}")


def chunk(s, side, body):
    t = s[side]
    require(t and t["state"] == "accepted" and body.get("file") == t["file"], "This file is not accepted.", 409)
    index = integer(body, "index", 0, t["count"] - 1)
    require(index == t["next"], "Unexpected file chunk.", 409)
    require(len(t["queue"]) < QUEUE, "Wait for the other side.", 429)
    size = min(CHUNK, t["size"] - index * CHUNK)
    t["queue"].append((index, sealed(body, "data", 87420, size)))
    t["next"] += 1
    s["bytes"] += size
    if t["next"] == t["count"]:
        t["state"] = "sent"


def deliver(ws, s, side, actor, sid):
    """The receiver's view. Queued chunks leave the server with it."""
    t = s[side]
    if not t:
        return None
    view = dict(file=t["file"], state=t["state"])
    if t["state"] == "offered":
        view.update(size=t["size"], meta=t["meta"])
    elif t["queue"]:
        view["chunks"] = [dict(index=i, data=d) for i, d in t["queue"]]
        t["queue"] = []
        if t["state"] == "sent":
            t["state"] = view["state"] = "done"
            ws.log(actor, "browser file delivered", f"{sid} · {DIRECTION[side]} · {t['size']} bytes")
    return view


def progress(s, side):
    t = s[side]
    return t and dict(file=t["file"], state=t["state"], next=t["next"], room=QUEUE - len(t["queue"]))


def host(ws, uid, key, action, body, rules, now, permitted):
    require(enabled(ws, rules), "External browser viewing is disabled.")
    if action == "web-create":
        require(rules["start"] <= time.gmtime(now).tm_hour < rules["end"], "Outside team hours.")
        require(len(ws.active) < ws.limit and sum(s.get("web", False) for s in ws.active.values()) < 32,
                "Workspace concurrency limit reached.", 409)
        require(not any(s["host"] == uid for s in ws.active.values()), "End your other share first.", 409)
        sid, token = secrets.token_hex(12), secrets.token_urlsafe(32)
        ws.active[sid] = dict(web=True, host=uid, viewer=0, publisher=key, state="waiting",
                              invite=digest(token), until=now+300, heartbeat=now+16,
                              flags=0, screens=1, preapproved=False, lan=False,
                              allow=0, input=[], inseq=0, clip=None, clipseq=0,
                              sound=[], sndseq=0, listen="", listening=0,
                              down=None, up=None, bytes=0, files=0)
        ws.log(uid, "browser invitation", sid)
        return dict(id=sid, token=token)
    sid = body.get("id")
    s = ws.active.get(sid) if isinstance(sid, str) else None
    require(s and s.get("web") and s["publisher"] == key, "Browser session ended.", 410)
    throttle(s, action, now)
    if action == "web-approve":
        require(s["state"] == "claimed" and body.get("code") == s["code"], "Compare the new code first.")
        minutes = min(30, rules["duration"], rules["idle"] or 30)
        s.update(state="approved", until=now+minutes*60, seq=0)
        ws.db.execute("INSERT INTO usage VALUES (?,?,?,?,?,?,?)", (sid,uid,0,now,now,0,1))
        ws.log(uid, "browser approved", sid)
    elif action == "web-frame":
        seq, frame = body.get("seq"), body.get("frame")
        require(s["state"] == "approved" and type(seq) is int and seq == s["seq"]+1, "Unexpected frame.",409)
        require(isinstance(frame,str) and 40 <= len(frame) <= 393216, "Invalid image size.",400)
        try:
            raw = base64.b64decode(frame, validate=True)
        except ValueError:
            raw = b""
        require(len(raw) > 28, "Invalid image.",400)
        s.update(frame=frame, seq=seq)
    elif action != "web-poll":
        require(action in HOST, "Unknown browser action.", 404)
        require(s["state"] == "approved", "Approve the guest first.", 409)
        if action == "web-allow":
            mask = 0
            for name, bit in GRANTS:
                require(type(body.get(name)) is bool, "Invalid permission.", 400)
                mask |= bit if body[name] else 0
            # Taking a grant back always works. Adding one needs the policy and role.
            require(not mask & ~s["allow"] & ~permitted, "The workspace policy does not allow this permission.")
            mask &= permitted
            if mask != s["allow"]:
                withdraw(s, s["allow"] & ~mask)
                s["allow"] = mask
                ws.db.execute("UPDATE usage SET flags=flags|? WHERE sid=?", (mask, sid))
                ws.log(uid, "browser permissions",
                       " · ".join([sid] + [f"{name} {'on' if mask & bit else 'off'}" for name, bit in GRANTS]))
        elif action == "web-sound":
            require(s["allow"] & SOUND, "Sound is not allowed.")
            seq = integer(body, "seq", 1, 2**31-1)
            require(seq > s["sndseq"], "Sound already received.", 409)
            s["sound"] = (s["sound"] + [(seq, sealed(body, "data", 12288))])[-SOUNDS:]
            s["sndseq"] = seq
        elif action == "web-clip":
            require(s["allow"] & CONTROL and permitted & CLIPBOARD, "Copied text is not allowed.")
            seq = integer(body, "seq", 1, 2**31-1)
            require(seq > s["clipseq"], "Copied text already received.", 409)
            # Only what was copied last matters.
            s.update(clip=dict(seq=seq, data=sealed(body, "data", 87420)), clipseq=seq)
        else:
            require(s["allow"] & FILES, "Files are not allowed.")
            if action == "web-offer":
                offer(ws, s, "down", body, uid, sid)
            elif action == "web-chunk":
                chunk(s, "down", body)
            else:
                decide(ws, s, "up", body, uid, sid)
    # Static desktops send heartbeats without repeating an encrypted JPEG.
    if s["state"] == "approved" and now != s.get("seen"):
        ws.db.execute("UPDATE usage SET last_seen=? WHERE sid=?", (now,sid))
        s["seen"] = now
    s["heartbeat"] = s["until"] if s["state"]=="claimed" else now+16
    result = dict(state=s["state"], code=s.get("code",""), seconds=s["until"]-now, allow=s["allow"])
    if s["allow"] & FILES:
        result["outgoing"] = progress(s, "down")
    # Guest input and files reach the host with its regular poll.
    if action in ("web-poll", "web-frame"):
        if s["input"]:
            result["input"] = [dict(seq=q, data=d) for q, d in s["input"]]
            s["input"] = []
        if s["allow"] & SOUND:
            result["listen"] = s["listen"] if s["listening"] > now else ""
        if s["allow"] & FILES:
            result["incoming"] = deliver(ws, s, "up", uid, sid)
    return result


def guest(ws, token, action, body, members, rules, now):
    sid = body.get("id")
    s = ws.active.get(sid) if isinstance(sid,str) else None
    require(enabled(ws,rules) and s and s.get("web") and s["host"] in members, "Link expired.",410)
    if action == "web-claim":
        require(s["state"] == "waiting" and hmac.compare_digest(s["invite"],digest(token)), "Link used or invalid.",403)
        bearer = secrets.token_urlsafe(32)
        del s["invite"]
        s.update(state="claimed", heartbeat=now+60, guest=digest(bearer), code=f"{secrets.randbelow(1000000):06d}",
                 until=now+60, watching=now+16)
        ws.log(s["host"], "browser claimed", sid)
        return dict(session=bearer,code=s["code"])
    require(hmac.compare_digest(s.get("guest",""), digest(token)))
    if action == "web-leave":
        ws.remove(sid,s["host"],"browser left")
        return {}
    throttle(s, action, now)
    if action == "web-read":
        heard = body.get("heard")
        require(type(body.get("after")) is int and (heard is None or (type(heard) is int and heard >= 0
                and body.get("codec") in ("opus", "pcm"))), "Invalid browser request.",400)
        s["watching"] = now+16
        result = dict(state=s["state"],seconds=s["until"]-now)
        if s["state"] != "approved":
            return result
        result["allow"] = s["allow"]
        if s["seq"] and s["seq"]>body["after"]:
            result.update(seq=s["seq"],frame=s["frame"])
        if s["allow"] & SOUND:
            # The host captures sound only while someone listens.
            s.update(listen="" if heard is None else body["codec"], listening=0 if heard is None else now+5)
            if heard is not None:
                result["sound"] = [dict(seq=q, data=d) for q, d in s["sound"] if q > heard]
        if s["clip"]:
            result["clip"], s["clip"] = s["clip"], None
        if s["allow"] & FILES:
            result.update(incoming=deliver(ws, s, "down", s["host"], sid), outgoing=progress(s, "up"))
        return result
    require(action in GUEST, "Invalid browser request.", 400)
    require(s["state"] == "approved", "Wait for approval.", 409)
    if action in ("web-input", "web-paste"):
        # Text to paste comes with its key, in the same order as other input.
        text = action == "web-paste"
        require(s["allow"] & CONTROL, "Control is not allowed.")
        require(not text or rules["allow"] & CLIPBOARD, "Copied text is not allowed.")
        seq = integer(body, "seq", 1, 2**31-1)
        require(seq > s["inseq"], "Input already received.", 409)
        require(len(s["input"]) < INPUTS and (not text or sum(len(d) > 3000 for _, d in s["input"]) < QUEUE),
                "Wait for the host.", 429)
        s["input"].append((seq, sealed(body, "data", 87420 if text else 3000)))
        s["inseq"] = seq
    else:
        require(s["allow"] & FILES, "Files are not allowed.")
        if action == "web-upload":
            offer(ws, s, "up", body, s["host"], sid)
        elif action == "web-part":
            chunk(s, "up", body)
        else:
            decide(ws, s, "down", body, s["host"], sid)
    result = dict(state=s["state"], seconds=s["until"]-now, allow=s["allow"])
    if s["allow"] & FILES:
        result["outgoing"] = progress(s, "up")
    return result
