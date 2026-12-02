#!/usr/bin/env python3
"""Local Steam Deck control bridge. Python standard library only; no root needed."""
import argparse
import ipaddress
import json
import math
from pathlib import Path
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEFAULT_LAYOUT = {"width": 2.0, "height": 1.0, "beacons": [
    {"id": 1, "x": 0.0, "y": 0.0, "rssi1m": -59, "exponent": 2.0},
    {"id": 2, "x": 2.0, "y": 0.0, "rssi1m": -59, "exponent": 2.0},
    {"id": 3, "x": 0.0, "y": 1.0, "rssi1m": -59, "exponent": 2.0}]}


def finite(value, low, high):
    if isinstance(value, bool):
        raise ValueError("Expected a number")
    number = float(value)
    if not math.isfinite(number) or not low <= number <= high:
        raise ValueError(f"Value must be between {low} and {high}")
    return number


def validate_layout(data):
    width = finite(data["width"], .1, 1000)
    height = finite(data["height"], .1, 1000)
    anchors, ids = [], set()
    if not 1 <= len(data["beacons"]) <= 16:
        raise ValueError("Configure 1 to 16 beacons")
    for item in data["beacons"]:
        identity = finite(item["id"], 1, 16)
        if identity != int(identity) or identity in ids:
            raise ValueError("Beacon IDs must be unique integers")
        ids.add(identity)
        anchors.append({"id": int(identity), "x": finite(item["x"], 0, width),
                        "y": finite(item["y"], 0, height),
                        "rssi1m": finite(item.get("rssi1m", -59), -120, -10),
                        "exponent": finite(item.get("exponent", 2), 1, 6)})
    return {"width": width, "height": height, "beacons": anchors}


def estimate_position(layout, readings):
    """Least-squares radio-range estimate, never a measured pose or heading."""
    anchors = []
    for a in layout["beacons"]:
        r = readings.get(a["id"])
        if r is None or r[1] >= 3000:
            continue
        distance = 10 ** ((a["rssi1m"] - r[0]) / (10 * a["exponent"]))
        anchors.append((a["x"], a["y"], distance))
    if len(anchors) < 3:
        return {"valid": False, "reason": "Need 3 fresh, non-collinear beacons"}
    x0, y0, d0 = anchors[0]
    aa = ab = bb = ac = bc = 0.0
    for x, y, d in anchors[1:]:
        a, b = 2 * (x - x0), 2 * (y - y0)
        c = d0*d0 - d*d + x*x + y*y - x0*x0 - y0*y0
        aa += a*a; ab += a*b; bb += b*b; ac += a*c; bc += b*c
    det = aa*bb - ab*ab
    if det <= 1e-8 * max(aa*bb, 1):
        return {"valid": False, "reason": "Beacon positions are collinear"}
    x, y = (ac*bb - bc*ab)/det, (bc*aa - ac*ab)/det
    residual = math.sqrt(sum((math.hypot(x-ax, y-ay)-d)**2 for ax, ay, d in anchors)/len(anchors))
    if not 0 <= x <= layout["width"] or not 0 <= y <= layout["height"]:
        return {"valid": False, "reason": "RSSI estimate is outside the pool", "residual": residual}
    return {"valid": True, "x": x, "y": y, "residual": residual, "anchors": len(anchors)}


def parse_readings(status):
    field = next((s[8:] for s in status.split() if s.startswith("beacons=")), "")
    result = {}
    for item in field.split(","):
        try:
            identity, rssi, age = item.split(":")
            result[int(identity)] = (finite(rssi, -127, 0), finite(age, 0, 2**32))
        except (ValueError, TypeError):
            continue
    return result


def robot_address(value):
    address = ipaddress.IPv4Address(value)
    if address.is_multicast or address.is_unspecified or str(address) == "255.255.255.255":
        raise ValueError("Choose one robot's IP address")
    return str(address)


def exchange(ip, port, command, timeout=.35):
    payload = command.strip().encode("ascii")
    if not payload or len(payload) > 63 or b"\n" in payload or b"\r" in payload:
        raise ValueError("Command must be 1–63 ASCII characters on one line")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(timeout)
        sock.connect((robot_address(ip), port))
        sock.send(payload)
        return sock.recv(4096).decode("utf-8", errors="replace")


def discover(port):
    found = {}
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.settimeout(.15)
        for _ in range(3):
            sock.sendto(b"status", ("255.255.255.255", port))
            deadline = time.monotonic() + .2
            while time.monotonic() < deadline:
                try:
                    data, sender = sock.recvfrom(4096)
                    text = data.decode(errors="replace")
                    if sender[1] == port and (text.startswith("state=") or text.startswith("device=beacon")):
                        found[sender[0]] = text
                except socket.timeout:
                    break
    return [{"ip": ip, "status": status} for ip, status in found.items()]


class Bridge(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address, config_path):
        super().__init__(address, Handler)
        self.config_path = config_path
        self.lock = threading.Lock()
        self.layout = validate_layout(DEFAULT_LAYOUT)
        if config_path.exists():
            self.layout = validate_layout(json.loads(config_path.read_text()))


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, code, data, mime="application/json"):
        body = json.dumps(data).encode() if mime == "application/json" else data
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/":
            self.respond(200, Path(__file__).with_name("deck.html").read_bytes(), "text/html; charset=utf-8")
        elif self.path == "/api/layout":
            with self.server.lock:
                self.respond(200, self.server.layout)
        else:
            self.respond(404, {"error": "Not found"})

    def do_POST(self):
        # JSON and same-origin requests only; bind to loopback, never expose to the LAN.
        origin = self.headers.get("Origin")
        if origin not in (None, f"http://{self.headers.get('Host')}") or self.headers.get("Content-Type") != "application/json":
            self.respond(403, {"error": "Same-origin JSON required"}); return
        if self.headers.get("Host") not in (f"127.0.0.1:{self.server.server_port}", f"localhost:{self.server.server_port}"):
            self.respond(403, {"error": "Local host required"}); return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 16384:
                raise ValueError("Invalid body size")
            data = json.loads(self.rfile.read(length))
            if self.path == "/api/command":
                port = int(finite(data.get("port", 4210), 1024, 65535))
                reply = exchange(data["ip"], port, data["command"])
                result = {"reply": reply}
                if "beacons=" in reply:
                    with self.server.lock:
                        result["position"] = estimate_position(self.server.layout, parse_readings(reply))
            elif self.path == "/api/discover":
                result = discover(int(finite(data.get("port", 4210), 1024, 65535)))
            elif self.path == "/api/layout":
                layout = validate_layout(data)
                with self.server.lock:
                    self.server.config_path.parent.mkdir(parents=True, exist_ok=True)
                    temporary = self.server.config_path.with_suffix(".tmp")
                    temporary.write_text(json.dumps(layout, indent=2))
                    temporary.replace(self.server.config_path)
                    self.server.layout = layout
                result = layout
            else:
                self.respond(404, {"error": "Not found"}); return
            self.respond(200, result)
        except (ValueError, KeyError, TypeError, OSError) as exc:
            self.respond(400, {"error": str(exc) or "Robot did not reply"})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--config", type=Path, default=Path.home()/".config/flapper/pool.json")
    args = parser.parse_args()
    server = Bridge(("127.0.0.1", args.port), args.config)
    print(f"Steam Deck controls: http://127.0.0.1:{args.port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
