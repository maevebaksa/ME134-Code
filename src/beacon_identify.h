#pragma once
#include <stdint.h>
struct BeaconIdentify {
  uint32_t started = 0;
  bool active = false;
  void start(uint32_t now) { started = now; active = true; }
  bool on(uint32_t now) {
    uint32_t elapsed = now - started;
    if (elapsed >= 8000) active = false;
    return active && (elapsed / 250) % 2 == 0;
  }
};
