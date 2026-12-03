"""Download/cache a credential-free release matching the local firmware sources."""
import hashlib
import json
from pathlib import Path
import re
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen
from firmware_version import firmware_version

RELEASES='https://github.com/maevebaksa/ME134-Code/releases/download'
MAX_IMAGE=8*1024*1024


def checked_entry(manifest,version,target):
    if not isinstance(manifest,dict) or manifest.get('schema')!=1 or manifest.get('version')!=version:
        raise ValueError('Prebuilt firmware version mismatch')
    targets=manifest.get('targets',{})
    entry=targets.get(target) if isinstance(targets,dict) else None
    if not isinstance(entry,dict): raise ValueError('Prebuilt firmware target missing')
    if (entry.get('file')!=target+'.bin' or type(entry.get('size')) is not int or
            not 288<=entry['size']<=MAX_IMAGE or not isinstance(entry.get('sha256'),str) or
            not re.fullmatch('[0-9a-f]{64}',entry['sha256'])):
        raise ValueError('Invalid prebuilt firmware manifest')
    return entry


def check_binary(image,entry,version,target,validate):
    if len(image)!=entry['size'] or hashlib.sha256(image).hexdigest()!=entry['sha256']:
        raise ValueError('Prebuilt firmware checksum mismatch')
    validate(image,target)
    if b'flapper-public=1' not in image or version.encode() not in image:
        raise ValueError('Prebuilt firmware release marker missing')


def download(url,limit,cancel,progress=None,total=None):
    chunks=[]; received=0; started=time.monotonic()
    if cancel.is_set(): raise ValueError('Update cancelled')
    with urlopen(Request(url,headers={'User-Agent':'Flapper-Updater'}),timeout=10) as response:
        while True:
            if cancel.is_set(): raise ValueError('Update cancelled')
            if time.monotonic()-started>120: raise OSError('Firmware download timed out')
            chunk=response.read(min(65536,limit+1-received))
            if not chunk: break
            chunks.append(chunk); received+=len(chunk)
            if received>limit: raise ValueError('Prebuilt firmware download is too large')
            if progress: progress(f'Downloading firmware · {received*100//total}%' if total else 'Downloading firmware…')
    return b''.join(chunks)


def atomic_write(path,data):
    path.parent.mkdir(parents=True,exist_ok=True)
    temporary=None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as output:
            temporary=Path(output.name); output.write(data)
        temporary.replace(path)
    finally:
        if temporary and temporary.exists(): temporary.unlink()


def prebuilt_image(repo,target,progress,cancel,validate):
    try: version=firmware_version(repo)
    except OSError:
        progress('No source fingerprint · building locally'); return None
    if not re.fullmatch('[0-9a-f]{16}',version): raise ValueError('Invalid firmware version')
    cache=Path.home()/'.cache/flapper/firmware'/version
    image_path=cache/(target+'.bin'); manifest_path=cache/'manifest.json'
    if cancel.is_set(): raise ValueError('Update cancelled')
    try:
        manifest=json.loads(manifest_path.read_text(encoding='utf-8'))
        entry=checked_entry(manifest,version,target)
        image=image_path.read_bytes(); check_binary(image,entry,version,target,validate)
        progress('Using cached firmware'); return image
    except (OSError,ValueError,TypeError,AttributeError): pass
    progress('Checking prebuilt firmware…')
    base=f'{RELEASES}/firmware-{version}/'
    try:
        raw=download(base+'manifest.json',65536,cancel)
        manifest=json.loads(raw); entry=checked_entry(manifest,version,target)
        image=download(base+entry['file'],entry['size'],cancel,progress,entry['size'])
    except HTTPError as exc:
        progress('Prebuilt not published yet · building locally' if exc.code==404 else 'Download unavailable · building locally')
        return None
    except (URLError,OSError):
        progress('Download unavailable · building locally'); return None
    check_binary(image,entry,version,target,validate)
    if cancel.is_set(): raise ValueError('Update cancelled')
    try:
        atomic_write(image_path,image); atomic_write(manifest_path,raw)
    except OSError: progress('Firmware verified · cache unavailable')
    return image
