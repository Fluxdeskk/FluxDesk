"""Vulnerability findings from OSV feeds and advisory lists, and a patch catalogue.

Off unless FLUX_VULNS=1. The operator lists local files or HTTPS URLs in
FLUX_VULN_FEEDS. The background worker reads them outside the workspace lock,
with size and time limits, and matches their advisories against the software
and operating system versions that enrolled devices report to the fleet.
Reports are self-reported, so a finding means "reported as affected", not
proof. Fixes come from the signed job library and reach only devices whose
owners allow maintenance. Mobile device management is out of scope.
"""
import hashlib
import json
import os
import re
import time
from array import array
from bisect import bisect_left
from functools import cmp_to_key
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request

if __package__:
    from .identity import https, opened, require
    from .operations import integer
    from . import fleet, jobs
else:
    from identity import https, opened, require
    from operations import integer
    import fleet
    import jobs

MIB = 1024 * 1024
RANK = {"none": 0, "low": 1, "medium": 2, "high": 3, "critical": 4, "unknown": 3}  # Unknown is never assumed harmless.
NAMED = {"negligible": "low", "low": "low", "moderate": "medium", "medium": "medium", "important": "high",
         "high": "high", "critical": "critical"}
OWNED = ("vulnerability", "outdated")  # Alert kinds this module opens and resolves. See fleet.EXTERNAL.
ADVISORY = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:-]{0,127}")
VERSION = re.compile(r"[0-9A-Za-z][0-9A-Za-z .+~:_()-]{0,63}")
SEMVER = re.compile(r"[vV]?(\d{1,9})(?:\.(\d{1,9}))?(?:\.(\d{1,9}))?(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?"
                    r"(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?")
TOKENS = re.compile(r"\d+|[a-z]+|~")
PRE = {"dev": 0, "snapshot": 0, "alpha": 1, "a": 1, "beta": 2, "b": 2, "pre": 3, "preview": 3, "c": 3, "rc": 3}
EVENTS = ("introduced", "fixed", "last_affected", "limit")
SIMPLE = {"id", "summary", "severity", "score", "aliases", "url", "software", "os", "introduced", "fixed",
          "lastAffected", "versions"}
WEIGHTS = {"AV": {"N": .85, "A": .62, "L": .55, "P": .2}, "AC": {"L": .77, "H": .44}, "UI": {"N": .85, "R": .62},
           "C": {"H": .56, "L": .22, "N": 0}, "I": {"H": .56, "L": .22, "N": 0}, "A": {"H": .56, "L": .22, "N": 0}}
ZERO = ("0",)
# A product name keeps advisories worth up to PRODUCT comparisons per installed program, one per entry and range
# bound, so each lookup stays short. Matching a device, and each background run, stops after WORK comparisons.
PRODUCT, WORK = 50000, 2000000


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS vuln_sources(source TEXT PRIMARY KEY, stamp TEXT DEFAULT '', digest TEXT DEFAULT '',
            fetched INTEGER DEFAULT 0, checked INTEGER DEFAULT 0, due INTEGER DEFAULT 0, advisories INTEGER DEFAULT 0,
            skipped INTEGER DEFAULT 0, error TEXT DEFAULT '', failures INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS vuln_advisories(source TEXT, id TEXT, summary TEXT, severity TEXT, score REAL,
            aliases TEXT, url TEXT, PRIMARY KEY(source, id));
        CREATE TABLE IF NOT EXISTS vuln_products(source TEXT, advisory TEXT, target TEXT, key TEXT, name TEXT, rules TEXT);
        CREATE INDEX IF NOT EXISTS vuln_products_by_source ON vuln_products(source);
        CREATE TABLE IF NOT EXISTS vuln_findings(device INTEGER, advisory TEXT, product TEXT, version TEXT, fixed TEXT,
            severity TEXT, found INTEGER, PRIMARY KEY(device, advisory, product));
        CREATE TABLE IF NOT EXISTS vuln_matched(device INTEGER PRIMARY KEY, generation INTEGER, at INTEGER);
        CREATE TABLE IF NOT EXISTS vuln_state(name TEXT PRIMARY KEY, value TEXT);
    """)
    # Devices whose matching stopped at WORK. Arrived after the first release of this table.
    if "partial" not in {r[1] for r in db.execute("PRAGMA table_info(vuln_matched)")}:
        db.execute("ALTER TABLE vuln_matched ADD COLUMN partial INTEGER DEFAULT 0")


# Versions. SemVer ranges use SemVer precedence when both sides are SemVer. Everything else uses
# dotted comparison: numbers compare numerically, a Debian epoch ("1:") comes first, "~" and words
# such as beta or rc mark pre-releases, and a trailing letter ("1.1.1w", "9.3p1") follows its release.

def version(value):
    """A parsed version for compare(), or None when value holds no version number."""
    if not isinstance(value, str) or not VERSION.fullmatch(value.strip()) or not re.search(r"\d", value):
        return None
    value = value.strip()
    strict = None
    found = SEMVER.fullmatch(value)
    if found:
        pre = found[4]
        strict = (int(found[1]), int(found[2] or 0), int(found[3] or 0),
                  (0, tuple((0, int(p)) if p.isdigit() else (1, p) for p in pre.split("."))) if pre else (1,))
    lower, epoch = value.lower(), 0
    found = re.fullmatch(r"(\d{1,9}):(.+)", lower)
    if found:
        epoch, lower = int(found[1]), found[2]
    if lower[:1] == "v" and lower[1:2].isdigit():
        lower = lower[1:]
    return strict, (epoch, tuple(int(t) if t.isdigit() else t for t in TOKENS.findall(lower)))


def weight(tokens, index):
    if index >= len(tokens):
        return (2, 0)  # A missing part counts as zero, so 14.0 equals 14.
    token = tokens[index]
    if isinstance(token, int):
        return (2, token)
    if token == "~":
        return (0, 0)
    if token in PRE and (len(token) > 1 or (index + 1 < len(tokens) and isinstance(tokens[index + 1], int))):
        return (1, PRE[token])
    return (3, token)


def compare(left, right, scheme="dotted"):
    """-1, 0 or 1 as left is older than, equal to or newer than right."""
    if scheme == "semver" and left[0] and right[0]:
        return (left[0] > right[0]) - (left[0] < right[0])
    (epoch, a), (other, b) = left[1], right[1]
    if epoch != other:
        return -1 if epoch < other else 1
    for index in range(max(len(a), len(b))):
        x, y = weight(a, index), weight(b, index)
        if x != y:
            return -1 if x < y else 1
    return 0


def mark(parsed):
    """A 64-bit hash that two versions share when compare() finds them equal. Listed versions are kept as
    sorted marks, eight bytes each, instead of parsed tuples of a few hundred bytes."""
    epoch, tokens = parsed[1]
    weights = [weight(tokens, index) for index in range(len(tokens))]
    while weights and weights[-1] == (2, 0):
        weights.pop()
    return hash(repr((epoch, weights)))


def span(scheme, events):
    """A range for within(). The order of its events does not depend on the installed version, so it is sorted once."""
    def order(x, y):
        if x[1] is ZERO or y[1] is ZERO:
            return (y[1] is ZERO) - (x[1] is ZERO)
        return compare(x[1], y[1], scheme)
    return (scheme, tuple(parsed for kind, parsed, _ in events if kind == "limit"),
            tuple(sorted((e for e in events if e[0] != "limit"), key=cmp_to_key(order))))


def within(installed, scheme, limits, events):
    """OSV range evaluation of a span(). Returns (affected, the version that fixes it)."""
    if limits and all(compare(installed, limit, scheme) >= 0 for limit in limits):
        return False, ""
    vulnerable, fixed = False, ""
    for kind, parsed, text in events:
        if kind == "introduced":
            if parsed is ZERO or compare(installed, parsed, scheme) >= 0:
                vulnerable, fixed = True, ""
        elif kind == "fixed":
            if compare(installed, parsed, scheme) >= 0:
                vulnerable = False
            elif vulnerable and not fixed:
                fixed = text
        elif kind == "last_affected" and compare(installed, parsed, scheme) > 0:
            vulnerable = False
    return vulnerable, fixed if vulnerable else ""


def covers(installed, marked, spans, listed):
    """Whether an index entry affects an installed version and its mark(). Returns (affected, fixed version)."""
    if listed:
        at = bisect_left(listed, marked)
        if at < len(listed) and listed[at] == marked:
            return True, ""
    for scheme, limits, events in spans:
        hit, fixed = within(installed, scheme, limits, events)
        if hit:
            return True, fixed
    return False, ""


def affected(installed, ranges, versions):
    """covers() for (scheme, events) ranges and parsed versions as a feed lists them."""
    return covers(installed, mark(installed), [span(*r) for r in ranges], sorted(map(mark, versions)))


def key(name):
    return " ".join(name.casefold().split())


def prefixes(name):
    """The name and its leading words, so "Mozilla Firefox (x64 en-US)" matches "Mozilla Firefox"."""
    name = key(name)
    found = {name}
    for index in range(1, len(name)):
        if not name[index].isalnum() and name[index - 1].isalnum():
            found.add(name[:index])
    return found


# Severity from CVSS 3.x vectors or the labels that OSV databases attach.

def cvss3(vector):
    """The CVSS 3.x base score of a vector, or None."""
    if not isinstance(vector, str) or not re.fullmatch(r"CVSS:3\.[01](?:/[A-Z]{1,3}:[A-Z])+", vector):
        return None
    metrics = dict(part.split(":") for part in vector.split("/")[1:])
    try:
        changed = {"U": False, "C": True}[metrics["S"]]
        privileges = {"N": .85, "L": .68 if changed else .62, "H": .5 if changed else .27}[metrics["PR"]]
        base = 1 - (1 - WEIGHTS["C"][metrics["C"]]) * (1 - WEIGHTS["I"][metrics["I"]]) * (1 - WEIGHTS["A"][metrics["A"]])
        exploit = (8.22 * WEIGHTS["AV"][metrics["AV"]] * WEIGHTS["AC"][metrics["AC"]] * privileges
                   * WEIGHTS["UI"][metrics["UI"]])
    except KeyError:
        return None
    impact = 7.52 * (base - 0.029) - 3.25 * (base - 0.02) ** 15 if changed else 6.42 * base
    if impact <= 0:
        return 0.0
    total = min(1.08 * (impact + exploit) if changed else impact + exploit, 10)
    whole = round(total * 100000)  # The CVSS 3.1 round-up, safe from floating point error.
    return whole / 100000 if whole % 10000 == 0 else (whole // 10000 + 1) / 10


def level(score):
    return "none" if score == 0 else "low" if score < 4 else "medium" if score < 7 else "high" if score < 9 else "critical"


def rate(item):
    """Severity label and CVSS 3 score of an OSV entry."""
    scores = [s for s in (cvss3(x.get("score")) for x in item.get("severity") or [] if isinstance(x, dict))
              if s is not None]
    if scores:
        return level(max(scores)), max(scores)
    labels = []
    for holder in [item] + [a for a in item.get("affected") or [] if isinstance(a, dict)]:
        for field in ("database_specific", "ecosystem_specific"):
            info = holder.get(field)
            if isinstance(info, dict) and isinstance(info.get("severity"), str):
                labels.append(NAMED.get(info["severity"].casefold()))
    labels = [label for label in labels if label]
    return (max(labels, key=RANK.get), None) if labels else ("unknown", None)


# Feeds. Malformed advisories are skipped and counted; an unreadable feed keeps the previous import.

class Invalid(ValueError):
    pass


class Problem(ValueError):
    """A feed failure whose message names no URL or path."""


def need(condition):
    if not condition:
        raise Invalid()


def line(value, size):
    need(isinstance(value, str))
    value = " ".join(value.split())
    need(value.isprintable())
    return value[:size]


def product(value):
    need(isinstance(value, str) and 0 < len(value.strip()) <= 200 and value.isprintable())
    return value.strip(), key(value)


def point(kind, value):
    """One OSV range event, checked."""
    need(kind in EVENTS and isinstance(value, str))
    need((kind == "introduced" and value == "0") or (kind == "limit" and value == "*") or version(value))
    return [kind, value]


def osv(item):
    need(isinstance(item, dict))
    if item.get("withdrawn"):
        return None
    ident, details = item.get("id"), item.get("details")
    need(isinstance(ident, str) and ADVISORY.fullmatch(ident))
    first = next((part for part in details.splitlines() if part.strip()), "") if isinstance(details, str) else ""
    aliases = item.get("aliases") or []
    need(isinstance(aliases, list))
    url = next((r["url"] for r in item.get("references") or [] if isinstance(r, dict) and isinstance(r.get("url"), str)
                and len(r["url"]) <= 500 and https(r["url"])), "")
    severity, score = rate(item)
    entries = item.get("affected")
    need(isinstance(entries, list) and 0 < len(entries) <= 200)
    products = []
    for entry in entries:
        need(isinstance(entry, dict) and isinstance(entry.get("package"), dict))
        name, match = product(entry["package"].get("name"))
        ecosystem = entry["package"].get("ecosystem")
        ranges, spans, listed = [], entry.get("ranges") or [], entry.get("versions") or []
        need(isinstance(spans, list) and len(spans) <= 50 and isinstance(listed, list) and len(listed) <= 5000)
        for span in spans:
            need(isinstance(span, dict))
            if span.get("type") == "GIT":
                continue  # Commit ranges cannot be compared with installed version numbers.
            events = span.get("events")
            need(span.get("type") in ("SEMVER", "ECOSYSTEM") and isinstance(events, list) and 0 < len(events) <= 64)
            parsed = []
            for item_event in events:
                need(isinstance(item_event, dict) and len(item_event) == 1)
                parsed.append(point(*next(iter(item_event.items()))))
            need(any(kind == "introduced" for kind, _ in parsed))
            ranges.append(["semver" if span["type"] == "SEMVER" else "dotted", parsed])
        versions = [v for v in listed if version(v)]
        if ranges or versions:
            target = "os" if isinstance(ecosystem, str) and ecosystem.casefold() == "os" else "software"
            products.append(dict(target=target, name=name, key=match, ranges=ranges, versions=versions))
    need(products)
    return dict(id=ident, summary=line(item.get("summary") or first, 300), severity=severity, score=score,
                aliases=[a for a in aliases if isinstance(a, str) and ADVISORY.fullmatch(a)][:20], url=url,
                products=products)


def simple(item):
    need(isinstance(item, dict) and set(item) <= SIMPLE and ("software" in item) != ("os" in item))
    need(isinstance(item.get("id"), str) and ADVISORY.fullmatch(item["id"]))
    name, match = product(item.get("software", item.get("os")))
    events = [point("introduced", item.get("introduced", "0"))]
    events += [point(kind, item[field]) for field, kind in (("fixed", "fixed"), ("lastAffected", "last_affected"))
               if field in item]
    listed = item.get("versions", [])
    need(isinstance(listed, list) and len(listed) <= 5000 and all(version(v) for v in listed))
    need("introduced" in item or len(events) > 1 or listed)
    score = item.get("score")
    need(score is None or (type(score) in (int, float) and 0 <= score <= 10))
    severity = item.get("severity", level(score) if score is not None else "unknown")
    aliases, url = item.get("aliases", []), item.get("url", "")
    need(severity in RANK and isinstance(aliases, list) and len(aliases) <= 20
         and all(isinstance(a, str) and ADVISORY.fullmatch(a) for a in aliases))
    need(url == "" or (isinstance(url, str) and len(url) <= 500 and https(url)))
    ranges = [["dotted", events]] if "introduced" in item or len(events) > 1 else []
    return dict(id=item["id"], summary=line(item.get("summary", ""), 300), severity=severity, score=score,
                aliases=aliases, url=url, products=[dict(target="os" if "os" in item else "software", name=name,
                                                         key=match, ranges=ranges, versions=listed)])


def parse(data):
    """Advisories from OSV JSON (one entry, a list or {"vulns": [...]}) or {"advisories": [...]}.
    Returns the advisories and the number of malformed entries skipped."""
    document = json.loads(data)
    if isinstance(document, dict) and "advisories" in document:
        items, convert = document["advisories"], simple
    elif isinstance(document, dict) and "vulns" in document:
        items, convert = document["vulns"], osv
    else:
        items, convert = (document if isinstance(document, list) else [document]), osv
    if not isinstance(items, list) or len(items) > 20000:
        raise Problem("A feed holds up to 20,000 advisories.")
    found, skipped, products = {}, 0, 0
    for item in items:
        try:
            advisory = convert(item)
        except (Invalid, AttributeError, TypeError):
            skipped += 1
            continue
        if advisory:
            products += len(advisory["products"])
            if products > 200000:
                raise Problem("A feed holds up to 200,000 affected products.")
            found[advisory["id"]] = advisory
    return list(found.values()), skipped


def download(state, source, etag):
    """The body and ETag of an HTTPS feed, or no body when unchanged. Never call with ws.lock held."""
    headers = {"Accept": "application/json", "User-Agent": "FluxDesk-Teams"}
    if etag:
        headers["If-None-Match"] = etag
    deadline = state.clock() + 60
    try:
        with state.open(Request(source, headers=headers), timeout=20) as response:
            length = response.headers.get("Content-Length") or ""
            if length.isdigit() and int(length) > state.limit:
                raise Problem("The feed is larger than FLUX_VULN_MAX_MB.")
            parts, size = [], 0
            # read1 returns what has arrived, so a server that sends a byte at a time still meets the deadline.
            while chunk := response.read1(65536):
                size += len(chunk)
                if size > state.limit:
                    raise Problem("The feed is larger than FLUX_VULN_MAX_MB.")
                if state.clock() > deadline:
                    raise Problem("The feed took longer than 60 seconds.")
                parts.append(chunk)
            tag = response.headers.get("ETag") or ""
            return b"".join(parts), tag if len(tag) <= 200 and tag.isprintable() else ""
    except HTTPError as error:
        error.close()
        if error.code == 304:
            return None, etag
        raise Problem(f"The feed server answered {error.code}.") from None


def read(state, source, stamp):
    """The body of a local feed, or no body when unchanged since stamp."""
    info = os.stat(source)
    current = f"{info.st_mtime_ns}:{info.st_size}"
    if current == stamp:
        return None, stamp
    if info.st_size > state.limit:
        raise Problem("The feed is larger than FLUX_VULN_MAX_MB.")
    with open(source, "rb") as handle:
        data = handle.read(state.limit + 1)
    if len(data) > state.limit:
        raise Problem("The feed is larger than FLUX_VULN_MAX_MB.")
    return data, current


def number(config, name, default, low, high):
    value = config.get(name, str(default))
    require(value.isdigit() and low <= int(value) <= high, f"{name} must be a whole number from {low} to {high}.", 400)
    return int(value)


class Settings:
    def __init__(self, config):
        self.enabled = config.get("FLUX_VULNS", "0") == "1"
        self.sources = [s.strip() for s in config.get("FLUX_VULN_FEEDS", "").split(",") if s.strip()]
        require(len(self.sources) <= 8, "List up to eight feeds in FLUX_VULN_FEEDS.", 400)
        for source in self.sources:
            require(https(source) if "://" in source else os.path.isfile(source),
                    "FLUX_VULN_FEEDS takes HTTPS URLs without a query and readable files.", 400)
        self.hours = number(config, "FLUX_VULN_REFRESH_HOURS", 24, 1, 168)
        self.limit = number(config, "FLUX_VULN_MAX_MB", 32, 1, 256) * MIB
        threshold = config.get("FLUX_VULN_ALERT_SEVERITY", "high")
        require(threshold in ("low", "medium", "high", "critical"),
                "FLUX_VULN_ALERT_SEVERITY is low, medium, high or critical.", 400)
        self.threshold = RANK[threshold]
        self.open, self.clock = lambda request, timeout: opened(request, timeout, 60), time.monotonic
        self.index, self.refreshed = None, 0


def configure(ws, config):
    ws.vulns = Settings(config)


def generation(db):
    row = db.execute("SELECT value FROM vuln_state WHERE name='generation'").fetchone()
    return int(row[0]) if row else 0


def bump(db):
    """Marks every device for matching again after the advisories or the catalogue changed."""
    db.execute("INSERT OR REPLACE INTO vuln_state VALUES ('generation',?)", (str(generation(db) + 1),))


def load_catalog(db):
    row = db.execute("SELECT value FROM vuln_state WHERE name='catalog'").fetchone()
    return json.loads(row[0]) if row else []


def check_catalog(value):
    require(isinstance(value, list) and len(value) <= 500, "Use a list of up to 500 catalogue entries.", 400)
    catalog, seen = [], set()
    for item in value:
        require(isinstance(item, dict) and {"id", "software", "minimum"} <= set(item)
                <= {"id", "software", "minimum", "platforms", "fix", "severity"}, "Invalid catalogue entry.", 400)
        require(isinstance(item["id"], str) and jobs.JOB.fullmatch(item["id"]) and item["id"] not in seen,
                "Give each catalogue entry a unique ID of lowercase letters, digits, dots or hyphens.", 400)
        seen.add(item["id"])
        require(isinstance(item["software"], str) and 0 < len(item["software"].strip()) <= 128
                and item["software"].isprintable(), "Invalid software name.", 400)
        require(isinstance(item["minimum"], str) and version(item["minimum"]), "Use a version number as the minimum.", 400)
        platforms = item.get("platforms", list(jobs.PLATFORMS))
        require(isinstance(platforms, list) and platforms and len(set(map(str, platforms))) == len(platforms)
                and all(p in jobs.PLATFORMS for p in platforms), "Invalid platforms.", 400)
        fix = item.get("fix")
        require(fix is None or (isinstance(fix, str) and jobs.JOB.fullmatch(fix)), "Name a library job as the fix.", 400)
        severity = item.get("severity", "medium")
        require(severity in ("low", "medium", "high", "critical"), "Invalid severity.", 400)
        entry = dict(id=item["id"], software=item["software"].strip(), minimum=item["minimum"].strip(),
                     platforms=[p for p in jobs.PLATFORMS if p in platforms], severity=severity)
        if fix:
            entry["fix"] = fix
        catalog.append(entry)
    return catalog


def stored(ws, current):
    """The advisory products for build(), read a hundred at a time under the lock. Stops when they change."""
    last = 0
    while True:
        with ws.lock:
            if generation(ws.db) != current:
                return
            rows = ws.db.execute("""SELECT p.rowid,p.advisory,p.target,p.key,p.rules,a.severity FROM vuln_products p
                                    JOIN vuln_advisories a ON a.source=p.source AND a.id=p.advisory
                                    WHERE p.rowid>? ORDER BY p.rowid LIMIT 100""", (last,)).fetchall()
        if not rows:
            return
        last = rows[-1][0]
        yield from (tuple(row)[1:] for row in rows)


def bound(scheme, kind, value):
    if kind == "introduced" and value == "0":
        return kind, ZERO, ""
    parsed = version(value)
    # Dotted ranges never use the SemVer part, and only a fixed version is ever shown.
    return kind, parsed and (parsed if scheme == "semver" else (None, parsed[1])), value if kind == "fixed" else ""


def build(rows, catalog, room=64 * MIB):
    """The matching index. Runs without the lock because it parses every version once. An advisory that would
    take its product name past PRODUCT comparisons or the index past room bytes is left out and counted, so a
    feed can neither exhaust memory nor slow a lookup down. Returns (products, patches, (dropped, up to 20 names))."""
    products, dropped, names, used = {}, 0, set(), 0
    for advisory, target, match, rules, severity in rows:
        rules, name = json.loads(rules), (target, match)
        ranges = [(scheme, [(kind, value) for kind, value in events if not (kind == "limit" and value == "*")])
                  for scheme, events in rules["ranges"]]
        bounds = [value for _, events in ranges for _, value in events]
        cost, entries = products.get(name, (0, None))
        # Bytes, estimated high: an entry, a new name, eight per listed version and a parsed version per bound.
        need = 192 + (0 if entries else 256) + 8 * len(rules["versions"]) + sum(256 + 32 * len(v) for v in bounds)
        if cost + 1 + len(bounds) > PRODUCT or used + need > room:
            dropped += 1
            if len(names) < 20:
                names.add(match)
            continue
        spans = []
        for scheme, events in ranges:
            parsed = [bound(scheme, kind, value) for kind, value in events]
            if all(p is not None for _, p, _ in parsed):
                spans.append(span(scheme, parsed))
        listed = sorted({mark(v) for v in map(version, rules["versions"]) if v})
        entries = entries or []
        entries.append((advisory, severity, tuple(spans), array("q", listed) if listed else None))
        products[name], used = (cost + 1 + len(bounds), entries), used + need
    patches = {}
    for entry in catalog:
        patches.setdefault(key(entry["software"]), []).append(dict(entry, parsed=version(entry["minimum"])))
    return products, patches, (dropped, names)


def examine(index, row, software):
    """A device's findings, found without the lock. Lookups that would take the device past WORK comparisons
    are skipped. Returns the findings, the comparisons spent and whether every lookup ran."""
    (products, patches, _), found, platform = index, {}, fleet.family(row["platform"])
    spent, whole = 0, True
    installed = [("software", name, raw) for name, raw in software]
    updates = json.loads(row["updates"]) if row["updates"] else {}
    if updates.get("os"):
        installed.append(("os", updates["os"], updates.get("version")))
    for target, name, raw in installed:
        spent += 1
        parsed = version(raw)
        if not parsed:
            continue
        marked = mark(parsed)
        for match in prefixes(name):
            cost, entries = products.get((target, match), (0, ()))
            if spent + cost > WORK:
                whole = False
                continue
            spent += cost
            for advisory, severity, spans, listed in entries:
                hit, fixed = covers(parsed, marked, spans, listed)
                if hit and len(found) < 2000:
                    found[(advisory, name)] = (raw, fixed, severity)
            for patch in (patches.get(match, ()) if target == "software" else ()):
                spent += 1
                if platform in patch["platforms"] and compare(parsed, patch["parsed"]) < 0 and len(found) < 2000:
                    found[("catalog:" + patch["id"], name)] = (raw, patch["minimum"], patch["severity"])
    return found, spent, whole


def record(db, device, found, now):
    """Replaces a device's findings. Keeps the first-seen time of findings that remain."""
    first = {(a, p): f for a, p, f in db.execute("SELECT advisory,product,found FROM vuln_findings WHERE device=?",
                                                 (device,))}
    db.execute("DELETE FROM vuln_findings WHERE device=?", (device,))
    db.executemany("INSERT INTO vuln_findings VALUES (?,?,?,?,?,?,?)",
                   [(device, a, p, raw, fixed, severity, first.get((a, p), now))
                    for (a, p), (raw, fixed, severity) in found.items()])


def rematch(ws):
    """Matches devices whose reports or advisories changed. Inputs are read and findings written under the lock,
    the comparisons run outside it. A run stops after WORK comparisons and the next one continues."""
    if not ws.vulns.index:
        return
    current, index = ws.vulns.index
    inputs = """SELECT r.device,r.updates,r.software_at,r.updates_at,d.platform FROM fleet_reports r
                JOIN devices d ON d.id=r.device"""
    spent, last = 0, 0
    while spent < WORK:
        with ws.lock:
            row = ws.db.execute(inputs + """ LEFT JOIN vuln_matched m ON m.device=r.device WHERE r.device>? AND
                    (m.device IS NULL OR m.generation IS NOT ? OR m.at<=MAX(r.software_at,r.updates_at))
                    ORDER BY r.device LIMIT 1""", (last, current)).fetchone()
            if not row:
                return
            software = ws.db.execute("SELECT name,version FROM fleet_software WHERE device=?", (row["device"],)).fetchall()
        last = row["device"]
        found, work, whole = examine(index, row, software)
        spent += work
        with ws.lock, ws.db:
            if generation(ws.db) != current:
                return
            # A report that arrived meanwhile makes this result stale. The device stays due for the next run.
            if tuple(ws.db.execute(inputs + " WHERE r.device=?", (last,)).fetchone() or ()) == tuple(row):
                now = int(ws.clock())
                record(ws.db, last, found, now)
                ws.db.execute("INSERT OR REPLACE INTO vuln_matched(device,generation,at,partial) VALUES (?,?,?,?)",
                              (last, current, now, int(not whole)))


def message(kind, rows):
    first = rows[0]
    if kind == "outdated":
        return f"{first['product']} {first['version']} is older than {first['fixed']}"
    ids = [r["advisory"] for r in rows]
    worst = max((r["severity"] for r in rows), key=lambda s: RANK.get(s, 3))
    # The highest fixed version covers every advisory of this program.
    fixed = max((r["fixed"] for r in rows if version(r["fixed"])), default="",
                key=cmp_to_key(lambda a, b: compare(version(a), version(b))))
    return (f"{first['product']} {first['version']}: {', '.join(ids[:3])}" + (f" and {len(ids) - 3} more" if len(ids) > 3
            else "") + f" · {worst}" + (f" · fixed in {fixed}" if fixed else ""))[:300]


def alert(ws, now):
    """One alert per device and program with advisories at or above the alert severity, and one per
    program older than its catalogue minimum. The catalogue is the operator's own list, so it always alerts."""
    db, found = ws.db, {}
    for row in db.execute("SELECT * FROM vuln_findings ORDER BY device,product,advisory"):
        kind = "outdated" if row["advisory"].startswith("catalog:") else "vulnerability"
        if kind == "outdated" or RANK.get(row["severity"], 3) >= ws.vulns.threshold:
            found.setdefault(row["device"], {}).setdefault((kind, row["product"][:128]), []).append(row)
    latest = {}
    for row in db.execute(f"""SELECT * FROM fleet_alerts WHERE id IN (SELECT MAX(id) FROM fleet_alerts
                              WHERE kind IN {OWNED} GROUP BY device,kind,key)"""):
        latest.setdefault(row["device"], {})[(row["kind"], row["key"])] = row
    for device in db.execute("""SELECT d.* FROM devices d JOIN members m ON m.id=d.owner AND m.hash IS NOT NULL
                                AND (m.expires=0 OR m.expires>?)""", (now,)).fetchall():
        conditions = {condition: message(condition[0], rows) for condition, rows in found.get(device["id"], {}).items()}
        if conditions or device["id"] in latest:
            fleet.reconcile(ws, device, conditions, latest.get(device["id"], {}), now)


def forget(db):
    gone = "device NOT IN (SELECT id FROM devices)"
    db.execute(f"DELETE FROM vuln_findings WHERE {gone}")
    db.execute(f"DELETE FROM vuln_matched WHERE {gone}")


def store(ws, source, outcome, now):
    """Records one read of a feed. A failure keeps the previous advisories and backs off."""
    db, hours = ws.db, ws.vulns.hours
    db.execute("INSERT OR IGNORE INTO vuln_sources(source) VALUES (?)", (source,))
    if "error" in outcome:
        failures = db.execute("SELECT failures FROM vuln_sources WHERE source=?", (source,)).fetchone()[0] + 1
        db.execute("UPDATE vuln_sources SET checked=?,due=?,error=?,failures=? WHERE source=?",
                   (now, now + min(hours * 3600, 300 * 2 ** min(failures, 8)), outcome["error"], failures, source))
        return
    # Files are checked on every run, which costs one stat while they are unchanged.
    db.execute("UPDATE vuln_sources SET checked=?,due=?,error='',failures=0,stamp=?,digest=? WHERE source=?",
               (now, now + hours * 3600 if "://" in source else now, outcome["stamp"], outcome["digest"], source))
    if outcome.get("advisories") is None:
        return
    advisories = outcome["advisories"]
    db.execute("DELETE FROM vuln_advisories WHERE source=?", (source,))
    db.execute("DELETE FROM vuln_products WHERE source=?", (source,))
    db.executemany("INSERT INTO vuln_advisories VALUES (?,?,?,?,?,?,?)",
                   [(source, a["id"], a["summary"], a["severity"], a["score"], json.dumps(a["aliases"]), a["url"])
                    for a in advisories])
    db.executemany("INSERT INTO vuln_products VALUES (?,?,?,?,?,?)",
                   [(source, a["id"], p["target"], p["key"], p["name"],
                     json.dumps({"ranges": p["ranges"], "versions": p["versions"]})) for a in advisories for p in a["products"]])
    db.execute("UPDATE vuln_sources SET fetched=?,advisories=?,skipped=? WHERE source=?",
               (now, len(advisories), outcome["skipped"], source))
    bump(db)


def refresh(ws, source, row):
    """Reads one feed outside the lock, then records the result."""
    state = ws.vulns
    try:
        loader = download if "://" in source else read
        data, stamp = loader(state, source, row.get("stamp") or "")
        outcome = dict(stamp=stamp, digest=row.get("digest") or "")
        if data is not None:
            outcome["digest"] = hashlib.sha256(data).hexdigest()
            if outcome["digest"] != row.get("digest"):
                outcome["advisories"], outcome["skipped"] = parse(data)
    except (OSError, ValueError, RecursionError) as exc:
        # Other messages could quote the URL or path, so only their type is kept.
        outcome = dict(error=str(exc) if isinstance(exc, Problem) else "The feed is not valid JSON."
                       if isinstance(exc, ValueError) else f"The feed could not be read ({exc.__class__.__name__}).")
    with ws.lock, ws.db:
        store(ws, source, outcome, int(ws.clock()))


def tick(ws):
    state = ws.vulns
    with ws.lock, ws.db:
        now, db = int(ws.clock()), ws.db
        forget(db)
        if not state.enabled:
            # Turning the feature off removes its findings and resolves its alerts.
            if db.execute("SELECT 1 FROM vuln_findings LIMIT 1").fetchone() or db.execute(
                    f"SELECT 1 FROM fleet_alerts WHERE kind IN {OWNED} AND resolved=0 LIMIT 1").fetchone():
                db.execute("DELETE FROM vuln_findings")
                db.execute("DELETE FROM vuln_matched")
                if ws.fleet.alerts:
                    alert(ws, now)
            return
        known = {r["source"]: dict(r) for r in db.execute("SELECT * FROM vuln_sources")}
        for source in set(known) - set(state.sources):
            for table in ("vuln_sources", "vuln_advisories", "vuln_products"):
                db.execute(f"DELETE FROM {table} WHERE source=?", (source,))
            bump(db)
        due = [s for s in state.sources if known.get(s, {}).get("due", 0) <= now]
    for source in due[:4]:
        refresh(ws, source, known.get(source, {}))
    with ws.lock:
        current, catalog = generation(ws.db), load_catalog(ws.db)
    if not state.index or state.index[0] != current:
        # The index may take twice the size of one feed, which bounds memory even for a hostile feed.
        index = build(stored(ws, current), catalog, 2 * state.limit)
        with ws.lock:
            if generation(ws.db) == current:
                state.index = (current, index)
    rematch(ws)
    if ws.fleet.alerts:
        with ws.lock, ws.db:
            alert(ws, int(ws.clock()))


def event(ws, kind, data):
    if (kind == "device" and data["action"] == "forget") or (kind == "member" and data["action"] == "revoke"):
        forget(ws.db)


def active(ctx):
    require(ctx.ws.vulns.enabled, "Vulnerability reporting is off on this workspace.", 404)
    return ctx.ws.vulns


def describe(source):
    # Paths and URL paths can carry names or access tokens, so only the host or file name is shown.
    return "https://" + (urlsplit(source).hostname or "") if "://" in source else os.path.basename(source)


def status_action(ctx):
    state = active(ctx)
    ctx.require_admin()
    rows = {r["source"]: dict(r) for r in ctx.db.execute("SELECT * FROM vuln_sources")}
    sources = []
    for source in state.sources:
        row = rows.get(source, {})
        sources.append(dict(source=describe(source), kind="url" if "://" in source else "file",
                            advisories=row.get("advisories", 0), skipped=row.get("skipped", 0),
                            fetched=row.get("fetched", 0), checked=row.get("checked", 0),
                            next=row.get("due", 0) if "://" in source else 0, error=row.get("error") or "",
                            failures=row.get("failures", 0)))
    pending = ctx.db.execute("""SELECT COUNT(*) FROM fleet_reports r LEFT JOIN vuln_matched m ON m.device=r.device
                                WHERE m.device IS NULL OR m.generation IS NOT ?""", (generation(ctx.db),)).fetchone()[0]
    threshold = next(name for name, rank in RANK.items() if rank == state.threshold)
    dropped, names = state.index[1][2] if state.index else (0, ())
    incomplete = ctx.db.execute("SELECT COUNT(*) FROM vuln_matched WHERE partial=1").fetchone()[0]
    return {"sources": sources, "catalog": len(load_catalog(ctx.db)), "pending": pending, "threshold": threshold,
            "alerts": ctx.ws.fleet.alerts, "jobs": ctx.ws.jobs.enabled, "dropped": dropped,
            "droppedProducts": sorted(names), "incomplete": incomplete}


def findings_action(ctx):
    active(ctx)
    body = ctx.body
    require(set(body) <= {"device", "severity"}, "Invalid filter.", 400)
    least = body.get("severity", "none")
    require(least in RANK, "Invalid severity.", 400)
    where, values = "", []
    if "device" in body:
        where, values = " WHERE f.device=?", [integer(body["device"])]
    catalog = {"catalog:" + e["id"]: e for e in load_catalog(ctx.db)}
    patches = {}
    for entry in catalog.values():
        patches.setdefault(key(entry["software"]), []).append(entry)
    # patch-run reaches devices below a catalogue minimum, so only those findings offer its fix.
    outdated = {tuple(r) for r in ctx.db.execute("SELECT device,advisory FROM vuln_findings WHERE advisory LIKE 'catalog:%'")}
    rows, truncated = [], False
    for row in ctx.db.execute("""SELECT f.*,d.name AS deviceName,d.owner,d.platform FROM vuln_findings f
            JOIN devices d ON d.id=f.device""" + where + """ ORDER BY CASE f.severity WHEN 'critical' THEN 0
            WHEN 'high' THEN 1 WHEN 'unknown' THEN 2 WHEN 'medium' THEN 3 WHEN 'low' THEN 4 ELSE 5 END,
            d.name COLLATE NOCASE,f.device,f.product,f.advisory""", values):
        if not ctx.oversees(row["owner"]) or RANK.get(row["severity"], 3) < RANK[least]:
            continue
        if len(rows) == 1000:
            truncated = True
            break
        platform = fleet.family(row["platform"])
        patch = catalog.get(row["advisory"]) or next((e for name in prefixes(row["product"]) for e in patches.get(name, ())
                                                      if platform in e["platforms"] and e.get("fix")
                                                      and (row["device"], "catalog:" + e["id"]) in outdated), None)
        rows.append(dict(device=row["device"], deviceName=row["deviceName"], owner=row["owner"], product=row["product"],
                         version=row["version"], advisory=row["advisory"], severity=row["severity"],
                         fixed=row["fixed"], found=row["found"], catalog=row["advisory"] in catalog,
                         patch=patch["id"] if patch and patch.get("fix") else None,
                         fix=patch.get("fix") if patch else None))
    ids = sorted({r["advisory"] for r in rows if not r["catalog"]})
    info = {}
    for row in ctx.db.execute("""SELECT id,summary,aliases,url FROM vuln_advisories
                                 WHERE id IN (SELECT value FROM json_each(?))""", (json.dumps(ids),)):
        info.setdefault(row["id"], dict(summary=row["summary"], aliases=json.loads(row["aliases"]), url=row["url"]))
    for row in rows:
        row.update(info.get(row["advisory"], dict(summary="", aliases=[], url="")))
        if row["catalog"]:
            row["summary"] = f"Older than the workspace minimum {row['fixed']}"
    return {"findings": rows, "truncated": truncated}


def refresh_action(ctx):
    state = active(ctx)
    ctx.require_admin(workspace=True)
    require(state.refreshed <= ctx.now - 60, "Wait a minute before refreshing again.", 429)
    state.refreshed = ctx.now
    # The background worker reads the feeds within 30 seconds, outside this request and its lock.
    ctx.db.execute("UPDATE vuln_sources SET due=0")
    ctx.log("vulnerability feeds refreshed", f"{len(state.sources)} feeds")
    return {"feeds": len(state.sources)}


def catalog_action(ctx):
    active(ctx)
    ctx.require_admin()
    if ctx.body:
        require(set(ctx.body) == {"catalog"}, "Send the complete patch catalogue.", 400)
        ctx.require_admin(workspace=True)
        catalog = check_catalog(ctx.body["catalog"])
        ctx.db.execute("INSERT OR REPLACE INTO vuln_state VALUES ('catalog',?)", (json.dumps(catalog),))
        bump(ctx.db)
        ctx.log("patch catalogue", f"{len(catalog)} entries · {sum(1 for e in catalog if 'fix' in e)} with a fix")
    counts = {}
    for advisory, owner in ctx.db.execute("""SELECT f.advisory,d.owner FROM vuln_findings f JOIN devices d
                                             ON d.id=f.device WHERE f.advisory LIKE 'catalog:%'"""):
        if ctx.oversees(owner):
            counts[advisory[8:]] = counts.get(advisory[8:], 0) + 1
    return {"catalog": [dict(e, devices=counts.get(e["id"], 0)) for e in load_catalog(ctx.db)],
            "jobs": ctx.ws.jobs.enabled}


def patch_action(ctx):
    active(ctx)
    ctx.require_admin()
    settings, body = jobs.active(ctx.ws), ctx.body
    require("id" in body and set(body) <= {"id", "devices", "notBefore"}, "Choose a catalogue entry.", 400)
    entry = next((e for e in load_catalog(ctx.db) if e["id"] == body["id"]), None)
    require(entry, "Catalogue entry not found.", 404)
    require(entry.get("fix"), "This catalogue entry has no fix.", 409)
    job = jobs.lookup(settings, entry["fix"])
    require(job and job["type"] != "builtin", "The fix is not in the signed job library.", 404)
    devices = [device for device, owner in ctx.db.execute("""SELECT DISTINCT f.device,d.owner FROM vuln_findings f
            JOIN devices d ON d.id=f.device WHERE f.advisory=? ORDER BY f.device""", ("catalog:" + entry["id"],))
               if ctx.oversees(owner)]
    if "devices" in body:
        chosen = body["devices"]
        require(isinstance(chosen, list) and 0 < len(chosen) <= 500 and all(type(i) is int for i in chosen)
                and set(chosen) <= set(devices), "Choose devices that need this patch.", 400)
        devices = [device for device in devices if device in set(chosen)]
    require(devices, "No device you oversee needs this patch.", 409)
    start = max(ctx.now, integer(body.get("notBefore", ctx.now), 0, ctx.now + 30 * 86400))
    result = jobs.queue(ctx, job, {}, jobs.targets(ctx, {"devices": devices[:500]}), start)
    ctx.log("patch queued", f"{entry['id']} · {job['id']} · batch {result['batch']}")
    return dict(result, patch=entry["id"], fix=job["id"])


def directory(ctx):
    state = ctx.ws.vulns
    return {"enabled": True, "feeds": len(state.sources)} if state.enabled else {}


ACTIONS = {"vuln-status": status_action, "vuln-findings": findings_action, "vuln-refresh": refresh_action,
           "patch-catalog": catalog_action, "patch-run": patch_action}
LIMITS = {"patch-catalog": 262144}
