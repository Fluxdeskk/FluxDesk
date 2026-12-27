#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
lite=OFF
rdp=OFF
for arg; do
    case "$arg" in
        --lite) lite=ON ;;
        --rdp) rdp=ON ;;
        *) echo "Usage: bash packaging/mac.sh [--lite] [--rdp]" >&2; exit 2 ;;
    esac
done
suffix=""
if [[ "$lite" == ON ]]; then suffix+="-lite"; fi
if [[ "$rdp" == ON ]]; then suffix+="-rdp"; fi
arch=$(uname -m)
build=${FLUX_BUILD_DIR:-"build-mac-$arch$suffix"}
qt=${QT_DIR:-$(brew --prefix qt)}
ssl=${OPENSSL_ROOT_DIR:-$(brew --prefix openssl@3)}
export MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-13.0}
export PATH="$qt/bin:$PATH"
export DYLD_FALLBACK_LIBRARY_PATH="$ssl/lib:${DYLD_FALLBACK_LIBRARY_PATH:-/usr/local/lib:/usr/lib}"
cmake -S . -B "$build" -DCMAKE_PREFIX_PATH="$qt" -DOPENSSL_ROOT_DIR="$ssl" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" -DCMAKE_OSX_ARCHITECTURES="$arch" \
    -DCMAKE_BUILD_TYPE=Release ${FFMPEG_ROOT:+"-DFFMPEG_ROOT=$FFMPEG_ROOT"} -DFLUX_LITE="$lite" -DFLUX_FREERDP="$rdp" -DBUILD_TESTING=ON
cmake --build "$build" --parallel "${JOBS:-4}"
if [[ ${GITHUB_ACTIONS:-} == true ]]; then
    ctest --test-dir "$build" --output-on-failure --no-tests=error --timeout 600 --output-junit ci-tests.xml
else
    ctest --test-dir "$build" --output-on-failure --repeat until-pass:2
fi
# A branded build (packaging/brand.py) names the bundle, the program and the archive.
program=FluxDesk
if [[ -f "$build/brand/program" ]]; then program=$(<"$build/brand/program"); fi
[[ "$program" =~ ^[A-Za-z][A-Za-z0-9-]*$ ]]
stage=$(mktemp -d "$build/stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
app="$stage/$program.app"
ditto "$build/$program.app" "$app"
version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")
[[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
out="dist/$version"
mkdir -p "$app/Contents/PlugIns/tls" "$out"
# Qt's TLS plugin loads libssl at runtime, so ordinary library discovery can miss it.
plugdir=$(qtpaths --query QT_INSTALL_PLUGINS)
cp "$plugdir/tls/libqopensslbackend.dylib" "$app/Contents/PlugIns/tls/"
cp -L "$ssl/lib/libssl.3.dylib" "$app/Contents/Frameworks/"
cp -L "$ssl/lib/libcrypto.3.dylib" "$app/Contents/Frameworks/"
chmod u+w "$app/Contents/Frameworks/"lib{ssl,crypto}.3.dylib
install_name_tool -id @rpath/libssl.3.dylib "$app/Contents/Frameworks/libssl.3.dylib"
install_name_tool -id @rpath/libcrypto.3.dylib "$app/Contents/Frameworks/libcrypto.3.dylib"
for file in "$app/Contents/Frameworks/libssl.3.dylib" "$app/Contents/MacOS/$program"; do
    dep=$(otool -L "$file" | awk '/libcrypto\.3\.dylib/ {print $1; exit}')
    if [[ -n "$dep" ]]; then install_name_tool -change "$dep" @rpath/libcrypto.3.dylib "$file"; fi
done
mkdir -p "$app/Contents/Resources" # A renamed client without an icon has none yet.
cp -R packaging/licenses "$app/Contents/Resources/"
cp README.md LICENSE NOTICE TRADEMARKS.md "$app/Contents/Resources/"
mkdir -p "$app/Contents/Resources/guides" "$app/Contents/Resources/docs"
cp guides/desktop.md guides/teams.md guides/tailscale.md guides/distribution.md "$app/Contents/Resources/guides/"
cp docs/mark.svg "$app/Contents/Resources/docs/"
mkdir -p "$app/Contents/Resources/team"
cp team/*.py team/*.{html,css,js,woff2} "$app/Contents/Resources/team/"
# Newer macdeployqt signs ad hoc unless told not to. Qt 6.8 signs only when asked
# and rejects the option. The app is signed below either way.
deploy=(-always-overwrite -no-strip)
if [[ "$(macdeployqt 2>&1 || true)" == *-no-codesign* ]]; then deploy+=(-no-codesign); fi
macdeployqt "$app" "${deploy[@]}"
python3 -B packaging/mac-bundle.py "$app" "$arch"
identity=${FLUX_MAC_IDENTITY:--}
if [[ "$identity" == "-" ]]; then
    codesign --force --deep --sign - "$app"
    # An ad hoc signature names only its own code, so macOS would take every new
    # version for another app and ask again for Screen Recording and Accessibility.
    # This requirement names the bundle instead. Any app
    # signed later with a certificate meets it too.
    id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Contents/Info.plist")
    [[ "$id" =~ ^[A-Za-z0-9.-]+$ ]]
    codesign --force --sign - --requirements "=designated => identifier \"$id\"" "$app"
    codesign --verify -R="identifier \"$id\"" "$app"
else
    id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Contents/Info.plist")
    [[ "$id" =~ ^[A-Za-z0-9.-]+$ ]]
    # The camera for other apps belongs to an app group of this team, which its
    # service has to be named after. Certificates carry the team in parentheses.
    team=${FLUX_MAC_TEAM:-$(sed -n 's/.*(\([A-Z0-9]\{10\}\))$/\1/p' <<< "$identity")}
    [[ "$team" =~ ^[A-Z0-9]{10}$ ]] || { echo "Set FLUX_MAC_TEAM to the ten characters of the team" >&2; exit 1; }
    camera="$app/Contents/Library/SystemExtensions/$id.camera.systemextension"
    /usr/libexec/PlistBuddy -c "Set :CMIOExtension:CMIOExtensionMachServiceName $team.$id.camera" "$camera/Contents/Info.plist"
    sed "s/TEAM\.BUNDLE/$team.$id/" packaging/camera/camera.entitlements.in > "$stage/camera.entitlements"
    codesign --force --sign "$identity" --timestamp --options runtime --entitlements "$stage/camera.entitlements" "$camera"
    cp packaging/FluxDesk.entitlements "$stage/app.entitlements"
    # macOS lets only an app with such a profile start a camera extension, and
    # refuses to start an app that claims the right without one. So without it
    # everything but that camera works.
    if [[ -n "${FLUX_MAC_PROFILE:-}" ]]; then
        cp "$FLUX_MAC_PROFILE" "$app/Contents/embedded.provisionprofile"
        for entry in "com.apple.developer.system-extension.install bool true" "com.apple.application-identifier string $team.$id" \
                     "com.apple.developer.team-identifier string $team"; do
            /usr/libexec/PlistBuddy -c "Add :$entry" "$stage/app.entitlements"
        done
    else
        echo "Without FLUX_MAC_PROFILE this app cannot offer its camera to other programs." >&2
    fi
    # Sign nested code inside out with the same Developer ID.
    while IFS= read -r -d '' item; do
        codesign --force --sign "$identity" --timestamp --options runtime "$item"
    done < <(find "$app/Contents" -depth \( -name '*.framework' -o -name '*.dylib' -o -name '*.app' -o -name '*.driver' \) -print0)
    codesign --force --sign "$identity" --timestamp --options runtime \
        --entitlements "$stage/app.entitlements" "$app"
fi
codesign --verify --deep --strict "$app"
env -u DYLD_FALLBACK_LIBRARY_PATH -u DYLD_LIBRARY_PATH -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM_PLUGIN_PATH \
    "$app/Contents/MacOS/$program" --check-runtime
if [[ "$rdp" == ON ]]; then
    # Repeat the real RDP session with the libraries the bundle ships. dyld
    # takes FreeRDP, OpenSSL and the transport from Frameworks before rpaths.
    DYLD_LIBRARY_PATH="$app/Contents/Frameworks" \
        ctest --test-dir "$build" -R '^rdp-session$' --no-tests=error --output-on-failure
fi
label=local
if [[ -n "${FLUX_NOTARY_PROFILE:-}" ]]; then
    [[ "$identity" != "-" ]] || { echo "Notarization needs FLUX_MAC_IDENTITY" >&2; exit 1; }
    ditto -c -k --keepParent "$app" "$stage/notary.zip"
    xcrun notarytool submit "$stage/notary.zip" --keychain-profile "$FLUX_NOTARY_PROFILE" --wait | tee "$stage/notary.txt"
    if ! grep -q 'status: Accepted' "$stage/notary.txt"; then
        # Apple's log names each file it refused and why.
        xcrun notarytool log "$(awk '$1=="id:" {print $2; exit}' "$stage/notary.txt")" --keychain-profile "$FLUX_NOTARY_PROFILE" >&2
        exit 1
    fi
    xcrun stapler staple "$app"
    xcrun stapler validate "$app"
    spctl --assess --type execute "$app"
    label=notarized
fi
archive="$program-$version$suffix-mac-$arch-$label.zip"
ditto -c -k --sequesterRsrc --keepParent "$app" "$out/$archive"
(cd "$out" && shasum -a 256 "$archive" > "$archive.sha256")
echo "$out/$archive"
