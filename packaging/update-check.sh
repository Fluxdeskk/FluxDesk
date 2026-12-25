#!/bin/bash
# update-check.sh FROM TO PACKAGE [PICTURES]: update-check.ps1 for a Mac.
set -euo pipefail
from=$1 to=$2 package=$3 pictures=${4:-pictures}
mkdir -p "$pictures" "$HOME/Applications"
work=$(mktemp -d)
curl -fsSL -o "$work/old.zip" "https://github.com/Fluxdeskk/FluxDesk/releases/download/v$from/$package"
ditto -x -k "$work/old.zip" "$work/app"
name=$(basename "$(find "$work/app" -maxdepth 2 -name '*.app' | head -1)")
app="$HOME/Applications/$name"; rm -rf "$app"
mv "$(find "$work/app" -maxdepth 2 -name '*.app' | head -1)" "$app"
version() { /usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist"; }
id=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$app/Contents/Info.plist")
pids() { pgrep -f "$app/Contents/MacOS/" | tr '\n' ' ' || true; }
shot() { screencapture -x "$pictures/$1.png" || echo "No picture of the desktop"; }
identity=$(codesign -d -r- "$app" 2>/dev/null | sed -n 's/^designated => //p')
echo "Version $(version) of $id in $app"
[[ "$(version)" == "$from" ]]
# By keyboard, as the questions of a Mac app show their buttons to no script.
type_() { osascript -e "tell application id \"$id\" to activate" -e 'delay 0.5' -e "tell application \"System Events\" to $1"; sleep "${2:-1}"; }
open "$app"; sleep 14; shot started
first=$(pids); echo "Processes: $first"
[[ -n "$first" ]]
# The first start asks about statistics. Return says no thanks. An update never
# restarts the app under a question.
type_ 'key code 36' 2; shot answered
type_ 'keystroke "k" using command down'; type_ 'keystroke "updates"' 2; shot searched
type_ 'key code 36' 8; shot offered
if [[ "$from" == "$to" ]]; then echo "It runs. There is nothing newer to look for."; kill $first; exit; fi
type_ 'key code 36' 3; shot updating
for ((i=0;i<150;++i)); do
  sleep 2; now=$(pids)
  [[ "$(version 2>/dev/null)" == "$to" && -n "$now" && "$now" != *"${first% }"* && $(wc -w <<<"$now") -eq 1 ]] && break
done
sleep 12; shot updated; now=$(pids)
echo "Version $(version), processes: $now"
cp "$HOME"/Library/Logs/FluxDesk*/*.log "$pictures" 2>/dev/null || true
grep -hE "pdate|ersion|started as" "$pictures"/*.log | tail -25 | cut -c1-200
[[ "$(version)" == "$to" && $(wc -w <<<"$now") -eq 1 && "$now" != *"${first% }"* ]] || { echo "It did not become $to"; exit 1; }
codesign --verify --deep --strict "$app"
codesign --verify -R="$identity" "$app" || { echo "macOS takes it for another app"; exit 1; }
echo "$from updated itself to $to and runs."
kill $now
