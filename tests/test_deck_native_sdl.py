"""Use SDL's real virtual device API, not mocked button polling."""
import ctypes
import os
os.environ['SDL_VIDEODRIVER']='dummy'
import sys
import unittest
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from deck_native import Gamepad
import pygame


class SDLTests(unittest.TestCase):
    def test_virtual_controller_axes_dpad_buttons_and_detach(self):
        dll=Path(pygame.__file__).parent/'SDL2.dll'
        if not dll.exists(): self.skipTest('Windows SDL virtual-device harness')
        pad=Gamepad(); sdl=ctypes.CDLL(str(dll))
        sdl.SDL_JoystickAttachVirtual.argtypes=[ctypes.c_int]*4
        sdl.SDL_JoystickAttachVirtual.restype=ctypes.c_int
        index=sdl.SDL_JoystickAttachVirtual(1,6,15,1)
        self.assertGreaterEqual(index,0)
        sdl.SDL_JoystickOpen.argtypes=[ctypes.c_int]; sdl.SDL_JoystickOpen.restype=ctypes.c_void_p
        stick=sdl.SDL_JoystickOpen(index)
        sdl.SDL_JoystickSetVirtualAxis.argtypes=[ctypes.c_void_p,ctypes.c_int,ctypes.c_int16]
        sdl.SDL_JoystickSetVirtualButton.argtypes=[ctypes.c_void_p,ctypes.c_int,ctypes.c_uint8]
        sdl.SDL_JoystickClose.argtypes=[ctypes.c_void_p]
        try:
            # Include all local devices, including the slot-0 mouse emulator.
            _,_,_,attached=pad.sample()
            self.assertTrue(attached); self.assertTrue(pad.mapped)
            pad.select(pygame.joystick.Joystick(index).get_guid()); pad.sample()
            sdl.SDL_JoystickSetVirtualAxis(stick,0,16000)
            sdl.SDL_JoystickSetVirtualAxis(stick,1,-32768)
            sdl.SDL_JoystickSetVirtualButton(stick,0,1)
            sdl.SDL_JoystickSetVirtualButton(stick,11,1)
            x,y,buttons,attached=pad.sample()
            self.assertAlmostEqual(x,16000/32768)
            self.assertEqual(y,-1); self.assertIn('a',buttons); self.assertIn('up',buttons)
            sdl.SDL_JoystickSetVirtualButton(stick,2,1)
            sdl.SDL_JoystickSetVirtualButton(stick,3,1)
            sdl.SDL_JoystickSetVirtualAxis(stick,4,32767)
            sdl.SDL_JoystickSetVirtualAxis(stick,5,32767)
            _,_,buttons,_=pad.sample()
            self.assertTrue({'x','y','lt','rt'}.issubset(buttons))
            sdl.SDL_JoystickDetachVirtual(index)
            x,y,buttons,attached=pad.sample()
            self.assertFalse(attached); self.assertEqual((x,y,buttons),(0,0,set()))
        finally:
            sdl.SDL_JoystickClose(stick)
            if pad.device: pad.device.quit()


if __name__=='__main__': unittest.main()
