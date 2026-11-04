#!/usr/bin/env python3
"""Watch the robot's video over Wi-Fi with the tracking overlay (replaces the USB color_detect.py).

  pip install opencv-python numpy
  python tools/view.py 192.168.0.110

Keys: q / Esc = quit.  Or just open  http://<robot-ip>/  in any browser for the same video + status.
"""
import json
import sys
import threading
import time
import urllib.request

import cv2

ip = sys.argv[1] if len(sys.argv) > 1 else "192.168.0.110"
status = {"status": 0, "area": 0.0, "hz": 0.0, "r": 0, "g": 0, "b": 0, "fps": 0.0, "stop": 50.0}


def poll_status():
    while True:
        try:
            with urllib.request.urlopen(f"http://{ip}/status", timeout=2) as r:
                status.update(json.load(r))
        except Exception:
            pass
        time.sleep(0.3)


threading.Thread(target=poll_status, daemon=True).start()

NAMES = {0: "NO SQUARE", 1: "TRACKING", 3: "TOO CLOSE - STOPPED"}
COLORS = {0: (200, 120, 0), 1: (0, 220, 255), 3: (60, 60, 255)}

cap = cv2.VideoCapture(f"http://{ip}:81/stream")
if not cap.isOpened():
    sys.exit(f"Could not open http://{ip}:81/stream - is the robot in track mode? (python tools/send.py {ip} track)")

while True:
    ok, img = cap.read()
    if not ok:
        cap.release()
        time.sleep(0.5)
        cap = cv2.VideoCapture(f"http://{ip}:81/stream")
        continue

    h, w = img.shape[:2]
    s = status
    col = COLORS.get(s["status"], (255, 255, 255))
    cv2.rectangle(img, (0, 0), (w, 70), (0, 0, 0), -1)
    cv2.putText(img, NAMES.get(s["status"], "?"), (16, 36), cv2.FONT_HERSHEY_SIMPLEX, 0.9, col, 2)
    cv2.putText(img, f"yellow {s['area']:.1f}%   tail {s['hz']:.1f} Hz   {s['fps']:.0f} fps",
                (16, 62), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (255, 255, 255), 1)
    # area bar with the stop threshold marked
    bx0, bx1, by = 330, w - 16, 28
    cv2.rectangle(img, (bx0, by - 8), (bx1, by + 8), (60, 60, 60), -1)
    cv2.rectangle(img, (bx0, by - 8), (bx0 + int((bx1 - bx0) * min(s["area"], 100) / 100), by + 8), (0, 215, 255), -1)
    sx = bx0 + int((bx1 - bx0) * s["stop"] / 100)
    cv2.line(img, (sx, by - 12), (sx, by + 12), (0, 0, 255), 2)
    cv2.rectangle(img, (w // 2 - 20, h // 2 - 20), (w // 2 + 20, h // 2 + 20), col, 2)

    cv2.imshow("Flapper vision", img)
    if (cv2.waitKey(1) & 0xFF) in (27, ord("q")):
        break

cap.release()
cv2.destroyAllWindows()
