#pragma once
#include "settings.h"

// Yellow-square tracking on the XIAO ESP32S3 Sense camera (OV3660), plus an MJPEG stream over Wi-Fi:
//   http://<robot-ip>/          status page with the live video
//   http://<robot-ip>:81/stream raw MJPEG stream (browser <img>, VLC, OpenCV VideoCapture)
//   http://<robot-ip>/status    JSON: state, yellow area %, target flap Hz, centre colour, fps
//   http://<robot-ip>/capture   single JPEG
// The camera, the capture task and both web servers only exist while tracking is active.
namespace Vision {

typedef void (*TargetCb)(float hz);   // called from the vision task when the target flap rate changes (0 = stop)

struct Info {
  uint8_t status = 0;      // 0 = no square, 1 = tracking, 3 = too close (stopped)
  float   areaPct = 0;     // % of the view that is yellow
  float   hz = 0;          // current target flap frequency
  uint8_t r = 0, g = 0, b = 0;   // average colour of the centre patch
  float   fps = 0;
};

typedef String (*CmdFn)(const String &cmd);       // runs a tuning command (the video page's buttons call this)

bool begin(const VisionCfg &cfg, TargetCb cb, CmdFn cmd);   // false if PSRAM/camera init failed
void end();
bool active();
void setParams(const VisionCfg &cfg);            // live-update limits, exposure and white balance
bool calibrateYellow(VisionCfg &cfg, char *msg, size_t n);   // fit the yellow window to the centre patch
bool whiteBalance(VisionCfg &cfg, char *msg, size_t n);      // aim at white paper: set manual WB gains
Info info();

}
