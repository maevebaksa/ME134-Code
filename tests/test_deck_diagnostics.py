import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from fish_logs import collect, read_page


class DiagnosticTests(unittest.TestCase):
    def test_paginated_logs_collect_without_motion_commands(self):
        calls=[]
        def transport(ip,port,command,timeout):
            calls.append(command)
            return {'diag':'diag boot=a capture_fail=2',
                    'logs 0':'logs boot=a oldest=1 newest=2 next=1 lost=0 more=1\n1 a 10 camera started\n',
                    'logs 1':'logs boot=a oldest=1 newest=2 next=2 lost=0 more=0\n2 a 20 capture timeout\n'}[command]
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'fish.log'
            collect('192.168.8.172',4210,path,0,transport=transport)
            self.assertIn('capture timeout',path.read_text(encoding='utf-8'))
            self.assertEqual(calls,['diag','logs 0','logs 1'])

    def test_unsupported_firmware_and_bad_cursor(self):
        with self.assertRaisesRegex(ValueError,'diagnostic firmware'):
            read_page('192.168.8.172',4210,0,lambda *a,**k:'err unknown command')
        with self.assertRaisesRegex(ValueError,'cursor'):
            read_page('192.168.8.172',4210,0,lambda *a,**k:'logs boot=a next=9 newest=2\n')
