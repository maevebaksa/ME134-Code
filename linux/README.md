# Flapper Deck — Linux / SteamOS

Native SDL gamepad controller for the existing ME134 XIAO ESP32S3 robot. No Android emulator, root access, system package changes, or MATLAB required.

## 1. Update robot firmware

The existing firmware turns the camera off during manual control. This branch adds two explicit controller modes (`deck` and `manualcam`), without changing the original Android client or its legacy commands.

From the repository root on a computer with PlatformIO and the robot connected by USB:

```sh
git switch steam-deck-linux
pio run -e xiao_esp32s3 -t upload
```

The saved Wi-Fi and tuning configuration is not intentionally erased. Do not erase flash. The new controller requires the new firmware for manual driving; existing camera modes remain compatible.

## 2. Install on Steam Deck

In Desktop Mode, download/clone this branch and open Konsole in the repository:

```sh
git clone -b steam-deck-linux https://github.com/maevebaksa/ME134-Code.git
cd ME134-Code
bash linux/run.sh
```

This creates a Python virtual environment under your home directory and installs pygame-ce on first launch. Internet access is needed for setup. The repository is private; use your authorized GitHub credentials. Alternatively, download the branch ZIP while signed into GitHub and extract it.

For a dependency-bundled executable, download the Linux artifact from the **Steam Deck build** GitHub Actions workflow when it passes. Unzip it and run:

```sh
chmod +x FlapperDeck
./FlapperDeck --fullscreen
```

The executable is built on Ubuntu 22.04 for x86-64 Linux. Actual SteamOS compatibility still requires device testing.

Add `FlapperDeck` to Steam as a non-Steam game in Desktop Mode, then use Gaming Mode and the **Gamepad** controller template (not keyboard/mouse). Set launch options to `--fullscreen`. For the source version, add `/usr/bin/bash` as the non-Steam game with launch options `"/absolute/path/ME134-Code/linux/run.sh" --fullscreen`.

Connect the Deck and robot to the same Wi-Fi/hotspot. Click Find or press Start, then select the correct discovered IP. Discovery runs for 12 seconds; if the network blocks broadcast, type the robot IP and select Connect. Steam+X opens the Deck's on-screen keyboard when necessary. In Desktop Mode, use the trackpad/touchscreen for the IP field; Steam Input must expose a gamepad for physical controls.

## Controls

| Deck input | Action |
|---|---|
| A | Manual drive with live camera |
| X | Manual drive, camera off (lower power) |
| RB + RT | Hold RB to enable; squeeze RT for variable motor strength |
| Left stick horizontal | Bias/steering; centered = straight |
| Release RB or RT | Stop motor; retain manual camera mode |
| B | Stop and leave current mode, including autonomous modes |
| Y | AprilTag autonomous mode + video |
| LB | Yellow-square autonomous mode + video |
| D-pad up/down | Frequency ±0.5 Hz |
| D-pad left/right | Maximum strength ±5% |
| Start | Find robots |
| Back/View | Wake (retries up to 30 seconds; B cancels) |
| Touchscreen | Connect, mode buttons, save, steering flip, sleep |
| Esc | Quit; Space | Stop |

Choose A/X explicitly to arm manual control. Release RB after selecting a mode and then press again. On network loss or controller disconnect, reselect manual mode to drive again.

The video is the robot's onboard MJPEG stream (port 81), displayed inside the controller UI. Separate HTTP threads keep video I/O out of the UDP command path. Yellow tracking telemetry and AprilTag outlines/distance/yaw are drawn when available. Stale video is replaced by a reconnecting message. Manual video uses the yellow-mode camera pipeline with the autonomous motor callback disabled, so image detection cannot steer the robot.

## Safety and protocol

UDP port 4210; new firmware commands:

- `deck`: stop, select gamepad mode with camera off.
- `manualcam`: stop, select gamepad mode with camera on.
- `drive <bias -100..100> <strength 0..100>`: atomically apply steering and motor PWM strength for controller mode only. Zero strength stops. The configured frequency and bias type are preserved.
- `status`: reports `control=deck|manualcam` and `driving=0|1` in these modes.

Drive packets are sent at 10 Hz while RB and RT are held. The firmware checks for a 750 ms packet timeout or Wi-Fi loss and stops the motor. The app also disarms on focus loss, disconnect, or loss of replies. This watchdog is specifically for the two new manual modes; autonomous and legacy behavior is unchanged. The UDP protocol is unauthenticated, so use only a trusted network.

## Test before operating in water

1. Secure the robot with the tail clear. Confirm B, RB release, RT release, controller disconnect and Wi-Fi loss stop motion. Measure watchdog timing; do not assume an untested build is safe.
2. Check left/right and use Flip steering if required.
3. A: confirm live video continues while swimming and when stopping with RB/RT.
4. Y/LB: check the correct target overlay and stop with B.
5. Confirm Android app still works with its original commands.
6. If video is unavailable, check `http://ROBOT_IP:81/stream` while in a camera mode.

The actual hardware and Steam Deck were not available for testing during development.
