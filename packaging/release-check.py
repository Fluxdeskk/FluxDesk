"""Check the files of a release against packaging/release-packages.json.

    python3 packaging/release-check.py <folder> --version 1.1.0

Every package must be there under its name, listed in SHA256SUMS.txt with the
right checksum, and nothing may be there that the format does not know. The app
and the website find a package only by its name.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

FORMAT = Path(__file__).with_name("release-packages.json")


def check(folder, version, form=None):
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        raise ValueError(f"{version} is not a version such as 1.1.0.")
    form = form or json.loads(FORMAT.read_text(encoding="utf-8"))
    present = {path.name for path in folder.iterdir() if path.is_file()}
    sums = {}
    if "SHA256SUMS.txt" in present:
        for line in (folder / "SHA256SUMS.txt").read_text(encoding="utf-8").splitlines():
            found = re.fullmatch(r"([0-9a-f]{64}) [ *](\S+)", line)
            if found:
                sums[found[2]] = found[1]
    problems, known, chosen = [], set(), {}
    files = [*form["packages"].items(), *((key+"-setup", [name]) for key, name in form.get("installers", {}).items())]
    for key, names in files:
        names = [name.replace("{version}", version) for name in names]
        known.update(names)
        found = [name for name in names if name in present]
        if len(found) != 1:
            problems.append(f"{key}: expected {' or '.join(names)}, found {' and '.join(found) or 'nothing'}")
            continue
        chosen[key] = found[0]
        with (folder / found[0]).open("rb") as stream:
            digest = hashlib.sha256()
            for block in iter(lambda: stream.read(1 << 20), b""):
                digest.update(block)
        if sums.get(found[0]) != digest.hexdigest():
            problems.append(f"{key}: SHA256SUMS.txt has {'another' if found[0] in sums else 'no'} checksum for {found[0]}")
    known.update(name.replace("{version}", version) for name in form["others"])
    for name in sorted(present - known):
        if name.removesuffix(".sha256") not in known:
            problems.append(f"{name} is not part of the release format")
    return problems, chosen


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    try:
        problems, chosen = check(args.folder, args.version)
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    for problem in problems:
        print(problem)
    if problems:
        parser.exit(1, f"{len(problems)} problem(s). Do not publish this release.\n")
    print(f"All {len(chosen)} packages and installers of {args.version} are there under their names, with matching checksums.")
