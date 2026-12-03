"""Read-only release and device checks. Never imply an offline device is synced."""
import os
from pathlib import Path
import subprocess
from concurrent.futures import ThreadPoolExecutor
from deck_server import exchange
from deck_firmware import fields, TARGETS
from firmware_version import firmware_version


def check_updates(endpoint, beacons, repo=None):
    repo = Path(repo or Path(__file__).resolve().parents[1])
    def git(*args):
        return subprocess.check_output(['git', '-C', str(repo), *args], stderr=subprocess.PIPE,
            timeout=30, env={**os.environ, 'GIT_TERMINAL_PROMPT':'0'}).decode().strip()
    expected = None
    try:
        git('fetch', 'origin', 'main')
        latest = git('rev-parse', 'FETCH_HEAD')
        current = git('rev-parse', 'HEAD')
        dirty = bool(git('status', '--porcelain', '--untracked-files=no'))
        app = 'Local changes' if dirty else 'Up to date' if current == latest else 'Update available'
        expected = firmware_version(repo, latest)
        heading = 'GitHub '+latest[:8]
    except (OSError, subprocess.SubprocessError):
        app = 'Could not check GitHub'
        heading = 'GitHub unavailable · try again'
    devices = [('Fish', None, endpoint, {})]
    devices += [(f'Beacon {identity}', identity, (address.get('ip'),4211), address)
                for identity,address in beacons.items()]
    def check(device):
        name, identity, address, known = device
        if not address or not address[0]: return (name, identity, 'Not found')
        try:
            reply = exchange(*address, 'status', timeout=3)
            state = fields(reply)
            if identity is None:
                valid = reply.startswith('state=') and state.get('target') == 'fish-xiao-s3'
            else:
                valid = (state.get('device') == 'beacon' and state.get('id') == str(identity)
                         and state.get('target') in TARGETS and state.get('target') != 'fish-xiao-s3')
            if known.get('mac') and known['mac'] != state.get('mac'): valid = False
            if not valid: status = 'Identity mismatch'
            elif not expected: status = 'Online · version not checked'
            elif not state.get('fw') or state['fw'] == 'unknown': status = 'Version unknown · update firmware'
            elif state['fw'] == expected: status = 'Up to date'
            else: status = 'Update available'
        except (OSError, ValueError): status = 'Unreachable / asleep'
        return (name, identity, status)
    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(check, devices))
    return {'heading':heading, 'app':app, 'devices':results}
