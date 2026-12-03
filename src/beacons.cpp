#include "beacons.h"
#include "beacon_protocol.h"
#include "rssi_filter.h"
#include <NimBLEDevice.h>
#include <WiFi.h>
namespace {
struct Reading { float rssi = 0; uint32_t at = 0; bool seen = false; RssiFilter filter; } readings[16];
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
bool initialized = false;
class Callbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice *d) override {
    auto data = d->getManufacturerData();
    uint8_t id;
    if (!decodeBeacon((const uint8_t *)data.data(), data.size(), id)) return;
    portENTER_CRITICAL(&mux);
    auto &r = readings[id - 1];
    const uint32_t now = millis();
    r.rssi = r.filter.update(d->getRSSI(), now);
    r.at = now; r.seen = true;
    portEXIT_CRITICAL(&mux);
  }
} callbacks;
}
bool Beacons::begin() {
  if (!initialized) {
    NimBLEDevice::init("Flapper");
    auto scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&callbacks, true);
    scan->setActiveScan(false);
    scan->setInterval(100);
    // Listen for the entire requested scan interval; Wi-Fi coexistence still
    // arbitrates the shared radio. TX power does not increase RX sensitivity.
    scan->setWindow(100);
    scan->setMaxResults(0);
    initialized = true;
  }
  auto scan = NimBLEDevice::getScan();
  return scan->isScanning() || scan->start(0);
}
bool Beacons::beginReverse() {
  if (!initialized) { NimBLEDevice::init("Flapper"); initialized=true; }
  auto adv=NimBLEDevice::getAdvertising();
  if (adv->isAdvertising()) return true;
  uint8_t payload[12]={0xff,0xff,'F','S','H',1};
  WiFi.macAddress(payload+6);
  NimBLEDevice::setPower(9);
  NimBLEAdvertisementData data; data.setFlags(0x06);
  data.setManufacturerData(std::string((const char*)payload,sizeof payload));
  adv->setAdvertisementData(data); adv->setMinInterval(80); adv->setMaxInterval(160);
  return adv->start();
}
void Beacons::end() {
  if (initialized) {
    NimBLEDevice::getScan()->stop();
    NimBLEDevice::getAdvertising()->stop();
    NimBLEDevice::deinit(true); // reclaim BLE heap before either camera mode starts
    initialized = false;
  }
  portENTER_CRITICAL(&mux);
  for (auto &r : readings) r = Reading{};
  portEXIT_CRITICAL(&mux);
}
bool Beacons::reading(uint8_t id, float &rssi, uint32_t &age) {
  if (id < 1 || id > 16) return false;
  portENTER_CRITICAL(&mux);
  Reading r = readings[id - 1];
  portEXIT_CRITICAL(&mux);
  rssi = r.rssi; age = millis() - r.at;
  return r.seen && age < 3000;
}
String Beacons::status() {
  String s = "beacons=";
  for (int id = 1; id <= 16; ++id) {
    float rssi; uint32_t age;
    if (!reading(id, rssi, age)) continue;
    if (s != "beacons=") s += ",";
    s += String(id) + ":" + String(rssi, 1) + ":" + String(age);
  }
  return s;
}
