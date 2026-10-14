#include "settings.h"
#include <Preferences.h>

void tuneSanitize(Tune &t) {
  t.strength = constrain((int)t.strength, 0, 100);
  t.freq     = constrain(t.freq, 0.2f, 20.0f);
  t.bias     = constrain((int)t.bias, -100, 100);
  t.biasMode = t.biasMode ? 1 : 0;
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
  p.end();
}
