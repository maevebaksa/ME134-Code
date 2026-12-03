import sys
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from deck_native_core import DriveIntent, RobotLink, Telemetry, resize_beacons
from deck_server import DEFAULT_LAYOUT


class NativeCoreTests(unittest.TestCase):
    def test_analog_power_modes_and_neutral_stop(self):
        for mode,expected in [('strength','drive 40 4.0 0'),('frequency','drive 80 2.0 0')]:
            d=DriveIntent(); d.sample(0,0,False,True,80,4,mode)
            self.assertEqual(d.sample(0,-.58,False,True,80,4,mode),expected)
            self.assertEqual(d.sample(0,-1,False,True,80,4,mode),'drive 80 4.0 0')
            self.assertEqual(d.sample(0,0,False,True,80,4,mode),'standby')
            self.assertEqual(d.sample(0,0,True,True,80,4,mode),'drive 80 4.0 0')
            self.assertEqual(d.sample(0,0,False,True,80,4,mode),'standby')
        d=DriveIntent(); d.sample(0,0,False,True,80,4,'frequency')
        self.assertEqual(d.sample(1,0,False,True,80,4,'frequency'),'drive 80 4.0 100')

    def test_dropped_mode_command_is_retried(self):
        done=threading.Event(); calls=[]
        def transport(ip,port,cmd,timeout):
            calls.append(cmd)
            if cmd=='reverse_ble' and calls.count(cmd)==1: raise TimeoutError()
            return 'ok' if cmd!='status' else 'state=standby control=manual'
        def callback(kind,reply,error):
            if kind=='mode:reverse_ble' and not error: done.set()
        link=RobotLink(callback,transport)
        try:
            link.connect('127.0.0.1');link.command('reverse_ble','mode:reverse_ble')
            self.assertTrue(done.wait(2));self.assertEqual(calls.count('reverse_ble'),2)
        finally:link.close()

    def test_mode_switch_has_time_for_camera_teardown(self):
        done=threading.Event(); seen=[]
        def transport(ip,port,command,timeout):
            seen.append((command,timeout))
            if command=='ble':
                time.sleep(.3); done.set()
                if timeout<.3: raise TimeoutError()
                return 'ok BLE'
            return 'state=standby control=manual'
        replies=[]; link=RobotLink(lambda *args:replies.append(args),transport)
        try:
            link.connect('127.0.0.1'); link.command('ble','mode:ble')
            self.assertTrue(done.wait(2))
            self.assertIn(('ble',5),seen)
        finally: link.close()

    def test_display_retains_missing_readings_without_feeding_navigation(self):
        t=Telemetry(); t.update('control=ble boot_id=a beacons=1:-48:0',10)
        t.update('control=ble boot_id=a beacons=',10.7)
        self.assertIsNone(t.beacon(1,10.7))
        self.assertEqual(t.beacon_display(1,10.7),(-48,False))
        self.assertEqual(t.beacon_display(1,12),(-48,True))
        self.assertIsNone(t.beacon_display(1,20))
        t.update('control=ble boot_id=a beacons=1:-52:100',20)
        self.assertEqual(t.beacon_display(1,20),(-52,False))
        t.update('control=ble boot_id=b beacons=',20.1)
        self.assertIsNone(t.beacon_display(1,20.1))
        t.update('control=ble boot_id=b beacons=1:-52:0',21)
        t.update('control=tag boot_id=b',21.1)
        self.assertIsNone(t.beacon_display(1,21.1))

    def test_motion_uses_motor_report_not_saved_bias_or_old_tag_action(self):
        t = Telemetry()
        t.update('state=tag control=tag motion=left bias=0 action=right',10)
        self.assertEqual(t.motion(11),'Turning left')
        t.update('state=beacon control=ble motion=right bias=0',11)
        self.assertEqual(t.motion(12),'Turning right')
        t.update('state=tag control=tag motion=stopped action=left',12)
        self.assertEqual(t.motion(13),'Stopped')
        self.assertEqual(t.motion(15),'Motion —')
        t.update('state=flap bias=65',16)
        self.assertEqual(t.motion(16),'Motion —')

    def test_arm_release_disconnect_and_page_change(self):
        d = DriveIntent()
        self.assertIsNone(d.sample(0,-1,False,True,50,2.5))
        self.assertIsNone(d.sample(0,0,False,True,50,2.5))
        self.assertEqual(d.sample(.5,-1,False,True,50,2.5),'drive 50 2.5 50')
        self.assertEqual(d.sample(0,0,False,True,50,2.5),'standby')
        self.assertEqual(d.sample(-1,0,True,True,45,3),'drive 45 3.0 -100')
        self.assertEqual(d.sample(-1,0,True,False,45,3),'standby')
        self.assertIsNone(d.sample(-1,0,True,True,45,3))
        d.sample(0,0,False,True,45,3)
        self.assertEqual(d.sample(0,-1,False,True,45,3),'drive 45 3.0 0')
        d.reset()
        self.assertIsNone(d.sample(0,-1,False,True,45,3))

    def test_beacon_count_and_staleness(self):
        layout = resize_beacons(DEFAULT_LAYOUT,5)
        self.assertEqual([a['id'] for a in layout['beacons']],list(range(1,6)))
        self.assertEqual(layout['beacons'][1],DEFAULT_LAYOUT['beacons'][1])
        self.assertEqual(len(resize_beacons(layout,16)['beacons']),16)
        with self.assertRaises(ValueError): resize_beacons(layout,17)
        t = Telemetry(); t.update('state=beacon control=ble beacons=1:-48:0,2:-60:800',10)
        self.assertEqual(t.beacon(1,10.5),-48)
        self.assertIsNone(t.beacon(2,10.8))
        self.assertIsNone(t.beacon(1,12))
        t.update('state=tag control=tag beacons=1:-48:0',12)
        self.assertIsNone(t.beacon(1,12))

    def test_stop_discards_queued_motion(self):
        entered,release,stopped = threading.Event(),threading.Event(),threading.Event()
        calls=[]
        def transport(ip,port,command,timeout):
            calls.append(command)
            if command=='drive 40 2.5 0': entered.set(); release.wait(2)
            if command=='standby': stopped.set()
            return 'state=standby control=manual' if command=='status' else 'ok'
        link=RobotLink(lambda *_:None,transport)
        try:
            link.connect('127.0.0.1')
            link.movement('drive 40 2.5 0'); self.assertTrue(entered.wait(2))
            link.movement('drive 70 2.5 80'); link.command('standby','stop')
            release.set(); self.assertTrue(stopped.wait(2))
            self.assertNotIn('drive 70 2.5 80',calls)
            self.assertLess(calls.index('drive 40 2.5 0'),calls.index('standby'))
        finally: release.set(); link.close()

    def test_expired_measurement_is_not_sent_and_stop_discards_it(self):
        checked=threading.Event(); calls=[]
        def transport(ip,port,command,timeout):
            calls.append(command)
            return 'state=standby control=manual' if command=='status' else 'ok'
        link=RobotLink(lambda *_:None,transport)
        try:
            link.connect('127.0.0.1')
            def expired(): checked.set(); return None
            link.measurement(expired)
            self.assertTrue(checked.wait(2)); self.assertFalse(any(c.startswith('reverse_rssi') for c in calls))
            with link.condition:
                link.measurement(lambda:'reverse_rssi 1 1 1 -60 0')
                link.command('standby','stop')
                self.assertIsNone(link.drive)
        finally: link.close()


if __name__=='__main__': unittest.main()
