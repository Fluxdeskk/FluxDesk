#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
edition=full
lite=OFF
if [[ "${1:-}" == "--lite" ]]; then edition=lite; lite=ON; shift; fi
if (($#)); then echo "Usage: bash packaging/linux.sh [--lite]" >&2; exit 2; fi
build="build-linux-$edition"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DFLUX_LITE="$lite" -DBUILD_TESTING=ON
cmake --build "$build" --parallel "${JOBS:-4}"
if [[ ${GITHUB_ACTIONS:-} == true ]]; then
    # Two at once, as most of them wait for something. A shared runner can be slow for a moment, so each gets a
    # second try. ci-run.py names the ones that needed it.
    ctest --test-dir "$build" --parallel 2 --repeat until-pass:2 --output-on-failure --no-tests=error --timeout 600 --output-junit ci-tests.xml
else
    ctest --test-dir "$build" --output-on-failure --repeat until-pass:2
fi
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
# A branded build (packaging/brand.py) names the program and the archive.
program=FluxDesk
if [[ -f "$build/brand/program" ]]; then program=$(<"$build/brand/program"); fi
[[ "$program" =~ ^[A-Za-z][A-Za-z0-9-]*$ ]]
dir="$program-$version-$edition-linux-$(uname -m)"
stage=$(mktemp -d "$build/stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
cmake --install "$build" --prefix "$PWD/$stage/$dir"
ln -s "bin/$program" "$stage/$dir/$program"
# It starts with the Qt of the system. Where only a kit is, as for the AppImage, with that one.
kit=()
if [[ -n "${QT_DIR:-}" ]]; then kit=(LD_LIBRARY_PATH="$QT_DIR/lib"); fi
env -u LD_LIBRARY_PATH -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM_PLUGIN_PATH ${kit[@]+"${kit[@]}"} \
    "$stage/$dir/$program" --check-runtime
mkdir -p "dist/$version"
tar -C "$stage" -czf "dist/$version/$dir.tar.gz" "$dir"
(cd "dist/$version" && sha256sum "$dir.tar.gz" > "$dir.tar.gz.sha256")
