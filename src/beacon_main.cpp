// ESP32-C6 / ESP32-WROOM-32E BLE anchor. Wi-Fi is configuration/telemetry only.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include "networks.h"

static Config cfg;
static WebServer web(80);
static WiFiUDP udp;
static uint8_t id = 1;
static int8_t tx = -12;
#if CONFIG_IDF_TARGET_ESP32
static constexpr int TX_MIN = -12, TX_MAX = 9;
#else
static constexpr int TX_MIN = -24, TX_MAX = 20;
#endif
static bool ap = false, connected = false;
static uint32_t attemptAt = 0;
static int nextNet = 0;
static Net networks[MAX_NETS];
static int count = 0;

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
  adv->start();
}
static String status() {
  return "device=beacon id=" + String(id) + " tx=" + String(tx) +
    " tx_actual=" + String(NimBLEDevice::getPower(NimBLETxPowerType::Advertise)) +
    " ip=" + WiFi.localIP().toString() + " rssi=" + String(WiFi.RSSI());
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
<form method=post action=/configure><label>Beacon ID <input name=id type=number min=1 max=16 required></label>
<label>BLE power (dBm) <input name=tx type=number min=%TX_MIN% max=%TX_MAX% value=-12 required></label>
<button>Save beacon</button></form><h2>Wi-Fi</h2><p>Leave this form alone to keep the shared firmware networks.</p>
<form method=post action=/wifi><label>SSID <input name=ssid maxlength=32 required></label>
<label>Password <input name=pass type=password maxlength=64></label><button>Save network and restart</button></form>
<p><a href=/status>Status</a> · <a href=/scan>Scan networks</a></p>)HTML";

void setup() {
  Serial.begin(115200);
  settingsLoad(cfg);
  Preferences p; p.begin("beacon", true);
  id = constrain(p.getUChar("id", 1), 1, 16);
  tx = constrain(p.getChar("tx", -12), TX_MIN, TX_MAX); p.end();
  NimBLEDevice::init("FishBeacon");
  advertise();
  count = networkList(cfg, networks, true);
  WiFi.persistent(false); WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(true);
  web.on("/", [] {
    String page(PAGE); page.replace("%TX_MIN%", String(TX_MIN)); page.replace("%TX_MAX%", String(TX_MAX));
    web.send(200, "text/html", page);
  });
  web.on("/status", [] { web.send(200, "text/plain", status()); });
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
  if (WiFi.status() == WL_CONNECTED) {
    if (!connected) { connected = true; Serial.println(status()); }
  } else {
    connected = false;
    if (millis() - attemptAt >= 15000) {
      attemptAt = millis();
      if (!count || nextNet >= count) { openAP(); nextNet = 0; }
      if (count) {
        WiFi.disconnect();
        WiFi.config(IPAddress(), IPAddress(), IPAddress());
        WiFi.begin(networks[nextNet].ssid, networks[nextNet].pass); ++nextNet;
      }
    }
  }
  web.handleClient();
  int size = udp.parsePacket();
  if (size) {
    char buf[64]; int n = udp.read(buf, sizeof(buf) - 1); buf[max(n, 0)] = 0;
    String command(buf); command.trim();
    if (command == "status" || command == "discover") {
      String s = status(); udp.beginPacket(udp.remoteIP(), udp.remotePort()); udp.print(s); udp.endPacket();
    }
  }
  delay(2);
}
