#!/bin/bash
# takeover-check.sh NEW.zip OLD.zip...: someone opens the new version by hand while an
# earlier one still runs in the background. The earlier one has to end by itself, and
# only the new one runs. For a Mac that is thrown away, as it uses the ordinary profile.
set -euo pipefail
if [[ "${GITHUB_ACTIONS:-}" != true ]]; then echo "This ends FluxDesk, so it only runs on a build machine." >&2; exit 2; fi
pictures=${PICTURES:-pictures}; mkdir -p "$pictures"
work=$(mktemp -d)
new=$1; shift
unpack() { mkdir -p "$work/$2"; ditto -x -k "$1" "$work/$2"; find "$work/$2" -maxdepth 2 -name '*.app' | head -1; }
pids() { pgrep -f "$1/Contents/MacOS/" | tr '\n' ' ' || true; }
app=$(unpack "$new" new); mkdir -p "$HOME/Applications"
rm -rf "$HOME/Applications/$(basename "$app")"; mv "$app" "$HOME/Applications/"; app="$HOME/Applications/$(basename "$app")"
codesign --verify --deep --strict "$app"
number=0
for file in "$@"; do
    number=$((number+1))
    earlier=$(unpack "$file" "old$number")
    open -n "$earlier" --args --background; sleep 12
    old=$(pids "$earlier"); echo "$(basename "$file") runs as ${old:-nothing}"
    [[ $(wc -w <<<"$old") -eq 1 ]]
    open -n "$app"
    for ((i=0;i<40;++i)); do sleep 1; [[ -n "$(pids "$earlier")" ]] || break; done
    echo "After $((i+1)) s the earlier one: $(pids "$earlier" | grep . || echo ended)"
    sleep 5; screencapture -x "$pictures/takeover-$number.png" || echo "No picture of the desktop"
    now=$(pids "$app"); echo "The new one runs as ${now:-nothing}"
    grep -hE "takes its place|does not end" "$HOME"/Library/Logs/FluxDesk*/*.log | tail -2 | cut -c1-250 || true
    [[ -z "$(pids "$earlier")" && $(wc -w <<<"$now") -eq 1 ]] || { echo "The earlier version keeps the new one from starting"; exit 1; }
    kill $now
    for ((i=0;i<20;++i)); do sleep 1; [[ -n "$(pids "$app")" ]] || break; done
done
echo "The new version takes over."
