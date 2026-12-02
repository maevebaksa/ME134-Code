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
#include <AsyncUDP.h>
#include <esp_sleep.h>
#include <esp_pm.h>
#if __has_include("secrets.h")
#include "secrets.h"      // DEFAULT_WIFI_SSID / DEFAULT_WIFI_PASS (not committed; see secrets.example.h)
#endif
#include "settings.h"
#include "motor.h"
#include "portal.h"
#include "vision.h"
#include "tags.h"

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

enum State : uint8_t { ST_STANDBY, ST_FLAP, ST_SLEEP, ST_TRACK, ST_TAG, ST_DECK, ST_MANUALCAM };
static const char *const STATE_NAME[] = {"standby", "flap", "sleep", "track", "tag", "deck", "manualcam"};

static const uint32_t RTC_MAGIC       = 0xF1A9BEEF;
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
static AsyncUDP udp;
static QueueHandle_t q;
static bool udpUp = false;
static bool wantSleep = false, wantReboot = false, wantPortal = false;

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
struct Net { const char *ssid, *pass, *ip, *gw, *mask; };   // ip/gw/mask null = DHCP

#ifdef KNOWN_NETWORKS
static const Net KNOWN[] = KNOWN_NETWORKS;
static const int NKNOWN = sizeof(KNOWN) / sizeof(KNOWN[0]);
#else
static const Net KNOWN[1] = {{"", "", nullptr, nullptr, nullptr}};
static const int NKNOWN = 0;
#endif
static const int MAX_NETS = 12;

static int netList(Net out[MAX_NETS]) {
  int n = 0;
  for (int i = 0; i < NKNOWN && n < MAX_NETS - 1; i++)
    if (KNOWN[i].ssid[0]) out[n++] = KNOWN[i];
  bool dup = false;
  for (int i = 0; i < n; i++) dup |= !strcmp(out[i].ssid, cfg.ssid);
  if (cfg.ssid[0] && !dup) out[n++] = {cfg.ssid, cfg.pass, cfg.useStatic ? cfg.ip : nullptr, cfg.gw, cfg.mask};
  return n;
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
  udp.listen(cfg.port);
  udp.onPacket([](AsyncUDPPacket p) {
    Cmd c;
    size_t n = min(p.length(), sizeof(c.text) - 1);
    memcpy(c.text, p.data(), n);
    c.text[n] = 0;
    c.ip = p.remoteIP();
    c.port = p.remotePort();
    xQueueSend(q, &c, 0);
  });
  udpUp = true;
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
  static const char *ok[] = {"calibrate", "whitecal", "wb", "gains", "hue", "fmax", "fmin", "stoparea", "slowarea",
                             "min", "exposure", "sat", "val", "lock", "unlock", "tagsize", "calibtag", "tagmap",
                             "tagturn", "taghold", "tagdecimate", "tagflip", "intrinsics", "save", "status"};
  for (const char *p : ok)
    if (c.startsWith(p)) return handle(c);
  return "n/a";
}

static bool deckMode(State s) { return s == ST_DECK || s == ST_MANUALCAM; }
static bool camMode(State s) { return s == ST_TRACK || s == ST_TAG || s == ST_MANUALCAM; }
static uint32_t lastDrive = 0;
static bool deckDriving = false;
static bool deckPermit = false;
static void stopDeck() { Motor::flapStop(); deckDriving = false; }
static void deckWatchdog() {
  if (deckMode(state) && deckDriving &&
      (millis() - lastDrive >= 750 || WiFi.status() != WL_CONNECTED)) {
    stopDeck();
    deckPermit = false; // delayed packets cannot restart after the watchdog trips
  }
}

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
  if (state != ST_TRACK) return;
  if (hz <= 0) { Motor::flapStop(); return; }
  Tune t = cfg.tune;                          // strength / bias come from the user, rate from the camera
  t.freq = hz;
  tuneSanitize(t);
  if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
}

// AprilTag actions: stop / flap straight / turn left / turn right (turning = flapping with a bias).
static void applyTagAction(int act) {
  if (state != ST_TAG) return;
  if (act == Tags::ACT_STOP) { Motor::flapStop(); return; }
  Tune t = cfg.tune;
  t.bias = act == Tags::ACT_LEFT ? -cfg.tag.turnBias : act == Tags::ACT_RIGHT ? cfg.tag.turnBias : 0;
  tuneSanitize(t);
  if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
}

// Camera modes need bandwidth and CPU: radio always on at full power, 240 MHz. Undone on exit.
static bool enterCam(State s) {
  setCpuFrequencyMhz(240);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  bool ok = s != ST_TAG ? Vision::begin(cfg.vision, s == ST_TRACK ? visionTarget : nullptr, camCmd)
                          : Tags::begin(cfg.tag, tagAction, camCmd);
  if (ok) return true;
  WiFi.setTxPower(WIFI_POWER_11dBm);
  applyWifiPs();
  setCpuFrequencyMhz(80);
  return false;
}

static void leaveCam(State s) {
  if (s != ST_TAG) Vision::end(); else Tags::end();
  Motor::flapStop();
  WiFi.setTxPower(WIFI_POWER_11dBm);
  applyWifiPs();
  setCpuFrequencyMhz(80);
}

static bool setState(State s) {
  if (s == state) return true;
  if (state == ST_FLAP) Motor::flapStop();
  if (deckMode(state)) { stopDeck(); deckPermit = false; }
  if (camMode(state)) leaveCam(state);
  if (s == ST_FLAP) Motor::flapStart(cfg.tune);
  if (camMode(s) && !enterCam(s)) { state = ST_STANDBY; return false; }
  state = s;
  return true;
}

[[noreturn]] static void goSleep() {
  if (camMode(state)) leaveCam(state);
  Motor::flapStop();
  state = ST_SLEEP;
  rtc.state = ST_SLEEP;
  rtc.tune = cfg.tune;
  rtc.haveTune = true;
  if (Portal::active()) Portal::end();
  if (udpUp) udp.close();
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
  s += String(" control=") + (state == ST_TRACK ? "yellow" : state == ST_TAG ? "tag" : state == ST_MANUALCAM ? "manualcam" : state == ST_DECK ? "deck" : "udp");
  if (deckMode(state)) {
    s += String(" driving=") + (deckDriving ? "1" : "0");
    s += String(" armed=") + (deckPermit ? "1" : "0");
  }
  s += " heap=" + String(ESP.getFreeHeap() / 1024) + "k/" + String(ESP.getMaxAllocHeap() / 1024) + "k psram=" +
       String(ESP.getFreePsram() / 1024) + "k";
  if (state == ST_TRACK) {
    Vision::Info i = Vision::info();
    char t[96];
    snprintf(t, sizeof t, " area=%.1f%% tail=%.1fHz fps=%.0f seen=%u", i.areaPct, i.hz, i.fps, i.status);
    s += t;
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
  }
  return s;
}

static void tuneChanged() {
  tuneSanitize(cfg.tune);
  if (!deckMode(state)) Motor::setTune(cfg.tune);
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

  // Explicit controller mode: no motion until a fresh, valid drive packet.
  if (cmd == "deck" || cmd == "manualcam") {
    if (!setState(cmd == "manualcam" ? ST_MANUALCAM : ST_DECK))
      return "err camera/PSRAM init failed";
    stopDeck();
    deckPermit = true;
    return String("ok ") + cmd;
  }
  if (cmd == "drive") {
    if (!deckMode(state)) return "err select deck or manualcam first";
    int bias, strength; char extra;
    if (sscanf(arg.c_str(), "%d %d %c", &bias, &strength, &extra) != 2 ||
        bias < -100 || bias > 100 || strength < 0 || strength > 100) {
      stopDeck();
      return "err usage: drive <-100..100> <0..100>";
    }
    if (!strength) { stopDeck(); return "ok drive stopped"; }
    if (!deckPermit) return "err controller disarmed; select mode again";
    Tune t = cfg.tune;
    t.bias = bias; t.strength = strength; tuneSanitize(t);
    lastDrive = millis();
    deckDriving = true;
    if (Motor::running()) Motor::setTune(t); else Motor::flapStart(t);
    return "ok drive";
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
    cfg.tag.idFlap = f; cfg.tag.idRight = r; cfg.tag.idLeft = l; cfg.tag.idStop = s2;
    Tags::setParams(cfg.tag);
    return "ok tag IDs: flap " + String(f) + ", right " + String(r) + ", left " + String(l) + ", stop " + String(s2);
  }
  if (cmd == "tagturn")     { cfg.tag.turnBias = (int)v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok turn bias " + String(cfg.tag.turnBias); }
  if (cmd == "taghold")     { cfg.tag.holdMs = (int)v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok hold " + String(cfg.tag.holdMs) + " ms"; }
  if (cmd == "tagdecimate") { cfg.tag.decimate = v; tagSanitize(cfg.tag); Tags::setParams(cfg.tag); return "ok decimate " + String(cfg.tag.decimate, 1); }
  if (cmd == "tagflip")     { cfg.tag.vflip = v != 0; Tags::setParams(cfg.tag); return String("ok vflip ") + (cfg.tag.vflip ? "on" : "off"); }
  // --- yellow tracking tuning (see README) ---
  if (cmd == "calibrate" || cmd == "whitecal") {
    char b[160];
    bool ok = cmd == "calibrate" ? Vision::calibrateYellow(cfg.vision, b, sizeof b)
                                 : Vision::whiteBalance(cfg.vision, b, sizeof b);
    if (ok) Vision::setParams(cfg.vision);
    return ok ? String(b) : String("err ") + b;
  }
  if (cmd == "wb" && arg.startsWith("auto")) { Vision::unlockWb(cfg.vision); return "ok white balance auto"; }
  if (cmd == "lock" || cmd == "unlock") {                    // freeze / release white balance + exposure + gain
    char b[160];
    bool ok = cmd == "lock" ? Vision::lockNow(cfg.vision, b, sizeof b) : Vision::unlock(cfg.vision, b, sizeof b);
    return ok ? String(b) : String("err ") + b;
  }
  if (cmd == "gains") {                                       // gains <r> <g> <b>, 1.0 = neutral
    float r, g, b;
    if (sscanf(arg.c_str(), "%f %f %f", &r, &g, &b) != 3) return "err usage: gains <r> <g> <b>";
    cfg.vision.gainR = r; cfg.vision.gainG = g; cfg.vision.gainB = b; cfg.vision.wbManual = true;
    visionSanitize(cfg.vision);
    Vision::setParams(cfg.vision);
    return "ok gains";
  }
  if (cmd == "hue") {                                         // hue <lo> <hi>  (degrees, yellow = 60)
    float lo, hi;
    if (sscanf(arg.c_str(), "%f %f", &lo, &hi) != 2) return "err usage: hue <lo> <hi>";
    cfg.vision.hueLo = lo; cfg.vision.hueHi = hi;
    visionSanitize(cfg.vision);
    Vision::setParams(cfg.vision);
    return "ok hue " + String(cfg.vision.hueLo, 0) + ".." + String(cfg.vision.hueHi, 0);
  }
  if (cmd == "fmax" || cmd == "fmin" || cmd == "stoparea" || cmd == "slowarea" || cmd == "min" ||
      cmd == "exposure" || cmd == "sat" || cmd == "val") {
    if (cmd == "fmax") cfg.vision.fmax = v;
    if (cmd == "fmin") cfg.vision.fmin = v;
    if (cmd == "stoparea") cfg.vision.stopPct = v;
    if (cmd == "slowarea") cfg.vision.slowPct = v;
    if (cmd == "min") cfg.vision.minPct = v;
    if (cmd == "exposure") cfg.vision.exposure = (int)v;
    if (cmd == "sat") cfg.vision.satMin = v;
    if (cmd == "val") cfg.vision.valMin = v;
    visionSanitize(cfg.vision);
    if (cmd == "exposure") Vision::setExposure(cfg.vision);     // manual exposure + fixed gain at this value
    else Vision::setParams(cfg.vision);
    char b[160];
    snprintf(b, sizeof b, "ok track fmax=%.1f fmin=%.1f min=%.1f%% slow=%.1f%% stop=%.0f%% exposure=%u hue=%.0f..%.0f sat>=%.2f val>=%.2f",
             cfg.vision.fmax, cfg.vision.fmin, cfg.vision.minPct, cfg.vision.slowPct, cfg.vision.stopPct,
             cfg.vision.exposure, cfg.vision.hueLo, cfg.vision.hueHi, cfg.vision.satMin, cfg.vision.valMin);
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
  if (cmd == "mode")     { cfg.tune.biasMode = arg.startsWith("amp") ? 1 : 0; tuneChanged(); return "ok mode " + arg; }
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
  size_t n = udp.writeTo((const uint8_t *)r.c_str(), r.length(), c.ip, c.port);
  LOG("tx %u/%u to %s:%u\n", (unsigned)n, (unsigned)r.length(), c.ip.toString().c_str(), c.port);
}

static void openPortal() {
  if (camMode(state)) leaveCam(state);
  Motor::flapStop();
  state = ST_STANDBY;
  if (udpUp) { udp.close(); udpUp = false; }
  WiFi.disconnect(true, false);
  Portal::begin(cfg, portalHook);
}

// Handle one received command and any follow-up actions (sleep/reboot/portal).
static void process(const Cmd &c) {
  if (c.kind == 1) { applyVisionHz(c.hz); return; }
  if (c.kind == 2) { applyTagAction((int)c.hz); return; }
  if (c.kind == 3) { setState(c.hz == 2 ? ST_TAG : c.hz == 1 ? ST_TRACK : ST_STANDBY); return; }
  LOG("rx '%s'\n", c.text);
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
  if (!timerWake && state == ST_STANDBY && cfg.bootState &&
      !setState(cfg.bootState == 2 ? ST_TAG : ST_TRACK)) LOG("boot mode failed to start\n");
  LOG("%s\n", statusLine().c_str());
}

void loop() {
  if (Portal::active()) {
    if (Portal::loop()) goSleep();                      // nobody configured it: back to low power, retry later
    Motor::service();
    delay(2);
    return;
  }

  deckWatchdog();
  uint32_t w = Motor::msToNext();
  if (deckMode(state) && w > 50) w = 50;
  Cmd c;
  // Blocks (and lets the CPU light-sleep) until a packet arrives or the next stroke edge.
  // (idle wake-up every 10 s only to check the Wi-Fi link)
  if (xQueueReceive(q, &c, w == UINT32_MAX ? pdMS_TO_TICKS(10000) : pdMS_TO_TICKS(w)) == pdTRUE) process(c);
  deckWatchdog();
  checkLink();
  Motor::service();
}
