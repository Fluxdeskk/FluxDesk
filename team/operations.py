"""Ticket conversations and explicitly enrolled, self-reported devices."""
import json
import re
import socket
from collections import Counter
from math import log
if __package__:
    from .identity import Error, require
else:
    from identity import Error, require


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS case_info(id INTEGER PRIMARY KEY, priority TEXT, appointment INTEGER,
            responded INTEGER DEFAULT 0, resolved INTEGER DEFAULT 0, rating INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS replies(id INTEGER PRIMARY KEY, ticket INTEGER, author INTEGER,
            stamp INTEGER, message TEXT);
        CREATE INDEX IF NOT EXISTS replies_ticket ON replies(ticket,id);
        CREATE TABLE IF NOT EXISTS contact_messages(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER,
            author INTEGER, stamp INTEGER, message TEXT);
        CREATE INDEX IF NOT EXISTS contacts_by_author ON contact_messages(author,stamp);
        CREATE INDEX IF NOT EXISTS contacts_by_pair ON contact_messages(a,b,id);
        CREATE TABLE IF NOT EXISTS bookings(ticket INTEGER, stamp INTEGER, PRIMARY KEY(ticket,stamp));
        CREATE INDEX IF NOT EXISTS bookings_by_time ON bookings(stamp,ticket);
        CREATE INDEX IF NOT EXISTS cases_by_status ON requests(closed,id);
        CREATE INDEX IF NOT EXISTS cases_by_author ON requests(author,closed,id);
        INSERT OR IGNORE INTO bookings SELECT id,appointment FROM case_info WHERE appointment>0;
        CREATE TABLE IF NOT EXISTS devices(id INTEGER PRIMARY KEY, owner INTEGER, installation TEXT,
            name TEXT, platform TEXT, arch TEXT, version TEXT, cores INTEGER, screens INTEGER, seen INTEGER,
            UNIQUE(owner,installation));
    """)
    if "health" not in {r[1] for r in db.execute("PRAGMA table_info(devices)")}:
        db.execute("ALTER TABLE devices ADD COLUMN health TEXT")


def wake_config(encoded):
    targets = json.loads(encoded)
    require(isinstance(targets,dict) and len(targets)<=100,"Invalid wake target list.")
    configured = {}
    for name, address in targets.items():
        require(text(name)==name and isinstance(address,str) and re.fullmatch(r"[0-9a-fA-F]{12}",address),
                "Use a device alias and a 12-digit hardware address.")
        mac = bytes.fromhex(address)
        require(any(mac) and not mac[0]&1, "Use a unicast hardware address.")
        configured[name]=mac
    return configured


def broadcast(packet):
    with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as sock:
        sock.settimeout(1)
        sock.setsockopt(socket.SOL_SOCKET,socket.SO_BROADCAST,1)
        return sock.sendto(packet,("255.255.255.255",9))


def wake(ws, uid, body, now):
    # Only the server operator chooses the hardware addresses. The client
    # cannot choose a destination address, port, or the packet contents.
    name = text(body.get("target"))
    require(name in ws.wake_targets,"Unknown wake target.",404)
    require(ws.woken.get(name,0)<=now-60, "Wait one minute before trying again.",429)
    packet=bytes([255])*6+ws.wake_targets[name]*16
    # Audit the request and claim the minute in this transaction. The packet leaves
    # once it has committed and released the workspace lock, like any network I/O.
    ws.log(uid,"wake requested",name)
    ws.woken[name]=now
    def send():
        try:
            failure=None if broadcast(packet)==len(packet) else "Wake packet failed."
        except OSError:
            failure="Cannot send a wake packet on the server network."
        if not failure:
            return {"sent":True}
        with ws.lock, ws.db:
            # Nothing left the server, so another attempt need not wait a minute.
            if ws.woken.get(name)==now:
                del ws.woken[name]
            ws.log(uid,"wake failed",name)
        raise Error(failure,503)
    return send


def messages(ws, uid, action, body, members, now):
    other=integer(body.get("member"))
    require(other in members and uid!=other and ws.visible(members[uid],members[other]),"Contact unavailable.")
    require(members[uid]["allow"] & members[other]["allow"] & 1, "Chat is disabled for this contact.")
    a,b=sorted((uid,other))
    db=ws.db
    if action=="message":
        message=text(body.get("message"),500)
        recent=db.execute("SELECT COUNT(*) FROM contact_messages WHERE author=? AND stamp>?",(uid,now-60)).fetchone()[0]
        require(recent<30,"Message limit reached. Wait one minute.",429)
        db.execute("INSERT INTO contact_messages(a,b,author,stamp,message) VALUES (?,?,?,?,?)",(a,b,uid,now,message))
        db.execute("""DELETE FROM contact_messages WHERE a=? AND b=? AND id NOT IN
            (SELECT id FROM contact_messages WHERE a=? AND b=? ORDER BY id DESC LIMIT 100)""",(a,b,a,b))
        ws.log(uid,"message sent",str(other))
    return {"messages":[dict(r) for r in db.execute("""SELECT author,stamp,message FROM contact_messages
            WHERE a=? AND b=? ORDER BY id""",(a,b))]}


def integer(value, minimum=1, maximum=2147483647):
    require(type(value) is int and minimum<=value<=maximum, "Invalid number.", 400)
    return value


def text(value, size=48):
    require(isinstance(value,str) and 1<=len(value.strip())<=size and value.isprintable(),
            "Use a short single line of text.",400)
    return value.strip()


TARGETS = {"Urgent":900,"High":3600,"Normal":14400,"Low":86400}
CASES = """SELECT r.*,COALESCE(c.priority,'Normal') AS priority,COALESCE(c.appointment,0) AS appointment,
    COALESCE(c.responded,0) AS responded,COALESCE(c.resolved,0) AS resolved,COALESCE(c.rating,0) AS rating,
    (SELECT group_concat(stamp) FROM (SELECT stamp FROM bookings WHERE ticket=r.id ORDER BY stamp)) AS bookings
    FROM requests r LEFT JOIN case_info c ON c.id=r.id"""


def supervises(ws, members, uid, other):
    """An owner or workspace administrator sees everyone. A department
    administrator sees the members of that department."""
    me = members[uid]
    return not me.get("scope") or (other in members and ws.oversees(me, members[other]))


def cases(db, admin, uid, closed, now, scope=None):
    if admin and scope is not None:
        # Department administrators see their members' requests and their own assignments.
        where = " WHERE r.closed=? AND (r.author IN (SELECT value FROM json_each(?)) OR r.assigned=?)"
        args = (closed, json.dumps(scope), uid)
    else:
        where = " WHERE r.closed=?" if admin else " WHERE r.author=? AND r.closed=?"
        args = (closed,) if admin else (uid,closed)
    # The (ticket, stamp) key supplies up to 12 ordered integer timestamps
    # per visible case. Keep the page limit on cases and return just one
    # SQLite row per ticket, including those with no appointments.
    page = CASES + where + " ORDER BY r.id DESC LIMIT 100"
    rows = []
    for row in db.execute(page, args):
        item = dict(row)
        item["bookings"] = [int(t) for t in item["bookings"].split(",")] if item["bookings"] else []
        item["due"] = item["at"]+TARGETS[item["priority"]]
        if item["bookings"]:
            item["appointment"]=next((t for t in item["bookings"] if t+1800>now),item["bookings"][-1])
        item["overdue"] = not (item["responded"] or closed) and now>=item["due"]
        rows.append(item)
    return rows


def highlights(replies):
    # Extract, never rewrite. Keep the initial report and latest update,
    # choosing two additional non-redundant messages from longer discussions.
    if len(replies)<=4:
        return replies
    terms = [set(re.findall(r"\w{3,}",r["message"].casefold())) for r in replies]
    freq = Counter(word for tokens in terms for word in tokens)
    picked = {0,len(replies)-1}
    while len(picked)<4:
        used = set().union(*(terms[i] for i in picked))
        def score(i):
            words = terms[i]-used
            return sum(log((1+len(replies))/freq[w]) for w in sorted(words))/(1+len(terms[i]))**0.5
        best = max((i for i in range(len(replies)) if i not in picked),key=score)
        if score(best)<=0:
            break
        picked.add(best)
    return [replies[i] for i in sorted(picked)]


def ticket(ws, action, body, now, uid, members, admin):
    db = ws.db
    if action == "request":
        subject = text(body.get("subject"))
        priority = body.get("priority","Normal")
        require(isinstance(priority,str) and priority in TARGETS, "Invalid priority.",400)
        count = db.execute("SELECT COUNT(*) FROM requests WHERE author=? AND closed=0", (uid,)).fetchone()[0]
        require(ws.support_allowed(members[uid]),"Support is unavailable for this group.")
        require(count < ws.case_limit, "Close an open request first.",409)
        assigned = None
        if ws.automatic:
            # Prefer administrators responsible for the requester's department.
            candidates = [n for n,m in members.items() if n!=uid and m["role"] in ("owner","admin")
                          and ws.oversees(m, members[uid])]
            workload = dict(db.execute("SELECT assigned,COUNT(*) FROM requests WHERE closed=0 GROUP BY assigned"))
            if candidates:
                assigned = min(candidates,key=lambda n:(workload.get(n,0),n))
        rid = db.execute("INSERT INTO requests(at,author,subject,assigned) VALUES (?,?,?,?)",
                         (now,uid,subject,assigned)).lastrowid
        db.execute("INSERT INTO case_info(id,priority,appointment) VALUES (?,?,0)",(rid,priority))
        ws.log(uid,action,f"{rid} · {priority} · assigned {assigned or 0}")
        ws.emit("ticket",action=action,id=rid,actor=uid,author=uid,assigned=assigned)
        return {"id":rid}
    rid = integer(body.get("id"))
    row = db.execute("SELECT * FROM requests WHERE id=?",(rid,)).fetchone()
    require(row and (row["author"]==uid or (admin and (row["assigned"]==uid or
                                                       supervises(ws,members,uid,row["author"])))))
    if action == "conversation":
        # A public requester has no membership. Their replies carry author 0.
        replies = [dict(r) for r in db.execute("""SELECT COALESCE(m.name,'Requester') AS name,stamp,message
            FROM replies r LEFT JOIN members m ON m.id=r.author WHERE ticket=? ORDER BY r.id DESC LIMIT 100""",(rid,))][::-1]
        return {"replies":replies,"highlights":highlights(replies)}
    db.execute("INSERT OR IGNORE INTO case_info(id,priority,appointment) VALUES (?,'Normal',0)",(rid,))
    detail = str(rid)
    if action == "survey":
        require(row["closed"] and uid==row["author"])
        rating = integer(body.get("rating"),1,5)
        require(db.execute("UPDATE case_info SET rating=? WHERE id=? AND rating=0",(rating,rid)).rowcount,
                "Already rated.",409)
        detail += f" · {rating}/5"
    else:
        require(not row["closed"],"Request closed.",409)
        if action in ("take","assign"):
            require(admin)
            if action=="take":
                require(not row["assigned"] or row["assigned"] not in members, "Already taken.",409)
                who = uid
            else:
                who = integer(body.get("member"))
                require(who in members and members[who]["role"] in ("admin","owner"))
            db.execute("UPDATE requests SET assigned=? WHERE id=?", (who,rid))
            db.execute("UPDATE case_info SET appointment=0 WHERE id=?",(rid,))
            db.execute("DELETE FROM bookings WHERE ticket=?",(rid,))
            detail += f" · {who}"
        elif action=="schedule":
            require(admin)
            if "bookings" in body:
                # A calendar edit replaces only the exact series that the
                # administrator reviewed. Do not overwrite a concurrent edit.
                times, previous = body["bookings"], body.get("previous")
                require(set(body)=={"id","bookings","previous"} and isinstance(times,list)
                        and isinstance(previous,list) and 1<=len(times)==len(previous)<=12
                        and all(type(t) is int for t in previous+times),
                        "Expected one to twelve edited appointments.",400)
                current = [t for t, in db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp",(rid,))]
                require(current==previous, "Appointments changed. Export a fresh calendar.",409)
                times = sorted(times)
                require(all(b-a>=1800 for a,b in zip(times,times[1:])), "Appointments overlap.",409)
                stamp = times[0]
            else:
                stamp = integer(body.get("when"),0,now+365*86400)
                weeks=integer(body.get("weeks",1),1,12)
                times=[stamp+i*7*86400 for i in range(weeks)] if stamp else []
            require(not times or row["assigned"] in members, "Assign an active technician first.",409)
            for start in times:
                require(now<start<=now+365*86400, "Choose future times within one year.",400)
                require(not db.execute("""SELECT 1 FROM bookings b JOIN requests r ON b.ticket=r.id
                    WHERE r.closed=0 AND r.id!=? AND b.stamp>? AND b.stamp<?
                    AND (r.assigned IN (?,?) OR (r.author!=0 AND r.author IN (?,?)))""",
                    (rid,start-1800,start+1800,row["assigned"],row["author"],row["assigned"],row["author"])).fetchone(),
                    "This overlaps a 30-minute appointment.",409)
            db.execute("DELETE FROM bookings WHERE ticket=?",(rid,))
            db.executemany("INSERT INTO bookings VALUES (?,?)",[(rid,t) for t in times])
            db.execute("UPDATE case_info SET appointment=? WHERE id=?",(stamp,rid))
            detail += f" · {stamp} · {len(times)} appointments"
        elif action=="reply":
            message = text(body.get("message"),500)
            require(db.execute("SELECT COUNT(*) FROM replies WHERE ticket=?",(rid,)).fetchone()[0]<100,
                    "Conversation limit reached.",409)
            db.execute("INSERT INTO replies(ticket,author,stamp,message) VALUES (?,?,?,?)",(rid,uid,now,message))
            if admin and row["author"]!=uid:
                db.execute("UPDATE case_info SET responded=? WHERE id=? AND responded=0",(now,rid))
        elif action=="close":
            db.execute("UPDATE requests SET closed=1 WHERE id=?", (rid,))
            db.execute("UPDATE case_info SET resolved=? WHERE id=?",(now,rid))
        else:
            require(False,"Unknown ticket action.",404)
    ws.log(uid,action,detail)
    current = db.execute("SELECT author,assigned FROM requests WHERE id=?",(rid,)).fetchone()
    event = dict(action=action,id=rid,actor=uid,author=current["author"],assigned=current["assigned"])
    if action == "reply":
        event["message"] = message
    ws.emit("ticket",**event)
    return {}


def health_report(ws, uid, device, now, info, previous):
    require(isinstance(info,dict) and set(info) == {"kernel","qt","edition","totalMiB","freeMiB"},
            "Invalid health fields.",400)
    total = integer(info["totalMiB"],1,2147483647)
    free = integer(info["freeMiB"],0,total)
    require(info["edition"] in ("Full","Lite"), "Invalid edition.",400)
    health = dict(kernel=text(info["kernel"],64), qt=text(info["qt"],32), edition=info["edition"],
                  totalMiB=total,freeMiB=free,lowSpace=free*10<total,at=now)
    old = json.loads(previous) if previous else {}
    if health["lowSpace"] != old.get("lowSpace",False):
        ws.log(uid,"low disk space" if health["lowSpace"] else "disk space recovered",str(device))
    ws.db.execute("UPDATE devices SET health=? WHERE id=?", (json.dumps(health),device))


def devices(ws, action, body, now, uid, members, admin):
    db=ws.db
    if action=="devices":
        rows=[]
        for row in db.execute("""SELECT id,owner,name,platform,arch,version,cores,screens,seen,health
                FROM devices ORDER BY seen DESC"""):
            if row["owner"] in members and ws.visible(members[uid],members[row["owner"]]):
                item = dict(row, recent=row["seen"]>now-150)
                health = item.pop("health")
                if health and (row["owner"]==uid or (admin and supervises(ws,members,uid,row["owner"]))):
                    item["health"] = json.loads(health)
                rows.append(item)
        return {"devices":rows,"quota":ws.endpoints}
    if action=="forget":
        device=integer(body.get("id"))
        found=db.execute("SELECT owner FROM devices WHERE id=?",(device,)).fetchone()
        require(found and (found["owner"]==uid or (admin and supervises(ws,members,uid,found["owner"]))))
        db.execute("DELETE FROM devices WHERE id=?",(device,))
        ws.log(uid,action,str(device))
        ws.emit("device",action="forget",id=device,owner=found["owner"])
        return {}
    installation=body.get("installation")
    require(isinstance(installation,str) and re.fullmatch(r"[0-9a-f]{32}",installation),
            "Invalid installation.",400)
    found=db.execute("SELECT id,health FROM devices WHERE owner=? AND installation=?",(uid,installation)).fetchone()
    if action=="heartbeat":
        require(found,"Enrollment ended.",410)
        if "health" in body:
            require(found["health"],"Enroll with device health first.",403)
            health_report(ws,uid,found[0],now,body["health"],found["health"])
        db.execute("UPDATE devices SET seen=? WHERE id=?",(now,found[0]))
        return {}
    if not found:
        require(db.execute("SELECT COUNT(*) FROM devices").fetchone()[0]<ws.endpoints,
                "Workspace device limit reached.",409)
        require(db.execute("SELECT COUNT(*) FROM devices WHERE owner=?",(uid,)).fetchone()[0]<20,
                "Remove an old device first.",409)
    values=[text(body.get(k),n) for k,n in (("name",48),("platform",100),("arch",32),("version",32))]
    db.execute("""INSERT INTO devices(owner,installation,name,platform,arch,version,cores,screens,seen)
        VALUES (?,?,?,?,?,?,?,?,?) ON CONFLICT(owner,installation) DO UPDATE SET name=excluded.name,
        platform=excluded.platform,arch=excluded.arch,version=excluded.version,cores=excluded.cores,
        screens=excluded.screens,seen=excluded.seen""",
        (uid,installation,*values,integer(body.get("cores"),0,4096),integer(body.get("screens"),0,256),now))
    device=db.execute("SELECT id FROM devices WHERE owner=? AND installation=?",(uid,installation)).fetchone()[0]
    if "health" in body:
        health_report(ws,uid,device,now,body["health"],found["health"] if found else None)
    else:
        db.execute("UPDATE devices SET health=NULL WHERE id=?", (device,))
    ws.log(uid,"device enrolled",str(device))
    ws.emit("device",action="enrolled",id=device,owner=uid)
    return {"id":device}
