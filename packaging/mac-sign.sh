#!/bin/bash
# Sign a finished app, and have Apple notarize it. packaging/mac.sh does both for a package.
#
#   bash packaging/mac-sign.sh sign <app> <folder for temporary files>
#   bash packaging/mac-sign.sh notarize <app> <folder for temporary files>
#
# FLUX_MAC_IDENTITY names the certificate. Without it the signature is ad hoc.
# FLUX_NOTARY_PROFILE names the keychain profile for Apple's notary service.
set -euo pipefail
cd "$(dirname "$0")/.."
step=${1:-} app=${2:?The app is missing} stage=${3:?The folder for temporary files is missing}
identity=${FLUX_MAC_IDENTITY:--}
case "$step" in
sign)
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
        if [[ -d "$camera" ]]; then # Apps before 1.0.2 have none.
            /usr/libexec/PlistBuddy -c "Set :CMIOExtension:CMIOExtensionMachServiceName $team.$id.camera" "$camera/Contents/Info.plist"
            sed "s/TEAM\.BUNDLE/$team.$id/" packaging/camera/camera.entitlements.in > "$stage/camera.entitlements"
            codesign --force --sign "$identity" --timestamp --options runtime --entitlements "$stage/camera.entitlements" "$camera"
        fi
        cp packaging/FluxDesk.entitlements "$stage/app.entitlements"
        # macOS lets only an app with such a profile start a camera extension, and
        # refuses to start an app that claims the right without one. So without it
        # everything but that camera works.
        if [[ -n "${FLUX_MAC_PROFILE:-}" ]]; then
            bash packaging/mac-profile.sh "$FLUX_MAC_PROFILE" "$identity" "$team.$id"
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
    ;;
notarize)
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
    ;;
*) echo "Usage: bash packaging/mac-sign.sh sign|notarize <app> <folder>" >&2; exit 2 ;;
esac
