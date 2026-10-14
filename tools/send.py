#!/usr/bin/env python3
"""Send a command to the flapping robot over UDP and wait for its reply.

  python tools/send.py 192.168.0.50 flap
  python tools/send.py 192.168.0.50 "bias -30"
  python tools/send.py 192.168.0.50 wake          # retries until the robot answers

While the robot is in deep sleep it only listens for ~1 s every poll interval,
so this repeats the command every 150 ms until it gets an answer (default 30 s).
"""
import argparse
import socket
import sys
import time

ap = argparse.ArgumentParser()
ap.add_argument("ip")
ap.add_argument("command", nargs="+")
ap.add_argument("--port", type=int, default=4210)
ap.add_argument("--timeout", type=float, default=30.0, help="give up after this many seconds")
a = ap.parse_args()

msg = " ".join(a.command).encode()
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(0.15)
deadline = time.time() + a.timeout
while time.time() < deadline:
    s.sendto(msg, (a.ip, a.port))
    try:
        data, _ = s.recvfrom(256)
        print(data.decode(errors="replace"))
        sys.exit(0)
    except socket.timeout:
        pass
print("no reply (robot asleep out of range, or wrong IP/port)", file=sys.stderr)
sys.exit(1)
