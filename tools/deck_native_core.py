"""Native controller state and ordered UDP transport (no UI dependencies)."""
from collections import deque
import json
from pathlib import Path
import threading
import time
from urllib.parse import urlencode
from urllib.request import Request, urlopen

from deck_server import exchange, parse_readings, validate_layout, robot_address, average_rssi


BEACON_POWER_LEVELS = (-12,-9,-6,-3,0,3,6,9)


def beacon_status(identity,address):
    return verify_beacon(exchange(robot_address(address['ip']),4211,'status',timeout=1),identity,address)


def verify_beacon(reply,identity,address):
    fields = dict(p.split('=',1) for p in reply.split() if '=' in p)
    if fields.get('device')!='beacon' or fields.get('id')!=str(identity) or (address.get('mac') and fields.get('mac')!=address['mac']):
        raise ValueError('Beacon identity changed; Find again')
    return fields


def set_beacon_power(identity, address, power):
    if power not in BEACON_POWER_LEVELS: raise ValueError('Unsupported beacon power')
    ip = robot_address(address['ip'])
    beacon_status(identity,address)
    request = Request(f'http://{ip}/configure',data=urlencode({'id':identity,'tx':power}).encode(),
                      headers={'Content-Type':'application/x-www-form-urlencoded'},method='POST')
    with urlopen(request,timeout=5) as response: fields=verify_beacon(response.read(4096).decode(),identity,address)
    if fields.get('tx_actual')!=str(power): raise ValueError(f'Beacon did not confirm {power:+d} dBm')
    return fields


def boost_beacon(identity,address): return set_beacon_power(identity,address,9)


def write_json(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data, indent=2), encoding='utf-8')
    temporary.replace(path)


def resize_beacons(layout, count):
    if not 1 <= count <= 16:
        raise ValueError('Choose 1–16 beacons')
    existing = {a['id']: a for a in layout['beacons']}
    anchors = []
    width, height = layout['width'], layout['height']
    for identity in range(1, count+1):
        # Example positions for newly added rows; existing measured coordinates are preserved.
        x, y = (width, height) if identity == 4 else (width/2, 0) if identity == 5 else (0, 0)
        anchors.append(existing.get(identity, dict(id=identity, x=x, y=y, rssi1m=-59, exponent=2)))
    return validate_layout(dict(layout, beacons=anchors))


class Telemetry:
    def __init__(self):
        self.fields = {}
        self.readings = {}
        self.display_readings = {}
        self.signal_history = {}
        self.received = 0

    def update(self, reply, now=None):
        self.received = time.monotonic() if now is None else now
        previous_boot=self.fields.get('boot_id')
        self.fields = dict(part.split('=', 1) for part in reply.split() if '=' in part)
        self.readings = parse_readings(reply)
        if self.fields.get('control')!='ble' or (previous_boot and self.fields.get('boot_id')!=previous_boot):
            self.display_readings.clear(); self.signal_history.clear()
        if self.fields.get('control')=='ble':
            for identity,(rssi,age) in self.readings.items():
                observed=self.received-age/1000
                samples=self.signal_history.setdefault(identity,deque(maxlen=32))
                while samples and observed-samples[0][0]>2: samples.popleft()
                if not samples or observed>samples[-1][0]+.05: samples.append((observed,rssi))
                self.display_readings[identity]=(average_rssi([v for _,v in samples]),observed)
        self.display_readings={i:r for i,r in self.display_readings.items() if self.received-r[1]<10}

    def beacon_display(self,identity,now=None):
        """Display-only hold; never supplied to positioning or motion control."""
        now=time.monotonic() if now is None else now
        reading=self.display_readings.get(identity)
        if self.fields.get('control')!='ble' or not reading: return None
        rssi,seen=reading; age=max(0,now-seen)
        if age>=10: return None
        return rssi,age>=1.5

    def beacon(self, identity, now=None):
        now = time.monotonic() if now is None else now
        if self.fields.get('control') != 'ble':
            return None
        reading = self.readings.get(identity)
        if not reading or reading[1] + (now-self.received)*1000 >= 1500:
            return None
        return reading[0]

    def motion(self, now=None):
        now = time.monotonic() if now is None else now
        if now-self.received >= 2.5:
            return 'Motion —'
        return {'stopped':'Stopped', 'forward':'Forward', 'left':'Turning left',
                'right':'Turning right'}.get(self.fields.get('motion'),'Motion —')


class DriveIntent:
    """Re-arm only after all controls return to neutral. Left stick up = throttle."""
    def __init__(self):
        self.armed = False
        self.was_driving = False

    def reset(self):
        self.armed = False
        self.was_driving = False

    def sample(self, x, y, swim, allowed, strength, frequency, power_mode='strength'):
        neutral = abs(x) < .16 and abs(y) < .16 and not swim
        if not allowed:
            self.armed = False
        elif neutral:
            self.armed = True
        throttle = 1 if swim else max(0, (-y-.16)/.84, (abs(x)-.16)/.84)
        moving = allowed and self.armed and throttle > 0
        if moving:
            bias = 0 if abs(x) < .16 else round(max(-1, min(1, x))*100)
            self.was_driving = True
            power=min(1,throttle)
            output_strength=round(strength*power) if power_mode=='strength' else strength
            output_frequency=max(.2,frequency*power) if power_mode=='frequency' else frequency
            return f'drive {output_strength} {output_frequency:.1f} {bias}'
        if self.was_driving:
            self.was_driving = False
            return 'standby'
        return None


class RobotLink:
    """One UDP worker. Latest-only drive; control transitions invalidate old motion."""
    def __init__(self, callback, transport=exchange):
        self.callback, self.transport = callback, transport
        self.condition = threading.Condition()
        self.endpoint = None
        self.epoch = 0
        self.queue = deque()
        self.drive = None
        self.closed = False
        self.next_poll = 0
        self.worker = threading.Thread(target=self._run, daemon=True)
        self.worker.start()

    def connect(self, ip, port=4210):
        with self.condition:
            self.epoch += 1
            self.endpoint = ip, port
            self.queue.clear(); self.drive = None
            self.queue.append(('connect', 'status', self.epoch))
            self.condition.notify()

    def command(self, command, kind='command', transition=True):
        with self.condition:
            if transition:
                self.epoch += 1
                self.queue.clear(); self.drive = None
            self.queue.append((kind, command, self.epoch))
            self.condition.notify()

    def movement(self, command):
        if command == 'standby':
            self.command(command, 'stop')
            return
        with self.condition:
            self.drive = ('drive', command, self.epoch)
            self.condition.notify()

    def close(self):
        with self.condition:
            self.closed = True
            self.queue.clear(); self.drive = None
            self.condition.notify()
        self.worker.join(timeout=1)
        if self.endpoint:
            try: self.transport(*self.endpoint, 'standby', timeout=.25)
            except OSError: pass

    def measurement(self, build_command):
        """Latest-only measurement; compute its actual age when sent, not queued."""
        with self.condition:
            self.drive=('reverse-sample',build_command,self.epoch)
            self.condition.notify()

    def _run(self):
        while True:
            with self.condition:
                if self.closed: return
                if not self.endpoint:
                    self.condition.wait(.1); continue
                # Commands first, then polling (even during sustained motion), then latest drive.
                if self.queue: task = self.queue.popleft()
                elif time.monotonic() >= self.next_poll: task = ('status', 'status', self.epoch)
                elif self.drive: task, self.drive = self.drive, None
                else:
                    self.condition.wait(.03); continue
                kind, command, epoch = task
                endpoint = self.endpoint
                if kind in ('status', 'connect'): self.next_poll = time.monotonic()+.7
            try:
                if callable(command):
                    command=command()
                    if command is None: continue
                # Camera teardown/init can exceed a second; manual drive packets stay short.
                timeout=5 if kind.startswith('mode:') or kind in ('stop','update-stop') else 1.2 if kind in ('status','connect') else .25
                for attempt in range(2 if kind.startswith('mode:') else 1):
                    with self.condition:
                        if epoch != self.epoch or self.closed: break
                    try:
                        reply = self.transport(*endpoint, command, timeout=timeout)
                        break
                    except OSError:
                        if attempt or not kind.startswith('mode:'): raise
                else: raise TimeoutError('No mode reply')
                with self.condition:
                    if epoch != self.epoch or self.closed: continue
                if reply.startswith('err'): raise ValueError(reply[4:])
                if kind in ('status', 'connect') and not reply.startswith('state='):
                    raise ValueError('This address is not a fish')
                error = ''
            except (OSError, ValueError) as exc:
                reply, error = '', str(exc) or 'No reply'
            with self.condition:
                current = epoch == self.epoch and not self.closed
            if current: self.callback(kind, reply, error)
