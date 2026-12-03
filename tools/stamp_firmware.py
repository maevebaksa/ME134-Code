"""PlatformIO pre-build version stamp shared by fish and beacons."""
Import('env')
import sys
from pathlib import Path
root = Path(env['PROJECT_DIR'])
sys.path.insert(0, str(root/'tools'))
from firmware_version import firmware_version
env.Append(CPPDEFINES=[('FLAPPER_FW_VERSION', '\\"'+firmware_version(root)+'\\"')])
