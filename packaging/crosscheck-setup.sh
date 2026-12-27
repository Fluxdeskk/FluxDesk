#!/bin/sh
# Fetches what packaging/crosscheck.sh needs into build-tools/, which git ignores:
# Zig for its clang with MinGW-w64 and glibc headers, the Qt headers for Windows
# and Linux through aqtinstall, and a few X11 and OpenGL headers.
# On macOS the Linux check also needs Homebrew's libx11 and xorgproto.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
tools="$root/build-tools"
zig_version=0.17.1
qt_version=6.8.3
mkdir -p "$tools"
case "$(uname -s)-$(uname -m)" in
  Darwin-arm64) host=aarch64-macos;; Darwin-x86_64) host=x86_64-macos;;
  Linux-x86_64) host=x86_64-linux;; Linux-aarch64) host=aarch64-linux;;
  *) echo "Unsupported host: $(uname -s) $(uname -m)" >&2; exit 1;;
esac
if [ ! -x "$tools/zig/zig" ]; then
  tmp=$(mktemp -d)
  curl -fsSL -o "$tmp/index.json" https://ziglang.org/download/index.json
  read -r url sum <<END
$(python3 -c "import json,sys;d=json.load(open(sys.argv[1]))['$zig_version']['$host'];print(d['tarball'],d['shasum'])" "$tmp/index.json")
END
  curl -fsSL -o "$tmp/zig.tar.xz" "$url"
  # The archive must match the SHA-256 that ziglang.org lists for it.
  echo "$sum  $tmp/zig.tar.xz" | shasum -a 256 -c - >/dev/null
  tar -xJf "$tmp/zig.tar.xz" -C "$tmp"
  mv "$tmp"/zig-*-"$zig_version" "$tools/zig"
  rm -rf "$tmp"
fi
if [ ! -x "$tools/aqt-venv/bin/aqt" ]; then
  python3 -m venv "$tools/aqt-venv"
  "$tools/aqt-venv/bin/pip" install -q aqtinstall
fi
cd "$tools"
[ -d "qt-win/$qt_version/msvc2022_64/include/QtCore" ] ||
  aqt-venv/bin/aqt install-qt windows desktop "$qt_version" win64_msvc2022_64 -m qtmultimedia --archives qtbase -O qt-win
[ -d "qt-linux/$qt_version/gcc_64/include/QtCore" ] ||
  aqt-venv/bin/aqt install-qt linux desktop "$qt_version" linux_gcc_64 -m qtmultimedia qtpdf --archives qtbase -O qt-linux
inc="$tools/crosscheck/linux-include"
fetch() {
  mkdir -p "$(dirname "$inc/$2")"
  [ -f "$inc/$2" ] || curl -fsSL -o "$inc/$2" "https://gitlab.freedesktop.org/$1"
}
fetch xorg/lib/libxrandr/-/raw/libXrandr-1.5.4/include/X11/extensions/Xrandr.h X11/extensions/Xrandr.h
fetch xorg/lib/libxtst/-/raw/libXtst-1.2.5/include/X11/extensions/XTest.h X11/extensions/XTest.h
fetch xorg/lib/libxext/-/raw/libXext-1.3.6/include/X11/extensions/XShm.h X11/extensions/XShm.h
fetch xorg/proto/xorgproto/-/raw/xorgproto-2024.1/include/X11/extensions/shm.h X11/extensions/shm.h
fetch xorg/lib/libxi/-/raw/libXi-1.8.2/include/X11/extensions/XInput.h X11/extensions/XInput.h
fetch xorg/lib/libxi/-/raw/libXi-1.8.2/include/X11/extensions/XInput2.h X11/extensions/XInput2.h
fetch xorg/lib/libxfixes/-/raw/libXfixes-6.0.1/include/X11/extensions/Xfixes.h X11/extensions/Xfixes.h
fetch mesa/mesa/-/raw/mesa-24.3.0/include/GL/gl.h GL/gl.h
fetch mesa/mesa/-/raw/mesa-24.3.0/include/GL/glext.h GL/glext.h
fetch mesa/mesa/-/raw/mesa-24.3.0/include/KHR/khrplatform.h KHR/khrplatform.h
echo "Ready. Run packaging/crosscheck.sh windows|linux [lite|full] [files]."
