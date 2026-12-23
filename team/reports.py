"""Run separately from the workspace. Requires read-only access to its database."""
import argparse
import datetime as dt
import hashlib
import hmac
import json
import os
from pathlib import Path
import sqlite3
import tempfile
import time
from urllib.request import Request

if __package__:
    from .identity import https, opened
else:
    from identity import https, opened


def atomic(path, value):
    temp = None
    try:
        with tempfile.NamedTemporaryFile("w",dir=path.parent,encoding="utf-8",delete=False) as f:
            temp = Path(f.name)
            json.dump(value,f,indent=2)
            f.flush()
            os.fsync(f.fileno())
        temp.replace(path)
    finally:
        if temp:
            temp.unlink(missing_ok=True)


def snapshot(db, now, days):
    since = now-days*86400
    devices = []
    for row in db.execute("SELECT id,owner,platform,version,seen,health FROM devices ORDER BY id"):
        item = dict(row)
        health = json.loads(item.pop("health") or "{}")
        item["stale"] = item["seen"]<=now-150
        item["alerts"] = (["stale"] if item["stale"] else []) + (["low disk space"] if health.get("lowSpace") else [])
        devices.append(item)
    return dict(until=now,since=since,workspace=db.execute("SELECT title FROM settings WHERE id=1").fetchone()[0],
        usage=[dict(r) for r in db.execute("""SELECT host,COUNT(*) AS approvals,COUNT(DISTINCT viewer) AS viewers,
               SUM(MAX(0,last_seen-approved)) AS seconds,MAX(displays) AS peak_displays FROM usage
               WHERE approved>=? GROUP BY host""",(since,))],
        support=[dict(r) for r in db.execute("""SELECT COALESCE(c.priority,'Normal') AS priority,
               COUNT(*) AS opened,SUM(r.closed) AS closed,AVG(NULLIF(c.rating,0)) AS mean_rating,
               AVG(CASE WHEN c.responded>0 THEN c.responded-r.at END) AS first_response_seconds
               FROM requests r LEFT JOIN case_info c ON c.id=r.id WHERE r.at>=? GROUP BY priority""",(since,))],
        devices=devices,
        events=[dict(r) for r in db.execute("""SELECT action,COUNT(*) AS total FROM events
               WHERE at>=? GROUP BY action ORDER BY total DESC""",(since,))])


def export(db, folder, now, days, keep):
    day = dt.datetime.fromtimestamp(now,dt.timezone.utc).date()
    path = folder/("flux-report-"+day.isoformat()+".json")
    atomic(path,snapshot(db,now,days))
    if keep:
        for old in folder.glob("flux-report-????-??-??.json"):
            try:
                stamp = dt.date.fromisoformat(old.stem[12:])
            except ValueError:
                continue
            if (day-stamp).days>=keep and old.is_file() and not old.is_symlink():
                old.unlink()
    return path


def deliver(request):
    with opened(request, 5, 10) as response:
        if not 200<=response.status<300:
            raise ValueError("Delivery failed")


def forward(db, folder, now, env, send=deliver):
    url, secret = env.get("FLUX_WEBHOOK",""),env.get("FLUX_WEBHOOK_SECRET","")
    if not https(url) or len(secret)<32:
        raise ValueError("Set an HTTPS webhook and an independent 32+ character signing secret.")
    cursor = folder/("cursor-"+hashlib.sha256(url.encode()).hexdigest()[:16]+".json")
    last = json.loads(cursor.read_text(encoding="utf-8")) if cursor.exists() else 0
    batch = [dict(r) for r in db.execute("SELECT id,at,actor,action,detail FROM events WHERE id>? ORDER BY id LIMIT 100",(last,))]
    if not batch:
        return 0
    payload = json.dumps({"events":batch},separators=(",",":")).encode()
    signature = hmac.new(secret.encode(),str(now).encode()+b"."+payload,"sha256").hexdigest()
    request = Request(url,payload,{"Content-Type":"application/json","X-Flux-Time":str(now),
                                  "X-Flux-Signature":"sha256="+signature})
    send(request)
    atomic(cursor,batch[-1]["id"])
    return len(batch)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--db",required=True,type=Path)
    parser.add_argument("--out",required=True,type=Path)
    parser.add_argument("--days",type=int,default=30)
    parser.add_argument("--keep",type=int,default=0,help="Delete older daily exports after N days, 0 keeps all.")
    parser.add_argument("--webhook",action="store_true",help="Dispatch audit events to the configured receiver.")
    parser.add_argument("--watch",action="store_true",help="Refresh reports daily and dispatch every 30 seconds.")
    args = parser.parse_args()
    if not (1<=args.days<=365 and 0<=args.keep<=3650):
        parser.error("Invalid report window or retention.")
    args.out.mkdir(mode=0o700,parents=True,exist_ok=True)
    db = sqlite3.connect(args.db.resolve().as_uri()+"?mode=ro",uri=True)
    db.row_factory=sqlite3.Row
    day = None
    while True:
        now = int(time.time())
        if day != now//86400:
            print(export(db,args.out,now,args.days,args.keep),flush=True)
            day=now//86400
        if args.webhook:
            try:
                while forward(db,args.out,int(time.time()),os.environ)==100:
                    pass
            except OSError:
                if not args.watch:
                    raise
                print("Webhook unavailable. Retrying from the last acknowledged event.",flush=True)
        if not args.watch:
            break
        time.sleep(30)
    db.close()


if __name__ == "__main__":
    main()
