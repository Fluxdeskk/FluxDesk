"""The licenses of the libraries that a package brings along from other projects.

    python3 packaging/notices.py <licenses folder> <folder with libraries>

The AppImage takes its libraries from Ubuntu and the Mac app takes them from Homebrew, so they change
from build to build. packaging/appimage.py and packaging/mac-bundle.py therefore write down what they
pack: Libraries.txt names the project, the version, the license and the source of each file, and
libraries/ has the texts. Both stop at a library whose license they don't find. As a program, this
looks for such libraries in a finished package. verify-release.py does that too.
"""
from pathlib import Path
import re
import sys
from typing import NamedTuple

LIST, GAP = "Libraries.txt", "    "
LIBRARY = re.compile(r"lib.+\.(dylib|so(\.\d+)*)")
# Of FluxDesk itself and of Qt, which Components.txt is about.
OWN = re.compile(r"libfluxnet\..+|libQt6.+")
HEAD = """Libraries in this package that come from other projects

Each line has the file, its project and version, the license, where in this folder its text is, and the
source of exactly this version. Components.txt has the rest, such as Qt.

"""


class Notice(NamedTuple):
    project: str
    version: str
    license: str
    source: str
    text: str = ""  # The license itself,
    see: str = ""   # or which file of the folder has it anyway.


# What Qt Multimedia brings, in the kits for macOS and Linux. Nothing of others is built into it.
QT_FFMPEG = Notice("FFmpeg of the Qt kit","7.1","LGPL-2.1-or-later","https://github.com/FFmpeg/FFmpeg/tree/n7.1",see="Components.txt")


def write(folder, found):
    """Put the notices of these files, {name: Notice}, into the licenses folder of a package."""
    lines, texts = [], {}
    for file, notice in sorted(found.items()):
        place = notice.see or "libraries/"+re.sub(r"[^A-Za-z0-9.+@_-]+","-",notice.project)+".txt"
        about = (file,f"{notice.project} {notice.version}",notice.license,place,notice.source)
        lines.append(GAP.join(" ".join(part.split()) for part in about)+"\n")
        if not notice.see:
            if not notice.text.strip():
                raise ValueError(f"{file} comes from {notice.project}, which has no license text.")
            texts.setdefault(place,(notice,[]))[1].append(file)
    for place, (notice, files) in texts.items():
        (folder/place).parent.mkdir(parents=True,exist_ok=True)
        (folder/place).write_text(f"{notice.project} {notice.version}\nLicense: {notice.license}\nSource: {notice.source}\n"
                                  f"In this package: {', '.join(files)}\n\n{notice.text.strip()}\n",encoding="utf-8")
    (folder/LIST).write_text(HEAD+"".join(lines),encoding="utf-8")


def lacking(files, read):
    """Which of these files are libraries of others without a notice. `read` gives the text of a file in the
    licenses folder, or nothing if it is not there."""
    where = {}
    for line in (read(LIST) or "").splitlines():
        parts = line.split(GAP)
        if len(parts)==5:
            where[parts[0]] = parts[3]
    return sorted(name for name in set(files) if LIBRARY.fullmatch(name) and not OWN.fullmatch(name)
                  and not (name in where and (read(where[name]) or "").strip()))


def main(licenses, libraries):
    def read(name):
        return (licenses/name).read_text(encoding="utf-8",errors="replace") if (licenses/name).is_file() else None
    files = [path.name for path in libraries.rglob("*") if path.is_file()]
    lost = lacking(files,read)
    for name in lost:
        print(f"{name} comes from another project, and its license is not in the package.")
    if lost or not files:
        sys.exit("The package lacks licenses." if lost else f"There is no library in {libraries}.")
    print("Every library of another project has its license with it.")


if __name__=="__main__":
    if len(sys.argv)!=3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]),Path(sys.argv[2]))
