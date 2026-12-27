"""Bring the libraries along that an AppImage needs, and make each file find them there.

    python3 packaging/appimage.py <AppDir> <folder with Qt's libraries>

Each file gets a path relative to itself, with patchelf. A variable such as LD_LIBRARY_PATH would
also reach the browser or the administrator prompt that FluxDesk starts. The license of each library
comes along too, from the package of Ubuntu or Debian that it is from. See notices.py.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from notices import Notice, QT_FFMPEG, lacking, write

# What has to be the one of the system: the C library, graphics drivers and what talks to them, the
# display, sound and login services, and what a desktop always has.
SYSTEM = re.compile(r"""^(ld-linux.*|lib(c|m|dl|rt|pthread|util|resolv|nsl|anl|mvec|BrokenLocale|thread_db|nss_\w+|gcc_s|stdc\+\+
    |GL|EGL|GLX|OpenGL|GLdispatch|GLESv2|GLESv1_CM|drm|drm_\w+|gbm|glapi|vulkan|va|va-\w+|vdpau|OpenCL|nvidia.*|cuda|cuvid
    |X11|X11-xcb|xcb|Xext|ICE|SM|asound|jack|pipewire-0\.3|systemd|udev|dbus-1|fontconfig|freetype|expat|z|uuid|com_err
    |gpg-error|keyutils|harfbuzz|fribidi|wayland-\w+)\.so(\.\d+)*)$""",re.X)


def elf(path):
    if path.is_symlink() or not path.is_file():
        return False
    with path.open("rb") as file:
        return file.read(4)==b"\x7fELF"


def linked(text):
    """The libraries in the answer of ldd, as (name, path or None if it is missing)."""
    found = []
    for line in text.splitlines():
        match = re.fullmatch(r"\s*(\S+) => (?:(/\S+) \(0x[0-9a-f]+\)|not found)\s*",line)
        if match:
            found.append((match[1],match[2]))
    return found


def collect(app, qt, ldd):
    folder = app/"usr/lib"
    todo = [path for path in sorted((app/"usr").rglob("*")) if elf(path)]
    taken = {}
    while todo:
        path = todo.pop()
        needs = linked(ldd(path,[folder,qt,folder/"fluxdesk"]))
        # Qt loads the other half of OpenSSL while it runs, so ldd does not show it. That of a newer system does not fit this one.
        needs += [(name.replace("crypto","ssl"),source and source.replace("libcrypto","libssl")) for name, source in needs if name.startswith("libcrypto.so")]
        for name, source in needs:
            if SYSTEM.match(name) or name in taken or (folder/"fluxdesk"/name).exists():
                continue
            if not source:
                raise ValueError(f"{path.name} needs {name}, which is not here.")
            taken[name] = source
            target = folder/name
            if not target.exists():
                shutil.copy(os.path.realpath(source),target)
                target.chmod(0o755)
            todo.append(target)
    return taken


def ask(*command):
    return subprocess.run(command,capture_output=True,text=True).stdout


def package(file, ask=ask):
    """The package that a file of the system is from: its name, that of its source, and the source's version."""
    # dpkg may still know the file by the name it had before /usr took in /lib.
    for name in (file,"/"+file.removeprefix("/usr/")):
        for line in ask("dpkg","-S",name).splitlines():
            match = re.match(r"([a-z0-9][a-z0-9.+-]*(?::[a-z0-9-]+)?)(?:, \S+)*: /",line)
            if match:
                return ask("dpkg-query","-W","-f",r"${Package}\t${source:Package}\t${source:Version}",match[1]).split("\t")
    return None


def notice(source, qt, ask=ask, root=Path("/")):
    """Whose library this is and how it may be used."""
    file = Path(os.path.realpath(source))
    of = package(str(file),ask)
    if of:
        name, origin, version = of
        text = (root/"usr/share/doc"/name/"copyright").read_text(encoding="utf-8",errors="replace")
        # Newer ones have it in a form for programs. They also name what is only in the source.
        kinds = list(dict.fromkeys(re.findall(r"^License: *(\S.*?) *$",text,re.M)))
        distribution = "ubuntu" if "ID=ubuntu" in (root/"etc/os-release").read_text(encoding="utf-8") else "debian"
        where = f"https://launchpad.net/ubuntu/+source/{origin}/{version}" if distribution=="ubuntu" else f"https://sources.debian.org/src/{origin}/{version}/"
        return Notice(name,version,", ".join(kinds[:6])+(" and more" if len(kinds)>6 else "") or "see the text",where,text)
    if file.is_relative_to(os.path.realpath(qt)):
        if re.match(r"lib(av|sw)",file.name):
            return QT_FFMPEG
        if file.name.startswith("libicu"):
            version = file.name.partition(".so.")[2]
            return Notice("ICU",version,"ICU",f"https://github.com/unicode-org/icu/tree/release-{version.replace('.','-')}",see="ICU.txt")
    raise ValueError(f"Nobody says which license {file} has. packaging/appimage.py has to know that before it goes into a package.")


def common(texts, root=Path("/")):
    """The licenses that Debian's notices only point to, by their names there."""
    names = sorted({name for text in texts for name in re.findall(r"/usr/share/common-licenses/([A-Za-z0-9.+-]*[A-Za-z0-9+])",text)})
    return {name:(root/"usr/share/common-licenses"/name).read_text(encoding="utf-8",errors="replace") for name in names if (root/"usr/share/common-licenses"/name).is_file()}


def main(app, qt):
    def ldd(path, folders):
        paths = ":".join(map(str,[*folders,os.environ.get("LD_LIBRARY_PATH","")])).strip(":")
        return subprocess.run(["ldd",str(path)],env={**os.environ,"LD_LIBRARY_PATH":paths},capture_output=True,text=True).stdout
    taken = collect(app,qt,ldd)
    folder = next((app/"usr/share/licenses").iterdir())
    found = {name:notice(source,qt) for name, source in taken.items() if not name.startswith("libQt6")}
    write(folder,found)
    for name, text in common(one.text for one in found.values()).items():
        (folder/"libraries/common-licenses").mkdir(parents=True,exist_ok=True)
        (folder/"libraries/common-licenses"/name).write_text(text,encoding="utf-8")
    for path in (app/"usr").rglob("*"):
        if elf(path):
            up = os.path.relpath(app/"usr/lib",path.parent)
            subprocess.run(["patchelf","--set-rpath",f"$ORIGIN/{up}:$ORIGIN/{up}/fluxdesk",str(path)],check=True)
    lost = lacking([path.name for path in (app/"usr/lib").rglob("*")],lambda name: (folder/name).read_text(encoding="utf-8") if (folder/name).is_file() else None)
    if lost:
        raise ValueError("No license came along for "+", ".join(lost))
    print(f"{len(taken)} libraries came along: "+" ".join(sorted(taken)))


if __name__=="__main__":
    if len(sys.argv)!=3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]),Path(sys.argv[2]))
