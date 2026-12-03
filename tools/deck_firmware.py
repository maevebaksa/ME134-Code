"""Build and upload firmware directly from the Deck; never publish local credentials."""
import http.client
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import sys
import time
from deck_server import exchange, robot_address

TARGETS = {'fish-xiao-s3':('xiao_esp32s3',9), 'beacon-wroom32e':('esp32_wroom32e_beacon',0),
           'beacon-c6':('xiao_esp32c6_beacon',13)}


def fields(reply): return dict(p.split('=',1) for p in reply.split() if '=' in p)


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
    if current.get('ota')!='1' or target not in TARGETS:
        raise ValueError('One USB flash is required to install Wi-Fi update support')
    if identity is None:
        if not exchange(ip,port,'standby',timeout=2).startswith('ok'): raise ValueError('Fish did not confirm stop')
    logs=Path.home()/'.local/state/flapper'; logs.mkdir(parents=True,exist_ok=True)
    def run(command):
        with (logs/'firmware.log').open('a',encoding='utf-8') as log:
            process=subprocess.Popen(command,cwd=repo,stdout=log,stderr=subprocess.STDOUT,
                                     env={**os.environ,'PYTHONUTF8':'1','PYTHONIOENCODING':'utf-8'})
            deadline=time.monotonic()+1800
            while process.poll() is None:
                if cancel.wait(.2) or time.monotonic()>deadline:
                    process.terminate()
                    try: process.wait(5)
                    except subprocess.TimeoutExpired: process.kill(); process.wait()
                    raise ValueError('Firmware build cancelled or timed out')
            if process.returncode: raise ValueError('Firmware build failed; see ~/.local/state/flapper/firmware.log')
    progress('Preparing firmware…')
    if importlib.util.find_spec('platformio') is None:
        run([sys.executable,'-m','pip','install','platformio==6.2.0'])
    environment=TARGETS[target][0]
    run([sys.executable,'-m','platformio','run','-e',environment,'-j','2'])
    image=(repo/'.pio/build'/environment/'firmware.bin').read_bytes(); validate_image(image,target)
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
