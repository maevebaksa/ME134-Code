# ME134 flapping robot controller (XIAO ESP32S3, PlatformIO)

Wireless control over Wi-Fi UDP with four modes: Manual, AprilTag, Yellow square, and BLE beacon homing.

The Steam Deck app is native Qt/SDL: three fixed screens, direct gamepad/D-pad
input, trackpad mouse controls, and live beacon RSSI. Existing installations:
`git pull --ff-only origin main`, then `bash tools/install_deck.sh`.

See [Steam Deck, beacon and pool setup](STEAM_DECK.md) for the Steam Deck controller, saved straight-swimming trim and steering reversal, pool dimensions and beacon coordinates, shared Wi-Fi setup, WROOM-32E / C6 beacon firmware builds, and Android updates.

## Build / flash

```
pio run -t upload
pio device monitor
```

Uses the pioarduino platform (Arduino core 3.x) because the reference code uses the `ledcAttach()` API.

## Wiring (same as the reference sketches)

| Signal | XIAO pin |
|---|---|
| H-bridge IN1 | D0 |
| H-bridge IN2 | D1 |
| H-bridge EEP (HIGH = awake) | D9 |

## First-time Wi-Fi setup

1. Power the board. With no saved network it opens the portal automatically.
   (Any time later: press **BOOT** within 2 s of power-up/reset, or send the UDP command `portal`. Don't hold BOOT *through* reset, that enters the bootloader.)
2. Join Wi-Fi **Flapper-Setup**, password **flapper1234**. A captive page opens (or browse to `http://192.168.4.1`).
3. Tap **Scan networks**, choose your network, enter the password. Use the class IP from the Canvas IP_assignment sheet with **static IP** ticked (gateway is the router, normally `192.168.0.1`). Static IP is the biggest single power saver, it skips DHCP on every reconnect.
4. Use the Flap/Stop buttons and sliders to tune strength, frequency and bias live, then **Save & reboot**.

The portal closes itself after 5 minutes and the robot deep-sleeps and retries.

## States

| State | What it does | Power |
|---|---|---|
| `flap` | Drives the H-bridge | motor-dominated |
| `standby` | Motors off, H-bridge asleep (EEP low), Wi-Fi modem sleep + automatic CPU light sleep. Replies within about a beacon interval | low (mA range) |
| `sleep` | Deep sleep. Wakes every `poll` seconds (default 10), reconnects with cached channel/BSSID, listens ~1 s, sleeps again | ~10 µA asleep, plus a short Wi-Fi burst per poll |

Tip: set the router's DTIM interval to 3 or more, for lower standby current.

## UDP commands (port 4210)

Plain text, case-insensitive. The robot replies to the sender.

| Command | Action |
|---|---|
| `1` / `flap` | Flap |
| `2` / `standby` / `stop` | Stop motors, stay connected |
| `3` / `sleep` | Deep sleep |
| `4` / `wake` | Leave sleep, go to standby |
| `bias <-100..100>` | Negative = left, positive = right. Also `left N`, `right N`, `center` |
| `mode time` / `mode amp` | Bias shifts stroke time (default) or stroke strength |
| `strength <0..100>` | PWM duty % |
| `freq <hz>` | Flap cycles per second (2.5 = the reference 200 ms + 200 ms) |
| `poll <s>` | Deep-sleep wake interval (longer = less power, slower wake) |
| `save` | Store current tuning to flash |
| `status` | Reply with state, tuning, RSSI, IP |
| `portal` / `reboot` | Open setup portal / restart |

Runtime tuning changes survive deep sleep but are only written to flash by `save` (or the portal).

A sleeping robot only listens briefly, so use the helper, which repeats until it gets an answer:

```
python tools/send.py 192.168.0.50 wake
python tools/send.py 192.168.0.50 flap
python tools/send.py 192.168.0.50 "bias -30"
```

From MATLAB, run `matlab/robot_gui.m` (`robot_gui("192.168.0.50")`): buttons for Flap / Standby / Sleep / Wake, sliders for strength, frequency and bias, and a log. Commands to a sleeping robot are retried automatically until it answers.

## How bias works

One stroke is IN1 ("left" stroke), the other IN2 ("right" stroke). In `time` mode bias shifts the dwell time between them (frequency unchanged). In `amp` mode the opposite stroke is weakened instead. If left/right come out reversed on your robot, negate the bias or swap the IN1/IN2 wires.

## Power-saving choices

- CPU 80 MHz, automatic light sleep, Wi-Fi modem sleep in standby/flap
- Main loop blocks on a queue (event-driven UDP via AsyncUDP), no polling
- PWM peripheral is detached whenever not flapping so light sleep is allowed
- H-bridge held asleep (EEP low) except while flapping; pins latched through deep sleep
- Deep-sleep polling with cached BSSID/channel and static IP for ~sub-second reconnects
- Web server and AP exist only while the portal is open

## Control modes: Manual / yellow square / AprilTag / BLE

Switch at will with a UDP command, the buttons on the video pages, or the **Control mode** card in the Android app:

| Mode | Command | Camera | What drives the tail |
|---|---|---|---|
| Manual | `udp` | **off** (lowest power) | you: `flap`, `standby`, `sleep`, `wake`, bias, strength, freq |
| Yellow square | `yellow` (or `track`, `5`) | on, locked | size of the yellow square |
| AprilTag | `tag` (`6`) | on | ID of the tag in view |
| BLE | `ble`, then `beacon N` | off | Experimental signal-strength homing toward beacon N |

Any manual command (`flap`, `standby`, `sleep`, ...) also leaves a camera mode and switches the camera off.
`status` reports `control=manual|yellow|tag|ble`. `boot udp|yellow|tag` then `save` picks the mode a power-up starts in.

## Milestone 6/7: camera modes (XIAO ESP32S3 Sense, OV3660)

Both modes serve live video over Wi-Fi: `http://<robot-ip>/` (page with status + controls), `http://<robot-ip>:81/stream`
(raw MJPEG for a browser, VLC or OpenCV), `/status` (JSON), `/capture` (one JPEG). Desktop overlay viewer:
`python tools/view.py <robot-ip>`. The camera, web servers and 240 MHz CPU only run while a camera mode is active.
Pick the mode a power-up starts with `boot standby|track|tag` then `save` (default: `tag`).

**`track` (5), yellow square.** Tail frequency falls linearly from `fmax` (square just visible, `min` % of the view)
to `fmin` at `slowarea` % (default 10), stays slow up to `stoparea` % (default 50) and then the tail stops completely.
No square for 0.5 s also stops it. Detection uses color and square shape, with automatic camera exposure, gain and white balance. Size/rate controls: `fmax`, `fmin`, `min`, `slowarea`, `stoparea`, `save`. `selftest` exercises synthetic detection scenes. Earlier commands such as `calibrate`, `whitecal`, `lock`, `hue` and `gains` are not implemented in this detector.

**`tag` (6), AprilTag tag36h11** (library: raspiduino/apriltag-esp32). Default actions: ID 1 flap, ID 2 turn right,
ID 3 turn left, ID 4 stop (`tagmap 1 2 3 4`, `-1` = unused). Turning is flapping with a `tagturn` bias (default 60).
The last action is held `taghold` ms (2500) after the tag disappears, then the tail stops. A stop tag always wins; with
several tags the biggest one wins. Pose per tag (up to 4): distance, camera position x/y/z in the tag's frame (m) and
yaw/pitch/roll (deg), shown on the page, in `/status` and in the UDP `status` reply. Set `tagsize <cm>` (the provided
PDF prints a 17.27 cm black square at 100 % scale) and calibrate the focal length once with the tag straight on at a
known distance: `calibtag <cm>`. `tagdecimate 4` is about twice as fast but misses small/far tags, `tagflip 0|1` flips the image.

## Android app

`android/` is a native Kotlin / Jetpack Compose app (Material 3, dynamic colour, dark mode): mode tiles (Flap / Standby / Sleep / Wake), steering slider with Left / Center / Right, strength and frequency sliders, a **Find** button that discovers the robot by UDP broadcast (handy because hotspot IPs change), poll interval, Save tuning, Wi-Fi portal, flip-left/right, and a log.

Build (needs JDK 17+ and the Android SDK; set `sdk.dir` in `android/local.properties`):

```
cd android
gradlew.bat assembleDebug
```

The APK lands in `android/app/build/outputs/apk/debug/app-debug.apk`. Sideload it: copy to the phone and open it (allow "install unknown apps"), or `adb install -r app-debug.apk`.
