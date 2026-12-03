#!/usr/bin/env python3
"""Local Steam Deck control bridge. Python standard library only; no root needed."""
import argparse
import ipaddress
import json
import math
import statistics
import os
import subprocess
import sys
from collections import deque
from pathlib import Path
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEFAULT_LAYOUT = {"width": 2.0, "height": 1.0, "fish_z": 0.0, "beacons": [
    {"id": 1, "x": 0.0, "y": 0.0, "z": 0.0, "rssi1m": -59, "exponent": 2.0},
    {"id": 2, "x": 2.0, "y": 0.0, "z": 0.0, "rssi1m": -59, "exponent": 2.0},
    {"id": 3, "x": 0.0, "y": 1.0, "z": 0.0, "rssi1m": -59, "exponent": 2.0}]}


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
    fish_z = finite(data.get('fish_z', 0), 0, 1000)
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
                        "z": finite(item.get('z', 0), 0, 1000),
                        "rssi1m": finite(item.get("rssi1m", -59), -120, -10),
                        "exponent": finite(item.get("exponent", 2), 1, 6)})
        if 'reverse_rssi1m' in item and 'reverse_exponent' in item:
            anchors[-1].update(reverse_rssi1m=finite(item['reverse_rssi1m'],-120,-10),
                               reverse_exponent=finite(item['reverse_exponent'],1,6))
    model = data.get('position_model', 'calibrated')
    if model not in ('relative', 'calibrated'): raise ValueError('Unknown positioning model')
    return {"width": width, "height": height, "fish_z": fish_z, "beacons": anchors,
            "position_model": model}


def estimate_relative_position(layout, readings, quality=None):
    """Fit dBm differences (power ratios), cancelling the unknown shared TX offset."""
    anchors=[]
    for a in layout['beacons']:
        r=readings.get(a['id'])
        if r is not None and r[1]<5000:
            anchors.append((a['x'],a['y'],a.get('z',0)-layout.get('fish_z',0),r[0],
                            (quality or {}).get(a['id'],1)/(1+r[1]/500)))
    if len(anchors)<3: return {'valid':False,'reason':'Need 3 fresh beacons'}
    width,height=layout['width'],layout['height']
    if not any(abs((b[0]-a[0])*(c[1]-a[1])-(c[0]-a[0])*(b[1]-a[1]))>1e-6*width*height
               for i,a in enumerate(anchors) for j,b in enumerate(anchors[i+1:],i+1) for c in anchors[j+1:]):
        return {'valid':False,'reason':'Beacon positions are collinear'}
    # Shared path-loss exponent n=2. For candidate distances, RSSI+20log10(d)
    # should be identical. Weighted centering removes that common unknown level.
    def score(x,y):
        levels=[(rssi+10*math.log10(max(.0025,(x-ax)**2+(y-ay)**2+dz*dz)),w)
                for ax,ay,dz,rssi,w in anchors]
        total=sum(w for _,w in levels); mean=sum(v*w for v,w in levels)/total
        return sum(w*(v-mean)**2 for v,w in levels)/total
    candidates=[(score(width*i/20,height*j/20),width*i/20,height*j/20) for i in range(21) for j in range(21)]
    best=min(candidates)
    # Refine several seeds: ratio fits can have more than one local minimum.
    for _,x,y in sorted(candidates)[:4]:
        dx,dy=width/20,height/20
        for _ in range(10):
            value,x,y=min((score(px,py),px,py) for px in (max(0,x-dx),x,min(width,x+dx))
                          for py in (max(0,y-dy),y,min(height,y+dy)))
            dx*=.5;dy*=.5
        best=min(best,(value,x,y))
    residual,x,y=best; residual=math.sqrt(residual)
    if residual>6: return {'valid':False,'reason':'Relative signals disagree','residual_db':residual}
    return {'valid':True,'x':x,'y':y,'anchors':len(anchors),'relative':True,'residual_db':residual}


def estimate_position(layout, readings, quality=None):
    """Least-squares radio-range estimate, never a measured pose or heading."""
    if layout.get('position_model')=='relative': return estimate_relative_position(layout,readings,quality)
    anchors = []
    for a in layout["beacons"]:
        r = readings.get(a["id"])
        if r is None or r[1] >= 5000:
            continue
        distance = 10 ** ((a["rssi1m"] - r[0]) / (10 * a["exponent"]))
        weight = (quality or {}).get(a["id"], 1) / (1 + r[1]/500)
        dz = a.get('z', 0) - layout.get('fish_z', 0)
        anchors.append((a["x"], a["y"], distance, weight, dz))
    if len(anchors) < 3:
        return {"valid": False, "reason": "Need 3 fresh, non-collinear beacons"}
    aa = ab = bb = ac = bc = 0.0
    # All pairs avoid making one noisy reference beacon dominate the solution.
    for i, (x0, y0, d0, w0, z0) in enumerate(anchors):
        for x, y, d, w, z in anchors[i+1:]:
            a, b = 2 * (x - x0), 2 * (y - y0)
            c = d0*d0 - z0*z0 - d*d + z*z + x*x + y*y - x0*x0 - y0*y0
            weight = w*w0/(w+w0)
            aa += weight*a*a; ab += weight*a*b; bb += weight*b*b
            ac += weight*a*c; bc += weight*b*c
    det = aa*bb - ab*ab
    if det <= 1e-8 * max(aa*bb, 1):
        return {"valid": False, "reason": "Beacon positions are collinear"}
    x, y = (ac*bb - bc*ab)/det, (bc*aa - ac*ab)/det
    # Robust, weighted range fit: large residuals have bounded influence.
    for _ in range(12):
        aa = ab = bb = ac = bc = 0.0
        for ax, ay, d, weight, dz in anchors:
            # Fit slant ranges at the configured fish height, solving only X/Y.
            distance = max(.001, math.sqrt((x-ax)**2 + (y-ay)**2 + dz*dz))
            error = distance-d
            weight *= min(1, .25/max(abs(error), .001))
            a, b = (x-ax)/distance, (y-ay)/distance
            aa += weight*a*a; ab += weight*a*b; bb += weight*b*b
            ac += weight*a*error; bc += weight*b*error
        det = aa*bb-ab*ab
        if det < 1e-12: break
        dx, dy = (ac*bb-bc*ab)/det, (bc*aa-ac*ab)/det
        step = max(1, math.hypot(dx, dy)/.5)
        x -= dx/step; y -= dy/step
        if math.hypot(dx, dy) < .0001: break
    residual = math.sqrt(sum(w*(math.sqrt((x-ax)**2+(y-ay)**2+dz*dz)-d)**2
                             for ax, ay, d, w, dz in anchors)/sum(a[3] for a in anchors))
    if residual > max(.25, math.hypot(layout["width"], layout["height"])*.2):
        return {"valid": False, "reason": "Beacon ranges disagree; recalibrate or reposition antennas", "residual": residual}
    if not 0 <= x <= layout["width"] or not 0 <= y <= layout["height"]:
        return {"valid": False, "reason": "RSSI estimate is outside the pool", "residual": residual}
    return {"valid": True, "x": x, "y": y, "residual": residual, "anchors": len(anchors)}


def average_rssi(values):
    """Two-second mean with isolated RSSI spikes limited around the median."""
    median=statistics.median(values)
    return statistics.mean(max(median-6,min(median+6,v)) for v in values)


class PositionTracker:
    """Average asynchronous beacon samples; retain the last display-only position."""
    def __init__(self):
        self.history={}; self.position=None; self.at=0; self.last_result=None

    def update(self, layout, readings, now=None):
        now=time.monotonic() if now is None else now
        for identity,(rssi,age) in readings.items():
            if age>=5000: continue
            samples=self.history.setdefault(identity,deque(maxlen=32))
            observed=now-age/1000
            if not samples or observed>samples[-1][0]+.05: samples.append((observed,rssi))
        filtered,quality={},{}
        for identity,samples in self.history.items():
            while samples and now-samples[0][0]>=5: samples.popleft()
            if len(samples)<3: continue
            # Anchor windows need not coincide. Hold its mean across brief gaps.
            values=[v for at,v in samples if samples[-1][0]-at<=2]
            age=max(0,(now-samples[-1][0])*1000)
            quality[identity]=min(1,len(values)/5)/(1+(statistics.pstdev(values)/3)**2)
            filtered[identity]=(average_rssi(values),age)
        result=estimate_position(layout,filtered,quality)
        if not result['valid']:
            if self.last_result:
                return dict(self.last_result,held=True,age=max(0,now-self.at))
            if len(filtered)<3: result['reason']=f'Collecting samples · {len(filtered)}/3 beacons ready'
            return result
        if self.position is not None and 0<now-self.at<5:
            alpha=1-math.exp(-(now-self.at)/.7)
            result['x']=self.position[0]+alpha*(result['x']-self.position[0])
            result['y']=self.position[1]+alpha*(result['y']-self.position[1])
        newest=max(self.history[i][-1][0] for i in filtered)
        result.update(filtered=True,held=not bool(readings),observed_at=newest,age=max(0,now-newest))
        self.position=result['x'],result['y']; self.at=now; self.last_result=dict(result)
        return result


def fit_calibration(points):
    """Fit RSSI = RSSI_1m - 10*n*log10(distance), using measured stationary samples."""
    if not 2 <= len(points) <= 30:
        raise ValueError("Capture 2–30 distances for this beacon")
    rows = []
    for p in points:
        distance = finite(p["distance"], .15, 100)
        rssi = finite(p["rssi"], -127, -1)
        spread = finite(p["spread"], 0, 30)
        count = finite(p["count"], 8, 100)
        if spread > 6: raise ValueError("Signal varied too much; repeat the capture")
        rows.append((math.log10(distance), rssi, count/(1+spread*spread)))
    if max(r[0] for r in rows)-min(r[0] for r in rows) < math.log10(2):
        raise ValueError("Use distances at least 2× apart, such as 0.3 m and 0.9 m")
    total = sum(r[2] for r in rows)
    xbar = sum(x*w for x, y, w in rows)/total
    ybar = sum(y*w for x, y, w in rows)/total
    slope = sum(w*(x-xbar)*(y-ybar) for x, y, w in rows)/sum(w*(x-xbar)**2 for x, y, w in rows)
    intercept, exponent = ybar-slope*xbar, -slope/10
    if not -120 <= intercept <= -10 or not 1 <= exponent <= 6:
        raise ValueError("Measurements do not fit a usable distance model; try different positions/orientation")
    residual = math.sqrt(sum(w*(y-intercept-slope*x)**2 for x, y, w in rows)/total)
    if residual > 4: raise ValueError("Calibration points disagree; repeat noisy captures")
    return {"rssi1m": intercept, "exponent": exponent, "residual": residual}


def calibration_positions(layout):
    return [{'x': round(layout['width']*x,2), 'y': round(layout['height']*y,2)}
            for x,y in ((.15,.15),(.85,.15),(.85,.85),(.15,.85),(.5,.5))]


def fit_pool_calibration(layout, captures):
    fitted, errors = {}, {}
    for anchor in layout['beacons']:
        points = []
        for capture in captures:
            sample = capture['readings'].get(anchor['id'])
            if sample is None: continue
            distance = math.sqrt((capture['x']-anchor['x'])**2 + (capture['y']-anchor['y'])**2
                                 + (layout.get('fish_z',0)-anchor.get('z',0))**2)
            # Near-field points cannot be used by the distance model.
            if distance >= .15: points.append(dict(sample, distance=distance))
        try: fitted[anchor['id']] = fit_calibration(points)
        except ValueError as exc: errors[anchor['id']] = str(exc)
    return fitted, errors


def capture_calibrations(ip, port, identities, cancel=None, read=None, progress=None, history=None):
    # History belongs to this stationary pool point, never to another capture.
    history = history if history is not None else {}
    values = history.setdefault('values', {})
    observed_at = history.setdefault('observed_at', {})
    for identity in identities:
        values.setdefault(identity, [])
        observed_at.setdefault(identity, -math.inf)
    result, errors = {}, {}
    def pause(seconds):
        if cancel is None: time.sleep(seconds)
        elif cancel.wait(seconds): raise ValueError('Capture cancelled')
    def report():
        if progress:
            progress({i: {'count': len(values[i]),
                          'spread': statistics.pstdev(values[i]) if values[i] else 0,
                          'accepted': i in result} for i in identities})
    report()
    if not history.get('settled'):
        pause(2)
        history['settled'] = True
    for _ in range(24):
        if cancel is not None and cancel.is_set(): raise ValueError('Capture cancelled')
        try:
            if read:
                readings = read()
            else:
                reply = exchange(ip, port, 'beacons', timeout=.75)
                if reply.startswith('err'): raise ValueError(reply[4:])
                readings = parse_readings(reply)
            now = time.monotonic()
            for identity in identities:
                if identity in result: continue
                reading = readings.get(identity)
                if reading and reading[1] < 500 and now-reading[1]/1000 > observed_at[identity]+.05:
                    values[identity].append(reading[0]); observed_at[identity] = now-reading[1]/1000
                    values[identity][:] = values[identity][-24:]
                    samples = values[identity]
                    spread = statistics.pstdev(samples)
                    if len(samples) >= 8 and spread <= 6:
                        result[identity] = {'rssi': statistics.median(samples), 'spread': spread, 'count': len(samples)}
        except OSError:
            pass
        report()
        if len(result) == len(identities): break
        pause(.25)
    for identity in identities:
        if identity not in result:
            errors[identity] = 'Signal is unstable' if len(values[identity]) >= 8 else 'Too few fresh samples'
    return result, errors


def capture_until_ready(ip, port, identities, cancel, read=None, progress=None, capture=None, prepare=None):
    """Keep fresh samples across windows and accept each beacon as soon as stable."""
    custom_capture = capture
    capture = capture or capture_calibrations
    identities = list(dict.fromkeys(identities)); accepted = {}; attempt = 0; history = {}
    while len(accepted) < len(identities):
        if cancel.is_set(): raise ValueError('Capture cancelled')
        attempt += 1
        if prepare: prepare()
        pending = [i for i in identities if i not in accepted]
        def report(states):
            if not progress: return
            current = [i for i in pending if isinstance(states.get(i), dict) and states[i].get('accepted')]
            details = []
            for i in identities:
                if i in accepted or i in current:
                    details.append(f'{i}: accepted'); continue
                state = states.get(i, {})
                count = state.get('count', 0) if isinstance(state, dict) else state
                spread = state.get('spread', 0) if isinstance(state, dict) else 0
                details.append(f'{i}: ' + (f'unstable ({spread:.1f} dB)' if count >= 8 and spread > 6
                                          else f'{count}/8 samples' if count else 'waiting for signal'))
            progress(f'Attempt {attempt} · {len(accepted)+len(current)}/{len(identities)} accepted\n' + ' · '.join(details))
        try:
            kwargs = {} if custom_capture else {'history': history}
            result, errors = capture(ip, port, pending, cancel, read=read, progress=report, **kwargs)
        except ValueError as exc:
            # Wi-Fi loss puts firmware in standby. Reconfirm scan mode next window.
            if str(exc) != 'select ble mode first' or not prepare: raise
            if progress: progress('BLE scan stopped · Reconnecting…')
            if cancel.wait(.5): raise ValueError('Capture cancelled')
            continue
        if cancel.is_set(): raise ValueError('Capture cancelled')
        accepted.update(result)
    return accepted, {}


def capture_calibration(ip, port, identity):
    result, errors = capture_calibrations(ip, port, [identity])
    if identity in errors: raise ValueError(errors[identity])
    return result[identity]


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
        self.trackers = {}
        self.capture_lock = threading.Lock()
        self.update_lock = threading.Lock()
        self.restart_requested = False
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
                        key = (robot_address(data["ip"]), port)
                        if key not in self.server.trackers:
                            if len(self.server.trackers) >= 16: self.server.trackers.clear()
                            self.server.trackers[key] = PositionTracker()
                        result["position"] = self.server.trackers[key].update(self.server.layout, parse_readings(reply))
            elif self.path == "/api/calibration/capture":
                identity = finite(data["id"], 1, 16)
                if identity != int(identity): raise ValueError("Expected an integer beacon ID")
                ip = robot_address(data["ip"])
                port = int(finite(data.get("port", 4210), 1024, 65535))
                if not self.server.capture_lock.acquire(blocking=False):
                    raise ValueError("Another capture is already running")
                try:
                    result = capture_calibration(ip, port, int(identity))
                finally:
                    self.server.capture_lock.release()
            elif self.path == "/api/calibration/fit":
                result = fit_calibration(data["points"])
            elif self.path == "/api/discover":
                result = discover(int(finite(data.get("port", 4210), 1024, 65535)))
            elif self.path == "/api/update":
                if not self.server.update_lock.acquire(blocking=False):
                    raise ValueError("An update is already running")
                try:
                    result = update_controller()
                    self.respond(200, result)
                    if result["updated"]:
                        self.server.restart_requested = True
                        threading.Thread(target=self.server.shutdown, daemon=True).start()
                    return
                finally:
                    self.server.update_lock.release()
            elif self.path == "/api/layout":
                layout = validate_layout(data)
                with self.server.lock:
                    self.server.config_path.parent.mkdir(parents=True, exist_ok=True)
                    temporary = self.server.config_path.with_suffix(".tmp")
                    temporary.write_text(json.dumps(layout, indent=2))
                    temporary.replace(self.server.config_path)
                    self.server.layout = layout
                    self.server.trackers.clear()
                result = layout
            else:
                self.respond(404, {"error": "Not found"}); return
            self.respond(200, result)
        except (ValueError, KeyError, TypeError, OSError) as exc:
            self.respond(400, {"error": str(exc) or "Robot did not reply"})


def update_controller(repo=None):
    repo = repo or Path(__file__).resolve().parents[1]
    def git(*args):
        try:
            return subprocess.run(["git", "-C", str(repo), *args], check=True,
                                  capture_output=True, text=True, timeout=90,
                                  env={**os.environ, "GIT_TERMINAL_PROMPT": "0"}).stdout.strip()
        except subprocess.TimeoutExpired:
            raise ValueError("Update timed out. Check the Deck's internet connection.") from None
        except subprocess.CalledProcessError:
            raise ValueError("Git update failed. Check GitHub sign-in and network access in Desktop Mode; local changes were not discarded.") from None
    if git("status", "--porcelain", "--untracked-files=no"):
        raise ValueError("Local code changes found. Commit or save them before updating.")
    before = git("rev-parse", "HEAD")
    git("fetch", "origin", "main")
    target = git("rev-parse", "FETCH_HEAD")
    if before == target:
        return {"updated": False, "revision": before[:8]}
    # Refuse local commits or diverged histories rather than replacing user work.
    git("merge-base", "--is-ancestor", "HEAD", target)
    git("merge", "--ff-only", target)
    return {"updated": True, "revision": target[:8]}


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
    if server.restart_requested:
        os.execv(sys.executable, [sys.executable, str(Path(__file__).resolve()), *sys.argv[1:]])


if __name__ == "__main__":
    main()
