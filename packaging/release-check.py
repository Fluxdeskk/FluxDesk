"""Check the files of a release against packaging/release-packages.json.

    python3 packaging/release-check.py <folder> --version 1.1.0 [--signed]

Every package must be there under its name, listed in SHA256SUMS.txt with the
right checksum, and nothing may be there that the format does not know. Installers
count as much as the other packages. The app and the website find a package only by its name.
With --signed, as for the releases of FluxDesk itself, the list of checksums must be
signed and the Mac apps notarized, because the release notes say so.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

FORMAT = Path(__file__).with_name("release-packages.json")


def check(folder, version, form=None, signed=False):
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
    files = [*form["packages"].items(), *((key if key.count("-") > 2 else key+"-setup", [name]) for key, name in form.get("installers", {}).items()),
             *((key, [name]) for key, name in form.get("phones", {}).items())]
    for key, names in files:
        names = [name.replace("{version}", version) for name in names]
        known.update(names)
        found = [name for name in names if name in present]
        if len(found) != 1:
            problems.append(f"{key}: expected {' or '.join(names)}, found {' and '.join(found) or 'nothing'}")
            continue
        chosen[key] = found[0]
        if signed and key.startswith("macos") and "-notarized." not in found[0]:
            problems.append(f"{key}: {found[0]} is not notarized")
        with (folder / found[0]).open("rb") as stream:
            digest = hashlib.sha256()
            for block in iter(lambda: stream.read(1 << 20), b""):
                digest.update(block)
        if sums.get(found[0]) != digest.hexdigest():
            problems.append(f"{key}: SHA256SUMS.txt has {'another' if found[0] in sums else 'no'} checksum for {found[0]}")
    if signed and not re.match(rb"-----BEGIN PGP SIGNATURE-----", (folder / "SHA256SUMS.txt.asc").read_bytes() if "SHA256SUMS.txt.asc" in present else b""):
        problems.append("SHA256SUMS.txt.asc: expected a signature of the checksums, found nothing")
    known.update(name.replace("{version}", version) for name in form["others"])
    for name in sorted(present - known):
        if name.removesuffix(".sha256").removesuffix(".asc") not in known: # A checksum or a signature.
            problems.append(f"{name} is not part of the release format")
    return problems, chosen


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--signed", action="store_true")
    args = parser.parse_args()
    try:
        problems, chosen = check(args.folder, args.version, signed=args.signed)
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
    for problem in problems:
        print(problem)
    if problems:
        parser.exit(1, f"{len(problems)} problem(s). Do not publish this release.\n")
    print(f"All {len(chosen)} packages, installers and phone apps of {args.version} are there under their names, with matching checksums.")
