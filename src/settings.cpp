#include "settings.h"
#include <Preferences.h>

void tuneSanitize(Tune &t) {
  t.strength = constrain((int)t.strength, 0, 100);
  t.freq     = constrain(t.freq, 0.2f, 20.0f);
  t.bias     = constrain((int)t.bias, -100, 100);
  t.biasMode = t.biasMode ? 1 : 0;
}

void visionSanitize(VisionCfg &v) {
  v.stopPct  = constrain(v.stopPct, 10.0f, 95.0f);
  v.minPct   = constrain(v.minPct, 0.2f, v.stopPct - 5.0f);
  v.slowPct  = constrain(v.slowPct, v.minPct + 1.0f, v.stopPct);
  v.fmax     = constrain(v.fmax, 0.5f, 15.0f);
  v.fmin     = constrain(v.fmin, 0.2f, v.fmax);
  v.exposure = constrain((int)v.exposure, 0, 1200);
  v.hueLo    = constrain(v.hueLo, -30.0f, 120.0f);
  v.hueHi    = constrain(v.hueHi, v.hueLo + 5.0f, 150.0f);
  v.satMin   = constrain(v.satMin, 0.05f, 1.0f);
  v.valMin   = constrain(v.valMin, 0.02f, 1.0f);
  v.gainR    = constrain(v.gainR, 0.25f, 3.9f);
  v.gainG    = constrain(v.gainG, 0.25f, 3.9f);
  v.gainB    = constrain(v.gainB, 0.25f, 3.9f);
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
  strlcpy(c.ssid, p.getString("ssid", "").c_str(), sizeof c.ssid);
  strlcpy(c.pass, p.getString("pass", "").c_str(), sizeof c.pass);
  c.useStatic = p.getBool("static", false);
  strlcpy(c.ip,   p.getString("ip", "").c_str(), sizeof c.ip);
  strlcpy(c.gw,   p.getString("gw", "").c_str(), sizeof c.gw);
  strlcpy(c.mask, p.getString("mask", "255.255.255.0").c_str(), sizeof c.mask);
  c.port    = p.getUShort("port", 4210);
  if (c.port < 1024) c.port = 4210;                 // recover from a bad saved value
  c.pollSec = constrain((int)p.getUShort("poll", 10), 1, 3600);
  c.tune.strength = p.getUChar("str", 45);
  c.tune.freq     = p.getFloat("freq", 2.5f);
  c.tune.bias     = p.getChar("bias", 0);
  c.tune.biasMode = p.getUChar("bmode", 0);
  tuneSanitize(c.tune);
  c.vision.fmax     = p.getFloat("vfmax", c.vision.fmax);
  c.vision.fmin     = p.getFloat("vfmin", c.vision.fmin);
  c.vision.stopPct  = p.getFloat("vstop", c.vision.stopPct);
  c.vision.minPct   = p.getFloat("vmin", c.vision.minPct);
  c.vision.exposure = p.getUShort("vexp", c.vision.exposure);
  c.vision.slowPct  = p.getFloat("vslow", c.vision.slowPct);
  c.vision.hueLo    = p.getFloat("vhlo", c.vision.hueLo);
  c.vision.hueHi    = p.getFloat("vhhi", c.vision.hueHi);
  c.vision.satMin   = p.getFloat("vsat", c.vision.satMin);
  c.vision.valMin   = p.getFloat("vval", c.vision.valMin);
  c.vision.wbManual = p.getBool("vwbm", c.vision.wbManual);
  c.vision.gainR    = p.getFloat("vgr", c.vision.gainR);
  c.vision.gainG    = p.getFloat("vgg", c.vision.gainG);
  c.vision.gainB    = p.getFloat("vgb", c.vision.gainB);
  visionSanitize(c.vision);
  c.tag.size     = p.getFloat("tsize", c.tag.size);
  c.tag.fx       = p.getFloat("tfx", c.tag.fx);
  c.tag.fy       = p.getFloat("tfy", c.tag.fy);
  c.tag.cx       = p.getFloat("tcx", c.tag.cx);
  c.tag.cy       = p.getFloat("tcy", c.tag.cy);
  c.tag.idFlap   = p.getChar("tif", c.tag.idFlap);
  c.tag.idRight  = p.getChar("tir", c.tag.idRight);
  c.tag.idLeft   = p.getChar("til", c.tag.idLeft);
  c.tag.idStop   = p.getChar("tis", c.tag.idStop);
  c.tag.turnBias = p.getChar("tturn", c.tag.turnBias);
  c.tag.holdMs   = p.getUShort("thold", c.tag.holdMs);
  c.tag.decimate = p.getFloat("tdec", c.tag.decimate);
  c.tag.vflip    = p.getBool("tflip", c.tag.vflip);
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
  p.putUChar("str", c.tune.strength);
  p.putFloat("freq", c.tune.freq);
  p.putChar("bias", c.tune.bias);
  p.putUChar("bmode", c.tune.biasMode);
  p.putFloat("vfmax", c.vision.fmax);
  p.putFloat("vfmin", c.vision.fmin);
  p.putFloat("vstop", c.vision.stopPct);
  p.putFloat("vmin", c.vision.minPct);
  p.putUShort("vexp", c.vision.exposure);
  p.putFloat("vslow", c.vision.slowPct);
  p.putFloat("vhlo", c.vision.hueLo);
  p.putFloat("vhhi", c.vision.hueHi);
  p.putFloat("vsat", c.vision.satMin);
  p.putFloat("vval", c.vision.valMin);
  p.putBool("vwbm", c.vision.wbManual);
  p.putFloat("vgr", c.vision.gainR);
  p.putFloat("vgg", c.vision.gainG);
  p.putFloat("vgb", c.vision.gainB);
  p.putFloat("tsize", c.tag.size);
  p.putFloat("tfx", c.tag.fx);
  p.putFloat("tfy", c.tag.fy);
  p.putFloat("tcx", c.tag.cx);
  p.putFloat("tcy", c.tag.cy);
  p.putChar("tif", c.tag.idFlap);
  p.putChar("tir", c.tag.idRight);
  p.putChar("til", c.tag.idLeft);
  p.putChar("tis", c.tag.idStop);
  p.putChar("tturn", c.tag.turnBias);
  p.putUShort("thold", c.tag.holdMs);
  p.putFloat("tdec", c.tag.decimate);
  p.putBool("tflip", c.tag.vflip);
  p.putUChar("boot", c.bootState);
  p.end();
}
