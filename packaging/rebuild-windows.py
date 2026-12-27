"""Build both Windows editions twice in independent trees and compare unsigned binaries."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[1]
VERSION = re.search(r"project\(FluxDesk VERSION ([\d.]+)", (ROOT/"CMakeLists.txt").read_text())[1]
SOURCE = ROOT / "dist" / VERSION / "FluxDesk-source.zip"
FFMPEG = ROOT / "third_party/ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-shared-8.1"
OUTPUTS = ("FluxDesk.exe","FluxPath.exe","FluxScreen.exe","FluxService.exe","fluxnet.dll")


def digest(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def build(folder, args):
    folder.mkdir()
    with ZipFile(args.work/SOURCE.name) as archive:
        archive.extractall(folder)
    result = {}
    for name, lite in (("build","OFF"),("build-lite","ON")):
        subprocess.run(["cmake","-S",".","-B",name,"-G","Ninja","-DCMAKE_BUILD_TYPE=Release",
                        "-DCMAKE_PREFIX_PATH="+os.environ["QT_DIR"],"-DOPENSSL_ROOT_DIR="+args.openssl,
                        "-DZLIB_ROOT="+args.openssl,"-DCMAKE_REQUIRE_FIND_PACKAGE_ZLIB=ON",
                        "-DFFMPEG_ROOT="+str(FFMPEG),"-DFLUX_LITE="+lite,"-DFLUX_NETWORK_TESTS=OFF"],
                       cwd=folder,check=True)
        subprocess.run(["cmake","--build",name,"--parallel",str(args.jobs),"--target","FluxDesk","FluxPath"],
                       cwd=folder,check=True)
        for filename in OUTPUTS:
            result[name+"/"+filename] = digest(folder/name/filename)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work",type=Path,required=True,help="A new directory for clean builds and comparison results")
    parser.add_argument("--openssl",default="C:/src/vcpkg/installed/x64-windows",help="Folder with OpenSSL and zlib")
    parser.add_argument("--jobs",type=int,default=6)
    args = parser.parse_args()
    args.work = args.work.resolve()
    args.work.mkdir(parents=True)
    snapshot = args.work/SOURCE.name
    snapshot.write_bytes(SOURCE.read_bytes())
    initial = digest(snapshot)
    with ZipFile(snapshot) as archive:
        for entry in archive.namelist():
            original = ROOT / entry
            if (not original.resolve().is_relative_to(ROOT) or not original.is_file()
                    or archive.read(entry) != original.read_bytes()):
                raise ValueError("Source archive differs from the current checkout.")
    first = build(args.work/"first", args)
    second = build(args.work/"second", args)
    if digest(snapshot)!=initial:
        raise RuntimeError("Build snapshot changed during rebuild.")
    diff = []
    for file in first:
        if first[file]!=second[file] or first[file]!=digest(ROOT/file):
            diff.append(file)
    (args.work/"comparison.json").write_text(json.dumps(dict(source=initial,first=first,second=second,
                                                        mismatches=diff),indent=2),encoding="ascii")
    if diff:
        raise SystemExit("Unsigned output differences in "+", ".join(diff))
    print("Both clean builds match the workspace binaries.")
