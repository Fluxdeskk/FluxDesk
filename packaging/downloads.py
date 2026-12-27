"""Show how often the release packages were downloaded, or add today's counts to a CSV history.

GitHub counts each release file and keeps only the running total, so growth
needs a regular record: .github/workflows/downloads.yml keeps it in
packaging/downloads.csv, once a week. The counts are public and cover
downloads, not people. Bots, repeated downloads and in-app updates are among
them.
"""
import argparse
import csv
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
from urllib.request import Request, urlopen

REPOSITORY = "Fluxdeskk/FluxDesk"
FIELDS = ("date","release","file","system","downloads")
# Checksums, manifests and sources come along with a package or are fetched by tools.
SYSTEMS = (("Windows",re.compile(r"-win(64|-arm64)(-unsigned)?\.(zip|msix|msi|exe)$")),("macOS",re.compile(r"-mac-.*\.(zip|dmg)$")),
           ("Linux",re.compile(r"-linux-.*\.(tar\.gz|flatpak|deb|rpm|AppImage)$")),("Teams server",re.compile(r"-team-server-.*\.zip$")))


def system(name):
    return next((title for title, pattern in SYSTEMS if pattern.search(name)),None)


def releases(repository, token=None, fetch=urlopen):
    """All releases, from GitHub's public API. A token only raises the request limit."""
    found, page = [], 1
    while True:
        headers = {"Accept":"application/vnd.github+json","User-Agent":"download-counts"}
        if token:
            headers["Authorization"] = "Bearer "+token
        with fetch(Request(f"https://api.github.com/repos/{repository}/releases?per_page=100&page={page}",headers=headers),timeout=30) as answer:
            batch = json.load(answer)
        found += batch
        if len(batch)<100:
            return found
        page += 1


def rows(found, date):
    return [{"date":date,"release":release["tag_name"],"file":asset["name"],"system":system(asset["name"]),"downloads":asset["download_count"]}
            for release in found if not release["draft"]
            for asset in release["assets"] if system(asset["name"])]


def record(path, today):
    """Add the rows. A second run on the same day replaces that day's."""
    history = []
    if path.exists():
        with path.open(encoding="utf-8",newline="") as file:
            history = [row for row in csv.DictReader(file) if row["date"]!=today[0]["date"]]
    with path.open("w",encoding="utf-8",newline="") as file:
        writer = csv.DictWriter(file,FIELDS,lineterminator="\n")
        writer.writeheader()
        writer.writerows(history+today)


def summary(today):
    lines = []
    for release in dict.fromkeys(row["release"] for row in today):
        for title, _ in SYSTEMS:
            count = sum(row["downloads"] for row in today if row["release"]==release and row["system"]==title)
            lines.append(f"{release:<12} {title:<13} {count:>8}")
    return "\n".join([*lines,f"{'Total':<26} {sum(row['downloads'] for row in today):>8}"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repository",default=os.environ.get("GITHUB_REPOSITORY",REPOSITORY))
    parser.add_argument("--record",type=Path,metavar="CSV",help="Add today's counts to this file")
    args = parser.parse_args()
    counts = rows(releases(args.repository,os.environ.get("GITHUB_TOKEN")),datetime.now(timezone.utc).date().isoformat())
    if args.record and counts:
        record(args.record,counts)
    print(summary(counts))
