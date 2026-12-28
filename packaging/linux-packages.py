"""Make a deb or rpm package from an installed tree. packaging/linux-packages.sh calls it.

    python3 packaging/linux-packages.py deb <tree> <output> --version 1.0.2 --cpu x86_64 [--lite]

<tree> is what `cmake --install --prefix /usr` wrote below DESTDIR. A deb is written here, without
dpkg, so that every system can make and test one. dpkg-shlibdeps names the libraries it was built
against. An rpm takes rpmbuild. Neither package asks a question, and both clean up when they go.
"""
import argparse
import gzip
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

SUMMARY = "Free, open-source remote desktop"
TEXT = """See and control another computer, or let someone else use this one, with a
12-digit code, end-to-end encryption and no account."""
SITE = "https://fluxdeskk.github.io"
# A deb has to name someone to ask. That is where people do.
MAINTAINER = "TLK Industries <https://github.com/Fluxdeskk/FluxDesk/issues>"
# Loaded while it runs, so no tool finds them: the picture of a screen before sign-in, keyboard
# layouts, who is signed in, changes and devices of an X11 screen, sound, and Qt's plugins for the
# desktop. Mouse and keyboard on Wayland go through libei where the desktop has it.
DEB_NEEDS = ("libegl1","libgles2","libxkbcommon0","libsystemd0","libxfixes3","libxdamage1","libxi6","libpulse0","qt6-qpa-plugins")
DEB_WISHES = ("pkexec | policykit-1","qt6-wayland","pipewire","xdg-desktop-portal","libei1")
RPM_NEEDS = ("libEGL.so.1()(64bit)","libGLESv2.so.2()(64bit)","libxkbcommon.so.0()(64bit)","libsystemd.so.0()(64bit)",
             "libXfixes.so.3()(64bit)","libXdamage.so.1()(64bit)","libXi.so.6()(64bit)","libpulse.so.0()(64bit)","qt6-qtbase-gui")
# How often the packages of a published version were built. apt and dnf leave a package alone whose
# number is already installed, so a second one counts up. The next version starts at 1 again.
BUILDS = {"1.0.2": 2}
RPM_WISHES = ("polkit","qt6-qtwayland","pipewire","xdg-desktop-portal","libei.so.1()(64bit)")


def names(lite):
    """The package, the other edition and the service before sign-in that src/loginlinux.cpp writes."""
    return ("fluxdesk-lite","fluxdesk","fluxdesk-lite-login.service") if lite else ("fluxdesk","fluxdesk-lite","fluxdesk-login.service")


def restart(service):
    # The service notices a new program by itself within a minute. This is sooner, and does nothing without the service.
    return f"if [ -d /run/systemd/system ]; then systemctl try-restart {service} >/dev/null 2>&1 || true; fi\n"


REMOVE = "/usr/bin/FluxDesk --remove-setup >/dev/null 2>&1 </dev/null || true\n"


def leftovers(lite):
    app = "FluxDesk Lite" if lite else "FluxDesk"
    return f'rm -rf /var/lib/{names(lite)[0]}\nrm -f "/etc/xdg/FluxDesk/{app}.conf"\nrmdir /etc/xdg/FluxDesk 2>/dev/null || true\n'


def scripts(lite):
    _, _, service = names(lite)
    return {"postinst":"#!/bin/sh\nset -e\nif [ \"$1\" = configure ]; then\n"+restart(service)+"fi\n",
            # Not before an upgrade: the next version goes on with the same service and store.
            "prerm":"#!/bin/sh\nset -e\nif [ \"$1\" = remove ]; then\n"+REMOVE+"fi\n",
            "postrm":"#!/bin/sh\nset -e\nif [ \"$1\" = purge ]; then\n"+leftovers(lite)+"fi\n"}


def needs(tree, given):
    """The Debian packages of the libraries that the program is linked to."""
    if given is not None:
        return [part.strip() for part in given.split(",") if part.strip()]
    with tempfile.TemporaryDirectory() as folder:
        (Path(folder)/"debian").mkdir()
        (Path(folder)/"debian/control").write_text("Source: fluxdesk\n\nPackage: fluxdesk\nArchitecture: any\n")
        files = [str(path.resolve()) for path in (tree/"usr").rglob("*") if path.is_file() and not path.is_symlink() and path.read_bytes()[:4]==b"\x7fELF"]
        own = sorted({"-l"+str(Path(file).parent) for file in files if ".so" in Path(file).name})
        out = subprocess.run(["dpkg-shlibdeps","-O",*own,"--ignore-missing-info",*files],cwd=folder,check=True,capture_output=True,text=True).stdout
    return [part.strip() for part in re.search(r"^shlibs:Depends=(.*)$",out,re.M)[1].split(",")]


def entry(name, size=0, mode=0o644, kind=tarfile.REGTYPE, link="", time=0):
    info = tarfile.TarInfo("./"+name if name else "./")
    info.size, info.mode, info.type, info.linkname, info.mtime = size, mode, kind, link, time
    info.uname = info.gname = "root"
    return info


def packed(files, time):
    """A tar.gz that is the same each time. `files` are (name, bytes or None for a folder or a link target, mode)."""
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw,mode="w",format=tarfile.GNU_FORMAT) as tar:
        for name, content, mode in files:
            if content is None:
                tar.addfile(entry(name,0,0o755,tarfile.DIRTYPE,time=time))
            elif isinstance(content,str):
                tar.addfile(entry(name,0,0o777,tarfile.SYMTYPE,content,time))
            else:
                tar.addfile(entry(name,len(content),mode,time=time),io.BytesIO(content))
    return gzip.compress(raw.getvalue(),9,mtime=0)


def mark(tree, kind):
    """Says which package manager brings the next version. src/update.cpp reads it."""
    folder = tree/"usr/share/fluxdesk"
    folder.mkdir(parents=True,exist_ok=True)
    (folder/"package").write_bytes(f"{kind}\n".encode())


def deb(tree, output, version, cpu, lite, depends=None, time=0):
    name, other, _ = names(lite)
    build = f"-{BUILDS[version]}" if version in BUILDS else ""
    files, size, sums = [("",None,0)], 0, []
    mark(tree,"deb")
    for path in sorted(tree.rglob("*")):
        relative = path.relative_to(tree).as_posix()
        if path.is_symlink():
            files.append((relative,os.readlink(path),0))
        elif path.is_dir():
            files.append((relative,None,0))
        else:
            data = path.read_bytes()
            files.append((relative,data,0o755 if path.stat().st_mode & 0o100 else 0o644))
            size += len(data)
            sums.append(f"{hashlib.md5(data).hexdigest()}  {relative}\n")
    needed = list(dict.fromkeys([*needs(tree,depends),*DEB_NEEDS]))
    control = (f"Package: {name}\nVersion: {version}{build}\nArchitecture: {'arm64' if cpu=='aarch64' else 'amd64'}\nMaintainer: {MAINTAINER}\n"
               f"Installed-Size: {(size+1023)//1024}\nDepends: {', '.join(needed)}\nRecommends: {', '.join(DEB_WISHES)}\n"
               f"Conflicts: {other}\nReplaces: {other}\nSection: net\nPriority: optional\nHomepage: {SITE}\n"
               f"Description: {SUMMARY}{' (Lite)' if lite else ''}\n "+TEXT.replace("\n","\n ")+"\n")
    parts = [("control",control.encode(),0o644),("md5sums","".join(sums).encode(),0o644),
             *((script,text.encode(),0o755) for script, text in scripts(lite).items())]
    members = (("debian-binary",b"2.0\n"),("control.tar.gz",packed([("",None,0),*parts],time)),("data.tar.gz",packed(files,time)))
    with output.open("wb") as file:
        file.write(b"!<arch>\n")
        for member, data in members:
            file.write(f"{member:<16}{time:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n".encode()+data+(b"\n" if len(data)%2 else b""))
    return needed


def spec(version, lite):
    name, other, service = names(lite)
    lines = [f"Name: {name}",f"Version: {version}",f"Release: {BUILDS.get(version,1)}",f"Summary: {SUMMARY}{' (Lite)' if lite else ''}","License: AGPL-3.0-only",f"URL: {SITE}",
             "Vendor: TLK Industries",f"Conflicts: {other}",*(f"Requires: {need}" for need in RPM_NEEDS),*(f"Recommends: {wish}" for wish in RPM_WISHES)]
    # Its own library is no offer to others, and nobody else has it.
    own = "%global __requires_exclude ^libfluxnet\\\\.so.*$\n%global __provides_exclude ^libfluxnet\\\\.so.*$\n%global debug_package %{nil}\n%global _build_id_links none\n"
    gone = "if [ $1 -eq 0 ]; then\n"
    return (own+"\n".join(lines)+f"\n\n%description\n{TEXT}\n\n%install\ncp -a %{{tree}}/. %{{buildroot}}/\n"
            f"\n%post\n{restart(service)}\n%preun\n{gone}{REMOVE}fi\n\n%postun\n{gone}{leftovers(lite)}fi\n"
            "\n%files\n/usr/bin/*\n/usr/lib/fluxdesk\n/usr/share/fluxdesk\n/usr/share/doc/fluxdesk\n/usr/share/licenses/*\n"
            "/usr/share/applications/*\n/usr/share/metainfo/*\n/usr/share/icons/hicolor/*/apps/*\n")


def rpm(tree, output, version, cpu, lite):
    mark(tree,"rpm")
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder)/"fluxdesk.spec"
        file.write_text(spec(version,lite))
        subprocess.run(["rpmbuild","-bb","--target",cpu,"--define",f"_topdir {folder}","--define",f"tree {tree.resolve()}",str(file)],check=True)
        made = list(Path(folder).glob("RPMS/*/*.rpm"))
        if len(made)!=1:
            raise ValueError(f"rpmbuild made {len(made)} packages.")
        shutil.move(made[0],output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kind",choices=("deb","rpm"))
    parser.add_argument("tree",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--version",required=True)
    parser.add_argument("--cpu",choices=("x86_64","aarch64"),required=True)
    parser.add_argument("--lite",action="store_true")
    parser.add_argument("--depends",help="deb: the packages of the linked libraries, instead of asking dpkg-shlibdeps")
    args = parser.parse_args()
    if not re.fullmatch(r"\d+\.\d+\.\d+",args.version) or not (args.tree/"usr/bin/FluxDesk").is_file():
        parser.error("Name a version such as 1.0.2 and a tree with usr/bin/FluxDesk.")
    if args.kind=="deb":
        print("Depends: "+", ".join(deb(args.tree,args.output,args.version,args.cpu,args.lite,args.depends)))
    else:
        rpm(args.tree,args.output,args.version,args.cpu,args.lite)
