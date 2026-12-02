import unittest
from flapper_deck import steering, throttle, parse_status, valid_ip

class Controls(unittest.TestCase):
    def test_steering(self):
        self.assertEqual(steering(-1), -100)
        self.assertEqual(steering(1), 100)
        self.assertEqual(steering(.1), 0)
        self.assertEqual(steering(-.1), 0)
        self.assertEqual(steering(2), 100)

    def test_throttle(self):
        self.assertEqual(throttle(0, 45), 0)
        self.assertEqual(throttle(.05, 45), 0)
        self.assertEqual(throttle(1, 45), 45)
        self.assertEqual(throttle(2, 100), 100)

    def test_status(self):
        self.assertEqual(parse_status("state=manualcam control=manualcam driving=0")["driving"], "0")
        self.assertEqual(parse_status("oops strength=45")["strength"], "45")

    def test_ipv4(self):
        self.assertTrue(valid_ip("192.168.0.110"))
        for x in ("", "http://example.com", "255.255.255.255", "127.0.0.1", "224.0.0.1"):
            self.assertFalse(valid_ip(x))

if __name__ == "__main__":
    unittest.main()
