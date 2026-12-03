"""Opt-in beacon-side RSSI collection, separate from forward calibration."""
from concurrent.futures import ThreadPoolExecutor
import re
import time
from deck_native_core import verify_beacon
from deck_server import exchange, finite, validate_layout


def homing_sample(token,target,sequence,reading,received,now=None):
    now=time.monotonic() if now is None else now
    rssi,age=reading; age=age+max(0,now-received)*1000
    if age>=1500 or not token: return None
    return f'reverse_rssi {token} {target} {sequence} {rssi:.1f} {int(age)}'


def reverse_layout(layout):
    result=validate_layout(layout)
    if result['position_model']=='relative': return result
    result['beacons']=[dict(a,rssi1m=a['reverse_rssi1m'],exponent=a['reverse_exponent'])
                       for a in result['beacons'] if 'reverse_rssi1m' in a]
    return result


def reverse_readings(addresses, fish_mac):
    identity=fish_mac.replace(':','').upper()
    if not re.fullmatch('[0-9A-F]{12}',identity): raise ValueError('Fish firmware must report its MAC; update fish firmware')
    def poll(item):
        beacon,address=item; started=time.monotonic()
        try:
            if not address or not address.get('ip'): raise ValueError('Find beacon on Wi-Fi first')
            reply=exchange(address['ip'],4211,'reverse '+identity,timeout=.7)
            f=verify_beacon(reply,int(beacon),address)
            if f.get('reverse_ble')!='1': raise ValueError('Update beacon firmware')
            if f.get('reverse_fish')!=identity: raise ValueError('Beacon is listening for another fish')
            if f.get('reverse_seen')!='1': raise ValueError('No fish advertisement received')
            age=finite(f['reverse_age'],0,2**32)+(time.monotonic()-started)*1000
            rssi=finite(f['reverse_rssi'],-127,0)
            if age>=3000: raise ValueError('No recent fish advertisement')
            return int(beacon),(rssi,age,time.monotonic()),None
        except (OSError,ValueError,KeyError) as exc: return int(beacon),None,str(exc)
    readings,errors={},{}
    with ThreadPoolExecutor(max_workers=max(1,min(8,len(addresses)))) as pool:
        for beacon,reading,error in pool.map(poll,addresses.items()):
            if reading: readings[beacon]=reading
            else: errors[beacon]=error
    now=time.monotonic()
    return {i:(rssi,age+(now-at)*1000) for i,(rssi,age,at) in readings.items()},errors
