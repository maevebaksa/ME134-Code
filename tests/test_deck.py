import copy
import json
import math
from pathlib import Path
import socket
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from urllib.request import Request, urlopen
from urllib.error import HTTPError

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from deck_server import Bridge, DEFAULT_LAYOUT, PositionTracker, capture_calibration, fit_calibration, estimate_position, exchange, parse_readings, validate_layout


class PoolTests(unittest.TestCase):
    def test_capture_freshness_and_statistics(self):
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic', side_effect=[i*.25 for i in range(24)]), patch('deck_server.exchange', return_value='beacons=1:-60:0'):
            result = capture_calibration('127.0.0.1', 4210, 1)
            self.assertEqual(result, {"rssi":-60,"spread":0,"count":24})
        with patch('deck_server.time.sleep'), patch('deck_server.exchange', return_value='beacons=1:-60:2000'):
            with self.assertRaises(ValueError): capture_calibration('127.0.0.1', 4210, 1)

    def test_calibration_fit_and_rejection(self):
        points = [{"distance": d, "rssi": -61-24*math.log10(d), "spread": 1, "count": 20}
                  for d in (.3, .6, 1.2)]
        fit = fit_calibration(points)
        self.assertAlmostEqual(fit["rssi1m"], -61)
        self.assertAlmostEqual(fit["exponent"], 2.4)
        for bad in (points[:1], [points[0], points[0]],
                    [dict(p, spread=9) for p in points],
                    [dict(p, rssi=-60) for p in points],
                    [dict(p, count=2) for p in points]):
            with self.assertRaises(ValueError): fit_calibration(bad)

    def test_tracker_warmup_impulse_and_dropout(self):
        def readings(x=.7):
            return {a["id"]: (-59-20*math.log10(math.hypot(x-a["x"], .4-a["y"])), 0)
                    for a in DEFAULT_LAYOUT["beacons"]}
        tracker = PositionTracker()
        warming = tracker.update(DEFAULT_LAYOUT, readings(), 0)
        self.assertFalse(warming['valid'])
        self.assertIn('Collecting samples', warming['reason'])
        tracker.update(DEFAULT_LAYOUT, readings(), 1)
        stable = tracker.update(DEFAULT_LAYOUT, readings(), 2)
        self.assertTrue(stable["valid"])
        bad = readings(); bad[1] = (-20, 0)
        impulse = tracker.update(DEFAULT_LAYOUT, bad, 3)
        self.assertTrue(impulse["valid"])
        self.assertAlmostEqual(impulse["x"], stable["x"])
        missing = tracker.update(DEFAULT_LAYOUT, {}, 4)
        self.assertFalse(missing['valid'])
        self.assertIn('0 available', missing['reason'])
        self.assertFalse(tracker.update(DEFAULT_LAYOUT, readings(), 10)["valid"])

    def test_repeated_packet_does_not_warm_up(self):
        tracker = PositionTracker()
        for now in (0, .3, .6):
            result = tracker.update(DEFAULT_LAYOUT, {i: (-60, now*1000) for i in (1,2,3)}, now)
            self.assertFalse(result["valid"])

    def test_fourth_noisy_anchor_is_downweighted(self):
        layout = copy.deepcopy(DEFAULT_LAYOUT)
        layout["beacons"].append({"id":4,"x":2,"y":1,"rssi1m":-59,"exponent":2})
        readings = {a["id"]: (-59-20*math.log10(math.hypot(.7-a["x"], .4-a["y"])), 0) for a in layout["beacons"]}
        readings[4] = (-70, 0)
        result = estimate_position(layout, readings, {4:.001})
        self.assertTrue(result["valid"])
        self.assertLess(math.hypot(result["x"]-.7,result["y"]-.4), .1)

    def test_known_position(self):
        layout = validate_layout(DEFAULT_LAYOUT)
        readings = {}
        for anchor in layout["beacons"]:
            distance = math.hypot(.7 - anchor["x"], .4 - anchor["y"])
            readings[anchor["id"]] = (-59 - 20 * math.log10(distance), 100)
        result = estimate_position(layout, readings)
        self.assertTrue(result["valid"])
        self.assertAlmostEqual(result["x"], .7)
        self.assertAlmostEqual(result["y"], .4)

    def test_collinear_and_stale(self):
        layout = copy.deepcopy(DEFAULT_LAYOUT)
        layout["beacons"][2].update(x=1, y=0)
        self.assertFalse(estimate_position(layout, {i: (-59, 100) for i in (1, 2, 3)})["valid"])
        self.assertFalse(estimate_position(DEFAULT_LAYOUT, {i: (-59, 3000) for i in (1, 2, 3)})["valid"])

    def test_invalid_layouts(self):
        for field, value in (("width", float("nan")), ("height", 0), ("width", -2)):
            data = copy.deepcopy(DEFAULT_LAYOUT); data[field] = value
            with self.assertRaises(ValueError): validate_layout(data)
        for change in ({"x": 3}, {"id": 2}, {"id": 1.5}, {"exponent": 0}):
            data = copy.deepcopy(DEFAULT_LAYOUT); data["beacons"][0].update(change)
            with self.assertRaises(ValueError): validate_layout(data)

    def test_parse(self):
        self.assertEqual(parse_readings("state=beacon beacons=1:-51:200,2:nan:1,bad"), {1: (-51, 200)})

    def test_udp_exchange(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as fake:
            fake.bind(("127.0.0.1", 0)); fake.settimeout(2)
            def reply():
                payload, sender = fake.recvfrom(128)
                fake.sendto(b"ok " + payload, sender)
            worker = threading.Thread(target=reply); worker.start()
            self.assertEqual(exchange("127.0.0.1", fake.getsockname()[1], "drive 45 2.5 0"), "ok drive 45 2.5 0")
            worker.join()
        with self.assertRaises(ValueError): exchange("255.255.255.255", 4210, "flap")
        with self.assertRaises(ValueError): exchange("127.0.0.1", 4210, "x"*64)

    def test_http_persistence_and_cross_origin(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/"pool.json"
            server = Bridge(("127.0.0.1", 0), path)
            worker = threading.Thread(target=server.serve_forever); worker.start()
            base = f"http://127.0.0.1:{server.server_port}"
            try:
                with urlopen(base) as response: self.assertIn(b"Control mode", response.read())
                data = copy.deepcopy(DEFAULT_LAYOUT); data["width"] = 4
                request = Request(base+"/api/layout", data=json.dumps(data).encode(), headers={"Content-Type": "application/json"})
                with urlopen(request) as response: self.assertEqual(json.load(response)["width"], 4)
                self.assertEqual(json.loads(path.read_text())["width"], 4)
                points = [{"distance":d,"rssi":-61-24*math.log10(d),"spread":1,"count":20} for d in (.3,.9)]
                fit_request = Request(base+'/api/calibration/fit',data=json.dumps({"points":points}).encode(),headers={"Content-Type":"application/json"})
                with urlopen(fit_request) as response: self.assertAlmostEqual(json.load(response)["exponent"],2.4)
                with patch('deck_server.capture_calibration',return_value={"rssi":-60,"spread":1,"count":20}):
                    capture_request = Request(base+'/api/calibration/capture',data=json.dumps({"ip":"127.0.0.1","id":1}).encode(),headers={"Content-Type":"application/json"})
                    with urlopen(capture_request) as response: self.assertEqual(json.load(response)["count"],20)
                request.add_header("Origin", "http://untrusted.example")
                with self.assertRaises(HTTPError) as error: urlopen(request)
                self.assertEqual(error.exception.code, 403)
            finally:
                server.shutdown(); worker.join(); server.server_close()


if __name__ == "__main__": unittest.main()
