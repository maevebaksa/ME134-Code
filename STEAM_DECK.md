# Steam Deck, BLE beacons and pool setup

The fish firmware, Steam Deck controller and Android app expose four control modes:

| Mode | Command | Behavior |
|---|---|---|
| Manual | `manual` (legacy `udp` works) | Camera and BLE off; manual tail control |
| AprilTag | `tag` | Camera reads tag36h11 IDs and executes the mapped action |
| Yellow square | `yellow` | Camera slows/stops the tail according to square area |
| BLE | `ble` | Camera off, scans beacons; motors stay stopped until a destination is selected |

The native Deck app additionally offers **Reverse BLE** (`reverse_ble`) for
beacon-side RSSI measurement, homing, and independently calibrated XY estimates.

`standby` / `stop` always cancels autonomous control and stops the tail. `beacon N`
selects beacon 1–16 and starts experimental RSSI homing. `ble` cancels homing while
keeping the scanner active. BLE selection and arrival threshold are not saved to
the fish's flash and do not automatically resume after reset.

## Build and flash

From the repository root:

```sh
pio run -e xiao_esp32s3 -t upload
# Your replacement ESP32-WROOM-32E positioning beacons:
pio run -e esp32_wroom32e_beacon -t upload
# The earlier Seeed XIAO ESP32-C6 beacons remain supported:
pio run -e xiao_esp32c6_beacon -t upload
```

Specify `--upload-port` if more than one board is plugged in. The S3 build retains
the existing D0/D1/D9 motor wiring. Beacon builds do not compile motor or camera code.
Choose the build matching your actual beacon board; no hardware has been flashed by this change.
The XIAO-C6 and WROOM-32E targets use the 4 MB `min_spiffs` partition layout: two 1.875 MB app
slots, so the combined Wi-Fi/BLE firmware fits. Flash through PlatformIO over USB
to install the matching partition table as well as the application.

## Shared Wi-Fi information

Fish and beacon targets read `src/secrets.h` when present, using the existing `KNOWN_NETWORKS`
format in `src/secrets.example.h`. The file stays git-ignored. `DEFAULT_WIFI_SSID`
and `DEFAULT_WIFI_PASS` are also supported. They then try the saved setup network
if its SSID is not already in the shared list. With no saved SSID, they use the
existing network defaults from `src/settings.h`.

No ignored `secrets.h` was included in the GitHub checkout. Network credentials
stored only in an already-flashed fish's NVS cannot be recovered from GitHub.
Put any additional networks in the shared secrets file before building both targets.
Beacons always use DHCP, even if the shared list gives the fish a static IP; multiple
boards must not claim the same address.

The WROOM-32E beacon target uses `esp32dev`, a 4 MB flash layout and USB-to-UART
uploading. It needs no PSRAM, camera, or GPIO wiring beyond the development board's
normal power/USB connection. It does not use the C6 native USB flags. Select the
USB serial port with `--upload-port` if needed; on development boards without
automatic download reset, hold BOOT during the start of upload. This target is for
a WROOM-32E module mounted on a development board, not a bare module wired directly
to USB. Larger-flash modules can use this same 4 MB layout.

WROOM beacon BLE power is limited to -12 through +9 dBm; use 3 dB steps. `/status`
also reports `tx_actual`, the radio's applied advertising power. After replacing
C6 boards, give each WROOM beacon its previous unique ID and **repeat RSSI
calibration**: different antennas and radios change signal-to-distance readings.
The Wi-Fi setup page, shared networks, discovery port and BLE protocol are the same.

Each awake beacon broadcasts BLE even while Wi-Fi is unavailable. After unsuccessful
connection attempts it opens `FishBeacon-<id>-<chip suffix>`, password `flapper1234`,
with setup at `http://192.168.4.1`. Its normal Wi-Fi IP also serves the setup page.
The page configures and saves ID, transmit power, and an additional Wi-Fi network.
The scan endpoint shows nearby SSIDs and Wi-Fi signal strength, never passwords.
If you use only a shared network, discovery on the Deck finds the page without
joining the setup AP. All beacons start as ID 1: assign unique IDs before navigation.

### Identify, sleep and wake beacons

In **Beacons**, select **Find beacons on Wi-Fi**
while the boards are awake. Tap a beacon ID to access its IP, **Blink**, **Sleep**,
and **Wake**. The Deck remembers discovered addresses across restarts.
Before sending a command it checks the beacon ID and, when available, chip MAC;
if the address now belongs to another device it asks you to rediscover instead.

Blink flashes the user LED for eight seconds without blocking BLE or networking.
The WROOM-32E build assumes the common GPIO 2 active-high user LED; some development
boards have a different LED or only an uncontrollable power light. Confirm this
on the actual board. `BEACON_LED_PIN` and `BEACON_LED_ACTIVE_LOW` in the build target
select the wiring. XIAO-C6 uses GPIO 15 active-low. Other targets with no LED pin
configured return an error instead of claiming to blink.

Sleep stops BLE, acknowledges the command, then enters timer-based deep sleep for
10 seconds. Each wake allows up to eight seconds to reconnect; after connecting,
it listens for three seconds before sleeping again. Failed networks rotate on
successive wakes. Wi-Fi and BLE are off during deep sleep. The Deck retries requests
for up to 45 seconds; close the dialog to cancel retries. Wake resumes BLE and stays awake.
Blink during a polling window extends it long enough to finish identification.
Power cycling starts awake. Sleeping beacons cannot contribute to localization.
Discovery can miss sleeping boards; discover them before sleeping and retain their
DHCP leases/reservations. If an IP changes, rediscover while the board is awake.

UDP port 4211 accepts `identify`, `sleep`, `wake`, `status`, and `discover`. Setup
pages also have POST buttons for identify/sleep/wake, but the Deck is preferable
for catching a sleeping board. These controls identify/control the beacon; they
do not install firmware over Wi-Fi.

### Assign IDs over USB

The same beacon firmware image can be flashed to every board. At 115200 baud,
newline-terminated `identity` reports chip/MAC/current ID, `id N` saves an ID from
1–16, and `status` reports the Wi-Fi address without revealing credentials.
IDs persist across reflashes that preserve NVS. Assign and label one board at a
time; never give two active beacons the same ID. No erase is needed to change IDs.
USB also accepts `identify`, `sleep`, and `wake` while the CPU is awake.

## Run on Steam Deck

Flapper is a native Qt/SDL application with direct UDP control. No browser or
local HTTP server runs in Gaming Mode. The three screens fit 1280×800.

### Install or upgrade

In Desktop Mode, open Konsole. For an existing checkout:

```sh
cd ~/Games/ME134-Code
git pull --ff-only origin main
bash tools/install_deck.sh
```

For a new installation:

```sh
mkdir -p ~/Games
cd ~/Games
git clone https://github.com/maevebaksa/ME134-Code.git
cd ME134-Code
bash tools/install_deck.sh
```

The public repository needs no GitHub login. The installer downloads pinned Qt
and SDL packages into `~/.local/share/flapper/venv`. It supports Python 3.9–3.15,
venv/pip, git and internet access; it does not change SteamOS or require root.

The installer updates pip and selects Qt/pygame-ce wheels for the Python version.
If an older installer reports “No matching distribution for PySide6-Essentials”,
pull main and rerun the installer; no environment deletion is needed.

Keep the existing **Flapper** Steam entry: the launcher path has not changed.
For a first install, desktop Steam → Games → Add a Non-Steam Game → Flapper.
Return to Gaming Mode → Library → Non-Steam → Flapper.

### Steam Input

For Flapper, enable Steam Input and choose the **Gamepad** template. Edit Layout:

- Left joystick: **Joystick** (left stick), not mouse.
- D-pad: **Directional Pad**, standard gamepad Up/Down/Left/Right.
- A and B: standard gamepad A and B.
- Left and right trackpads: **As Mouse**.
- Each trackpad's Click: **Left Mouse Click**.

The app reads SDL gamepads directly, prioritizes mapped controllers over mouse
emulators, and supports hotplugging. Settings → Controller lists devices and
shows live input. Select the intended controller there if Automatic picks the
wrong one. Steam+X opens the keyboard for text fields.

| Input | Action |
|---|---|
| Left stick up / sideways | Manual throttle / steering |
| A | Select focused control; hold on Swim to swim |
| B | Stop and close the current dialog |
| D-pad | Move focus; left/right adjust a focused value |
| LB / RB | Next screen / next control mode |
| X / Y | Strength −/+ 5%; hold to repeat |
| LT / RT | Frequency −/+ 0.1 Hz; hold to repeat |
| Trackpad or touch | Point, click, drag sliders or the steering pad |

Strength/frequency also have large −/+ buttons and sliders. Adjustments apply to
the next manual drive packet while swimming, and preferred values survive restart.
Settings panels and selectors stay inside the main window at the same resolution;
B closes the current panel and stops the fish.

Manual drive stops on release, focus loss, page changes and controller loss.
Controls must return to neutral before motion can resume. Pending motion packets
are discarded before stop/mode commands. Firmware retains its 750 ms deadman.
Onboard autonomous modes remain active until stopped.

### Screens

- **Drive:** Manual, AprilTag, Yellow and BLE; strength, frequency, Swim, native
  camera images or a beacon destination. Camera mode uses `/capture` directly.
  The motion indicator reports the fish motor's active logical command: Stopped,
  Forward, Turning left or Turning right. It is intended motion, not measured
  movement. It requires the updated S3 firmware (`motion=` in status); old or stale
  telemetry shows Motion —. Trim/reversal do not relabel the logical direction.
- **Beacons:** fish-reported RSSI bars/dBm and fresh visible/total count. Scan
  enters BLE mode without swimming. Total is configurable from 1–16; six rows
  per page keep the screen fixed. Missing/stale readings show a dash after 1.5 s.
  Tap an ID to edit coordinates, calibrate, blink, sleep or wake that board.
- **Settings:** fish connection, sleep/wake, trim/reversal, controller selection,
  updates and exit. Extra firmware commands are inside Advanced.

Join the robot router's 5 GHz network. In Settings, connect to **192.168.8.172**,
UDP **4210**, or Find if DHCP has changed the IP. Both router bands must allow
clients to communicate. Beacon RSSI is available in BLE mode; camera modes free
BLE memory and display Scan off rather than claiming live beacon visibility.

Settings → **Update app** fetches `origin/main`, requires an acknowledged stop
when a fish is selected, and restarts through the launcher. Local edits/commits
block updates. Dependencies refresh on restart. Firmware is not flashed.
Existing pool geometry/calibration stays in `~/.config/flapper/pool.json`.

Firmware updates first download a prebuilt OTA image from the GitHub release
matching the app's firmware-source fingerprint. The updater checks SHA-256,
size, chip, device target and public-build/version markers before upload. Verified
images are cached under `~/.cache/flapper/firmware`, so all WROOM beacons can reuse
one download. Progress shows downloading, cached firmware, uploading and restart.
If a matching release is still building or cannot be downloaded, the updater
explicitly falls back to the existing local PlatformIO build.

Use **Settings → Update beacons**, directly below **Update fish firmware**.
Select one or more beacons (or Select all); Find beacons refreshes saved addresses.
Up to three beacons update in parallel, show individual progress/results, and reuse
cached firmware. Download/build preparation is serialized to avoid competing builds.
Stop queued skips waiting devices without interrupting active uploads.
Firmware update buttons are no longer in individual beacon settings.

GitHub Actions builds credential-free fish, WROOM-32E and XIAO C6 application
images on firmware changes to main. These are OTA images, not factory-flash bundles.
The existing OTA service saves the working Wi-Fi network before replacing the
image, and OTA preserves NVS settings including beacon IDs and fish tuning.
Public builds reject local `secrets.h`; local credential-bearing binaries are
never used as release assets.
Native connection/device settings are in `~/.config/flapper/native.json`.
Browser-only settings are not automatically imported; reconnect and Find beacons
once when migrating. Logs: `~/.local/state/flapper/controller.log`.

Desktop launch: `bash tools/launch_deck.sh --windowed`.
The old browser controller remains a legacy fallback (`tools/start_deck.sh`).

## Straight-swimming trim and reversed steering

Update the S3 fish firmware and the Deck controller (or Android app 1.2). Open
**Settings → Steering**. Left/right reversal is now saved on the fish and applies
in every mode; clients send logical turns without also reversing them locally.
Update older clients that still have a local flip setting to avoid double reversal.

1. Start with trim zero and low strength. Check left and right turns. If they are
   reversed, enable **Reverse left / right** and select **Save steering**.
2. Center the steering command, swim briefly, then stop. If the fish curves, adjust
   trim by a small amount (for example 2–5), apply/save, and test again.
3. Repeat until the fish swims as straight as practical at your chosen frequency
   and strength. Retest after changing stroke bias mode, tail hardware or tuning.

Applying stops motion, centers the logical steering command and saves to the
fish's flash. Resume with Swim / Android manual control. Slider changes apply only
after Save steering. Trim ranges from -50 to +50. The motor applies
`trim + (reversed ? -command : command)`, limited to -100 through +100, in Manual,
Yellow, AprilTag and BLE modes. Trim is a physical neutral correction: reversing
turns does not reverse the trim. It does not estimate heading or guarantee a straight
path in currents, and does not add backward swimming.

Protocol: `steering <trim -50..50> <reverse 0|1>` updates both values atomically;
`save` persists them. `status` reports `trim` and `reverse`. Older saved firmware
settings default to zero trim and normal steering.

## Pool and beacon coordinates

Enter width and height in metres. Coordinates start at the pool's top-left: +X right,
+Y down. Enter each board's unique ID and its measured X/Y position, then choose
**Save position** in that beacon’s dialog. Set dimensions in **Beacons → Pool → Edit**.
The initial five-beacon layout is only an example; enter measured positions.
Set **Fish antenna height** in Pool → Edit and each beacon's **Z · antenna height**
in its individual dialog. Use the same zero level for all heights (for example,
the pool bottom). Each beacon shows its offset above/below the fish plane.
The XY solver fits antenna-to-antenna slant distances at the configured fish
height; it does not estimate changing depth. Older layouts default to zero height.
Save location: `~/.config/flapper/pool.json`.

Choose a destination and **Swim to beacon**. The fish uses that beacon's
filtered BLE signal strength to probe forward and turn if the signal worsens.
It stops when the signal is lost for 3 seconds or the configured arrival threshold
is exceeded continuously for 2 seconds. Arrival latches until a new destination
command. Wi-Fi loss stops homing. Loss of the Deck alone does not cancel onboard
autonomous modes; use STOP before leaving an autonomous run unattended.

The map marks the configured beacon locations. With at least three fresh,
non-collinear beacons it can also display a **rough RSSI-derived** fish position.
Calibrate each anchor's `RSSI at 1 m` and path exponent for your setup. The fit
residual is not a bound on position error. Missing/collinear data
and estimates outside the pool are rejected rather than clamped into a plausible position.

BLE RSSI does not measure heading. At bathtub scale, reflections and water can
overwhelm the useful signal differences. This is experimental homing, not reliable
waypoint navigation, collision avoidance, FTM ranging, or a software pool fence.
Configured coordinates support the map/range estimate; they do not supply the
missing heading. External visual tracking would be needed for reliable XY path control.

## Filtering and measured-distance calibration

The fish now applies a three-packet median before a time-based RSSI smoother
(600 ms time constant). This rejects isolated spikes while still following sustained
signal changes. Reflash the **S3 fish** to get this improvement; C6 beacon firmware
and the Android app do not need an update for this change.

The Deck independently keeps recent per-beacon readings, rejects readings older
than 1.5 seconds, and waits for three distinct observations before using an anchor.
It combines a short median, sample-count/variation/age weighting, a robust range
fit, and 800 ms X/Y smoothing. Four or more anchors provide redundancy. Grossly
inconsistent range fits are hidden, and missing telemetry clears the displayed
position instead of predicting movement. Filtering adds lag; a smooth track is
still not proof of accuracy. Homing remains onboard RSSI homing, not XY navigation.

For simultaneous calibration, select BLE, then **Beacons → Calibrate pool**:

1. Save the pool dimensions, beacon X/Y/Z coordinates, and fish antenna height.
2. Follow the five suggested points: four inset corners and the centre. Each
   point shows X/Y coordinates calculated from the pool dimensions.
3. Place the fish antenna at the marked point and configured height, hold it
   still, and press **Capture all**. One capture samples all configured beacons
   together for approximately eight seconds; no individual distances are needed.
4. Repeat at the other points. Retaking a point replaces its previous capture.
5. **Save N beacons** saves only valid fits and preserves the other calibrations.
   Missing/noisy readings or insufficient distance variation can require retries
   or individual calibration. Captures are temporary until saved.

The fit computes each slant distance from the point, beacon coordinates, and
height difference. Check the resulting estimate at a separate known location.
Recalibrate after changing transmit power or antenna placement.

Individual calibration remains under **Beacons → beacon ID → Calibrate**:

1. Connect to the fish and save the correct pool layout and beacon IDs.
2. Choose a beacon and hold the fish still at a measured antenna-to-antenna
   distance. Keep the operating antenna height and orientation consistent.
3. Enter that distance and select **Capture**. Swimming stops;
   BLE mode starts. Allow about 8–16 seconds for settling and collection.
4. Repeat at three or more distances if possible. Two are the minimum, with the
   farthest at least twice the nearest; for example 0.3, 0.6 and 0.9 metres.
5. Select **Save calibration**. The Deck estimates RSSI at one metre and
   path exponent for that beacon, validates them, and saves them in `pool.json`.
6. Repeat for each beacon and validate the map at known positions not used for
   calibration. Recalibrate after changing transmit power or antenna placement.

Each capture needs at least eight fresh readings. Unstable captures, insufficient
distance separation, implausible fits, and contradictory measurements are rejected.
Capture variation is measured from firmware-filtered telemetry, not raw packets.
Captured samples last until the calibration dialog closes; fitted settings persist
across restarts. B closes the dialog and stops the fish; the read-only collection
may finish in the background, but its result is discarded. No capture or fit starts homing.
This is distance-model calibration, not a surveyed XY fingerprint map.

## Added protocol

### Reverse BLE (separate experimental mode)

Update the Deck app, fish firmware and each participating beacon's firmware.
Use **Beacons → Find** so the Deck knows each beacon's Wi-Fi address, then select
**Drive → Reverse BLE**. The fish advertises its Wi-Fi MAC identity at +9 dBm.
It stays stopped until you select a beacon and press **Swim to beacon**. Homing
uses the page's strength/frequency and the selected beacon's RSSI: probe forward,
curve when the signal worsens, and stop after a sustained arrival signal. This
does not measure bearing or fuse the two directions. Calibration cancels homing.

The Deck relays only the selected session's fresh measurements. The fish rejects
wrong-target, duplicate and old-session packets, and stops when the source reading
reaches 1.5 seconds old. That age includes time spent waiting on the Deck. Loss of
Wi-Fi stops homing; Stop, changing modes, or putting the app in the background
also cancels it. Update the app and fish firmware for homing; the previously
released reverse-capable beacon firmware is sufficient.

The Deck polls beacon-side RSSI over Wi-Fi. Beacons scan only for the selected
fish, with a six-second lease that expires if polling stops. Sleep and OTA stop
the scanner. Beacon advertising and ordinary BLE mode remain compatible.
Reverse BLE therefore requires working Wi-Fi to each beacon as well as the fish.

In Reverse BLE, **Calibrate pool** uses the same five height-aware pool points,
but saves `reverse_rssi1m` / `reverse_exponent` separately. Forward calibration
is preserved. At least three reverse-calibrated, non-collinear anchors with fresh
readings are required for the XY estimate. These are RSSI estimates, not a
validated accuracy improvement; compare both modes at known positions.

Protocol: fish command `reverse_ble`; beacon command `reverse <12-hex fish MAC>`
starts/renews scanning and returns status, and `reverse off` stops it. Beacon
status exposes `reverse_seen`, `reverse_rssi`, `reverse_age`, `reverse_packets`,
and `reverse_fish`. The fish advertises a distinct `FSH` version-1 payload; forward
anchor packets retain their existing `FIS` format. No credentials are advertised.
`reverse_beacon <id> <strength> <Hz>` selects a target and returns a session token;
`reverse_rssi <token> <id> <sequence> <RSSI> <age_ms>` supplies expiring readings.

| Command | Result |
|---|---|
| `drive <strength> <Hz> <bias>` | Atomic manual update; expires in 750 ms |
| `ble` | Enter BLE mode without swimming |
| `beacons` | Fresh `ID:RSSI:age_ms` samples in BLE mode |
| `beacon <1..16>` | Start homing toward an anchor |
| `arrival <-100..-20>` | Set arrival threshold in dBm for this session |

Fish UDP port is unchanged (default 4210). C6 discovery is `status` / `discover`
on UDP 4211. The BLE packet has a versioned seven-byte experimental manufacturer
payload, IDs 1–16, and carries no Wi-Fi credentials.

## Verification

### Steering, camera, and firmware updates

Manual mode offers **Timing** (stroke duration) and **Strength** (stroke power)
steering. Sideways stick input starts a turn without needing forward input.
Trim and reversed steering apply to both methods.

In AprilTag or Yellow mode, **Camera** sets exposure, gain, brightness, and white
balance. **Lock manual settings** uses the entered values; unchecking it restores
automatic exposure/gain/white balance. **Detection** adjusts tag size, hold time,
decimation, action IDs, or yellow size/speed thresholds. Yellow **Color thresholds**
adjusts hue in degrees and minimum saturation/brightness in percent. Tag IDs,
estimated range/yaw, and detection time appear below the video. Range depends on
the actual printed tag size and camera calibration.

Video requests retry with backoff and discard stale frames. Reset telemetry reports
the boot ID and reset reason. The existing BOOT-button portal shortcut remains
disabled; after a panic, watchdog, or brownout reset the fish starts in standby.
These diagnostics do not replace checking the board's power supply or serial logs.

**Beacons → Find → Power +9 dBm** raises all discovered, configured beacons to
+9 dBm and verifies their reported transmit power. This works with the previous
beacon firmware. New firmware migrates the old low-power default once. Recalibrate
RSSI after changing transmit power.

For individual adjustment, select a beacon number and use **Transmit → Set power**.
The panel reads the current radio power before enabling changes. WROOM settings
range from −12 to +9 dBm in 3 dB steps, persist on the beacon, and are verified
after applying. Recalibrate that beacon after each power change.

RSSI rows hold the last reading for up to 10 seconds through missed packets.
A dot beside the RSSI number is green for fresh samples, yellow after 1.5 seconds
without a fresh sample, and red when the reading expires. Scan-off dots are gray.
This display hold does not change the fresh-beacon count, position estimation,
or motor safety.

Each board needs one USB flash of this version before Wi-Fi updates are available.
After that, use **Settings → Update fish firmware** or **Settings → Update beacons**.
Wake sleeping beacons first. Keep the Deck app open until the update finishes.
The Deck prefers verified prebuilt firmware. If unavailable, it installs PlatformIO if needed and builds from its local
checkout, so use **Update app** first to fetch new code. The first build needs
internet access and can take several minutes. Build logs are stored at
`~/.local/state/flapper/firmware.log`.

The updater verifies device identity and image target, uploads to the inactive
application slot, and checks for a new boot ID. Working Wi-Fi credentials and IDs
remain on the device; credentials and firmware binaries are not published to GitHub.
The fish stops before updating and starts in standby afterward. An interrupted or
rejected upload does not activate the incomplete image. If DHCP changes the address,
use Find again. Physical OTA, radio range, and camera endurance still need hardware
verification.

### Fish camera diagnostics

**Update app** works without a connected fish, including when an old fish IP is
saved. An active, recently responding fish is stopped before the app updates.

**Settings → Save fish logs** records 30 seconds of read-only UDP diagnostics while
you reproduce a problem. Logs are saved under the Deck app's configuration directory
in `logs/`; the completed message shows the full path. This requires the diagnostic
fish firmware. Firmware builds now show their current output, elapsed time, and
time since the last output instead of staying on “Preparing firmware.”

For direct collection from a computer on the same network:

```sh
python tools/fish_logs.py 192.168.8.172 --seconds 60 --output fish-diagnostics.local.log
```

UDP `diag` returns capture/decode/encode/publish/HTTP counters, uptime, Wi-Fi status,
and heap/PSRAM measurements. `logs 0` starts a paginated event read; use the returned
`next` cursor in the next `logs <cursor>` request. Each reply contains at most six
events and stays below 1200 bytes. Reads bypass the motor-command queue, so they
can respond during slow camera-mode teardown. They do not change the control mode.

The fish keeps the latest 32 events in RTC memory, preserving them across supported
warm resets and deep sleep. Power loss can erase them. Reset causes, camera mode
changes, initialization failures, capture timeouts, bad frames, JPEG failures,
HTTP send failures, memory pressure measurements, and task stack headroom are
recorded. Repeated errors are rate limited; counters retain their full totals for
the current boot. No Wi-Fi passwords or raw command payloads are stored in this history.

Over USB serial at 115200 baud, `diag`, `logs <cursor>`, and `status` provide the
same diagnostic information. `standby` stops the fish; the bounded camera bench
commands below support USB verification. Normal controls remain on UDP.
USB reads require a monitor that asserts DTR.
USB replies are queued in small chunks to avoid dropping long log pages.
With the preview open, USB `frame` returns `frame <base64 JPEG>` for the latest
preview image, capped at 128 KB before encoding. AprilTag preview contrast is
adjusted for display; the detector still receives the original grayscale data.
Each AprilTag startup also runs a synthetic tag36h11 decoder self-test and records
its result. The test does not command the motor.

Yellow and AprilTag **Detection → Mirror / Flip vertically** control the sensor axes
independently, with separate saved settings for each mode. Android has the same
two controls in the active camera mode, and the fish camera web page has them too.
Yellow defaults to both off; AprilTag defaults to horizontal mirror off and vertical flip on,
matching the milestone reference. Tying both axes to the old vertical-flip setting
mirrored this camera's tag codes: a captured frame decoded as ID 3 only after
horizontal correction. Saved `tagmirror` and `tagflip` settings now report in status.

**Settings → Check for updates** compares the Deck checkout and each configured
device with GitHub `main`. It checks without installing or stopping the fish.
Use **Update app** first, then the existing fish/beacon firmware update buttons,
and check again. Run **Beacons → Find** if an address is missing. Unreachable or
sleeping devices are never reported as synchronized. Older firmware reports
“Version unknown” until updated; the new firmware reports a fingerprint of its
public source files, excluding Wi-Fi credentials. Documentation-only changes do
not require reflashing. The check compares firmware sources, not saved trim,
camera settings, or Wi-Fi credentials.

The fish OTA updater recognizes the firmware's `flapper-target` marker separately
from the homing `target` beacon ID. A false “one USB flash required” message on
an already OTA-capable fish is fixed by updating the Deck app alone.

Top navigation and Stop remain accessible over in-place panels. Selecting a tab
closes the panel, and buttons handle touch directly as well as mouse input.

Manual mode has **Power → Strength / Frequency** beside the steering controls.
Stick deflection scales the selected quantity up to its slider value; the other
quantity stays fixed. Frequency has a 0.2 Hz minimum while moving. Neutral stops,
and A/Swim uses the full slider values. Changing power mode stops motion and
requires the stick to return to neutral. The choice is saved on the Deck.

BLE passive scanning now requests a 100 ms window in each 100 ms interval instead
of a 50 ms window. This increases listening opportunity, not receiver gain;
Wi-Fi/BLE coexistence still shares the radio. Beacon transmit power remains
adjustable up to +9 dBm. Navigation freshness limits and display-only RSSI holding
remain separate.

A separate fish control-loop guard records the last operation if the loop stops
progressing for 20 seconds, disables the motor driver, and restarts in standby.
It is suspended during firmware uploads. This is fallback protection, not the
Yellow-mode fix. USB tracing reproduced the old control loop stalled in the
synchronous `AsyncUDP::writeTo` reply while the camera task continued capturing.
The fish now uses a dedicated nonblocking BSD UDP socket worker and a four-entry
reply queue. Network calls no longer run in the motor/control loop. Excess
datagrams/replies are dropped instead of blocking control. `udp_rx`, `udp_tx`, and
`udp_drop` status fields expose transport activity. The guard log contains
`control stalled stage=...` followed by `recovered control stall; standby`.

USB `test yellow` and `test tag` run the camera with motor strength forced to zero
in RAM. `test end` stops the camera and restores the previous tune. During a tag
bench test, `test flap` requires the forward tag action and permits five seconds
at 45% strength / 2.5 Hz, then stops and restores the original tune automatically.
USB `yellowcolor ...` supports calibration, and `save` is refused during a bench
test. On this fish, `yellowcolor 20 78 0.20 0.25` recovered the washed-out yellow
square without loosening the square geometry tests; those settings are saved.

Deck and Android mode commands now include the selected strength and frequency,
for example `tag 45 2.5`. Otherwise a previous small joystick deflection could
leave automatic modes using 1% strength even when the Deck slider showed 45%.
Bare `tag`, `yellow`, and `ble` commands remain supported. Deck slider changes in
automatic modes use `autopower <strength> <Hz>` without restarting the camera.

AprilTag preview encoding is capped at five frames per second and releases the
camera buffer before JPEG encoding. Detection remains VGA; hardware logs are
needed to establish the cause of any remaining disconnects.

```sh
python -m pip install -r tools/deck-requirements.txt
python -m unittest discover -s tests -v
node tests/test_deck_controls.cjs
g++ -std=c++17 -O2 tests/test_square.cpp -o tests/test_square
./tests/test_square
g++ -std=c++17 -O2 tests/test_steering.cpp -o tests/test_steering
./tests/test_steering
pio run -e xiao_esp32s3 -e esp32_wroom32e_beacon -e xiao_esp32c6_beacon
cd android
./gradlew assembleDebug
```

After flashing, verify manual timeout by stopping the Deck bridge while swimming;
test mode switching repeatedly with video open; show yellow squares at multiple
rotations; test tag IDs 1–4 including the stop tag; unplug a selected beacon and
confirm the tail stops. Radio homing and camera detection still require these
physical-hardware checks under the actual pool lighting and network conditions.
