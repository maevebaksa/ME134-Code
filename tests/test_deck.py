import copy
import json
import math
from pathlib import Path
import socket
import sys
import tempfile
import threading
import unittest
from urllib.request import Request, urlopen
from urllib.error import HTTPError

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from deck_server import Bridge, DEFAULT_LAYOUT, estimate_position, exchange, parse_readings, validate_layout


class PoolTests(unittest.TestCase):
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
                request.add_header("Origin", "http://untrusted.example")
                with self.assertRaises(HTTPError) as error: urlopen(request)
                self.assertEqual(error.exception.code, 403)
            finally:
                server.shutdown(); worker.join(); server.server_close()


if __name__ == "__main__": unittest.main()
