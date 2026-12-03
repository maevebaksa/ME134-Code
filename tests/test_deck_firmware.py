import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch, MagicMock
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import deck_firmware as fw
from deck_native_core import boost_beacon, set_beacon_power


class FirmwareTests(unittest.TestCase):
    def test_shared_preparation_wait_is_cancellable_and_releases_lock(self):
        cancel=threading.Event(); waiting=threading.Event(); result=[]
        def worker():
            try:
                with fw.firmware_preparation(cancel,lambda _:waiting.set()): result.append('entered')
            except ValueError as exc: result.append(str(exc))
        with fw.firmware_preparation(threading.Event(),lambda _:None):
            thread=threading.Thread(target=worker); thread.start()
            self.assertTrue(waiting.wait(2)); self.assertFalse(result)
            cancel.set(); thread.join(2); self.assertFalse(thread.is_alive())
            self.assertEqual(result,['Update cancelled'])
        with fw.firmware_preparation(threading.Event(),lambda _:None): pass

    def test_build_environment_removes_only_steam_overlay(self):
        overlay32='/steam/ubuntu12_32/gameoverlayrenderer.so'
        overlay64='/steam/ubuntu12_64/gameoverlayrenderer.so'
        preload=f'{overlay32}:/lib/keep.so {overlay64}:/lib/gameoverlayrenderer.so.backup'
        with patch.object(fw.os, 'environ', {'LD_PRELOAD':preload}):
            env=fw.build_environment()
            self.assertEqual(env['LD_PRELOAD'],'/lib/keep.so:/lib/gameoverlayrenderer.so.backup')
            self.assertEqual(fw.os.environ['LD_PRELOAD'],preload)
            self.assertEqual(env['PYTHONUNBUFFERED'],'1')
        with patch.object(fw.os, 'environ', {'LD_PRELOAD':f'{overlay32} {overlay64}'}):
            self.assertNotIn('LD_PRELOAD',fw.build_environment())
        with patch.object(fw.os, 'environ', {}):
            self.assertNotIn('LD_PRELOAD',fw.build_environment())

    def test_fish_board_target_survives_homing_target(self):
        status='state=standby ota=1 target=fish-xiao-s3 flapper-target=fish-xiao-s3 control=manual target=1'
        self.assertEqual(fw.fields(status)['target'],'fish-xiao-s3')
        with patch.object(fw,'exchange',side_effect=[status,'not stopped']), patch.object(fw.subprocess,'Popen') as process:
            with self.assertRaisesRegex(ValueError,'confirm stop'):
                fw.install_firmware('192.168.8.172',4210,None,'',lambda _:None,threading.Event())
            process.assert_not_called()

    def test_progress_shows_elapsed_step_and_output_silence(self):
        self.assertEqual(fw.build_progress('Building firmware',65,2,'Compiling main.cpp'),
                         'Building firmware 1:05 · Compiling main.cpp')
        self.assertIn('no output 15s',fw.build_progress('Building firmware',70,15,'Linking'))
        self.assertNotIn('\x1b',fw.build_progress('Building',1,0,'\x1b[32mDownload\x1b[0m'))
    def image(self,target):
        data=bytearray(512); data[0]=0xE9; data[12:14]=fw.TARGETS[target][1].to_bytes(2,'little')
        data.extend(('flapper-target='+target).encode()); return bytes(data)

    def test_wrong_chip_and_wrong_device_rejected(self):
        for target in fw.TARGETS:
            fw.validate_image(self.image(target),target)
            for other in fw.TARGETS:
                if other!=target:
                    with self.assertRaises(ValueError): fw.validate_image(self.image(target),other)
        with self.assertRaises(ValueError): fw.validate_image(b'bad','fish-xiao-s3')
        data=bytearray(self.image('fish-xiao-s3')); data[-1]=0
        with self.assertRaises(ValueError): fw.validate_image(data,'fish-xiao-s3')

    def test_old_firmware_refused_before_installing_or_building(self):
        with patch.object(fw,'exchange',return_value='state=standby'), patch.object(fw.subprocess,'Popen') as process:
            with self.assertRaisesRegex(ValueError,'USB flash'):
                fw.install_firmware('192.168.8.172',4210,None,'',lambda _:None,threading.Event())
            process.assert_not_called()

    def test_upload_target_token_and_reboot_verification(self):
        target='beacon-wroom32e'; token='a'*32
        status=f'device=beacon id=3 mac=ABC ota=1 target={target} boot_id=old'
        with tempfile.TemporaryDirectory() as directory:
            repo=Path(directory); dest=repo/'.pio/build/esp32_wroom32e_beacon'; dest.mkdir(parents=True)
            (dest/'firmware.bin').write_bytes(self.image(target))
            with patch.object(fw,'exchange',side_effect=[status,status,f'ok token={token} target={target}',status.replace('old','new')]), \
                 patch.object(fw.Path,'home',return_value=repo), patch.object(fw.importlib.util,'find_spec',return_value=True), \
                 patch.object(fw.subprocess,'Popen') as process, patch.object(fw.http.client,'HTTPConnection') as http:
                process.return_value.poll.return_value=0; process.return_value.returncode=0
                response=http.return_value.getresponse.return_value
                response.status=200; response.read.return_value=b'ok updated'
                result=fw.install_firmware('192.168.8.100',4211,3,'ABC',lambda _:None,threading.Event(),repo)
                self.assertEqual(result,'Firmware updated')
                self.assertEqual(process.call_args.kwargs['env'],fw.build_environment())
                args=http.return_value.request.call_args.args
                self.assertEqual(args[:2],('POST','/update'))
                self.assertEqual(args[3]['X-Flapper-Token'],token)
                self.assertEqual(args[3]['X-Flapper-Target'],target)
                self.assertIn(self.image(target),args[2])

    def test_power_checks_identity_and_actual_radio_power(self):
        with patch('deck_native_core.exchange',return_value='device=beacon id=2 mac=ABC'), patch('deck_native_core.urlopen') as http:
            with self.assertRaises(ValueError): boost_beacon(1,{'ip':'192.168.8.100','mac':'ABC'})
            http.assert_not_called()
            response=http.return_value.__enter__.return_value
            response.read.return_value=b'device=beacon id=2 mac=ABC tx_actual=9'
            boost_beacon(2,{'ip':'192.168.8.100','mac':'ABC'})
            self.assertEqual(http.call_args.args[0].data,b'id=2&tx=9')
            response.read.return_value=b'device=beacon id=2 mac=ABC tx_actual=-12'
            with self.assertRaises(ValueError): boost_beacon(2,{'ip':'192.168.8.100','mac':'ABC'})

    def test_lower_power_is_sent_and_verified(self):
        with patch('deck_native_core.exchange',return_value='device=beacon id=2 mac=ABC'), patch('deck_native_core.urlopen') as http:
            http.return_value.__enter__.return_value.read.return_value=b'device=beacon id=2 mac=ABC tx_actual=-6'
            set_beacon_power(2,{'ip':'192.168.8.100','mac':'ABC'},-6)
            self.assertEqual(http.call_args.args[0].data,b'id=2&tx=-6')
            with self.assertRaises(ValueError): set_beacon_power(2,{'ip':'192.168.8.100'},10)
