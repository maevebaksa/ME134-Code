#pragma once
#include "settings.h"
#include <esp_camera.h>

inline bool applyCameraControls(const CameraCfg &c) {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return false;
  int error = 0;
  error |= s->set_brightness(s,c.brightness);
  error |= s->set_exposure_ctrl(s,c.locked ? 0 : 1);
  error |= s->set_aec2(s,c.locked ? 0 : 1);
  error |= s->set_gain_ctrl(s,c.locked ? 0 : 1);
  error |= s->set_whitebal(s,1);
  error |= s->set_awb_gain(s,1);
  error |= s->set_wb_mode(s,c.locked ? c.whiteBalance : 0);
  if (c.locked) { error |= s->set_aec_value(s,c.exposure); error |= s->set_agc_gain(s,c.gain); }
  return error == 0;
}
