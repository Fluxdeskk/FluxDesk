#!/usr/bin/env bash
# Build a standalone FluxDesk bundle and a local repository. This is a
# direct-distribution build, unrelated to the Flathub submission repository.
# FLUX_BRAND_FILE builds a renamed client (packaging/brand.py) under its own id,
# command and bundle name. --dry-run prints these names without building.
set -euo pipefail
dry=false
if [[ "${1:-}" == "--dry-run" ]]; then dry=true; shift; fi
if (($#)); then echo "Usage: bash packaging/flatpak.sh [--dry-run]" >&2; exit 2; fi
brand_file=""
if [[ -n "${FLUX_BRAND_FILE:-}" ]]; then
    brand_file="$(cd "$(dirname "$FLUX_BRAND_FILE")" && pwd)/$(basename "$FLUX_BRAND_FILE")"
fi
cd "$(dirname "$0")/.."
id=io.github.fluxdeskk.FluxDesk
program=FluxDesk
brand=()
if [[ -n "$brand_file" ]]; then
    values=$(python3 -I packaging/brand.py "$brand_file")
    id=$(sed -n 's/^-DFLUX_BRAND_ID=//p' <<<"$values")
    program=$(sed -n 's/^-DFLUX_BRAND_FILE_NAME=//p' <<<"$values")
    # The FluxDesk logo stays out of a renamed client, and AppStream needs an icon.
    if ! grep -q '^-DFLUX_BRAND_ICON=.' <<<"$values"; then echo "Add an icon to the brand file. A Flatpak needs one." >&2; exit 1; fi
    # The build sees only the brand file's folder, so keep the icon in it.
    brand=(--bind-mount="/run/fluxbrand=$(dirname "$brand_file")" --env="FLUX_BRAND_FILE=/run/fluxbrand/$(basename "$brand_file")")
fi
kde=6.11
rust=25.08
jobs=${JOBS:-4}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]]
version=$(sed -n 's/^project(FluxDesk VERSION \([0-9.]*\) .*/\1/p' CMakeLists.txt)
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
if $dry; then
    printf 'id=%s\ncommand=%s\nbundle=%s\n' "$id" "$program" "$program-$version-linux-<arch>.flatpak"
    exit 0
fi
arch=$(flatpak --default-arch)
out="$PWD/dist/$version"
mkdir -p "$out" build-flatpak
stage=$(mktemp -d "$PWD/build-flatpak/stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
src="$stage/source"
app="$stage/app"
mkdir -p "$src/.cargo" "$src/docs" "$src/net" "$src/third_party"
cp CMakeLists.txt README.md LICENSE NOTICE TRADEMARKS.md "$src/"
cp docs/mark.svg "$src/docs/"
cp -R src guides lib packaging tests "$src/"
cp -R net/{Cargo.toml,Cargo.lock,src} "$src/net/"
cp -R third_party/{alacritty_terminal,lz4,miniaudio,netwatch,noq-proto,russh} "$src/third_party/"
(
    cd "$src"
    cargo vendor --locked --versioned-dirs --manifest-path net/Cargo.toml vendor > cargo-config.toml
    mv cargo-config.toml .cargo/config.toml
)

# Only the PDF module of the matching Qt BaseApp is needed. Keep the browser
# engine, SDK, headers, Cargo cache and build directory out of the export.
qt=$(flatpak info --show-location "io.qt.qtwebengine.BaseApp//$kde")/files
toolchain=$(flatpak info --show-location "org.freedesktop.Sdk.Extension.rust-stable//$rust")/files
flatpak build-init "$app" "$id" org.kde.Sdk org.kde.Platform "$kde"
lib="$arch-linux-gnu"
mkdir -p "$src/qt/include" "$src/qt/lib/$lib/cmake"
cp -R "$qt/include/QtPdf" "$src/qt/include/"
cp -R "$qt/lib/$lib/cmake/Qt6Pdf" "$src/qt/lib/$lib/cmake/"
cp -a "$qt/lib/$lib"/libQt6Pdf.so* "$src/qt/lib/$lib/"
mkdir -p "$app/files/lib" "$app/files/share/licenses/$id"
cp -L "$qt/lib/libQt6Pdf.so.6" "$app/files/lib/"
cp -R "$qt/share/licenses/io.qt.qtwebengine.BaseApp/qt6-qtwebengine" "$app/files/share/licenses/$id/"
flatpak build --unshare=network --die-with-parent \
    --bind-mount="/run/fluxdesk=$src" --build-dir=/run/fluxdesk \
    --filesystem="$toolchain:ro" --env="PATH=$toolchain/bin:/app/bin:/usr/bin" \
    --env="PDF_CMAKE=/run/fluxdesk/qt/lib/$lib/cmake/Qt6Pdf" \
    --env=CARGO_HOME=/run/fluxdesk/cargo --env=CARGO_NET_OFFLINE=true \
    --env="CARGO_BUILD_JOBS=$jobs" --env="CMAKE_BUILD_PARALLEL_LEVEL=$jobs" --env="FLUX_STATS_URL=${FLUX_STATS_URL:-}" "${brand[@]}" \
    "$app" sh -ec '
        cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/app \
            -DFLUX_INCLUDE_SERVER=OFF -DBUILD_TESTING=ON -DQt6Pdf_DIR="$PDF_CMAKE"
        cmake --build build --target FluxDesk FluxCheck
        cmake --install build
    '
desktop-file-validate "$app/files/share/applications/$id.desktop"
appstreamcli validate --no-net "$app/files/share/metainfo/$id.metainfo.xml"
appstreamcli compose --no-net --prefix=/ --origin="$id" \
    --data-dir="$app/files/share/app-info/xmls" --icons-dir="$app/files/share/app-info/icons/flatpak" \
    "$app/files"
# The two names let it lock this computer, also at the end of privacy mode.
flatpak build-finish --command="$program" --share=network --share=ipc --socket=wayland \
    --socket=fallback-x11 --socket=pulseaudio --filesystem=xdg-run/pipewire-0 --device=all \
    --talk-name=org.freedesktop.ScreenSaver --talk-name=org.gnome.ScreenSaver \
    --filesystem="xdg-videos/$program:create" "$app"
flatpak build --runtime --env=QT_QPA_PLATFORM=offscreen "$app" "/app/bin/$program" --check-runtime
flatpak build --runtime --env=QT_QPA_PLATFORM=offscreen --bind-mount="/run/fluxdesk=$src" \
    "$app" /run/fluxdesk/build/FluxCheck

sign=()
if [[ -n "${FLUX_FLATPAK_KEY:-}" ]]; then sign+=("--gpg-sign=$FLUX_FLATPAK_KEY"); fi
repo="$out/flatpak-repo"
bundle="$program-$version-linux-$arch.flatpak"
flatpak build-export "${sign[@]}" "$repo" "$app" stable
flatpak build-update-repo "${sign[@]}" "$repo"
flatpak build-bundle --runtime-repo=https://dl.flathub.org/repo/flathub.flatpakrepo \
    "$repo" "$stage/$bundle" "$id" stable
mv -f "$stage/$bundle" "$out/$bundle"
(cd "$out" && sha256sum "$bundle" > "$bundle.sha256")
echo "$out/$bundle"
