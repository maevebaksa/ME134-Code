import os
os.environ['QT_QPA_PLATFORM']='offscreen'
import sys
import tempfile
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from PySide6.QtWidgets import QApplication
from deck_native import Flapper


class PanelTests(unittest.TestCase):
    def test_submenus_stay_below_navigation_at_deck_sizes(self):
        app=QApplication.instance() or QApplication([])
        with tempfile.TemporaryDirectory() as folder:
            w=Flapper(Path(folder),preview=True); w.timer.stop(); w.show(); app.processEvents()
            try:
                for size in ((1280,800),(1000,680)):
                    w.resize(*size); app.processEvents()
                    for open_panel in (lambda:w.beacon_dialog(1),w.pool_dialog,w.pool_calibration_dialog):
                        w.connected=True; w.mode='ble'; open_panel(); app.processEvents()
                        panel=w.overlays[-1]
                        bottom=max(b.mapTo(w,b.rect().bottomLeft()).y() for b in w.nav)
                        self.assertGreater(panel.panel.mapTo(w,panel.panel.rect().topLeft()).y(),bottom)
                        self.assertLess(panel.panel.mapTo(w,panel.panel.rect().bottomLeft()).y(),w.height())
                        panel.reject(); app.processEvents()
            finally: w.close()

if __name__=='__main__': unittest.main()
