#pragma once
#include "settings.h"
#include "camserver.h"

// Yellow-SQUARE tracking on the XIAO ESP32S3 Sense camera (OV3660), plus an MJPEG stream over Wi-Fi
// (see camserver.h for the URLs). The camera and capture task only exist while tracking is active.
//
// The camera runs on its normal automatic settings. Instead of fighting the camera, detection copes with
// tint and brightness itself: it estimates a gray-world white balance from the scene's neutral pixels, finds
// yellow pixels, groups them into blobs and accepts only a blob that is shaped like a square.
namespace Vision {

typedef void (*TargetCb)(float hz);   // called from the vision task when the target flap rate changes (0 = stop)

struct Info {
  uint8_t status = 0;      // 0 = nothing yellow, 1 = tracking the square, 3 = too close (stopped), 4 = yellow but not square
  float   areaPct = 0;     // % of the view covered by the square
  float   yellowPct = 0;   // % of the view that is yellow at all
  float   hz = 0;          // current target flap frequency
  float   fps = 0;
  int     box[4] = {0, 0, 0, 0};   // square's bounding box (x0,y0,x1,y1) in the 160 x 120 analysis image
};

bool begin(const VisionCfg &cfg, TargetCb cb, CamServer::CmdFn cmd);   // false if PSRAM/camera init failed
void end();
bool active();
void setParams(const VisionCfg &cfg);
bool selfTest(char *msg, size_t n);              // run the square detector on synthetic images (no camera needed)
Info info();

}
