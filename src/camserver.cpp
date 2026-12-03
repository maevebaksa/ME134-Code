#include "camserver.h"
#include "diagnostics.h"
#include <esp_http_server.h>
#include <mbedtls/base64.h>

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

namespace {

const size_t JPG_MAX = 131072;              // largest JPEG we keep / stream

const char *pageHtml = "";
CamServer::StatusFn statusFn = nullptr;
CamServer::CmdFn cmdFn = nullptr;

volatile bool up = false;
volatile int nViewers = 0;
SemaphoreHandle_t mtx = nullptr;
uint8_t *capBuf = nullptr;                  // private copy used by /capture (one request at a time)
volatile uint32_t lastCaptureMs = 0;
uint8_t *jpg = nullptr;                     // newest frame, shared with the handlers
size_t jpgLen = 0;
volatile uint32_t seq = 0;
volatile uint32_t frameAt = 0;

httpd_handle_t ctl = nullptr, strm = nullptr;

esp_err_t pageH(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, pageHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t statusH(httpd_req_t *req) {
  char b[1536];
  size_t n = statusFn ? statusFn(b, sizeof b) : 0;
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, b, min(n, sizeof b - 1));
}

// /cmd?c=calibrate  etc. - runs a tuning command and returns its reply as text.
esp_err_t cmdH(httpd_req_t *req) {
  char q[200] = "", raw[160] = "";
  httpd_req_get_url_query_str(req, q, sizeof q);
  httpd_query_key_value(q, "c", raw, sizeof raw);
  String c;                                           // URL-decode (+ and %XX)
  for (const char *p = raw; *p; p++) {
    if (*p == '+') c += ' ';
    else if (*p == '%' && p[1] && p[2]) { c += (char)strtol(String(p + 1).substring(0, 2).c_str(), nullptr, 16); p += 2; }
    else c += *p;
  }
  String r = cmdFn && c.length() ? cmdFn(c) : String("n/a");
  httpd_resp_set_type(req, "text/plain");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, r.c_str(), HTTPD_RESP_USE_STRLEN);
}

// /capture: the newest frame as a single JPEG. The web pages poll this in a loop instead of holding a long-lived
// stream open, so a slow or dropped request only costs one frame. A request also counts as a "viewer" for
// two seconds, which keeps the AprilTag mode encoding frames only while somebody is looking.
esp_err_t captureH(httpd_req_t *req) {
  lastCaptureMs = millis();
  if (!capBuf) return ESP_FAIL;
  size_t len = 0;
  uint32_t frameTime = 0, frameSeq = 0;
  for (int i = 0; i < 50 && !len; i++) {                // first request after a mode start: wait for a frame
    if (xSemaphoreTake(mtx, pdMS_TO_TICKS(100))) {
      len = millis()-frameAt <= 2500 ? jpgLen : 0;
      if (len) { memcpy(capBuf, jpg, len); frameTime = frameAt; frameSeq = seq; }
      xSemaphoreGive(mtx);
    }
    if (!len) vTaskDelay(pdMS_TO_TICKS(30));
  }
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  char age[16], sequence[16];
  snprintf(age,sizeof age,"%lu",(unsigned long)(millis()-frameTime));
  snprintf(sequence,sizeof sequence,"%lu",(unsigned long)frameSeq);
  httpd_resp_set_hdr(req,"X-Frame-Age-Ms",age);
  httpd_resp_set_hdr(req,"X-Frame-Sequence",sequence);
  if (!len) {
    Diag::count(Diag::HttpFail); DIAG_EVERY(5000,"capture HTTP no fresh JPEG seq=%lu",(unsigned long)seq);
    httpd_resp_set_status(req,"503 Service Unavailable");
    httpd_resp_set_hdr(req,"Retry-After","1");
    return httpd_resp_send(req,"Camera warming up",HTTPD_RESP_USE_STRLEN);
  }
  esp_err_t result=httpd_resp_send(req, (const char *)capBuf, len);
  Diag::count(result==ESP_OK ? Diag::HttpOK : Diag::HttpFail);
  if (result!=ESP_OK) { DIAG_EVERY(5000,"capture HTTP send error=%d bytes=%u",int(result),(unsigned)len); }
  return result;
}

// Clients that ask for /stream on port 80 are sent to the stream server on port 81.
esp_err_t redirectH(httpd_req_t *req) {
  char host[64] = "";
  httpd_req_get_hdr_value_str(req, "Host", host, sizeof host);
  char *colon = strchr(host, ':');
  if (colon) *colon = 0;
  char loc[96];
  snprintf(loc, sizeof loc, "http://%s:81/stream", host);
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", loc);
  return httpd_resp_send(req, nullptr, 0);
}

// Each stream runs in its own task (the HTTP server hands the request over with the async API), so one open
// stream - a forgotten tab, a phone that went to sleep - can never block the next viewer. Up to MAX_STREAMS
// at once; when a new viewer arrives and all slots are taken, the oldest one is dropped.
const int MAX_STREAMS = 4;
struct StreamSlot { volatile bool used = false; volatile bool kill = false; uint32_t started = 0; };
StreamSlot slots[MAX_STREAMS];

struct StreamArg { httpd_req_t *req; int slot; };

void streamTask(void *p) {
  StreamArg a = *(StreamArg *)p;
  free(p);
  httpd_req_t *req = a.req;
  StreamSlot &sl = slots[a.slot];

  httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=frame");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  uint8_t *buf = (uint8_t *)ps_malloc(JPG_MAX);
  esp_err_t res = buf ? ESP_OK : ESP_FAIL;
  if (!buf) LOG("stream: no PSRAM for the frame buffer\n");

  nViewers++;
  uint32_t last = 0;
  while (up && !sl.kill && res == ESP_OK) {
    size_t len = 0;
    if (xSemaphoreTake(mtx, pdMS_TO_TICKS(100))) {
      if (seq != last && jpgLen) { len = jpgLen; memcpy(buf, jpg, len); last = seq; }
      xSemaphoreGive(mtx);
    }
    if (!len) { vTaskDelay(pdMS_TO_TICKS(8)); continue; }
    char hdr[96];
    int hl = snprintf(hdr, sizeof hdr, "\r\n--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", (unsigned)len);
    res = httpd_resp_send_chunk(req, hdr, hl);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, (const char *)buf, len);
  }
  nViewers--;
  if (res!=ESP_OK) { Diag::count(Diag::HttpFail); DIAG_EVERY(5000,"stream HTTP send error=%d",int(res)); }
  free(buf);
  httpd_resp_send_chunk(req, nullptr, 0);
  httpd_req_async_handler_complete(req);
  sl.used = false;
  vTaskDelete(nullptr);
}

esp_err_t streamH(httpd_req_t *req) {
  int slot = -1, oldest = 0;
  for (int i = 0; i < MAX_STREAMS; i++) {
    if (!slots[i].used) { slot = i; break; }
    if (slots[i].started < slots[oldest].started) oldest = i;
  }
  if (slot < 0) {                                       // all taken: drop the oldest, tell this client to retry
    slots[oldest].kill = true;
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_hdr(req, "Retry-After", "1");
    return httpd_resp_send(req, "busy, retry", HTTPD_RESP_USE_STRLEN);
  }

  httpd_req_t *copy = nullptr;
  StreamArg *a = (StreamArg *)malloc(sizeof(StreamArg));
  if (!a || httpd_req_async_handler_begin(req, &copy) != ESP_OK) {
    LOG("stream: cannot start (heap %u, largest block %u)\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    free(a);
    return ESP_FAIL;
  }
  a->req = copy;
  a->slot = slot;
  slots[slot].used = true;
  slots[slot].kill = false;
  slots[slot].started = millis();
  if (xTaskCreate(streamTask, "stream", 6144, a, 3, nullptr) != pdPASS) {
    LOG("stream: task create failed (heap %u, largest block %u)\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    slots[slot].used = false;
    free(a);
    httpd_req_async_handler_complete(copy);
    return ESP_FAIL;
  }
  return ESP_OK;                                        // the server thread is free again immediately
}

void reg(httpd_handle_t h, const char *uri, esp_err_t (*fn)(httpd_req_t *)) {
  httpd_uri_t u = {};
  u.uri = uri;
  u.method = HTTP_GET;
  u.handler = fn;
  httpd_register_uri_handler(h, &u);
}

}  // namespace

bool CamServer::start(const char *page, StatusFn status, CmdFn cmd) {
  if (up) return true;
  pageHtml = page;
  statusFn = status;
  cmdFn = cmd;
  jpg = (uint8_t *)ps_malloc(JPG_MAX);
  capBuf = (uint8_t *)ps_malloc(JPG_MAX);
  mtx = xSemaphoreCreateMutex();
  if (!jpg || !capBuf || !mtx) {
    Diag::event("camera HTTP buffers failed heap=%u psram=%u",ESP.getFreeHeap(),ESP.getFreePsram());
    free(jpg); free(capBuf); jpg = capBuf = nullptr;
    if (mtx) { vSemaphoreDelete(mtx); mtx = nullptr; }
    return false;
  }
  lastCaptureMs = 0;
  jpgLen = 0;
  seq = 0;
  nViewers = 0;
  for (int i = 0; i < MAX_STREAMS; i++) { slots[i].used = false; slots[i].kill = false; }
  up = true;

  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.server_port = 80;
  c.ctrl_port = 32768;
  c.max_uri_handlers = 8;
  c.stack_size = 6144;
  c.lru_purge_enable = true;                  // if sockets run out, drop the least recently used (a dead browser tab)
  c.send_wait_timeout = 3;                    // a stalled client is cut off after 3 s so it cannot hold the server
  if (httpd_start(&ctl, &c) == ESP_OK) {
    reg(ctl, "/", pageH);
    reg(ctl, "/status", statusH);
    reg(ctl, "/capture", captureH);
    reg(ctl, "/cmd", cmdH);
    reg(ctl, "/stream", redirectH);
  }
  c.server_port = 81;                         // streams get their own server so they never delay the page / controls
  c.ctrl_port = 32769;
  c.max_open_sockets = 7;
  c.lru_purge_enable = true;                  // if sockets run out, drop the least recently used (a dead viewer)
  c.send_wait_timeout = 3;                    // a stalled viewer is cut off after 3 s instead of 5
  if (httpd_start(&strm, &c) == ESP_OK) reg(strm, "/stream", streamH);
  if (!ctl || !strm) { Diag::event("camera HTTP server start failed"); CamServer::stop(); return false; }
  return true;
}

void CamServer::stop() {
  if (!up) return;
  up = false;
  for (;;) {              // wait for every stream task to finish before freeing their shared mutex/buffers
    bool any = false;
    for (int k = 0; k < MAX_STREAMS; k++) any |= slots[k].used;
    if (!any) break;
    vTaskDelay(pdMS_TO_TICKS(40));
  }
  if (strm) { httpd_stop(strm); strm = nullptr; }
  if (ctl) { httpd_stop(ctl); ctl = nullptr; }
  free(jpg); jpg = nullptr;
  free(capBuf); capBuf = nullptr;
  if (mtx) { vSemaphoreDelete(mtx); mtx = nullptr; }
}

bool CamServer::running() { return up; }
String CamServer::debugFrame() {
  if (!up || !mtx) return "err camera off";
  uint8_t *copy=(uint8_t *)ps_malloc(JPG_MAX); size_t len=0;
  if (!copy) return "err snapshot memory";
  if (xSemaphoreTake(mtx,pdMS_TO_TICKS(50))) {
    if (jpgLen && jpgLen<=JPG_MAX && millis()-frameAt<2500) { len=jpgLen; memcpy(copy,jpg,len); }
    xSemaphoreGive(mtx);
  }
  if (!len) { free(copy); return "err no recent snapshot; open preview"; }
  size_t capacity=4*((len+2)/3)+1,written=0;
  auto encoded=(unsigned char *)ps_malloc(capacity);
  if (!encoded) { free(copy); return "err snapshot memory"; }
  int result=mbedtls_base64_encode(encoded,capacity,&written,copy,len); free(copy);
  String reply="err snapshot encoding";
  if (!result && reply.reserve(written+6)) { encoded[written]=0; reply="frame "; reply+=(const char *)encoded; }
  free(encoded); return reply;
}
int CamServer::viewers() { return nViewers + ((lastCaptureMs && (millis() - lastCaptureMs) < 2500) ? 1 : 0); }

void CamServer::publish(const uint8_t *data, size_t len) {
  if (!up || !mtx) return;
  if (len > JPG_MAX) { Diag::count(Diag::PublishDrop); DIAG_EVERY(5000,"JPEG exceeds buffer bytes=%u",(unsigned)len); return; }
  if (xSemaphoreTake(mtx, pdMS_TO_TICKS(50))) {
    memcpy(jpg, data, len);
    jpgLen = len;
    frameAt = millis();
    seq++;
    xSemaphoreGive(mtx);
    Diag::count(Diag::PublishOK);
  } else { Diag::count(Diag::PublishDrop); DIAG_EVERY(5000,"JPEG publish mutex timeout"); }
}
