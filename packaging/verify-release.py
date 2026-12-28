"""Compare generated delivery files with the current workspace. Run from repo root."""
import argparse
import hashlib
import json
import os
import platform
import shutil
import subprocess
import tempfile
from pathlib import Path, PurePosixPath
import re
import xml.etree.ElementTree as ET
from zipfile import ZipFile
from notices import lacking

version = re.search(r"project\(FluxDesk VERSION ([\d.]+)",Path("CMakeLists.txt").read_text())[1]
release = Path("dist") / version
source_release = release
architecture = "x64"
portable_suffix = "-win64.zip"
checksums = {}
editions = ("FluxDesk", "FluxDesk-Lite")


def build_dir(edition):
    folder = "build-lite" if edition.endswith("Lite") else "build"
    return Path(folder + ("-arm64" if architecture=="arm64" else ""))


def checksum(data):
    return hashlib.sha256(data).hexdigest().upper()


def build_info():
    """Record versions, effective release flags and hashes without machine paths."""
    versions = {"python":platform.python_version(),"msvc":os.environ["VCToolsVersion"],
                "windowsSDK":os.environ["WindowsSDKVersion"].rstrip("\\")}
    for program in ("ninja","cmake","rustc","cargo","node"):
        versions[program] = subprocess.check_output([program,"--version"], text=True).splitlines()[0]
    versions["qt"] = subprocess.check_output([str(Path(os.environ["QT_DIR"])/"bin/qmake.exe"),
                                              "-query","QT_VERSION"],text=True).strip()
    builds = {}
    for name in editions:
        build = build_dir(name)
        keys = ("FLUX_LITE","FLUX_NETWORK_TESTS","FLUX_STATS_URL","CMAKE_BUILD_TYPE","CMAKE_GENERATOR","CMAKE_CXX_FLAGS",
                "CMAKE_CXX_FLAGS_RELEASE","CMAKE_C_FLAGS","CMAKE_C_FLAGS_RELEASE","CMAKE_EXE_LINKER_FLAGS_RELEASE")
        cache = dict(re.findall(r"^(\w+):\w+=(.*)$",(build/"CMakeCache.txt").read_text(),re.M))
        assert cache["CMAKE_BUILD_TYPE"]=="Release" and cache["FLUX_LITE"]==("ON" if name.endswith("Lite") else "OFF")
        builds[name] = {key:cache[key] for key in (*keys,"FLUX_RUST_TARGET")}
        expected = "aarch64" if architecture=="arm64" else "x86_64"
        assert cache["FLUX_RUST_TARGET"]==expected+"-pc-windows-msvc"
        builds[name]["binaries"] = {p.relative_to(release/name).as_posix():checksum(p.read_bytes())
            for p in (release/name).rglob("*") if p.suffix.lower() in (".dll",".exe")}
    files = ["net/Cargo.lock","net/Cargo.toml","CMakeLists.txt","third_party/lz4/lz4.c",
             "third_party/lz4/lz4.h","third_party/miniaudio/miniaudio.h","third_party/russh/Cargo.toml","third_party/alacritty_terminal/Cargo.toml",
             "third_party/netwatch/Cargo.toml","third_party/noq-proto/Cargo.toml",
             *(f"third_party/{driver}/"+("ARM64" if architecture=="arm64" else "x64")+".zip"
               for driver in ("virtualdisplay","virtualgamepad"))]
    if "FluxDesk" in editions:
        root = re.search(r"^FFMPEG_ROOT:\w+=(.*)$",(build_dir("FluxDesk")/"CMakeCache.txt").read_text(),re.M)[1]
        archive = Path(root+".zip")
        if archive.exists() and archive.resolve().parent==Path("third_party").resolve():
            files.append("third_party/"+archive.name)
    return {"version":version,"architecture":architecture,"toolchains":versions,"builds":builds,"linkFlags":["/Brepro"],
            "source":checksums["FluxDesk-source.zip"],"inputs":{n:checksum(Path(n).read_bytes()) for n in files}}


def verify(path):
    with ZipFile(path) as archive:
        assert archive.testzip() is None
        entries = [n for n in archive.namelist() if not n.endswith("/")]
        assert len(entries) == len(set(entries))
        for name in entries:
            p = PurePosixPath(name)
            assert not p.is_absolute() and ".." not in p.parts and ":" not in name and "\\" not in name
            assert p.suffix.lower() not in (".db",".sqlite",".sqlite3",".pfx",".pyc",".key",".pem")
            assert "__pycache__" not in name and not name.endswith("Check.exe")
        msix = path.suffix==".msix"
        portable = path.name.endswith(portable_suffix)
        if portable or msix:
            edition = path.name.removesuffix(portable_suffix).removesuffix("-unsigned.msix").removesuffix(".msix")
            assert edition in editions
            prefix = edition+"/" if portable else ""
            base = release/edition
            expected = {prefix+p.relative_to(base).as_posix() for p in base.rglob("*") if p.is_file()}
            assert expected.issubset(entries)
            if portable:
                assert set(entries)==expected
            if msix:
                extra={"AppxManifest.xml","AppxBlockMap.xml","[Content_Types].xml",
                       "Assets/Tile44.png","Assets/Tile50.png","Assets/Tile150.png"}
                if path.name==edition+".msix":
                    subprocess.run(["signtool.exe","verify","/pa",str(path)],check=True)
                    extra.add("AppxSignature.p7x")
                    if "AppxMetadata/CodeIntegrity.cat" in entries:
                        extra.add("AppxMetadata/CodeIntegrity.cat")
                assert set(entries)-expected==extra
                manifest = ET.fromstring(archive.read("AppxManifest.xml"))
                assert manifest.find("{*}Identity").attrib["Version"]==version+".0"
                assert manifest.find("{*}Identity").attrib["ProcessorArchitecture"]==architecture
            for name in expected:
                assert checksum(archive.read(name)) == checksum((base/name.removeprefix(prefix)).read_bytes()), name
            build = build_dir(edition)
            for name in ("FluxDesk.exe","FluxPath.exe","FluxScreen.exe","FluxService.exe","fluxnet.dll"):
                assert archive.read(prefix+name) == (build/name).read_bytes()
            # Both run as administrator, so the application only starts the ones it was built with.
            for name in ("FluxScreen.exe","FluxService.exe"):
                assert hashlib.sha256(archive.read(prefix+name)).hexdigest().encode() in archive.read(prefix+"FluxDesk.exe")
            for name in ("licenses/VirtualDisplayDriver.txt","licenses/ViGEmBus.txt","licenses/FFmpeg-libraries.txt","platforms/qwindows.dll","tls/qopensslbackend.dll","Qt6Widgets.dll","Qt6PrintSupport.dll",
                         "Qt6Concurrent.dll","Qt6Multimedia.dll","multimedia/windowsmediaplugin.dll","imageformats/qjpeg.dll",
                         "PolicyDefinitions/FluxDesk.admx","PolicyDefinitions/en-US/FluxDesk.adml"):
                assert prefix+name in entries
            # Pictures of VNC servers come compressed. The DLL is named after the version of zlib.
            assert any(prefix+name in entries for name in ("zlib1.dll","z.dll","libz.dll"))
            for name in ("README.md","guides/desktop.md","guides/tailscale.md","guides/distribution.md","docs/mark.svg"):
                assert archive.read(prefix+name)==Path(name).read_bytes()
        else:
            prefix = ""
            for name in entries:
                assert archive.read(name) == Path(name).read_bytes(),name
            if "source" in path.name:
                for name in ["README.md","guides/desktop.md","docs/mark.svg","src/printing.cpp","src/participants.cpp","net/Cargo.lock","packaging/msix.ps1",
                             "packaging/target.cmake","packaging/windows-target.ps1","packaging/flatpak.sh","src/portal.cpp","src/portal.h",
                             "packaging/mac-bundle.py","packaging/FluxDesk.entitlements","guides/distribution.md","tests/wayland.sh",
                             "packaging/linux/io.github.fluxdeskk.FluxDesk.desktop","packaging/linux/io.github.fluxdeskk.FluxDesk.metainfo.xml.in",
                             "src/clipboard.cpp","src/sharedinput.cpp","src/recordingindex.cpp","tests/local.cpp",
                             "src/screenlink.cpp","src/virtualscreen.h","src/winscreen.cpp","packaging/screen.cpp",
                             "packaging/screentask.h","packaging/screen.cmake","packaging/screenhash.cmake","packaging/licenses/VirtualDisplayDriver.txt",
                             "packaging/service.cpp","packaging/service.rc","packaging/servicelink.h","packaging/curtain.h",
                             "packaging/serviceplace.h","packaging/signin.h","packaging/signintoken.h","packaging/screeninput.cpp","packaging/screeninput.h",
                             "src/signedin.cpp","src/signedin.h","src/sessionslink.cpp","src/sessionsmenu.cpp","src/winsessions.cpp",
                             "src/elevation.cpp","src/elevation.h","src/elevationlink.cpp","src/elevationmenu.cpp","src/winadmin.cpp","src/winhelper.cpp",
                             "packaging/licenses/ViGEmBus.txt","src/agent.cpp","src/companion.cpp","src/unattended.cpp",
                             "src/gamepad.cpp","src/winpad.cpp","src/linuxpad.cpp","src/colorpass.cpp","src/hdrwindow.cpp",
                             "third_party/virtualdisplay/x64.zip","third_party/virtualdisplay/ARM64.zip",
                             "third_party/virtualgamepad/x64.zip","third_party/virtualgamepad/ARM64.zip",
                             "src/calendar.cpp","src/calendar.h","src/deviceid.cpp","src/deviceid.h","tests/workspace_bench.py",
                             "src/helpindex.cpp","src/helpindex.h",
                             "packaging/check-update.py","packaging/archive.py","packaging/rebuild-windows.py",
                             "src/folder.cpp","src/filelist.cpp","src/linux.cpp","src/movie.cpp","src/camera.cpp","src/browser.cpp",
                             "packaging/source-archives.py","tests/path.cpp","tests/watch.cjs","tests/teams.cpp","tests/identity_service.py",
                             "src/brandinfo.h.in","src/ssh.cpp","src/sshwindow.cpp","net/src/ssh/mod.rs","third_party/russh/src/lib.rs","third_party/russh/LICENSE","third_party/alacritty_terminal/src/lib.rs","third_party/alacritty_terminal/LICENSE","third_party/netwatch/src/reopen.rs","third_party/netwatch/LICENSE-MIT","third_party/noq-proto/src/lib.rs","third_party/noq-proto/LICENSE-MIT","src/stats.cpp","src/stats.h","packaging/stats-relay/worker.mjs","src/loginwindow.cpp","src/loginmac.cpp","src/loginlinux.cpp","src/linuxscreen.cpp","src/linuxseat.cpp","src/macstream.mm","src/places.cpp","src/pake.cpp","src/knock.cpp","src/reception.cpp","src/entrance.cpp","src/tailscale.cpp","src/teamhost.cpp","net/src/places.rs","packaging/microphone.cmake",
                             "packaging/microphone/driver.c","packaging/microphone/Info.plist.in","packaging/camera.cmake","packaging/camera/extension.mm","packaging/camera/Info.plist.in","packaging/camera/windows.cpp","packaging/camera/directshow.cpp","packaging/screencamera.cpp","src/webcam.cpp","src/virtualcamwin.cpp","src/virtualcamlinux.cpp","src/virtualcammac.mm","tests/loginwindow.cpp","tests/micdriver.cpp"]:
                    assert name in entries
        for name in ("LICENSE","NOTICE","TRADEMARKS.md","guides/teams.md","team/service.py","team/identity.py","team/operations.py","team/reports.py","team/access.py","team/audit.py",
                     "team/console.js","team/console.css","team/console.html","team/browser.py",
                     "team/extensions.py","team/vault.py","team/archive.py","team/calsync.py","team/mailer.py","team/intake.py",
                     "team/fleet.py","team/jobs.py","team/vulns.py","team/rollout.py","team/assistant.py","team/directory.py","team/saml.py",
                     "team/itsm.py","team/branding.py","team/provider.py","team/brand.js","team/help.html","team/help.js",
                     "team/help.css","team/widget.js","team/player.js","team/witness.py","team/unattended.py","team/operator.html",
                     "team/operator.js","team/operator.css",
                     "team/watch.js","team/watch.css","team/watch.html","team/geist.woff2"):
            assert archive.read(prefix+name)==Path(name).read_bytes(),name
    checksums[path.name] = checksum(path.read_bytes())
    print(path.name,len(entries),"files verified",flush=True)


def files_start(package):
    """Where the files begin in an AppImage: right behind the program that it starts with."""
    with package.open("rb") as stream:
        head = stream.read(64)
        number = lambda at, size: int.from_bytes(head[at:at+size],"little")
        start = number(40,8)+number(58,2)*number(60,2)
        stream.seek(start)
        if head[:5]!=b"\x7fELF\x02" or stream.read(4)!=b"hsqs":
            raise ValueError(f"{package.name} is no AppImage as packaging/appimage.sh makes it.")
    return start


def without_license(package):
    """The libraries of other projects in a Mac app or an AppImage whose license did not come along."""
    if "-mac-" in package.name:
        with ZipFile(package) as archive:
            entries = set(archive.namelist())
            app = next(name for name in entries if re.fullmatch(r"[^/]+\.app/Contents/Info\.plist",name)).removesuffix("Info.plist")
            files = [name.removeprefix(app+"Frameworks/") for name in entries if name.startswith(app+"Frameworks/")]
            where = app+"Resources/licenses/"
            return lacking(files,lambda name: archive.read(where+name).decode("utf-8","replace") if where+name in entries else None)
    if package.suffix==".AppImage":
        start, unpack = files_start(package), shutil.which("unsquashfs")
        if not unpack:
            print(package.name,"was not looked into for licenses, as that takes unsquashfs. packaging/linux-check.sh did it after the build.")
            return []
        # Without running it, as it may be for another processor.
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run([unpack,"-q","-n","-o",str(start),"-d",folder+"/app",str(package),"usr/lib","usr/share/licenses"],check=True,stdout=subprocess.DEVNULL)
            root = Path(folder)/"app/usr"
            texts = next((root/"share/licenses").iterdir())
            return lacking([path.name for path in (root/"lib").rglob("*")],
                           lambda name: (texts/name).read_text(encoding="utf-8",errors="replace") if (texts/name).is_file() else None)
    return []


def include_platform_package(name):
    """Check the native builder's digest before including the artifact in the update manifest."""
    if not re.fullmatch(r"FluxDesk-"+re.escape(version)+r"-[A-Za-z0-9_-]+\.(tar\.gz|flatpak|zip|deb|rpm|AppImage)",name):
        raise ValueError(f"Expected a versioned native package filename: {name}")
    package = release/name
    sidecar = release/(name+".sha256")
    if package.is_symlink() or sidecar.is_symlink() or not package.stat().st_size:
        raise ValueError(f"Invalid native package or checksum file: {name}")
    with package.open("rb") as stream:
        digest = hashlib.file_digest(stream,"sha256").hexdigest()
    if sidecar.read_text(encoding="ascii").strip()!=f"{digest}  {name}":
        raise ValueError(f"Native package checksum mismatch: {name}")
    lost = without_license(package)
    if lost:
        raise ValueError(f"{name} has libraries of other projects without their license: {', '.join(lost)}")
    checksums[name] = digest.upper()
    print(name,"checksum verified",flush=True)


def record_comparison(path):
    data = json.loads(path.read_bytes())
    expected = {f"{build}/{name}": checksum((Path(build)/name).read_bytes()).lower()
                for build in ("build","build-lite") for name in ("FluxDesk.exe","FluxPath.exe","FluxScreen.exe","FluxService.exe","fluxnet.dll")}
    if (data["source"] != checksums["FluxDesk-source.zip"].lower() or data["mismatches"] != []
            or data["first"] != expected or data["second"] != expected):
        raise ValueError("Rebuild results do not match the packaged source and binaries.")
    output = release/"comparison.json"
    output.write_text(json.dumps(data,indent=2,sort_keys=True)+"\n",encoding="ascii",newline="\n")
    checksums[output.name] = checksum(output.read_bytes())


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--comparison", type=Path, help="Check and include results from rebuild-windows.py")
    parser.add_argument("--arch", choices=("x64","arm64"), default=os.environ.get("VSCMD_ARG_TGT_ARCH","x64"))
    parser.add_argument("--lite-only", action="store_true", help="Verify an independent Lite release")
    parser.add_argument("--include",nargs="+",default=[],metavar="FILENAME",
                        help="Include selected Linux or macOS files with .sha256 sidecars in the release folder")
    args = parser.parse_args()
    architecture=args.arch
    if architecture=="arm64":
        portable_suffix="-win-arm64.zip"
        release=release/"arm64"
    if args.lite_only:
        editions=("FluxDesk-Lite",)
    if args.comparison and (args.lite_only or architecture!="x64"):
        parser.error("Rebuild comparison requires both x64 editions.")
    if not __debug__:
        raise RuntimeError("Assertions are required.")
    for name in editions:
        for suffix in (portable_suffix,"-unsigned.msix"):
            verify(release/(name+suffix))
        if (release/(name+".msix")).exists():
            verify(release/(name+".msix"))
        # setup-check.ps1 compares what it installs. Here its checksum only joins the others.
        for setup in release.glob(name+"-Setup-*.exe"):
            checksums[setup.name] = checksum(setup.read_bytes())
        # msi.ps1 takes it apart again and compares each file. Here its checksum joins the others.
        installer=release/(name+portable_suffix.removesuffix(".zip")+".msi")
        if installer.exists():
            with installer.open("rb") as stream:
                assert stream.read(8)==bytes.fromhex("d0cf11e0a1b11ae1"), "This is no Windows Installer package."
            checksums[installer.name]=checksum(installer.read_bytes())
    for name in ("FluxDesk-source.zip","FluxDesk-team-server.zip"):
        if release!=source_release:
            (release/name).write_bytes((source_release/name).read_bytes())
        verify(release/name)
    if args.comparison:
        record_comparison(args.comparison)
    for name in args.include:
        include_platform_package(name)
    info = release/"build-info.json"
    info.write_text(json.dumps(build_info(),indent=2,sort_keys=True)+"\n",encoding="ascii",newline="\n")
    checksums[info.name] = checksum(info.read_bytes())
    manifest = {"product":"FluxDesk","version":version,"sha256":checksums}
    (release/"release.json").write_text(json.dumps(manifest,indent=2,sort_keys=True)+"\n",encoding="ascii",newline="\n")
    (release/"SHA256SUMS.txt").write_text("".join(checksums[name]+"  "+name+"\n" for name in sorted(checksums)),encoding="ascii")
