#pragma once
#include <Arduino.h>

// Tiny web server shared by the camera modes (yellow tracking, AprilTag):
//   http://<robot-ip>/          page supplied by the mode (live video + status + controls)
//   http://<robot-ip>:81/stream raw MJPEG stream (browser <img>, VLC, OpenCV VideoCapture)
//   http://<robot-ip>/status    JSON supplied by the mode
//   http://<robot-ip>/capture   single JPEG
//   http://<robot-ip>/cmd?c=... runs a tuning command supplied by the mode
namespace CamServer {

typedef size_t (*StatusFn)(char *buf, size_t n);      // write the JSON status, return its length
typedef String (*CmdFn)(const String &cmd);           // run a tuning command, return the reply

bool start(const char *page, StatusFn status, CmdFn cmd);
void stop();
bool running();
void publish(const uint8_t *jpg, size_t len);         // hand over the newest JPEG frame (copied)
int viewers();                                        // open /stream connections (skip encoding when 0)
String debugFrame();                                  // bounded base64 snapshot for USB diagnostics

}
