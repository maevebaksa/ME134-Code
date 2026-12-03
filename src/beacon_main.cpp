// ESP32-C6 / ESP32-WROOM-32E BLE anchor. Wi-Fi is configuration/telemetry only.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <esp_sleep.h>
#include "networks.h"
#include "beacon_identify.h"
#include "beacon_sleep.h"
#include "reverse_ble.h"
#include "ota_service.h"
#ifndef BEACON_LED_PIN
#define BEACON_LED_PIN -1
#endif
#ifndef BEACON_LED_ACTIVE_LOW
#define BEACON_LED_ACTIVE_LOW 0
#endif
static uint8_t id = 1;
static uint32_t bootId = 0;
static bool sleeping = false;
static constexpr uint32_t SLEEP_SECONDS = 10, RTC_MAGIC = 0xBEAC0011;
RTC_DATA_ATTR static uint32_t sleepMagic = 0;
RTC_DATA_ATTR static bool sleepWanted = false;
RTC_DATA_ATTR static uint8_t wakeNetwork = 0;
static uint32_t bootAt = 0, awakeUntil = 0, sleepAt = 0;
static bool listening = false, sleepPending = false;
static BeaconIdentify identification;
static void ledService() {
  if (BEACON_LED_PIN < 0) return;
  bool on = identification.on(millis());
  digitalWrite(BEACON_LED_PIN, on != bool(BEACON_LED_ACTIVE_LOW) ? HIGH : LOW);
}
static String identify() {
  if (BEACON_LED_PIN < 0) return "err no identification LED configured";
  identification.start(millis()); ledService();
  if (sleeping) { sleepPending = false; listening = true; awakeUntil = millis() + 8500; }
  return "ok identifying id=" + String(id) + " seconds=8";
}

static Config cfg;
static WebServer web(80);
static WiFiUDP udp;
static int8_t tx = 9;
#if CONFIG_IDF_TARGET_ESP32
static constexpr int TX_MIN = -12, TX_MAX = 9;
#else
static constexpr int TX_MIN = -24, TX_MAX = 20;
#endif
static bool ap = false, connected = false;
static uint32_t attemptAt = 0;
static uint32_t connectAt = 0;
static bool connectPending = false;
static int nextNet = 0;
static Net networks[MAX_NETS];
static int count = 0;
static volatile uint8_t disconnectReason = 0;

static void advertise() {
  auto adv = NimBLEDevice::getAdvertising();
  adv->stop();
  NimBLEDevice::setPower(tx);
  NimBLEAdvertisementData data;
  const uint8_t payload[] = {0xff, 0xff, 'F', 'I', 'S', 1, id};
  data.setFlags(0x06);
  data.setName("FishBeacon-" + std::to_string(id));
  data.setManufacturerData(std::string((const char *)payload, sizeof payload));
  adv->setAdvertisementData(data);
  adv->setMinInterval(80);   // 50 ms in 0.625 ms units
  adv->setMaxInterval(160);
  if (!sleeping) adv->start();
}
static String status() {
  return "device=beacon id=" + String(id) + " tx=" + String(tx) +
    " boot_id=" + String(bootId,HEX) +
    " mode=" + String(sleeping ? "sleeping" : "awake") + " poll=" + String(SLEEP_SECONDS) +
    " mac=" + WiFi.macAddress() +
    " identifying=" + String(identification.active ? 1 : 0) + " led_pin=" + String(BEACON_LED_PIN) +
    " tx_actual=" + String(NimBLEDevice::getPower(NimBLETxPowerType::Advertise)) +
    " ip=" + WiFi.localIP().toString() + " rssi=" + String(WiFi.RSSI()) + ReverseBle::status() + Ota::status();
}
static String beaconControl(const String &command) {
  if (command == "ota") {
    ReverseBle::stop();
    sleepWanted=false; sleepPending=false; sleeping=false; NimBLEDevice::getAdvertising()->stop();
    String reply=Ota::begin(cfg);
    if (!Ota::active) advertise();
    return reply;
  }
  if (Ota::active && command!="status") return "err firmware upload active";
  if (command.startsWith("reverse ")) {
    String identity=command.substring(8);
    if (identity=="off") { ReverseBle::stop(); return status(); }
    if (sleeping) return "err wake beacon first";
    if (!ReverseBle::start(identity)) return "err reverse scan failed or invalid fish MAC";
    return status();
  }
  if (command == "identify") return identify();
  if (command == "sleep") {
    ReverseBle::stop();
    sleeping = true; NimBLEDevice::getAdvertising()->stop();
    identification.active = false; ledService();
    sleepWanted = true; sleepMagic = RTC_MAGIC; sleepPending = true; sleepAt = millis() + 350;
    return "ok beacon sleeping poll=" + String(SLEEP_SECONDS) + " id=" + String(id);
  }
  if (command == "wake") {
    sleepWanted = false; sleepPending = false;
    if (sleeping) { sleeping = false; advertise(); }
    return "ok beacon awake id=" + String(id);
  }
  return status();
}
static void sleepService() {
  if (!sleeping) return;
  uint32_t now = millis();
  bool due = beaconSleepDue(now, bootAt, listening, awakeUntil, sleepPending, sleepAt);
  if (!due) return;
  sleepWanted = true; sleepMagic = RTC_MAGIC;
  // If this network did not connect, try the next shared network on the next wake.
  if (count) wakeNetwork = connected ? (nextNet+count-1)%count : nextNet%count;
  identification.active = false; ledService();
  WiFi.disconnect(true, false);
  esp_sleep_enable_timer_wakeup(uint64_t(SLEEP_SECONDS)*1000000ULL);
  esp_deep_sleep_start();
}
// USB provisioning keeps one identical firmware image for every beacon.
// Commands never reveal network passwords. IDs persist in NVS across reflashes.
static void serialService() {
  static char line[48];
  static unsigned used = 0;
  static bool overflow = false;
  for (int budget = 64; budget && Serial.available(); --budget) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (used < sizeof(line)-1 && !overflow) line[used++] = c;
      else overflow = true;
      continue;
    }
    line[used] = 0;
    if (overflow) Serial.println("err command too long");
    else if (!strcmp(line, "status")) Serial.println(status());
    else if (!strcmp(line, "network")) {
      Serial.printf("wifi_status=%d reason=%u configured_networks=%d\n", (int)WiFi.status(), disconnectReason, count);
      for (int i=0; i<count; ++i) Serial.printf("configured_ssid=%s\n", networks[i].ssid);
    } else if (!strcmp(line, "scan")) {
      connectPending = false;
      WiFi.disconnect(false, false); delay(200);
      int n=WiFi.scanNetworks();
      Serial.printf("scan_count=%d\n", n);
      for (int i=0; i<n; ++i) Serial.printf("ssid=%s rssi=%d channel=%d auth=%d\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i), (int)WiFi.encryptionType(i));
      WiFi.scanDelete();
      attemptAt = millis()-15000;
    }
    else if (!strcmp(line, "identify") || !strcmp(line, "sleep") || !strcmp(line, "wake"))
      Serial.println(beaconControl(line));
    else if (!strcmp(line, "identity")) {
      Serial.printf("chip=%s mac=%012llX beacon=%u\n", ESP.getChipModel(),
                    (unsigned long long)ESP.getEfuseMac(), id);
    } else {
      int newId; char extra;
      if (sscanf(line, "id %d %c", &newId, &extra) != 1 || newId < 1 || newId > 16)
        Serial.println("err commands: status | identity | identify | sleep | wake | network | scan | id <1..16>");
      else {
        Preferences p;
        if (!p.begin("beacon", false)) Serial.println("err storage unavailable");
        else {
          bool saved = p.putUChar("id", newId) == 1;
          p.end();
          if (!saved) Serial.println("err ID not saved");
          else { id = newId; advertise(); Serial.println("ok " + status()); }
        }
      }
    }
    used = 0; overflow = false;
  }
}
static void openAP() {
  if (ap) return;
  WiFi.mode(WIFI_AP_STA);
  String name = "FishBeacon-" + String(id) + "-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  WiFi.softAP(name.c_str(), "flapper1234");
  ap = true;
  Serial.printf("Setup: %s http://192.168.4.1\n", name.c_str());
}
static const char PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content="width=device-width,initial-scale=1">
<title>Fish beacon setup</title><style>body{font:20px system-ui;max-width:32rem;margin:2rem auto}input,button{font:inherit;padding:8px;margin:6px}label{display:block}</style>
<h1>Fish beacon</h1><p>Give each beacon a unique ID (1–16). Wi-Fi uses DHCP to avoid IP collisions with the fish.</p>
<form method=post action=/identify><button>Blink to identify (8 seconds)</button></form>
<form method=post action=/sleep><button>Deep sleep</button></form>
<form method=post action=/wake><button>Wake beacon</button></form>
<p>Sleep stops BLE and wakes every 10 seconds to check Wi-Fi for a Wake command. Use the Deck's retrying Wake button. Power cycling starts awake.</p>
<form method=post action=/configure><label>Beacon ID <input name=id type=number min=1 max=16 required></label>
<label>BLE power (dBm) <input name=tx type=number min=%TX_MIN% max=%TX_MAX% value=%TX% required></label>
<button>Save beacon</button></form><h2>Wi-Fi</h2><p>Leave this form alone to keep the shared firmware networks.</p>
<form method=post action=/wifi><label>SSID <input name=ssid maxlength=32 required></label>
<label>Password <input name=pass type=password maxlength=64></label><button>Save network and restart</button></form>
<p><a href=/status>Status</a> · <a href=/scan>Scan networks</a></p>)HTML";

void setup() {
  bootId = esp_random();
  bootAt = millis();
  sleeping = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER && sleepMagic == RTC_MAGIC && sleepWanted;
  if (!sleeping) { sleepWanted = false; wakeNetwork = 0; }
  Serial.begin(115200);
  if (BEACON_LED_PIN >= 0) { pinMode(BEACON_LED_PIN, OUTPUT); ledService(); }
  settingsLoad(cfg);
  Preferences p; p.begin("beacon", false);
  id = constrain(p.getUChar("id", 1), 1, 16);
  if (!p.getBool("power_v2", false)) { p.putChar("tx", 9); p.putBool("power_v2", true); }
  tx = constrain(p.getChar("tx", 9), TX_MIN, TX_MAX); p.end();
  NimBLEDevice::init("FishBeacon");
  advertise();
  count = networkList(cfg, networks, true);
  if (sleeping && count) nextNet = wakeNetwork % count;
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    if (info.wifi_sta_disconnected.reason != WIFI_REASON_STA_LEAVING)
      disconnectReason = info.wifi_sta_disconnected.reason;
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.persistent(false); WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(false);
  web.on("/", [] {
    String page(PAGE); page.replace("%TX_MIN%", String(TX_MIN)); page.replace("%TX_MAX%", String(TX_MAX));
    page.replace("%TX%", String(tx));
    web.send(200, "text/html", page);
  });
  web.on("/status", [] { web.send(200, "text/plain", status()); });
  web.on("/identify", HTTP_POST, [] {
    String result = identify(); web.send(result.startsWith("ok") ? 200 : 400, "text/plain", result);
  });
  web.on("/sleep", HTTP_POST, [] { web.send(200, "text/plain", beaconControl("sleep")); });
  web.on("/wake", HTTP_POST, [] { web.send(200, "text/plain", beaconControl("wake")); });
  web.on("/scan", [] {
    String s;
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; ++i) s += WiFi.SSID(i) + " (" + String(WiFi.RSSI(i)) + " dBm)\n";
    WiFi.scanDelete(); web.send(200, "text/plain", s);
  });
  web.on("/configure", HTTP_POST, [] {
    int newId = web.arg("id").toInt(), newTx = web.arg("tx").toInt();
    if (!web.hasArg("id") || !web.hasArg("tx") || newId < 1 || newId > 16 || newTx < TX_MIN || newTx > TX_MAX) {
      web.send(400, "text/plain", "Invalid ID or power"); return;
    }
    id = newId; tx = newTx;
    Preferences p; p.begin("beacon", false); p.putUChar("id", id); p.putChar("tx", tx); p.end();
    advertise(); web.send(200, "text/plain", status());
  });
  web.on("/wifi", HTTP_POST, [] {
    String ssid = web.arg("ssid"), pass = web.arg("pass");
    if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 64) {
      web.send(400, "text/plain", "Invalid network"); return;
    }
    strlcpy(cfg.ssid, ssid.c_str(), sizeof cfg.ssid); strlcpy(cfg.pass, pass.c_str(), sizeof cfg.pass);
    cfg.useStatic = false; settingsSave(cfg);
    web.send(200, "text/plain", "Saved; restarting"); delay(200); ESP.restart();
  });
  web.begin(); udp.begin(4211);
  attemptAt = millis() - 15000;
}
void loop() {
  ReverseBle::loop();
  const bool wasOta=Ota::active; Ota::loop();
  if (wasOta && !Ota::active) advertise();
  serialService();
  ledService();
  if (WiFi.status() == WL_CONNECTED) {
    if (!connected) {
      connected = true;
      if (sleeping && !listening) { listening = true; awakeUntil = millis()+3000; }
      Serial.println("wifi_ssid=" + WiFi.SSID());
      Serial.println(status());
    }
  } else {
    connected = false;
    if (millis() - attemptAt >= 15000) {
      attemptAt = millis();
      if (!count || nextNet >= count) { openAP(); nextNet = 0; }
      if (count) {
        WiFi.disconnect();
        // Let the asynchronous disconnect event settle before starting a join.
        connectPending = true; connectAt = millis()+200;
      }
    }
  }
  if (connectPending && (int32_t)(millis()-connectAt) >= 0) {
    connectPending = false;
    WiFi.config(IPAddress(), IPAddress(), IPAddress());
    Serial.printf("wifi_begin_result=%d\n", (int)WiFi.begin(networks[nextNet].ssid, networks[nextNet].pass));
    ++nextNet;
  }
  web.handleClient();
  int size = udp.parsePacket();
  if (size) {
    char buf[64]; int n = udp.read(buf, sizeof(buf) - 1); buf[max(n, 0)] = 0;
    String command(buf); command.trim();
    if (command == "status" || command == "discover" || command == "identify" || command == "sleep" || command == "wake" || command == "ota" || command.startsWith("reverse ")) {
      String s = beaconControl(command);
      udp.beginPacket(udp.remoteIP(), udp.remotePort()); udp.print(s); udp.endPacket();
    }
  }
  sleepService();
  delay(2);
}
