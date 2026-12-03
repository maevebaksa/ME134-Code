"""PlatformIO pre-build version stamp shared by fish and beacons."""
Import('env')
import sys
import os
from pathlib import Path
root = Path(env['PROJECT_DIR'])
if os.environ.get('FLAPPER_PUBLIC_BUILD')=='1':
    if (root/'src/secrets.h').exists(): raise RuntimeError('Public firmware must be built from a clean checkout without secrets.h')
    env.Append(CPPDEFINES=['FLAPPER_PUBLIC_BUILD'])
sys.path.insert(0, str(root/'tools'))
from firmware_version import firmware_version
generated=Path(env.subst('$BUILD_DIR'))/'generated'
generated.mkdir(parents=True,exist_ok=True)
header=generated/'flapper_version.h'
content='#pragma once\n#define FLAPPER_FW_VERSION "'+firmware_version(root)+'"\n'
if not header.exists() or header.read_text()!=content: header.write_text(content)
env.Append(CPPPATH=[str(generated)])
