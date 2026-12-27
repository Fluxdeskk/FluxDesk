#!/bin/bash
# Builds the Android app as an APK: bash packaging/android.sh [ABI]
#
# Needs ANDROID_SDK_ROOT, ANDROID_NDK_ROOT, a JDK 17 (JAVA_HOME), QT_ANDROID (the
# Qt 6.8 kit for the ABI), QT_DIR (the same Qt for this computer), Rust with the
# target of the ABI, CMake and Ninja.
#
# Android installs only signed apps, and updates only with the same key. Set
# FLUX_ANDROID_KEYSTORE, FLUX_ANDROID_KEY_ALIAS and FLUX_ANDROID_KEYSTORE_PASSWORD
# for yours. Without them the APK gets the debug key of this computer, made if
# there is none, and its name ends in -debugkey.
set -euo pipefail
cd "$(dirname "$0")/.."
abi=${1:-arm64-v8a}
: "${ANDROID_SDK_ROOT:?Set ANDROID_SDK_ROOT to the Android SDK}" "${ANDROID_NDK_ROOT:?Set ANDROID_NDK_ROOT to the Android NDK}"
: "${QT_ANDROID:?Set QT_ANDROID to the Qt kit for Android}" "${QT_DIR:?Set QT_DIR to the Qt kit for this computer}"
case "$abi" in
    arm64-v8a) triple=aarch64-linux-android ;;
    armeabi-v7a) triple=armv7-linux-androideabi ;;
    x86_64) triple=x86_64-linux-android ;;
    x86) triple=i686-linux-android ;;
    *) echo "Unknown ABI: $abi" >&2; exit 2 ;;
esac
if command -v rustup >/dev/null && ! rustup target list --installed | grep -qx "$triple"; then rustup target add "$triple"; fi
build=${FLUX_BUILD_DIR:-"build-android-$abi"}
ssl=${FLUX_OPENSSL_ROOT:-"$PWD/$build/openssl"}
if [[ ! -f "$ssl/lib/libssl_3.so" ]]; then bash packaging/android/openssl.sh "$abi" "$ssl"; fi
"$QT_ANDROID/bin/qt-cmake" -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DQT_HOST_PATH="$QT_DIR" \
    -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" -DANDROID_ABI="$abi" -DFLUX_OPENSSL_ROOT="$ssl"
cmake --build "$build" --target FluxDeskMobile --parallel "${JOBS:-4}"
cmake --build "$build" --target apk
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
raw=$(find "$build/android-build" -name '*.apk' -path '*outputs*' -newer "$build/libFluxDeskMobile_$abi.so" | head -1)
[[ -n "$raw" ]] || raw=$(find "$build/android-build" -name '*.apk' -path '*outputs*' | head -1)
[[ -f "$raw" ]] || { echo "Gradle made no APK." >&2; exit 1; }
tools=$(find "$ANDROID_SDK_ROOT/build-tools" -mindepth 1 -maxdepth 1 -type d | sort -V | tail -1)
name="FluxDesk-$version-android-$abi"
keystore=${FLUX_ANDROID_KEYSTORE:-}
if [[ -n "$keystore" ]]; then
    alias=${FLUX_ANDROID_KEY_ALIAS:?Set FLUX_ANDROID_KEY_ALIAS}
    export FLUX_ANDROID_KEYSTORE_PASSWORD=${FLUX_ANDROID_KEYSTORE_PASSWORD:?Set FLUX_ANDROID_KEYSTORE_PASSWORD}
else
    # The debug key of Android's own tools. Everyone knows its password.
    keystore="$HOME/.android/debug.keystore" alias=androiddebugkey name+=-debugkey
    export FLUX_ANDROID_KEYSTORE_PASSWORD=android
    if [[ ! -f "$keystore" ]]; then
        mkdir -p "$HOME/.android"
        "${JAVA_HOME:+$JAVA_HOME/bin/}keytool" -genkeypair -keystore "$keystore" -storepass android -keypass android \
            -alias "$alias" -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US"
    fi
fi
out="dist/$version"
mkdir -p "$out"
aligned=$(mktemp "$build/aligned.XXXXXXXX")
trap 'rm -f -- "$aligned"' EXIT
"$tools/zipalign" -f -p 4 "$raw" "$aligned"
"$tools/apksigner" sign --ks "$keystore" --ks-key-alias "$alias" --ks-pass env:FLUX_ANDROID_KEYSTORE_PASSWORD \
    --out "$out/$name.apk" "$aligned"
rm -f -- "$out/$name.apk.idsig"
"$tools/apksigner" verify --min-sdk-version 28 "$out/$name.apk"
# What has to be inside, for a phone to start it.
listing=$("$tools/aapt2" dump badging "$out/$name.apk")
for want in "package: name='io.github.fluxdeskk.FluxDesk'" "minSdkVersion:'28'" "native-code: '$abi'"; do
    grep -qF "$want" <<<"$listing" || { echo "The APK lacks $want" >&2; exit 1; }
done
# The icon on the home screen starts an alias, which the listing leaves out. What is behind it takes nothing from other apps.
manifest=$("$tools/aapt2" dump xmltree --file AndroidManifest.xml "$out/$name.apk")
for want in "android.intent.category.LAUNCHER" "io.github.fluxdeskk.FluxDesk.Main"; do
    grep -qF "$want" <<<"$manifest" || { echo "The manifest of the APK lacks $want" >&2; exit 1; }
done
files=$(unzip -Z1 "$out/$name.apk")
for want in "libFluxDeskMobile_$abi.so" libssl_3.so libcrypto_3.so libc++_shared.so "libplugins_platforms_qtforandroid_$abi.so" \
            "libplugins_tls_qopensslbackend_$abi.so"; do
    grep -qx "lib/$abi/$want" <<<"$files" || { echo "The APK lacks $want" >&2; exit 1; }
done
(cd "$out" && (sha256sum "$name.apk" 2>/dev/null || shasum -a 256 "$name.apk"))
echo "$out/$name.apk"
