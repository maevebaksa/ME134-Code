#pragma once
#include <Arduino.h>
#if !defined(FLAPPER_PUBLIC_BUILD) && __has_include("secrets.h")
#include "secrets.h"
#endif

// Flap tuning. Lives in RAM, copied to RTC memory across deep sleep,
// and written to flash only on "save" / portal save.
struct Tune {
  uint8_t strength = 45;   // 0-100 % PWM duty
  float   freq     = 2.5f; // full flap cycles per second (200ms + 200ms = 2.5 Hz)
  int8_t  bias     = 0;    // -100 (left) .. +100 (right)
  uint8_t biasMode = 0;    // 0 = shift dwell time between strokes, 1 = shift stroke strength
  int8_t  trim = 0;        // physical straight-swimming correction, -50..50
  bool    reverse = false; // reverse logical left/right in every mode
};

// Yellow-square tracking (track mode). The tail frequency falls linearly from fmax (square just visible,
// minPct of the view) to fmin (square almost at stopPct), and the tail stops completely at stopPct.
struct VisionCfg {
  bool hmirror = false, vflip = false;
  float hueMin = 28, hueMax = 78, saturation = .35f, value = .25f;
  float    fmax     = 8.0f;    // Hz when the square is small / far (area <= minPct)
  float    fmin     = 0.8f;    // Hz once the square reaches slowPct
  float    minPct   = 0.5f;    // smaller than this % of the view is "no square" -> tail stops
  float    slowPct  = 10.0f;   // speed ramps linearly from fmax (at minPct) down to fmin (at slowPct)
  float    stopPct  = 50.0f;   // square covers this % of the view or more -> tail stops completely
};

// AprilTag mode (tag36h11): which tag ID does what, plus the numbers pose estimation needs.
struct TagCfg {
  float   size  = 0.1727f;   // black square edge in metres (the provided PDF prints 6.8 in = 172.7 mm at 100 %)
  float   fx = 520, fy = 520, cx = 320, cy = 240;   // camera intrinsics in pixels, VGA. `calibtag` fits fx/fy.
  int16_t idFlap = 1;        // tag36h11 IDs 0..586; -1 = unused
  int16_t idRight = 2;
  int16_t idLeft = 3;
  int16_t idStop = 4;
  int8_t  turnBias = 60;     // |bias| used while turning (0..100)
  uint16_t holdMs = 2500;    // keep the last action this long after the tag is lost, then stop
  float   decimate = 2.0f;   // 2 = good range, 4 = about twice as fast but misses small/far tags
  bool    vflip = true;      // the milestone sketch flips the image vertically for the XIAO mount
  bool    hmirror = false;   // independent of mount rotation; mirrored tag codes cannot decode
};

struct CameraCfg {
  bool locked = false;
  uint16_t exposure = 300;
  uint8_t gain = 0;
  int8_t brightness = 0;
  uint8_t whiteBalance = 1;
};

struct Config {
#if defined(DEFAULT_WIFI_SSID) && defined(DEFAULT_WIFI_PASS)
  char     ssid[33] = DEFAULT_WIFI_SSID;
  char     pass[65] = DEFAULT_WIFI_PASS;
#else
  char     ssid[33] = "Kollective";
  char     pass[65] = "at_tufts";
#endif
  bool     useStatic = true;       // static IP skips DHCP: much faster/cheaper reconnects
  char     ip[16]   = "192.168.0.110";
  char     gw[16]   = "192.168.0.1";
  char     mask[16] = "255.255.255.0";
  uint16_t port     = 4210;
  uint16_t pollSec  = 10;           // deep-sleep wake interval to check for a "wake" packet
  Tune     tune;
  VisionCfg vision;
  TagCfg   tag;
  CameraCfg camera;
  uint8_t  bootState = 2;           // what a power-up starts: 0 standby, 1 yellow tracking, 2 AprilTag
};

void settingsLoad(Config &c);
void settingsSave(const Config &c);
void settingsErase();
void tuneSanitize(Tune &t);
void visionSanitize(VisionCfg &v);
void tagSanitize(TagCfg &t);
