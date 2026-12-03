import os
os.environ['QT_QPA_PLATFORM']='offscreen'
import sys
import tempfile
import unittest
import json
import math
from unittest.mock import patch
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from PySide6.QtCore import Qt, QPoint
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QDoubleSpinBox, QPushButton, QCheckBox
from deck_native import Flapper
from deck_server import calibration_positions


class FakeLink:
    def __init__(self): self.calls=[]; self.endpoint=('127.0.0.1',4210)
    def command(self,cmd,*args,**kwargs): self.calls.append(cmd)
    def movement(self,cmd): self.calls.append(cmd)
    def measurement(self,build):
        command=build()
        if command: self.calls.append(command)
    def close(self): pass


class FakePad:
    name='Steam Virtual Gamepad'
    state=(0.,0.,set(),True)
    def sample(self): return self.state


class NativeUITests(unittest.TestCase):
    def test_calibration_touch_cancel_retry_and_close(self):
        from PySide6.QtGui import QInputDevice
        from PySide6.QtWidgets import QLabel
        w=self.w; w.mode='ble'; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.pool_calibration_dialog(); panel=w.overlays[-1]; self.app.processEvents()
        capture=next(b for b in panel.findChildren(QPushButton) if b.text()=='Capture all')
        device=QTest.createTouchDevice(QInputDevice.DeviceType.TouchScreen)
        def tap(widget):
            position=widget.rect().center()
            QTest.touchEvent(w,device).press(0,position,widget).commit()
            QTest.touchEvent(w,device).release(0,position,widget).commit()
            self.app.processEvents()
        tap(capture); self.assertEqual(len(pending),1); self.assertEqual(capture.text(),'Cancel capture')
        tap(capture); tap(capture); self.assertEqual(len(pending),1)
        self.assertIn('Cancelling…',[v.text() for v in panel.findChildren(QLabel)])
        run,done=pending.pop()
        with self.assertRaisesRegex(ValueError,'cancelled'): run()
        done(({1:{'rssi':-60}},{}),'')
        self.assertEqual(capture.text(),'Capture all'); self.assertFalse(capture.isDown())
        self.assertIn('Capture cancelled',[v.text() for v in panel.findChildren(QLabel)])
        tap(capture); self.assertEqual(len(pending),1)
        tap(next(b for b in panel.findChildren(QPushButton) if b.text()=='Close'))
        self.assertFalse(w.overlays); self.assertFalse(w.calibrating)
        run,done=pending.pop()
        with self.assertRaisesRegex(ValueError,'cancelled'): run()
        done(None,'Capture cancelled')
        tap(w.nav[1]); self.assertEqual(w.page,1)

    def test_touch_interrupted_by_disable_can_be_used_again(self):
        from PySide6.QtGui import QInputDevice
        w=self.w; device=QTest.createTouchDevice(QInputDevice.DeviceType.TouchScreen)
        QTest.touchEvent(w,device).press(0,w.swim.rect().center(),w.swim).commit()
        self.assertTrue(w.swim_held)
        w.swim.setEnabled(False)
        self.assertFalse(w.swim_held); self.assertIsNone(w.swim.touch_id)
        QTest.touchEvent(w,device).release(0,w.swim.rect().center(),w.swim).commit()
        w.swim.setEnabled(True)
        QTest.touchEvent(w,device).press(0,w.swim.rect().center(),w.swim).commit()
        self.assertTrue(w.swim_held)
        QTest.touchEvent(w,device).release(0,w.swim.rect().center(),w.swim).commit()
        self.assertFalse(w.swim_held)

    def test_individual_capture_cancels_on_close(self):
        w=self.w; w.mode='ble'; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.calibration_dialog(1); panel=w.overlays[-1]
        next(b for b in panel.findChildren(QPushButton) if b.text()=='Capture').click()
        self.assertFalse(panel.findChild(QDoubleSpinBox).isEnabled())
        panel.reject()
        with self.assertRaisesRegex(ValueError,'cancelled'): pending[0][0]()
        pending[0][1](None,'Capture cancelled')

    def test_marker_survives_timeout_and_error_clears_on_recovery(self):
        w=self.w; w.mode='ble';w.position={'valid':True,'x':.5,'y':.3,'relative':True}
        w.telemetry.received=0;w.connected=False;w.tick()
        self.assertTrue(w.position['held']);self.assertEqual(w.position['x'],.5)
        self.assertEqual(w.last_map_position['x'],.5)
        self.assertIn('X 0.50',w.position_label.text())
        w.on_robot('mode:ble','','timed out');self.assertEqual(w.notice.text(),'timed out')
        w.on_robot('status','state=beacon control=ble','')
        self.assertEqual(w.notice.text(),'')

    def test_mode_buttons_have_one_selection_even_when_switch_is_rejected(self):
        w=self.w; w.mode='ble';w.show_mode();w.connected=False
        w.mode_buttons['reverse_ble'].click()
        self.assertEqual([m for m,b in w.mode_buttons.items() if b.isChecked()],['ble'])
        w.connected=True;w.telemetry.fields['reverse_ble']='1'
        w.mode_buttons['reverse_ble'].click()
        self.assertEqual([m for m,b in w.mode_buttons.items() if b.isChecked()],['reverse_ble'])
        w.mode_buttons['reverse_ble'].click()
        self.assertEqual([m for m,b in w.mode_buttons.items() if b.isChecked()],['reverse_ble'])
        w.telemetry.fields['control']='ble';w.on_robot('mode:reverse_ble','','No reply')
        self.assertEqual([m for m,b in w.mode_buttons.items() if b.isChecked()],['ble'])

    def test_relative_default_and_advanced_choice_preserve_calibration(self):
        from deck_native import InlineChoice
        w=self.w; self.assertEqual(w.layout_data['position_model'],'relative')
        w.layout_data['beacons'][0].update(rssi1m=-70,reverse_rssi1m=-75,reverse_exponent=2.5)
        w.positioning_dialog(); panel=w.overlays[-1]
        choice=panel.findChild(InlineChoice,'positionModel')
        choice.setCurrentIndex(choice.findData('calibrated'))
        self.assertEqual(w.layout_data['position_model'],'calibrated')
        choice.setCurrentIndex(choice.findData('relative'))
        self.assertEqual(w.layout_data['beacons'][0]['rssi1m'],-70)
        self.assertEqual(w.layout_data['beacons'][0]['reverse_rssi1m'],-75)
        self.assertEqual(json.loads((Path(self.temp.name)/'pool.json').read_text())['position_model'],'relative')

    def test_live_connection_disables_radio_sleep_without_changing_mode(self):
        w=self.w
        w.on_robot('status','state=beacon control=ble ps=1','')
        self.assertEqual(w.link.calls[-1],'ps 0'); self.assertEqual(w.mode,'ble')
        count=len(w.link.calls); w.on_robot('status','state=beacon control=ble ps=1','')
        self.assertEqual(len(w.link.calls),count)

    def test_selected_beacon_updates_run_in_parallel_and_report_failures(self):
        w=self.w; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.beacon_addresses={str(i):{'ip':f'192.168.8.{i}','mac':f'MAC{i}'} for i in (1,2,3)}
        w.beacon_updates_dialog(); panel=w.overlays[-1]
        update=next(b for b in panel.findChildren(QPushButton) if b.text()=='Update selected')
        self.assertFalse(update.isEnabled()); self.assertFalse(panel.findChild(QCheckBox,'updateBeacon4').isEnabled())
        for i in (1,3): panel.findChild(QCheckBox,f'updateBeacon{i}').setChecked(True)
        update.click(); self.assertTrue(w.updating); self.assertEqual(len(pending),2)
        calls=[]
        def install(ip,port,identity,mac,*args):
            calls.append((identity,ip,mac))
            if identity==1: raise OSError('Offline')
            return 'Firmware updated'
        with patch('deck_native.install_firmware',side_effect=install):
            while pending:
                run,done=pending.pop()
                try: result,error=run(),''
                except OSError as exc: result,error=None,str(exc)
                done(result,error)
                self.assertLessEqual(len(pending),3)
        self.assertEqual(sorted(calls),[(1,'192.168.8.1','MAC1'),(3,'192.168.8.3','MAC3')])
        self.assertFalse(w.updating); self.assertIn('1 updated',w.notice.text()); self.assertIn('Failed: 1',w.notice.text())

    def test_stop_queued_finishes_three_active_beacons_and_skips_remaining(self):
        w=self.w; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.beacon_addresses={str(i):{'ip':f'192.168.8.{i}'} for i in range(1,6)}
        w.beacon_updates_dialog(); panel=w.overlays[-1]
        next(b for b in panel.findChildren(QPushButton) if b.text()=='Select all').click()
        next(b for b in panel.findChildren(QPushButton) if b.text().startswith('Update selected')).click()
        self.assertEqual(len(pending),3)
        next(b for b in panel.findChildren(QPushButton) if b.text()=='Stop queued').click()
        self.assertTrue(w.updating)
        while pending:
            _,done=pending.pop(); done('Firmware updated','')
            if pending: self.assertTrue(w.updating)
        self.assertFalse(w.updating); self.assertIn('2 skipped',w.notice.text())

    def test_beacon_update_entry_moved_to_settings(self):
        w=self.w; w.set_page(2); self.app.processEvents()
        buttons={b.text():b for b in w.findChildren(QPushButton) if b.isVisible()}
        self.assertGreater(buttons['Update beacons'].mapTo(w,QPoint()).y(),buttons['Update fish firmware'].mapTo(w,QPoint()).y())
        w.beacon_dialog(1); panel=w.overlays[-1]
        self.assertNotIn('Update firmware',[b.text() for b in panel.findChildren(QPushButton)])

    def test_reverse_mode_is_separate_and_does_not_send_motion(self):
        w=self.w
        w.set_mode('reverse_ble')
        self.assertNotIn('reverse_ble',w.link.calls)
        w.telemetry.fields['reverse_ble']='1'; w.set_mode('reverse_ble')
        self.assertEqual(w.link.calls[-1],'reverse_ble')
        self.assertTrue(w.go.isVisible()); self.assertTrue(w.strength.isVisible())
        w.reverse_busy=True
        w.on_robot('status','state=reverse_ble control=reverse_ble reverse_ble=1 fish_mac=AA:BB:CC:DD:EE:FF motion=stopped','')
        w.task=lambda run,done:done(run(),'')
        w.beacon_addresses={'1':{'ip':'192.168.8.10'}}
        with patch('deck_native.reverse_readings',return_value=({1:(-65,0)},{})):
            w.poll_reverse()
        w.reverse_at=__import__('time').monotonic(); w.tick()
        self.assertEqual(w.visibility.text(),'1 / 5 hear fish')
        self.assertIn('Collecting samples',w.position_label.text())
        self.assertNotIn('drive', ' '.join(w.link.calls))
        w.set_mode('ble'); self.assertFalse(w.reverse_telemetry.readings)

    def test_reverse_homing_selects_target_power_and_forwards_only_fresh_readings(self):
        w=self.w; w.mode='reverse_ble'; w.show_mode()
        w.telemetry.fields.update(reverse_homing='1',fish_mac='AA:BB:CC:DD:EE:FF')
        w.strength.setValue(60); w.frequency.setValue(32)
        w.go_beacon(); self.assertFalse(any(c.startswith('reverse_beacon') for c in w.link.calls))
        w.reverse_telemetry.update('control=ble beacons=1:-65:0')
        w.go_beacon(); self.assertEqual(w.link.calls[-1],'reverse_beacon 1 60 3.2')
        w.on_robot('reverse-select:1','ok token=123 target=1','')
        w.task=lambda run,done:done(run(),'')
        with patch('deck_native.reverse_readings',return_value=({1:(-65,0),2:(-80,0)},{})):
            w.poll_reverse()
        self.assertTrue(w.link.calls[-1].startswith('reverse_rssi 123 1 1 -65.0'))
        w.stop(); self.assertEqual(w.reverse_token,0)
        self.assertEqual(w.link.calls[-1],'standby')

    def test_individual_and_fish_heights_persist(self):
        w=self.w; w.pool_dialog(); panel=w.overlays[-1]
        panel.findChild(QDoubleSpinBox,'fishHeight').setValue(.3)
        next(b for b in panel.findChildren(QPushButton) if b.text()=='Save').click()
        w.beacon_dialog(1); panel=w.overlays[-1]
        height=panel.findChild(QDoubleSpinBox,'beaconHeight'); height.setValue(.5)
        save=next(b for b in panel.findChildren(QPushButton) if b.text()=='Save position')
        save.click(); height.setValue(.6); save.click()
        data=json.loads((Path(self.temp.name)/'pool.json').read_text())
        self.assertEqual(data['fish_z'],.3); self.assertEqual(data['beacons'][0]['z'],.6)
        self.assertEqual(data['beacons'][1]['z'],0)

    def test_reverse_calibration_preserves_forward_values(self):
        self.test_pool_calibration_captures_all_and_saves(reverse=True)

    def test_pool_calibration_captures_all_and_saves(self,reverse=False):
        w=self.w; w.mode='reverse_ble' if reverse else 'ble'; points=calibration_positions(w.layout_data); results=[]
        for point in points:
            readings={}
            for anchor in w.layout_data['beacons']:
                distance=math.hypot(point['x']-anchor['x'],point['y']-anchor['y'])
                readings[anchor['id']]={'rssi':-62-22*math.log10(distance),'spread':1,'count':20}
            results.append((readings,{}))
        w.task=lambda run,done:done(run(),'')
        w.pool_calibration_dialog(); panel=w.overlays[-1]
        capture=next(b for b in panel.findChildren(QPushButton) if b.text()=='Capture all')
        with patch('deck_native.exchange',return_value='ok BLE mode'),patch('deck_server.capture_calibrations',side_effect=results):
            for _ in points: capture.click()
        save=next(b for b in panel.findChildren(QPushButton) if b.text()=='Save 5 beacons')
        self.assertTrue(save.isEnabled()); save.click()
        self.assertFalse(w.calibrating)
        data=json.loads((Path(self.temp.name)/'pool.json').read_text())
        for anchor in data['beacons']:
            prefix='reverse_' if reverse else ''
            self.assertAlmostEqual(anchor[prefix+'rssi1m'],-62); self.assertAlmostEqual(anchor[prefix+'exponent'],2.2)
            if reverse: self.assertEqual(anchor['rssi1m'],-59)

    def test_position_or_rejection_reason_appears_on_both_pages(self):
        w=self.w
        w.on_robot('status','state=ble control=ble beacons=1:-60:0','')
        w.tick()
        self.assertIn('Collecting samples',w.position_label.text())
        self.assertEqual(w.drive_position_label.text(),w.position_label.text())
        self.assertTrue(w.drive_position_label.isVisible())
        w.position={'valid':True,'x':.75,'y':.25}; w.tick()
        self.assertIn('X 0.75 · Y 0.25',w.drive_position_label.text())
        w.position={'valid':False,'reason':'Beacon positions are collinear'}; w.tick()
        self.assertEqual(w.drive_position_label.text(),'Beacon positions are collinear')
        w.mode='manual'; w.show_mode(); w.tick()
        self.assertFalse(w.drive_position_label.isVisible())
        self.assertIn('Scan off',w.position_label.text())

    def test_auto_modes_apply_selected_power_instead_of_last_stick_value(self):
        w=self.w; w.strength.setValue(60); w.frequency.setValue(30)
        for mode in ('tag','yellow','ble'):
            w.set_mode(mode)
            self.assertEqual(w.link.calls[-1],f'{mode} 60 3.0')
        w.mode='tag'; w.strength.setValue(45); w.send_auto_power()
        self.assertEqual(w.link.calls[-1],'autopower 45 3.0')
        before=len(w.link.calls); w.mode='manual'; w.send_auto_power()
        self.assertEqual(len(w.link.calls),before)

    def test_power_buttons_save_and_rearm_at_neutral(self):
        w=self.w; w.tick(); w.gamepad.state=(0.,-.58,set(),True); w.tick()
        w.power_modes['frequency'].click()
        self.assertEqual(w.link.calls[-1],'standby')
        w.last_move=0; w.tick(); self.assertEqual(w.link.calls[-1],'standby')
        w.gamepad.state=(0.,0.,set(),True); w.tick()
        w.gamepad.state=(0.,-.58,set(),True); w.last_move=0; w.tick()
        self.assertEqual(w.link.calls[-1],'drive 45 1.2 0')
        import json
        self.assertEqual(json.loads((Path(self.temp.name)/'native.json').read_text())['power_mode'],'frequency')
        w.mode='yellow'; w.show_mode()
        self.assertFalse(w.power_modes['frequency'].isVisible())

    @classmethod
    def setUpClass(cls): cls.app=QApplication.instance() or QApplication([])

    def setUp(self):
        self.temp=tempfile.TemporaryDirectory()
        self.w=Flapper(Path(self.temp.name),preview=True)
        self.w.timer.stop(); self.w.link.close(); self.w.link=FakeLink()
        self.w.gamepad=FakePad(); self.w.show(); self.app.processEvents()
        self.w.active=True
        self.w.on_robot('connect','state=standby control=manual beacons= trim=0 reverse=0','')

    def tearDown(self): self.w.close(); self.temp.cleanup()

    def test_mouse_stick_gamepad_dpad_and_stop(self):
        w=self.w; w.swim.setFocus(); self.app.processEvents(); w.tick()
        w.gamepad.state=(.6,-1,set(),True); w.tick()
        self.assertIn('drive 45 2.5 60',w.link.calls)
        w.gamepad.state=(0.,0.,set(),False); w.tick()
        self.assertEqual(w.link.calls[-1],'standby')
        w.last_move=0; w.gamepad.state=(0.,0.,set(),True); w.tick()
        w.gamepad.state=(0.,0.,{'a'},True); w.tick()
        self.assertEqual(w.link.calls[-1],'drive 45 2.5 0')
        w.gamepad.state=(0.,0.,{'b'},True); w.tick()
        self.assertEqual(w.link.calls[-1],'standby')
        w.gamepad.state=(0.,0.,set(),True); w.tick()
        QTest.mousePress(w.swim,Qt.LeftButton); w.last_move=0; w.tick()
        self.assertEqual(w.link.calls[-1],'drive 45 2.5 0')
        QTest.mouseRelease(w.swim,Qt.LeftButton); w.tick()
        self.assertEqual(w.link.calls[-1],'standby')
        w.nav[0].setFocus(); w.navigate('right')
        self.assertIs(self.app.focusWidget(),w.nav[1])
        w.gamepad.state=(0.,0.,{'a'},True); w.tick()
        self.assertEqual(w.page,1)
        w.set_page(2); w.trim.setFocus(); w.navigate('right')
        self.assertEqual(w.trim.value(),1)
        QTest.mouseClick(w.nav[0],Qt.LeftButton); self.assertEqual(w.page,0)

    def test_touch_navigation_above_open_panel(self):
        from PySide6.QtGui import QInputDevice
        w=self.w; w.pool_dialog(); self.app.processEvents()
        position=w.nav[1].rect().center()
        self.assertIs(w.childAt(w.nav[1].mapTo(w,position)),w.nav[1])
        self.app.setAttribute(Qt.AA_SynthesizeMouseForUnhandledTouchEvents,False)
        try:
            device=QTest.createTouchDevice(QInputDevice.DeviceType.TouchScreen)
            QTest.touchEvent(w.nav[1],device).press(0,position,w.nav[1]).commit()
            QTest.touchEvent(w.nav[1],device).release(0,position,w.nav[1]).commit()
            self.app.processEvents()
            self.assertEqual(w.page,1); self.assertEqual(w.overlays,[])
        finally: self.app.setAttribute(Qt.AA_SynthesizeMouseForUnhandledTouchEvents,True)

    def test_update_check_panel_fits_and_includes_all_beacons(self):
        w=self.w; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.updates_dialog(); self.app.processEvents()
        result={'heading':'GitHub abc123','app':'Up to date','devices':[('Fish',None,'Update available')]+[(f'Beacon {i}',i,'Unreachable / asleep') for i in range(1,6)]}
        pending[0][1](result,''); self.app.processEvents()
        panel=w.overlays[-1]
        self.assertTrue(w.rect().contains(panel.panel.geometry()))
        from PySide6.QtWidgets import QPushButton,QLabel
        next(b for b in panel.findChildren(QPushButton) if b.text()=='Next').click()
        self.assertIn('Beacon 5',[v.text() for v in panel.findChildren(QLabel)])

    def test_touch_hold_releases_outside_button(self):
        from PySide6.QtGui import QInputDevice
        w=self.w; device=QTest.createTouchDevice(QInputDevice.DeviceType.TouchScreen)
        QTest.touchEvent(w.swim,device).press(0,w.swim.rect().center(),w.swim).commit()
        self.app.processEvents(); self.assertTrue(w.swim_held)
        QTest.touchEvent(w.swim,device).release(0,QPoint(-10,-10),w.swim).commit()
        self.app.processEvents(); self.assertFalse(w.swim_held)

    def test_app_update_without_fish_or_with_stale_connection(self):
        from unittest.mock import Mock
        w=self.w; w.perform_update=Mock(); w.connected=False
        w.update_app(); w.perform_update.assert_called_once()
        self.assertNotIn('standby',w.link.calls)
        w.updating=False; w.connected=True; w.telemetry.received-=5
        w.update_app(); self.assertEqual(w.perform_update.call_count,2)

    def test_app_update_stops_a_live_fish_first(self):
        from unittest.mock import Mock
        w=self.w; w.perform_update=Mock(); w.update_app()
        self.assertEqual(w.link.calls[-1],'standby'); w.perform_update.assert_not_called()
        w.on_robot('update-stop','ok standby',''); w.perform_update.assert_called_once()

    def test_beacons_pagination_no_scroll_and_stale(self):
        w=self.w; w.count.setValue(16); w.set_page(1); self.app.processEvents()
        self.assertEqual(w.size().width(),1280); self.assertEqual(w.size().height(),800)
        w.on_robot('status','state=beacon control=ble beacons=1:-48:0,2:-57:0,3:-62:0,4:-53:0,5:-69:0','')
        w.render_beacons(); self.assertEqual(w.visibility.text(),'5 / 16 visible')
        self.assertEqual(w.beacon_rows[0][3].text(),'-48 dBm')
        w.change_beacon_page(1); self.assertEqual(w.beacon_rows[0][1].text(),'7')
        w.change_beacon_page(1); self.assertEqual(w.beacon_rows[0][1].text(),'13')
        w.telemetry.received-=4; w.render_beacons(); self.assertEqual(w.visibility.text(),'0 / 16 visible')
        w.count.setValue(5); self.assertEqual(len(w.layout_data['beacons']),5)
        self.assertTrue((Path(self.temp.name)/'pool.json').exists())

    def test_focus_loss_stops_and_no_drive_in_settings(self):
        w=self.w; w.tick(); w.gamepad.state=(0.,-1,set(),True); w.tick()
        w.app_state(Qt.ApplicationInactive)
        self.assertEqual(w.link.calls[-1],'standby')
        w.active=True; w.set_page(2); before=len(w.link.calls); w.tick()
        self.assertEqual(len(w.link.calls),before)

    def test_rssi_dot_changes_without_changing_held_number(self):
        from PySide6.QtWidgets import QFrame
        w=self.w; w.set_page(1)
        w.on_robot('status','state=beacon control=ble beacons=1:-48:0',''); w.render_beacons()
        group,_,_,value=w.beacon_rows[0]; dot=group.findChild(QFrame,'rssiDot')
        self.assertEqual(dot.accessibleName(),'Fresh signal')
        rssi,seen=w.telemetry.display_readings[1]
        w.on_robot('status','state=beacon control=ble beacons=','')
        w.telemetry.display_readings[1]=(rssi,seen-3); w.render_beacons()
        self.assertEqual(value.text(),'-48 dBm')
        self.assertEqual(dot.accessibleName(),'Last received signal')
        w.telemetry.display_readings[1]=(rssi,seen-11); w.render_beacons()
        self.assertEqual(dot.accessibleName(),'Signal lost')
        self.assertEqual(value.text(),'—')

    def test_live_motion_and_stale_indicator(self):
        w=self.w
        w.on_robot('status','state=tag control=tag motion=left action=right bias=0','')
        self.assertEqual(w.state_label.text(),'Turning left')
        w.on_robot('status','state=beacon control=ble motion=stopped homing=signal_lost','')
        self.assertEqual(w.state_label.text(),'Stopped')
        w.telemetry.received-=4; w.tick()
        self.assertEqual(w.state_label.text(),'Motion —')

    def test_panels_and_selectors_share_main_window(self):
        w=self.w; w.pool_dialog(); self.app.processEvents()
        panel=w.overlays[-1]
        self.assertFalse(panel.isWindow()); self.assertIs(panel.window(),w)
        self.assertEqual(panel.geometry(),w.rect())
        self.assertEqual([x for x in self.app.topLevelWidgets() if x.isVisible()],[w])
        w.navigate('down'); self.assertTrue(panel.isAncestorOf(self.app.focusWidget()))
        w.gamepad.state=(0.,-1,{'y','rt'},True); before=(w.strength.value(),w.frequency.value()); w.tick()
        self.assertEqual((w.strength.value(),w.frequency.value()),before)
        self.assertFalse(any(c.startswith('drive ') for c in w.link.calls))
        w.gamepad.state=(0.,0.,{'b'},True); w.tick(); self.assertFalse(w.overlays)
        w.target.showPopup(); self.app.processEvents()
        self.assertIs(w.overlays[-1].window(),w)
        w.overlays[-1].reject()

    def test_live_tuning_shortcuts_and_saved_values(self):
        w=self.w; w.swim.setFocus(); w.tick()
        w.gamepad.state=(0.,-1,{'y','rt'},True); w.tick()
        self.assertEqual((w.strength.value(),w.frequency.value()),(50,26))
        self.assertEqual(w.link.calls[-1],'drive 50 2.6 0')
        # Hold-to-repeat, without moving focus away from Swim.
        w.adjust_repeat.update(y=0,rt=0); w.last_move=0; w.tick()
        self.assertEqual(w.link.calls[-1],'drive 55 2.7 0')
        self.assertIs(self.app.focusWidget(),w.swim)
        w.gamepad.state=(0.,0.,set(),True); w.tick()
        w.gamepad.state=(0.,0.,{'x','lt'},True); w.tick()
        self.assertEqual((w.strength.value(),w.frequency.value()),(50,26))
        w.save()
        import json
        saved=json.loads((Path(self.temp.name)/'native.json').read_text())
        self.assertEqual((saved['strength'],saved['frequency']),(50,2.6))

    def test_vision_panels_fit_and_send_settings(self):
        from PySide6.QtWidgets import QPushButton
        w=self.w
        for mode,method,prefix in [('tag',w.detection_dialog,'tagmap '),('yellow',w.detection_dialog,'min '),
                                   ('yellow',w.yellow_color_dialog,'yellowcolor '),('tag',w.camera_dialog,'camera ')]:
            w.mode=mode; w.show_mode(); method(); self.app.processEvents()
            panel=w.overlays[-1]
            self.assertTrue(w.rect().contains(panel.panel.geometry()))
            apply=next(b for b in panel.findChildren(QPushButton) if b.text()=='Apply + save')
            self.assertTrue(panel.rect().contains(apply.mapTo(panel,QPoint(0,apply.height()))))
            apply.click()
            self.assertTrue(any(c.startswith(prefix) for c in w.link.calls))
            self.assertEqual(w.link.calls[-1],'save')
            if prefix=='tagmap ':
                self.assertIn('tagmirror 0',w.link.calls)
                self.assertIn('tagflip 1',w.link.calls)
            if prefix=='min ':
                self.assertIn('yellowmirror 0',w.link.calls)
                self.assertIn('yellowflip 0',w.link.calls)

    def test_turn_without_forward_and_steering_mode(self):
        w=self.w; w.tick(); w.gamepad.state=(1.,0.,set(),True); w.tick()
        self.assertEqual(w.link.calls[-1],'drive 45 2.5 100')
        w.set_steering_mode('amp')
        self.assertEqual(w.link.calls[-3:],['standby','mode amp','save'])

    def test_camera_retry_survives_transient_status_loss(self):
        w=self.w; pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.on_robot('status','state=tag control=tag boot_id=one reset=power_on','')
        w.on_robot('status','','timeout'); self.assertTrue(w.connected)
        w.tick(); self.assertEqual(len(pending),1)
        w.tick(); self.assertEqual(len(pending),1)
        pending[0][1](None,'timeout')
        self.assertEqual(w.camera.text(),'Camera reconnecting…')
        w.tick(); self.assertEqual(len(pending),1)
        w.camera_retry_at=0; w.tick(); self.assertEqual(len(pending),2)
        w.mode='manual'; w.show_mode(); pending[1][1](None,'late error')
        self.assertEqual(w.mode,'manual')
        w.on_robot('status','state=standby control=manual boot_id=two reset=brownout','')
        self.assertIn('brownout',w.notice.text())

    def test_beacon_power_loads_actual_value_and_changes_it(self):
        from unittest.mock import patch
        from PySide6.QtWidgets import QPushButton
        from deck_native import InlineChoice
        w=self.w; w.beacon_addresses={'1':{'ip':'192.168.8.113','mac':'ABC'}}
        pending=[]; w.task=lambda run,done:pending.append((run,done))
        w.beacon_dialog(1); self.app.processEvents(); panel=w.overlays[-1]
        self.assertTrue(w.rect().contains(panel.panel.geometry()))
        apply=next(b for b in panel.findChildren(QPushButton) if b.text()=='Set power')
        self.assertFalse(apply.isEnabled())
        pending[0][1]({'tx_actual':'6'},'')
        choice=panel.findChild(InlineChoice); self.assertEqual(choice.currentData(),6)
        choice.setCurrentIndex(choice.findData(-3)); apply.click()
        with patch('deck_native.set_beacon_power',return_value={'tx_actual':'-3'}) as change:
            result=pending[1][0](); change.assert_called_once_with(1,w.beacon_addresses['1'],-3)
        pending[1][1](result,''); self.assertTrue(apply.isEnabled())


if __name__=='__main__': unittest.main()
