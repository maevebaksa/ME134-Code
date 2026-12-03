#pragma once
#include <Arduino.h>
namespace Beacons {
bool begin();
bool beginReverse();
void end();
String status();
bool reading(uint8_t id, float &rssi, uint32_t &age);
}
