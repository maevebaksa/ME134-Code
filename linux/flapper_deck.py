#!/usr/bin/env python3
"""Flapper control station for SteamOS/Linux. SDL gamepad + existing UDP/MJPEG protocol."""
import argparse
import io
import http.client
import ipaddress
import json
import os
from pathlib import Path
import socket
import threading
import time
import urllib.request
import pygame as pg
from pygame._sdl2 import controller as sdl

W, H = 1280, 800
MODES = {"deck", "manualcam"}
VIDEO_MODES = {"manualcam", "yellow", "tag"}
ACTIONS = ("STOP", "FLAP", "LEFT", "RIGHT")
BG, PANEL, FG, MUTED, ACCENT = "#101722", "#202c3b", "#f0f5fa", "#a6b8c8", "#65d8bd"

def clamp(v, lo, hi):
    return max(lo, min(hi, v))

def steering(x):
    x = clamp(x, -1.0, 1.0)
    return round(100 * (1 if x >= 0 else -1) * max(0, (abs(x)-.12)/.88))

def throttle(x, limit):
    return round(limit * max(0, (clamp(x, 0, 1)-.08)/.92))

def parse_status(text):
    return dict(p.split("=", 1) for p in text.split() if "=" in p)

def valid_ip(text):
    try:
        addr = ipaddress.IPv4Address(text)
        return not (addr.is_multicast or addr.is_unspecified or addr.is_loopback or str(addr) == "255.255.255.255")
    except ValueError:
        return False

def config_path():
    return Path(os.environ.get("XDG_CONFIG_HOME", str(Path.home()/".config"))) / "flapper-deck" / "settings.json"

class Video:
    """Independent HTTP readers; latest frame only, no video queue delaying controls."""
    def __init__(self, ip):
        self.ip = ip
        self.closed = threading.Event()
        self.frame = None
        self.status = {}
        self.frame_at = 0
        self.status_at = 0
        for fn in (self.stream, self.poll):
            threading.Thread(target=fn, daemon=True).start()

    def close(self):
        self.closed.set()

    def stream(self):
        while not self.closed.is_set():
            try:
                with urllib.request.urlopen(f"http://{self.ip}:81/stream", timeout=2) as resp:
                    buf = b""
                    while not self.closed.is_set():
                        chunk = resp.read1(8192)
                        if not chunk:
                            break
                        buf += chunk
                        while True:
                            a = buf.find(b"\xff\xd8")
                            if a < 0:
                                buf = buf[-1:]
                                break
                            b = buf.find(b"\xff\xd9", a+2)
                            if b < 0:
                                buf = buf[a:]
                                break
                            self.frame = buf[a:b+2]
                            self.frame_at = time.monotonic()
                            buf = buf[b+2:]
                        if len(buf) > 512*1024:
                            buf = b""
            except (OSError, ValueError, http.client.HTTPException):
                pass
            self.closed.wait(.5)

    def poll(self):
        while not self.closed.is_set():
            try:
                with urllib.request.urlopen(f"http://{self.ip}/status", timeout=1.5) as r:
                    value = json.load(r)
                    if isinstance(value, dict):
                        self.status = value
                        self.status_at = time.monotonic()
            except (OSError, ValueError, http.client.HTTPException):
                pass
            self.closed.wait(.3)

class Station:
    def __init__(self, args):
        pg.init()
        sdl.init()
        self.screen = pg.display.set_mode((W,H), pg.SCALED | (pg.FULLSCREEN if args.fullscreen else 0))
        pg.display.set_caption("ME134 • Flapper Deck")
        self.clock = pg.time.Clock()
        self.fonts = {n: pg.font.Font(None,n) for n in (22,25,29,36,48)}
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET,socket.SO_BROADCAST,1)
        self.sock.bind(("",0))
        self.sock.setblocking(False)
        try:
            prefs = json.loads(config_path().read_text())
        except (OSError, ValueError):
            prefs = {}
        self.ip = args.ip or prefs.get("ip","")
        self.edit = self.ip
        self.port = args.port
        self.flip = bool(prefs.get("flip", False))
        self.limit = 45
        self.freq = 2.5
        self.status = {}
        self.last_reply = -100
        self.last_status = -100
        self.last_drive = -100
        self.last_scan = -100
        self.discovery_until = 0
        self.found = {}
        self.wake_until = 0
        self.last_wake = 0
        self.pad = None
        self.previous = set()
        self.must_release = True
        self.driving = False
        self.focused = True
        self.editing = False
        self.pending = None
        self.armed = False
        self.pending_until = 0
        self.video = None
        self.video_key = None
        self.decoded = None
        self.last_jpeg = None
        self.log = ["Connect to the robot Wi-Fi; select a mode before driving."]
        self.buttons = []
        self.running = True
        self.bias = self.power = 0

    def note(self, text):
        self.log.append(str(text))
        self.log = self.log[-5:]

    def save_prefs(self):
        try:
            path = config_path()
            path.parent.mkdir(parents=True,exist_ok=True)
            path.write_text(json.dumps({"ip":self.ip,"flip":self.flip}))
        except OSError:
            pass

    def send(self, cmd, address=None):
        if not address and not valid_ip(self.ip):
            return False
        try:
            self.sock.sendto(cmd.encode("ascii"), (address or self.ip, self.port))
            return True
        except OSError as exc:
            self.note(exc)
            return False

    def select_ip(self, ip):
        if not valid_ip(ip):
            self.note("Enter a valid robot IPv4 address.")
            return
        if ip != self.ip:
            self.stop()
            self.status = {}
            self.last_reply = -100
            self.last_status = -100
            self.ip = ip
        self.edit = ip
        self.editing = False
        pg.key.stop_text_input()
        self.save_prefs()
        self.send("status")

    def find(self):
        self.discovery_until = time.monotonic()+12
        self.found = {}
        self.note("Searching for robots (including sleep polling windows)...")

    def stop(self):
        self.wake_until = 0
        self.pending = None
        self.armed = False
        self.must_release = True
        self.driving = False
        # Zero first, then leave any autonomous mode. Repeat on exit.
        self.send("drive 0 0")
        self.send("standby")

    def mode(self, mode):
        if not valid_ip(self.ip):
            self.note("Find or enter a robot IP first.")
            return
        self.stop()
        self.pending = mode
        self.pending_until = time.monotonic()+8
        self.send(mode)
        self.note("> "+mode)

    def wake(self):
        self.stop()
        self.wake_until = time.monotonic()+30
        self.last_wake = 0
        self.note("Waking robot; B cancels.")

    def tune(self, name, step):
        if self.driving:
            return
        if name == "freq":
            self.freq = round(clamp(self.freq+step,.2,20),1)
            self.send(f"freq {self.freq:.1f}")
        else:
            self.limit = int(clamp(self.limit+step,0,100))
            self.send(f"strength {self.limit}")

    def receive(self, now):
        for _ in range(128):
            try:
                raw, (addr, port) = self.sock.recvfrom(4096)
            except BlockingIOError:
                break
            except OSError:
                break
            if port != self.port:
                continue
            msg = raw.decode("utf-8","replace")
            if msg.startswith("state=") and now < self.discovery_until:
                self.found[addr] = parse_status(msg)
            if addr != self.ip:
                continue
            self.last_reply = now
            if msg.startswith("state="):
                first = not self.status
                self.status = parse_status(msg)
                if first:
                    try:
                        self.limit = int(clamp(int(self.status["strength"]),0,100))
                        self.freq = clamp(float(self.status["freq"]),.2,20)
                    except (KeyError, ValueError):
                        pass
                if self.pending and (self.status.get("control") == self.pending or
                                     self.status.get("state") == self.pending):
                    self.armed = self.pending in MODES and self.status.get('armed') == '1'
                    self.pending = None
                    self.must_release = True
                if self.status.get("control") not in MODES or self.status.get("armed") != "1":
                    self.armed = False
                if self.wake_until and self.status.get("state") != "sleep":
                    self.wake_until = 0
            elif msg.startswith("ok awake"):
                self.wake_until = 0
            elif msg.startswith("ok sleep"):
                self.pending = None
                self.armed = False
            elif msg.startswith("err controller disarmed"):
                self.armed = False
                self.must_release = True
            if not msg.startswith(("state=", "ok drive")):
                self.note("< "+msg[:130])

    def update_network(self, now):
        self.receive(now)
        if now < self.discovery_until and now-self.last_scan > .7:
            self.send("status","255.255.255.255")
            self.last_scan = now
        if now < self.wake_until and now-self.last_wake > .25:
            self.send("wake")
            self.last_wake = now
        if now-self.last_status > .65:
            self.send("status")
            self.last_status = now
        if self.pending and now > self.pending_until:
            self.note("Mode not confirmed. Wake robot or update its firmware.")
            self.pending = None
            self.must_release = True
        key = (self.ip,self.status.get("control"))
        if key != self.video_key:
            if self.video:
                self.video.close()
            self.video = Video(self.ip) if valid_ip(self.ip) and key[1] in VIDEO_MODES else None
            self.video_key = key
            self.decoded = self.last_jpeg = None

    def update_pad(self, now):
        if self.pad and not self.pad.attached():
            self.pad.quit()
            self.pad = None
            self.previous = set()
            self.stop()
            self.note("Controller disconnected.")
        if not self.pad:
            if now-self.last_pad_search < 1:
                return
            self.last_pad_search = now
            for i in range(sdl.get_count()):
                if sdl.is_controller(i):
                    try:
                        self.pad = sdl.Controller(i)
                        self.must_release = True
                        self.note("SDL gamepad connected.")
                        break
                    except pg.error:
                        continue
            if not self.pad:
                return
        ids = {k:getattr(pg,"CONTROLLER_BUTTON_"+k) for k in (
            "A","B","X","Y","BACK","START","LEFTSHOULDER","RIGHTSHOULDER",
            "DPAD_UP","DPAD_DOWN","DPAD_LEFT","DPAD_RIGHT")}
        pressed = {k for k,v in ids.items() if self.pad.get_button(v)}
        edges = pressed-self.previous
        self.previous = pressed
        if "RIGHTSHOULDER" not in pressed and self.focused and not self.editing:
            self.must_release = False
        if self.focused and not self.editing:
            if "B" in edges:
                self.stop()
            elif "A" in edges:
                self.mode("manualcam")
            elif "X" in edges:
                self.mode("deck")
            elif "Y" in edges:
                self.mode("tag")
            elif "LEFTSHOULDER" in edges:
                self.mode("yellow")
            elif "BACK" in edges:
                self.wake()
            elif "START" in edges:
                self.find()
            for key,name,step in (("DPAD_UP","freq",.5),("DPAD_DOWN","freq",-.5),
                                  ("DPAD_LEFT","strength",-5),("DPAD_RIGHT","strength",5)):
                if key in edges:
                    self.tune(name,step)
        self.bias = steering(self.pad.get_axis(pg.CONTROLLER_AXIS_LEFTX)/32767)
        if self.flip:
            self.bias = -self.bias
        self.power = throttle(self.pad.get_axis(pg.CONTROLLER_AXIS_TRIGGERRIGHT)/32767,self.limit)
        online = now-self.last_reply < 1.25
        allowed = (self.focused and not self.editing and not self.must_release and online
                   and self.armed and not self.pending and not self.wake_until and self.status.get("control") in MODES
                   and "RIGHTSHOULDER" in pressed and self.power > 0)
        if not online:
            self.must_release = True
            self.armed = False
        if allowed and now-self.last_drive >= .10:
            self.send(f"drive {self.bias} {self.power}")
            self.last_drive = now
            self.driving = True
        elif not allowed and self.driving:
            self.send("drive 0 0")
            self.driving = False

    def txt(self, text, x,y,size=25,color=FG):
        self.screen.blit(self.fonts[size].render(str(text),True,color),(x,y))

    def box(self, rect, color=PANEL):
        pg.draw.rect(self.screen,color,rect,border_radius=12)

    def button(self, label, rect, fn, active=False):
        self.box(rect, "#24594f" if active else "#344457")
        text = self.fonts[25].render(label,True,FG)
        self.screen.blit(text,text.get_rect(center=pg.Rect(rect).center))
        self.buttons.append((pg.Rect(rect),fn))

    def render_video(self, now):
        rect = pg.Rect(24,150,810,470)
        self.box(rect,"#080c11")
        v = self.video
        if v and v.frame and now-v.frame_at < 2:
            if self.last_jpeg is not v.frame:
                self.last_jpeg = v.frame
                try:
                    self.decoded = pg.image.load(io.BytesIO(self.last_jpeg),"frame.jpg")
                except pg.error:
                    self.decoded = None
            if self.decoded:
                iw,ih = self.decoded.get_size()
                scale = min(rect.width/iw,rect.height/ih)
                dest = pg.Rect(0,0,int(iw*scale),int(ih*scale))
                dest.center = rect.center
                self.screen.blit(pg.transform.smoothscale(self.decoded,dest.size),dest)
                s = v.status if now-v.status_at<1.5 else {}
                if self.status.get("control") == "tag":
                    for tag in s.get("tags",[]):
                        try:
                            pts = [(dest.x+int(p[0]*scale),dest.y+int(p[1]*scale)) for p in tag["c"]]
                            if len(pts)>=3:
                                pg.draw.polygon(self.screen,ACCENT,pts,3)
                                self.txt(f"ID {tag['id']}  {tag['d']:.2f}m  yaw {tag['yaw']:.0f}°",
                                         clamp(pts[0][0],rect.x,rect.right-240),clamp(pts[0][1]-25,rect.y,rect.bottom-25),22)
                        except (KeyError,TypeError,ValueError,IndexError):
                            pass
                    action = s.get("action",-1)
                    if isinstance(action,int) and 0<=action<len(ACTIONS):
                        self.txt("TAG ACTION: "+ACTIONS[action],rect.x+12,rect.y+12,25,ACCENT)
                elif self.status.get("control") == "yellow" and "area" in s:
                    self.txt(f"Yellow {s['area']}%  Tail {s.get('hz','?')} Hz  {s.get('fps','?')} fps",rect.x+12,rect.y+12,25,ACCENT)
                elif self.status.get("control") == "manualcam":
                    self.txt("LIVE • MANUAL CONTROL",rect.x+12,rect.y+12,25,ACCENT)
                return
        msg = "Waiting for camera / reconnecting..." if v else "Camera off • A: manual video  Y: AprilTag  LB: yellow"
        self.txt(msg,rect.x+24,rect.centery-12,29,MUTED)

    def draw(self, now):
        self.screen.fill(BG)
        self.buttons = []
        self.txt("FLAPPER / DECK",24,20,48)
        online = now-self.last_reply<1.25
        self.txt("ONLINE" if online else "NO REPLY",1040,26,36,ACCENT if online else "#ff9c96")
        self.box((24,76,810,60))
        self.txt("Robot IP",36,94,25,MUTED)
        self.box((132,83,250,46),"#41546b" if self.editing else "#141d29")
        self.txt(self.edit or "Enter IPv4",144,96,25)
        def edit_ip():
            if self.driving:
                self.stop()
            self.editing = True
            self.must_release = True
            pg.key.start_text_input()
        self.buttons.append((pg.Rect(132,83,250,46),edit_ip))
        self.button("Connect",(390,83,130,46),lambda:self.select_ip(self.edit))
        self.button("Find / Start",(528,83,146,46),self.find)
        self.button("Wake",(682,83,140,46),self.wake)
        self.render_video(now)
        self.box((850,76,406,544))
        self.txt("CONTROL",870,93,36)
        control = self.status.get("control","unknown")
        for label,mode,y in (("A  Manual + video","manualcam",142),("X  Manual / no video","deck",198),
                             ("Y  AprilTag","tag",254),("LB  Yellow tracking","yellow",310)):
            self.button(label,(870,y,366,48),lambda m=mode:self.mode(m),control==mode)
        self.button("B  STOP / standby",(870,366,366,48),self.stop)
        self.txt(f"Max strength   {self.limit}%  (D-pad ← →)",870,432,25)
        self.txt(f"Frequency       {self.freq:.1f} Hz  (D-pad ↑ ↓)",870,466,25)
        self.button("Flip steering: "+("ON" if self.flip else "OFF"),(870,500,366,40),self.toggle_flip)
        self.button("Save tuning",(870,548,176,44),lambda:self.send("save") if not self.driving else None)
        self.button("Sleep",(1054,548,182,44),lambda:self.mode("sleep"))
        self.box((24,632,1232,144))
        self.txt(f"Gamepad: {'connected' if self.pad else 'not detected'}  |  {control}  |  {'armed' if self.armed else 'not armed'}  |  RSSI {self.status.get('rssi','?')} dBm",36,644,29)
        self.txt(f"Hold RB + squeeze RT to swim   |   Left stick steer {self.bias:+d}   |   throttle {self.power}%   |   {'DRIVING' if self.driving else 'STOPPED'}",36,677,25,ACCENT if self.driving else MUTED)
        if self.found:
            for i,(addr,data) in enumerate(list(self.found.items())[:4]):
                self.button(addr,(36+i*220,716,210,44),lambda a=addr:self.select_ip(a))
        else:
            self.txt(self.log[-1][:115],36,730,25,MUTED)
        pg.display.flip()

    def toggle_flip(self):
        self.stop()
        self.flip = not self.flip
        self.save_prefs()

    def run(self):
        self.last_pad_search = -100
        try:
            while self.running:
                now = time.monotonic()
                for e in pg.event.get():
                    if e.type == pg.QUIT:
                        self.running = False
                    elif e.type == pg.WINDOWFOCUSLOST:
                        self.focused = False
                        self.stop()
                    elif e.type == pg.WINDOWFOCUSGAINED:
                        self.focused = True
                        self.must_release = True
                    elif e.type == pg.MOUSEBUTTONDOWN and e.button==1:
                        for rect,fn in self.buttons:
                            if rect.collidepoint(e.pos):
                                fn()
                                break
                    elif e.type == pg.TEXTINPUT and self.editing:
                        self.edit = (self.edit+"".join(c for c in e.text if c in "0123456789."))[:15]
                    elif e.type == pg.KEYDOWN:
                        if e.key==pg.K_ESCAPE:
                            if self.editing:
                                self.editing = False
                                pg.key.stop_text_input()
                            else:
                                self.running = False
                        elif self.editing and e.key==pg.K_BACKSPACE:
                            self.edit = self.edit[:-1]
                        elif self.editing and e.key==pg.K_RETURN:
                            self.select_ip(self.edit)
                        elif not self.editing and e.key==pg.K_SPACE:
                            self.stop()
                if not self.running:
                    break
                self.update_network(now)
                self.update_pad(now)
                self.draw(now)
                self.clock.tick(60)
        finally:
            for _ in range(3):
                self.stop()
                time.sleep(.05)
            if self.video:
                self.video.close()
            self.sock.close()
            pg.quit()

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("ip",nargs="?")
    parser.add_argument("--port",type=int,default=4210)
    parser.add_argument("--fullscreen",action="store_true")
    args = parser.parse_args()
    if not 1<=args.port<=65535:
        parser.error("port must be 1..65535")
    Station(args).run()
