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
  p.end();
}
