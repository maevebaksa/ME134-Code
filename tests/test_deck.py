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
from deck_server import calibration_positions, fit_pool_calibration, capture_calibrations, capture_until_ready


class PoolTests(unittest.TestCase):
    def test_capture_retries_only_missing_and_unstable_beacons(self):
        cancel=threading.Event(); calls=[]; progress=[]
        sample={'rssi':-60,'spread':1,'count':12}
        def capture(ip,port,ids,cancel,read,progress):
            calls.append(ids); progress({i:12 for i in ids})
            if len(calls)==1: return {1:sample},{2:'Signal is unstable',3:'Too few fresh samples'}
            if len(calls)==2: return {3:sample},{2:'Signal is unstable'}
            return {2:sample},{}
        result,errors=capture_until_ready('',0,[1,2,3],cancel,progress=progress.append,capture=capture)
        self.assertEqual(calls,[[1,2,3],[2,3],[2]])
        self.assertEqual(set(result),{1,2,3}); self.assertFalse(errors)
        self.assertIn('Attempt 3 · 2/3 accepted',progress[-1]); self.assertIn('1: accepted',progress[-1])

    def test_relative_position_uses_ratios_and_heights_without_calibration(self):
        from deck_reverse_ble import reverse_layout
        layout=validate_layout(dict(DEFAULT_LAYOUT,position_model='relative',fish_z=.2))
        layout['beacons'].extend([dict(id=4,x=2,y=1,z=.4,rssi1m=-90,exponent=5),dict(id=5,x=1,y=0,z=.3,rssi1m=-40,exponent=1)])
        for offset in (-45,-65,-85):
            readings={a['id']:(offset-20*math.log10(math.sqrt((.7-a['x'])**2+(.4-a['y'])**2+(a['z']-.2)**2)),0) for a in layout['beacons']}
            for effective in (layout,reverse_layout(layout)):
                result=estimate_position(effective,readings)
                self.assertTrue(result['valid']); self.assertTrue(result['relative'])
                self.assertAlmostEqual(result['x'],.7,places=2); self.assertAlmostEqual(result['y'],.4,places=2)
        self.assertFalse(estimate_position(layout,{1:(-60,0),2:(-61,0)})['valid'])
        self.assertFalse(estimate_position(layout,{i:(-60,5000) for i in range(1,6)})['valid'])
        for a in layout['beacons']: a['y']=0
        self.assertFalse(estimate_position(layout,{i:(-60,0) for i in range(1,6)})['valid'])

    def test_partial_samples_survive_windows_and_accept_immediately(self):
        history={}; reports=[]
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic',side_effect=[i*.25 for i in range(24)]):
            samples=iter([{1:(-60,0)}]*4+[{}]*20)
            result,errors=capture_calibrations('',0,[1],read=lambda:next(samples),history=history)
        self.assertFalse(result); self.assertEqual(len(history['values'][1]),4)
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic',side_effect=[6+i*.25 for i in range(4)]):
            result,errors=capture_calibrations('',0,[1],read=lambda:{1:(-60,0)},history=history,progress=reports.append)
        self.assertEqual(result[1]['count'],8); self.assertFalse(errors)
        self.assertTrue(reports[-1][1]['accepted'])

    def test_unstable_samples_are_not_accepted_and_status_reports_spread(self):
        reports=[]
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic',side_effect=[i*.25 for i in range(24)]):
            samples=iter([{1:(-40 if i%2 else -80,0)} for i in range(24)])
            result,errors=capture_calibrations('',0,[1],read=lambda:next(samples),progress=reports.append)
        self.assertFalse(result); self.assertIn('unstable',errors[1])
        self.assertEqual(reports[-1][1]['count'],24); self.assertEqual(reports[-1][1]['spread'],20)

    def test_scan_stopped_after_disconnect_is_reconfirmed(self):
        from unittest.mock import Mock
        prepare=Mock(); cancel=threading.Event()
        with patch('deck_server.capture_calibrations',side_effect=[ValueError('select ble mode first'),({1:{'count':8}}, {})]), patch.object(cancel,'wait',return_value=False):
            result,errors=capture_until_ready('',0,[1],cancel,prepare=prepare)
        self.assertEqual(prepare.call_count,2); self.assertEqual(result[1]['count'],8)

    def test_retry_cancellation_rejects_late_success(self):
        cancel=threading.Event()
        def capture(*args,**kwargs):
            cancel.set(); return {1:{'rssi':-60}},{}
        with self.assertRaisesRegex(ValueError,'cancelled'):
            capture_until_ready('',0,[1],cancel,capture=capture)

    def test_heights_default_validate_and_correct_xy(self):
        legacy=copy.deepcopy(DEFAULT_LAYOUT); legacy.pop('fish_z')
        for anchor in legacy['beacons']: anchor.pop('z')
        layout=validate_layout(legacy)
        self.assertEqual(layout['fish_z'],0)
        self.assertTrue(all(a['z']==0 for a in layout['beacons']))
        layout['fish_z']=.3
        for anchor,z in zip(layout['beacons'],(.5,.8,.1)): anchor['z']=z
        readings={a['id']:(-59-20*math.log10(math.sqrt((.7-a['x'])**2+(.4-a['y'])**2+(a['z']-.3)**2)),0)
                  for a in layout['beacons']}
        for shift in (0,10):
            moved=copy.deepcopy(layout); moved['fish_z']+=shift
            for a in moved['beacons']: a['z']+=shift
            result=estimate_position(moved,readings)
            self.assertTrue(result['valid']); self.assertAlmostEqual(result['x'],.7); self.assertAlmostEqual(result['y'],.4)
        for value in (-1,float('nan'),float('inf')):
            with self.assertRaises(ValueError): validate_layout(dict(layout,fish_z=value))
            bad=copy.deepcopy(layout); bad['beacons'][0]['z']=value
            with self.assertRaises(ValueError): validate_layout(bad)

    def test_pool_calibration_uses_all_points_and_slant_distances(self):
        layout=validate_layout(DEFAULT_LAYOUT); layout['fish_z']=.1
        for a in layout['beacons']: a['z']=.3
        points=calibration_positions(layout)
        self.assertEqual(len(points),5)
        self.assertEqual(points[0],{'x':.3,'y':.15})
        captures=[]
        for point in points:
            readings={}
            for a in layout['beacons']:
                distance=math.sqrt((point['x']-a['x'])**2+(point['y']-a['y'])**2+.2**2)
                readings[a['id']]={'rssi':-63-23*math.log10(distance),'spread':1,'count':20}
            captures.append(dict(point,readings=readings))
        fits,errors=fit_pool_calibration(layout,captures)
        self.assertFalse(errors); self.assertEqual(len(fits),3)
        for fit in fits.values():
            self.assertAlmostEqual(fit['rssi1m'],-63); self.assertAlmostEqual(fit['exponent'],2.3)
        for capture in captures: del capture['readings'][2]
        fits,errors=fit_pool_calibration(layout,captures)
        self.assertEqual(set(fits),{1,3}); self.assertIn(2,errors)
        self.assertFalse(fit_pool_calibration(layout,[captures[0],captures[0]])[0])

    def test_batch_capture_samples_beacons_in_one_poll_and_can_cancel(self):
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic',side_effect=[i*.25 for i in range(24)]), \
             patch('deck_server.exchange',return_value='beacons=1:-60:0,2:-70:0,3:-50:2000') as exchange_mock:
            readings,errors=capture_calibrations('127.0.0.1',4210,[1,2,3,4])
            self.assertEqual(set(readings),{1,2}); self.assertEqual(set(errors),{3,4})
            self.assertEqual(exchange_mock.call_count,24)
        cancel=threading.Event(); cancel.set()
        with patch('deck_server.exchange') as exchange_mock:
            with self.assertRaisesRegex(ValueError,'cancelled'): capture_calibrations('127.0.0.1',4210,[1],cancel)
            exchange_mock.assert_not_called()

    def test_capture_freshness_and_statistics(self):
        with patch('deck_server.time.sleep'), patch('deck_server.time.monotonic', side_effect=[i*.25 for i in range(24)]), patch('deck_server.exchange', return_value='beacons=1:-60:0'):
            result = capture_calibration('127.0.0.1', 4210, 1)
            self.assertEqual(result, {"rssi":-60,"spread":0,"count":8})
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
        self.assertLess(abs(impulse["x"]-stable["x"]),.05)
        missing = tracker.update(DEFAULT_LAYOUT, {}, 4)
        self.assertTrue(missing['valid']); self.assertTrue(missing['held'])
        old=tracker.update(DEFAULT_LAYOUT,{},10)
        self.assertTrue(old['valid']); self.assertTrue(old['held'])
        self.assertEqual(old['x'],missing['x'])

    def test_asynchronous_beacons_are_averaged_and_retained(self):
        tracker=PositionTracker()
        for now,identity in enumerate([1,2,3]*3):
            a=DEFAULT_LAYOUT['beacons'][identity-1]
            rssi=-59-20*math.log10(math.hypot(.7-a['x'],.4-a['y']))
            # Three recent unique samples per beacon, reported at different times.
            for delta in (.2,.1,0):
                result=tracker.update(DEFAULT_LAYOUT,{identity:(rssi,delta*1000)},now*.4)
        self.assertTrue(result['valid']); self.assertAlmostEqual(result['x'],.7,places=2)
        self.assertTrue(tracker.update(DEFAULT_LAYOUT,{},10)['held'])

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
        self.assertFalse(estimate_position(DEFAULT_LAYOUT, {i: (-59, 5000) for i in (1, 2, 3)})["valid"])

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
