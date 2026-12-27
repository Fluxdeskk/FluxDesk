#!/bin/sh
# Compiles the Windows or Linux code of FluxDesk on another computer, to catch
# errors in code behind #ifdef that the local build never sees. It uses Zig's
# clang with its MinGW-w64 or glibc headers and the Qt headers of the target
# platform. It neither links nor runs anything, so it proves no behavior.
# Run packaging/crosscheck-setup.sh once first.
#   packaging/crosscheck.sh windows|linux [lite|full] [files...]
# FFMPEG_INCLUDE, OPENSSL_INCLUDE and X11_INCLUDE override where those headers are.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
os=${1:-windows}; edition=${2:-lite}; shift 2 2>/dev/null || shift $#
tools="$root/build-tools"
zig="$tools/zig/zig"
[ -x "$zig" ] || { echo "Run packaging/crosscheck-setup.sh first." >&2; exit 2; }
# Include folders from Homebrew where it is installed, from the system otherwise.
include() {
  p=$(command -v brew >/dev/null 2>&1 && brew --prefix "$1" 2>/dev/null)
  if [ -n "$p" ] && [ -d "$p/include" ]; then echo "$p/include"; else echo /usr/include; fi
}
gen="$tools/crosscheck/include"
# Of its own, as two of these can run at the same time.
logs="$tools/crosscheck/logs/$os-$edition-$$"
mkdir -p "$gen" "$logs"
# Zig keeps every object it ever made. That speeds up the next run, but it would fill the disk.
cache="$tools/crosscheck/cache"
if [ "$(du -sk "$cache" 2>/dev/null | cut -f1 | grep . || echo 0)" -gt 3000000 ] && mv "$cache" "$cache.old.$$"; then rm -rf "$cache.old.$$"; fi
export ZIG_GLOBAL_CACHE_DIR="$cache"
# Stand-ins for the headers CMake generates.
printf 'constexpr char screenHelperHash[] = "0";\nconstexpr char serviceHash[] = "0";\n' > "$gen/screenhash.h.$$" && mv "$gen/screenhash.h.$$" "$gen/screenhash.h"
sed -e 's/@flux_branded@/false/;s/@flux_brand_lock@/false/;s/@flux_brand_icon@//' \
    -e 's/@FLUX_BRAND_NAME@/FluxDesk/;s/@FLUX_BRAND_ID@/io.github.fluxdeskk.FluxDesk/' \
    -e 's/@FLUX_BRAND_ORGANIZATION@/FluxDesk/;s/@FLUX_BRAND_ACCENT@//;s/@FLUX_BRAND_WORKSPACE@//' \
    "$root/src/brandinfo.h.in" > "$gen/brandinfo.h.$$" && mv "$gen/brandinfo.h.$$" "$gen/brandinfo.h"
ssl=${OPENSSL_INCLUDE:-$(include openssl@3)}
ff=${FFMPEG_INCLUDE:-$(include ffmpeg)}
usb=$(include libusb)/libusb-1.0
skip="portal.cpp portaldesk.cpp gnomecover.cpp eihands.cpp loginmac.cpp"
[ -f "$usb/libusb.h" ] || skip="$skip usblibusb.cpp"
if [ "$os" = windows ]; then
  qt="$tools/qt-win/6.8.3/msvc2022_64/include"
  target="-target x86_64-windows-gnu -DUNICODE -D_UNICODE -DWIN32 -D_WIN64 -DNOMINMAX -DWIN32_LEAN_AND_MEAN -D_WIN32_WINNT=0x0A00"
  target="$target -idirafter$root/packaging/crosscheck"
  default="src/*.cpp packaging/camera/windows.cpp packaging/camera/directshow.cpp packaging/screencamera.cpp packaging/screen.cpp packaging/screeninput.cpp packaging/service.cpp packaging/icons.cpp"
  # printing.cpp needs C++/WinRT, which MinGW-w64 lacks.
  skip="$skip linuxpad.cpp linuxscreen.cpp linuxseat.cpp loginwindow.cpp loginlinux.cpp x11watch.cpp wayland.cpp waylandcover.cpp x11cover.cpp coverparts.cpp evdevhold.cpp holdservice.cpp printing.cpp"
elif [ "$os" = linux ]; then
  qt="$tools/qt-linux/6.8.3/gcc_64/include"
  # Homebrew links the headers of libx11 and xorgproto into one shared folder.
  x11=${X11_INCLUDE:-$(command -v brew >/dev/null 2>&1 && echo "$(brew --prefix)/include" || echo /usr/include)}
  target="-target x86_64-linux-gnu -DFLUX_X11_ONLY -DFLUX_LOGIN_AGENT -I$tools/crosscheck/linux-include -I$ssl -idirafter$x11"
  default="src/*.cpp"
  skip="$skip colorpass.cpp agent.cpp hdrwindow.cpp installer.cpp recordingwin.cpp"
else
  echo "Usage: packaging/crosscheck.sh windows|linux [lite|full] [files...]" >&2; exit 2
fi
[ -d "$qt/QtCore" ] || { echo "Run packaging/crosscheck-setup.sh first." >&2; exit 2; }
flags="-std=c++20 -O0 -ferror-limit=30 -Wno-everything -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_NETWORK_LIB
 -DQT_CONCURRENT_LIB -DQT_MULTIMEDIA_LIB -DQT_PRINTSUPPORT_LIB -DQT_NO_DEBUG -DFLUX_VERSION=\"0.0.0\" -DFLUX_STATS_URL=\"\" -DFLUX_UPDATE_REPO=\"o/r\" -DFLUX_UPDATE_HOST=\"\" -DFLUX_UPDATE_PROGRAM=\"FluxDesk\" -I$root/src -I$root/lib/weave -I$root/lib/hand
 -I$root/third_party/lz4 -I$root/third_party/miniaudio -I$qt -I$gen -I$usb"
for m in Core Gui Widgets Network Concurrent Multimedia PrintSupport OpenGL OpenGLWidgets DBus Test Pdf; do
  [ -d "$qt/Qt$m" ] && flags="$flags -I$qt/Qt$m"
done
if [ "$edition" = lite ]; then
  flags="$flags -DFLUX_LITE"; skip="$skip hdrwindow.cpp colorpass.cpp softvideo.cpp recordingcodec.cpp"
else
  flags="$flags -idirafter$ff"; skip="$skip recordingwin.cpp"
fi
# Only after everything else, so that no other OpenSSL in a shared folder wins.
[ "$os" = windows ] && flags="$flags -idirafter$ssl"
cd "$root"
list=""
for f in ${*:-$default}; do
  b=$(basename "$f")
  case " $skip " in *" $b "*) continue;; esac
  # By name: mac*.cpp is for Apple systems, win*.cpp for Windows and linux*.cpp for Linux.
  case "$os:$b" in windows:mac*.cpp|windows:linux*.cpp|linux:mac*.cpp|linux:win*.cpp) continue;; esac
  list="$list $f"
done
export ZIG="$zig" TARGET="$target" FLAGS="$flags" LOGS="$logs"
printf '%s\n' $list | xargs -n 1 -P 4 sh -c \
  'n=$(echo "$0" | tr / _); "$ZIG" c++ $TARGET $FLAGS -c "$0" -o "$LOGS/$n.o" > "$LOGS/$n.log" 2>&1; rm -f "$LOGS/$n.o"'
failed=0
for f in $list; do
  log="$logs/$(echo "$f" | tr / _).log"
  if [ ! -f "$log" ]; then
    failed=$((failed+1)); echo "=== $f"; echo "It was not compiled."
  elif grep -q "error:" "$log"; then
    failed=$((failed+1)); echo "=== $f"; grep -E "error:" "$log" | head -12
  fi
done
[ "$failed" -eq 0 ] && rm -rf "$logs" # What went wrong can be read there.
echo "crosscheck $os $edition: $failed of $(echo $list | wc -w | tr -d ' ') file(s) with errors"
[ "$failed" -eq 0 ]
