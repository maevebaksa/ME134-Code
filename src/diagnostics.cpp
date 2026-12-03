#include "diagnostics.h"
#include "diagnostic_history.h"
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <WiFi.h>
#include <stdarg.h>

namespace {
using DiagnosticHistory::Entry;
using DiagnosticHistory::Store;
// Retained across supported warm resets/deep sleep, not guaranteed across power loss.
RTC_NOINIT_ATTR Store history;
portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
uint32_t bootId=0, counters[Diag::Count]={};
}
void Diag::begin(uint32_t boot,const char *reset) {
  bootId=boot;
  DiagnosticHistory::initialize(history);
  event("boot reset=%s heap=%u psram=%u",reset,ESP.getFreeHeap(),ESP.getFreePsram());
}
void Diag::event(const char *format,...) {
  Entry entry={}; entry.boot=bootId; entry.at=millis();
  va_list args; va_start(args,format); vsnprintf(entry.text,sizeof entry.text,format,args); va_end(args);
  portENTER_CRITICAL(&lock);
  DiagnosticHistory::append(history,entry);
  portEXIT_CRITICAL(&lock);
}
void Diag::count(Counter counter) {
  portENTER_CRITICAL(&lock); counters[counter]++; portEXIT_CRITICAL(&lock);
}
String Diag::summary() {
  uint32_t values[Count];
  portENTER_CRITICAL(&lock); memcpy(values,counters,sizeof values); portEXIT_CRITICAL(&lock);
  char b[440];
  snprintf(b,sizeof b,"diag boot=%08lx uptime=%lu heap=%u largest=%u minheap=%u psram=%u wifi=%d rssi=%d capture=%lu capture_fail=%lu invalid=%lu encode_fail=%lu decode_fail=%lu publish=%lu publish_drop=%lu http=%lu http_fail=%lu",
    (unsigned long)bootId,(unsigned long)millis(),ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getMinFreeHeap(),ESP.getFreePsram(),int(WiFi.status()),WiFi.RSSI(),
    (unsigned long)values[0],(unsigned long)values[1],(unsigned long)values[2],(unsigned long)values[3],(unsigned long)values[4],(unsigned long)values[5],(unsigned long)values[6],(unsigned long)values[7],(unsigned long)values[8]);
  return b;
}
String Diag::read(uint32_t after) {
  Entry page[6];
  portENTER_CRITICAL(&lock);
  auto result=DiagnosticHistory::read(history,after,page,6);
  portEXIT_CRITICAL(&lock);
  char line[160];
  snprintf(line,sizeof line,"logs boot=%08lx oldest=%lu newest=%lu next=%lu lost=%d more=%d\n",(unsigned long)bootId,(unsigned long)result.oldest,(unsigned long)result.newest,(unsigned long)result.next,result.lost,result.next<result.newest);
  String out(line); out.reserve(1100);
  for (unsigned i=0;i<result.count;i++) {
    snprintf(line,sizeof line,"%lu %08lx %lu %.95s\n",(unsigned long)page[i].sequence,(unsigned long)page[i].boot,(unsigned long)page[i].at,page[i].text); out+=line;
  }
  return out;
}
void Diag::heartbeat(const char *mode) {
  static uint32_t last=0; if (millis()-last<10000) return; last=millis();
  event("health mode=%s heap=%u largest=%u psram=%u wifi=%d rssi=%d",mode,ESP.getFreeHeap(),ESP.getMaxAllocHeap(),ESP.getFreePsram(),int(WiFi.status()),WiFi.RSSI());
}
