#!/bin/bash
# Sign SHA256SUMS.txt of a release. The list names every package, so one
# signature covers them all.
#
#   RELEASE_GPG_KEY="$(cat private-key.asc)" bash packaging/sign-release.sh <folder>
#
# packaging/release-key.asc is the public half. People check a download with it.
set -euo pipefail
folder=${1:?Usage: bash packaging/sign-release.sh <folder>}
public="$(cd "$(dirname "$0")" && pwd)/release-key.asc"
[[ -n "${RELEASE_GPG_KEY:-}" ]] || { echo "RELEASE_GPG_KEY holds no key" >&2; exit 1; }
home=$(mktemp -d)
trap 'GNUPGHOME="$home/sign" gpgconf --kill all || true; rm -rf -- "$home"' EXIT
mkdir -m 700 "$home/sign" "$home/check"
gpg() { command gpg --batch --quiet --no-tty "$@"; }
key=$(GNUPGHOME="$home/check" gpg --with-colons --show-keys "$public" | awk -F: '$1=="fpr" {print $10; exit}')
GNUPGHOME="$home/sign" gpg --import <<< "$RELEASE_GPG_KEY"
# RSA with SHA-512, which the GnuPG of every supported distribution knows.
GNUPGHOME="$home/sign" gpg --yes --local-user "$key!" --digest-algo SHA512 --armor --detach-sign \
    --output "$folder/SHA256SUMS.txt.asc" "$folder/SHA256SUMS.txt"
# Check it as people do, with nothing but the public key.
GNUPGHOME="$home/check" gpg --import "$public"
GNUPGHOME="$home/check" gpg --status-fd 1 --verify "$folder/SHA256SUMS.txt.asc" "$folder/SHA256SUMS.txt" 2>/dev/null |
    grep -q "^\[GNUPG:\] VALIDSIG $key " || { echo "The signature does not match packaging/release-key.asc" >&2; exit 1; }
echo "Signed $folder/SHA256SUMS.txt with $key"
