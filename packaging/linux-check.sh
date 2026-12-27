#!/usr/bin/env bash
# Install, start, upgrade and remove Linux packages for real, and look whether anything stays.
#   bash packaging/linux-check.sh deb|rpm|appimage FILE...
# It changes the whole computer, so only use a build machine, a container or a virtual machine.
set -euo pipefail
kind="$1"; shift
if [[ "${GITHUB_ACTIONS:-}" != true && "${FLUX_CHECK_HERE:-}" != yes ]]; then echo "Set FLUX_CHECK_HERE=yes on a machine that is thrown away." >&2; exit 2; fi
root=(); if ((EUID)); then root=(sudo); fi
here=$(cd "$(dirname "$0")" && pwd)
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
export QT_QPA_PLATFORM=offscreen
# As root, a command is for someone else, so a container gets an ordinary account.
as=()
if ((EUID==0)); then id fluxcheck >/dev/null 2>&1 || useradd -m fluxcheck; chown fluxcheck "$home"; as=(runuser -u fluxcheck --); fi
# A profile of its own, as someone's settings may be here.
flux() { "${as[@]}" env HOME="$home" XDG_CONFIG_HOME="$home/config" XDG_DATA_HOME="$home/data" "$@"; }
check() { if ! eval "$2"; then echo "Failed: $1" >&2; exit 1; fi; echo "ok: $1"; }
try() {
    local program="$1" installation="$2" # check has a $1 and $2 of its own.
    check "it starts" '[[ "$(flux "$program" --version)" == "FluxDesk"* ]]'
    check "it has all that it needs" 'flux "$program" --check-runtime'
    printf 'nine lives of a cat\n' | flux "$program" --set-password
    flux "$program" --status > "$home/status.json"
    check "the status is right" 'python3 -c "import json,sys;s=json.load(open(sys.argv[1]));sys.exit(not(s[\"password\"] and s[\"installation\"]==sys.argv[2]))" "$home/status.json" "$installation"'
    flux "$program" --clear-password
}
for file in "$@"; do
    echo "== $file"
    file=$(realpath "$file")
    if [[ "$kind" == appimage ]]; then
        chmod +x "$file"
        export APPIMAGE_EXTRACT_AND_RUN=1
        try "$file" AppImage
        flux "$file" --open-at-sign-in on
        check "sign-in opens the file itself" 'grep -q "Exec=\"$file\" --background" "$home"/config/autostart/*.desktop'
        flux "$file" --open-at-sign-in off
        inside=$(mktemp -d)
        (cd "$inside" && for part in usr/lib usr/share/licenses; do "$file" --appimage-extract "$part" >/dev/null; done)
        check "both halves of OpenSSL came along" '[[ -f "$inside/squashfs-root/usr/lib/libssl.so.3" && -f "$inside/squashfs-root/usr/lib/libcrypto.so.3" ]]'
        check "each library came with its license" 'python3 -B "$here/notices.py" "$inside"/squashfs-root/usr/share/licenses/* "$inside/squashfs-root/usr/lib"'
        rm -rf -- "$inside"
        continue
    fi
    if [[ "$kind" == deb ]]; then
        name=$(dpkg-deb -f "$file" Package)
        "${root[@]}" env DEBIAN_FRONTEND=noninteractive apt-get install -y "$file"
        "${root[@]}" env DEBIAN_FRONTEND=noninteractive apt-get install -y --reinstall "$file"
    else
        name=$(rpm -qp --qf '%{NAME}' "$file")
        "${root[@]}" dnf install -y --nogpgcheck "$file"
        "${root[@]}" dnf reinstall -y --nogpgcheck "$file"
    fi
    try /usr/bin/FluxDesk package
    if command -v desktop-file-validate >/dev/null; then check "the desktop entry is right" 'desktop-file-validate /usr/share/applications/io.github.fluxdeskk.FluxDesk.desktop'; fi
    if [[ -d /run/systemd/system && -e /dev/dri ]]; then
        # Before sign-in, for the person who runs this, with a password that nobody else has.
        person=$(id -un); if ((EUID==0)); then person=${SUDO_USER:-}; fi
        if [[ -n "$person" ]]; then
            printf '{"format":1,"person":"%s","password":"%s","unattended":true}' "$person" "$(openssl rand -hex 12)" | "${root[@]}" FluxDesk --silent-setup -
            check "the service runs" 'systemctl is-active --quiet "$name-login.service"'
            if ((EUID)); then FluxDesk --clear-password; fi
        fi
    fi
    if [[ "$kind" == deb ]]; then "${root[@]}" env DEBIAN_FRONTEND=noninteractive apt-get purge -y "$name"; else "${root[@]}" dnf remove -y "$name"; fi
    for left in /usr/bin/FluxDesk /usr/lib/fluxdesk /usr/share/fluxdesk "/var/lib/$name" "/etc/systemd/system/$name-login.service" /etc/xdg/FluxDesk; do
        check "$left is gone" '[[ ! -e "$left" ]]'
    done
done
echo "All packages passed."
