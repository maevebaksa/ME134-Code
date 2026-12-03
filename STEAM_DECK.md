# Steam Deck, BLE beacons and pool setup

The fish firmware, Steam Deck controller and Android app expose four control modes:

| Mode | Command | Behavior |
|---|---|---|
| Manual | `manual` (legacy `udp` works) | Camera and BLE off; manual tail control |
| AprilTag | `tag` | Camera reads tag36h11 IDs and executes the mapped action |
| Yellow square | `yellow` | Camera slows/stops the tail according to square area |
| BLE | `ble` | Camera off, scans beacons; motors stay stopped until a destination is selected |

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

In **Pool → Find & identify physical beacons**, select **Find beacons on Wi-Fi**
while the boards are awake. Each row shows the beacon ID and IP, a setup link,
**Blink to identify**, **Sleep**, and **Wake**. The Deck remembers these rows across
reloads. Status badges are explicitly the last known state, not a live guarantee.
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
for up to 45 seconds, with a per-row Cancel button. Wake resumes BLE and stays awake.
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

### Gaming Mode installation

Switch to Desktop Mode and install **Google Chrome** from Discover. Open Konsole:

```sh
mkdir -p ~/Games
cd ~/Games
git clone https://github.com/maevebaksa/ME134-Code.git
cd ME134-Code
bash tools/install_deck.sh
```

This is a private repository: authenticate Git with your GitHub account when
prompted (an HTTPS password prompt requires a personal access token, not your
account password). Do not put tokens in the clone URL. An existing checkout can
run `git pull --ff-only origin main` and then the installer.

In desktop Steam, choose **Games → Add a Non-Steam Game**, select **Flapper**,
and click **Add Selected Programs**. If absent, browse to
`/home/deck/.local/share/applications/flapper.desktop`.
Return to **Gaming Mode → Library → Non-Steam → Flapper**.
Use Steam Input's **Gamepad with Joystick Trackpad** template; set the right
trackpad to **As Mouse** and its click to **Left Mouse Click** for navigating tabs.
The touchscreen also works; Steam+X opens the keyboard.

The launcher starts the bridge and a dedicated fullscreen Chrome window, then
stops the bridge when Chrome exits. Logs: `~/.local/state/flapper/controller.log`.
Do not run a second bridge manually while using the launcher.

Join the robot router's 5 GHz network. Its 2.4 GHz and 5 GHz clients must be able
to communicate. In System, enter fish IP **192.168.8.172**, port **4210**, and
Connect (or Find robots if DHCP has changed the IP). Configure all five beacon
IDs and measured coordinates in Pool.

### In-app updates

**System → Update controller** fetches `origin/main` and restarts the controller.
If a fish is selected, it first requires an acknowledged stop. The Deck needs
internet access and working GitHub authentication without an interactive prompt.
If authentication expires, resolve it with `git fetch origin main` in Konsole.
Local code changes or local commits block the update instead of being discarded.
Pool settings remain in `~/.config/flapper/pool.json`; the dedicated browser
profile retains robot IP and beacon discovery. Reconnect after updating.
This updates Deck software only, not firmware on the fish or beacons.

### Manual Desktop Mode launch

In Desktop Mode, copy/clone the repository and run:

```sh
cd ME134-Code
python3 tools/deck_server.py
```

Open `http://127.0.0.1:8080` in a browser on that Deck. No Python packages, root access,
or SteamOS changes are required. Keep the server terminal running. The bridge binds
only to loopback, and sends commands to the explicitly selected fish over UDP.
Allow UDP 4210 and 4211 on your local network if a firewall blocks discovery.

The Material-style interface has four tabs: **Drive** (manual controls, mode
selection and pool map), **Pool** (dimensions, anchors and calibration), **Tune**
(straight-swimming trim and tail settings), and **System** (connection and
diagnostics). Start in System to connect, then switch to Drive. STOP stays visible
on every tab. Leaving Drive stops manual swimming; gamepad swimming is disabled
on the other tabs. Autonomous modes continue until you stop them. Keyboard users
can change tabs with Left/Right or Home/End while a tab has focus.

For gamepad input, add the browser as a non-Steam game, open the local controller
page in it, and choose Steam Input's **Gamepad** template. Keep the bridge running
on the same Deck. Browser/gamepad support still needs verification on the physical
Deck; the page shows “Gamepad ready” when a standard-mapped gamepad is detected.
Touch/mouse controls work without a gamepad. Steam+X opens the Deck's keyboard.

1. Enter the fish IP or **Find robots**, choose a result, then **Connect**.
2. Select one of the four modes. BLE mode initially listens without swimming.
3. For manual swimming, hold **A** (left stick steers) or **Hold to swim**.
   **B**, **Space**, or **STOP** stops the tail. Losing focus, releasing the control,
   or losing the controller stops manual motion; firmware expires missing `drive`
   updates after 750 ms. These safeguards apply to the new `drive` command, not
   the legacy latched `flap` command available in the advanced console.
4. Set strength, frequency, steering, and bias type. The advanced console exposes
   every existing firmware command, including calibration, boot mode, and power settings.
5. Select a camera mode before opening video. Manual/BLE modes turn the camera off.

The Android app has the same four modes, BLE selection/arrival threshold/telemetry,
and continuously refreshed manual drive with the same firmware timeout. Manual
drive stops when the app goes into the background. Pool editing is on the Deck.

## Straight-swimming trim and reversed steering

Update the S3 fish firmware and the Deck controller (or Android app 1.2). Open
**Straight-swimming trim**. Left/right reversal is now saved on the fish and applies
in every mode; clients send logical turns without also reversing them locally.
Update older clients that still have a local flip setting to avoid double reversal.

1. Start with trim zero and low strength. Check left and right turns. If they are
   reversed, enable **Reverse left / right** and select **Apply & save steering**.
2. Center the steering command, swim briefly, then stop. If the fish curves, adjust
   trim by a small amount (for example 2–5), apply/save, and test again.
3. Repeat until the fish swims as straight as practical at your chosen frequency
   and strength. Retest after changing stroke bias mode, tail hardware or tuning.

Applying stops motion, centers the logical steering command and saves to the
fish's flash. Resume with Hold to swim / Android manual control. **Set trim to zero**
only changes the form until applied. Trim ranges from -50 to +50. The motor applies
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
**Save pool & positions**. The default three-beacon layout is an example; replace it
with your actual pool dimensions and installation. Save location:
`~/.config/flapper/pool.json` (override with `--config`).

Choose a destination and **Swim toward beacon**. The fish uses that beacon's
filtered BLE signal strength to probe forward and turn if the signal worsens.
It stops when the signal is lost for 3 seconds or the configured arrival threshold
is exceeded continuously for 2 seconds. Arrival latches until a new destination
command. Wi-Fi loss stops homing. Loss of the Deck alone does not cancel onboard
autonomous modes; use STOP before leaving an autonomous run unattended.

The map marks the configured beacon locations. With at least three fresh,
non-collinear beacons it can also display a **rough RSSI-derived** fish position.
Calibrate each anchor's `RSSI at 1 m` and path exponent for your setup. The fit
residual is displayed; it is not a bound on position error. Missing/collinear data
and estimates outside the pool are rejected rather than clamped into a plausible position.

BLE RSSI does not measure heading. At bathtub scale, reflections and water can
overwhelm the useful signal differences. This is experimental homing, not reliable
waypoint navigation, collision avoidance, FTM ranging, or a software pool fence.
Configured coordinates support the map/range estimate; they do not supply the
missing heading. External visual tracking would be needed for reliable XY path control.

## Filtering and measured-distance calibration

The fish now applies a five-packet median before a time-based RSSI smoother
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

On the Deck, open **Beacon calibration** below the existing controls:

1. Connect to the fish and save the correct pool layout and beacon IDs.
2. Choose a beacon and hold the fish still at a measured antenna-to-antenna
   distance. Keep the operating antenna height and orientation consistent.
3. Enter that distance and select **Capture stationary readings**. Swimming stops;
   BLE mode starts. Allow about 8–16 seconds for settling and collection.
4. Repeat at three or more distances if possible. Two are the minimum, with the
   farthest at least twice the nearest; for example 0.3, 0.6 and 0.9 metres.
5. Select **Fit & save calibration**. The Deck estimates RSSI at one metre and
   path exponent for that beacon, validates them, and saves them in `pool.json`.
6. Repeat for each beacon and validate the map at known positions not used for
   calibration. Recalibrate after changing transmit power or antenna placement.

Each capture needs at least eight fresh readings. Unstable captures, insufficient
distance separation, implausible fits, and contradictory measurements are rejected.
Capture variation is measured from firmware-filtered telemetry, not raw packets.
Captured rows last until page reload/reconnection; fitted settings persist across
restarts. STOP cancels an in-progress capture and discards it; the read-only collection
request may finish before the controls unlock. No capture or fit starts homing.
This is distance-model calibration, not a surveyed XY fingerprint map.

## Added protocol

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

```sh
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
