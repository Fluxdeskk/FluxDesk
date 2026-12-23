#!/bin/bash
# Builds OpenSSL 3 for the Android app: bash packaging/android/openssl.sh <ABI> <prefix>
# ANDROID_NDK_ROOT is the NDK. OPENSSL_TARBALL can name a downloaded source
# archive. It is checked either way.
set -euo pipefail
version=3.6.4
digest=9bffaa1ad1e07b354c21bd3324ec02fa15579f45a7d0494b3e74bc449b7333ef
abi=${1:?Name an ABI, such as arm64-v8a}
prefix=${2:?Name a folder for the result}
ndk=${ANDROID_NDK_ROOT:?Set ANDROID_NDK_ROOT to the Android NDK}
here=$(cd "$(dirname "$0")" && pwd)
case "$abi" in
    arm64-v8a) target=arm64 ;;
    armeabi-v7a) target=arm ;;
    x86_64) target=x86_64 ;;
    x86) target=x86 ;;
    *) echo "Unknown ABI: $abi" >&2; exit 2 ;;
esac
tools=$(echo "$ndk"/toolchains/llvm/prebuilt/*/bin)
[[ -d "$tools" ]] || { echo "No compiler in $ndk" >&2; exit 2; }
mkdir -p "$prefix"
prefix=$(cd "$prefix" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
tarball=${OPENSSL_TARBALL:-}
if [[ -z "$tarball" ]]; then
    tarball="$work/openssl.tar.gz"
    curl --proto '=https' --tlsv1.2 -fsSL --retry 3 -o "$tarball" \
        "https://github.com/openssl/openssl/releases/download/openssl-$version/openssl-$version.tar.gz"
fi
found=$( (sha256sum "$tarball" 2>/dev/null || shasum -a 256 "$tarball") | cut -d' ' -f1)
[[ "$found" == "$digest" ]] || { echo "The OpenSSL source archive does not match its SHA-256." >&2; exit 1; }
mkdir "$work/src"
tar xzf "$tarball" -C "$work/src" --strip-components 1
cd "$work/src"
export ANDROID_NDK_ROOT="$ndk" PATH="$tools:$PATH"
# API 28 is the first that Qt 6.8 supports. Devices with 16 KB pages need the alignment.
./Configure --config="$here/openssl.conf" "fluxdesk-android-$target" -D__ANDROID_API__=28 \
    shared no-tests no-apps no-docs no-engine no-legacy no-module \
    --prefix="$prefix" --libdir=lib -Wl,-z,max-page-size=16384
make -j"${JOBS:-4}" build_libs
make install_dev
"$tools/llvm-strip" --strip-unneeded "$prefix/lib/libssl_3.so" "$prefix/lib/libcrypto_3.so"
"$tools/llvm-readelf" -d "$prefix/lib/libssl_3.so" | grep -q 'libcrypto_3\.so' # Both keep their names.
echo "OpenSSL $version for $abi is in $prefix"
