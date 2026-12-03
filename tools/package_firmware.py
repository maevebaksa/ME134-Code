"""Package only clean-checkout public OTA images for a versioned GitHub release."""
import hashlib
import json
from pathlib import Path
import subprocess
from deck_firmware import TARGETS, validate_image
from firmware_version import firmware_version


def package(repo):
    repo=Path(repo)
    if (repo/'src/secrets.h').exists(): raise ValueError('Refusing to package a checkout containing secrets.h')
    version=firmware_version(repo)
    output=repo/'dist/firmware'; output.mkdir(parents=True,exist_ok=True)
    manifest={'schema':1,'version':version,'source_commit':subprocess.check_output(
        ['git','-C',str(repo),'rev-parse','HEAD'],text=True).strip(),'targets':{}}
    for target,(environment,_) in TARGETS.items():
        image=(repo/'.pio/build'/environment/'firmware.bin').read_bytes()
        validate_image(image,target)
        if b'flapper-public=1' not in image or version.encode() not in image:
            raise ValueError('Image is not a matching public build: '+target)
        filename=target+'.bin'; (output/filename).write_bytes(image)
        manifest['targets'][target]={'file':filename,'size':len(image),'sha256':hashlib.sha256(image).hexdigest()}
    (output/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
    return version


if __name__=='__main__': print(package(Path(__file__).resolve().parents[1]))
