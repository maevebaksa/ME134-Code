import sys
import unittest
from pathlib import Path
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from deck_reverse_ble import reverse_readings, reverse_layout, homing_sample
from deck_server import DEFAULT_LAYOUT, validate_layout

class ReverseTests(unittest.TestCase):
    def test_homing_samples_expire_while_queued(self):
        self.assertEqual(homing_sample(123,4,2,(-65,200),10,10.5),'reverse_rssi 123 4 2 -65.0 700')
        self.assertIsNone(homing_sample(123,4,2,(-65,200),10,11.3))
        self.assertIsNone(homing_sample(0,4,2,(-65,0),10,10))

    def test_identity_age_and_missing_readings(self):
        addresses={'1':{'ip':'192.168.8.10','mac':'ANCHOR'},'2':{}}
        reply='device=beacon id=1 mac=ANCHOR reverse_ble=1 reverse_fish=AABBCCDDEEFF reverse_seen=1 reverse_rssi=-67 reverse_age=100'
        with patch('deck_reverse_ble.exchange',return_value=reply) as exchange:
            readings,errors=reverse_readings(addresses,'AA:BB:CC:DD:EE:FF')
            self.assertEqual(readings[1][0],-67); self.assertGreaterEqual(readings[1][1],100)
            self.assertIn(2,errors); self.assertNotIn(1,errors)
            self.assertEqual(exchange.call_args.args[2],'reverse AABBCCDDEEFF')
        for bad in (reply.replace('id=1','id=3'),reply.replace('AABBCCDDEEFF','112233445566'),
                    reply.replace('reverse_seen=1','reverse_seen=0'),reply.replace('reverse_age=100','reverse_age=4000')):
            with patch('deck_reverse_ble.exchange',return_value=bad):
                readings,errors=reverse_readings({'1':addresses['1']},'AABBCCDDEEFF')
                self.assertFalse(readings); self.assertIn(1,errors)
        with self.assertRaises(ValueError): reverse_readings(addresses,'')

    def test_calibration_directions_are_separate_and_persisted(self):
        layout=validate_layout(DEFAULT_LAYOUT)
        self.assertFalse(reverse_layout(layout)['beacons'])
        layout['beacons'][0].update(reverse_rssi1m=-65,reverse_exponent=2.4)
        saved=validate_layout(layout); reverse=reverse_layout(saved)
        self.assertEqual(saved['beacons'][0]['rssi1m'],-59)
        self.assertEqual(reverse['beacons'][0]['rssi1m'],-65)
        self.assertEqual(len(reverse['beacons']),1)

if __name__=='__main__': unittest.main()
