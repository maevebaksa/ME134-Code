#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
command -v python3 >/dev/null
command -v git >/dev/null
command -v flock >/dev/null
if ! flatpak info com.google.Chrome >/dev/null 2>&1; then
  echo 'Install Google Chrome from Discover, then run this installer again.'
  exit 1
fi
python3 - <<'PY'
from pathlib import Path
launcher = Path.cwd() / 'launch_deck.sh'
desktop = Path.home()/'.local/share/applications/flapper.desktop'
desktop.parent.mkdir(parents=True, exist_ok=True)
# Desktop Exec has its own quoting rules; bash receives one quoted path argument.
escaped = str(launcher).replace('\\', '\\\\').replace('"', '\\"').replace('`', '\\`').replace('$', '\\$').replace('%', '%%')
desktop.write_text('[Desktop Entry]\nType=Application\nName=Flapper\nComment=Fish robot controller\nExec=/bin/bash "'+escaped+'"\nIcon=input-gaming\nTerminal=false\nCategories=Game;\n')
desktop.chmod(0o755)
print('Installed:', desktop)
print('In Steam: Games > Add a Non-Steam Game > select Flapper > Add Selected Programs.')
print('Return to Gaming Mode. Open Library > Non-Steam > Flapper.')
PY
