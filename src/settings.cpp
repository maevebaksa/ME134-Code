#include "settings.h"
#include <Preferences.h>

void tuneSanitize(Tune &t) {
  t.strength = constrain((int)t.strength, 0, 100);
  t.freq     = constrain(t.freq, 0.2f, 20.0f);
  t.bias     = constrain((int)t.bias, -100, 100);
  t.biasMode = t.biasMode ? 1 : 0;
  t.trim = constrain((int)t.trim, -50, 50);
}

void visionSanitize(VisionCfg &v) {
  v.hueMin = constrain(v.hueMin,0.0f,359.0f);
  v.hueMax = constrain(v.hueMax,v.hueMin,360.0f);
  v.saturation = constrain(v.saturation,0.0f,1.0f);
  v.value = constrain(v.value,0.0f,1.0f);
  v.stopPct  = constrain(v.stopPct, 10.0f, 95.0f);
  v.minPct   = constrain(v.minPct, 0.1f, v.stopPct - 5.0f);
  v.slowPct  = constrain(v.slowPct, v.minPct + 1.0f, v.stopPct);
  v.fmax     = constrain(v.fmax, 0.5f, 15.0f);
  v.fmin     = constrain(v.fmin, 0.2f, v.fmax);
}

void tagSanitize(TagCfg &t) {
  t.size     = constrain(t.size, 0.01f, 2.0f);
  t.fx       = constrain(t.fx, 100.0f, 3000.0f);
  t.fy       = constrain(t.fy, 100.0f, 3000.0f);
  t.cx       = constrain(t.cx, 0.0f, 640.0f);
  t.cy       = constrain(t.cy, 0.0f, 480.0f);
  t.turnBias = constrain((int)t.turnBias, 0, 100);
  t.holdMs   = constrain((int)t.holdMs, 200, 30000);
  t.decimate = constrain(t.decimate, 1.0f, 8.0f);
}

void settingsLoad(Config &c) {
  Preferences p;
  p.begin("flapper", false);
  strlcpy(c.ssid, p.getString("ssid", c.ssid).c_str(), sizeof c.ssid);
  strlcpy(c.pass, p.getString("pass", c.pass).c_str(), sizeof c.pass);
  c.useStatic = p.getBool("static", false);
  strlcpy(c.ip,   p.getString("ip", "").c_str(), sizeof c.ip);
  strlcpy(c.gw,   p.getString("gw", "").c_str(), sizeof c.gw);
  strlcpy(c.mask, p.getString("mask", "255.255.255.0").c_str(), sizeof c.mask);
  c.port    = p.getUShort("port", 4210);
  if (c.port < 1024) c.port = 4210;                 // recover from a bad saved value
  c.pollSec = constrain((int)p.getUShort("poll", 10), 1, 3600);
  c.camera.locked = p.getBool("cam_lock", false);
  c.camera.exposure = constrain(p.getUShort("cam_exp",300),0,1200);
  c.camera.gain = constrain(p.getUChar("cam_gain",0),0,30);
  c.camera.brightness = constrain(p.getChar("cam_bright",0),-2,2);
  c.camera.whiteBalance = constrain(p.getUChar("cam_wb",1),1,4);
  c.tune.strength = p.getUChar("str", 45);
  c.tune.freq     = p.getFloat("freq", 2.5f);
  c.tune.bias     = p.getChar("bias", 0);
  c.tune.biasMode = p.getUChar("bmode", 0);
  c.tune.trim = p.getChar("trim", 0);
  c.tune.reverse = p.getBool("reverse", false);
  tuneSanitize(c.tune);
  c.vision.fmax     = p.getFloat("vfmax", c.vision.fmax);
  c.vision.hmirror = p.getBool("vmirror",false); c.vision.vflip = p.getBool("vflip",false);
  c.vision.hueMin = p.getFloat("vhmin",28); c.vision.hueMax = p.getFloat("vhmax",78);
  c.vision.saturation = p.getFloat("vsat",.35f); c.vision.value = p.getFloat("vval",.25f);
  c.vision.fmin     = p.getFloat("vfmin", c.vision.fmin);
  c.vision.stopPct  = p.getFloat("vstop", c.vision.stopPct);
  c.vision.minPct   = p.getFloat("vmin", c.vision.minPct);
  c.vision.slowPct  = p.getFloat("vslow", c.vision.slowPct);
  visionSanitize(c.vision);
  c.tag.size     = p.getFloat("tsize", c.tag.size);
  c.tag.fx       = p.getFloat("tfx", c.tag.fx);
  c.tag.fy       = p.getFloat("tfy", c.tag.fy);
  c.tag.cx       = p.getFloat("tcx", c.tag.cx);
  c.tag.cy       = p.getFloat("tcy", c.tag.cy);
  // Read legacy signed-byte mappings once; new mappings support the full family.
  auto tagId = [&](const char *key, int16_t fallback) {
    return p.getType(key) == PT_I8 ? (int16_t)p.getChar(key, fallback) : p.getShort(key, fallback);
  };
  c.tag.idFlap   = tagId("tif", c.tag.idFlap);
  c.tag.idRight  = tagId("tir", c.tag.idRight);
  c.tag.idLeft   = tagId("til", c.tag.idLeft);
  c.tag.idStop   = tagId("tis", c.tag.idStop);
  c.tag.turnBias = p.getChar("tturn", c.tag.turnBias);
  c.tag.holdMs   = p.getUShort("thold", c.tag.holdMs);
  c.tag.decimate = p.getFloat("tdec", c.tag.decimate);
  c.tag.vflip    = p.getBool("tflip", c.tag.vflip);
  c.tag.hmirror  = p.getBool("tmirror",false);
  tagSanitize(c.tag);
  c.bootState    = p.getUChar("boot", c.bootState);
  p.end();
}

void settingsErase() {
  Preferences p;
  p.begin("flapper", false);
  p.clear();
  p.end();
}

void settingsSave(const Config &c) {
  Preferences p;
  p.begin("flapper", false);
  p.putString("ssid", c.ssid);
  p.putString("pass", c.pass);
  p.putBool("static", c.useStatic);
  p.putString("ip", c.ip);
  p.putString("gw", c.gw);
  p.putString("mask", c.mask);
  p.putUShort("port", c.port);
  p.putUShort("poll", c.pollSec);
  p.putBool("cam_lock", c.camera.locked);
  p.putUShort("cam_exp", c.camera.exposure);
  p.putUChar("cam_gain", c.camera.gain);
  p.putChar("cam_bright", c.camera.brightness);
  p.putUChar("cam_wb", c.camera.whiteBalance);
  p.putUChar("str", c.tune.strength);
  p.putFloat("freq", c.tune.freq);
  p.putChar("bias", c.tune.bias);
  p.putUChar("bmode", c.tune.biasMode);
  p.putChar("trim", c.tune.trim);
  p.putBool("reverse", c.tune.reverse);
  p.putFloat("vfmax", c.vision.fmax);
  p.putBool("vmirror",c.vision.hmirror); p.putBool("vflip",c.vision.vflip);
  p.putFloat("vhmin",c.vision.hueMin); p.putFloat("vhmax",c.vision.hueMax);
  p.putFloat("vsat",c.vision.saturation); p.putFloat("vval",c.vision.value);
  p.putFloat("vfmin", c.vision.fmin);
  p.putFloat("vstop", c.vision.stopPct);
  p.putFloat("vmin", c.vision.minPct);
  p.putFloat("vslow", c.vision.slowPct);
  p.putFloat("tsize", c.tag.size);
  p.putFloat("tfx", c.tag.fx);
  p.putFloat("tfy", c.tag.fy);
  p.putFloat("tcx", c.tag.cx);
  p.putFloat("tcy", c.tag.cy);
  p.putShort("tif", c.tag.idFlap);
  p.putShort("tir", c.tag.idRight);
  p.putShort("til", c.tag.idLeft);
  p.putShort("tis", c.tag.idStop);
  p.putChar("tturn", c.tag.turnBias);
  p.putUShort("thold", c.tag.holdMs);
  p.putFloat("tdec", c.tag.decimate);
  p.putBool("tflip", c.tag.vflip);
  p.putBool("tmirror", c.tag.hmirror);
  p.putUChar("boot", c.bootState);
  p.end();
}
