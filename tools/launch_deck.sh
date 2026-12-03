#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
mkdir -p "$HOME/.local/state/flapper"
exec 9>"$HOME/.local/state/flapper/launcher.lock"
flock -n 9 || exit 0
python3 deck_server.py >"$HOME/.local/state/flapper/controller.log" 2>&1 &
bridge=$!
trap 'kill "$bridge" 2>/dev/null || true' EXIT
for attempt in {1..50}; do
  if python3 -c 'import urllib.request; urllib.request.urlopen("http://127.0.0.1:8080/api/layout", timeout=.2)' >/dev/null 2>&1; then break; fi
  kill -0 "$bridge" 2>/dev/null || exit 1
  sleep .2
done
flatpak run com.google.Chrome --user-data-dir="$HOME/.var/app/com.google.Chrome/config/flapper" --no-first-run --kiosk http://127.0.0.1:8080
