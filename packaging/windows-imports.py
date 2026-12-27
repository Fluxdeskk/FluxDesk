"""Check that every program and DLL of a Windows package finds the DLLs it needs.

    python packaging/windows-imports.py <folder>
    python packaging/windows-imports.py --of <file>    lists what one file needs

Windows looks for them in the folder of the program and in its own. One that is
in neither place, as z.dll once was, keeps the program from starting on every
computer that does not happen to have it, while it starts here. Media Foundation
is part of Windows, but not of its N editions, so a program may only load it
later (/DELAYLOAD). This reads the import tables itself, so it needs no Visual
Studio and runs on other systems too.
"""
import argparse
import os
from pathlib import Path
import re
import struct

# What Windows 10 and later bring along, as far as something here uses it. On Windows
# itself, whatever is in System32 counts as well.
WINDOWS = set("""
advapi32 authz avicap32 avrt bcrypt bcryptprimitives cfgmgr32 combase comctl32 comdlg32 credui crypt32 d2d1 d3d9 d3d11 d3d12
d3dcompiler_47 dbghelp dcomp dhcpcsvc dnsapi dsound dwmapi dwrite dxgi dxva2 evr gdi32 gdiplus hid imm32 iphlpapi kernel32 kernelbase
ksuser mf mfplat mfreadwrite mmdevapi mpr msacm32 msimg32 msvcrt msvfw32 mswsock ncrypt netapi32 normaliz ntdll ole32 oleacc oleaut32
opengl32 powrprof propsys psapi rpcrt4 sas secur32 setupapi shcore shell32 shlwapi taskschd ucrtbase uiautomationcore urlmon user32
userenv usp10 uxtheme version windows.data.pdf winhttp wininet winmm winscard winspool.drv wintrust winusb wlanapi wldap32 ws2_32
wtsapi32 xinput1_4 xinput9_1_0 xmllite
""".split())
# The names behind which Windows itself decides which file answers.
API_SET = re.compile(r"(api|ext)-ms-[a-z0-9-]+\.dll")
# Editions without media features lack these, and Windows Server does until someone adds them.
MEDIA = re.compile(r"(mf[a-z]*|evr)\.dll")
# A build computer has these in System32 because of what else is installed there. Other computers may not.
BROUGHT = re.compile(r"(vcruntime|msvcp|msvcr|vcomp|vccorlib|concrt|vcamp|mfc)\d.*\.dll|(lib)?z(lib\d?)?\.dll|lib(crypto|ssl).*\.dll")


def imports(path, later=True):
    """The DLLs that a PE file needs, with those it loads only later or without."""
    data = path.read_bytes()

    def read(form, offset):
        if offset < 0 or offset + struct.calcsize(form) > len(data):
            raise ValueError(f"{path} is cut off or damaged.")
        return struct.unpack_from(form, data, offset)
    if data[:2] != b"MZ":
        raise ValueError(f"{path} is not a Windows program.")
    header, = read("<I", 60)
    if read("<4s", header)[0] != b"PE\0\0":
        raise ValueError(f"{path} is not a Windows program.")
    _, sections, _, _, _, size, _ = read("<HHIIIHH", header+4)
    optional = header+24
    magic, = read("<H", optional)
    if magic not in (0x10b, 0x20b):
        raise ValueError(f"{path} has an unknown kind of header.")
    wide = magic == 0x20b
    base, = read("<Q", optional+24) if wide else read("<I", optional+28)
    count, = read("<I", optional+(108 if wide else 92))
    tables = optional+(112 if wide else 96)
    placed = [read("<8sIIII", optional+size+40*i) for i in range(sections)]

    def offset(address):
        for _, length, start, stored, at in placed:
            if start <= address < start+max(length, stored) and address-start < stored:
                return at+address-start
        raise ValueError(f"{path} points outside its sections.")

    def text(address):
        at = offset(address)
        end = data.find(b"\0", at, at+260)
        if end < 0:
            raise ValueError(f"{path} has a DLL name without an end.")
        name = data[at:end].decode("ascii", "replace")
        if not re.fullmatch(r"[A-Za-z0-9_.+-]+", name):
            raise ValueError(f"{path} has a DLL name that is none.")
        return name
    found = []
    # Entry 1 lists what has to be there at the start, entry 13 what is loaded once it is used.
    for entry, length, name in ((1, 20, 12), (13, 32, 4)):
        if entry >= count or (entry == 13 and not later):
            continue
        table, room = read("<II", tables+8*entry)
        if not table or not room:
            continue
        at = offset(table)
        for i in range(4096):
            row = read(f"<{length}s", at+i*length)[0]
            if not any(row):
                break
            address, = struct.unpack_from("<I", row, name)
            if not address:
                break
            # Files of old compilers have addresses in memory here instead of places in the file.
            if entry == 13 and not struct.unpack_from("<I", row)[0] & 1:
                address -= base
            found.append(text(address))
    return list(dict.fromkeys(found))


def system_folder():
    root = os.environ.get("SystemRoot")
    return Path(root)/"System32" if root and os.name == "nt" else None


def missing(folder, system=None):
    """What the programs and DLLs of a folder need and would not find, as (file, name) pairs."""
    beside = {path.name.lower() for path in folder.iterdir() if path.is_file()}
    there = {path.name.lower() for path in system.iterdir()} if system else set()
    result = []
    for path in sorted(folder.rglob("*")):
        if path.suffix.lower() not in (".exe", ".dll") or not path.is_file():
            continue
        for name in imports(path):
            small = name.lower()
            # Windows completes a name without an ending. A plugin in a folder below is loaded by
            # the program, so what it needs has to be beside the program as well.
            small += "" if "." in small else ".dll"
            known = small in WINDOWS or small.removesuffix(".dll") in WINDOWS or API_SET.fullmatch(small)
            if small in beside or (not BROUGHT.fullmatch(small) and (known or small in there)):
                continue
            result.append((path.relative_to(folder).as_posix(), name))
    return result


def media(folder):
    """What the programs of a folder load at their start of what some editions of Windows lack, as (file, name)
    pairs. A plugin may need it, as it only fails to load there."""
    beside = {path.name.lower(): path for path in folder.iterdir() if path.is_file()}
    waiting = sorted(name for name in beside if name.endswith(".exe"))
    seen, result = set(waiting), []
    while waiting:
        path = beside[waiting.pop(0)]
        for name in imports(path, later=False):
            small = name.lower()
            small += "" if "." in small else ".dll"
            if small in beside:
                if small not in seen:
                    seen.add(small)
                    waiting.append(small)
            elif MEDIA.fullmatch(small):
                result.append((path.name, name))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path, nargs="?")
    parser.add_argument("--of", type=Path, metavar="FILE", help="List the DLLs that this file needs")
    args = parser.parse_args()
    if (args.folder is None) == (args.of is None):
        parser.error("Name either a folder or one file.")
    try:
        if args.of:
            print("\n".join(imports(args.of)))
        else:
            lost, rare = missing(args.folder, system_folder()), media(args.folder)
            for file, name in lost:
                print(f"{file} needs {name}, which is neither in the package nor part of Windows.")
            for file, name in rare:
                print(f"{file} needs {name} to start, which some editions of Windows lack. Link it with /DELAYLOAD:{name}.")
            if lost or rare:
                parser.exit(1, "The package would not start on every computer.\n")
            print("Every program and DLL finds what it needs.")
    except (OSError, ValueError) as error:
        parser.exit(2, f"{error}\n")
