#!/usr/bin/env bash
# Make an AppImage with its own Qt from what packaging/linux.sh built:
#   QT_DIR=~/Qt/6.8.3/gcc_64 bash packaging/linux.sh && QT_DIR=... bash packaging/appimage.sh [--lite]
# Build it on the oldest distribution it should start on, as it needs that glibc or a newer one.
# It takes the libraries that differ between distributions along, and leaves the system what belongs
# to its hardware and desktop. FLUX_GPG_KEY signs it with a .asc file beside it.
set -euo pipefail
cd "$(dirname "$0")/.."
edition=full; suffix=""
if [[ "${1:-}" == "--lite" ]]; then edition=lite; suffix=-lite; shift; fi
if (($#)); then echo "Usage: bash packaging/appimage.sh [--lite]" >&2; exit 2; fi
build="build-linux-$edition"
if [[ -f "$build/brand/program" ]]; then echo "A branded build has no AppImage. Use its archive or the Flatpak." >&2; exit 1; fi
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
cpu=$(uname -m)
case "$cpu" in
    x86_64) tool=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0; runtime=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
    aarch64) tool=f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158; runtime=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
    *) echo "No AppImage tools for $cpu." >&2; exit 1 ;;
esac
get() { # url sha256 file
    if [[ ! -f "$3" ]] || ! echo "$2  $3" | sha256sum -c --quiet - 2>/dev/null; then
        curl -fsSL --retry 2 --max-time 300 "$1" -o "$3.part"
        echo "$2  $3.part" | sha256sum -c --quiet -
        mv "$3.part" "$3"
    fi
}
mkdir -p third_party/appimage "dist/$version"
get "https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-$cpu.AppImage" "$tool" third_party/appimage/appimagetool
get "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$cpu" "$runtime" third_party/appimage/runtime
chmod +x third_party/appimage/appimagetool
qtpaths="${QT_DIR:+$QT_DIR/bin/}qtpaths6"
command -v "$qtpaths" >/dev/null || qtpaths="${QT_DIR:+$QT_DIR/bin/}qtpaths"
plugins=$("$qtpaths" --query QT_INSTALL_PLUGINS)
libraries=$("$qtpaths" --query QT_INSTALL_LIBS)
stage=$(mktemp -d "$build/appimage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
app="$stage/FluxDesk.AppDir"
umask 022
DESTDIR="$PWD/$app" cmake --install "$build" --prefix /usr --strip
for plugin in platforms/libqxcb platforms/libqoffscreen platforms/libqwayland platforms/libqwayland-egl platforms/libqwayland-generic \
              tls/libqopensslbackend imageformats/libqjpeg multimedia/libffmpegmediaplugin platformthemes/libqxdgdesktopportal \
              platforminputcontexts/libcomposeplatforminputcontextplugin platforminputcontexts/libibusplatforminputcontextplugin \
              xcbglintegrations/libqxcb-egl-integration xcbglintegrations/libqxcb-glx-integration; do
    [[ -f "$plugins/$plugin.so" ]] || continue
    install -D "$plugins/$plugin.so" "$app/usr/plugins/$plugin.so"
done
for folder in wayland-shell-integration wayland-graphics-integration-client wayland-decoration-client; do
    if [[ -d "$plugins/$folder" ]]; then cp -r "$plugins/$folder" "$app/usr/plugins/"; fi
done
python3 -B packaging/appimage.py "$app" "$libraries"
printf '[Paths]\nPrefix=..\nPlugins=plugins\n' > "$app/usr/bin/qt.conf"
id=io.github.fluxdeskk.FluxDesk
# No script and no variables in between, so that nothing FluxDesk starts finds these libraries.
ln -s usr/bin/FluxDesk "$app/AppRun"
cp "$app/usr/share/applications/$id.desktop" "$app/$id.desktop"
cp "$app/usr/share/icons/hicolor/scalable/apps/$id.svg" "$app/$id.svg"
ln -s "$id.svg" "$app/.DirIcon"
env -u LD_LIBRARY_PATH -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM_PLUGIN_PATH QT_QPA_PLATFORM=offscreen "$app/AppRun" --check-runtime
name="FluxDesk-$version$suffix-linux-$cpu.AppImage"
ARCH=$cpu VERSION=$version APPIMAGE_EXTRACT_AND_RUN=1 third_party/appimage/appimagetool --no-appstream \
    --runtime-file third_party/appimage/runtime "$app" "dist/$version/$name"
cd "dist/$version"
APPIMAGE_EXTRACT_AND_RUN=1 QT_QPA_PLATFORM=offscreen "./$name" --check-runtime
if [[ -n "${FLUX_GPG_KEY:-}" ]]; then rm -f "$name.asc"; gpg --batch --local-user "$FLUX_GPG_KEY" --armor --detach-sign "$name"; fi
sha256sum "$name" > "$name.sha256"
