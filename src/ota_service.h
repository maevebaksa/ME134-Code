#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include "settings.h"
#include "networks.h"
#if __has_include("flapper_version.h")
#include "flapper_version.h"
#endif

// A short, explicitly armed upload window; writes only the inactive OTA slot.
namespace Ota {
#if CONFIG_IDF_TARGET_ESP32S3
static const char *TARGET = "fish-xiao-s3";
static const char *MARKER = "flapper-target=fish-xiao-s3";
#elif CONFIG_IDF_TARGET_ESP32C6
static const char *TARGET = "beacon-c6";
static const char *MARKER = "flapper-target=beacon-c6";
#else
static const char *TARGET = "beacon-wroom32e";
static const char *MARKER = "flapper-target=beacon-wroom32e";
#endif
static WebServer server(8081);
static bool active = false, authorized = false, matched = false, success = false;
static uint32_t until = 0, rebootAt = 0;
static String token, error;
static size_t markerAt=0;
static String marker() { return MARKER; }
static bool safeBoot() {
  Preferences p; p.begin("ota",false); bool safe=p.getBool("safe",false);
  if (safe) p.putBool("safe",false); p.end(); return safe;
}
static void stop() { if (Update.isRunning()) Update.abort(); server.stop(); active=false; }
static String begin(Config &cfg) {
  if (!esp_ota_get_next_update_partition(nullptr)) return "err OTA partition missing; USB flash required";
  if (active) return "ok ota port=8081 token="+token+" target="+TARGET;
  if (WiFi.status()!=WL_CONNECTED) return "err Wi-Fi unavailable";
  // Preserve the working network before replacing an image built with local secrets.
  Net nets[MAX_NETS]; int count=networkList(cfg,nets,true);
  bool found=false;
  for (int i=0;i<count;i++) if (WiFi.SSID()==nets[i].ssid) {
    const String ssid=nets[i].ssid, pass=nets[i].pass;
    strlcpy(cfg.ssid,ssid.c_str(),sizeof cfg.ssid); strlcpy(cfg.pass,pass.c_str(),sizeof cfg.pass); found=true; break;
  }
  if (!found) return "err cannot preserve Wi-Fi credentials";
  cfg.useStatic=false; settingsSave(cfg);
  char value[33]; snprintf(value,sizeof value,"%08lx%08lx%08lx%08lx",(unsigned long)esp_random(),(unsigned long)esp_random(),(unsigned long)esp_random(),(unsigned long)esp_random());
  token=value; error=""; success=false; authorized=false; rebootAt=0;
  const char *headers[]={"X-Flapper-Token","X-Flapper-Target"}; server.collectHeaders(headers,2);
  server.on("/update",HTTP_POST,[]{
    if (!authorized) { server.send(403,"text/plain","Upload not authorized"); return; }
    server.send(success ? 200 : 400,"text/plain",success ? String("ok updated target=")+TARGET : error);
    if (success) {
      Preferences p; p.begin("ota",false); p.putBool("safe",true); p.end(); rebootAt=millis()+500;
    }
  },[]{
    HTTPUpload &upload=server.upload();
    if (upload.status==UPLOAD_FILE_START) {
      authorized=active && server.header("X-Flapper-Token")==token && server.header("X-Flapper-Target")==TARGET;
      matched=false; success=false; markerAt=0; error="";
      if (!authorized) return;
      if (Update.isRunning()) Update.abort();
      if (!Update.begin(UPDATE_SIZE_UNKNOWN,U_FLASH)) error=Update.errorString();
    } else if (upload.status==UPLOAD_FILE_WRITE && authorized && error.isEmpty()) {
      until=millis()+120000;
      // Search across chunk boundaries without treating binary firmware as text.
      const size_t expectedLength=strlen(MARKER);
      for (size_t i=0;i<upload.currentSize;i++) {
        char c=char(upload.buf[i]);
        markerAt=c==MARKER[markerAt] ? markerAt+1 : c==MARKER[0] ? 1 : 0;
        if (markerAt==expectedLength) { matched=true; markerAt=0; }
      }
      if (Update.write(upload.buf,upload.currentSize)!=upload.currentSize) error=Update.errorString();
    } else if (upload.status==UPLOAD_FILE_END && authorized) {
      if (!matched) error="Firmware target marker missing";
      if (error.isEmpty() && Update.end(true)) success=true;
      else { if (error.isEmpty()) error=Update.errorString(); Update.abort(); }
    } else if (upload.status==UPLOAD_FILE_ABORTED) { Update.abort(); success=false; error="Upload interrupted"; }
  });
  server.begin(); WiFi.setSleep(false); active=true; until=millis()+120000;
  return "ok ota port=8081 token="+token+" target="+TARGET;
}
static void loop() {
  if (!active) return;
  server.handleClient();
  if (rebootAt && int32_t(millis()-rebootAt)>=0) ESP.restart();
  if (int32_t(millis()-until)>=0) stop();
}
#ifndef FLAPPER_FW_VERSION
#define FLAPPER_FW_VERSION "unknown"
#endif
static String status() {
  String result=String(" ota=1 target=")+TARGET+" fw="+FLAPPER_FW_VERSION+" "+marker();
#ifdef FLAPPER_PUBLIC_BUILD
  result+=" flapper-public=1";
#endif
  return result;
}
}
