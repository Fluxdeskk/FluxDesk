#!/usr/bin/env bash
# Make a deb or an rpm from what packaging/linux.sh built, on a system of the same family:
#   bash packaging/linux-packages.sh deb|rpm [--lite]
# FLUX_GPG_KEY signs them: an rpm inside, a deb with a .asc file beside it.
set -euo pipefail
cd "$(dirname "$0")/.."
kind="${1:-}"
edition=full
flags=()
if [[ "${2:-}" == "--lite" ]]; then edition=lite; flags=(--lite); fi
if [[ "$kind" != deb && "$kind" != rpm ]] || (($#>1)) && [[ "${2:-}" != "--lite" || $# -gt 2 ]]; then
    echo "Usage: bash packaging/linux-packages.sh deb|rpm [--lite]" >&2; exit 2
fi
build="build-linux-$edition"
if [[ -f "$build/brand/program" ]]; then echo "A branded build has no deb or rpm. Use its archive or the Flatpak." >&2; exit 1; fi
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
cpu=$(uname -m)
stage=$(mktemp -d "$build/package.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
chmod 755 "$stage"
umask 022
DESTDIR="$PWD/$stage" cmake --install "$build" --prefix /usr --strip
name="FluxDesk-$version-$edition-linux-$cpu.$kind"
mkdir -p "dist/$version"
python3 -I packaging/linux-packages.py "$kind" "$stage" "dist/$version/$name" --version "$version" --cpu "$cpu" "${flags[@]}"
cd "dist/$version"
if [[ -n "${FLUX_GPG_KEY:-}" ]]; then
    if [[ "$kind" == rpm ]]; then rpmsign --define "_gpg_name $FLUX_GPG_KEY" --addsign "$name"
    else rm -f "$name.asc"; gpg --batch --local-user "$FLUX_GPG_KEY" --armor --detach-sign "$name"; fi
fi
sha256sum "$name" > "$name.sha256"
