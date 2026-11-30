#pragma once
#include "settings.h"
#include "camserver.h"

// Yellow-square tracking on the XIAO ESP32S3 Sense camera (OV3660), plus an MJPEG stream over Wi-Fi
// (see camserver.h for the URLs). The camera and capture task only exist while tracking is active.
//
// The camera is locked: exposure and gain are fixed, and white balance is frozen ~1.5 s after start (or use the
// saved manual gains), so lighting changes cannot shift the square's hue out of the detection window.
namespace Vision {

typedef void (*TargetCb)(float hz);   // called from the vision task when the target flap rate changes (0 = stop)

struct Info {
  uint8_t status = 0;      // 0 = no square, 1 = tracking, 3 = too close (stopped)
  float   areaPct = 0;     // % of the view that is yellow
  float   hz = 0;          // current target flap frequency
  uint8_t r = 0, g = 0, b = 0;   // average colour of the centre patch
  float   fps = 0;
};

bool begin(const VisionCfg &cfg, TargetCb cb, CamServer::CmdFn cmd);   // false if PSRAM/camera init failed
void end();
bool active();
void setParams(const VisionCfg &cfg);            // live-update limits, exposure and white balance
void setExposure(const VisionCfg &cfg);          // manual exposure + fixed gain at cfg.exposure
void unlockWb(VisionCfg &cfg);                   // only white balance back to auto
bool unlock(VisionCfg &cfg, char *msg, size_t n);    // white balance + exposure + gain all automatic
bool lockNow(VisionCfg &cfg, char *msg, size_t n);   // freeze all of them at their current values
bool calibrateYellow(VisionCfg &cfg, char *msg, size_t n);   // fit the yellow window to the centre patch
bool whiteBalance(VisionCfg &cfg, char *msg, size_t n);      // aim at white paper: set manual WB gains
Info info();

}
