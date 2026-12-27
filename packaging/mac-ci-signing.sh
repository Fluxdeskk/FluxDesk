#!/bin/bash
# Prepare a Mac of GitHub Actions for signing, from the repository's secrets in the environment.
# Later steps find FLUX_MAC_IDENTITY and FLUX_NOTARY_PROFILE. See guides/distribution.md.
set -euo pipefail
# Forks have no certificate. Their apps get an ad hoc signature.
if [[ -z "$MAC_CERT_P12" ]]; then echo "No certificate, so the apps are signed ad hoc"; exit 0; fi
keychain="$RUNNER_TEMP/signing.keychain-db"
secret=$(openssl rand -hex 24)
security create-keychain -p "$secret" "$keychain"
security set-keychain-settings -lut 21600 "$keychain"
security unlock-keychain -p "$secret" "$keychain"
printf %s "$MAC_CERT_P12" | base64 --decode > "$RUNNER_TEMP/cert.p12"
security import "$RUNNER_TEMP/cert.p12" -k "$keychain" -P "$MAC_CERT_PASSWORD" -T /usr/bin/codesign
rm "$RUNNER_TEMP/cert.p12"
security set-key-partition-list -S apple-tool:,apple: -s -k "$secret" "$keychain" > /dev/null
# The login keychain stays the default one, as the tests use it.
security list-keychains -d user -s "$keychain" login.keychain-db
identity=$(security find-identity -v -p codesigning "$keychain" | sed -n 's/.*"\(Developer ID Application: .*\)"$/\1/p' | head -1)
team=$(sed -n 's/.*(\([A-Z0-9]\{10\}\))$/\1/p' <<< "$identity")
if [[ -z "$team" ]]; then echo "MAC_CERT_P12 holds no valid Developer ID Application identity" >&2; exit 1; fi
xcrun notarytool store-credentials fluxdesk --apple-id "$APPLE_ID" --team-id "$team" --password "$APPLE_APP_PASSWORD"
echo "FLUX_MAC_IDENTITY=$identity" >> "$GITHUB_ENV"
echo "FLUX_NOTARY_PROFILE=fluxdesk" >> "$GITHUB_ENV"
# With this profile the app may offer its camera to other programs.
if [[ -n "${MAC_PROFILE:-}" ]]; then
    printf %s "$MAC_PROFILE" | base64 --decode > "$RUNNER_TEMP/FluxDesk.provisionprofile"
    echo "FLUX_MAC_PROFILE=$RUNNER_TEMP/FluxDesk.provisionprofile" >> "$GITHUB_ENV"
fi
