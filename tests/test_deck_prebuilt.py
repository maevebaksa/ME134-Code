import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import firmware_prebuilt as pre
import deck_firmware as fw

VERSION='0123456789abcdef'
TARGET='beacon-wroom32e'


class PrebuiltTests(unittest.TestCase):
    def image(self,target=TARGET):
        data=bytearray(512); data[0]=0xe9; data[12:14]=fw.TARGETS[target][1].to_bytes(2,'little')
        return bytes(data)+('flapper-target='+target+' flapper-public=1 '+VERSION).encode()

    def manifest(self,image):
        return {'schema':1,'version':VERSION,'targets':{TARGET:{'file':TARGET+'.bin','size':len(image),'sha256':hashlib.sha256(image).hexdigest()}}}

    def test_download_then_verified_cache_without_network(self):
        image=self.image(); manifest=json.dumps(self.manifest(image)).encode()
        with tempfile.TemporaryDirectory() as folder, patch.object(pre.Path,'home',return_value=Path(folder)), \
             patch.object(pre,'firmware_version',return_value=VERSION), \
             patch.object(pre,'urlopen',side_effect=[io.BytesIO(manifest),io.BytesIO(image)]) as opened:
            progress=[]; cancel=threading.Event()
            self.assertEqual(pre.prebuilt_image(folder,TARGET,progress.append,cancel,fw.validate_image),image)
            self.assertEqual(opened.call_count,2); self.assertIn('Downloading firmware · 100%',progress)
            self.assertEqual(pre.prebuilt_image(folder,TARGET,progress.append,cancel,fw.validate_image),image)
            self.assertEqual(opened.call_count,2); self.assertEqual(progress[-1],'Using cached firmware')

    def test_wrong_checksum_and_wrong_chip_cannot_be_installed(self):
        for image,manifest in ((self.image()+b'bad',self.manifest(self.image())),
                               (self.image('fish-xiao-s3'),self.manifest(self.image('fish-xiao-s3')))):
            with tempfile.TemporaryDirectory() as folder, patch.object(pre.Path,'home',return_value=Path(folder)), \
                 patch.object(pre,'firmware_version',return_value=VERSION), \
                 patch.object(pre,'download',side_effect=[json.dumps(manifest).encode(),image]):
                with self.assertRaises(ValueError): pre.prebuilt_image(folder,TARGET,lambda _:None,threading.Event(),fw.validate_image)
                self.assertFalse((Path(folder)/'.cache/flapper/firmware'/VERSION/(TARGET+'.bin')).exists())

    def test_manifest_rejects_wrong_version_paths_and_types(self):
        manifest=self.manifest(self.image())
        for change in ({'version':'old'},{'schema':2},{'targets':[]},{'targets':{TARGET:{'file':'../wrong','size':512,'sha256':'a'*64}}}):
            with self.assertRaises(ValueError): pre.checked_entry(dict(manifest,**change),VERSION,TARGET)

    def test_unpublished_build_falls_back_and_cancel_does_not(self):
        with tempfile.TemporaryDirectory() as folder, patch.object(pre.Path,'home',return_value=Path(folder)), \
             patch.object(pre,'firmware_version',return_value=VERSION), \
             patch.object(pre,'urlopen',side_effect=HTTPError('url',404,'missing',{},None)) as opened:
            progress=[]; cancel=threading.Event()
            self.assertIsNone(pre.prebuilt_image(folder,TARGET,progress.append,cancel,fw.validate_image))
            self.assertIn('not published',progress[-1]); cancel.set()
            with self.assertRaisesRegex(ValueError,'cancelled'): pre.prebuilt_image(folder,TARGET,progress.append,cancel,fw.validate_image)
            self.assertEqual(opened.call_count,1)

    def test_ota_prebuilt_skips_platformio(self):
        image=self.image(); token='a'*32
        status=f'device=beacon id=3 mac=ABC ota=1 target={TARGET} boot_id=old'
        with tempfile.TemporaryDirectory() as folder, patch.object(fw.Path,'home',return_value=Path(folder)), \
             patch.object(fw,'prebuilt_image',return_value=image), patch.object(fw.subprocess,'Popen') as process, \
             patch.object(fw.importlib.util,'find_spec') as find_spec, \
             patch.object(fw,'exchange',side_effect=[status,status,f'ok token={token} target={TARGET}',status.replace('old','new')]), \
             patch.object(fw.http.client,'HTTPConnection') as http:
            response=http.return_value.getresponse.return_value; response.status=200; response.read.return_value=b'ok updated'
            self.assertEqual(fw.install_firmware('192.168.8.100',4211,3,'ABC',lambda _:None,threading.Event(),folder),'Firmware updated')
            process.assert_not_called(); find_spec.assert_not_called()
            self.assertIn(image,http.return_value.request.call_args.args[2])


if __name__=='__main__': unittest.main()
