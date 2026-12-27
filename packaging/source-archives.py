"""Create versioned source and Teams ZIPs without build trees or workspace data."""
from pathlib import Path
import re
from archive import write_archive

ROOT = Path(__file__).resolve().parents[1]
VERSION = re.search(r"project\(FluxDesk VERSION ([\d.]+)", (ROOT/"CMakeLists.txt").read_text())[1]
RELEASE = ROOT / "dist" / VERSION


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
        *selected("lib/weave", "CMakeLists.txt *.cpp *.h"),
        *selected("mobile", "*.cpp *.mm *.h *.cmake *.plist *.qrc *.qss android/*.xml android/res/*/*.xml android/src/io/github/fluxdeskk/FluxDesk/*.java"),
        *selected("net", "Cargo.toml Cargo.lock src/*.rs src/ssh/*.rs"),
        *selected("packaging", "*.cmake *.cpp *.h *.icns *.ico *.rc *.plist *.entitlements *.json *.py *.ps1 *.iss *.asc *.sh android/* stats-relay/*.mjs stats-relay/*.jsonc licenses/*.txt crosscheck/*.h microphone/*.c microphone/*.plist.in camera/*.cpp camera/*.mm camera/*.h camera/*.def camera/*.in "
                  "linux/*.desktop linux/*.xml.in "
                  "PolicyDefinitions/*.admx PolicyDefinitions/*/*.adml"),
        *selected("tests", "*.cpp *.mm *.h *.py *.cjs *.mjs *.sh monitors.json interop/*.py"),
        *selected("third_party/lz4", "lz4.h lz4.c LICENSE"),
        *selected("third_party/miniaudio", "miniaudio.h LICENSE"),
        *(p.relative_to(ROOT) for p in sorted((ROOT/"third_party/russh").rglob("*")) if p.suffix in (".rs",".toml",".md") or p.name=="LICENSE"),
        *selected("third_party/virtualdisplay", "*.zip"),
        *selected("third_party/virtualgamepad", "*.zip"),
    ]
    return team, source


if __name__ == "__main__":
    RELEASE.mkdir(parents=True, exist_ok=True)
    team, source = contents()
    archive("FluxDesk-team-server.zip", team)
    archive("FluxDesk-source.zip", source)
