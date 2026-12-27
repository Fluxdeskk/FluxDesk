"""Complete macdeployqt's bundle with non-system dylibs and check native slices."""
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys


def run(*args):
    return subprocess.check_output(args, text=True)


def bundle(app, arch):
    contents = app.resolve() / "Contents"
    frameworks = contents / "Frameworks"
    plist = contents / "Info.plist"
    info = plistlib.loads(plist.read_bytes())
    # A branded bundle (packaging/brand.py) names its own program.
    main = contents / "MacOS" / info.get("CFBundleExecutable", "FluxDesk")
    minimum = info["LSMinimumSystemVersion"]
    pending = [main, *contents.rglob("*.dylib"), *contents.glob("Library/SystemExtensions/*/Contents/MacOS/*")]
    for framework in frameworks.glob("*.framework"):
        # macdeployqt may install only the versioned binary, without the
        # development symlink in the top-level framework directory.
        binaries = list(framework.glob("Versions/*/" + framework.stem))
        pending.extend(binaries or [framework / framework.stem])
    seen = set()
    while pending:
        binary = pending.pop().resolve(strict=True)
        if binary in seen:
            continue
        if not binary.is_relative_to(contents):
            raise ValueError(f"External bundle symlink: {binary}")
        seen.add(binary)
        run("lipo", binary, "-verify_arch", arch)
        commands = run("otool", "-arch", arch, "-l", binary)
        # A newer Homebrew bottle may require a newer OS than the app itself.
        for version in re.findall(r"(?:\bminos |cmd LC_VERSION_MIN_MACOSX\s+cmdsize \d+\s+version )([\d.]+)", commands):
            if tuple(map(int, version.split("."))) > tuple(map(int, minimum.split("."))):
                minimum = version
        edits = []
        for path in re.findall(r"cmd LC_RPATH\s+cmdsize \d+\s+path (.+) \(offset", commands):
            if path.startswith("/") and not path.startswith(("/usr/lib/", "/System/Library/")):
                edits.extend(["-delete_rpath", path])
            elif path.startswith("@loader_path/") and not (binary.parent / path.split("/", 1)[1]).is_dir():
                # FreeRDP keeps @loader_path/../lib from its install prefix.
                edits.extend(["-delete_rpath", path])
        deps = run("otool", "-arch", arch, "-L", binary).splitlines()[1:]
        if "cmd LC_ID_DYLIB" in commands:
            deps = deps[1:]
            if binary.suffix == ".dylib" and binary.parent == frameworks:
                edits.extend(["-id", "@rpath/" + binary.name])
        for line in deps:
            dep = line.strip().split(" (compatibility version")[0]
            if dep.startswith(("/usr/lib/", "/System/Library/")):
                continue
            if dep.startswith("@rpath/"):
                target = frameworks / dep.removeprefix("@rpath/")
            elif dep.startswith(("@loader_path/", "@executable_path/")):
                base = binary.parent if dep.startswith("@loader_path/") else main.parent
                target = base / dep.split("/", 1)[1]
            elif dep.startswith("/") and dep.endswith(".dylib"):
                target = frameworks / Path(dep).name
                if not target.exists():
                    shutil.copyfile(dep, target)
                    target.chmod(0o755)
                edits.extend(["-change", dep, "@rpath/" + target.name])
            else:
                raise ValueError(f"Unexpected dependency of {binary}: {dep}")
            pending.append(target)
        if edits:
            binary.chmod(binary.stat().st_mode | 0o200)
            run("install_name_tool", *edits, binary)
    # A bundled third-party library must travel with its license notice.
    if any(frameworks.glob("libfreerdp*.dylib")) and not (contents / "Resources/licenses/FreeRDP.txt").is_file():
        raise ValueError("FreeRDP is bundled without licenses/FreeRDP.txt")
    info["LSMinimumSystemVersion"] = minimum
    plist.write_bytes(plistlib.dumps(info))
    print(f"Verified {len(seen)} native files for {arch}. Minimum macOS {minimum}.")


if __name__ == "__main__":
    bundle(Path(sys.argv[1]), sys.argv[2])
