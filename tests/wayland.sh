#!/usr/bin/env bash
# Run only against a new, private compositor with one generated display.
set -euo pipefail
check=$(realpath "${1:?Usage: bash tests/wayland.sh build-linux-full/FluxCheck}")
[[ -x "$check" && $EUID != 0 ]]
base=$(mktemp -d)
cleanup() {
    # The document portal unmounts asynchronously when the private bus exits.
    for dir in "$base"/{allow,cancel}/doc; do
        for i in {1..50}; do
            mountpoint -q "$dir" || break
            sleep 0.1
        done
        if mountpoint -q "$dir"; then echo "Still mounted: $dir" >&2; return 1; fi
    done
    rm -rf --one-file-system -- "$base"
}
trap cleanup EXIT
for mode in allow cancel; do
    mkdir -m 700 "$base/$mode"
    env -u DISPLAY -u WAYLAND_DISPLAY -u SWAYSOCK -u DBUS_SESSION_BUS_ADDRESS \
        -u PIPEWIRE_REMOTE -u PIPEWIRE_RUNTIME_DIR -u XDG_CONFIG_HOME \
        HOME="$base/$mode" XDG_RUNTIME_DIR="$base/$mode" XDG_CURRENT_DESKTOP=sway \
        XDG_SESSION_TYPE=wayland QT_QPA_PLATFORM=wayland \
        dbus-run-session -- bash -es -- "$check" "$mode" <<'EOS'
set -euo pipefail
cd "$HOME"
children=()
trap 'kill "${children[@]}" 2>/dev/null || true; wait' EXIT
printf 'xwayland disable\noutput HEADLESS-1 mode 1280x720\n' > sway.conf
WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
    sway -c "$HOME/sway.conf" >sway.log 2>&1 &
children+=("$!")
for i in {1..60}; do
    socket=$(find "$XDG_RUNTIME_DIR" -type s -name 'wayland-*' -print -quit)
    [[ -z "$socket" ]] || break
    sleep 0.1
done
[[ -n "$socket" ]] || { cat sway.log; exit 1; }
export WAYLAND_DISPLAY="${socket##*/}"
dbus-update-activation-environment WAYLAND_DISPLAY
chooser='echo HEADLESS-1'
if [[ "$2" == cancel ]]; then chooser=false; fi
printf '[screencast]\nchooser_type=simple\nchooser_cmd=%s\n' "$chooser" > picker.conf
pipewire >pipewire.log 2>&1 &
children+=("$!")
sleep 0.5
wireplumber >wireplumber.log 2>&1 &
children+=("$!")
# Wait for our configured backend before the portal can auto-start the
# default picker. Query the bus itself so the probe never starts a service.
wait_for_owner() {
    local name=$1 pid=$2 owner=""
    for i in {1..150}; do
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        owner=$(dbus-send --session --print-reply --dest=org.freedesktop.DBus \
            /org/freedesktop/DBus org.freedesktop.DBus.GetConnectionUnixProcessID \
            "string:$name" 2>/dev/null || true)
        if grep -Eq "uint32 ${pid}$" <<<"$owner"; then return 0; fi
        sleep 0.1
    done
    echo "Expected $name to be owned by PID $pid, got $owner" >&2
    tail -n 30 ./*.log >&2
    return 1
}
/usr/libexec/xdg-desktop-portal-wlr -c "$HOME/picker.conf" -l INFO >picker.log 2>&1 &
children+=("$!")
wait_for_owner org.freedesktop.impl.portal.desktop.wlr "$!"
/usr/libexec/xdg-desktop-portal >portal.log 2>&1 &
children+=("$!")
wait_for_owner org.freedesktop.portal.Desktop "$!"
echo "Wayland portal ready for $2"
status=0
timeout 90 "$1" --desktop >check.log 2>&1 || status=$?
if [[ "$2" == allow ]]; then
    if [[ $status == 0 && $(grep -c 'First local desktop frame QSize(1920, 1080)' check.log) == 4 ]]; then
        echo "Wayland streamed four modes on the virtual display"
        exit 0
    fi
elif [[ $status == 1 ]] && grep -q 'turned down sharing the screen' check.log &&
     ! grep -q 'First local desktop frame QSize(1920, 1080)' check.log; then
    echo "Wayland picker cancellation ended the share without a frame"
    exit 0
fi
tail -n 18 ./*.log
exit 1
EOS
done
