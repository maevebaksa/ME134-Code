"""Fingerprint public firmware sources; credentials never enter the version."""
import hashlib
from pathlib import Path
import subprocess


def source_path(name):
    return (name.startswith(('src/', 'include/', 'lib/')) and
            not Path(name).name.startswith('secrets') or
            name in ('platformio.ini', 'tools/firmware_version.py', 'tools/stamp_firmware.py'))


def firmware_version(repo, revision=None):
    repo = Path(repo)
    def git(*args):
        return subprocess.check_output(['git', '-C', str(repo), *args], timeout=20)
    if revision:
        names = git('ls-tree', '-r', '--name-only', revision).decode().splitlines()
    else:
        names = [p.relative_to(repo).as_posix() for folder in ('src', 'include', 'lib')
                 for p in (repo/folder).rglob('*') if p.is_file()]
        names += ['platformio.ini', 'tools/firmware_version.py', 'tools/stamp_firmware.py']
    digest = hashlib.sha256()
    for name in sorted(n for n in names if source_path(n)):
        data = git('show', f'{revision}:{name}') if revision else (repo/name).read_bytes()
        digest.update(name.encode()+b'\0'+data.replace(b'\r\n', b'\n')+b'\0')
    return digest.hexdigest()[:16]
