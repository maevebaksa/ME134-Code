#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$(realpath "$0")")"
venv="${XDG_DATA_HOME:-$HOME/.local/share}/flapper-deck/venv"
if [[ ! -x "$venv/bin/python" ]]; then
  python3 -m venv "$venv"
  "$venv/bin/python" -m pip install -r requirements.txt
elif ! "$venv/bin/python" -c 'import pygame' >/dev/null 2>&1; then
  "$venv/bin/python" -m pip install -r requirements.txt
fi
exec "$venv/bin/python" flapper_deck.py "$@"
