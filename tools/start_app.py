#!/usr/bin/env python3
"""Restart the robot firmware over USB even if the BOOT button (GPIO0) is stuck down.

A normal reset or power cycle with GPIO0 held low drops the ESP32-S3 into its ROM
download mode, so the robot program never runs. A watchdog reset boots the app anyway.

  python tools/start_app.py            # auto-detects the port (Espressif VID 303A)
  python tools/start_app.py COM5

Needs esptool (comes with PlatformIO: run with its python, e.g.
  %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe tools\\start_app.py)
"""
import subprocess
import sys

import serial.tools.list_ports

port = sys.argv[1] if len(sys.argv) > 1 else next(
    (p.device for p in serial.tools.list_ports.comports() if p.vid == 0x303A), None)
if not port:
    sys.exit("No ESP32-S3 USB port found. Is the robot plugged in?")
subprocess.check_call([sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", port,
                       "--after", "watchdog-reset", "chip-id"])
print("App started. If the power is ever cut, run this again.")
