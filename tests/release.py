"""Exercise local release verification with an ephemeral test key and no network."""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import plistlib
from pathlib import Path
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"packaging"))
from archive import write_archive


def tool(name):
    """A script of packaging/ as a module, whatever its name has in it."""
    spec = importlib.util.spec_from_file_location(name.replace("-","_"),ROOT/"packaging"/(name+".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def program(needs, later=(), wide=True, old=False):
    """A Windows program that is nothing but its import tables."""
    start, at, names = 0x1000, 0x200, b""
    base = 0x140000000 if wide else 0x400000
    tables = 20*(len(needs)+1)+32*(len(later)+1)
    places = {}
    for name in dict.fromkeys([*needs,*later]):
        places[name] = start+tables+len(names)
        names += name.encode()+b"\0"
    rows = b"".join(struct.pack("<5I",0,0,0,places[name],0) for name in needs)+bytes(20)
    # Attribute 1 says that these are places in the file, not addresses in memory as in old ones.
    rows += b"".join(struct.pack("<8I",0 if old else 1,places[name]+(base if old else 0),0,0,0,0,0,0) for name in later)+bytes(32)
    content = rows+names
    directories = [(0,0)]*16
    if needs:
        directories[1] = (start,20*(len(needs)+1))
    if later:
        directories[13] = (start+20*(len(needs)+1),32*(len(later)+1))
    optional = struct.pack("<H",0x20b if wide else 0x10b)
    optional += bytes(22)+struct.pack("<Q",base)+bytes(76) if wide else bytes(26)+struct.pack("<I",base)+bytes(60)
    optional += struct.pack("<I",16)+b"".join(struct.pack("<II",*entry) for entry in directories)
    header = b"MZ"+bytes(58)+struct.pack("<I",64)+b"PE\0\0"+struct.pack("<HHIIIHH",0x8664 if wide else 0x14c,1,0,0,0,len(optional),2)+optional
    header += struct.pack("<8sIIII",b".idata",len(content),start,len(content),at)+bytes(16)
    return header.ljust(at,b"\0")+content


class Release(unittest.TestCase):
    def test_ffmpeg_licenses(self):
        # A new FFmpeg has other libraries inside. See packaging/ffmpeg-notices.py.
        script = (ROOT/"packaging/windows.ps1").read_text(encoding="utf-8")
        pinned = re.search(r"releases/download/(autobuild-[0-9-]+)/",script)[1]
        for name in ("Components.txt","FFmpeg-libraries.txt"):
            self.assertIn(pinned,(ROOT/"packaging/licenses"/name).read_text(encoding="utf-8"),name)

    def test_windows_imports(self):
        module = tool("windows-imports")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            write = lambda name,data: ((root/name).parent.mkdir(parents=True,exist_ok=True),(root/name).write_bytes(data))
            for wide in True, False:
                for old in False, True:
                    if wide and old:
                        continue # Addresses of 64 bits never fit there.
                    write("one.exe",program(["KERNEL32.dll","libz.dll"],["Qt6Gui.dll"],wide,old))
                    self.assertEqual(module.imports(root/"one.exe"),["KERNEL32.dll","libz.dll","Qt6Gui.dll"])
            write("one.exe",program([]))
            self.assertEqual(module.imports(root/"one.exe"),[])
            # Its own files, Windows and the names behind which Windows decides.
            write("one.exe",program(["KERNEL32.dll","api-ms-win-core-synch-l1-2-0.dll","WINSPOOL.DRV","Two.dll"],["HID"]))
            write("two.DLL",program(["USER32.dll"]))
            write("plugins/three.dll",program(["two.dll","ADVAPI32.dll"]))
            write("plugins/notes.txt",b"no program")
            self.assertEqual(module.missing(root),[])
            # What only this computer has, a DLL beside a plugin, and one that is loaded later.
            write("one.exe",program(["z.dll","VCRUNTIME140.dll","somebody.dll"],["four.dll"]))
            write("plugins/four.dll",program([]))
            system = root/"System32"
            for name in "z.dll", "vcruntime140.dll", "msvcp140_1.dll", "SomeBody.dll":
                write("System32/"+name,program([]))
            self.assertEqual(module.missing(root,system),[("one.exe","z.dll"),("one.exe","VCRUNTIME140.dll"),("one.exe","four.dll")])
            self.assertIn(("one.exe","somebody.dll"),module.missing(root))
            run = lambda *args: subprocess.run([sys.executable,"-I",str(ROOT/"packaging/windows-imports.py"),*map(str,args)],capture_output=True,text=True,timeout=60)
            answer = run(root)
            self.assertEqual(answer.returncode,1)
            self.assertIn("one.exe needs z.dll, which is neither",answer.stdout)
            self.assertEqual(run("--of",root/"one.exe").stdout.split(),["z.dll","VCRUNTIME140.dll","somebody.dll","four.dll"])
            # Media Foundation only with its first use, also in what the program loads. Plugins may fail.
            write("one.exe",program(["KERNEL32.dll","two.dll","MFC140u.dll"],["MFPlat.DLL"]))
            write("plugins/four.dll",program(["MF.dll"]))
            self.assertEqual(module.media(root),[])
            self.assertEqual(module.imports(root/"one.exe",later=False),["KERNEL32.dll","two.dll","MFC140u.dll"])
            write("two.DLL",program(["USER32.dll","one.exe","mfreadwrite"]))
            write("other.exe",program(["EVR.dll"]))
            self.assertEqual(module.media(root),[("other.exe","EVR.dll"),("two.DLL","mfreadwrite")])
            answer = run(root)
            self.assertEqual(answer.returncode,1)
            self.assertIn("other.exe needs EVR.dll to start",answer.stdout)
            # Damaged files are refused, whatever is missing or wrong in them.
            whole = program(["KERNEL32.dll"],["Qt6Gui.dll"])
            for size in [*range(0,len(whole),7),len(whole)-1]:
                write("one.exe",whole[:size])
                with self.assertRaises(ValueError,msg=f"{size} bytes"):
                    module.imports(root/"one.exe")
            for at in range(60,len(whole)):
                for value in 0, 0x7f, 0xff:
                    write("one.exe",whole[:at]+bytes([value])+whole[at+1:])
                    try:
                        for name in module.imports(root/"one.exe"):
                            self.assertRegex(name,r"\A[A-Za-z0-9_.+-]+\Z")
                    except ValueError:
                        pass
            self.assertEqual(run(root).returncode,2)
        if os.name=="nt":
            self.assertTrue({"kernel32.dll","api-ms-win-crt-runtime-l1-1-0.dll"} & {name.lower() for name in module.imports(Path(sys.executable))})

    def test_linux_desktop_entry(self):
        app_id = "io.github.fluxdeskk.FluxDesk"
        directory = ROOT/"packaging/linux"
        data = (directory/f"{app_id}.metainfo.xml.in").read_text(encoding="utf-8")
        xml = ET.fromstring(data.replace("@app_id@",app_id))
        self.assertEqual(xml.findtext("id"),app_id)
        self.assertEqual(xml.findtext("launchable"),app_id+".desktop")
        self.assertEqual(xml.find("releases/release").get("version"),"@PROJECT_VERSION@")
        entry = (directory/xml.findtext("launchable")).read_text(encoding="utf-8").splitlines()
        self.assertIn("Icon="+app_id,entry)
        self.assertIn("Exec=FluxDesk %u",entry)
        self.assertIn("MimeType=x-scheme-handler/flux;",entry)

    def test_mac_dependencies(self):
        spec = importlib.util.spec_from_file_location("mac_bundle",ROOT/"packaging/mac-bundle.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as folder:
            app = Path(folder)/"FluxDesk.app"
            contents = app/"Contents"
            main = contents/"MacOS/FluxDesk"
            main.parent.mkdir(parents=True)
            main.touch()
            plist = contents/"Info.plist"
            plist.write_bytes(plistlib.dumps({"LSMinimumSystemVersion":"13.0"}))
            plugin = contents/"Frameworks/QtTest.framework/Versions/A/QtTest"
            plugin.parent.mkdir(parents=True)
            plugin.touch()
            def inspect(tool,*args):
                if tool=="otool" and "-l" in args:
                    if args[-1].name=="QtTest":
                        return "cmd LC_BUILD_VERSION\n  minos 14.1\n"
                    return "cmd LC_RPATH\n cmdsize 40\n path /opt/local/lib (offset 12)\n"
                if tool=="otool":
                    return ("binary:\n  @rpath/QtTest.framework/Versions/A/QtTest (compatibility version 6.0.0)\n"
                            "  /usr/lib/libSystem.B.dylib (compatibility version 1.0.0)\n")
                return ""
            with patch.object(module,"run",side_effect=inspect) as run:
                module.bundle(app,"arm64")
                run.assert_any_call("lipo",plugin.resolve(),"-verify_arch","arm64")
                run.assert_any_call("install_name_tool","-delete_rpath","/opt/local/lib",main.resolve())
                self.assertEqual(plistlib.loads(plist.read_bytes())["LSMinimumSystemVersion"],"14.1")
                plugin.unlink()
                with self.assertRaises(FileNotFoundError):
                    module.bundle(app,"arm64")

    def test_mac_freerdp(self):
        spec = importlib.util.spec_from_file_location("mac_bundle",ROOT/"packaging/mac-bundle.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with tempfile.TemporaryDirectory() as folder:
            contents = Path(folder)/"FluxDesk.app/Contents"
            (contents/"MacOS").mkdir(parents=True)
            (contents/"MacOS/FluxDesk").touch()
            (contents/"Info.plist").write_bytes(plistlib.dumps({"LSMinimumSystemVersion":"13.0"}))
            library = contents/"Frameworks/libfreerdp3.3.dylib"
            library.parent.mkdir()
            library.touch()
            def inspect(tool,*args):
                if tool=="otool" and "-l" in args:
                    if args[-1].name==library.name:
                        return "cmd LC_ID_DYLIB\ncmd LC_RPATH\n cmdsize 32\n path @loader_path/../lib (offset 12)\n"
                    return ""
                if tool=="otool":
                    own = "  @rpath/libfreerdp3.3.dylib (compatibility version 3.0.0)\n"
                    return "binary:\n"+own+"  /usr/lib/libSystem.B.dylib (compatibility version 1.0.0)\n"
                return ""
            with patch.object(module,"run",side_effect=inspect) as run:
                with self.assertRaisesRegex(ValueError,"FreeRDP.txt"):
                    module.bundle(contents.parent,"arm64")
                (contents/"Resources/licenses").mkdir(parents=True)
                (contents/"Resources/licenses/FreeRDP.txt").touch()
                module.bundle(contents.parent,"arm64")
                run.assert_any_call("install_name_tool","-delete_rpath","@loader_path/../lib",
                                    "-id","@rpath/libfreerdp3.3.dylib",library.resolve())

    def test_linux_packages(self):
        module = tool("linux-packages")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            tree = root/"tree"
            for name, text in (("usr/bin/FluxDesk","program"),("usr/lib/fluxdesk/libfluxnet.so","library!"),("usr/share/doc/fluxdesk/README.md","read")):
                (tree/name).parent.mkdir(parents=True,exist_ok=True)
                (tree/name).write_text(text)
            (tree/"usr/bin/FluxDesk").chmod(0o755)
            def inside(data):
                self.assertTrue(data.startswith(b"!<arch>\ndebian-binary   "))
                parts, at = {}, 8
                while at<len(data):
                    size = int(data[at+48:at+58])
                    parts[data[at:at+16].decode().strip()] = data[at+60:at+60+size]
                    at += 60+size+size%2
                return parts
            def about(parts):
                return tarfile.open(fileobj=io.BytesIO(parts["control.tar.gz"])).extractfile("./control").read().decode()
            for lite, own, other in (False,"fluxdesk","fluxdesk-lite"), (True,"fluxdesk-lite","fluxdesk"):
                for n in "a", "b":
                    module.deb(tree,root/n,"1.2.3","aarch64",lite,"libc6 (>= 2.38), libegl1")
                data = (root/"a").read_bytes()
                self.assertEqual(data,(root/"b").read_bytes())
                parts = inside(data)
                self.assertEqual([*parts],["debian-binary","control.tar.gz","data.tar.gz"])
                control = tarfile.open(fileobj=io.BytesIO(parts["control.tar.gz"]))
                text = about(parts)
                for line in (f"Package: {own}\n","Architecture: arm64\n",f"Conflicts: {other}\n","Depends: libc6 (>= 2.38), libegl1, libgles2,"):
                    self.assertIn(line,text)
                for name in "postinst", "prerm", "postrm":
                    self.assertEqual(control.getmember("./"+name).mode,0o755)
                    if os.name!="nt":
                        subprocess.run(["sh","-n"],input=control.extractfile("./"+name).read(),check=True)
                self.assertIn(f"systemctl try-restart {own}-login.service",control.extractfile("./postinst").read().decode())
                self.assertNotIn("read ",control.extractfile("./postinst").read().decode())
                files = tarfile.open(fileobj=io.BytesIO(parts["data.tar.gz"]))
                self.assertEqual(files.extractfile("./usr/bin/FluxDesk").read(),b"program")
                self.assertEqual(files.extractfile("./usr/share/fluxdesk/package").read(),b"deb\n") # src/update.cpp asks for it.
                self.assertEqual({(m.uname,m.gname,m.uid) for m in files},{("root","root",0)})
                self.assertIn("\nVersion: 1.2.3\n",text)
                spec = module.spec("1.2.3",lite)
                for line in (f"Name: {own}\n",f"Conflicts: {other}\n","Requires: libEGL.so.1()(64bit)\n","%preun\nif [ $1 -eq 0 ]"):
                    self.assertIn(line,spec)
            # Built again under the same number, both have to count as newer.
            with patch.dict(module.BUILDS,{"1.2.3":2}):
                module.deb(tree,root/"a","1.2.3","aarch64",False,"libc6 (>= 2.38)")
                self.assertIn("\nVersion: 1.2.3-2\n",about(inside((root/"a").read_bytes())))
                self.assertIn("Version: 1.2.3\nRelease: 2\n",module.spec("1.2.3",False))
            self.assertIn("Version: 1.2.3\nRelease: 1\n",module.spec("1.2.3",False))
            # The names that the app itself uses for its service and its store.
            source = (ROOT/"src/loginlinux.cpp").read_text(encoding="utf-8")
            self.assertIn('return shortName()+"-login.service"',source)
            self.assertIn('"/var/lib/"+shortName()',source)

    def test_changed_crates_go_along(self):
        changed = re.findall(r'path = "\.\./third_party/([\w-]+)"',(ROOT/"net/Cargo.toml").read_text(encoding="utf-8"))
        self.assertIn("russh",changed)
        copied = re.search(r"cp -R third_party/\{(.*?)\}",(ROOT/"packaging/flatpak.sh").read_text(encoding="utf-8"))[1].split(",")
        self.assertEqual(set(changed)-set(copied),set())
        archive = (ROOT/"packaging/source-archives.py").read_text(encoding="utf-8")
        for crate in changed:
            self.assertIn(f'"{crate}"',archive)

    def test_appimage_libraries(self):
        module = tool("appimage")
        answer = ("\tlinux-vdso.so.1 (0x0000ffff)\n\tlibQt6Core.so.6 => /qt/lib/libQt6Core.so.6 (0x00001)\n\tlibc.so.6 => /lib/libc.so.6 (0x00001)\n"
                  "\tlibodd.so.2 => not found\n\t/lib/ld-linux-aarch64.so.1 (0x0000)\n")
        self.assertEqual(module.linked(answer),[("libQt6Core.so.6","/qt/lib/libQt6Core.so.6"),("libc.so.6","/lib/libc.so.6"),("libodd.so.2",None)])
        for name in "libc.so.6", "libEGL.so.1", "libX11-xcb.so.1", "libnss_dns.so.2", "libpipewire-0.3.so.0", "libwayland-client.so.0", "ld-linux-x86-64.so.2":
            self.assertTrue(module.SYSTEM.match(name),name)
        for name in "libQt6Core.so.6", "libssl.so.3", "libcrypto.so.3", "libavcodec.so.60", "libxcb-cursor.so.0", "libicudata.so.73", "libXtst.so.6":
            self.assertFalse(module.SYSTEM.match(name),name)
        if os.name=="nt":
            return
        # Only libcrypto shows, as Qt loads libssl by itself. Without it, a system with a newer OpenSSL has no TLS.
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            for name in "app/usr/bin/FluxDesk", "app/usr/lib/fluxdesk/libfluxnet.so", "system/libcrypto.so.3", "system/libssl.so.3":
                (root/name).parent.mkdir(parents=True,exist_ok=True)
                (root/name).write_bytes(b"\x7fELF")
            answer = lambda path, folders: f"\tlibcrypto.so.3 => {root}/system/libcrypto.so.3 (0x0001)\n" if path.name=="FluxDesk" else ""
            self.assertEqual(sorted(module.collect(root/"app",root/"qt",answer)),["libcrypto.so.3","libssl.so.3"])
            self.assertTrue((root/"app/usr/lib/libssl.so.3").is_file())

    def test_library_notices(self):
        module = tool("notices")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            read = lambda name: (root/name).read_text(encoding="utf-8") if (root/name).is_file() else None
            files = ["libx264.so.164","libx265.so.199","libavcodec.so.61","libfluxnet.so","libQt6Core.so.6","notes.txt","plugin.so"]
            # Without a list, every library of someone else counts as unknown.
            self.assertEqual(module.lacking(files,read),["libavcodec.so.61","libx264.so.164","libx265.so.199"])
            (root/"Components.txt").write_text("Qt")
            x26 = lambda name: module.Notice(name,"2:0.1\n","GPL-2+","https://example.com/"+name,"Terms of "+name)
            module.write(root,{"libx264.so.164":x26("libx264-164"),"libx265.so.199":x26("lib x/265"),"libavcodec.so.61":module.QT_FFMPEG})
            self.assertEqual(module.lacking(files,read),[])
            text = (root/"libraries/libx264-164.txt").read_text(encoding="utf-8")
            for part in "libx264-164 2:0.1", "License: GPL-2+", "Source: https://example.com/libx264-164", "libx264.so.164", "Terms of libx264-164":
                self.assertIn(part,text)
            self.assertTrue((root/"libraries/lib-x-265.txt").is_file())
            self.assertEqual(module.lacking([*files,"libnew.1.dylib"],read),["libnew.1.dylib"])
            # A text that is gone or empty is none.
            (root/"libraries/lib-x-265.txt").unlink()
            (root/"libraries/libx264-164.txt").write_text(" \n")
            self.assertEqual(module.lacking(files,read),["libx264.so.164","libx265.so.199"])
            with self.assertRaisesRegex(ValueError,"no license text"):
                module.write(root,{"libodd.so.1":module.Notice("odd","1","MIT","https://example.com")})

    @unittest.skipIf(os.name=="nt","These paths are those of Linux.")
    def test_appimage_licenses(self):
        module = tool("appimage")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            def write(name, text=""):
                (root/name).parent.mkdir(parents=True,exist_ok=True)
                (root/name).write_text(text,encoding="utf-8")
                return str(root/name)
            write("etc/os-release",'NAME="Ubuntu"\nID=ubuntu\n')
            write("usr/share/doc/libx264-164/copyright","License: GPL-2+\n On Debian systems see /usr/share/common-licenses/GPL-2.\nLicense: ISC\nLicense: GPL-2+\n")
            write("usr/share/common-licenses/GPL-2","GNU GENERAL PUBLIC LICENSE")
            library, kit = write("lib/libx264.so.164"), root/"kit/lib"
            kept = {library:"libx264-164:amd64, libx264-164:i386: "+library}
            def ask(*command):
                if command[:2]==("dpkg","-S"):
                    return "diversion by dash from: /bin/sh\n"+kept.get(command[2],"")+"\n"
                self.assertEqual(command[-1],"libx264-164:amd64")
                return "libx264-164\tx264\t2:0.164.3108+git31e19f9-1"
            notice = module.notice(library,kit,ask,root)
            self.assertEqual((notice.project,notice.license,notice.source),
                             ("libx264-164","GPL-2+, ISC","https://launchpad.net/ubuntu/+source/x264/2:0.164.3108+git31e19f9-1"))
            self.assertEqual(module.common([notice.text],root),{"GPL-2":"GNU GENERAL PUBLIC LICENSE"})
            # What the Qt kit brings belongs to no package.
            self.assertEqual(module.notice(write("kit/lib/libavcodec.so.61.19.100"),kit,ask,root).see,"Components.txt")
            icu = module.notice(write("kit/lib/libicuuc.so.73.2"),kit,ask,root)
            self.assertEqual((icu.version,icu.source,icu.see),("73.2","https://github.com/unicode-org/icu/tree/release-73-2","ICU.txt"))
            for name in "kit/lib/libodd.so.1", "lib/libodd.so.1":
                with self.assertRaisesRegex(ValueError,"Nobody says which license"):
                    module.notice(write(name),kit,ask,root)
        for name in "ICU.txt", "AppImage-runtime.txt", "libusb.txt":
            self.assertIn(name,(ROOT/"packaging/licenses/Components.txt").read_text(encoding="utf-8"))
        # The runtime that this names is the one that comes along, and so is Qt's ICU.
        self.assertIn("type2-runtime 20251108",(ROOT/"packaging/licenses/AppImage-runtime.txt").read_text(encoding="utf-8"))
        self.assertIn("type2-runtime/releases/download/20251108/",(ROOT/"packaging/appimage.sh").read_text(encoding="utf-8"))

    @unittest.skipIf(os.name=="nt","These paths are those of a Mac.")
    def test_mac_licenses(self):
        module = tool("mac-bundle")
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            def write(name, text=""):
                (root/name).parent.mkdir(parents=True,exist_ok=True)
                (root/name).write_text(text,encoding="utf-8")
                return str(root/name)
            def keg(name, formula, *files):
                write(f"Cellar/{name}/1_2/.brew/{name}.rb",f'class It < Formula\n  desc "Something"\n  homepage "https://example.com"\n{formula}\n  livecheck do\n    url "https://example.com/no"\n')
                for file in files:
                    write(f"Cellar/{name}/1_2/{file}","Terms of "+name)
            keg("ffmpeg",'  url "https://example.com/ffmpeg.tar.xz"\n  sha256 "12"\n  license all_of: [\n    "GPL-3.0-or-later",\n    "ISC",\n  ]\n  head "https://example.com/no"\n',
                "COPYING.GPLv3","LICENSE.md","README.md")
            keg("x264",'  url "https://example.com/x264.git",\n      revision: "b35605a"\n  version "r3222"\n  license "GPL-2.0-or-later"\n',"COPYING")
            keg("odd",'  url "https://example.com/odd.tar.xz"\n  license "MIT"\n',"README.md")
            write("Cellar/ffmpeg/1_2/INSTALL_RECEIPT.json","{}")
            codec = write("Cellar/ffmpeg/1_2/lib/libavcodec.63.dylib","\0--prefix=/somewhere --enable-gpl --enable-libx264\0--enable-nothing")
            x264 = write("Cellar/x264/1_2/lib/libx264.165.dylib")
            write("kit/libavutil.59.dylib")
            write("kit/libodd.1.dylib")
            line = lambda path: f"\t{path} (compatibility version 1.0.0, current version 1.0.0)\n"
            needs = {str(root/"FluxDesk"):line(codec)+line("@rpath/libfluxnet.dylib")+line("/usr/lib/libSystem.B.dylib"),codec:line(codec)+line(x264),x264:line(x264)}
            app = root/"FluxDesk.app"
            for name in "libavcodec.63.dylib", "libx264.165.dylib", "libavutil.59.dylib", "libfluxnet.dylib":
                write("FluxDesk.app/Contents/Frameworks/"+name)
            write("FluxDesk.app/Contents/Resources/licenses/Components.txt","Qt and its FFmpeg")
            with patch.object(module,"run",side_effect=lambda tool,option,path: "binary:\n"+needs.get(path,"")):
                module.notices(app,root/"FluxDesk",[root/"kit"])
                licenses = app/"Contents/Resources/licenses"
                rows = [row.split("    ") for row in (licenses/"Libraries.txt").read_text(encoding="utf-8").splitlines() if row.startswith("lib")]
                self.assertEqual(rows,[["libavcodec.63.dylib","ffmpeg 1","GPL-3.0-or-later, ISC","libraries/ffmpeg.txt","https://example.com/ffmpeg.tar.xz"],
                    ["libavutil.59.dylib","FFmpeg of the Qt kit 7.1","LGPL-2.1-or-later","Components.txt","https://github.com/FFmpeg/FFmpeg/tree/n7.1"],
                    ["libx264.165.dylib","x264 r3222","GPL-2.0-or-later","libraries/x264.txt","https://example.com/x264.git b35605a"]])
                text = (licenses/"libraries/ffmpeg.txt").read_text(encoding="utf-8")
                for part in "formulae.brew.sh/formula/ffmpeg", "Built with --enable-gpl --enable-libx264\n", "COPYING.GPLv3", "LICENSE.md":
                    self.assertIn(part,text)
                self.assertNotIn("README.md",text)
                # No package without a license, and none that nobody knows.
                write("FluxDesk.app/Contents/Frameworks/libodd.1.dylib")
                with self.assertRaisesRegex(ValueError,"Nobody says which license"):
                    module.notices(app,root/"FluxDesk",[root/"kit"])
                needs[x264] += line(write("Cellar/odd/1_2/lib/libodd.1.dylib"))
                with self.assertRaisesRegex(ValueError,"has no license text"):
                    module.notices(app,root/"FluxDesk",[root/"kit"])
                write("FluxDesk.app/Contents/Frameworks/libnobody.1.dylib")
                (app/"Contents/Frameworks/libodd.1.dylib").unlink()
                with self.assertRaisesRegex(ValueError,"nobody says where it is from"):
                    module.notices(app,root/"FluxDesk",[root/"kit"])
                (app/"Contents/Frameworks/libnobody.1.dylib").unlink()
            # The finished package is looked into once more.
            with contextlib.chdir(ROOT):
                verify = tool("verify-release")
            package = root/"FluxDesk-1.2.3-mac-arm64-local.zip"
            def pack(*without):
                write_archive(package,root,[p.relative_to(root) for p in app.rglob("*") if p.is_file() and p.name not in without])
                return verify.without_license(package)
            write("FluxDesk.app/Contents/Info.plist")
            write("FluxDesk.app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore")
            self.assertEqual(pack(),[])
            self.assertEqual(pack("x264.txt"),["libx264.165.dylib"])
            self.assertEqual(pack("Libraries.txt"),["libavcodec.63.dylib","libavutil.59.dylib","libx264.165.dylib"])
            # mac-ci-media.sh builds its own FFmpeg and says so in the same way.
            script = (ROOT/"packaging/mac-ci-media.sh").read_text(encoding="utf-8")
            write("flux-media/.brew/ffmpeg.rb",re.search(r"<<'EOF'\n(.*?\n)EOF\n",script,re.S)[1])
            write("flux-media/LICENSE.md","Terms of FFmpeg")
            own = module.notice(write("flux-media/lib/libavcodec.62.dylib"))
            self.assertEqual((own.version,own.license),("8.1.4 with Opus 1.5.2 inside","LGPL-2.1-or-later, BSD-3-Clause"))
            self.assertEqual(len(own.source.split()),2)
            for address in own.source.split():
                self.assertIn("fetch "+address,script)
            # An OpenSSL that is not from Homebrew.
            self.assertEqual(module.notice(write("openssl/lib/libssl.3.dylib")).see,"OpenSSL.txt")
            # The files of an AppImage begin where the program before them ends.
            image = root/"FluxDesk-1.2.3-linux-x86_64.AppImage"
            head = bytearray(64);head[:5] = b"\x7fELF\x02";head[40:48] = (100).to_bytes(8,"little");head[58:60] = (64).to_bytes(2,"little");head[60:62] = (2).to_bytes(2,"little")
            image.write_bytes(bytes(head).ljust(228,b"x")+b"hsqs")
            self.assertEqual(verify.files_start(image),228)
            image.write_bytes(bytes(head).ljust(229,b"x")+b"hsqs")
            with self.assertRaisesRegex(ValueError,"no AppImage"):
                verify.files_start(image)

    def test_windows_installer(self):
        wix = "{http://wixtoolset.org/schemas/v4/wxs}"
        source = ET.parse(ROOT/"packaging/windows.wxs")
        actions = {action.get("Id"):action for action in source.iter(wix+"CustomAction")}
        order = {custom.get("Action"):custom for custom in source.iter(wix+"Custom")}
        self.assertEqual(set(actions),set(order))
        for action in actions.values():
            self.assertEqual((action.get("FileRef"),action.get("Impersonate")),("Program","no"))
        # Whatever it runs exists in the app.
        code = "".join((ROOT/"src"/name).read_text(encoding="utf-8") for name in ("installer.cpp","commands.cpp"))
        for action in actions.values():
            self.assertIn('"'+action.get("ExeCommand").split()[0]+'"',code)
        text = (ROOT/"packaging/windows.wxs").read_text(encoding="utf-8")
        self.assertIn("--background --for-everyone",text)
        self.assertIn('everyone[]="--for-everyone"',(ROOT/"src/startup.h").read_text(encoding="utf-8"))
        self.assertIn("SOFTWARE\\\\FluxDesk\\\\Installed",(ROOT/"src/update.cpp").read_text(encoding="utf-8"))
        # Everybody's program must not be where everybody can change it.
        self.assertEqual([e.get("Id") for e in source.iter(wix+"StandardDirectory")][0],"ProgramFiles6432Folder")
        self.assertNotIn("INSTALLFOLDER",text)
        # A version that was built again must not end up beside the first one.
        self.assertEqual([e.get("AllowSameVersionUpgrades") for e in source.iter(wix+"MajorUpgrade")],["yes"])

    def test_managed_relay_policy(self):
        root = ROOT/"packaging/PolicyDefinitions"
        policies = ET.parse(root/"FluxDesk.admx")
        labels = ET.parse(root/"en-US/FluxDesk.adml")
        policy = policies.find(".//{*}policy[@name='DirectOnly']")
        self.assertEqual(policy.get("class"), "Machine")
        self.assertEqual(policy.get("key"), r"Software\Policies\FluxDesk")
        self.assertEqual(policy.get("valueName"), "DirectOnly")
        for name, value in (("enabledValue","1"),("disabledValue","0")):
            self.assertEqual(policy.find(f"{{*}}{name}/{{*}}decimal").get("value"), value)
        for key in ("displayName","explainText"):
            name = policy.get(key).removeprefix("$(string.").removesuffix(")")
            self.assertTrue(labels.find(f".//{{*}}string[@id='{name}']").text)

    def test_stable_zip(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            paths = [Path("one"),Path("two")]
            for path in paths:
                (root/path).write_text(str(path))
            write_archive(root/"a.zip",root,paths)
            (root/paths[0]).touch()
            write_archive(root/"b.zip",root,reversed(paths))
            self.assertEqual((root/"a.zip").read_bytes(),(root/"b.zip").read_bytes())

    def test_signed_update(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            package = root/"FluxDesk-win64.zip"
            package.write_bytes(b"sample")
            data = dict(product="FluxDesk",version="0.8.0",sha256={package.name:hashlib.sha256(b"sample").hexdigest()})
            manifest = root/"release.json"
            manifest.write_text(json.dumps(data))
            def openssl(*args):
                subprocess.run(["openssl",*args],check=True,cwd=root,capture_output=True)
            openssl("genpkey","-algorithm","EC","-pkeyopt","ec_paramgen_curve:prime256v1","-out","test.pem")
            openssl("pkey","-in","test.pem","-pubout","-out","public.pem")
            openssl("dgst","-sha256","-sign","test.pem","-out","release.json.sig","release.json")
            def run(current="0.7.0",source="release.json"):
                return subprocess.run([sys.executable,"-B",str(ROOT/"packaging/check-update.py"),"--manifest",source,
                                       "--public-key","public.pem","--current",current,"--package",package.name],
                                      cwd=root,capture_output=True,timeout=20)
            self.assertIn(b"Verified package",run().stdout)
            self.assertNotEqual(run("0.9.0").returncode,0)
            self.assertNotEqual(run(source="http://example.invalid/release.json").returncode,0)
            package.write_bytes(b"modified")
            self.assertNotEqual(run().returncode,0)
            package.write_bytes(b"sample")
            manifest.write_text(json.dumps(data)+" ")
            self.assertNotEqual(run().returncode,0)

    def test_source_archive(self):
        spec = importlib.util.spec_from_file_location("source_archives",ROOT/"packaging/source-archives.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        team, source = ({p.as_posix() for p in files} for files in module.contents())
        cmake = (ROOT/"CMakeLists.txt").read_text(encoding="utf-8")+(ROOT/"mobile/mobile.cmake").read_text(encoding="utf-8")
        used = set(re.findall(r"\btests/[\w/-]+\.\w+",cmake))
        self.assertIn("tests/stats_relay.mjs",used)
        used |= {"packaging/stats-relay/worker.mjs","packaging/stats-relay/wrangler.jsonc",
                 "packaging/android/openssl.sh","packaging/android/openssl.conf","packaging/release-packages.json"}
        # What the README shows has to come with it.
        used |= set(re.findall(r'(?:src|href|srcset)="(docs/[^"#? ]+)',(ROOT/"README.md").read_text(encoding="utf-8")))
        self.assertEqual(sorted(used-source),[])
        self.assertLessEqual(team,source)
        # Also what nobody thought of here: whatever git has or will have.
        self.assertEqual(module.forgotten({Path(name) for name in source}),[])
        if (ROOT/".git").exists() and subprocess.run(["git","ls-files","CMakeLists.txt"],cwd=ROOT,capture_output=True,text=True).stdout.strip():
            self.assertEqual(module.forgotten({Path(name) for name in source-{"lib/hand/net.cpp"}}),["lib/hand/net.cpp"])

    def test_release_format(self):
        spec = importlib.util.spec_from_file_location("release_check",ROOT/"packaging/release-check.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        form = json.loads(module.FORMAT.read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            def write(name, content):
                (root/name).write_bytes(content)
            def sums():
                write("SHA256SUMS.txt","".join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n"
                                              for p in sorted(root.iterdir()) if p.name!="SHA256SUMS.txt").encode())
            self.assertEqual((len(form["packages"]),len(form["installers"])),(14,18))
            for names in form["packages"].values():
                write(names[-1].replace("{version}","1.2.3"),names[-1].encode())
            for name in form["installers"].values():
                write(name.replace("{version}","1.2.3"),name.encode())
            for name in form["phones"].values():
                write(name.replace("{version}","1.2.3"),name.encode())
            for name in form["others"][1:]:
                write(name.replace("{version}","1.2.3"),b"other")
            write("FluxDesk-1.2.3-linux-x86_64.flatpak.sha256",b"sum")
            sums()
            problems, chosen = module.check(root,"1.2.3")
            self.assertEqual((problems,len(chosen)),([],33))
            # What the notes of a release promise.
            text = "\n".join(module.check(root,"1.2.3",signed=True)[0])
            self.assertEqual(text.count("is not notarized"),4)
            self.assertIn("SHA256SUMS.txt.asc: expected a signature",text)
            write("SHA256SUMS.txt.asc",b"-----BEGIN PGP SIGNATURE-----\n\nabc\n-----END PGP SIGNATURE-----\n")
            for name in [n for names in form["packages"].values() for n in names if n.endswith("-local.zip")]:
                (root/name.replace("{version}","1.2.3")).rename(root/name.replace("{version}","1.2.3").replace("-local","-notarized"))
            sums()
            self.assertEqual(module.check(root,"1.2.3",signed=True)[0],[])
            for path in root.glob("*-notarized.zip"):
                path.rename(root/path.name.replace("-notarized","-local"))
            (root/"SHA256SUMS.txt.asc").unlink()
            sums()
            # A build that was left out, a changed file, a name nobody finds and both kinds of one package.
            (root/"FluxDesk-win-arm64.zip").rename(root/"FluxDesk-1.2.3-win-arm64.zip")
            write("FluxDesk-win64.zip",b"changed")
            (root/"FluxDesk-Lite-Setup-win64.exe").unlink()
            write("FluxDesk-1.2.3-win64-unsigned.msix",b"blocked")
            write("FluxDesk-1.2.3-mac-arm64-notarized.zip",b"second")
            text = "\n".join(module.check(root,"1.2.3")[0])
            for part in ("windows-arm64-full: expected FluxDesk-win-arm64.zip, found nothing","windows-x64-full: SHA256SUMS.txt has another checksum",
                         "macos-arm64-full: expected","FluxDesk-1.2.3-win-arm64.zip is not part",
                         "windows-x64-lite-setup: expected FluxDesk-Lite-Setup-win64.exe, found nothing",
                         "FluxDesk-1.2.3-win64-unsigned.msix is not part"):
                self.assertIn(part,text)
            self.assertEqual(len(module.check(root,"1.2.3")[0]),6)
            with self.assertRaises(ValueError):
                module.check(root,"v1.2.3")

    def test_brand_file_names(self):
        # Release scripts keep FluxDesk's names unless a build folder holds a brand's (packaging/brand.py).
        read = lambda name: (ROOT/"packaging"/name).read_text(encoding="utf-8")
        default = 'program=FluxDesk\nif [[ -f "$build/brand/program" ]]; then program=$(<"$build/brand/program"); fi\n'
        for name, uses in (("mac.sh",('app="$stage/$program.app"','ditto "$build/$program.app" "$app"',
                                       '"$app/Contents/MacOS/$program" --check-runtime','archive="$program-$version$suffix-mac-$arch-$label.zip"')),
                           ("linux.sh",('dir="$program-$version-$edition-linux-$(uname -m)"','ln -s "bin/$program" "$stage/$dir/$program"'))):
            text = read(name)
            self.assertIn(default,text)
            for use in uses:
                self.assertIn(use,text)
            self.assertNotIn("FluxDesk.app",text)
            self.assertNotIn("bin/FluxDesk",text)
        self.assertIn("    $program='FluxDesk'\n",read("windows-target.ps1"))
        self.assertIn("    $name=$program\n    if ($IsLite) { $name+='-Lite' }\n",read("windows-target.ps1"))
        for name in "windows.ps1","msix.ps1":
            self.assertNotIn("FluxDesk.exe",read(name))
        self.assertIn('main = contents / "MacOS" / info.get("CFBundleExecutable", "FluxDesk")',read("mac-bundle.py"))
        self.assertIn('#define FLUX_PROGRAM L"FluxDesk.exe"',read("service.cpp"))
        self.assertNotIn('FluxDesk.exe',read("service.cpp").replace('#define FLUX_PROGRAM L"FluxDesk.exe"',""))


if __name__=="__main__":
    unittest.main()
