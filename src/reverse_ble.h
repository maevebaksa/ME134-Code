#pragma once
#include <NimBLEDevice.h>
#include "beacon_protocol.h"
#include "rssi_filter.h"

// Optional scanner with a short lease. No permanent scan load on normal beacons.
namespace ReverseBle {
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
static uint8_t wanted[6]={};
static bool active=false, seen=false;
static uint32_t leaseAt=0, at=0, packets=0;
static RssiFilter filter;
class Callbacks : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice *d) override {
    auto data=d->getManufacturerData(); uint8_t mac[6];
    if (!decodeFish((const uint8_t*)data.data(),data.size(),mac)) return;
    portENTER_CRITICAL(&mux);
    if (active && memcmp(mac,wanted,6)==0) {
      at=millis(); filter.update(d->getRSSI(),at); seen=true; ++packets;
    }
    portEXIT_CRITICAL(&mux);
  }
};
static Callbacks callbacks;
static void stop() {
  portENTER_CRITICAL(&mux); active=false; seen=false; portEXIT_CRITICAL(&mux);
  NimBLEDevice::getScan()->stop();
}
static bool start(const String &identity) {
  if (identity.length()!=12) return false;
  uint8_t mac[6];
  for (unsigned i=0;i<6;++i) {
    char part[3]={identity[i*2],identity[i*2+1],0};
    if (!isxdigit(part[0]) || !isxdigit(part[1])) return false;
    mac[i]=strtoul(part,nullptr,16);
  }
  portENTER_CRITICAL(&mux);
  if (!active || memcmp(mac,wanted,6)!=0) { filter=RssiFilter{}; seen=false; packets=0; }
  memcpy(wanted,mac,6); active=true; leaseAt=millis();
  portEXIT_CRITICAL(&mux);
  auto scan=NimBLEDevice::getScan();
  if (scan->isScanning()) return true;
  scan->setScanCallbacks(&callbacks,true); scan->setActiveScan(false);
  scan->setInterval(100); scan->setWindow(50); scan->setMaxResults(0);
  if (scan->start(0)) return true;
  stop(); return false;
}
static void loop() { if (active && millis()-leaseAt>=6000) stop(); }
static String status() {
  uint8_t mac[6]; float rssi; uint32_t age,n; bool valid,enabled;
  portENTER_CRITICAL(&mux);
  memcpy(mac,wanted,6); enabled=active; age=millis()-at; n=packets; rssi=filter.value;
  valid=active && seen && age<3000;
  portEXIT_CRITICAL(&mux);
  char text[192];
  snprintf(text,sizeof text," reverse_ble=1 reverse_scan=%u reverse_fish=%02X%02X%02X%02X%02X%02X reverse_seen=%u reverse_rssi=%.1f reverse_age=%lu reverse_packets=%lu",
           enabled,mac[0],mac[1],mac[2],mac[3],mac[4],mac[5],valid,rssi,(unsigned long)age,(unsigned long)n);
  return String(text);
}
}
