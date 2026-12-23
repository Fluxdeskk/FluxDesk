"""Check renamed-client identities and icons from packaging/brand.py with generated files only."""
import importlib.util
import json
import math
import os
import plistlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("brand", ROOT/"packaging/brand.py")
brand = importlib.util.module_from_spec(spec)
spec.loader.exec_module(brand)
CHANNELS = {0:1, 2:3, 3:1, 4:2, 6:4}


def paeth(a, b, c):
    p = a+b-c
    pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
    return a if pa<=pb and pa<=pc else b if pb<=pc else c


def encode(width, height, color, depth, samples, palette=None, alpha=None, interlace=0, crc=True):
    """A PNG of samples, one per channel and pixel, whose rows use the five filters in turn."""
    channels = CHANNELS[color]
    step = max(1,channels*depth//8)
    raw, prior = b"", None
    for y in range(height):
        values = samples[y*width*channels:(y+1)*width*channels]
        if depth==16:
            line = b"".join(v.to_bytes(2,"big") for v in values)
        elif depth==8:
            line = bytes(values)
        else:
            bits = "".join(format(v,f"0{depth}b") for v in values)
            bits += "0"*(-len(bits)%8)
            line = bytes(int(bits[i:i+8],2) for i in range(0,len(bits),8))
        prior = prior or bytes(len(line))
        kind, out = y%5, bytearray()
        for i, x in enumerate(line):
            a, b, c = line[i-step] if i>=step else 0, prior[i], prior[i-step] if i>=step else 0
            out.append((x-(0,a,b,(a+b)//2,paeth(a,b,c))[kind])&255)
        raw += bytes((kind,))+bytes(out)
        prior = line
    def chunk(kind, body):
        check = zlib.crc32(kind+body)^(0 if crc else 1)
        return len(body).to_bytes(4,"big")+kind+body+check.to_bytes(4,"big")
    header = width.to_bytes(4,"big")+height.to_bytes(4,"big")+bytes((depth,color,0,0,interlace))
    parts = [chunk(b"IHDR",header)]
    if palette is not None:
        parts.append(chunk(b"PLTE",palette))
    if alpha is not None:
        parts.append(chunk(b"tRNS",alpha))
    return brand.SIGNATURE+b"".join(parts)+chunk(b"IDAT",zlib.compress(raw))+chunk(b"IEND",b"")


def disc(size, color=(30,144,255)):
    """RGBA rows of a soft-edged disc on transparency."""
    rows = []
    for y in range(size):
        row = bytearray()
        for x in range(size):
            d = math.hypot(x-size/2+.5,y-size/2+.5)/(size/2)
            row += bytes((*color,max(0,min(255,round(255*(0.95-d)/0.1)))))
        rows.append(bytes(row))
    return rows


def parse(data):
    """Chunks of a PNG, checking every CRC, and its IHDR fields."""
    assert data[:8]==brand.SIGNATURE
    at, kinds = 8, []
    while at<len(data):
        size = int.from_bytes(data[at:at+4],"big")
        kind, body = data[at+4:at+8], data[at+8:at+8+size]
        assert zlib.crc32(kind+body)==int.from_bytes(data[at+8+size:at+12+size],"big")
        kinds.append((kind,body))
        at += 12+size
    assert kinds[0][0]==b"IHDR" and kinds[-1][0]==b"IEND"
    head = kinds[0][1]
    return int.from_bytes(head[:4],"big"), int.from_bytes(head[4:8],"big"), head[8], head[9], head[12]


class Brand(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree,self.folder)

    def brand(self, **fields):
        data = dict(name="Acme & Sons Remote",id="com.example.AcmeRemote",organization="Acme Ltd")
        data.update(fields)
        file = self.folder/"brand.json"
        file.write_text(json.dumps(data),encoding="utf-8")
        return file

    def icon(self, size=128, rows=None):
        path = self.folder/"icon.png"
        path.write_bytes(brand.png(rows or disc(size)))
        return path

    def test_cmake_arguments(self):
        self.icon()
        file = self.brand(icon="icon.png",publisher="CN=Acme Ltd, O=Acme Ltd, L=Basel, C=CH",publisherName="Acme Group")
        result = subprocess.run([sys.executable,"-I",str(ROOT/"packaging/brand.py"),str(file)],capture_output=True,timeout=60)
        self.assertEqual(result.returncode,0,result.stderr)
        lines = result.stdout.decode().splitlines()
        self.assertEqual(lines[0],"-DFLUX_BRAND_NAME=Acme & Sons Remote")
        self.assertIn("-DFLUX_BRAND_ID=com.example.AcmeRemote",lines)
        self.assertIn("-DFLUX_BRAND_MSIX_NAME=com.example.AcmeRemote",lines)
        self.assertIn("-DFLUX_BRAND_PUBLISHER=CN=Acme Ltd, O=Acme Ltd, L=Basel, C=CH",lines)
        self.assertIn("-DFLUX_BRAND_PUBLISHER_NAME=Acme Group",lines)
        self.assertIn("-DFLUX_BRAND_ICON="+(self.folder/"icon.png").resolve().as_posix(),lines)
        # The CMake block reads exactly these names.
        cmake = (ROOT/"CMakeLists.txt").read_text(encoding="utf-8")
        names = re.search(r"\^-D\(FLUX_BRAND_\(([A-Z_|]+)\)\)=",cmake)[1].split("|")
        self.assertEqual(sorted(names),sorted(line.split("=")[0][len("-DFLUX_BRAND_"):] for line in lines))
        defaults = brand.values(self.brand(msixName="Acme.Remote"))
        self.assertEqual((defaults["MSIX_NAME"],defaults["PUBLISHER"],defaults["PUBLISHER_NAME"]),("Acme.Remote","CN=Acme Ltd","Acme Ltd"))
        bad = subprocess.run([sys.executable,"-I",str(ROOT/"packaging/brand.py"),str(self.brand(id="Remote"))],capture_output=True,timeout=60)
        self.assertNotEqual(bad.returncode,0)
        self.assertIn(b"brand.py:",bad.stderr)

    def test_rejected_identities(self):
        long = "com.example."+"a"*40
        for fields, message in ((dict(id="com.example"),"reverse-DNS"),(dict(id="com.1example.App"),"reverse-DNS"),
                                (dict(id="com.exam_ple.App"),"reverse-DNS"),(dict(id="com..example.App"),"reverse-DNS"),
                                (dict(id="io.github.fluxdeskk.Copy"),"own application id"),(dict(id=long),"Set msixName"),(dict(id="com.example.App-"),"Set msixName"),
                                (dict(id="con.example.App"),"reserved"),(dict(msixName="ab"),"3 to 46"),
                                (dict(msixName="Acme_Remote"),"3 to 46"),(dict(msixName="Acme Remote"),"3 to 46"),
                                (dict(msixName=".Acme.Remote"),"3 to 46"),(dict(msixName="Acme.Remote."),"3 to 46"),
                                (dict(msixName="Acme..Remote"),"3 to 46"),(dict(msixName="A"*47),"3 to 46"),
                                (dict(msixName="NUL"),"reserved"),(dict(msixName="lpt1.Remote"),"reserved"),
                                (dict(msixName="FluxDesk.Desktop"),"own package"),(dict(msixName=7),"a string"),
                                (dict(publisher='CN="Acme"'),"certificate subject"),(dict(publisher="CN=Acme, Inc."),"certificate subject"),
                                (dict(publisher="O=Acme"),"certificate subject"),(dict(publisher="CN=Acme, CN=Other"),"certificate subject"),
                                (dict(publisher="CN=Acme<script>"),"certificate subject"),(dict(publisher="CN=$(calc)"),"certificate subject"),
                                (dict(publisher="CN=Acme`"),"certificate subject"),(dict(publisher="CN=Acme; O=x"),"certificate subject"),
                                (dict(publisher="CN=Acme\nO=x"),"certificate subject"),(dict(publisher="CN=Acme,O=x"),"certificate subject"),
                                (dict(publisher="cn=Acme"),"certificate subject"),(dict(publisher="XX=1, CN=Acme"),"certificate subject"),
                                (dict(publisher="CN= Acme"),"certificate subject"),(dict(publisher="CN=Acme@example.org"),"certificate subject"),
                                (dict(publisher="CN="+"a"*260),"certificate subject"),(dict(publisher="CN=Acme+O=x"),"certificate subject"),
                                (dict(organization="Acme, Inc"),"set publisher"),(dict(publisherName="Acme|Group"),"publisherName"),
                                (dict(name="Flux Desk Pro"),"must not contain FluxDesk"),(dict(name="ＦｌｕｘＤｅｓｋ"),"must not contain FluxDesk"),
                                (dict(unknown=1),"unknown key")):
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError,re.escape(message)):
                brand.values(self.brand(**fields))
        self.assertEqual(brand.values(self.brand(organization="Acme, Inc",publisher="CN=Acme Inc"))["PUBLISHER"],"CN=Acme Inc")
        self.assertEqual(brand.values(self.brand(id=long,msixName="Acme.Remote"))["MSIX_NAME"],"Acme.Remote")

    def test_decode_formats(self):
        width, height = 13, 5
        def gray(depth):
            top = (1<<depth)-1
            values = [(x*7+y*3)%(top+1) for y in range(height) for x in range(width)]
            return values, [bytes((v*255//top,)*3+(255,)) for v in values] if depth<=8 else \
                   [bytes((v>>8,)*3+(255,)) for v in values]
        cases = []
        for depth in (1,2,4,8,16):
            values, pixels = gray(depth)
            cases.append((f"gray {depth}",0,depth,values,pixels,None,None))
        for depth in (8,16):
            top = (1<<depth)-1
            px = [((x*37+y)%top,(x*11)%top,(y*53)%top,(x*y*5)%top) for y in range(height) for x in range(width)]
            hi = (lambda v: v>>8) if depth==16 else (lambda v: v)
            cases.append((f"rgba {depth}",6,depth,[v for p in px for v in p],[bytes(map(hi,p)) for p in px],None,None))
            cases.append((f"rgb {depth}",2,depth,[v for p in px for v in p[:3]],[bytes(map(hi,p[:3]))+b"\xff" for p in px],None,None))
            cases.append((f"gray alpha {depth}",4,depth,[v for p in px for v in (p[0],p[3])],
                          [bytes((hi(p[0]),)*3+(hi(p[3]),)) for p in px],None,None))
        for depth in (1,2,4,8):
            entries = min(1<<depth,12)
            palette = bytes(v for i in range(entries) for v in (i*20,255-i*20,i*7))
            alpha = bytes(i*30 for i in range(entries//2))
            values = [(x+y)%entries for y in range(height) for x in range(width)]
            pixels = [palette[3*v:3*v+3]+bytes((alpha[v] if v<len(alpha) else 255,)) for v in values]
            cases.append((f"palette {depth}",3,depth,values,pixels,palette,alpha))
        for name, color, depth, values, pixels, palette, alpha in cases:
            with self.subTest(name):
                w, h, rows = brand.decode(encode(width,height,color,depth,values,palette,alpha))
                self.assertEqual((w,h),(width,height))
                self.assertEqual(b"".join(rows),b"".join(pixels))

    def test_rejected_images(self):
        rgba = [7]*(4*13*5)
        for data, message in ((encode(13,5,6,8,rgba,interlace=1),"interlaced"),(encode(13,5,6,8,rgba,crc=False),"damaged"),
                              (encode(13,5,6,8,rgba)[:-30],"ends early"),(encode(13,5,2,4,rgba[:13*5*3]),"invalid header"),
                              (encode(13,5,2,8,rgba[:13*5*3],alpha=b"\0\0\0\0\0\0"),"alpha channel"),
                              (encode(13,5,3,8,[3]*65,palette=b"\0"*9),"outside its palette"),
                              (encode(13,5,3,8,[0]*65),"invalid palette"),(b"GIF89a"+b"\0"*40,"not a PNG")):
            with self.subTest(message), self.assertRaisesRegex(ValueError,message):
                brand.decode(data)
        broken = bytearray(encode(13,5,6,8,rgba))
        idat = broken.index(b"IDAT")
        broken[idat+6] ^= 0xff
        body = bytes(broken[idat+4:idat+4+int.from_bytes(broken[idat-4:idat],"big")])
        broken[idat+4+len(body):idat+8+len(body)] = zlib.crc32(b"IDAT"+body).to_bytes(4,"big")
        with self.assertRaisesRegex(ValueError,"damaged image data"):
            brand.decode(bytes(broken))
        # The brand check refuses what the icon writer cannot read, before any build starts.
        for data, message in ((encode(64,64,6,8,[0]*(4*64*64),interlace=1),"interlaced"),(encode(64,32,6,8,[0]*(4*64*32)),"square")):
            (self.folder/"icon.png").write_bytes(data)
            with self.subTest(message), self.assertRaisesRegex(ValueError,message):
                brand.values(self.brand(icon="icon.png"))

    def test_scaling(self):
        solid = [bytes((200,100,50,255))*64]*64
        for size, rows in brand.scaled([brand.premultiply(r) for r in solid],(16,20,50,64,150)).items():
            self.assertEqual({brand.straight(r) for r in rows},{bytes((200,100,50,255))*size},size)
        # Transparent black beside opaque white: averaged edges stay white instead of turning gray.
        half = [bytes(4)*33+b"\xff"*124]*64
        for size, rows in brand.scaled([brand.premultiply(r) for r in half],(20,50,150)).items():
            edge = [brand.straight(r)[4*x:4*x+4] for r in rows for x in range(size)]
            self.assertTrue(any(0<p[3]<255 for p in edge),size)
            self.assertTrue(all(p[:3]==b"\xff\xff\xff" for p in edge if p[3]),size)

    def test_icons(self):
        icon = self.icon(96)
        first, second = self.folder/"one", self.folder/"two"
        brand.render(icon,first)
        brand.render(icon,second)
        names = sorted(p.name for p in first.iterdir())
        self.assertEqual(names,sorted([f"icon-{n}.png" for n in brand.HICOLOR]+[f"Tile{n}.png" for n in brand.TILES]
                                      +["AppIcon.ico","AppIcon.icns","stamp"]))
        for name in names:
            self.assertEqual((first/name).read_bytes(),(second/name).read_bytes(),name)
        for name, size in [(f"icon-{n}.png",n) for n in brand.HICOLOR]+[(f"Tile{n}.png",n) for n in brand.TILES]:
            data = (first/name).read_bytes()
            self.assertEqual(parse(data),(size,size,8,6,0),name)
            self.assertEqual(brand.decode(data)[:2],(size,size))
        ico = (first/"AppIcon.ico").read_bytes()
        self.assertEqual(ico[:6],bytes((0,0,1,0,len(brand.ICO),0)))
        for index, size in enumerate(brand.ICO):
            entry = ico[6+16*index:22+16*index]
            length, offset = int.from_bytes(entry[8:12],"little"), int.from_bytes(entry[12:16],"little")
            self.assertEqual((entry[0],entry[1],entry[4:8]),(size%256,size%256,bytes((1,0,32,0))))
            self.assertEqual(parse(ico[offset:offset+length])[:2],(size,size))
        self.assertEqual(offset+length,len(ico))
        icns = (first/"AppIcon.icns").read_bytes()
        self.assertEqual((icns[:4],int.from_bytes(icns[4:8],"big")),(b"icns",len(icns)))
        at, kinds = 8, []
        while at<len(icns):
            kind, length = icns[at:at+4].decode(), int.from_bytes(icns[at+4:at+8],"big")
            kinds.append((kind,parse(icns[at+8:at+length])[0]))
            at += length
        self.assertEqual(kinds,list(brand.ICNS))
        # The stamp skips the work while nothing changed.
        before = (first/"Tile44.png").stat().st_mtime_ns
        brand.render(icon,first)
        self.assertEqual((first/"Tile44.png").stat().st_mtime_ns,before)

    @unittest.skipUnless(shutil.which("iconutil"),"iconutil is only on macOS")
    def test_iconutil(self):
        folder = self.folder/"mac"
        brand.render(self.icon(64),folder,shutil.which("iconutil"))
        icns = (folder/"AppIcon.icns").read_bytes()
        self.assertEqual((icns[:4],int.from_bytes(icns[4:8],"big")),(b"icns",len(icns)))
        back = self.folder/"back.iconset"
        subprocess.run(["iconutil","-c","iconset","-o",str(back),str(folder/"AppIcon.icns")],check=True,capture_output=True,timeout=60)
        self.assertIn("icon_512x512@2x.png",{p.name for p in back.iterdir()})

    def test_assets(self):
        self.icon(64)
        out = self.folder/"build/brand"
        brand.assets(self.brand(icon="icon.png",publisherName="Acme Group"),out)
        self.assertEqual(json.loads((out/"msix.json").read_text(encoding="utf-8")),
                         dict(name="com.example.AcmeRemote",publisher="CN=Acme Ltd",displayName="Acme & Sons Remote",publisherName="Acme Group"))
        header = (out/"brandrc.h").read_text(encoding="utf-8")
        self.assertIn('#define FLUX_RC_PRODUCT "Acme & Sons Remote"\n',header)
        self.assertIn('#define FLUX_RC_PRODUCT_LITE "Acme & Sons Remote Lite"\n',header)
        self.assertIn('#define FLUX_RC_COMPANY "Acme Ltd"\n',header)
        self.assertIn(f'#define FLUX_RC_ICON "{(out/"icons/AppIcon.ico").resolve().as_posix()}"\n',header)
        template = (ROOT/"packaging/linux/io.github.fluxdeskk.FluxDesk.desktop").read_text(encoding="utf-8").splitlines()
        entry = (out/"com.example.AcmeRemote.desktop").read_text(encoding="utf-8").splitlines()
        self.assertEqual(len(entry),len(template))
        self.assertEqual([a for a, b in zip(entry,template) if a!=b],
                         ["Name=Acme & Sons Remote","Exec=AcmeSonsRemote %u","Icon=com.example.AcmeRemote"])
        self.assertEqual((out/"program").read_text(encoding="utf-8"),"AcmeSonsRemote\n")
        self.assertTrue((out/"com.example.AcmeRemote.metainfo.xml.in").is_file())
        self.assertIn("MimeType=x-scheme-handler/flux;",entry)
        # Without an icon the files lose theirs, and a new id replaces the old entry.
        brand.assets(self.brand(id="org.example.Desk"),out)
        self.assertFalse((out/"icons").exists())
        self.assertNotIn("FLUX_RC_ICON",(out/"brandrc.h").read_text(encoding="utf-8"))
        self.assertEqual(sorted(p.name for p in out.glob("*.desktop")),["org.example.Desk.desktop"])
        self.assertEqual(sorted(p.name for p in out.glob("*.metainfo.xml.in")),["org.example.Desk.metainfo.xml.in"])
        # CMake removes what packaging scripts read when a build folder loses its brand.
        cmake = (ROOT/"CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('"${CMAKE_CURRENT_BINARY_DIR}/brand/msix.json" "${CMAKE_CURRENT_BINARY_DIR}/brand/program")',cmake)
        self.assertIn('"${CMAKE_CURRENT_BINARY_DIR}/brand/*.metainfo.xml.in")',cmake)

    def test_info_plist(self):
        template = (ROOT/"packaging/Info.plist").read_text(encoding="utf-8")
        self.assertEqual(set(re.findall(r"\$\{(\w+)\}",template)),
                         {"FLUX_BUNDLE_ID","FLUX_BUNDLE_NAME","FLUX_BUNDLE_ICON","FLUX_MADE_BY","PROJECT_VERSION","CMAKE_OSX_DEPLOYMENT_TARGET",
                          "MACOSX_BUNDLE_EXECUTABLE_NAME","FLUX_BUNDLE_EDITION"})
        cmake = (ROOT/"CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('string(REPLACE "&" "&amp;" FLUX_BUNDLE_NAME "${FLUX_BRAND_NAME}")',cmake)
        # CMake names the bundle and its executable after OUTPUT_NAME, which only a brand sets.
        self.assertIn('if(flux_branded)\n  # The executable, the macOS bundle and the packages take the brand\'s file name.\n'
                      '  set_target_properties(FluxDesk PROPERTIES OUTPUT_NAME "${FLUX_BRAND_FILE_NAME}")\nendif()',cmake)
        def render(bundle, name, icon, program="FluxDesk"):
            values = dict(FLUX_BUNDLE_ID=bundle,FLUX_BUNDLE_NAME=name.replace("&","&amp;"),FLUX_BUNDLE_ICON=icon,
                          PROJECT_VERSION="1.0.0",CMAKE_OSX_DEPLOYMENT_TARGET="13.0",MACOSX_BUNDLE_EXECUTABLE_NAME=program,
                          FLUX_BUNDLE_EDITION="full",FLUX_MADE_BY="Based on FluxDesk by TLK Industries")
            return plistlib.loads(re.sub(r"\$\{(\w+)\}",lambda m: values[m[1]],template).encode())
        own = render("local.fluxdesk.desktop","FluxDesk","FluxDesk.icns")
        self.assertEqual((own["CFBundleIdentifier"],own["CFBundleName"],own["CFBundleDisplayName"],own["CFBundleIconFile"],
                          own["CFBundleExecutable"]),("local.fluxdesk.desktop","FluxDesk","FluxDesk","FluxDesk.icns","FluxDesk"))
        self.assertEqual(own["CFBundleURLTypes"][0]["CFBundleURLName"],"local.fluxdesk.desktop.invitation")
        named = brand.values(self.brand())
        other = render(named["ID"],named["NAME"],"AppIcon.icns",named["FILE_NAME"])
        self.assertEqual((other["CFBundleIdentifier"],other["CFBundleName"],other["CFBundleDisplayName"],other["CFBundleExecutable"]),
                         ("com.example.AcmeRemote","Acme & Sons Remote","Acme & Sons Remote","AcmeSonsRemote"))
        self.assertEqual(other["CFBundleURLTypes"][0]["CFBundleURLName"],"com.example.AcmeRemote.invitation")

    @staticmethod
    def desktop_keys(text):
        """A desktop entry's keys, checked against the rules desktop-file-validate applies to these files."""
        lines = text.splitlines()
        assert lines[0]=="[Desktop Entry]", lines[0]
        keys = {}
        for line in lines[1:]:
            if line and not line.startswith("#"):
                match = re.fullmatch(r"([A-Za-z0-9-]+(?:\[[^\]]+\])?)=(.*)",line)
                assert match and match[1] not in keys, line
                keys[match[1]] = match[2]
        assert keys["Type"]=="Application" and keys["Name"] and keys["Exec"], keys
        assert all(keys[key].endswith(";") for key in ("Categories","MimeType","Keywords")), keys
        return keys

    @staticmethod
    def flatpak_id(app):
        """Flatpak's application id rules, which also suit desktop file ids and D-Bus names."""
        parts = app.split(".")
        return (len(app)<=255 and len(parts)>=3 and all(re.fullmatch(r"[A-Za-z_][A-Za-z0-9_-]*",part) for part in parts)
                and not any("-" in part for part in parts[:-1]))

    def test_file_names(self):
        self.assertEqual(brand.values(self.brand())["FILE_NAME"],"AcmeSonsRemote")
        self.assertEqual(brand.values(self.brand(fileName="Acme-Remote2"))["FILE_NAME"],"Acme-Remote2")
        for bad in "2Remote","Acme Remote","Acme_Remote","Remote-","Acme.Remote","Flux-Remote","fluxdeskplus","CON","nul","A"*41,"":
            with self.subTest(fileName=bad), self.assertRaises(ValueError):
                brand.values(self.brand(fileName=bad))
        # A name that gives no usable file name asks for one.
        with self.assertRaisesRegex(ValueError,"Set fileName"):
            brand.values(self.brand(name="3D Remote"))
        self.assertEqual(brand.values(self.brand(name="3D Remote",fileName="ThreeD"))["FILE_NAME"],"ThreeD")
        # The id is also the Flatpak id, which allows dashes in its last part only.
        self.assertEqual(brand.values(self.brand(id="com.example.Acme-Remote"))["ID"],"com.example.Acme-Remote")
        self.assertTrue(self.flatpak_id("com.example.Acme-Remote"))
        for bad in "com.my-company.Remote","com.example.Remote_1","com.example","com.1example.Remote":
            with self.subTest(id=bad), self.assertRaises(ValueError):
                brand.values(self.brand(id=bad))

    def test_linux_files(self):
        self.icon()
        out = self.folder/"brand"
        brand.assets(self.brand(icon="icon.png",fileName="AcmeRemote"),out)
        app = "com.example.AcmeRemote"
        self.assertTrue(self.flatpak_id(app) and self.flatpak_id("io.github.fluxdeskk.FluxDesk"))
        own = self.desktop_keys((ROOT/"packaging/linux/io.github.fluxdeskk.FluxDesk.desktop").read_text(encoding="utf-8"))
        keys = self.desktop_keys((out/(app+".desktop")).read_text(encoding="utf-8"))
        self.assertEqual((keys["Name"],keys["Exec"],keys["Icon"]),("Acme & Sons Remote","AcmeRemote %u",app))
        same = lambda entry: {key:value for key, value in entry.items() if key not in ("Name","Exec","Icon")}
        self.assertEqual(same(keys),same(own))
        text = (out/(app+".metainfo.xml.in")).read_text(encoding="utf-8")
        filled = text.replace("@app_id@",app).replace("@PROJECT_VERSION@","1.0.0").replace("@FLUX_BUILD_DATE@","2026-12-21")
        self.assertNotIn("@",filled)
        xml = ElementTree.fromstring(filled.encode())
        self.assertEqual((xml.findtext("id"),xml.findtext("name"),xml.find("developer").get("id"),xml.findtext("developer/name"),
                          xml.findtext("launchable"),xml.find("releases/release").get("version"),xml.findtext("project_license")),
                         (app,"Acme & Sons Remote","com.example","Acme Ltd",app+".desktop","1.0.0","AGPL-3.0-only"))
        self.assertIn("<name>Acme &amp; Sons Remote</name>",text)
        # FluxDesk's links and screenshots go, and FluxDesk appears only as the base it is.
        self.assertEqual((xml.findall("url"),xml.findall("screenshots")),([],[]))
        self.assertEqual(xml.findall("description/p")[-1].text,"Acme & Sons Remote is based on FluxDesk.")
        self.assertNotIn("fluxdesk",filled.replace("is based on FluxDesk.","").casefold())

    def test_flatpak_names(self):
        if os.name=="nt" or not shutil.which("bash"):
            self.skipTest("needs bash")
        version = re.search(r"project\(FluxDesk VERSION ([\d.]+)",(ROOT/"CMakeLists.txt").read_text(encoding="utf-8"))[1]
        env = {key:value for key, value in os.environ.items() if key!="FLUX_BRAND_FILE"}
        def names(**extra):
            result = subprocess.run([shutil.which("bash"),str(ROOT/"packaging/flatpak.sh"),"--dry-run"],
                                    capture_output=True,text=True,timeout=60,env={**env,**extra})
            return result.returncode, dict(line.split("=",1) for line in result.stdout.splitlines()), result.stderr
        self.assertEqual(names(),(0,dict(id="io.github.fluxdeskk.FluxDesk",command="FluxDesk",
                                          bundle=f"FluxDesk-{version}-linux-<arch>.flatpak"),""))
        self.icon()
        code, found, error = names(FLUX_BRAND_FILE=str(self.brand(icon="icon.png",fileName="AcmeRemote")))
        self.assertEqual((code,found),(0,dict(id="com.example.AcmeRemote",command="AcmeRemote",
                                               bundle=f"AcmeRemote-{version}-linux-<arch>.flatpak")),error)
        code, _, error = names(FLUX_BRAND_FILE=str(self.brand()))
        self.assertEqual(code,1)
        self.assertIn("Add an icon",error)

    def test_msix_manifest(self):
        template = re.search(r'\$manifest=@"\n(.*?)\n"@',(ROOT/"packaging/msix.ps1").read_text(encoding="utf-8"),re.S)[1]
        target = (ROOT/"packaging/windows-target.ps1").read_text(encoding="utf-8")
        self.assertIn("$program='FluxDesk'",target)
        self.assertIn(r"if ($program -cnotmatch '^[A-Za-z][A-Za-z0-9-]{0,39}\z')",target)
        def render(identity, publisher, display, publisher_name, program):
            escape = lambda text: (text.replace("&","&amp;").replace("<","&lt;").replace(">","&gt;")
                                   .replace('"',"&quot;").replace("'","&apos;"))  # SecurityElement.Escape
            values = {"$identity":identity,"$Publisher":escape(publisher),"$version":"1.0.0","$($target.Architecture)":"x64",
                      "$DisplayName":escape(display),"$PublisherName":escape(publisher_name),
                      "$($target.Program -replace '-','')":program.replace("-",""),"$($target.Program)":program}
            text = re.sub("|".join(map(re.escape,sorted(values,key=len,reverse=True))),lambda match: values[match[0]],template)
            self.assertNotIn("$",text)
            return ElementTree.fromstring(text.encode())
        space = {"m":"http://schemas.microsoft.com/appx/manifest/foundation/windows10"}
        def names(xml):
            application = xml.find("m:Applications/m:Application",space)
            return (xml.find("m:Identity",space).get("Name"),xml.findtext("m:Properties/m:DisplayName",namespaces=space),
                    application.get("Id"),application.get("Executable"))
        own = render("FluxDesk.Desktop","CN=FluxDesk Preview","FluxDesk","FluxDesk","FluxDesk")
        self.assertEqual(names(own),("FluxDesk.Desktop","FluxDesk","FluxDesk","FluxDesk.exe"))
        named = brand.values(self.brand(fileName="Acme-Remote"))
        other = render(named["MSIX_NAME"],named["PUBLISHER"],named["NAME"],named["PUBLISHER_NAME"],named["FILE_NAME"])
        self.assertEqual(names(other),("com.example.AcmeRemote","Acme & Sons Remote","AcmeRemote","Acme-Remote.exe"))
        # The manifest schema's rules for package names and application ids.
        for xml in own, other:
            name, _, app, _ = names(xml)
            self.assertRegex(name,r"^[A-Za-z0-9.-]{3,50}$")
            self.assertTrue(len(app)<=64 and re.fullmatch(r"[A-Za-z][A-Za-z0-9]*(\.[A-Za-z][A-Za-z0-9]*)*",app),app)


if __name__=="__main__":
    unittest.main()
