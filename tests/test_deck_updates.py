import sys
import unittest
from pathlib import Path
from unittest.mock import patch
import subprocess
import tempfile
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import deck_updates as updates
from firmware_version import firmware_version


class UpdateCheckTests(unittest.TestCase):
    def test_fingerprint_ignores_credentials_and_line_endings(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory); (root/'src').mkdir(); (root/'tools').mkdir()
            for name in ('platformio.ini','tools/firmware_version.py','tools/stamp_firmware.py'):
                (root/name).write_text('test')
            code=root/'src/main.cpp'; code.write_bytes(b'code\r\n')
            (root/'src/secrets.h').write_text('private one')
            first=firmware_version(root)
            code.write_bytes(b'code\n'); (root/'src/secrets.h').write_text('private two')
            self.assertEqual(first,firmware_version(root))
            code.write_text('new code')
            self.assertNotEqual(first,firmware_version(root))

    def test_versions_unknown_missing_and_identity(self):
        replies=['state=standby ota=1 target=fish-xiao-s3 flapper-target=fish-xiao-s3 target=1 fw=abc',
                 'device=beacon id=1 target=beacon-wroom32e fw=old',
                 'device=beacon id=2 target=beacon-wroom32e',
                 'device=beacon id=99 target=beacon-wroom32e fw=abc']
        def exchange(ip,*args,**kwargs): return replies[int(ip.rsplit('.',1)[1])-1]
        with patch.object(updates.subprocess,'check_output',side_effect=[b'',b'commit',b'commit',b'']), \
             patch.object(updates,'firmware_version',return_value='abc'), patch.object(updates,'exchange',side_effect=exchange):
            result=updates.check_updates(('127.0.0.1',4210),{'1':{'ip':'127.0.0.2'},'2':{'ip':'127.0.0.3'},'3':{'ip':'127.0.0.4'},'4':{}})
        self.assertEqual(result['app'],'Up to date')
        self.assertEqual([v for _,_,v in result['devices']],['Up to date','Update available','Version unknown · update firmware','Identity mismatch','Not found'])

    def test_network_failure_never_claims_synced(self):
        with patch.object(updates.subprocess,'check_output',side_effect=subprocess.TimeoutExpired('git',30)), \
             patch.object(updates,'exchange',side_effect=TimeoutError):
            result=updates.check_updates(('127.0.0.1',4210),{})
        self.assertEqual(result['app'],'Could not check GitHub')
        self.assertEqual(result['devices'][0][2],'Unreachable / asleep')
