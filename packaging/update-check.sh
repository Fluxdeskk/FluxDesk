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
buttons() {
  osascript 2>/dev/null <<OSA || true
tell application "System Events" to tell (first process whose bundle identifier is "$id")
  set out to ""
  repeat with w in windows
    repeat with e in (entire contents of w)
      try
        if role of e is "AXButton" then set out to out & (name of e as text) & "/" & (description of e as text) & linefeed
      end try
    end repeat
  end repeat
  return out
end tell
OSA
}
press() {
  local end=$((SECONDS+$2))
  while ((SECONDS<end)); do
    if osascript >/dev/null 2>"$work/why" <<OSA
tell application "System Events" to tell (first process whose bundle identifier is "$id")
  repeat with w in windows
    repeat with e in (entire contents of w)
      try
        if role of e is "AXButton" and enabled of e and ({name of e, description of e} contains "$1") then
          click e
          return "pressed"
        end if
      end try
    end repeat
  end repeat
  error "not there"
end tell
OSA
    then echo "Pressed \"$1\""; return; fi
    sleep 1
  done
  shot missing; echo "There are:"; buttons; cat "$work/why"; echo "No button $1 after $2 s"; exit 1
}
open "$app"; sleep 14; shot started
first=$(pids); echo "Processes: $first"; echo "Buttons:"; buttons
[[ -n "$first" ]]
# The first start asks this, and an update never restarts the app under a question.
(press "No thanks" 20) || echo "It asked nothing."
sleep 1; shot answered; echo "Buttons:"; buttons
if [[ "$from" == "$to" ]]; then echo "It runs. There is nothing newer to look for."; kill $first; exit; fi
press Updates 60; sleep 2; shot offered
press "Update now" 30
for ((i=0;i<150;++i)); do
  sleep 2; now=$(pids)
  [[ "$(version 2>/dev/null)" == "$to" && -n "$now" && "$now" != *"${first% }"* && $(wc -w <<<"$now") == 1 ]] && break
done
sleep 12; shot updated; now=$(pids)
echo "Version $(version), processes: $now"
cp "$HOME"/Library/Logs/FluxDesk*/*.log "$pictures" 2>/dev/null || true
grep -hE "pdate|ersion|started as" "$pictures"/*.log | tail -25 | cut -c1-200
[[ "$(version)" == "$to" && $(wc -w <<<"$now") == 1 && "$now" != *"${first% }"* ]] || { echo "It did not become $to"; exit 1; }
codesign --verify --deep --strict "$app"
codesign --verify -R="$identity" "$app" || { echo "macOS takes it for another app"; exit 1; }
echo "$from updated itself to $to and runs."
kill $now
