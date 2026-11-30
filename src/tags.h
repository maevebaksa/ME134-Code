#pragma once
#include "settings.h"
#include "camserver.h"

// AprilTag (tag36h11) detection on the XIAO ESP32S3 Sense camera, with pose estimation and tag-ID actions.
//
//   tag ID 1 -> flap straight   (TagCfg::idFlap)
//   tag ID 2 -> turn right      (TagCfg::idRight)
//   tag ID 3 -> turn left       (TagCfg::idLeft)
//   tag ID 4 -> stop            (TagCfg::idStop)
//
// The last action is held for holdMs after the tag disappears, then the tail stops. Video, the detected tags
// and their pose are served over Wi-Fi by CamServer (open http://<robot-ip>/ in a browser).
namespace Tags {

enum Action : uint8_t { ACT_STOP = 0, ACT_FLAP = 1, ACT_LEFT = 2, ACT_RIGHT = 3 };

typedef void (*ActionCb)(int action);     // called from the vision task when the commanded action changes

struct Tag {
  int id = -1;
  float corner[4][2] = {};                // pixel corners
  float yaw = 0, pitch = 0, roll = 0;     // degrees (tag orientation seen by the camera)
  float x = 0, y = 0, z = 0;              // camera position in the tag's frame, metres
  float dist = 0;                         // straight-line distance camera <-> tag, metres
  float sidePx = 0;                       // apparent side length in pixels
};

struct Info {
  int n = 0;
  Tag tag[4];
  uint32_t detectMs = 0;                  // time the last detection took
  uint32_t ageMs = 0;                     // how long ago the last detection finished
  float fps = 0;                          // detections per second
  int action = ACT_STOP;
};

bool begin(const TagCfg &cfg, ActionCb cb, CamServer::CmdFn cmd);    // false if PSRAM/camera init failed
void end();
bool active();
void setParams(const TagCfg &cfg);
bool calibrateFocal(TagCfg &cfg, float distM, char *msg, size_t n);  // tag straight on, at a known distance
Info info();

}
