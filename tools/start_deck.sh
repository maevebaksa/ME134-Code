#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
echo 'Open http://127.0.0.1:8080 in your browser. Keep this terminal running.'
exec python3 deck_server.py "$@"
