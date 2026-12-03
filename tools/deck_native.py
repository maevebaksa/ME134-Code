#!/usr/bin/env python3
"""Flapper: native Qt controls, SDL gamepad input, direct UDP. No browser/server."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
from pathlib import Path
import sys
import threading
import time
from urllib.request import urlopen

os.environ.setdefault('PYGAME_HIDE_SUPPORT_PROMPT', '1')
os.environ.setdefault('SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS', '1')
from PySide6.QtCore import Qt, QTimer, Signal, QObject, QPointF, QRectF, QEvent
from PySide6.QtGui import QColor, QPainter, QPen, QPixmap, QKeyEvent, QFontDatabase, QMouseEvent
from PySide6.QtWidgets import (QApplication, QWidget, QVBoxLayout, QHBoxLayout, QLabel,
    QPushButton, QStackedWidget, QSlider, QLineEdit, QSpinBox, QDoubleSpinBox,
    QCheckBox, QProgressBar, QFrame, QScrollArea, QButtonGroup)

from deck_native_core import DriveIntent, RobotLink, Telemetry, resize_beacons, write_json, boost_beacon
from deck_native_core import BEACON_POWER_LEVELS, beacon_status, set_beacon_power
from deck_firmware import install_firmware
from deck_updates import check_updates
from deck_reverse_ble import reverse_readings, reverse_layout, homing_sample
from fish_logs import collect as collect_fish_logs
from deck_server import (DEFAULT_LAYOUT, PositionTracker, discover,
                         exchange, fit_calibration, robot_address, update_controller, validate_layout,
                         calibration_positions, capture_until_ready, fit_pool_calibration)

STYLE = '''
* {font-family: "Segoe UI", "Noto Sans", sans-serif; font-size: 18px; color: #e0e3e8;}
QWidget {background: #0f1418;}
QFrame#card {background: #192127; border-radius: 28px;}
QFrame#card QLabel, QFrame#card QCheckBox, QFrame#card QWidget#transparent {background: transparent;}
QScrollArea#panelScroll, QWidget#panelViewport, QWidget#panelBody {background: #192127; border: none;}
QLabel#title {font-size: 32px; font-weight: 650;}
QLabel#heading {font-size: 24px; font-weight: 600;}
QLabel#muted {color: #a6b4c0; font-size: 16px;}
QLabel#notice {color: #98cbff; font-size: 16px;}
QPushButton {background: #263640; border: 2px solid transparent; border-radius: 22px; padding: 10px 20px; min-height: 30px;}
QPushButton:hover {background: #344c5b;}
QPushButton:checked, QPushButton#primary {background: #98cbff; color: #003354;}
QPushButton:focus, QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus {border: 2px solid #e0f1ff;}
QPushButton:pressed {background: #cde5ff; color: #001d32;}
QPushButton#stop {background: #ffb4ab; color: #690005; font-weight: 700;}
QPushButton:disabled {color: #687783; background: #222a30;}
QLineEdit, QSpinBox, QDoubleSpinBox {background: #26323b; border: 2px solid transparent; border-radius: 14px; padding: 10px; min-height: 28px;}
QSlider {min-height: 38px; background: #192127;}
QSlider::groove:horizontal {height: 8px; background: #3e4d59; border-radius: 4px;}
QSlider::sub-page:horizontal {background: #98cbff; border-radius: 4px;}
QSlider::handle:horizontal {width: 24px; margin: -9px 0; background: #98cbff; border-radius: 12px;}
QSlider:focus::handle:horizontal {background: #ffffff;}
QCheckBox {spacing: 14px; padding: 10px; background: transparent;}
QCheckBox::indicator {width: 26px; height: 26px; border: 2px solid #a6b4c0; border-radius: 8px; background: #263640;}
QCheckBox::indicator:checked {background: #98cbff; border-color: #98cbff;}
QCheckBox::indicator:focus {border-color: #ffffff;}
QProgressBar {background: #34434e; border: 0; border-radius: 4px; max-height: 8px;}
QProgressBar::chunk {background: #98cbff; border-radius: 4px;}
QFrame#overlay {background: rgba(0, 0, 0, 170);}
'''


def label(text, role=None):
    widget = QLabel(text)
    if role: widget.setObjectName(role)
    return widget


class TouchButton(QPushButton):
    def __init__(self,*args):
        super().__init__(*args); self.setAttribute(Qt.WA_AcceptTouchEvents); self.touch_id=None

    def event(self,event):
        kind=event.type()
        if kind in (QEvent.TouchBegin,QEvent.TouchUpdate,QEvent.TouchEnd,QEvent.TouchCancel):
            points=event.points()
            if kind==QEvent.TouchBegin and points: self.touch_id=points[0].id()
            point=next((p for p in points if p.id()==self.touch_id),None)
            if self.touch_id is not None:
                pos=point.position() if point else QPointF(-1,-1)
                if kind==QEvent.TouchCancel: pos=QPointF(-1,-1)
                ending=kind in (QEvent.TouchEnd,QEvent.TouchCancel)
                if ending:
                    self.touch_id=None  # Clear before clicked handlers can hide/disable this widget.
                    # A cancelled touch may have no final move. Send that move
                    # so hold controls emit released even when ending outside.
                    move=QMouseEvent(QEvent.MouseMove,pos,QPointF(self.mapToGlobal(pos.toPoint())),Qt.NoButton,Qt.LeftButton,Qt.NoModifier)
                    QApplication.sendEvent(self,move)
                mouse_kind=QEvent.MouseButtonRelease if ending else QEvent.MouseButtonPress if kind==QEvent.TouchBegin else QEvent.MouseMove
                btn=Qt.NoButton if kind==QEvent.TouchUpdate else Qt.LeftButton
                buttons=Qt.NoButton if ending else Qt.LeftButton
                mouse=QMouseEvent(mouse_kind,pos,QPointF(self.mapToGlobal(pos.toPoint())),btn,buttons,Qt.NoModifier)
                QApplication.sendEvent(self,mouse)
                if ending: self.touch_id=None
            event.accept(); return True
        if kind in (QEvent.Hide, QEvent.EnabledChange) and self.touch_id is not None:
            self.touch_id=None
            held=self.isDown(); self.setDown(False)
            if held: self.released.emit()
        return super().event(event)


class CalibrationCapture:
    """One cancellable worker per popup; all UI updates travel through the GUI queue."""
    def __init__(self, owner, panel, capture, status, controls):
        self.owner=owner; self.panel=panel; self.button=capture; self.status=status
        self.controls=controls; self.idle_text=capture.text(); self.busy=False
        self.cancel=threading.Event(); self.generation=0
        panel.finished.connect(lambda _:self.cancel.set())

    def start(self, work, done):
        if self.busy:
            self.cancel.set(); self.status.setText('Cancelling…')
            return
        self.busy=True; self.cancel=threading.Event(); cancel=self.cancel
        self.generation+=1; generation=self.generation
        self.button.setText('Cancel capture'); self.status.setText('Settling · Hold fish still…')
        for control in self.controls: control.setEnabled(False)
        def show(text, error):
            if not self.panel.closed and self.busy and generation==self.generation and not cancel.is_set():
                self.status.setText(text)
        def progress(text): self.owner.events.result.emit(show,text,'')
        def finished(result,error):
            self.busy=False
            if self.panel.closed: return
            self.button.setText(self.idle_text)
            for control in self.controls: control.setEnabled(True)
            if cancel.is_set(): result,error=None,'Capture cancelled'
            done(result,error)
        self.owner.task(lambda:work(cancel,progress),finished)


def confirm_calibration_mode(endpoint, command, cancel, progress):
    while not cancel.is_set():
        try:
            reply=exchange(*endpoint,command,timeout=2)
            if not reply.startswith('ok'): raise ValueError('Fish did not confirm calibration mode')
            return
        except OSError:
            progress('Waiting for fish · Retrying connection…')
            if cancel.wait(.5): break
    raise ValueError('Capture cancelled')


def button(text, callback=None, role=None):
    widget = TouchButton(text)
    widget.setFocusPolicy(Qt.StrongFocus)
    if role: widget.setObjectName(role)
    if callback: widget.clicked.connect(lambda _=False: callback())
    return widget


def row(*widgets):
    box = QHBoxLayout(); box.setSpacing(12)
    for widget in widgets: box.addWidget(widget)
    return box


def card():
    widget = QFrame(); widget.setObjectName('card')
    layout = QVBoxLayout(widget); layout.setContentsMargins(24, 22, 24, 22); layout.setSpacing(16)
    return widget, layout


def number(value, low, high, decimals=0):
    widget = QDoubleSpinBox() if decimals else QSpinBox()
    widget.setRange(low, high)
    if decimals: widget.setDecimals(decimals); widget.setSingleStep(.1)
    widget.setValue(value)
    return widget


class Events(QObject):
    robot = Signal(str, str, str)
    result = Signal(object, object, str)
    progress = Signal(str)


class InlinePanel(QFrame):
    finished = Signal(int)

    def __init__(self, owner, title):
        super().__init__(owner)
        self.owner = owner; self.setObjectName('overlay'); self.hide()
        self.panel, shell = card()
        self.panel.setMinimumWidth(560); self.panel.setMaximumWidth(820)
        self.container = QVBoxLayout(self); self.container.setContentsMargins(40,24,40,24)
        self.container.addStretch()
        middle = QHBoxLayout(); middle.addStretch(); middle.addWidget(self.panel); middle.addStretch()
        self.container.addLayout(middle); self.container.addStretch()
        shell.addLayout(row(label(title,'heading'),button('Close',self.reject)))
        self.scroll=QScrollArea(); self.scroll.setWidgetResizable(True); self.scroll.setFrameShape(QFrame.NoFrame)
        self.scroll.setObjectName('panelScroll'); self.scroll.viewport().setObjectName('panelViewport')
        self.scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        body=QWidget(); body.setObjectName('panelBody')
        self.content=QVBoxLayout(body); self.content.setContentsMargins(0,0,0,0); self.content.setSpacing(12)
        self.scroll.setWidget(body); shell.addWidget(self.scroll)
        self.actions=QHBoxLayout(); shell.addLayout(self.actions)
        self.result = 0; self.previous = None; self.closed = False

    def fit_below_navigation(self):
        if not hasattr(self,'scroll'): return
        top=max(control.mapTo(self.owner,control.rect().bottomLeft()).y()
                for control in self.owner.nav+[self.owner.stop_button])+12
        available=max(100,self.owner.height()-top-16)
        self.container.setContentsMargins(24,top,24,16)
        # Keep the title/Close outside the scroll area. Tall content gets a
        # bounded viewport instead of extending behind the raised navigation.
        self.panel.setMaximumHeight(available)
        footer=self.actions.sizeHint().height() if self.actions.count() else 0
        self.scroll.setFixedHeight(max(40,min(self.content.sizeHint().height(),available-116-footer)))

    def resizeEvent(self,event):
        super().resizeEvent(event); self.fit_below_navigation()

    def open(self):
        self.previous = QApplication.focusWidget()
        if self.owner.intent.was_driving: self.owner.stop()
        self.owner.intent.reset(); self.owner.swim_held = False
        self.owner.overlays.append(self)
        self.setGeometry(self.owner.rect()); self.show(); self.raise_()
        self.fit_below_navigation()
        for control in self.owner.nav+[self.owner.stop_button]: control.raise_()
        controls = self.panel.findChildren(QPushButton)
        if controls: controls[0].setFocus()

    def finish(self, result):
        if self not in self.owner.overlays: return
        self.result = result; self.closed = True; self.hide(); self.owner.overlays.remove(self)
        self.owner.intent.reset(); self.finished.emit(result)
        if self.previous and self.previous.isVisible(): self.previous.setFocus()
        self.deleteLater()

    def accept(self): self.finish(1)
    def reject(self): self.finish(0)

    def keyPressEvent(self,event):
        if event.key() == Qt.Key_Escape: self.reject(); event.accept()
        else: super().keyPressEvent(event)


class InlineChoice(TouchButton):
    currentIndexChanged = Signal(int)

    def __init__(self, owner):
        super().__init__(owner)
        self.owner = owner; self.items = []; self.index = -1
        self.clicked.connect(self.showPopup)

    def clear(self): self.items.clear(); self.index = -1; self.setText('Choose')
    def addItem(self, text, data):
        self.items.append((text,data))
        if self.index < 0: self.setCurrentIndex(0)
    def currentData(self): return self.items[self.index][1] if self.index >= 0 else None
    def findData(self,data): return next((i for i,item in enumerate(self.items) if item[1]==data),-1)
    def setCurrentIndex(self,index):
        if 0 <= index < len(self.items):
            self.index = index; self.setText(self.items[index][0]+'  ▾'); self.currentIndexChanged.emit(index)
    def showPopup(self):
        d,box = self.owner.dialog('Choose')
        page = [max(0,self.index)//6]
        choices = []
        for n in range(6):
            def choose(n=n): self.setCurrentIndex(page[0]*6+n); d.accept()
            b = button('',choose); box.addWidget(b); choices.append(b)
        def render():
            for n,b in enumerate(choices):
                i=page[0]*6+n; b.setVisible(i<len(self.items))
                if i<len(self.items): b.setText(self.items[i][0])
            previous.setEnabled(page[0]>0); following.setEnabled((page[0]+1)*6<len(self.items))
        def turn(delta): page[0]+=delta; render()
        previous=button('‹',lambda:turn(-1)); following=button('›',lambda:turn(1))
        box.addLayout(row(previous,following)); render(); d.open()


class MaterialSlider(QSlider):
    def paintEvent(self, _):
        p = QPainter(self); p.setRenderHint(QPainter.Antialiasing)
        left, right, y = 14, self.width()-14, self.height()/2
        x = left+(right-left)*(self.value()-self.minimum())/max(1,self.maximum()-self.minimum())
        p.setPen(QPen(QColor('#3e4d59'),8,Qt.SolidLine,Qt.RoundCap)); p.drawLine(QPointF(left,y),QPointF(right,y))
        p.setPen(QPen(QColor('#98cbff'),8,Qt.SolidLine,Qt.RoundCap)); p.drawLine(QPointF(left,y),QPointF(x,y))
        p.setPen(QPen(QColor('#ffffff'),2) if self.hasFocus() else Qt.NoPen)
        p.setBrush(QColor('#98cbff')); p.drawEllipse(QPointF(x,y),12,12)

    def mousePressEvent(self,event):
        if event.button() == Qt.LeftButton:
            self.setFocus(); self.setSliderDown(True); self.mouseMoveEvent(event)

    def mouseMoveEvent(self,event):
        if self.isSliderDown():
            fraction = max(0,min(1,(event.position().x()-14)/max(1,self.width()-28)))
            self.setValue(round(self.minimum()+fraction*(self.maximum()-self.minimum())))

    def mouseReleaseEvent(self,event):
        self.setSliderDown(False)


class Pad(QWidget):
    changed = Signal(float, float, bool)

    def __init__(self):
        super().__init__()
        self.x = self.y = 0
        self.held = False
        self.setMinimumSize(220, 220)
        self.setObjectName('transparent')

    def paintEvent(self, _):
        p = QPainter(self); p.setRenderHint(QPainter.Antialiasing)
        center = QPointF(self.width()/2, self.height()/2)
        p.fillRect(self.rect(),QColor('#192127'))
        radius = min(self.width(), self.height())*.40
        p.setPen(QPen(QColor('#3c5263'), 2)); p.setBrush(QColor('#1e2e39'))
        p.drawEllipse(center, radius, radius)
        p.drawLine(center+QPointF(-radius*.75, 0), center+QPointF(radius*.75, 0))
        p.drawLine(center+QPointF(0, -radius*.75), center+QPointF(0, radius*.75))
        p.setPen(Qt.NoPen); p.setBrush(QColor('#98cbff'))
        p.drawEllipse(center+QPointF(self.x*radius*.65, self.y*radius*.65), 32, 32)

    def move(self, event):
        radius = min(self.width(), self.height())*.4
        self.x = max(-1, min(1, (event.position().x()-self.width()/2)/radius))
        self.y = max(-1, min(1, (event.position().y()-self.height()/2)/radius))
        self.changed.emit(self.x, self.y, True); self.update()

    def mousePressEvent(self, event):
        if event.button() == Qt.LeftButton: self.held = True; self.move(event)

    def mouseMoveEvent(self, event):
        if self.held: self.move(event)

    def mouseReleaseEvent(self, _):
        self.held = False; self.x = self.y = 0
        self.changed.emit(0, 0, False); self.update()


class PoolMap(QWidget):
    def __init__(self, app):
        super().__init__(); self.app = app; self.setMinimumHeight(180)
        self.calibration_points = []; self.selected_point = 0

    def paintEvent(self, _):
        p = QPainter(self); p.setRenderHint(QPainter.Antialiasing)
        layout = self.app.layout_data
        p.fillRect(self.rect(),QColor('#192127'))
        width, height = layout['width'], layout['height']
        scale = min((self.width()-60)/width, (self.height()-60)/height)
        ox, oy = (self.width()-width*scale)/2, (self.height()-height*scale)/2
        p.setPen(QPen(QColor('#3f6374'), 2)); p.setBrush(QColor('#102b3e'))
        p.drawRoundedRect(QRectF(ox, oy, width*scale, height*scale), 16, 16)
        for anchor in layout['beacons']:
            x, y = ox+anchor['x']*scale, oy+anchor['y']*scale
            telemetry=self.app.reverse_telemetry if self.app.mode=='reverse_ble' else self.app.telemetry
            live = self.app.mode in ('ble','reverse_ble') and telemetry.beacon(anchor['id']) is not None
            p.setBrush(QColor('#98cbff' if live else '#52616d')); p.setPen(Qt.NoPen)
            p.drawEllipse(QPointF(x, y), 15, 15)
            p.setPen(QColor('#001d32' if live else '#ffffff'))
            p.drawText(QRectF(x-15, y-15, 30, 30), Qt.AlignCenter, str(anchor['id']))
        estimate = self.app.position
        if not estimate or not estimate.get('valid'):
            estimate=dict(self.app.last_map_position,held=True) if self.app.last_map_position else None
        if estimate and estimate.get('valid') and not self.calibration_points:
            p.setPen(Qt.NoPen); p.setBrush(QColor('#e6c46a' if estimate.get('held') else '#59dbc4'))
            p.drawEllipse(QPointF(ox+estimate['x']*scale, oy+estimate['y']*scale), 9, 9)
        for i,point in enumerate(self.calibration_points):
            x,y = ox+point['x']*scale, oy+point['y']*scale
            p.setPen(QPen(QColor('#59dbc4' if i==self.selected_point else '#e0e3e8'),2))
            p.setBrush(QColor('#102b3e')); p.drawEllipse(QPointF(x,y),12,12)
            p.drawText(QRectF(x-12,y-12,24,24),Qt.AlignCenter,str(i+1))


class Gamepad:
    """SDL handles Steam Input's virtual pad; raw joystick fallback remains usable."""
    def __init__(self, preferred=''):
        import pygame
        from pygame._sdl2 import controller
        self.pg, self.api = pygame, controller
        pygame.display.init(); pygame.joystick.init(); controller.init()
        self.device = None; self.mapped = False; self.last_scan = 0
        self.preferred = preferred; self.guid = ''
        self.name = 'No controller'

    def devices(self):
        result = []
        for i in range(self.pg.joystick.get_count()):
            try:
                joystick = self.pg.joystick.Joystick(i)
                result.append((i,joystick.get_name(),joystick.get_guid(),self.api.is_controller(i)))
            except self.pg.error: continue
        return result

    def select(self, guid):
        if self.device:
            try: self.device.quit()
            except self.pg.error: pass
        self.preferred = guid; self.device = None; self.last_scan = 0

    def sample(self):
        pg = self.pg
        pg.event.pump()
        # Drain events so hotplug traffic cannot fill SDL's queue.
        pg.event.get()
        if self.device:
            try:
                attached = self.device.attached() if self.mapped else self.device.get_init()
                if not attached: self.device = None
            except pg.error: self.device = None
        if time.monotonic()-self.last_scan > 1:
            self.last_scan = time.monotonic()
            devices = sorted(self.devices(),key=lambda d:(d[2] != self.preferred,not d[3],d[0]))
            # A mouse emulator can occupy joystick 0. Prefer Steam's mapped gamepad.
            if devices and self.device and devices[0][2] != self.guid and not self.mapped and devices[0][3]:
                self.device.quit(); self.device = None
            for i,name,guid,mapped in devices if not self.device else []:
                try:
                    self.mapped = mapped
                    self.device = self.api.Controller(i) if self.mapped else pg.joystick.Joystick(i)
                    self.name, self.guid = name, guid
                    break
                except pg.error: continue
        if not self.device:
            self.name = 'No controller'; return 0., 0., set(), False
        try:
            if self.mapped:
                x = self.device.get_axis(pg.CONTROLLER_AXIS_LEFTX)/32768
                y = self.device.get_axis(pg.CONTROLLER_AXIS_LEFTY)/32768
                mapping = {'a':pg.CONTROLLER_BUTTON_A, 'b':pg.CONTROLLER_BUTTON_B,
                    'x':pg.CONTROLLER_BUTTON_X, 'y':pg.CONTROLLER_BUTTON_Y,
                    'left':pg.CONTROLLER_BUTTON_DPAD_LEFT, 'right':pg.CONTROLLER_BUTTON_DPAD_RIGHT,
                    'up':pg.CONTROLLER_BUTTON_DPAD_UP, 'down':pg.CONTROLLER_BUTTON_DPAD_DOWN,
                    'lb':pg.CONTROLLER_BUTTON_LEFTSHOULDER, 'rb':pg.CONTROLLER_BUTTON_RIGHTSHOULDER}
                buttons = {name for name, key in mapping.items() if self.device.get_button(key)}
                if self.device.get_axis(pg.CONTROLLER_AXIS_TRIGGERLEFT)>16384: buttons.add('lt')
                if self.device.get_axis(pg.CONTROLLER_AXIS_TRIGGERRIGHT)>16384: buttons.add('rt')
            else:
                x = self.device.get_axis(0) if self.device.get_numaxes() else 0
                y = self.device.get_axis(1) if self.device.get_numaxes() > 1 else 0
                buttons = {name for name, i in [('a',0),('b',1),('x',2),('y',3),('lb',4),('rb',5)]
                           if i < self.device.get_numbuttons() and self.device.get_button(i)}
                hx, hy = self.device.get_hat(0) if self.device.get_numhats() else (0, 0)
                if hx: buttons.add('right' if hx > 0 else 'left')
                if hy: buttons.add('up' if hy > 0 else 'down')
            return x, y, buttons, True
        except pg.error:
            self.device = None; return 0., 0., set(), False


class Flapper(QWidget):
    def __init__(self, config_dir=None, preview=False):
        super().__init__()
        self.setWindowTitle('Flapper'); self.resize(1280, 800); self.setMinimumSize(1000, 680)
        self.config_dir = Path(config_dir or Path.home()/'.config/flapper')
        self.preview = preview
        self.prefs = self.load('native.json', {'ip':'192.168.8.172','port':4210})
        saved_layout = self.load('pool.json', None)
        self.layout_data = validate_layout(saved_layout) if saved_layout else resize_beacons(DEFAULT_LAYOUT, 5)
        if not saved_layout or 'position_model' not in saved_layout: self.layout_data['position_model']='relative'
        self.telemetry = Telemetry(); self.tracker = PositionTracker(); self.position = None
        self.intent = DriveIntent(); self.connected = False; self.mode = 'manual'
        self.touch = (0., 0., False); self.swim_held = False; self.previous = set()
        self.page = 0; self.beacon_page = 0; self.video_busy = False; self.active = True
        self.last_radio_request=0; self.link_error=''; self.last_map_position=None
        self.updating = False; self.calibrating = False; self.last_move = 0; self.last_frame = 0
        self.camera_retry_at = 0; self.camera_failures = 0; self.camera_generation = 0
        self.last_boot_id = None
        self.closing = threading.Event()
        self.overlays = []; self.adjust_repeat = {}
        self.events = Events(); self.events.robot.connect(self.on_robot); self.events.result.connect(self.on_result)
        self.events.progress.connect(self.message)
        self.pool = ThreadPoolExecutor(max_workers=3)
        self.link = RobotLink(self.events.robot.emit)
        self.gamepad = None
        if not preview:
            try: self.gamepad = Gamepad(self.prefs.get('controller_guid',''))
            except Exception as exc: self.input_error = str(exc)
        self.beacon_addresses = self.prefs.get('beacons', {})
        self.reverse_telemetry=Telemetry(); self.reverse_busy=False; self.reverse_at=0; self.reverse_generation=0; self.reverse_errors={}
        self.reverse_target=0; self.reverse_token=0; self.reverse_sequence=0
        self.build()
        self.power_timer=QTimer(self); self.power_timer.setSingleShot(True); self.power_timer.timeout.connect(self.send_auto_power)
        self.strength.valueChanged.connect(lambda _:self.power_timer.start(200))
        self.frequency.valueChanged.connect(lambda _:self.power_timer.start(200))
        self.timer = QTimer(self); self.timer.timeout.connect(self.tick); self.timer.start(33)
        QApplication.instance().applicationStateChanged.connect(self.app_state)
        self.setStyleSheet(STYLE)
        if not preview: QTimer.singleShot(200, self.connect_robot)

    def load(self, name, fallback):
        try: return json.loads((self.config_dir/name).read_text(encoding='utf-8'))
        except (OSError, ValueError): return fallback

    def save(self):
        self.prefs.update(ip=self.ip.text().strip(), port=self.port.value(), beacons=self.beacon_addresses,
                          strength=self.strength.value(),frequency=self.frequency.value()/10)
        write_json(self.config_dir/'native.json', self.prefs)

    def task(self, function, callback):
        future = self.pool.submit(function)
        def done(f):
            try: result, error = f.result(), ''
            except Exception as exc: result, error = None, str(exc) or 'No reply'
            self.events.result.emit(callback, result, error)
        future.add_done_callback(done)

    def on_result(self, callback, result, error):
        if self.closing.is_set(): return
        callback(result, error)

    def build(self):
        root = QVBoxLayout(self); root.setContentsMargins(28, 20, 28, 18); root.setSpacing(16)
        self.connection = label('Offline', 'muted')
        self.stop_button = button('B  Stop', self.stop, 'stop'); self.stop_button.setMinimumWidth(150)
        header = row(label('Flapper', 'title')); header.addStretch(); header.addWidget(self.connection); header.addSpacing(20); header.addWidget(self.stop_button)
        root.addLayout(header)
        self.nav = []
        navigation = QHBoxLayout(); navigation.setSpacing(12)
        for i, text in enumerate(['Drive', 'Beacons', 'Settings']):
            b = button(text, lambda i=i: self.set_page(i)); b.setCheckable(True)
            navigation.addWidget(b); self.nav.append(b)
        root.addLayout(navigation)
        self.pages = QStackedWidget(); root.addWidget(self.pages, 1)
        self.build_drive(); self.build_beacons(); self.build_settings()
        self.notice = label('', 'notice'); self.notice.setMinimumHeight(24); self.notice.setWordWrap(True)
        self.input_hint = label('D-pad Navigate    A Select    B Stop / Back', 'muted')
        footer = row(self.notice); footer.addStretch(); footer.addWidget(self.input_hint); root.addLayout(footer)
        self.set_page(0, initial=True)

    def build_drive(self):
        page = QWidget(); layout = QVBoxLayout(page); layout.setContentsMargins(0, 0, 0, 0); layout.setSpacing(16)
        modes = QHBoxLayout(); self.mode_buttons = {}
        self.mode_group=QButtonGroup(self); self.mode_group.setExclusive(True)
        for name, command in [('Manual','manual'),('AprilTag','tag'),('Yellow','yellow'),('BLE','ble'),('Reverse BLE','reverse_ble')]:
            b = button(name, lambda c=command: self.set_mode(c)); b.setCheckable(True)
            self.mode_group.addButton(b)
            self.mode_buttons[command] = b; modes.addWidget(b)
        layout.addLayout(modes)
        content = QHBoxLayout(); content.setSpacing(16)
        controls, box = card(); controls.setMaximumWidth(390)
        self.strength_value = label('Strength', 'heading'); box.addWidget(self.strength_value)
        self.strength = MaterialSlider(Qt.Horizontal); self.strength.setRange(0, 100); self.strength.setSingleStep(5); self.strength.setValue(int(self.prefs.get('strength',45)))
        self.strength.valueChanged.connect(lambda n: self.strength_value.setText(f'Strength {n}%')); box.addWidget(self.strength)
        self.strength_value.setText(f'Strength {self.strength.value()}%')
        box.addLayout(row(button('X  −',lambda:self.adjust_tuning('x')),button('Y  +',lambda:self.adjust_tuning('y'))))
        self.frequency_value = label('Frequency', 'heading'); box.addWidget(self.frequency_value)
        self.frequency = MaterialSlider(Qt.Horizontal); self.frequency.setRange(2,200); self.frequency.setValue(round(float(self.prefs.get('frequency',2.5))*10))
        self.frequency.valueChanged.connect(lambda n:self.frequency_value.setText(f'Frequency {n/10:.1f} Hz'))
        self.frequency_value.setText(f'Frequency {self.frequency.value()/10:.1f} Hz'); box.addWidget(self.frequency)
        box.addLayout(row(button('LT  −',lambda:self.adjust_tuning('lt')),button('RT  +',lambda:self.adjust_tuning('rt'))))
        box.addStretch()
        self.swim = button('A  Swim', role='primary'); self.swim.setMinimumHeight(70)
        self.swim.pressed.connect(lambda: self.hold(True)); self.swim.released.connect(lambda: self.hold(False)); box.addWidget(self.swim)
        self.target = InlineChoice(self); self.fill_targets()
        self.go = button('Swim to beacon', self.go_beacon, 'primary')
        box.addWidget(self.target); box.addWidget(self.go)
        self.state_label = label('Motion —', 'heading'); box.addWidget(self.state_label)
        self.drive_control_widgets=controls.findChildren(QWidget)
        content.addWidget(controls, 2)
        visual, box = card(); self.visual = QStackedWidget()
        self.steering_modes = {}
        steering_row = QHBoxLayout(); self.steering_label=label('Steering','muted'); steering_row.addWidget(self.steering_label)
        for title,command in [('Timing','time'),('Strength','amp')]:
            b = button(title,lambda c=command:self.set_steering_mode(c)); b.setCheckable(True)
            self.steering_modes[command]=b; steering_row.addWidget(b)
        box.addLayout(steering_row)
        self.power_mode=self.prefs.get('power_mode','strength')
        if self.power_mode not in ('strength','frequency'): self.power_mode='strength'
        self.power_modes={}; power_row=QHBoxLayout(); self.power_label=label('Power','muted'); power_row.addWidget(self.power_label)
        for title,mode in [('Strength','strength'),('Frequency','frequency')]:
            b=button(title,lambda m=mode:self.set_power_mode(m)); b.setCheckable(True); b.setChecked(mode==self.power_mode)
            self.power_modes[mode]=b; power_row.addWidget(b)
        box.addLayout(power_row)
        self.camera_settings_button=button('Camera',self.camera_dialog)
        self.detection_button=button('Detection',self.detection_dialog)
        box.addLayout(row(self.camera_settings_button,self.detection_button))
        self.pad = Pad(); self.pad.changed.connect(self.pad_changed); self.visual.addWidget(self.pad)
        self.camera = label('Camera'); self.camera.setAlignment(Qt.AlignCenter); self.camera.setMinimumSize(300, 220); self.visual.addWidget(self.camera)
        self.drive_map = PoolMap(self); self.visual.addWidget(self.drive_map)
        box.addWidget(self.visual, 1); content.addWidget(visual, 3)
        self.vision_info=label('','muted'); self.vision_info.setWordWrap(True); box.addWidget(self.vision_info)
        self.drive_position_label=label('','muted'); self.drive_position_label.setWordWrap(True); box.addWidget(self.drive_position_label)
        layout.addLayout(content, 1); self.pages.addWidget(page)
        self.show_mode()

    def build_beacons(self):
        page = QWidget(); body = QHBoxLayout(page); body.setContentsMargins(0, 0, 0, 0); body.setSpacing(16)
        signals, box = card()
        self.visibility = label('0 / 5 visible', 'heading'); self.scan_button = button('Scan', lambda: self.set_mode('ble'))
        box.addLayout(row(self.visibility, self.scan_button))
        self.beacon_rows = []
        for _ in range(6):
            group = QWidget(); group.setObjectName('transparent'); line = QHBoxLayout(group); line.setContentsMargins(0, 0, 0, 0)
            name = button('1'); name.setFixedWidth(74); name.setStyleSheet('padding: 5px; min-height: 26px;')
            name.clicked.connect(lambda _=False,b=name:self.beacon_dialog(int(b.text())))
            signal = QProgressBar(); signal.setRange(0, 100); signal.setTextVisible(False)
            value = label('—', 'muted'); value.setMinimumWidth(100); value.setAlignment(Qt.AlignRight | Qt.AlignVCenter)
            dot=QFrame(); dot.setObjectName('rssiDot'); dot.setFixedSize(12,12)
            line.addWidget(name); line.addWidget(signal, 1); line.addWidget(dot); line.addWidget(value)
            box.addWidget(group); self.beacon_rows.append((group, name, signal, value))
        box.addStretch()
        self.previous_page = button('‹', lambda: self.change_beacon_page(-1)); self.next_page = button('›', lambda: self.change_beacon_page(1))
        self.pager = label('1 / 1', 'muted'); box.addLayout(row(self.previous_page, self.pager, self.next_page))
        body.addWidget(signals, 1)
        map_card, box = card(); box.addLayout(row(label('Pool', 'heading'), button('Edit', self.pool_dialog),
                                               button('Positioning',self.positioning_dialog)))
        self.pool_map = PoolMap(self); box.addWidget(self.pool_map, 1)
        self.position_label = label('RSSI position —', 'muted'); self.position_label.setWordWrap(True); box.addWidget(self.position_label)
        self.count = number(len(self.layout_data['beacons']), 1, 16); self.count.valueChanged.connect(self.change_count)
        box.addLayout(row(label('Beacons'), self.count))
        self.power_button = button('Power +9 dBm',self.boost_beacons)
        box.addLayout(row(button('Find',self.find_beacons),self.power_button)); body.addWidget(map_card, 1)
        self.pages.addWidget(page); self.render_beacons()

    def build_settings(self):
        page = QWidget(); body = QHBoxLayout(page); body.setContentsMargins(0, 0, 0, 0); body.setSpacing(16)
        left, box = card(); box.addWidget(label('Fish', 'heading'))
        self.ip = QLineEdit(self.prefs['ip']); self.ip.setPlaceholderText('IP address')
        self.port = number(self.prefs.get('port', 4210), 1024, 65535)
        box.addLayout(row(self.ip, self.port)); box.addLayout(row(button('Connect', self.connect_robot, 'primary'), button('Find', self.find_fish)))
        self.poll = number(10, 1, 3600); box.addLayout(row(label('Wake interval · s'), self.poll))
        box.addLayout(row(button('Sleep', self.sleep_fish), button('Wake', self.wake_fish)))
        box.addStretch(); box.addWidget(button('Controller', self.input_dialog))
        self.logs_button=button('Save fish logs',self.save_fish_logs)
        box.addLayout(row(button('Advanced', self.advanced_dialog),self.logs_button))
        body.addWidget(left, 1)
        right, box = card(); box.addWidget(label('Steering', 'heading'))
        self.trim_label = label('Trim 0'); self.trim = MaterialSlider(Qt.Horizontal); self.trim.setRange(-50,50)
        self.trim.valueChanged.connect(lambda n: self.trim_label.setText(f'Trim {n:+d}'))
        box.addWidget(self.trim_label); box.addWidget(self.trim)
        self.reverse = QCheckBox('Reverse left / right'); box.addWidget(self.reverse)
        box.addWidget(button('Save steering', self.save_steering, 'primary')); box.addStretch()
        self.update_button = button('Update app', self.update_app)
        box.addLayout(row(button('Check for updates',self.updates_dialog),self.update_button))
        box.addWidget(button('Update fish firmware',lambda:self.firmware_update()))
        box.addWidget(button('Update beacons',self.beacon_updates_dialog))
        box.addWidget(button('Exit', self.close)); body.addWidget(right, 1); self.pages.addWidget(page)

    def fill_targets(self):
        if not hasattr(self, 'target'): return
        self.target.clear()
        for a in self.layout_data['beacons']: self.target.addItem(f"Beacon {a['id']}", a['id'])

    def show_mode(self):
        for command, b in self.mode_buttons.items(): b.setChecked(command == self.mode)
        for widget in self.drive_control_widgets: widget.setVisible(True)
        manual = self.mode == 'manual'
        self.swim.setVisible(manual); self.target.setVisible(self.mode in ('ble','reverse_ble')); self.go.setVisible(self.mode in ('ble','reverse_ble'))
        self.visual.setCurrentIndex(0 if manual else 2 if self.mode in ('ble','reverse_ble') else 1)
        for b in self.steering_modes.values(): b.setVisible(manual)
        self.steering_label.setVisible(manual)
        self.power_label.setVisible(manual)
        for b in self.power_modes.values(): b.setVisible(manual)
        camera=self.mode in ('tag','yellow')
        self.camera_settings_button.setVisible(camera); self.detection_button.setVisible(camera); self.vision_info.setVisible(camera)
        self.drive_position_label.setVisible(self.mode in ('ble','reverse_ble'))

    def set_page(self, page, initial=False):
        if not initial:
            for panel in list(reversed(self.overlays)): panel.reject()
        if not initial and self.intent.was_driving: self.stop()
        self.intent.reset(); self.swim_held = False; self.page = page; self.pages.setCurrentIndex(page)
        for i, b in enumerate(self.nav): b.setChecked(i == page)
        if page == 0: self.swim.setFocus() if self.mode == 'manual' else self.mode_buttons[self.mode].setFocus()
        else: self.nav[page].setFocus()

    def message(self, text):
        self.notice.setText(text[:400]); self.notice.setToolTip(text)
        self.input_hint.setVisible(len(text)<65)

    def connect_robot(self):
        try: ip = robot_address(self.ip.text().strip())
        except ValueError: self.message('Enter a valid fish IP'); return
        if self.link.endpoint and self.link.endpoint != (ip, self.port.value()) and self.connected:
            self.message('Stop the current fish before changing its address')
            self.stop(); self.connected = False; return
        self.save(); self.connected = False; self.intent.reset(); self.telemetry.display_readings.clear(); self.link.connect(ip, self.port.value())
        self.message('Connecting…')

    def on_robot(self, kind, reply, error):
        if error:
            if kind=='reverse-sample': return
            if kind.startswith('reverse-select:'): self.reverse_token=0; self.reverse_target=0
            if kind == 'update-stop': self.updating = False; self.update_button.setEnabled(True)
            if kind.startswith('mode:'): self.mode = self.telemetry.fields.get('control','manual'); self.show_mode()
            if kind == 'drive' or (kind in ('status','connect') and time.monotonic()-self.telemetry.received>=2.5):
                self.connected = False; self.intent.reset()
            if kind != 'status': self.link_error=error; self.message(error)
            return
        if kind in ('status', 'connect'):
            if self.link_error and self.notice.text()==self.link_error: self.message('')
            self.link_error=''
            self.connected = True; self.telemetry.update(reply)
            for mode,b in self.steering_modes.items(): b.setChecked(mode==self.telemetry.fields.get('mode','time'))
            new_mode=self.telemetry.fields.get('control', 'manual')
            if new_mode!=self.mode: self.reset_reverse()
            self.mode = new_mode; self.show_mode()
            self.state_label.setText(self.telemetry.motion())
            if self.mode!='reverse_ble': self.position = self.tracker.update(self.layout_data, self.telemetry.readings)
            f=self.telemetry.fields
            if f.get('ps') in ('1','2') and time.monotonic()-self.last_radio_request>5:
                self.last_radio_request=time.monotonic()
                self.link.command('ps 0','radio-awake',transition=False)
            self.vision_info.setText((f"Tags: {f.get('tags','none')} · {f.get('det','—')}" if self.mode=='tag'
                                     else f"Area {f.get('area','—')} · {f.get('fps','—')} fps"))
            if kind == 'connect':
                self.message(''); self.trim.setValue(int(self.telemetry.fields.get('trim',0)))
                self.reverse.setChecked(self.telemetry.fields.get('reverse') == '1')
                self.poll.setValue(int(self.telemetry.fields.get('poll',10)))
            boot=f.get('boot_id')
            if boot and self.last_boot_id and boot!=self.last_boot_id: self.message('Fish restarted: '+f.get('reset','unknown'))
            if boot: self.last_boot_id=boot
        elif kind.startswith('mode:'):
            self.mode = kind.split(':')[1]; self.intent.reset(); self.show_mode(); self.message('')
            self.camera.clear(); self.camera.setText('Camera')
        elif kind.startswith('reverse-select:'):
            fields=dict(p.split('=',1) for p in reply.split() if '=' in p)
            token=fields.get('token','')
            if self.mode=='reverse_ble' and fields.get('target')==str(self.reverse_target) and token.isdigit() and 0<int(token)<2**32:
                self.reverse_token=int(token); self.reverse_at=0; self.message('')
            else: self.reverse_token=0; self.message('Fish did not confirm reverse homing')
        elif kind in ('stop','drive','reverse-sample','radio-awake'): pass
        elif kind == 'update-stop': self.perform_update()
        else: self.message(reply.removeprefix('ok '))

    def set_mode(self, mode):
        if not self.connected or self.updating: self.show_mode(); self.message('Connect the fish first'); return
        if mode=='reverse_ble' and self.telemetry.fields.get('reverse_ble')!='1':
            self.show_mode(); self.message('Update fish firmware for Reverse BLE'); return
        for panel in list(reversed(self.overlays)): panel.reject()
        self.reset_reverse()
        self.camera_generation+=1; self.camera_retry_at=0; self.camera_failures=0
        self.intent.reset(); self.swim_held = False; self.mode = mode; self.show_mode()
        command=f'{mode} {self.strength.value()} {self.frequency.value()/10:.1f}' if mode in ('tag','yellow','ble') or (mode=='reverse_ble' and self.telemetry.fields.get('reverse_homing')=='1') else mode
        self.link.command(command, 'mode:'+mode)

    def send_auto_power(self):
        if self.connected and not self.updating and (self.mode in ('tag','yellow','ble') or (self.mode=='reverse_ble' and self.telemetry.fields.get('reverse_homing')=='1')):
            self.link.command(f'autopower {self.strength.value()} {self.frequency.value()/10:.1f}','power',transition=False)

    def stop(self):
        for panel in list(reversed(self.overlays)): panel.reject()
        self.camera_generation+=1
        self.reset_reverse()
        self.intent.reset(); self.swim_held = False; self.touch = (0.,0.,False)
        self.link.command('standby', 'stop'); self.mode = 'manual'; self.show_mode()

    def hold(self, held):
        self.swim_held = held

    def pad_changed(self, x, y, held):
        self.touch = x, y, held

    def go_beacon(self):
        if not self.connected or self.updating: return
        identity=self.target.currentData()
        if self.mode=='reverse_ble':
            if self.telemetry.fields.get('reverse_homing')!='1': self.message('Update fish firmware for reverse homing'); return
            if self.reverse_telemetry.beacon(identity) is None: self.message('Wait for a fresh reading from this beacon'); return
            self.reverse_generation+=1; self.reverse_token=0; self.reverse_sequence=0; self.reverse_target=identity
            self.link.command(f'reverse_beacon {identity} {self.strength.value()} {self.frequency.value()/10:.1f}',f'reverse-select:{identity}')
        elif self.mode=='ble': self.link.command(f'beacon {identity}')

    def reset_reverse(self):
        self.reverse_generation+=1; self.reverse_telemetry=Telemetry(); self.reverse_errors={}
        self.reverse_target=0; self.reverse_token=0; self.reverse_sequence=0
        self.tracker=PositionTracker(); self.position=None

    def poll_reverse(self):
        generation=self.reverse_generation; fish_mac=self.telemetry.fields.get('fish_mac','')
        addresses={str(a['id']):dict(self.beacon_addresses.get(str(a['id']),{})) for a in self.layout_data['beacons']}
        self.reverse_busy=True; self.reverse_at=time.monotonic()
        def done(result,error):
            self.reverse_busy=False
            if generation!=self.reverse_generation or self.mode!='reverse_ble' or self.calibrating: return
            if error:
                self.position=self.tracker.update(reverse_layout(self.layout_data),{})
                return
            readings,self.reverse_errors=result
            if self.reverse_token and self.reverse_target in readings and self.active and self.connected and not self.updating and time.monotonic()-self.telemetry.received<2.5:
                token,target=self.reverse_token,self.reverse_target
                self.reverse_sequence=(self.reverse_sequence+1)%(2**32) or 1
                sequence=self.reverse_sequence; reading=readings[target]; received=time.monotonic()
                self.link.measurement(lambda:homing_sample(token,target,sequence,reading,received))
            text='state=reverse_ble control=ble beacons='+','.join(f'{i}:{r}:{age}' for i,(r,age) in readings.items())
            self.reverse_telemetry.update(text)
            layout=reverse_layout(self.layout_data)
            self.position=self.tracker.update(layout,readings)
            if len(layout['beacons'])<3: self.position={'valid':False,'reason':'Calibrate Reverse BLE · need 3 calibrated beacons'}
            if self.reverse_errors and not readings and not self.position.get('valid'):
                identity=next(iter(self.reverse_errors)); self.position={'valid':False,'reason':f'Beacon {identity}: {self.reverse_errors[identity]}'}
        self.task(lambda:reverse_readings(addresses,fish_mac),done)

    def tick(self):
        now = time.monotonic()
        online = self.connected and now-self.telemetry.received < 2.5
        if self.mode not in ('ble','reverse_ble'): self.position = None
        elif self.position and self.position.get('valid') and (not online or now-self.position.get('observed_at',now)>2.5):
            self.position=dict(self.position,held=True)
        if self.link.endpoint and self.mode=='reverse_ble' and not self.reverse_busy and not self.calibrating and now-self.reverse_at>=(.4 if self.reverse_target else 1):
            self.poll_reverse()
        self.connection.setText('Online' if online else 'Reconnecting…' if self.link.endpoint else 'Offline')
        self.state_label.setText(self.telemetry.motion() if online else 'Motion —')
        x, y, buttons, attached = self.gamepad.sample() if self.gamepad else (0.,0.,set(),False)
        presses = buttons-self.previous; self.previous = buttons
        dialog = self.overlays[-1] if self.overlays else None
        if self.active:
            if 'b' in presses:
                if dialog: dialog.reject()
                self.stop()
            for direction in ('left','right','up','down'):
                if direction in presses: self.navigate(direction)
            if 'lb' in presses and not dialog: self.set_page((self.page+1)%3)
            if 'rb' in presses and not dialog and self.page == 0:
                modes = ['manual','tag','yellow','ble','reverse_ble']; self.set_mode(modes[(modes.index(self.mode)+1)%len(modes)])
            if 'a' in presses and QApplication.focusWidget() is not self.swim:
                focus = QApplication.focusWidget()
                if isinstance(focus, QPushButton): focus.click()
                elif isinstance(focus, QCheckBox): focus.toggle()
            for key in ('x','y','lt','rt'):
                if key not in buttons: self.adjust_repeat.pop(key,None)
                elif not self.overlays and self.page==0 and not self.updating:
                    if key in presses:
                        self.adjust_tuning(key); self.adjust_repeat[key]=now+.4
                    elif now>=self.adjust_repeat.get(key,float('inf')):
                        self.adjust_tuning(key); self.adjust_repeat[key]=now+.12
        gp_swim = 'a' in buttons and QApplication.focusWidget() is self.swim and attached
        if self.touch[2]: x,y = self.touch[:2]
        if not self.touch[2]: self.pad.x, self.pad.y = x,y; self.pad.update()
        allowed = online and self.active and not dialog and not self.overlays and self.page == 0 and self.mode == 'manual' and not self.updating and not self.calibrating
        command = self.intent.sample(x,y,gp_swim or self.swim_held,allowed,self.strength.value(),self.frequency.value()/10,self.power_mode)
        if command and (command == 'standby' or now-self.last_move > .12):
            self.link.movement(command); self.last_move = now
        if self.position and self.position.get('valid'): self.last_map_position=dict(self.position)
        self.render_beacons(); self.pool_map.update(); self.drive_map.update()
        if self.position and self.position.get('valid') and self.mode in ('ble','reverse_ble'):
            position_text=f"{'Relative RSSI' if self.position.get('relative') else 'RSSI estimate'} · X {self.position['x']:.2f} · Y {self.position['y']:.2f} m"
        elif not online: position_text='Position unavailable · Fish offline'
        elif self.mode not in ('ble','reverse_ble'): position_text='Position unavailable · Scan off'
        else: position_text=(self.position or {}).get('reason','Collecting samples')
        self.position_label.setText(position_text)
        self.drive_position_label.setText(position_text)
        if self.link.endpoint and self.mode in ('tag','yellow') and self.page == 0 and not self.video_busy and now>=self.camera_retry_at:
            self.video_busy = True; self.last_frame = now; ip = self.link.endpoint[0]; mode = self.mode; generation=self.camera_generation
            def capture():
                with urlopen('http://'+ip+'/capture', timeout=6) as response:
                    if int(response.headers.get('X-Frame-Age-Ms','0'))>2500: raise ValueError('Stale camera frame')
                    return response.read(2_000_000)
            def frame(data,error):
                self.video_busy = False
                if generation!=self.camera_generation or mode!=self.mode or ip!=self.link.endpoint[0]: return
                if error:
                    self.camera_failures+=1; self.camera_retry_at=time.monotonic()+min(4,.5*2**min(3,self.camera_failures-1))
                    self.camera.setText('Camera reconnecting…'); return
                pixmap = QPixmap()
                self.camera_retry_at=time.monotonic()+.35
                if pixmap.loadFromData(data):
                    self.camera_failures=0; self.camera.setPixmap(pixmap.scaled(self.camera.size(), Qt.KeepAspectRatio, Qt.SmoothTransformation))
                else: self.camera.setText('Invalid camera frame')
            self.task(capture,frame)

    def set_steering_mode(self,mode):
        if not self.connected or self.updating: self.message('Connect the fish first'); return
        self.stop(); self.link.command('mode '+mode,transition=False); self.link.command('save',transition=False)
        for key,b in self.steering_modes.items(): b.setChecked(key==mode)

    def set_power_mode(self,mode):
        if self.updating or mode not in self.power_modes: return
        if self.intent.was_driving: self.stop()
        self.intent.reset(); self.swim_held=False; self.touch=(0.,0.,False)
        self.power_mode=mode; self.prefs['power_mode']=mode; self.save()
        for key,b in self.power_modes.items(): b.setChecked(key==mode)

    def app_state(self, state):
        self.active = state == Qt.ApplicationActive
        if not self.active:
            if self.intent.was_driving or self.reverse_target: self.stop()
            self.intent.reset(); self.swim_held = False; self.touch = (0.,0.,False)

    def navigate(self, direction):
        focus = QApplication.focusWidget()
        if not self.overlays and direction in ('left','right'):
            for controls in (self.nav,list(self.mode_buttons.values())):
                if focus in controls:
                    index=max(0,min(len(controls)-1,controls.index(focus)+(1 if direction=='right' else -1)))
                    controls[index].setFocus(); return
        # Horizontal D-pad adjusts focused values; vertical D-pad moves focus.
        if direction in ('left','right') and isinstance(focus, (QSlider,QSpinBox,QDoubleSpinBox)):
            key = Qt.Key_Left if direction == 'left' else Qt.Key_Right
            if isinstance(focus,(QSpinBox,QDoubleSpinBox)): key = Qt.Key_Down if direction == 'left' else Qt.Key_Up
            QApplication.sendEvent(focus, QKeyEvent(QKeyEvent.KeyPress,key,Qt.NoModifier)); return
        scope = self.overlays[-1] if self.overlays else self
        candidates = [w for w in scope.findChildren(QWidget) if w.isVisible() and w.isEnabled()
                      and w.focusPolicy() & Qt.TabFocus
                      and not (isinstance(w,QLineEdit) and isinstance(w.parent(),(QSpinBox,QDoubleSpinBox)))]
        # Spinbox internal line edits should not create duplicate focus stops.
        if not focus or not candidates:
            if candidates: candidates[0].setFocus()
            return
        center = focus.mapToGlobal(focus.rect().center())
        dx,dy = {'left':(-1,0),'right':(1,0),'up':(0,-1),'down':(0,1)}[direction]
        ranked = []
        for w in candidates:
            if w is focus: continue
            point = w.mapToGlobal(w.rect().center()); x,y = point.x()-center.x(),point.y()-center.y()
            forward, side = x*dx+y*dy, abs(x*dy-y*dx)
            if forward > 3: ranked.append((forward+side*3,w))
        if ranked: min(ranked,key=lambda item:item[0])[1].setFocus()

    def keyPressEvent(self,event):
        mapping = {Qt.Key_Left:'left',Qt.Key_Right:'right',Qt.Key_Up:'up',Qt.Key_Down:'down'}
        if event.key() in mapping: self.navigate(mapping[event.key()]); event.accept()
        elif event.key() == Qt.Key_Escape: self.stop(); event.accept()
        else: super().keyPressEvent(event)

    def focusNextPrevChild(self,forward):
        if not self.overlays: return super().focusNextPrevChild(forward)
        controls = [w for w in self.overlays[-1].findChildren(QWidget)
                    if w.isVisible() and w.isEnabled() and w.focusPolicy() & Qt.TabFocus
                    and not (isinstance(w,QLineEdit) and isinstance(w.parent(),(QSpinBox,QDoubleSpinBox)))]
        if not controls: return False
        focus = QApplication.focusWidget()
        index = controls.index(focus) if focus in controls else -1
        controls[(index+(1 if forward else -1))%len(controls)].setFocus()
        return True

    def render_beacons(self):
        anchors = self.layout_data['beacons']; total = len(anchors)
        telemetry=self.reverse_telemetry if self.mode=='reverse_ble' else self.telemetry
        scanning=self.mode in ('ble','reverse_ble')
        count = sum(telemetry.beacon(a['id']) is not None for a in anchors)
        self.visibility.setText(f'{count} / {total} '+('hear fish' if self.mode=='reverse_ble' else 'visible') if scanning else 'Scan off')
        self.scan_button.setEnabled(not scanning)
        for index,(group,name,bar,value) in enumerate(self.beacon_rows):
            n = self.beacon_page*6+index; group.setVisible(n < total)
            if n >= total: continue
            identity = anchors[n]['id']; name.setText(str(identity))
            displayed = telemetry.beacon_display(identity) if scanning else None
            rssi,stale = displayed if displayed else (None,False)
            bar.setValue(round(max(0,min(100,(rssi+100)*100/70))) if rssi is not None else 0)
            bar.setEnabled(not stale)
            value.setText(f'{rssi:.0f} dBm' if rssi is not None else '—')
            dot=group.findChild(QFrame,'rssiDot')
            state='off' if not scanning else 'lost' if rssi is None else 'held' if stale else 'fresh'
            color={'fresh':'#81c995','held':'#fdd663','lost':'#f28b82','off':'#687783'}[state]
            dot.setStyleSheet(f'background: {color}; border-radius: 6px;')
            dot.setAccessibleName({'fresh':'Fresh signal','held':'Last received signal','lost':'Signal lost','off':'Scan off'}[state])
        pages = math.ceil(total/6)
        self.pager.setText(f'{self.beacon_page+1} / {pages}')
        for w in (self.pager,self.previous_page,self.next_page): w.setVisible(pages > 1)
        self.previous_page.setEnabled(self.beacon_page > 0); self.next_page.setEnabled(self.beacon_page+1 < pages)

    def change_beacon_page(self,delta):
        self.beacon_page = max(0,min(math.ceil(len(self.layout_data['beacons'])/6)-1,self.beacon_page+delta)); self.render_beacons()

    def change_count(self,count):
        self.layout_data = resize_beacons(self.layout_data,count); self.beacon_page = 0
        self.save_layout(); self.fill_targets(); self.render_beacons()

    def save_layout(self):
        self.layout_data = validate_layout(self.layout_data); write_json(self.config_dir/'pool.json',self.layout_data)
        self.tracker = PositionTracker(); self.position = None

    def dialog(self,title):
        d = InlinePanel(self,title)
        return d,d.content

    def resizeEvent(self,event):
        super().resizeEvent(event)
        for panel in self.overlays: panel.setGeometry(self.rect())

    def adjust_tuning(self,key):
        slider,delta = {'x':(self.strength,-5),'y':(self.strength,5),
                        'lt':(self.frequency,-1),'rt':(self.frequency,1)}[key]
        slider.setValue(slider.value()+delta)

    def positioning_dialog(self):
        d,box=self.dialog('Positioning')
        choice=InlineChoice(self); choice.setObjectName('positionModel')
        choice.addItem('Relative RSSI', 'relative'); choice.addItem('Calibrated · Advanced', 'calibrated')
        choice.setCurrentIndex(choice.findData(self.layout_data.get('position_model','relative')))
        box.addWidget(choice)
        info=label('Uses signal ratios · identical radios · approximate X/Y','muted'); info.setWordWrap(True); box.addWidget(info)
        calibrate=button('Calibrate pool',lambda:(d.accept(),self.pool_calibration_dialog()))
        box.addWidget(calibrate)
        def selected():
            self.layout_data['position_model']=choice.currentData(); self.save_layout()
            self.tracker=PositionTracker(); self.position=None
            advanced=choice.currentData()=='calibrated'
            calibrate.setVisible(advanced); info.setVisible(not advanced)
        choice.currentIndexChanged.connect(selected)
        calibrate.setVisible(choice.currentData()=='calibrated'); info.setVisible(choice.currentData()!='calibrated')
        d.open()

    def pool_dialog(self):
        d,box = self.dialog('Pool')
        width = number(self.layout_data['width'],.1,1000,2); height = number(self.layout_data['height'],.1,1000,2)
        box.addLayout(row(label('Width · m'),width)); box.addLayout(row(label('Length · m'),height))
        fish_z = number(self.layout_data.get('fish_z',0),0,1000,2); fish_z.setObjectName('fishHeight')
        box.addLayout(row(label('Fish antenna height · m'),fish_z))
        box.addWidget(label('Measure all heights from the same zero level.','muted'))
        error = label('','notice'); box.addWidget(error)
        def save():
            data = dict(self.layout_data,width=width.value(),height=height.value(),fish_z=fish_z.value())
            try: self.layout_data = validate_layout(data); self.save_layout(); d.accept()
            except ValueError: error.setText('Move out-of-bounds beacons before resizing.')
        box.addWidget(button('Save',save,'primary')); d.open()

    def beacon_dialog(self,identity):
        anchor = next(a for a in self.layout_data['beacons'] if a['id'] == identity)
        d,box = self.dialog(f'Beacon {identity}')
        x = number(anchor['x'],0,self.layout_data['width'],2); y = number(anchor['y'],0,self.layout_data['height'],2)
        box.addLayout(row(label('X · m'),x,label('Y · m'),y))
        z = number(anchor.get('z',0),0,1000,2); z.setObjectName('beaconHeight')
        box.addLayout(row(label('Z · antenna height · m'),z))
        relative = label('','muted'); box.addWidget(relative)
        def relative_height():
            offset=z.value()-self.layout_data.get('fish_z',0)
            relative.setText(f'{abs(offset):.2f} m '+('above' if offset>=0 else 'below')+' fish plane')
        z.valueChanged.connect(relative_height); relative_height()
        status = label('','notice')
        def save():
            current = next(a for a in self.layout_data['beacons'] if a['id'] == identity)
            current.update(x=x.value(),y=y.value(),z=z.value()); self.save_layout(); status.setText('Saved')
        box.addLayout(row(button('Save position',save),button('Calibrate',lambda:self.calibration_dialog(identity))))
        ip = self.beacon_addresses.get(str(identity),{}).get('ip','')
        box.addWidget(label(ip or 'Find beacons on Wi-Fi first','muted'))
        controls = QHBoxLayout(); buttons = []; cancel = threading.Event()
        d.finished.connect(lambda _:cancel.set())
        for name,command in [('Blink','identify'),('Sleep','sleep'),('Wake','wake')]:
            b = button(name,lambda c=command:self.beacon_action(identity,c,status,cancel,buttons))
            b.setEnabled(bool(ip)); controls.addWidget(b); buttons.append(b)
        box.addLayout(controls); box.addWidget(status)
        power=InlineChoice(self)
        for value in BEACON_POWER_LEVELS: power.addItem(f'{value:+d} dBm',value)
        power.setEnabled(False)
        address=self.beacon_addresses.get(str(identity),{}).copy()
        def applied(result,error):
            if d.closed: return
            apply_power.setEnabled(True)
            status.setText(error or f"Power {result['tx_actual']} dBm · Recalibrate RSSI")
        def apply():
            apply_power.setEnabled(False); status.setText('Setting power…')
            selected=power.currentData()
            self.task(lambda:set_beacon_power(identity,address,selected),applied)
        apply_power=button('Set power',apply); apply_power.setEnabled(False)
        box.addLayout(row(label('Transmit'),power,apply_power))
        def loaded(result,error):
            if d.closed: return
            if error: status.setText(error); return
            actual=int(result.get('tx_actual',result.get('tx',9)))
            index=power.findData(actual)
            if index>=0: power.setCurrentIndex(index)
            else: power.setCurrentIndex(power.findData(9))
            status.setText(f'Current power {actual:+d} dBm')
            power.setEnabled(True); apply_power.setEnabled(True)
        if ip: self.task(lambda:beacon_status(identity,address),loaded)
        d.open()

    def beacon_updates_dialog(self):
        if self.updating: self.message('An update is already running'); return
        d,box=self.dialog('Update beacons')
        rows={}; running=[False]; finding=[False]; stop_after=[False]
        for anchor in self.layout_data['beacons']:
            identity=anchor['id']; choice=QCheckBox(f'Beacon {identity}'); choice.setObjectName(f'updateBeacon{identity}')
            result=label('','muted'); result.setWordWrap(True)
            rows[identity]=(choice,result); box.addLayout(row(choice,result))
        status=label('','notice'); status.setWordWrap(True); box.addWidget(status)
        update=button('Update selected',role='primary'); stop=button('Stop queued'); stop.setEnabled(False)
        def selection():
            count=sum(choice.isChecked() and choice.isEnabled() for choice,_ in rows.values())
            update.setText(f'Update selected ({count})' if count else 'Update selected')
            update.setEnabled(bool(count) and not running[0] and not finding[0])
        def refresh():
            for identity,(choice,result) in rows.items():
                address=self.beacon_addresses.get(str(identity),{})
                choice.setEnabled(bool(address.get('ip')))
                if not address.get('ip'): choice.setChecked(False)
                result.setText(address.get('ip') or 'Not found')
            selection()
        def select_all():
            for choice,_ in rows.values():
                if choice.isEnabled(): choice.setChecked(True)
        def find():
            finding[0]=True; find_button.setEnabled(False); selection(); status.setText('Finding beacons…')
            def done(items,error):
                finding[0]=False
                if d.closed: return
                find_button.setEnabled(True)
                if error: status.setText(error); selection(); return
                for item in items:
                    fields=dict(p.split('=',1) for p in item['status'].split() if '=' in p)
                    if fields.get('device')=='beacon' and fields.get('id') in {str(i) for i in rows}:
                        self.beacon_addresses[fields['id']]={'ip':item['ip'],'mac':fields.get('mac','')}
                self.save(); refresh(); status.setText(f'{len(items)} found')
            self.task(lambda:discover(4211),done)
        all_button=button('Select all',select_all); find_button=button('Find beacons',find)
        box.addLayout(row(all_button,find_button)); box.addLayout(row(update,stop))
        for choice,_ in rows.values(): choice.toggled.connect(selection)
        def start():
            if self.updating: self.message('An update is already running'); return
            selected=[(identity,dict(self.beacon_addresses[str(identity)])) for identity,(choice,_) in rows.items()
                      if choice.isChecked() and choice.isEnabled()]
            if not selected: return
            running[0]=True; stop_after[0]=False; self.updating=True; self.intent.reset(); self.swim_held=False
            for choice,_ in rows.values(): choice.setEnabled(False)
            for control in (update,all_button,find_button): control.setEnabled(False)
            stop.setEnabled(True); completed=[]; failed=[]; index=[0]; active=[0]; finished=[False]
            def progress(text):
                if d.closed: return
                for identity,_ in selected:
                    if text.startswith(f'Beacon {identity} ('): rows[identity][1].setText(text.partition(' · ')[2]); break
                status.setText(f'{len(completed)} updated · {active[0]} active')
            self.events.progress.connect(progress)
            def finish():
                if finished[0]: return
                finished[0]=True
                self.events.progress.disconnect(progress); self.updating=False; running[0]=False
                remaining=len(selected)-index[0]
                text=f'{len(completed)} updated'
                if failed: text+=' · Failed: '+', '.join(map(str,failed))
                if remaining: text+=f' · {remaining} skipped'
                self.message(text)
                if d.closed: return
                status.setText(text); stop.setEnabled(False); all_button.setEnabled(True); find_button.setEnabled(True)
                for identity,(choice,_) in rows.items(): choice.setEnabled(bool(self.beacon_addresses.get(str(identity),{}).get('ip')))
                selection()
            def launch():
                identity,address=selected[index[0]]; index[0]+=1; active[0]+=1
                prefix=f'Beacon {identity} ({index[0]}/{len(selected)}) · '
                if not d.closed: rows[identity][1].setText('Updating…')
                def done(result,error):
                    active[0]-=1
                    success=not error and result=='Firmware updated'
                    (completed if success else failed).append(identity)
                    if not d.closed: rows[identity][1].setText('Updated' if success else error or result or 'Not verified')
                    pump()
                self.task(lambda:install_firmware(address['ip'],4211,identity,address.get('mac',''),
                          lambda text:self.events.progress.emit(prefix+text),self.closing),done)
            def pump():
                while active[0]<3 and index[0]<len(selected) and not stop_after[0] and not self.closing.is_set(): launch()
                if active[0]==0: finish()
            pump()
        def stop_queue():
            stop_after[0]=True; stop.setEnabled(False); status.setText('Finishing active updates…')
        update.clicked.connect(start); stop.clicked.connect(stop_queue)
        refresh(); d.open()

    def firmware_update(self,identity=None):
        if self.updating: self.message('An update is already running'); return
        address=self.beacon_addresses.get(str(identity),{}) if identity is not None else {}
        endpoint=(address.get('ip'),4211) if identity is not None else self.link.endpoint
        if not endpoint or not endpoint[0]: self.message('Connect or Find the device first'); return
        self.updating=True; self.intent.reset(); self.swim_held=False
        def done(result,error):
            self.updating=False; self.message(error or result)
        self.task(lambda:install_firmware(*endpoint,identity,address.get('mac',''),self.events.progress.emit,self.closing),done)

    def save_fish_logs(self):
        if not self.link.endpoint or self.updating: self.message('Connect the fish first; wait for any update to finish'); return
        endpoint=self.link.endpoint; self.logs_button.setEnabled(False)
        path=self.config_dir/'logs'/('fish-'+time.strftime('%Y%m%d-%H%M%S')+'.log')
        self.message('Recording fish logs · 30s')
        def done(result,error):
            self.logs_button.setEnabled(True); self.message(error or 'Saved '+result)
        self.task(lambda:collect_fish_logs(*endpoint,path,30,self.closing,self.events.progress.emit),done)

    def camera_dialog(self):
        f=self.telemetry.fields; d,box=self.dialog('Camera')
        locked=QCheckBox('Lock manual settings'); locked.setChecked(f.get('cam_lock')=='1'); box.addWidget(locked)
        exposure=number(int(f.get('cam_exp',300)),0,1200); gain=number(int(f.get('cam_gain',0)),0,30)
        brightness=number(int(f.get('cam_bright',0)),-2,2); wb=InlineChoice(self)
        for name,value in [('Daylight',1),('Cloudy',2),('Office',3),('Home',4)]: wb.addItem(name,value)
        wb.setCurrentIndex(max(0,wb.findData(int(f.get('cam_wb',1)))))
        box.addLayout(row(label('Exposure'),exposure,label('Gain'),gain))
        box.addLayout(row(label('Brightness'),brightness)); box.addLayout(row(label('White balance'),wb))
        def apply():
            self.link.command(f'camera {int(locked.isChecked())} {exposure.value()} {gain.value()} {brightness.value()} {wb.currentData()}')
            self.link.command('save',transition=False); d.accept()
        box.addWidget(button('Apply + save',apply,'primary')); d.open()

    def detection_dialog(self):
        f=self.telemetry.fields; tag=self.mode=='tag'; d,box=self.dialog('AprilTag' if tag else 'Yellow square')
        controls=[]
        definitions=([('Tag size · cm','tagsize',17.27,.1,100,2),('Hold · ms','taghold',2500,200,30000,0),
                      ('Decimation','tagdecimate',2,1,8,1),('Turn bias','tagturn',60,0,100,0)] if tag else
                     [('Minimum area · %','min',.5,.1,80,1),('Slow area · %','slowarea',10,.2,90,1),
                      ('Stop area · %','stoparea',50,10,95,1),('Min frequency','fmin',.8,.2,15,1),('Max frequency','fmax',8,.5,15,1)])
        pending=[]
        for title,key,default,low,high,decimals in definitions:
            field={'slowarea':'slow','stoparea':'stop'}.get(key,key)
            control=number(float(f.get(field,default)),low,high,decimals) if decimals else number(int(f.get(field,default)),low,high)
            pending.extend([label(title),control]); controls.append((key,control))
            if len(pending)==4: box.addLayout(row(*pending)); pending=[]
        if pending: box.addLayout(row(*pending))
        if not tag: box.addWidget(button('Color thresholds',self.yellow_color_dialog))
        ids=[]; mirror=None; flip=None
        if tag:
            mapping=f.get('tagmap','1,2,3,4').split(',')
            for index,title in enumerate(['Forward','Right','Left','Stop']):
                ids.append(number(int(mapping[index]),-1,586))
            box.addLayout(row(*[label(t) for t in ['Forward','Right','Left','Stop']]))
            box.addLayout(row(*ids))
        orientation='tag' if tag else 'yellow'
        mirror=QCheckBox('Mirror'); mirror.setChecked(f.get(orientation+'mirror','0')=='1')
        flip=QCheckBox('Flip vertically'); flip.setChecked(f.get(orientation+'flip','1' if tag else '0')=='1')
        box.addLayout(row(mirror,flip))
        info=label(self.vision_info.text(),'muted'); info.setWordWrap(True); box.addWidget(info)
        def apply():
            for index,(key,control) in enumerate(controls): self.link.command(f'{key} {control.value()}',transition=index==0)
            if ids: self.link.command('tagmap '+' '.join(str(c.value()) for c in ids),transition=False)
            if mirror is not None:
                self.link.command(f'{orientation}mirror {int(mirror.isChecked())}',transition=False)
                self.link.command(f'{orientation}flip {int(flip.isChecked())}',transition=False)
            self.link.command('save',transition=False); d.accept()
        box.addWidget(button('Apply + save',apply,'primary')); d.open()

    def yellow_color_dialog(self):
        f=self.telemetry.fields; d,box=self.dialog('Yellow color')
        lo=number(float(f.get('hue_min',28)),0,359,1); hi=number(float(f.get('hue_max',78)),0,360,1)
        sat=number(float(f.get('saturation',.35))*100,0,100,1); val=number(float(f.get('value',.25))*100,0,100,1)
        box.addLayout(row(label('Hue from'),lo,label('to'),hi))
        box.addLayout(row(label('Min saturation · %'),sat)); box.addLayout(row(label('Min brightness · %'),val))
        error=label('','notice'); box.addWidget(error)
        def apply():
            if lo.value()>hi.value(): error.setText('Hue minimum exceeds maximum'); return
            self.link.command(f'yellowcolor {lo.value()} {hi.value()} {sat.value()/100:.3f} {val.value()/100:.3f}')
            self.link.command('save',transition=False); d.accept()
        box.addWidget(button('Apply + save',apply,'primary')); d.open()

    def find_beacons(self):
        self.message('Finding beacons…')
        def found(items,error):
            if error: self.message(error); return
            for item in items:
                fields = dict(part.split('=',1) for part in item['status'].split() if '=' in part)
                if fields.get('device') == 'beacon': self.beacon_addresses[fields['id']] = dict(ip=item['ip'],mac=fields.get('mac',''))
            self.save(); self.message(f'{len(items)} beacons found')
        self.task(lambda:discover(4211),found)

    def boost_beacons(self):
        if not self.beacon_addresses: self.message('Find awake beacons first'); return
        self.power_button.setEnabled(False); self.message('Setting beacon power…')
        addresses={str(a['id']):self.beacon_addresses.get(str(a['id'])) for a in self.layout_data['beacons']}
        def run():
            good=[]; failed=[]
            for identity,address in addresses.items():
                try:
                    if not address: raise ValueError('Not discovered')
                    boost_beacon(int(identity),address); good.append(identity)
                except (OSError,ValueError): failed.append(identity)
            return good,failed
        def done(result,error):
            self.power_button.setEnabled(True)
            if error: self.message(error); return
            good,failed=result
            self.message(f'+9 dBm confirmed: {", ".join(good) or "none"}'+(f' · Failed: {", ".join(failed)}' if failed else ' · Recalibrate RSSI'))
        self.task(run,done)

    def beacon_action(self,identity,command,status,cancel,buttons):
        address = self.beacon_addresses[str(identity)].copy(); status.setText('Waiting…')
        for b in buttons: b.setEnabled(False)
        def run():
            deadline = time.monotonic()+45
            while time.monotonic()<deadline and not self.closing.is_set() and not cancel.is_set():
                try:
                    response = exchange(address['ip'],4211,'status')
                    fields = dict(part.split('=',1) for part in response.split() if '=' in part)
                    if fields.get('id') != str(identity) or (address['mac'] and fields.get('mac') != address['mac']):
                        raise ValueError('Beacon identity changed. Find beacons again.')
                    reply = exchange(address['ip'],4211,command)
                    if reply.startswith('err'): raise ValueError(reply[4:])
                    return {'identify':'Blinking','sleep':'Sleeping','wake':'Awake'}[command]
                except OSError: time.sleep(.2)
            raise ValueError('Beacon did not reply')
        def done(result,error):
            if cancel.is_set(): return
            status.setText(error or result)
            for b in buttons: b.setEnabled(True)
        self.task(run,done)

    def pool_calibration_dialog(self):
        if not self.connected or self.mode not in ('ble','reverse_ble'): self.message('Select a BLE mode and connect before calibrating'); return
        reverse=self.mode=='reverse_ble'; command='reverse_ble' if reverse else 'ble'
        if reverse: self.reset_reverse()
        fish_mac=self.telemetry.fields.get('fish_mac','')
        addresses={str(a['id']):dict(self.beacon_addresses.get(str(a['id']),{})) for a in self.layout_data['beacons']}
        layout=validate_layout(self.layout_data); points=calibration_positions(layout); captures={}
        self.link.command(command,'mode:'+command); self.calibrating=True
        d,box=self.dialog('Calibrate Reverse BLE' if reverse else 'Calibrate pool')
        choice=InlineChoice(self)
        for i,p in enumerate(points): choice.addItem(f"Point {i+1} · X {p['x']:.2f} · Y {p['y']:.2f} m",i)
        box.addWidget(choice)
        preview=PoolMap(self); preview.calibration_points=points; preview.setFixedHeight(180); box.addWidget(preview)
        box.addWidget(label('X →   Y ↓   ·   Origin: upper-left corner','muted'))
        box.addWidget(label(f"Hold fish antenna at height {layout['fish_z']:.2f} m.",'muted'))
        status=label('Place fish at point 1.','notice'); status.setWordWrap(True); box.addWidget(status)
        ready=label('0 / 5 points captured','muted'); ready.setWordWrap(True); box.addWidget(ready)
        capture=button('Capture all',role='primary'); save_button=button('Save calibration'); save_button.setEnabled(False)
        def selected():
            preview.selected_point=choice.currentData(); preview.update()
        choice.currentIndexChanged.connect(selected)
        def refresh():
            fits,errors=fit_pool_calibration(layout,captures.values())
            ready.setText(f'{len(captures)} / 5 points · {len(fits)} / {len(layout["beacons"])} beacons ready'
                          + (' · Need more: '+', '.join(map(str,errors)) if errors else ''))
            save_button.setEnabled(bool(fits)); save_button.setText(f'Save {len(fits)} beacons' if fits else 'Save calibration')
            return fits
        session=CalibrationCapture(self,d,capture,status,[choice,save_button])
        def take():
            index=choice.currentData(); endpoint=self.link.endpoint
            def run(cancel,progress):
                read=(lambda:reverse_readings(addresses,fish_mac)[0]) if reverse else None
                return capture_until_ready(*endpoint,[a['id'] for a in layout['beacons']],cancel,read=read,progress=progress,prepare=lambda:confirm_calibration_mode(endpoint,command,cancel,progress))
            def done(result,error):
                if d.closed: return
                if error: status.setText(error)
                else:
                    readings,errors=result
                    if readings:
                        # Retaking a point replaces its samples; it isn't another distance.
                        captures[index]=dict(points[index],readings=readings)
                    status.setText(f'Point {index+1}: {len(readings)} beacons captured'
                                   + (' · Retry: '+', '.join(map(str,errors)) if errors else ''))
                    if readings and not errors and index<4: choice.setCurrentIndex(index+1)
                refresh()
            session.start(run,done)
        def save():
            fits=refresh()
            if not fits: return
            for anchor in self.layout_data['beacons']:
                if anchor['id'] in fits:
                    fit=fits[anchor['id']]; prefix='reverse_' if reverse else ''
                    anchor.update({prefix+'rssi1m':fit['rssi1m'],prefix+'exponent':fit['exponent']})
            self.save_layout(); self.message(f'Calibrated {len(fits)} beacons'); d.accept()
        capture.clicked.connect(take); save_button.clicked.connect(save); d.actions.addWidget(capture); d.actions.addWidget(save_button)
        def closed(_): self.calibrating=False
        d.finished.connect(closed); d.open()

    def calibration_dialog(self,identity):
        if self.mode=='reverse_ble': self.pool_calibration_dialog(); return
        if not self.connected or self.mode != 'ble': self.message('Select BLE and connect before calibrating'); return
        self.link.command('ble','mode:ble'); self.calibrating = True
        d,box = self.dialog(f'Calibrate beacon {identity}')
        distance = number(.3,.15,100,2); box.addLayout(row(label('Distance · m'),distance))
        values = label('0 samples'); box.addWidget(values); status = label('','notice'); box.addWidget(status)
        points = []; capture = button('Capture',role='primary'); fit = button('Save calibration'); fit.setEnabled(False)
        status.setWordWrap(True)
        session=CalibrationCapture(self,d,capture,status,[distance,fit])
        def take():
            measured = distance.value()
            endpoint = self.link.endpoint
            def done(result,error):
                if d.closed: return
                if error: status.setText(error)
                else:
                    points.append(dict(result,distance=measured)); values.setText(f'{len(points)} samples'); status.setText(f"{result['rssi']:.1f} dBm")
                fit.setEnabled(len(points)>=2)
            session.start(lambda cancel,progress:capture_until_ready(*endpoint,[identity],cancel,progress=progress,
                prepare=lambda:confirm_calibration_mode(endpoint,'ble',cancel,progress))[0][identity],done)
        def save():
            try:
                result = fit_calibration(points)
                anchor = next(a for a in self.layout_data['beacons'] if a['id']==identity)
                anchor.update(rssi1m=result['rssi1m'],exponent=result['exponent']); self.save_layout(); d.accept()
            except ValueError as exc: status.setText(str(exc)); status.setWordWrap(True)
        capture.clicked.connect(take); fit.clicked.connect(save); d.actions.addWidget(capture); d.actions.addWidget(fit)
        d.finished.connect(lambda _:setattr(self,'calibrating',False)); d.open()

    def find_fish(self):
        self.message('Finding fish…')
        def found(items,error):
            if error or not items: self.message(error or 'No fish found'); return
            d,box = self.dialog('Choose fish')
            for item in items:
                def choose(ip=item['ip']): self.ip.setText(ip); d.accept(); self.connect_robot()
                box.addWidget(button(item['ip'],choose))
            d.open()
        self.task(lambda:discover(self.port.value()),found)

    def save_steering(self):
        if not self.connected or self.updating: self.message('Connect the fish first'); return
        self.stop()
        self.link.command(f'steering {self.trim.value()} {int(self.reverse.isChecked())}',transition=False)
        self.link.command('center',transition=False)
        self.link.command('save',transition=False)

    def sleep_fish(self):
        if not self.connected or self.updating: return
        self.reset_reverse()
        self.intent.reset(); self.link.command(f'poll {self.poll.value()}')
        self.link.command('save',transition=False); self.link.command('sleep',transition=False)

    def wake_fish(self):
        if not self.link.endpoint: self.message('Connect the fish first'); return
        self.message('Waking…'); endpoint = self.link.endpoint
        def wake():
            deadline = time.monotonic()+max(30,self.poll.value()+15)
            while time.monotonic()<deadline and not self.closing.is_set():
                try: return exchange(*endpoint,'wake')
                except OSError: time.sleep(.15)
            raise ValueError('Wake timed out')
        self.task(wake,lambda result,error:self.message(error or 'Awake'))

    def input_dialog(self):
        d,box = self.dialog('Controller')
        if self.gamepad:
            devices = InlineChoice(self); devices.addItem('Automatic','')
            for _,name,guid,_ in self.gamepad.devices(): devices.addItem(name,guid)
            devices.setCurrentIndex(max(0,devices.findData(self.gamepad.preferred)))
            def select(_):
                self.intent.reset(); self.prefs['controller_guid'] = devices.currentData()
                self.gamepad.select(devices.currentData()); self.save()
            devices.currentIndexChanged.connect(select); box.addWidget(devices)
        name = label(self.gamepad.name if self.gamepad else getattr(self,'input_error','No controller'))
        name.setWordWrap(True); box.addWidget(name)
        box.addWidget(label('Left stick  ·  swim & steer\nA  ·  select / hold Swim\nB  ·  stop / back\nD-pad  ·  navigate\nX / Y  ·  strength     LT / RT  ·  frequency\nLB  ·  page     RB  ·  mode'))
        box.addWidget(label('Steam Input: Gamepad. Set trackpads to Mouse\nand trackpad clicks to Left Mouse Click.','muted'))
        live = label('','notice'); box.addWidget(live)
        timer = QTimer(d)
        timer.timeout.connect(lambda: live.setText(f'Stick {self.pad.x:+.2f}, {self.pad.y:+.2f}   '+', '.join(sorted(self.previous))))
        d.finished.connect(lambda _:timer.stop()); timer.start(100); d.open()

    def advanced_dialog(self):
        d,box = self.dialog('Advanced')
        command = QLineEdit(); command.setPlaceholderText('Firmware command'); command.setMaxLength(63)
        box.addWidget(command)
        box.addWidget(button('Send',lambda:self.link.command(command.text())))
        info = label(' '.join(f'{k}={v}' for k,v in self.telemetry.fields.items()),'muted'); info.setWordWrap(True); box.addWidget(info)
        d.open()

    def updates_dialog(self):
        d,box=self.dialog('Updates')
        status=label('Checking…'); box.addWidget(status)
        rows=[]
        for _ in range(6):
            name=label(''); value=label(''); box.addLayout(row(name,value)); rows.append((name,value))
        page=[0]; entries=[]
        def render():
            for index,(name,value) in enumerate(rows):
                offset=page[0]*6+index
                entry=entries[offset] if offset<len(entries) else ('','')
                name.setText(entry[0]); value.setText(entry[1])
            previous.setEnabled(page[0]>0); following.setEnabled((page[0]+1)*6<len(entries))
        def move(delta): page[0]+=delta; render()
        previous=button('Previous',lambda:move(-1)); following=button('Next',lambda:move(1))
        box.addLayout(row(previous,following)); previous.setEnabled(False); following.setEnabled(False)
        def done(result,error):
            if d.closed: return
            retry.setEnabled(True)
            if error: status.setText('Check failed · try again'); return
            status.setText(result['heading'])
            entries[:]=[('Deck app',result['app'])]+[(name,value) for name,identity,value in result['devices']]
            page[0]=0; render()
        def run():
            retry.setEnabled(False); status.setText('Checking…')
            addresses={str(a['id']):dict(self.beacon_addresses.get(str(a['id']),{})) for a in self.layout_data['beacons']}
            endpoint=self.link.endpoint
            self.task(lambda:check_updates(endpoint,addresses),done)
        retry=button('Check again',run); box.addWidget(retry)
        d.open(); run()

    def update_app(self):
        if self.updating: return
        self.updating = True; self.update_button.setEnabled(False); self.intent.reset(); self.swim_held = False
        if self.link.endpoint and self.connected and time.monotonic()-self.telemetry.received<2.5:
            self.message('Stopping fish…'); self.link.command('standby','update-stop')
            QTimer.singleShot(6000,self.check_update_stop)
        else: self.perform_update()

    def check_update_stop(self):
        if self.updating and self.notice.text() == 'Stopping fish…':
            self.updating = False; self.update_button.setEnabled(True); self.message('Could not confirm stop. Reconnect before updating.')

    def perform_update(self):
        self.message('Updating…')
        def done(result,error):
            if error or not result['updated']:
                self.updating = False; self.update_button.setEnabled(True); self.message(error or 'Up to date'); return
            self.closing.set(); self.timer.stop(); self.save(); self.link.close()
            # Launcher reinstalls pinned dependencies before restarting the native app.
            QApplication.instance().exit(42)
        self.task(update_controller,done)

    def closeEvent(self,event):
        for panel in list(reversed(self.overlays)): panel.reject()
        self.closing.set(); self.timer.stop()
        if not self.preview: self.save()
        self.link.close(); self.pool.shutdown(wait=False,cancel_futures=True)
        event.accept()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--windowed',action='store_true')
    parser.add_argument('--preview',type=Path,help='Render three offline 1280×800 screenshots and exit')
    args = parser.parse_args()
    app = QApplication(sys.argv); app.setApplicationName('Flapper'); app.setStyle('Fusion')
    if args.preview and sys.platform == 'win32':
        QFontDatabase.addApplicationFont('C:/Windows/Fonts/segoeui.ttf')
    window = Flapper(config_dir=args.preview/'config' if args.preview else None, preview=bool(args.preview))
    if args.windowed or args.preview: window.show()
    else: window.showFullScreen()
    if args.preview:
        window.timer.stop(); args.preview.mkdir(parents=True,exist_ok=True)
        window.telemetry.update('state=beacon control=ble beacons=1:-48:0,2:-57:0,3:-62:0,4:-53:0,5:-69:0')
        window.mode = 'manual'; window.show_mode(); window.connection.setText('Online')
        def render():
            for i,name in enumerate(('drive','beacons','settings')):
                window.set_page(i,initial=True)
                if i==1: window.mode='ble'; window.render_beacons()
                app.processEvents(); window.grab().save(str(args.preview/f'{name}.png'))
            window.pool_dialog(); app.processEvents()
            window.grab().save(str(args.preview/'panel.png'))
            window.close(); app.quit()
        QTimer.singleShot(100,render)
    return app.exec()


if __name__ == '__main__':
    sys.exit(main())
