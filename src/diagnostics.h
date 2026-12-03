#pragma once
#include <Arduino.h>
namespace Diag {
enum Counter { CaptureOK, CaptureFail, InvalidFrame, EncodeFail, DecodeFail, PublishOK, PublishDrop, HttpOK, HttpFail, Count };
void begin(uint32_t boot, const char *reset);
void event(const char *format, ...) __attribute__((format(printf,1,2)));
void count(Counter counter);
String summary();
String read(uint32_t after);
void heartbeat(const char *mode);
}
#define DIAG_EVERY(interval, ...) do { static uint32_t lastLog=0; uint32_t logNow=millis(); \
  if (!lastLog || logNow-lastLog >= (interval)) { lastLog=logNow ? logNow : 1; Diag::event(__VA_ARGS__); } } while (0)
