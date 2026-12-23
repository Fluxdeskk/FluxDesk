"""Check the brand file of a renamed FluxDesk client and print its CMake arguments.

python3 -I packaging/brand.py brand.json                  prints the CMake arguments
python3 -I packaging/brand.py --assets FOLDER brand.json  writes the MSIX identity, Windows resource names,
                                                          Linux desktop entry and icons into FOLDER
"""
from array import array
import hashlib
import ipaddress
from itertools import accumulate, repeat
import json
from operator import add, floordiv, itemgetter, mul, rshift
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unicodedata
import zlib
from xml.etree import ElementTree

FIELDS = dict(name=str, id=str, organization=str, accent=str, workspace=str, lockWorkspace=bool, relays=list, icon=str,
              msixName=str, publisher=str, publisherName=str, fileName=str)
# CMake splits the output into a list, so no brackets, and pastes it into C++ string literals.
UNSAFE = '"\\;$@`[]'
# The name and organization also name settings folders.
FOLDER = UNSAFE+'/:*?<>|'
DEVICE = r"(?i)(con|prn|aux|nul|com[1-9]|lpt[1-9])(\..*)?"
# Attribute types of an MSIX Publisher, which must equal the subject of the signing certificate.
SUBJECT = {"CN","L","O","OU","C","S","STREET","T","G","I","SN","DC","SERIALNUMBER","Description","PostalCode","POBox",
           "Phone","X21Address","dnQualifier"}
# Plain attribute values: no quoting or escapes, so a subject passes unchanged through CMake, JSON and XML.
PLAIN = re.compile(r"[^\s,+=\"<>#;\\$@`\[\]]([^,+=\"<>#;\\$@`\[\]]*[^\s,+=\"<>#;\\$@`\[\]])?")
SIGNATURE = b"\x89PNG\r\n\x1a\n"
# The bit depths the PNG specification allows for each color type, and its channels.
DEPTHS = {0:(1,2,4,8,16), 2:(8,16), 3:(1,2,4,8), 4:(8,16), 6:(8,16)}
CHANNELS = {0:1, 2:3, 3:1, 4:2, 6:4}
# Linux hicolor sizes, the tiles packaging/msix.ps1 packs and the images packaging/icons.cpp puts in .ico and .icns.
HICOLOR = (16, 22, 24, 32, 48, 64, 128, 256, 512)
TILES = (44, 50, 150)
ICO = (16, 20, 24, 32, 40, 48, 64, 128, 256)
ICNS = (("icp4",16),("icp5",32),("icp6",64),("ic07",128),("ic08",256),("ic09",512),("ic10",1024),
        ("ic11",32),("ic12",64),("ic13",256),("ic14",512))
ICONSET = (("16x16",16),("16x16@2x",32),("32x32",32),("32x32@2x",64),("128x128",128),("128x128@2x",256),
           ("256x256",256),("256x256@2x",512),("512x512",512),("512x512@2x",1024))
SIZES = sorted({*HICOLOR, *TILES, *ICO, *(size for _, size in ICNS)})
# Premultiplied samples stay below 2**32 until the last division.
WORD = "I" if array("I").itemsize>=4 else "L"
# The filter heuristic of libpng: small signed differences compress best.
COST = bytes(min(value,256-value) for value in range(256))


def unique(pairs):
    keys = [key for key,_ in pairs]
    for key in keys:
        if keys.count(key)>1:
            raise ValueError(f"duplicate key {key!r}")
    return dict(pairs)


def safe(value, what, unsafe=UNSAFE):
    if not value.isprintable() or any(c in unsafe for c in value):
        raise ValueError(f"{what} must not contain control characters or any of {unsafe}")
    return value


def label(value, what, limit):
    value = safe(value.strip(), what, FOLDER)
    if not 0 < len(value) <= limit:
        raise ValueError(f"{what} needs 1 to {limit} characters")
    if value[0]=="." or value[-1]=="." or re.fullmatch(DEVICE,value):
        raise ValueError(f"{what} is not usable as a folder name")
    return value


def origin(value, what, relay=False):
    # The rules of configured() in net/src/lib.rs: https, a host, no user, query or fragment and
    # no path but "/". Plain characters only, as CMake quotes relays for sh and cmd.
    match = re.fullmatch(r"(?i)https://([a-z0-9.-]+)(?::([0-9]{1,5}))?/?",value)
    if not match:
        raise ValueError(f"{what} must be an origin such as https://host or https://host:port")
    host, port = match[1].lower(), int(match[2] or 443)
    name = host[:-1] if relay and host.endswith(".") else host  # Relays may be fully qualified.
    labels = name.split(".")
    try:
        if re.fullmatch(r"[0-9.]+",host):
            valid = str(ipaddress.IPv4Address(host))==host
        else:
            valid = (len(name)<=253 and labels[-1][:1].isalpha() and name.encode().decode("idna")
                     and all(re.fullmatch(r"[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?",part) for part in labels))
    except ValueError:
        valid = False
    if not valid or not 0 < port < 65536:
        raise ValueError(f"{what} has an invalid host or port")
    return "https://"+host+("" if port==443 else f":{port}"), (name,port)


def package(value, what):
    # MSIX allows 3 to 50 letters, digits, dots and dashes, and Lite appends four letters.
    # The name also becomes a folder name, so Windows device names are refused.
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]{1,44}[A-Za-z0-9]",value) or ".." in value:
        raise ValueError(f"{what} needs 3 to 46 letters, digits, dots or dashes, starting and ending with a letter or digit")
    if re.fullmatch(DEVICE,value):
        raise ValueError(f"{what} is a reserved Windows name")
    if value.lower().startswith("fluxdesk."):
        raise ValueError(f"{what} must differ from FluxDesk's own package name")
    return value


def program(value, what):
    # The executable, the macOS bundle, Linux folders and release archives take this name, and the MSIX
    # application id the same without dashes. FluxDesk's helper programs start with Flux.
    if not re.fullmatch(r"[A-Za-z]([A-Za-z0-9-]{0,38}[A-Za-z0-9])?",value):
        raise ValueError(f"{what} needs 1 to 40 letters, digits or dashes, starting with a letter and ending with a letter or digit")
    if re.fullmatch(DEVICE,value):
        raise ValueError(f"{what} is a reserved Windows name")
    if value.casefold().startswith("flux"):
        raise ValueError(f"{what} must not start with Flux, which names FluxDesk and its helper programs")
    return value


def publisher(value, what):
    keys = []
    for part in value.split(", ") if len(value)<=256 else ():
        key, _, text = part.partition("=")
        if key not in SUBJECT or not PLAIN.fullmatch(text) or not text.isprintable():
            break
        keys.append(key)
    else:
        if keys.count("CN")==1:
            return value
    raise ValueError(f"{what} must be a certificate subject such as CN=Example, O=Example Ltd, C=US: one CN, "
                     'attributes separated by a comma and a space, at most 256 characters and none of ,+="<>#;\\$@`[]')


def icon(value, base):
    if not value:
        raise ValueError("icon must name a PNG file")
    try:
        path = (base/value).resolve(strict=True)
        if not path.is_file() or path.stat().st_size>1024*1024:
            raise ValueError("icon must be a file of at most 1 MiB")
        with path.open("rb") as stream:
            head = stream.read(33)
    except OSError as error:
        raise ValueError(f"cannot read icon {value!r}: {error.strerror or error}") from None
    if (len(head)<33 or head[:16]!=SIGNATURE+b"\0\0\0\rIHDR"
            or zlib.crc32(head[12:29])!=int.from_bytes(head[29:],"big")):
        raise ValueError("icon is not a PNG image")
    width, height = int.from_bytes(head[16:20],"big"), int.from_bytes(head[20:24],"big")
    if width!=height or not 64<=width<=1024:
        raise ValueError(f"icon must be square, 64 to 1024 pixels, not {width}x{height}")
    if head[24] not in DEPTHS.get(head[25],()) or head[26] or head[27]:
        raise ValueError("icon is not a valid PNG image")
    if head[28]:
        raise ValueError("icon must not be interlaced. Save it again without Adam7 interlacing")
    return safe(path.as_posix(),"icon path")


def values(file):
    """The brand file, checked, as the values of the FLUX_BRAND_ CMake variables."""
    try:
        data = json.loads(file.read_bytes(),object_pairs_hook=unique)
    except (ValueError,RecursionError) as error:
        raise ValueError(f"not valid JSON: {error}") from None
    if not isinstance(data,dict):
        raise ValueError("expected a JSON object")
    for key, value in data.items():
        if key not in FIELDS:
            raise ValueError(f"unknown key {key!r}")
        if not isinstance(value,FIELDS[key]):
            raise ValueError(f"{key} must be {dict(str='a string',bool='true or false',list='a list')[FIELDS[key].__name__]}")
    for key in "name","id","organization":
        if key not in data:
            raise ValueError(f"{key} is required")
    name = label(data["name"],"name",40)
    if "fluxdesk" in re.sub(r"[^a-z0-9]","",unicodedata.normalize("NFKC",name).casefold()):
        raise ValueError("name must not contain FluxDesk: modified builds given to others need their own name (TRADEMARKS.md)")
    if "fileName" in data:
        files = program(data["fileName"],"fileName")
    else:
        try:
            files = program(re.sub(r"[^A-Za-z0-9-]","",name),"the name without spaces and symbols")
        except ValueError as error:
            raise ValueError(f"{error}. Set fileName for the program and package files") from None
    # The id is also the macOS bundle identifier and the Linux application, desktop file and Flatpak id.
    # Elements that start with a letter and hold only letters and digits suit all of them, D-Bus included.
    # Flatpak allows dashes in the last element only.
    app = data["id"]
    if len(app)>127 or not re.fullmatch(r"[A-Za-z][A-Za-z0-9]*(\.[A-Za-z][A-Za-z0-9]*)+\.[A-Za-z][A-Za-z0-9-]*",app):
        raise ValueError("id must be a reverse-DNS application id such as com.example.Remote, with dashes only in its last part")
    if app.lower().startswith(("io.github.fluxdeskk.","local.fluxdesk.")):
        raise ValueError("id must differ from FluxDesk's own application id")
    organization = label(data["organization"],"organization",64)
    if organization.casefold()=="fluxdesk":
        raise ValueError("organization must not be FluxDesk, so the client keeps its own settings")
    accent = data.get("accent","")
    if "accent" in data and not re.fullmatch(r"#[0-9a-fA-F]{6}",accent):
        raise ValueError("accent must be a #rrggbb color")
    workspace = origin(data["workspace"],"workspace")[0] if "workspace" in data else ""
    lock = data.get("lockWorkspace",False)
    if lock and not workspace:
        raise ValueError("lockWorkspace requires a workspace")
    relays, seen = [], set()
    if "relays" in data:
        if not 1<=len(data["relays"])<=8:
            raise ValueError("relays must list 1 to 8 relay origins")
        for index, value in enumerate(data["relays"],1):
            if not isinstance(value,str):
                raise ValueError(f"relay {index} must be a string")
            url, key = origin(value,f"relay {index}",True)
            if key in seen:
                raise ValueError(f"relay {index} repeats an earlier relay")
            relays.append(url)
            seen.add(key)
    if "msixName" in data:
        msix = package(data["msixName"],"msixName")
    else:
        try:
            msix = package(app,"id")
        except ValueError as error:
            raise ValueError(f"{error}. Set msixName for the MSIX package") from None
    if "publisher" in data:
        subject = publisher(data["publisher"],"publisher")
    else:
        try:
            subject = publisher("CN="+organization,"organization")
        except ValueError:
            raise ValueError("organization is not usable as an MSIX publisher, so set publisher") from None
    return dict(NAME=name, ID=app, ORGANIZATION=organization, ACCENT=accent.lower(), WORKSPACE=workspace,
                LOCK_WORKSPACE="ON" if lock else "OFF", RELAYS=",".join(relays),
                ICON=icon(data["icon"],file.parent) if "icon" in data else "", MSIX_NAME=msix, PUBLISHER=subject,
                PUBLISHER_NAME=label(data["publisherName"],"publisherName",64) if "publisherName" in data else organization,
                FILE_NAME=files)


def check(file):
    return "".join(f"-DFLUX_BRAND_{key}={safe(value,key)}\n" for key, value in values(file).items())


def chunks(data):
    if data[:8]!=SIGNATURE:
        raise ValueError("icon is not a PNG image")
    at = 8
    while True:
        size = int.from_bytes(data[at:at+4],"big")
        end = at+12+size
        if at+12>len(data) or size>=2**31 or end>len(data):
            raise ValueError("icon PNG ends early")
        kind = data[at+4:at+8]
        if zlib.crc32(data[at+4:end-4])!=int.from_bytes(data[end-4:end],"big"):
            raise ValueError(f"icon PNG has a damaged {kind!r} chunk")
        yield kind, data[at+8:end-4]
        if kind==b"IEND":
            return
        at = end


def unfilter(raw, height, stride, step):
    """The rows of a PNG without their filters. None, Sub and Up use C-level helpers, Average and Paeth a byte loop."""
    low, high = int.from_bytes(b"\x7f"*stride,"little"), int.from_bytes(b"\x80"*stride,"little")
    rows, prior, at = [], bytes(stride), 0
    for _ in range(height):
        kind, line = raw[at], raw[at+1:at+1+stride]
        at += stride+1
        if kind==0:
            row = line
        elif kind==1:
            row = bytearray(stride)
            for channel in range(step):
                row[channel::step] = bytes(map((255).__and__,accumulate(line[channel::step])))
        elif kind==2:
            # Adds bytewise: the low seven bits of each byte can never carry into the next byte.
            x, y = int.from_bytes(line,"little"), int.from_bytes(prior,"little")
            row = (((x&low)+(y&low))^((x^y)&high)).to_bytes(stride,"little")
        elif kind==3:
            row = bytearray(line)
            for i in range(step):
                row[i] = (row[i]+(prior[i]>>1))&255
            for i in range(step,stride):
                row[i] = (row[i]+((row[i-step]+prior[i])>>1))&255
        elif kind==4:
            row = bytearray(line)
            for i in range(step):
                row[i] = (row[i]+prior[i])&255
            for i in range(step,stride):
                a, b, c = row[i-step], prior[i], prior[i-step]
                pa, pb, pc = abs(b-c), abs(a-c), abs(a+b-c-c)
                row[i] = (row[i]+(a if pa<=pb and pa<=pc else b if pb<=pc else c))&255
        else:
            raise ValueError("icon PNG has an unknown row filter")
        rows.append(bytes(row))
        prior = row
    return rows


def decode(data):
    """Width, height and RGBA rows of a PNG that is not interlaced. 16-bit samples keep their high byte."""
    header, palette, alpha, compressed = None, b"", None, []
    for kind, body in chunks(data):
        if header is None:
            if kind!=b"IHDR" or len(body)!=13:
                raise ValueError("icon PNG must start with its header")
            header = (int.from_bytes(body[:4],"big"), int.from_bytes(body[4:8],"big"), *body[8:])
            width, height, depth, color, method, filtering, interlace = header
            if not 0<width<=4096 or not 0<height<=4096 or depth not in DEPTHS.get(color,()) or method or filtering:
                raise ValueError("icon PNG has an invalid header")
            if interlace:
                raise ValueError("icon must not be interlaced. Save it again without Adam7 interlacing")
        elif kind==b"PLTE":
            palette = body
        elif kind==b"tRNS":
            alpha = body
        elif kind==b"IDAT":
            compressed.append(body)
        elif not kind[0]&32 and kind!=b"IEND":
            raise ValueError(f"icon PNG has an unknown critical {kind!r} chunk")
    if color==3 and (not palette or len(palette)%3 or len(palette)>768):
        raise ValueError("icon PNG has an invalid palette")
    if alpha is not None and (color!=3 or len(alpha)>len(palette)//3):
        raise ValueError("icon PNG must keep transparency in an alpha channel or its palette")
    channels = CHANNELS[color]
    stride, step = (width*channels*depth+7)//8, max(1,channels*depth//8)
    expected = height*(stride+1)
    inflate = zlib.decompressobj()
    try:
        raw = inflate.decompress(b"".join(compressed),expected+1)
    except zlib.error:
        raw = b""
    if len(raw)!=expected or not inflate.eof:
        raise ValueError("icon PNG has damaged image data")
    rows = unfilter(raw,height,stride,step)
    if depth==16:
        rows, depth = [row[0::2] for row in rows], 8
    if depth<8:
        per, top = 8//depth, (1<<depth)-1
        unpack = [bytes(byte>>(8-depth*(k+1))&top for k in range(per)) for byte in range(256)]
        rows = [b"".join(map(unpack.__getitem__,row))[:width] for row in rows]
        if color==0:
            scale = bytes(value*255//top if value<=top else 0 for value in range(256))
            rows = [row.translate(scale) for row in rows]
    if color==3:
        entries = len(palette)//3
        table = [palette[3*i:3*i+3]+bytes((alpha[i] if alpha and i<len(alpha) else 255,)) for i in range(entries)]
        if any(max(row)>=entries for row in rows):
            raise ValueError("icon PNG uses a color outside its palette")
        return width, height, [b"".join(map(table.__getitem__,row)) for row in rows]
    opaque, out = b"\xff"*width, []
    for row in rows:
        pixels = bytearray(4*width)
        if color==0:
            pixels[0::4] = pixels[1::4] = pixels[2::4] = row
            pixels[3::4] = opaque
        elif color==4:
            pixels[0::4] = pixels[1::4] = pixels[2::4] = row[0::2]
            pixels[3::4] = row[1::2]
        elif color==2:
            pixels[0::4], pixels[1::4], pixels[2::4], pixels[3::4] = row[0::3], row[1::3], row[2::3], opaque
        else:
            pixels[:] = row
        out.append(bytes(pixels))
    return width, height, out


def zeros(count):
    return array(WORD,bytes(count*array(WORD).itemsize))


def premultiply(row):
    """Color times alpha and alpha times 255, so averages keep transparent pixels from darkening edges."""
    out, alpha = zeros(len(row)), row[3::4]
    for channel in range(3):
        out[channel::4] = array(WORD,map(mul,row[channel::4],alpha))
    out[3::4] = array(WORD,map(mul,alpha,repeat(255)))
    return out


def straight(row):
    """RGBA bytes of a premultiplied row, rounded to nearest."""
    alpha = row[3::4]
    whole = list(map(max,alpha,repeat(1)))
    half = list(map(rshift,whole,repeat(1)))
    out = bytearray(len(row))
    for channel in range(3):
        out[channel::4] = bytes(map(min,map(floordiv,map(add,map(mul,row[channel::4],repeat(255)),half),whole),repeat(255)))
    out[3::4] = bytes(map(floordiv,map(add,alpha,repeat(127)),repeat(255)))
    return bytes(out)


def weights(source, size):
    """The source pixels and integer weights of each output pixel, and their total. Shrinking averages
    the covered area. Growing blends the two nearest pixels."""
    pixels = []
    if size<=source:
        for x in range(size):
            low, high = x*source, (x+1)*source
            pixels.append([(s,min(high,(s+1)*size)-max(low,s*size)) for s in range(low//size,(high+size-1)//size)])
        return pixels, source
    total = 2*size
    for x in range(size):
        s, f = divmod(max((2*x+1)*source-size,0),total)
        pixels.append([(s,total-f),(s+1,f)] if f and s+1<source else [(min(s,source-1),total)])
    return pixels, total


def resize(rows, size):
    """Premultiplied square rows resampled to size by size pixels."""
    if size==len(rows):
        return rows
    taps, total = weights(len(rows),size)
    tall = []
    for pixel in taps:
        sum_ = None
        for s, w in pixel:
            term = map(mul,rows[s],repeat(w))
            sum_ = term if sum_ is None else map(add,sum_,term)
        tall.append(array(WORD,sum_))
    picks = []
    for k in range(max(map(len,taps))):
        picks.append((itemgetter(*(p[k][0] if k<len(p) else 0 for p in taps)),[p[k][1] if k<len(p) else 0 for p in taps]))
    scale = total*total
    out = []
    for row in tall:
        result = zeros(4*size)
        for channel in range(4):
            plane, sum_ = row[channel::4], None
            for pick, weight in picks:
                term = map(mul,pick(plane),weight)
                sum_ = term if sum_ is None else map(add,sum_,term)
            result[channel::4] = array(WORD,map(floordiv,map(add,sum_,repeat(scale//2)),repeat(scale)))
        out.append(result)
    return out


def scaled(rows, sizes):
    """Each size from premultiplied rows. Halving first keeps every step at two or three source pixels."""
    levels, out = {len(rows):rows}, {}
    for size in sorted(sizes,reverse=True):
        level = min((n for n in levels if n>=size),default=max(levels))
        while level//2>=size:
            if level//2 not in levels:
                levels[level//2] = resize(levels[level],level//2)
            level //= 2
        out[size] = resize(levels[level],size)
    return out


def chunk(kind, body):
    return len(body).to_bytes(4,"big")+kind+body+zlib.crc32(kind+body).to_bytes(4,"big")


def png(rows):
    """An RGBA PNG of square rows. Each row takes the cheapest of None, Sub and Up, so equal input gives equal bytes."""
    size, stride = len(rows), len(rows[0])
    low, high = int.from_bytes(b"\x7f"*stride,"little"), int.from_bytes(b"\x80"*stride,"little")
    def minus(line, other):  # Bytewise subtraction, borrowing nothing from the next byte.
        x, y = int.from_bytes(line,"little"), int.from_bytes(other,"little")
        return (((x|high)-(y&low))^((x^~y)&high)).to_bytes(stride,"little")
    raw, prior = [], bytes(stride)
    for row in rows:
        options = ((0,row),(1,minus(row,bytes(4)+row[:-4])),(2,minus(row,prior)))
        _, kind, line = min((sum(line.translate(COST)),kind,line) for kind, line in options)
        raw.append(bytes((kind,))+line)
        prior = row
    header = size.to_bytes(4,"big")*2+bytes((8,6,0,0,0))
    return SIGNATURE+chunk(b"IHDR",header)+chunk(b"IDAT",zlib.compress(b"".join(raw),6))+chunk(b"IEND",b"")


def ico(images):
    """A Windows icon of PNG images, laid out as packaging/icons.cpp writes FluxDesk.ico."""
    head, entries, data = (0).to_bytes(2,"little")+(1).to_bytes(2,"little")+len(ICO).to_bytes(2,"little"), [], b""
    for size in ICO:
        entries.append(bytes((size%256,size%256,0,0))+(1).to_bytes(2,"little")+(32).to_bytes(2,"little")
                       +len(images[size]).to_bytes(4,"little")+(6+16*len(ICO)+len(data)).to_bytes(4,"little"))
        data += images[size]
    return head+b"".join(entries)+data


def icns(images, tool=None):
    """A macOS icon. iconutil writes it when given. Otherwise PNG entries, as packaging/icons.cpp writes FluxDesk.icns."""
    if tool:
        with tempfile.TemporaryDirectory() as folder:
            work, target = Path(folder)/"AppIcon.iconset", Path(folder)/"AppIcon.icns"
            work.mkdir()
            for name, size in ICONSET:
                (work/f"icon_{name}.png").write_bytes(images[size])
            try:
                subprocess.run([tool,"-c","icns","-o",str(target),str(work)],check=True,capture_output=True,timeout=120)
                return target.read_bytes()
            except (OSError,subprocess.SubprocessError) as error:
                print(f"brand.py: iconutil failed, writing the icon itself: {error}",file=sys.stderr)
    body = b"".join(kind.encode()+(len(images[size])+8).to_bytes(4,"big")+images[size] for kind, size in ICNS)
    return b"icns"+(len(body)+8).to_bytes(4,"big")+body


def write(path, data):
    """Replaces a file only when its content changes, so the build does not redo work."""
    try:
        if path.read_bytes()==data:
            return
    except OSError:
        pass
    temporary = path.with_name(path.name+".tmp")
    temporary.write_bytes(data)
    os.replace(temporary,path)


def render(path, folder, tool=None):
    """Linux, MSIX, Windows and macOS icons from one PNG. Sizes above the source are scaled up and look soft."""
    data = path.read_bytes()
    names = [f"icon-{n}.png" for n in HICOLOR]+[f"Tile{n}.png" for n in TILES]+["AppIcon.ico","AppIcon.icns"]
    stamp = hashlib.sha256(Path(__file__).read_bytes()+b"\0"+data+(b"\0iconutil" if tool else b"")).hexdigest()
    try:
        if (folder/"stamp").read_text().strip()==stamp and all((folder/name).is_file() for name in names):
            return
    except OSError:
        pass
    width, height, rows = decode(data)
    if width!=height or not 64<=width<=1024:
        raise ValueError(f"icon must be square, 64 to 1024 pixels, not {width}x{height}")
    images = {size:png([straight(row) for row in rows]) for size, rows in scaled([premultiply(row) for row in rows],SIZES).items()}
    folder.mkdir(parents=True,exist_ok=True)
    for size in HICOLOR:
        write(folder/f"icon-{size}.png",images[size])
    for size in TILES:
        write(folder/f"Tile{size}.png",images[size])
    write(folder/"AppIcon.ico",ico(images))
    write(folder/"AppIcon.icns",icns(images,tool))
    write(folder/"stamp",(stamp+"\n").encode())


def desktop(name, app, files):
    """FluxDesk's desktop entry under the brand's name, program and application id."""
    lines = (Path(__file__).resolve().parent/"linux/io.github.fluxdeskk.FluxDesk.desktop").read_text(encoding="utf-8").splitlines()
    for key, value in (("Name",name),("Exec",files+" %u"),("Icon",app)):
        found = [i for i, line in enumerate(lines) if line.startswith(key+"=")]
        if len(found)!=1:
            raise ValueError(f"the desktop entry template needs one {key} line")
        lines[found[0]] = f"{key}={value}"
    return ("\n".join(lines)+"\n").encode()


def metainfo(name, app, organization):
    """FluxDesk's AppStream data under the brand's names. FluxDesk's links and screenshots show FluxDesk, so
    they are left out (TRADEMARKS.md). CMake fills in the application id, version and date."""
    root = ElementTree.fromstring((Path(__file__).resolve().parent/"linux/io.github.fluxdeskk.FluxDesk.metainfo.xml.in").read_bytes())
    root.find("name").text = name
    developer = root.find("developer")
    developer.set("id",app.rsplit(".",1)[0])
    developer.find("name").text = organization
    for tag in "url","screenshots":
        for element in root.findall(tag):
            root.remove(element)
    ElementTree.SubElement(root.find("description"),"p").text = f"{name} is based on FluxDesk."
    ElementTree.indent(root,"  ")
    return ('<?xml version="1.0" encoding="UTF-8"?>\n'+ElementTree.tostring(root,encoding="unicode")+"\n").encode()


def assets(file, folder, tool=None):
    """The platform files of a branded build: msix.json for packaging/msix.ps1, brandrc.h for packaging/flux.rc,
    <id>.desktop and <id>.metainfo.xml.in for Linux, program for the packaging scripts and, with an icon,
    icons/. tool is iconutil, or None to write .icns here."""
    brand = values(file)
    folder = Path(folder).resolve()
    folder.mkdir(parents=True,exist_ok=True)
    name, app, icons = brand["NAME"], brand["ID"], folder/"icons"
    identity = dict(name=brand["MSIX_NAME"],publisher=brand["PUBLISHER"],displayName=name,publisherName=brand["PUBLISHER_NAME"])
    write(folder/"msix.json",(json.dumps(identity,ensure_ascii=False,sort_keys=True)+"\n").encode())
    lines = [f'#define FLUX_RC_PRODUCT "{name}"',f'#define FLUX_RC_PRODUCT_LITE "{name} Lite"',
             f'#define FLUX_RC_COMPANY "{brand["ORGANIZATION"]}"']
    if brand["ICON"]:
        lines.append(f'#define FLUX_RC_ICON "{safe((icons/"AppIcon.ico").as_posix(),"build folder",chr(34)+chr(92))}"')
    write(folder/"brandrc.h",("// Written by packaging/brand.py for packaging/flux.rc.\n"+"\n".join(lines)+"\n").encode())
    for old in [*folder.glob("*.desktop"),*folder.glob("*.metainfo.xml.in")]:
        if old.name not in (app+".desktop",app+".metainfo.xml.in"):
            old.unlink()
    write(folder/(app+".desktop"),desktop(name,app,brand["FILE_NAME"]))
    write(folder/(app+".metainfo.xml.in"),metainfo(name,app,brand["ORGANIZATION"]))
    write(folder/"program",(brand["FILE_NAME"]+"\n").encode())
    if brand["ICON"]:
        render(Path(brand["ICON"]),icons,tool)
    elif icons.is_dir():
        shutil.rmtree(icons)


if __name__=="__main__":
    arguments = sys.argv[1:]
    if len(arguments)!=1 and (len(arguments)!=3 or arguments[0]!="--assets"):
        sys.exit("usage: python3 -I packaging/brand.py [--assets FOLDER] brand.json")
    try:
        if len(arguments)==3:
            assets(Path(arguments[2]),Path(arguments[1]),shutil.which("iconutil"))
        else:
            # Bytes keep the newlines and UTF-8 that CMake expects on Windows too.
            sys.stdout.buffer.write(check(Path(arguments[0])).encode())
    except OSError as error:
        sys.exit(f"brand.py: {arguments[-1]}: {error.strerror or error}")
    except ValueError as error:
        sys.exit(f"brand.py: {arguments[-1]}: {error}")
