#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
command -v python3 >/dev/null
command -v git >/dev/null
command -v flock >/dev/null
runtime="$HOME/.local/share/flapper/venv"
if ! "$runtime/bin/python" -m pip --version >/dev/null 2>&1; then
  if ! python3 -m venv "$runtime"; then
    # Some SteamOS images omit ensurepip. Bootstrap only the user's environment.
    python3 - "$runtime" <<'PY'
from pathlib import Path
import subprocess
import sys
import tempfile
from urllib.request import urlopen
version = f'{sys.version_info.major}.{sys.version_info.minor}'
with tempfile.TemporaryDirectory() as directory:
    archive = Path(directory)/'virtualenv.pyz'
    with urlopen(f'https://bootstrap.pypa.io/virtualenv/{version}/virtualenv.pyz', timeout=60) as response:
        archive.write_bytes(response.read())
    subprocess.run([sys.executable, str(archive), sys.argv[1]], check=True)
PY
  fi
fi
"$runtime/bin/python" -m pip install --disable-pip-version-check -r deck-requirements.txt
if [ "${1:-}" = '--runtime-only' ]; then exit 0; fi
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
print('Existing Flapper Steam entries already use this launcher; no need to add another.')
print('Gaming Mode > Flapper > Controller settings: Gamepad, trackpads As Mouse, clicks Left Mouse Click.')
PY
