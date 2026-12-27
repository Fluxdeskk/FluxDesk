"""Complete macdeployqt's bundle with non-system dylibs and check native slices.

    python3 packaging/mac-bundle.py <app> <arch> [<program as it was built> <folder with libraries>...]

With the program that was built, and the folders of OpenSSL and Qt, it also adds the license of each
library that came along. See notices.py."""
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
from notices import Notice, OWN, QT_FFMPEG, lacking, write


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


def origins(program):
    """Where the libraries were that a program was built with, by their file names."""
    found, pending = {}, [str(program)]
    while pending:
        for line in run("otool", "-L", pending.pop()).splitlines()[1:]:
            path = line.strip().split(" (compatibility version")[0]
            if path.startswith("/") and not path.startswith(("/usr/lib/", "/System/Library/")) and Path(path).name not in found:
                found[Path(path).name] = path
                pending.append(path)
    return found


def notice(library, kit=False):
    """What the folder that a library came from says about it. Homebrew keeps the license and the formula with each
    package, however that was built. packaging/mac-ci-media.sh does the same for what it builds."""
    file = Path(library).resolve()
    formula = next((path for folder in file.parents for path in (folder / ".brew").glob("*.rb")), None)
    if not formula:
        if kit and re.match(r"lib(av|sw)", file.name):
            return QT_FFMPEG
        if re.match(r"lib(ssl|crypto)\.3\.", file.name): # One that somebody built. Its text is there anyway.
            return Notice("OpenSSL", "3", "Apache-2.0", "https://github.com/openssl/openssl", see="OpenSSL.txt")
        raise ValueError(f"Nobody says which license {library} has.")
    about, folder = formula.read_text(encoding="utf-8"), formula.parents[1]
    def says(key):
        found = re.search(rf"^( +){key} (.+?)\n(?=\n|\1\w)", about, re.M | re.S)
        return re.findall(r'"([^"]+)"', found[2]) if found else []
    text = ""
    if (folder / "INSTALL_RECEIPT.json").is_file():
        text += f"How it was built: https://formulae.brew.sh/formula/{formula.stem}\n"
    # FFmpeg remembers what was built into it, and its license depends on that.
    options = re.findall(rb"--(?:en|dis)able-[\w,=.-]+", re.search(rb"--prefix=[^\0]*|$", file.read_bytes())[0])
    if options:
        text += "Built with " + b" ".join(options).decode() + "\n"
    names = re.compile(r"(licen[cs]e|copying|copyright|notice|patents|l?gpl)", re.I)
    licenses = [path for path in sorted(folder.iterdir()) if path.is_file() and names.match(path.name)]
    if not licenses:
        raise ValueError(f"{folder} has no license text.")
    for path in licenses:
        text += f"\n{'-' * 70}\n{path.name}\n\n{path.read_text(encoding='utf-8', errors='replace').strip()}\n"
    version = "".join(says("version")) or re.sub(r"_\d+$", "", folder.name)
    return Notice(formula.stem, version, ", ".join(says("license")) or "see the text", " ".join(says("url")), text)


def notices(app, program, folders):
    contents = app.resolve() / "Contents"
    licenses = contents / "Resources/licenses"
    known, found = origins(program), {}
    for library in sorted((contents / "Frameworks").glob("*.dylib")):
        name = library.name
        if OWN.fullmatch(name):
            continue
        if re.match(r"lib(freerdp|winpr)", name):
            found[name] = Notice("FreeRDP", "3", "Apache-2.0", "https://github.com/FreeRDP/FreeRDP", see="FreeRDP.txt")
            continue
        # Qt loads some of them, so the program itself does not name them.
        beside = [folder / name for folder in folders if (folder / name).is_file()]
        brew = [path for folder in ("/opt/homebrew/opt", "/usr/local/opt") for path in Path(folder).glob(f"*/lib/{name}")]
        source = known.get(name) or next(iter([*beside, *brew]), None)
        if not source:
            raise ValueError(f"{name} is in the app, and nobody says where it is from.")
        found[name] = notice(source, kit=source in beside)
    write(licenses, found)
    lost = lacking(found, lambda name: (licenses / name).read_text(encoding="utf-8") if (licenses / name).is_file() else None)
    if lost:
        raise ValueError("No license came along for " + ", ".join(lost))
    print(f"Licenses of {len(found)} libraries: " + ", ".join(sorted({one.project for one in found.values()})))


if __name__ == "__main__":
    bundle(Path(sys.argv[1]), sys.argv[2])
    if len(sys.argv) > 3:
        notices(Path(sys.argv[1]), Path(sys.argv[3]), [Path(folder) for folder in sys.argv[4:]])
