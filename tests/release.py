"""Exercise local release verification with an ephemeral test key and no network."""
import hashlib
import importlib.util
import json
import plistlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"packaging"))
from archive import write_archive


class Release(unittest.TestCase):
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
            for names in form["packages"].values():
                write(names[-1].replace("{version}","1.2.3"),names[-1].encode())
            for name in form["installers"].values():
                write(name,name.encode())
            for name in form["others"][1:]:
                write(name.replace("{version}","1.2.3"),b"other")
            write("FluxDesk-1.2.3-linux-x86_64.flatpak.sha256",b"sum")
            sums()
            problems, chosen = module.check(root,"1.2.3")
            self.assertEqual((problems,len(chosen)),([],18))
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
