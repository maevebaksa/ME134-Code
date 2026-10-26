#pragma once
#include <Arduino.h>

// Flap tuning. Lives in RAM, copied to RTC memory across deep sleep,
// and written to flash only on "save" / portal save.
struct Tune {
  uint8_t strength = 45;   // 0-100 % PWM duty
  float   freq     = 2.5f; // full flap cycles per second (200ms + 200ms = 2.5 Hz)
  int8_t  bias     = 0;    // -100 (left) .. +100 (right)
  uint8_t biasMode = 0;    // 0 = shift dwell time between strokes, 1 = shift stroke strength
};

struct Config {
  char     ssid[33] = "Kollective";
  char     pass[65] = "at_tufts";
  bool     useStatic = true;       // static IP skips DHCP: much faster/cheaper reconnects
  char     ip[16]   = "192.168.0.110";
  char     gw[16]   = "192.168.0.1";
  char     mask[16] = "255.255.255.0";
  uint16_t port     = 4210;
  uint16_t pollSec  = 10;           // deep-sleep wake interval to check for a "wake" packet
  Tune     tune;
};

void settingsLoad(Config &c);
void settingsSave(const Config &c);
void settingsErase();
void tuneSanitize(Tune &t);
