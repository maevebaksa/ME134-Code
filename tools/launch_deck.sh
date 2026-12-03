#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
mkdir -p "$HOME/.local/state/flapper"
exec 9>"$HOME/.local/state/flapper/launcher.lock"
flock -n 9 || exit 0
runtime="$HOME/.local/share/flapper/venv/bin/python"
if ! "$runtime" -c 'import PySide6, pygame' >/dev/null 2>&1; then
  bash install_deck.sh --runtime-only
fi
export SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1
export PYGAME_HIDE_SUPPORT_PROMPT=1
while true; do
  result=0
  "$runtime" deck_native.py "$@" >"$HOME/.local/state/flapper/controller.log" 2>&1 || result=$?
  if [ "$result" -ne 42 ]; then exit "$result"; fi
  bash install_deck.sh --runtime-only
done
