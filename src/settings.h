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

// Yellow-square tracking (track mode). The tail frequency falls linearly from fmax (square just visible,
// minPct of the view) to fmin (square almost at stopPct), and the tail stops completely at stopPct.
struct VisionCfg {
  float    fmax     = 10.0f;   // Hz when the square is small / far (area <= minPct)
  float    fmin     = 0.8f;    // Hz once the square reaches slowPct
  float    minPct   = 1.0f;    // below this % there is "no square" -> tail stops
  float    slowPct  = 10.0f;   // speed ramps linearly from fmax (at minPct) down to fmin (at slowPct)
  float    stopPct  = 50.0f;   // square covers this % of the view or more -> tail stops completely
  uint16_t exposure = 1100;    // manual camera exposure, 0..1200 (higher = brighter)

  // "Yellow" in HSV terms. Run the `calibrate` command with the square in the centre to fit these to your lighting.
  float    hueLo    = 15.0f;   // degrees (0 red, 60 yellow, 120 green)
  float    hueHi    = 75.0f;
  float    satMin   = 0.40f;   // 0..1, how colourful a pixel must be
  float    valMin   = 0.20f;   // 0..1, how bright

  // White balance: auto, or manual R/G/B gains (1.0 = neutral). `whitecal` sets these from a white sheet of paper.
  bool     wbManual = false;
  float    gainR = 1.0f, gainG = 1.0f, gainB = 1.0f;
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
  VisionCfg vision;
};

void settingsLoad(Config &c);
void settingsSave(const Config &c);
void settingsErase();
void tuneSanitize(Tune &t);
void visionSanitize(VisionCfg &v);
