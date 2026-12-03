"""Build and upload firmware directly from the Deck; never publish local credentials."""
import http.client
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import threading
from contextlib import contextmanager
from deck_server import exchange, robot_address
from firmware_prebuilt import prebuilt_image

TARGETS = {'fish-xiao-s3':('xiao_esp32s3',9), 'beacon-wroom32e':('esp32_wroom32e_beacon',0),
           'beacon-c6':('xiao_esp32c6_beacon',13)}
_preparation_lock=threading.Lock()


@contextmanager
def firmware_preparation(cancel,progress):
    if not _preparation_lock.acquire(blocking=False):
        progress('Waiting for shared firmware…')
        while not _preparation_lock.acquire(timeout=.1):
            if cancel.is_set(): raise ValueError('Update cancelled')
    try:
        if cancel.is_set(): raise ValueError('Update cancelled')
        yield
    finally: _preparation_lock.release()


def build_environment():
    env = {**os.environ, 'PYTHONUTF8':'1', 'PYTHONIOENCODING':'utf-8', 'PYTHONUNBUFFERED':'1'}
    # Steam's overlay belongs to the controller, not pip, PlatformIO or compilers.
    # Remove only its preload entries so child tools don't emit ELF-class warnings
    # into the firmware log. Keep other preloads and the app's environment intact.
    if 'LD_PRELOAD' in env:
        libraries = re.split(r'[\s:]+', env['LD_PRELOAD'])
        libraries = [p for p in libraries if p and p.rsplit('/', 1)[-1] != 'gameoverlayrenderer.so']
        if libraries:
            env['LD_PRELOAD'] = ':'.join(libraries)
        else:
            del env['LD_PRELOAD']
    return env


def build_progress(stage,elapsed,quiet,line):
    line=re.sub(r'\x1b\[[0-9;]*[A-Za-z]','',line).strip()
    clock=f'{int(elapsed)//60}:{int(elapsed)%60:02d}'
    idle=f' · no output {int(quiet)}s' if quiet>=10 else ''
    return f'{stage} {clock}{idle}'+(' · '+line[-100:] if line else '')


def fields(reply):
    result = dict(p.split('=',1) for p in reply.split() if '=' in p)
    # Fish telemetry also uses target=<beacon ID>. The explicit firmware marker
    # exists on already-flashed devices and must take precedence over that ID.
    if 'flapper-target' in result: result['target'] = result['flapper-target']
    return result


def validate_image(image,target):
    if target not in TARGETS or len(image)<288 or image[0]!=0xE9:
        raise ValueError('Not a supported application firmware image')
    if int.from_bytes(image[12:14],'little')!=TARGETS[target][1]:
        raise ValueError('Firmware is for a different chip')
    if ('flapper-target='+target).encode() not in image:
        raise ValueError('Firmware is for a different device')


def install_firmware(ip,port,identity,mac,progress,cancel,repo=None):
    ip=robot_address(ip); repo=Path(repo or Path(__file__).resolve().parents[1])
    def verify(reply):
        value=fields(reply)
        if identity is not None and (value.get('device')!='beacon' or value.get('id')!=str(identity)):
            raise ValueError('Beacon identity changed; Find again')
        if identity is None and not reply.startswith('state='): raise ValueError('Not a fish')
        if mac and value.get('mac')!=mac: raise ValueError('Device identity changed')
        return value
    current=verify(exchange(ip,port,'status',timeout=2))
    target=current.get('target')
    if current.get('ota')!='1':
        raise ValueError('One USB flash is required to install Wi-Fi update support')
    if target not in TARGETS:
        raise ValueError('Device supports Wi-Fi updates, but its board type was not recognized')
    if identity is None:
        if not exchange(ip,port,'standby',timeout=2).startswith('ok'): raise ValueError('Fish did not confirm stop')
    logs=Path.home()/'.local/state/flapper'; logs.mkdir(parents=True,exist_ok=True)
    def run(command,stage):
        with (logs/'firmware.log').open('a',encoding='utf-8') as log:
            log.write('\n'+stage+'\n'); log.flush()
            start_offset=log.tell()
            process=subprocess.Popen(command,cwd=repo,stdout=log,stderr=subprocess.STDOUT,
                                     env=build_environment())
            started=time.monotonic(); last_output=started; last_report=0; line=''
            with (logs/'firmware.log').open('r',encoding='utf-8',errors='replace') as reader:
                reader.seek(start_offset)
                while process.poll() is None:
                    now=time.monotonic(); chunk=reader.read(65536)
                    if chunk:
                        lines=[x.strip() for x in chunk.splitlines() if x.strip()]
                        if lines: line=lines[-1]
                        last_output=now
                    if now-last_report>=1:
                        progress(build_progress(stage,now-started,now-last_output,line)); last_report=now
                    if cancel.wait(.2) or now-started>1800:
                        process.terminate()
                        try: process.wait(5)
                        except subprocess.TimeoutExpired: process.kill(); process.wait()
                        raise ValueError('Firmware build cancelled or timed out')
            if process.returncode: raise ValueError('Firmware build failed; see ~/.local/state/flapper/firmware.log')
    progress('Preparing firmware…')
    with firmware_preparation(cancel,progress):
        image=prebuilt_image(repo,target,progress,cancel,validate_image)
        if image is None:
            if importlib.util.find_spec('platformio') is None:
                run([sys.executable,'-m','pip','install','platformio==6.2.0'],'Installing PlatformIO')
            environment=TARGETS[target][0]
            run([sys.executable,'-m','platformio','run','-e',environment,'-j','2'],'Building firmware')
            image=(repo/'.pio/build'/environment/'firmware.bin').read_bytes()
        validate_image(image,target)
    if cancel.is_set(): raise ValueError('Update cancelled')
    # Recheck identity after the potentially long build, then arm the short upload window.
    verify(exchange(ip,port,'status',timeout=2))
    armed=fields(exchange(ip,port,'ota',timeout=8))
    token=armed.get('token','')
    if armed.get('target')!=target or not re.fullmatch('[0-9a-f]{32}',token):
        raise ValueError('Device did not enable firmware upload')
    progress('Uploading firmware…')
    boundary='flapper-upload-'+token
    body=(f'--{boundary}\r\nContent-Disposition: form-data; name="firmware"; filename="firmware.bin"\r\nContent-Type: application/octet-stream\r\n\r\n').encode()+image+f'\r\n--{boundary}--\r\n'.encode()
    connection=http.client.HTTPConnection(ip,8081,timeout=120)
    try:
        connection.request('POST','/update',body,{'Content-Type':'multipart/form-data; boundary='+boundary,
                            'X-Flapper-Token':token,'X-Flapper-Target':target})
        response=connection.getresponse(); reply=response.read(4096).decode(errors='replace')
        if response.status!=200 or not reply.startswith('ok updated'): raise ValueError(reply or 'Upload rejected')
    finally: connection.close()
    progress('Restarting…')
    deadline=time.monotonic()+60
    while time.monotonic()<deadline and not cancel.is_set():
        try:
            restarted=verify(exchange(ip,port,'status',timeout=1))
            if restarted.get('boot_id') and restarted['boot_id']!=current.get('boot_id'):
                return 'Firmware updated'
        except OSError: pass
        time.sleep(.5)
    return 'Upload accepted; rediscover the device to verify restart'
