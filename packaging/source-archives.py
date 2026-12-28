"""Create versioned source and Teams ZIPs without build trees or workspace data."""
from pathlib import Path
import re
import subprocess
import sys
from archive import write_archive

ROOT = Path(__file__).resolve().parents[1]
VERSION = re.search(r"project\(FluxDesk VERSION ([\d.]+)", (ROOT/"CMakeLists.txt").read_text())[1]
RELEASE = ROOT / "dist" / VERSION
# The logo for other uses, and the history of the download counts.
LEFT_OUT = re.compile(r"branding/|packaging/downloads\.csv$")


def selected(folder, patterns):
    for pattern in patterns.split():
        for name in sorted((ROOT/folder).glob(pattern)):
            if name.is_file() and not name.is_symlink() and name.resolve().is_relative_to(ROOT):
                yield name.relative_to(ROOT)


def archive(name, entries):
    write_archive(RELEASE / name, ROOT, entries)


def contents():
    """The files of the Teams ZIP and of the source ZIP."""
    legal = [*map(Path, ["LICENSE", "NOTICE", "TRADEMARKS.md"])]
    team = [*legal, Path("guides/teams.md"), *selected("team", "*.py *.html *.css *.js *.woff2")]
    source = [
        *team, *map(Path, [".gitignore", ".gitattributes", "CMakeLists.txt", "README.md", "CONTRIBUTING.md",
                          "guides/desktop.md", "guides/tailscale.md", "guides/distribution.md"]),
        Path(".github/actionlint.yaml"), *selected(".github/workflows", "*.yml"),
        *selected("src", "*.cpp *.mm *.h *.h.in *.qrc assets/*.png assets/*.qss assets/fonts/*.ttf languages/*.txt languages/*.qrc"),
        *selected("docs", "*.svg *.gif buttons/*.svg icons/*.svg readme/*.md"),
        *selected("lib/weave", "CMakeLists.txt *.cpp *.h *.md"),
        *selected("lib/hand", "*.cpp *.h *.inc *.md"),
        *selected("mobile", "*.cpp *.mm *.h *.cmake *.plist *.qrc *.qss android/*.xml android/res/*/*.xml android/src/io/github/fluxdeskk/FluxDesk/*.java"),
        *selected("net", "Cargo.toml Cargo.lock src/*.rs src/ssh/*.rs"),
        *selected("packaging", "*.cmake *.cpp *.h *.icns *.ico *.rc *.rc.in *.manifest *.plist *.entitlements *.json *.py *.ps1 *.iss *.wxs *.asc *.sh *.md android/* stats-relay/*.mjs stats-relay/*.jsonc licenses/*.txt crosscheck/*.h microphone/*.c microphone/*.plist.in camera/*.cpp camera/*.mm camera/*.h camera/*.def camera/*.in "
                  "linux/*.desktop linux/*.xml.in "
                  "PolicyDefinitions/*.admx PolicyDefinitions/*/*.adml"),
        *selected("tests", "*.cpp *.mm *.h *.py *.cjs *.mjs *.sh monitors.json interop/*.py"),
        *selected("third_party/lz4", "lz4.h lz4.c LICENSE"),
        *selected("third_party/miniaudio", "miniaudio.h LICENSE"),
        *(p.relative_to(ROOT) for crate in ("alacritty_terminal","netwatch","noq-proto","russh") for p in sorted((ROOT/"third_party"/crate).rglob("*"))
          if p.suffix in (".rs",".toml",".md") or p.name.startswith("LICENSE")),
        *selected("third_party/virtualdisplay", "*.zip"),
        *selected("third_party/virtualgamepad", "*.zip"),
    ]
    return team, source


def forgotten(source):
    """Files of the project that the source ZIP would lack, for example in a new folder or with a new ending.
    Only what git has counts, so that a stray file beside it stops nothing."""
    git = subprocess.run(["git","ls-files","-z"], cwd=ROOT, capture_output=True)
    if git.returncode:
        return [] # No checkout, such as this very ZIP.
    names = set(git.stdout.decode("utf-8").split("\0"))-{path.as_posix() for path in source}
    return sorted(name for name in names if name and not LEFT_OUT.match(name) and (ROOT/name).is_file())


if __name__ == "__main__":
    RELEASE.mkdir(parents=True, exist_ok=True)
    team, source = contents()
    if lost := forgotten(source):
        sys.exit("The source archive would lack "+", ".join(lost)+". See packaging/source-archives.py.")
    archive("FluxDesk-team-server.zip", team)
    archive("FluxDesk-source.zip", source)
