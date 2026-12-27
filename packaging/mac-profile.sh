#!/bin/bash
# Check that a provisioning profile fits. macOS refuses to start an app whose profile
# names another app, or lacks the certificate that signed it. Two certificates of one
# developer carry the same name, so this compares fingerprints.
#
#   bash packaging/mac-profile.sh <profile> <identity> <team.bundle>
set -euo pipefail
profile=${1:?The profile is missing} identity=${2:?The identity is missing} app=${3:?The app is missing}
plist=$(mktemp)
trap 'rm -f -- "$plist"' EXIT
security cms -D -i "$profile" > "$plist" 2>/dev/null || { echo "$profile is not a provisioning profile" >&2; exit 1; }
read_key() { /usr/libexec/PlistBuddy -c "Print :$1" "$plist" 2>/dev/null || true; }
[[ "$(read_key Entitlements:com.apple.application-identifier)" == "$app" ]] || { echo "The profile is not for $app" >&2; exit 1; }
[[ "$(read_key Entitlements:com.apple.developer.system-extension.install)" == true ]] || { echo "The profile lacks the System Extension capability" >&2; exit 1; }
[[ "$(read_key ProvisionsAllDevices)" == true ]] || { echo "The profile is not of the kind Developer ID" >&2; exit 1; }
print() { openssl x509 "$@" -noout -fingerprint -sha1 | sed 's/.*=//; s/://g'; }
if [[ "$identity" =~ ^[0-9A-Fa-f]{40}$ ]]; then used=$identity; else used=$(security find-certificate -c "$identity" -p | print); fi
count=$(plutil -extract DeveloperCertificates raw -o - "$plist")
for ((i=0; i<count; i++)); do
    held=$(plutil -extract "DeveloperCertificates.$i" raw -o - "$plist" | base64 --decode | print -inform der)
    if [[ "$held" == "$used" ]]; then echo "The profile fits $app and the certificate"; exit 0; fi
done
echo "The profile lacks the certificate that signs, $used. Edit it at developer.apple.com and choose that one." >&2
exit 1
