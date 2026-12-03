// Flapping robot controller - XIAO ESP32S3
//
// States (set over Wi-Fi UDP, default port 4210, plain-text commands):
//   FLAP     H-bridge driven, flapping with adjustable strength / frequency / left-right bias
//   STANDBY  motors stopped, driver asleep, Wi-Fi modem sleep + auto light sleep.
//            Responds to UDP within about one router beacon/DTIM interval.
//   SLEEP    deep sleep (~10 uA). Wakes every pollSec seconds, reconnects fast, listens
//            ~1 s for a command, then sleeps again. Use tools/send.py to retry "wake"
//            until it gets through.
//
// Commands (case-insensitive):  1/flap  2/standby/stop  3/sleep  4/wake
//   bias <-100..100>  left <0..100>  right <0..100>  center
//   strength <0..100>  freq <hz>  mode time|amp  poll <seconds>
//   status  save  portal  reboot
#include <Arduino.h>
#include <WiFi.h>
#include "udp_transport.h"
#include <esp_sleep.h>
#include <esp_pm.h>
#if !defined(FLAPPER_PUBLIC_BUILD) && __has_include("secrets.h")
#include "secrets.h"      // DEFAULT_WIFI_SSID / DEFAULT_WIFI_PASS (not committed; see secrets.example.h)
#endif
#include "settings.h"
#include "networks.h"
#include "beacons.h"
#include "reverse_homing.h"
#include <math.h>
#include "motor.h"
#include "portal.h"
#include "vision.h"
#include "tags.h"
#include "camera_control.h"
#include "diagnostics.h"
#include "ota_service.h"
#include <esp_system.h>
#include <atomic>
#include <driver/gpio.h>
// Separate from the camera task: a live capture task must not hide a stalled
// control loop. Retain the recovery reason and start stopped after recovery.
RTC_NOINIT_ATTR static uint32_t controlStallReset;
static constexpr uint32_t CONTROL_STALL_MAGIC=0x4353544c;
static std::atomic<uint32_t> controlBeat{0};
static std::atomic<bool> controlWatch{false};
static std::atomic<const char *> controlStage{"startup"};
static TaskHandle_t controlTask=nullptr;
static void controlGuard(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!controlWatch.load()) continue;
    // Standby legitimately waits up to ten seconds for a command.
    if (uint32_t(millis()-controlBeat.load())>=12000) {
      Diag::event("control delayed stage=%s age=%lu task=%d",controlStage.load(),
        (unsigned long)(millis()-controlBeat.load()),controlTask ? int(eTaskGetState(controlTask)) : -1);
    }
    if (uint32_t(millis()-controlBeat.load())<20000) continue;
    gpio_set_level((gpio_num_t)D9,0); // disable motor driver without taking LEDC locks
    controlStallReset=CONTROL_STALL_MAGIC;
    Diag::event("control stalled stage=%s; restarting stopped",controlStage.load());
    ESP.restart();
  }
}
static uint32_t bootId = 0;
static const char *resetName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_EXT: return "external";
    case ESP_RST_USB: return "usb";
    default: return "other";
  }
}

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

enum State : uint8_t { ST_STANDBY, ST_FLAP, ST_SLEEP, ST_TRACK, ST_TAG, ST_BEACON, ST_REVERSE_BLE };
static const char *const STATE_NAME[] = {"standby", "flap", "sleep", "track", "tag", "beacon", "reverse_ble"};

static const uint32_t RTC_MAGIC       = 0xF1A9BEF0; // Tune now includes trim/reverse
static const uint32_t CONNECT_MS      = 15000;   // cold-boot connect timeout before opening the portal
static const uint32_t POLL_CONNECT_MS = 6000;    // connect budget during a deep-sleep poll
static const uint32_t POLL_LISTEN_MS  = 1000;    // listen window per poll
static const uint32_t BOOT_BTN_MS     = 2000;    // press BOOT within this long after power-up for the portal
static const uint32_t LINK_LOST_MS    = 90000;   // idle with no Wi-Fi this long -> open the portal

struct RtcData {
  uint32_t magic;
  uint8_t  state;
  bool     haveNet;
  uint8_t  net;          // index into netList() that last connected
  bool     haveTune;
  uint8_t  channel;
  uint8_t  bssid[6];
  Tune     tune;
};
RTC_DATA_ATTR static RtcData rtc;

struct Cmd {
  char     text[64];
  IPAddress ip;
  uint16_t port;
  uint8_t  kind = 0;           // 0 = UDP command, 1 = yellow tracker rate, 2 = AprilTag action (from the camera tasks)
  float    hz = 0;             // payload for kind 1 / 2
};

static Config   cfg;
static State    state = ST_STANDBY;
static QueueHandle_t q;
static bool udpUp = false;
static bool wantSleep = false, wantReboot = false, wantPortal = false;
static bool remoteDrive = false;
static uint32_t driveAt = 0;
static uint8_t targetBeacon = 1;
static float arrivalRssi = -45, previousRssi = -127;
static uint32_t homingAt = 0, closeAt = 0;
static bool havePrevious = false, arrived = false;
static uint32_t cameraAt = 0;
static const char *homingStatus = "idle";
static ReverseHomingSample reverseSample;

// ---------------------------------------------------------------- Wi-Fi

static bool wifiConnect(const char *ssid, const char *pass, const char *sip, const char *sgw, const char *smask,
                        uint32_t totalMs, bool fast) {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();                                        // abandon any earlier attempt so config can be set
  delay(100);
  WiFi.setAutoReconnect(true);
  WiFi.setTxPower(WIFI_POWER_11dBm);
  IPAddress ip, gw, mask;
  if (sip && sip[0] && ip.fromString(sip) && gw.fromString(sgw) && mask.fromString(smask))
    WiFi.config(ip, gw, mask, gw);                          // static IP: no DHCP wait on every reconnect
  else
    WiFi.config(IPAddress(), IPAddress(), IPAddress());     // DHCP

  uint32_t t0 = millis();
  bool useCache = fast && rtc.haveNet;
  if (useCache) WiFi.begin(ssid, pass, rtc.channel, rtc.bssid);   // skips the channel scan
  else          WiFi.begin(ssid, pass);

  uint32_t limit = useCache ? min(totalMs, (uint32_t)3000) : totalMs;
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < limit) delay(10);

  if (WiFi.status() != WL_CONNECTED && useCache) {          // router moved/changed channel: full scan
    WiFi.disconnect();
    WiFi.begin(ssid, pass);
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < totalMs) delay(10);
  }
  if (WiFi.status() != WL_CONNECTED) return false;

  rtc.haveNet = true;
  rtc.channel = WiFi.channel();
  memcpy(rtc.bssid, WiFi.BSSID(), 6);
  LOG("WiFi '%s' up %s gw %s mask %s in %lu ms\n", ssid, WiFi.localIP().toString().c_str(),
      WiFi.gatewayIP().toString().c_str(), WiFi.subnetMask().toString().c_str(), millis() - t0);
  return true;
}

// Known networks, in priority order: KNOWN_NETWORKS from src/secrets.h, then the one saved via the portal.
static int netList(Net out[MAX_NETS]) {
  return networkList(cfg, out);
}

// Deep-sleep poll: retry whichever network worked last time, using its cached channel/BSSID (no scan).
// Otherwise (and as the fallback): scan once, then try the known networks that are in range, in priority order.
static bool connectAny(uint32_t perNetMs, bool fast) {
  Net l[MAX_NETS];
  int n = netList(l);
  if (n == 0) return false;

  if (fast) {
    int idx = rtc.net < n ? rtc.net : 0;
    if (wifiConnect(l[idx].ssid, l[idx].pass, l[idx].ip, l[idx].gw, l[idx].mask, min(perNetMs, (uint32_t)4000), true)) {
      rtc.net = idx;
      return true;
    }
    rtc.haveNet = false;
  }

  WiFi.mode(WIFI_STA);
  int found = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    bool inRange = false;
    for (int k = 0; k < found; k++) inRange |= (WiFi.SSID(k) == l[i].ssid);
    LOG("trying '%s'%s\n", l[i].ssid, inRange ? "" : " (not seen in scan, short try)");
    uint32_t ms = inRange ? perNetMs : min(perNetMs, (uint32_t)4000);   // hidden SSIDs / missed scans still get a go
    if (wifiConnect(l[i].ssid, l[i].pass, l[i].ip, l[i].gw, l[i].mask, ms, false)) {
      rtc.net = i;
      WiFi.scanDelete();
      return true;
    }
  }
  WiFi.scanDelete();
  return false;
}

static void startUdp() {
  if (udpUp) return;
  udpUp=UdpTransport::begin(cfg.port,[](const uint8_t *data,size_t length,IPAddress ip,uint16_t port) {
    auto respond=[&](const String &text) { UdpTransport::send((const uint8_t *)text.c_str(),text.length(),ip,port); };
    Cmd c;
    if (length >= sizeof(c.text)) { respond("err command too long"); return; }
    size_t n = min(length, sizeof(c.text) - 1);
    memcpy(c.text, data, n);
    c.text[n] = 0;
    // Read-only diagnostics bypass the motor queue, including during a slow camera teardown.
    if (!strcmp(c.text,"diag")) { respond(Diag::summary()); return; }
    if (!strcmp(c.text,"logs") || !strncmp(c.text,"logs ",5)) {
      unsigned long cursor=0; char extra;
      if (strlen(c.text)>4 && sscanf(c.text+5,"%lu %c",&cursor,&extra)!=1) { respond("err logs <cursor>"); return; }
      respond(Diag::read(cursor)); return;
    }
    c.ip = ip;
    c.port = port;
    if (xQueueSend(q, &c, 0)!=pdTRUE) respond("err command queue full");
  });
  if(!udpUp) Diag::event("UDP task allocation failed");
}

static uint8_t psLevel = 1;                         // 0 = radio always on, 1 = wake each DTIM, 2 = max sleep
static void applyWifiPs() {
  WiFi.setSleep(psLevel == 0 ? WIFI_PS_NONE : psLevel == 1 ? WIFI_PS_MIN_MODEM : WIFI_PS_MAX_MODEM);
}

static void enablePowerSave() {
  applyWifiPs();                                    // radio sleeps between beacons
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = 80;
  pm.min_freq_mhz = 40;
  pm.light_sleep_enable = true;                     // CPU light-sleeps whenever idle
  esp_err_t e = esp_pm_configure(&pm);
  LOG("auto light sleep: %s\n", e == ESP_OK ? "on" : esp_err_to_name(e));
}

// ---------------------------------------------------------------- state

static String handle(String s);   // defined below

static void postInternal(uint8_t kind, float v);

// Tuning commands the camera pages may run (never sleep/reboot/portal). Switching control mode tears down the
// web server this very request is running on, so it is handed to the main loop instead of run here.
static String camCmd(const String &c) {
  String w = c;
  w.trim();
  w.toLowerCase();
  if (w == "udp" || w == "manual") { postInternal(3, 0); return "switching to UDP mode (camera off); this page stops working"; }
  if (w == "yellow" || w == "track") { postInternal(3, 1); return "switching to yellow tracking; reloading..."; }
  if (w == "tag") { postInternal(3, 2); return "switching to AprilTag; reloading..."; }
  static const char *ok[] = {"fmax", "fmin", "stoparea", "slowarea", "min", "tagsize", "calibtag", "tagmap",
                             "tagturn", "taghold", "tagdecimate", "tagflip", "tagmirror", "yellowflip", "yellowmirror", "intrinsics", "save", "status"};
  for (const char *p : ok)
    if (c.startsWith(p)) return handle(c);
  return "n/a";
}

static bool camMode(State s) { return s == ST_TRACK || s == ST_TAG; }

// Camera task / web page -> main loop (kind 1: yellow tracker's target flap rate in Hz, 0 = stop;
//                                      kind 2: AprilTag action, see Tags::Action;
//                                      kind 3: switch control mode, 0 UDP / 1 yellow / 2 AprilTag).
static void postInternal(uint8_t kind, float v) {
  Cmd c;
  c.text[0] = 0;
  c.port = 0;
  c.kind = kind;
  c.hz = v;
  xQueueSend(q, &c, 0);
}
static void visionTarget(float hz) { postInternal(1, hz); }
static void tagAction(int act) { postInternal(2, act); }

static void applyVisionHz(float hz) {
  controlStage="yellow motor";
  if (state != ST_TRACK) return;
  cameraAt = millis();
  if (hz <= 0) { Motor::flapStop(); return; }
  Tune t = cfg.tune;                          // strength / bias come from the user, rate from the camera
  t.freq = hz;
  tuneSanitize(t);
  if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
}

// AprilTag actions: stop / flap straight / turn left / turn right (turning = flapping with a bias).
static void applyTagAction(int act) {
  if (state != ST_TAG) return;
  cameraAt = millis();
  if (act == Tags::ACT_STOP) { Motor::flapStop(); return; }
  Tune t = cfg.tune;
  t.bias = act == Tags::ACT_LEFT ? -cfg.tag.turnBias : act == Tags::ACT_RIGHT ? cfg.tag.turnBias : 0;
  tuneSanitize(t);
  if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
}

// Camera modes need bandwidth and CPU: radio always on at full power, 240 MHz. Undone on exit.
static bool enterCam(State s) {
  esp_pm_config_t pm = {};
  pm.max_freq_mhz = 240; pm.min_freq_mhz = 240; pm.light_sleep_enable = false;
  esp_pm_configure(&pm);
  setCpuFrequencyMhz(240);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  bool ok = s == ST_TRACK ? Vision::begin(cfg.vision, visionTarget, camCmd)
                          : Tags::begin(cfg.tag, tagAction, camCmd);
  if (ok) { applyCameraControls(cfg.camera); return true; }
  WiFi.setTxPower(WIFI_POWER_11dBm);
  applyWifiPs();
  setCpuFrequencyMhz(80);
  enablePowerSave();
  return false;
}

static void leaveCam(State s) {
  Motor::flapStop(); // stop before waiting for camera/detector tasks to finish
  if (s == ST_TRACK) Vision::end(); else Tags::end();
  Motor::flapStop();
  WiFi.setTxPower(WIFI_POWER_11dBm);
  applyWifiPs();
  setCpuFrequencyMhz(80);
  enablePowerSave();
}

static bool setState(State s) {
  remoteDrive = false;
  if (s == state) return true;
  reverseSample.clear();
  Diag::event("mode %d -> %d",int(state),int(s));
  if (state == ST_FLAP) Motor::flapStop();
  if (state == ST_BEACON || state == ST_REVERSE_BLE) { Motor::flapStop(); Beacons::end(); homingStatus = "idle"; }
  if (camMode(state)) leaveCam(state);
  if (s == ST_BEACON) {
    if (!Beacons::begin()) { state = ST_STANDBY; return false; }
    havePrevious = false; arrived = false; closeAt = 0; homingAt = 0;
    homingStatus = "waiting";
  }
  if (s == ST_FLAP) Motor::flapStart(cfg.tune);
  if (s == ST_REVERSE_BLE) {
    Motor::flapStop(); targetBeacon=0; homingStatus="idle";
    if (!Beacons::beginReverse()) { Beacons::end(); state=ST_STANDBY; return false; }
  }
  if (camMode(s) && !enterCam(s)) { Diag::event("camera start failed mode=%d",int(s)); state = ST_STANDBY; return false; }
  cameraAt = millis();
  state = s;
  return true;
}

[[noreturn]] static void goSleep() {
  Beacons::end();
  if (camMode(state)) leaveCam(state);
  Motor::flapStop();
  state = ST_SLEEP;
  rtc.state = ST_SLEEP;
  rtc.tune = cfg.tune;
  rtc.haveTune = true;
  if (Portal::active()) Portal::end();
  if (udpUp) UdpTransport::stop();
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  Motor::holdForDeepSleep();
  esp_sleep_enable_timer_wakeup((uint64_t)cfg.pollSec * 1000000ULL);
  LOG("deep sleep, polling every %u s\n", cfg.pollSec);
#if FLAPPER_LOG
  Serial.flush();
#endif
  esp_deep_sleep_start();
  for (;;) {}
}

static String statusLine() {
  char b[224];
  snprintf(b, sizeof b, "state=%s strength=%u freq=%.1f bias=%d mode=%s poll=%u port=%u ps=%u up=%lu rssi=%d ip=%s",
           STATE_NAME[state], cfg.tune.strength, cfg.tune.freq, cfg.tune.bias,
           cfg.tune.biasMode ? "amp" : "time", cfg.pollSec, cfg.port, psLevel, (unsigned long)millis(),
           WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0,
           WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-");
  String s(b);
  s += Ota::status();
  s += UdpTransport::status();
  s += String(" motion=") + Motor::intendedMotion();
  s += " boot_id=" + String(bootId,HEX) + " reset=" + resetName() + " boot_button=ignored";
  s += " trim=" + String(cfg.tune.trim) + " reverse=" + String(cfg.tune.reverse ? 1 : 0);
  s += String(" control=") + (state == ST_TRACK ? "yellow" : state == ST_TAG ? "tag" : state == ST_BEACON ? "ble" : state == ST_REVERSE_BLE ? "reverse_ble" : "manual");
  s += " reverse_ble=1 reverse_homing=1 fish_mac=" + WiFi.macAddress();
  s += " target=" + String(targetBeacon) + " homing=" + homingStatus + " arrival=" + String(arrivalRssi, 1);
  s += " " + Beacons::status();
  s += " heap=" + String(ESP.getFreeHeap() / 1024) + "k/" + String(ESP.getMaxAllocHeap() / 1024) + "k psram=" +
       String(ESP.getFreePsram() / 1024) + "k";
  if (state == ST_TRACK) {
    Vision::Info i = Vision::info();
    char t[96];
    snprintf(t, sizeof t, " area=%.1f%% tail=%.1fHz fps=%.0f seen=%u", i.areaPct, i.hz, i.fps, i.status);
    s += t;
    s += " min="+String(cfg.vision.minPct)+" slow="+String(cfg.vision.slowPct)+" stop="+String(cfg.vision.stopPct)+" fmin="+String(cfg.vision.fmin)+" fmax="+String(cfg.vision.fmax);
    s += " hue_min="+String(cfg.vision.hueMin)+" hue_max="+String(cfg.vision.hueMax)+" saturation="+String(cfg.vision.saturation)+" value="+String(cfg.vision.value);
    s += " yellowmirror="+String(cfg.vision.hmirror)+" yellowflip="+String(cfg.vision.vflip);
  } else if (state == ST_TAG) {
    Tags::Info i = Tags::info();
    static const char *const act[] = {"stop", "flap", "left", "right"};
    s += String(" action=") + act[i.action & 3] + " det=" + String(i.detectMs) + "ms tags=";
    if (!i.n) s += "none";
    for (int k = 0; k < i.n; k++) {
      char t[96];
      snprintf(t, sizeof t, "%sid%d@%.2fm(yaw%.0f)", k ? "," : "", i.tag[k].id, i.tag[k].dist, i.tag[k].yaw);
      s += t;
    }
    s += " tagsize="+String(cfg.tag.size*100)+" taghold="+String(cfg.tag.holdMs)+" tagdecimate="+String(cfg.tag.decimate)+" tagturn="+String(cfg.tag.turnBias);
    s += " tagmap="+String(cfg.tag.idFlap)+","+String(cfg.tag.idRight)+","+String(cfg.tag.idLeft)+","+String(cfg.tag.idStop);
    s += " tagmirror="+String(cfg.tag.hmirror)+" tagflip="+String(cfg.tag.vflip);
  }
  if (camMode(state)) s += " cam_lock="+String(cfg.camera.locked)+" cam_exp="+String(cfg.camera.exposure)+" cam_gain="+String(cfg.camera.gain)+" cam_bright="+String(cfg.camera.brightness)+" cam_wb="+String(cfg.camera.whiteBalance);
  return s;
}

static void tuneChanged() {
  tuneSanitize(cfg.tune);
  Motor::setTune(cfg.tune);
}

// Parses one command, applies it, returns the reply text.
static String handle(String s) {
  s.trim();
  s.toLowerCase();
  int sp = s.indexOf(' ');
  String cmd = sp < 0 ? s : s.substring(0, sp);
  String arg = sp < 0 ? "" : s.substring(sp + 1);
  arg.trim();
  float v = arg.toFloat();
  if (cmd=="diag") return Diag::summary();
  if (cmd=="logs") return Diag::read(strtoul(arg.c_str(),nullptr,10));
  if (cmd=="ota") { setState(ST_STANDBY); return Ota::begin(cfg); }
  if (Ota::active && cmd!="status" && cmd!="standby" && cmd!="stop") return "err firmware upload active";
  const bool autoMode=cmd=="tag" || cmd=="yellow" || cmd=="track" || cmd=="ble" || cmd=="reverse_ble";
  if ((autoMode && arg.length()) || cmd=="autopower") {
    int strength; float hz; char extra;
    if(sscanf(arg.c_str(),"%d %f %c",&strength,&hz,&extra)!=2 || strength<0 || strength>100 || !isfinite(hz) || hz<.2f || hz>20)
      return "err power <0..100> <0.2..20 Hz>";
    if(cmd=="autopower" && !camMode(state) && state!=ST_BEACON && state!=ST_REVERSE_BLE) return "err select automatic mode first";
    State targetMode=cmd=="tag" ? ST_TAG : cmd=="ble" ? ST_BEACON : cmd=="reverse_ble" ? ST_REVERSE_BLE : ST_TRACK;
    if(autoMode && state!=targetMode) setState(ST_STANDBY);
    cfg.tune.strength=strength; cfg.tune.freq=hz;
    if(autoMode) cfg.tune.bias=0;
    if(!strength) Motor::flapStop();
    if(cmd=="autopower") return "ok automatic power";
  }
  if (cmd == "camera") {
    int locked, exposure, gain, brightness, wb; char extra;
    if (sscanf(arg.c_str(),"%d %d %d %d %d %c",&locked,&exposure,&gain,&brightness,&wb,&extra)!=5 ||
        locked<0 || locked>1 || exposure<0 || exposure>1200 || gain<0 || gain>30 || brightness<-2 || brightness>2 || wb<1 || wb>4)
      return "err camera <lock 0|1> <exposure 0..1200> <gain 0..30> <brightness -2..2> <WB 1..4>";
    if (!camMode(state)) return "err select a camera mode first";
    CameraCfg candidate{bool(locked),uint16_t(exposure),uint8_t(gain),int8_t(brightness),uint8_t(wb)};
    controlStage="camera settings";
    if (!applyCameraControls(candidate)) { Diag::event("camera control rejected"); return "err sensor rejected settings"; }
    Diag::event("camera lock=%d exposure=%d gain=%d brightness=%d wb=%d",locked,exposure,gain,brightness,wb);
    cfg.camera=candidate; return "ok camera settings applied";
  }

  if (cmd == "steering") {
    int trim, reverse; char extra;
    if (sscanf(arg.c_str(), "%d %d %c", &trim, &reverse, &extra) != 2 ||
        trim < -50 || trim > 50 || (reverse != 0 && reverse != 1))
      return "err usage: steering <-50..50 trim> <0|1 reverse>";
    cfg.tune.trim = trim; cfg.tune.reverse = reverse != 0;
    tuneChanged();
    return "ok steering trim=" + String(cfg.tune.trim) + " reverse=" + String(reverse);
  }

  // Atomic, expiring manual control: stale/missing packets cannot leave the tail running.
  if (cmd == "drive") {
    int strength, bias; float hz; char extra;
    if (sscanf(arg.c_str(), "%d %f %d %c", &strength, &hz, &bias, &extra) != 3 ||
        strength < 0 || strength > 100 || !isfinite(hz) || hz < .2f || hz > 20 || bias < -100 || bias > 100)
      return "err usage: drive <0..100> <0.2..20 Hz> <-100..100>";
    cfg.tune.strength = strength; cfg.tune.freq = hz; cfg.tune.bias = bias;
    setState(strength ? ST_FLAP : ST_STANDBY);
    tuneChanged(); remoteDrive = strength != 0; driveAt = millis();
    return "ok drive";
  }
  if (cmd == "beacons") {
    if (state != ST_BEACON) return "err select ble mode first";
    if (!Beacons::begin()) return "err BLE scan failed";
    return Beacons::status();
  }
  if (cmd == "reverse_ble") {
    if (!setState(ST_REVERSE_BLE)) return "err reverse BLE advertising failed";
    Motor::flapStop(); reverseSample.clear(); targetBeacon=0; havePrevious=false; arrived=false; closeAt=0; homingAt=0; homingStatus="idle";
    return "ok reverse BLE (select beacon to swim)";
  }
  if (cmd == "reverse_beacon") {
    int id,strength; float hz; char extra;
    if (sscanf(arg.c_str(),"%d %d %f %c",&id,&strength,&hz,&extra)!=3 || id<1 || id>16 || strength<0 || strength>100 || !isfinite(hz) || hz<.2f || hz>20)
      return "err reverse_beacon <id> <strength> <Hz>";
    if (state!=ST_REVERSE_BLE) return "err select reverse BLE first";
    Motor::flapStop(); targetBeacon=id; havePrevious=false; arrived=false; closeAt=0; homingAt=0; homingStatus="waiting";
    cfg.tune.strength=strength; cfg.tune.freq=hz; cfg.tune.bias=0;
    uint32_t token=esp_random(); if (!token) token=1;
    reverseSample.select(id,token);
    return "ok reverse homing token="+String(token)+" target="+String(id);
  }
  if (cmd == "reverse_rssi") {
    unsigned long token,seq,age; int id; float signal; char extra;
    if (sscanf(arg.c_str(),"%lu %d %lu %f %lu %c",&token,&id,&seq,&signal,&age,&extra)!=5 || id<1 || id>16)
      return "err reverse_rssi <token> <id> <sequence> <RSSI> <age ms>";
    if (state!=ST_REVERSE_BLE || !reverseSample.update(token,id,seq,signal,age,millis())) return "err stale reverse sample or wrong target";
    return "ok reverse sample";
  }
  if (cmd == "ble") {
    if (state == ST_BEACON) {
      Motor::flapStop(); targetBeacon = 0; havePrevious = false; arrived = false; closeAt = 0;
      homingStatus = "idle";
      return "ok BLE mode (select beacon to swim)";
    }
    targetBeacon = 0;
    return setState(ST_BEACON) ? "ok BLE mode (select beacon to swim)" : "err BLE scan failed";
  }
  if (cmd == "beacon") {
    int id; char extra;
    if (sscanf(arg.c_str(), "%d %c", &id, &extra) != 1 || id < 1 || id > 16)
      return "err usage: beacon <1..16>";
    if (state == ST_BEACON) {
      // UDP retries must not tear down BLE or reset an ongoing approach.
      if (targetBeacon != id || arrived) {
        Motor::flapStop(); targetBeacon = id; havePrevious = false; arrived = false;
        closeAt = 0; homingAt = 0; homingStatus = "waiting";
      }
      return "ok beacon homing (experimental RSSI)";
    }
    targetBeacon = id;
    return setState(ST_BEACON) ? "ok beacon homing (experimental RSSI)" : "err BLE scan failed";
  }
  if (cmd == "arrival") {
    float threshold; char extra;
    if (sscanf(arg.c_str(), "%f %c", &threshold, &extra) != 1 || !isfinite(threshold) || threshold < -100 || threshold > -20)
      return "err usage: arrival <-100..-20 dBm>";
    arrivalRssi = threshold;
    return "ok arrival threshold (RAM only)";
  }

  if (cmd == "1" || cmd == "flap")                          { setState(ST_FLAP);    return "ok flap"; }
  if (cmd == "2" || cmd == "standby" || cmd == "stop")      { setState(ST_STANDBY); return "ok standby"; }
  if (cmd == "4" || cmd == "wake")                          { setState(ST_STANDBY); return "ok awake (standby)"; }
  // Three control modes, switch between them at will:
  //   udp    - manual: flap / standby / sleep / wake over UDP, camera OFF, lowest power
  //   yellow - camera follows a yellow square (tail speed from its size)   (also `track`, `5`)
  //   tag    - camera reads AprilTags (action from the tag ID)             (also `6`)
  if (cmd == "udp" || cmd == "manual") { setState(ST_STANDBY); return "ok UDP mode (camera off, standby)"; }
  if (cmd == "5" || cmd == "track" || cmd == "yellow") {
    if (!setState(ST_TRACK)) return "err camera/PSRAM init failed";
    return "ok yellow mode (video: http://" + WiFi.localIP().toString() + "/)";
  }
  if (cmd == "6" || cmd == "tag") {
    if (!setState(ST_TAG)) return "err camera/PSRAM init failed";
    return "ok tag mode (video: http://" + WiFi.localIP().toString() + "/)";
  }
  if (cmd == "boot") {                                        // mode a power-up starts in; remember with `save`
    cfg.bootState = arg.startsWith("tag") ? 2 : (arg.startsWith("track") || arg.startsWith("yellow")) ? 1 : 0;
    return String("ok boot into ") + (cfg.bootState == 2 ? "tag" : cfg.bootState == 1 ? "yellow" : "UDP") + " mode (send save to keep)";
  }
  // --- AprilTag mode (Milestone 7) ---
  if (cmd == "tagsize") {                                     // tagsize <cm>: edge of the black square
    if (v <= 0) return "err usage: tagsize <cm>";
    cfg.tag.size = v / 100.0f; tagSanitize(cfg.tag); Tags::setParams(cfg.tag);
    return "ok tag size " + String(cfg.tag.size * 100, 2) + " cm";
  }
  if (cmd == "calibtag") {                                    // calibtag <cm>: tag straight on at this distance
    if (v <= 0) return "err usage: calibtag <distance cm>";
    char b[160];
    bool ok = Tags::calibrateFocal(cfg.tag, v / 100.0f, b, sizeof b);
    return ok ? String(b) : String("err ") + b;
  }
  if (cmd == "intrinsics") {                                  // intrinsics <fx> <fy> <cx> <cy>
    float fx, fy, cx, cy;
    if (sscanf(arg.c_str(), "%f %f %f %f", &fx, &fy, &cx, &cy) != 4) return "err usage: intrinsics <fx> <fy> <cx> <cy>";
    cfg.tag.fx = fx; cfg.tag.fy = fy; cfg.tag.cx = cx; cfg.tag.cy = cy;
    tagSanitize(cfg.tag); Tags::setParams(cfg.tag);
    return "ok intrinsics";
  }
  if (cmd == "tagmap") {                                      // tagmap <flap> <right> <left> <stop>   (-1 = unused)
    int f, r, l, s2;
    if (sscanf(arg.c_str(), "%d %d %d %d", &f, &r, &l, &s2) != 4) return "err usage: tagmap <flap> <right> <left> <stop>";
    if (f < -1 || f > 586 || r < -1 || r > 586 || l < -1 || l > 586 || s2 < -1 || s2 > 586)
      return "err tag IDs must be -1 or 0..586";
    cfg.tag.idFlap = f; cfg.tag.idRight = r; cfg.tag.idLeft = l; cfg.tag.idStop = s2;
    Tags::setParams(cfg.tag);
    return "ok tag IDs: flap " + String(f) + ", right " + String(r) + ", left " + String(l) + ", stop " + String(s2);
  }
  if (cmd == "tagturn")     { cfg.tag.turnBias = (int)v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok turn bias " + String(cfg.tag.turnBias); }
  if (cmd == "taghold")     { cfg.tag.holdMs = (int)v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok hold " + String(cfg.tag.holdMs) + " ms"; }
  if (cmd == "tagdecimate") { cfg.tag.decimate = v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok decimate " + String(cfg.tag.decimate, 1); }
  if (cmd == "tagflip")     { cfg.tag.vflip = v != 0; Tags::setParams(cfg.tag); return String("ok vflip ") + (cfg.tag.vflip ? "on" : "off"); }
  if (cmd == "tagmirror") {
    if (arg!="0" && arg!="1") return "err tagmirror 0|1";
    cfg.tag.hmirror=arg=="1"; Tags::setParams(cfg.tag); return "ok horizontal mirror "+arg;
  }
  if (cmd == "yellowcolor") {
    float lo,hi,sat,val; char extra;
    if (sscanf(arg.c_str(),"%f %f %f %f %c",&lo,&hi,&sat,&val,&extra)!=4 ||
        !isfinite(lo)||!isfinite(hi)||!isfinite(sat)||!isfinite(val)||lo<0||hi>360||lo>hi||sat<0||sat>1||val<0||val>1)
      return "err yellowcolor hueMin hueMax saturation value";
    cfg.vision.hueMin=lo; cfg.vision.hueMax=hi; cfg.vision.saturation=sat; cfg.vision.value=val;
    Vision::setParams(cfg.vision); return "ok yellow color";
  }
  if (cmd=="yellowmirror" || cmd=="yellowflip") {
    controlStage="yellow orientation";
    if (arg!="0" && arg!="1") return "err orientation 0|1";
    if (cmd=="yellowmirror") cfg.vision.hmirror=arg=="1"; else cfg.vision.vflip=arg=="1";
    Vision::setParams(cfg.vision); return "ok "+cmd+" "+arg;
  }
  // --- yellow square size and speed limits ---
  if (cmd == "selftest") {                                    // run the square detector on synthetic images
    char b[420];
    bool ok = Vision::selfTest(b, sizeof b);
    return String(ok ? "ok " : "FAIL ") + b;
  }
  if (cmd == "fmax" || cmd == "fmin" || cmd == "stoparea" || cmd == "slowarea" || cmd == "min") {
    if (cmd == "fmax") cfg.vision.fmax = v;
    if (cmd == "fmin") cfg.vision.fmin = v;
    if (cmd == "stoparea") cfg.vision.stopPct = v;
    if (cmd == "slowarea") cfg.vision.slowPct = v;
    if (cmd == "min") cfg.vision.minPct = v;
    visionSanitize(cfg.vision);
    Vision::setParams(cfg.vision);
    char b[120];
    snprintf(b, sizeof b, "ok yellow: fmax=%.1f fmin=%.1f min=%.1f%% slow=%.1f%% stop=%.0f%%",
             cfg.vision.fmax, cfg.vision.fmin, cfg.vision.minPct, cfg.vision.slowPct, cfg.vision.stopPct);
    return String(b);
  }
  if (cmd == "3" || cmd == "sleep") {
    wantSleep = true;
    return "ok sleep (polling every " + String(cfg.pollSec) + " s)";
  }
  if (cmd == "bias" || cmd == "b")  { cfg.tune.bias = (int)v;  tuneChanged(); return "ok bias " + String(cfg.tune.bias); }
  if (cmd == "left")   { cfg.tune.bias = -(int)abs(v);  tuneChanged(); return "ok bias " + String(cfg.tune.bias); }
  if (cmd == "right")  { cfg.tune.bias =  (int)abs(v);  tuneChanged(); return "ok bias " + String(cfg.tune.bias); }
  if (cmd == "center") { cfg.tune.bias = 0;             tuneChanged(); return "ok bias 0"; }
  if (cmd == "strength") { cfg.tune.strength = (int)v;  tuneChanged(); return "ok strength " + String(cfg.tune.strength); }
  if (cmd == "freq")     { cfg.tune.freq = v;           tuneChanged(); return "ok freq " + String(cfg.tune.freq, 1); }
  if (cmd == "mode") {
    if (arg != "amp" && arg != "time") return "err mode time|amp";
    cfg.tune.biasMode = arg == "amp" ? 1 : 0; tuneChanged(); return "ok mode " + arg;
  }
  if (cmd == "poll")     { cfg.pollSec = constrain((int)v, 1, 3600); return "ok poll " + String(cfg.pollSec); }
  if (cmd == "ps")       { psLevel = constrain((int)v, 0, 2); applyWifiPs(); return "ok ps " + String(psLevel); }
  if (cmd == "status")   return statusLine();
  if (cmd == "save")     { settingsSave(cfg); return "ok saved"; }
  if (cmd == "portal")   { wantPortal = true; return "ok opening portal: join Wi-Fi Flapper-Setup"; }
  if (cmd == "reboot")   { wantReboot = true; return "ok rebooting"; }
  return "err unknown command";
}

// The portal's test buttons may only touch motion/tuning, never sleep/reboot.
static String portalHook(const String &c) {
  if (c.startsWith("flap") || c.startsWith("standby") || c.startsWith("bias") ||
      c.startsWith("strength") || c.startsWith("freq") || c.startsWith("mode"))
    return handle(c);
  return "n/a";
}

static void reply(const Cmd &c, const String &r) {
  controlStage="UDP reply";
  if(!UdpTransport::send((const uint8_t *)r.c_str(),r.length(),c.ip,c.port)) {
    DIAG_EVERY(5000,"UDP reply queue full");
  }
}

static void openPortal() {
  remoteDrive = false; Beacons::end();
  if (camMode(state)) leaveCam(state);
  Motor::flapStop();
  state = ST_STANDBY;
  if (udpUp) { UdpTransport::stop(); udpUp = false; }
  WiFi.disconnect(true, false);
  Portal::begin(cfg, portalHook);
}

// Handle one received command and any follow-up actions (sleep/reboot/portal).
static void process(const Cmd &c) {
  if (c.kind == 1) { applyVisionHz(c.hz); return; }
  if (c.kind == 2) { applyTagAction((int)c.hz); return; }
  if (c.kind == 3) { setState(c.hz == 2 ? ST_TAG : c.hz == 1 ? ST_TRACK : ST_STANDBY); return; }
  String r = handle(c.text);
  reply(c, r);
  if (wantSleep)  { delay(40); goSleep(); }               // let the ack leave the radio first
  if (wantReboot) { delay(40); ESP.restart(); }
  if (wantPortal) {
    wantPortal = false;
    delay(40);
    openPortal();
  }
}

// If an idle robot loses its Wi-Fi for a while, pop up the setup portal so it can be pointed at a new network.
// (The portal closes itself after 5 min and the robot deep-sleeps and retries.)
static uint32_t linkDownSince = 0;
static void checkLink() {
  if ((remoteDrive || state == ST_BEACON || state == ST_REVERSE_BLE) && WiFi.status() != WL_CONNECTED) {
    setState(ST_STANDBY); homingStatus = "wifi_lost";
  }
  if (state != ST_STANDBY || WiFi.status() == WL_CONNECTED) { linkDownSince = 0; return; }
  if (!linkDownSince) linkDownSince = millis();
  else if (millis() - linkDownSince > LINK_LOST_MS) { linkDownSince = 0; LOG("link lost, opening portal\n"); openPortal(); }
}

// ---------------------------------------------------------------- boot flows

// Deep-sleep wake: fast reconnect, listen briefly, go back to sleep unless told otherwise.
static void pollWindow() {
  if (!connectAny(POLL_CONNECT_MS, true)) goSleep();
  startUdp();
  uint32_t t0 = millis();
  while (millis() - t0 < POLL_LISTEN_MS) {
    Cmd c;
    if (xQueueReceive(q, &c, pdMS_TO_TICKS(25)) == pdTRUE) {
      process(c);                                       // may goSleep()
      if (state != ST_SLEEP) { rtc.state = state; return; }
      t0 = millis();                                    // non-wake command: keep listening
    }
  }
  goSleep();
}

static bool bootButtonPressed() {
#if !FLAPPER_BOOT_BUTTON
  return false;                                         // BOOT ignored (e.g. a stuck button)
#endif
  pinMode(0, INPUT_PULLUP);                             // BOOT button, GPIO0
  uint32_t t0 = millis();
  while (millis() - t0 < BOOT_BTN_MS) {
    if (!digitalRead(0)) return true;
    delay(10);
  }
  return false;
}

void setup() {
  controlTask=xTaskGetCurrentTaskHandle();
  bootId = esp_random();
  Diag::begin(bootId,resetName());
  const bool stalledBoot=controlStallReset==CONTROL_STALL_MAGIC;
  controlStallReset=0;
  if (stalledBoot) Diag::event("recovered control stall; standby");
  WiFi.onEvent([](arduino_event_id_t event,arduino_event_info_t info) {
    if (event==ARDUINO_EVENT_WIFI_STA_DISCONNECTED) Diag::event("wifi disconnected reason=%u",info.wifi_sta_disconnected.reason);
    if (event==ARDUINO_EVENT_WIFI_STA_GOT_IP) Diag::event("wifi connected");
  });
  const bool updatedBoot = Ota::safeBoot();
  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  Motor::begin();

  bool timerWake = cause == ESP_SLEEP_WAKEUP_TIMER && rtc.magic == RTC_MAGIC;
  if (!timerWake) {
    memset(&rtc, 0, sizeof rtc);
    rtc.magic = RTC_MAGIC;
    rtc.state = ST_STANDBY;
  }
  state = (State)rtc.state;

  settingsLoad(cfg);
  if (timerWake && rtc.haveTune) cfg.tune = rtc.tune;
  Motor::setTune(cfg.tune);

#if FLAPPER_LOG
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);        // never block on a full USB buffer when no monitor is open
#endif
  q = xQueueCreate(8, sizeof(Cmd));

  if (timerWake && state == ST_SLEEP) {
    pollWindow();                                       // returns only if we were woken
  } else {
    bool forcePortal = !timerWake && bootButtonPressed();
    if (forcePortal || !connectAny(CONNECT_MS, false)) {
      LOG("starting setup portal\n");
      Portal::begin(cfg, portalHook);
      return;
    }
  }
  startUdp();
  enablePowerSave();
  // After a power-up (not a deep-sleep poll) start the saved mode: 0 standby, 1 yellow tracking, 2 AprilTag.
  const bool faultReset = esp_reset_reason()==ESP_RST_PANIC || esp_reset_reason()==ESP_RST_BROWNOUT ||
    esp_reset_reason()==ESP_RST_TASK_WDT || esp_reset_reason()==ESP_RST_INT_WDT || esp_reset_reason()==ESP_RST_WDT;
  if (!timerWake && !faultReset && !updatedBoot && !stalledBoot && state == ST_STANDBY && cfg.bootState &&
      !setState(cfg.bootState == 2 ? ST_TAG : ST_TRACK)) LOG("boot mode failed to start\n");
  LOG("%s\n", statusLine().c_str());
  if (xTaskCreatePinnedToCore(controlGuard,"controlGuard",3072,nullptr,2,nullptr,0)!=pdPASS)
    Diag::event("control guard allocation failed");
}

static void serialDiagnostics() {
#if FLAPPER_LOG
  static char line[48]; static size_t used=0; static bool overflow=false;
  static String pending; static size_t sent=0;
  static bool bench=false; static Tune beforeBench; static uint32_t testUntil=0;
  if(testUntil && int32_t(millis()-testUntil)>=0) {
    testUntil=0; setState(ST_STANDBY); cfg.tune=beforeBench; Motor::setTune(cfg.tune); bench=false;
    Diag::event("AprilTag motor bench test ended");
  }
  if (!Serial) { pending=""; sent=0; return; }
  if (sent<pending.length()) {
    size_t room=Serial.availableForWrite();
    size_t amount=min((size_t)256,min(room,pending.length()-sent));
    if (amount) sent+=Serial.write((const uint8_t *)pending.c_str()+sent,amount);
    if (sent<pending.length()) return;
    pending=""; sent=0;
  }
  for (unsigned budget=64;budget && Serial.available();budget--) {
    char c=Serial.read(); if (c=='\r') continue;
    if (c!='\n') { if (used<sizeof(line)-1) line[used++]=c; else overflow=true; continue; }
    line[used]=0;
    if (overflow) pending="err command too long";
    else if (!strcmp(line,"diag")) pending=Diag::summary();
    else if (!strcmp(line,"frame")) pending=CamServer::debugFrame();
    else if (!strcmp(line,"status")) pending=statusLine();
    else if (!strcmp(line,"standby")) { setState(ST_STANDBY); pending="ok standby"; }
    else if (!strcmp(line,"test yellow") || !strcmp(line,"test tag")) {
      if(!bench) { beforeBench=cfg.tune; bench=true; }
      testUntil=0;
      setState(ST_STANDBY); cfg.tune.strength=0; Motor::setTune(cfg.tune);
      pending=setState(!strcmp(line,"test tag") ? ST_TAG : ST_TRACK) ? "ok camera test strength=0 (not saved)" : "err camera init";
    }
    else if (!strcmp(line,"test flap")) {
      if(!bench || state!=ST_TAG || Tags::info().action!=Tags::ACT_FLAP) pending="err show forward AprilTag during test tag first";
      else { cfg.tune.strength=45; cfg.tune.freq=2.5f; testUntil=millis()+5000; pending="ok 5-second AprilTag motor test"; }
    }
    else if (!strcmp(line,"test end")) {
      testUntil=0;
      setState(ST_STANDBY);
      if(bench) { cfg.tune=beforeBench; Motor::setTune(cfg.tune); bench=false; }
      pending="ok test ended; tune restored";
    }
    else if (!strncmp(line,"yellowcolor ",12)) pending=handle(String(line));
    else if (!strcmp(line,"save") && !bench) pending=handle("save");
    else if (!strcmp(line,"logs") || !strncmp(line,"logs ",5)) pending=Diag::read(used>4 ? strtoul(line+5,nullptr,10) : 0);
    else pending="err USB supports status, diag, logs, frame, standby";
    pending+='\n'; sent=0;
    used=0; overflow=false;
    break;
  }
#endif
}

void loop() {
  controlBeat=millis(); controlWatch=!Ota::active; controlStage="USB diagnostics";
  serialDiagnostics();
  controlStage="heartbeat";
  Diag::heartbeat(state==ST_TAG ? "tag" : state==ST_TRACK ? "yellow" : "other");
  controlStage="OTA"; controlWatch=!Ota::active; Ota::loop();
  if (Portal::active()) {
    if (Portal::loop()) goSleep();                      // nobody configured it: back to low power, retry later
    Motor::service();
    delay(2);
    return;
  }

  uint32_t w = Motor::msToNext();
#if FLAPPER_LOG
  if (Serial) w=min(w,(uint32_t)25);
#endif
  if (Ota::active) w = min(w,(uint32_t)5);
  if (remoteDrive || state == ST_BEACON || state == ST_REVERSE_BLE || camMode(state)) w = min(w, (uint32_t)50);
  Cmd c;
  // Blocks (and lets the CPU light-sleep) until a packet arrives or the next stroke edge.
  // (idle wake-up every 10 s only to check the Wi-Fi link)
  controlStage="queue wait";
  if (xQueueReceive(q, &c, w == UINT32_MAX ? pdMS_TO_TICKS(10000) : pdMS_TO_TICKS(w)) == pdTRUE) {
    controlStage="command"; process(c);
  }
  controlStage="Wi-Fi check";
  checkLink();
  if (remoteDrive && millis() - driveAt > 750) setState(ST_STANDBY);
  if (camMode(state) && millis() - cameraAt > (state == ST_TRACK ? 1000u : (uint32_t)cfg.tag.holdMs)) Motor::flapStop();
  if ((state == ST_BEACON || state == ST_REVERSE_BLE) && millis() - homingAt >= 100) {
    float rssi; uint32_t age;
    if (!targetBeacon) { Motor::flapStop(); homingStatus = "idle"; }
    else if (!(state==ST_REVERSE_BLE ? reverseSample.reading(millis(),rssi,age) : Beacons::reading(targetBeacon,rssi,age))) {
      Motor::flapStop(); havePrevious = false; closeAt = 0; homingStatus = "signal_lost";
    } else if (arrived) {
      Motor::flapStop(); homingStatus = "arrived";
    } else if (rssi >= arrivalRssi) {
      Motor::flapStop(); homingStatus = "checking_arrival";
      if (age > (state==ST_REVERSE_BLE ? 1500u : 500u)) closeAt = 0; // reverse samples expire before a single packet can confirm arrival
      else {
        if (!closeAt) closeAt = millis();
        if (millis() - closeAt >= 2000) { arrived = true; homingStatus = "arrived"; }
      }
    } else {
      closeAt = 0;
      // One antenna cannot measure bearing. Probe forward, curve when signal worsens.
      if (!havePrevious || millis() - homingAt >= 1500) {
        Tune t = cfg.tune;
        t.bias = havePrevious && rssi < previousRssi - 1.5f ? 65 : 0;
        previousRssi = rssi; havePrevious = true; homingAt = millis();
        if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
        homingStatus = t.bias ? "searching" : "approaching";
      }
    }
  }
  controlStage="motor service"; Motor::service();
}
