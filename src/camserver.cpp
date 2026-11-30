#include "camserver.h"
#include <esp_http_server.h>

namespace {

const size_t JPG_MAX = 131072;              // largest JPEG we keep / stream

const char *pageHtml = "";
CamServer::StatusFn statusFn = nullptr;
CamServer::CmdFn cmdFn = nullptr;

volatile bool up = false;
volatile int nViewers = 0;
SemaphoreHandle_t mtx = nullptr;
uint8_t *jpg = nullptr;                     // newest frame, shared with the handlers
size_t jpgLen = 0;
volatile uint32_t seq = 0;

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
  return httpd_resp_send(req, b, n);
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

esp_err_t captureH(httpd_req_t *req) {
  uint8_t *tmp = (uint8_t *)ps_malloc(JPG_MAX);
  if (!tmp) return ESP_FAIL;
  size_t len = 0;
  if (xSemaphoreTake(mtx, pdMS_TO_TICKS(500))) {
    len = jpgLen;
    memcpy(tmp, jpg, len);
    xSemaphoreGive(mtx);
  }
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  esp_err_t r = len ? httpd_resp_send(req, (const char *)tmp, len) : httpd_resp_send_500(req);
  free(tmp);
  return r;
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

esp_err_t streamH(httpd_req_t *req) {
  httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=frame");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  uint8_t *buf = (uint8_t *)ps_malloc(JPG_MAX);
  if (!buf) return ESP_FAIL;

  nViewers++;
  uint32_t last = 0;
  esp_err_t res = ESP_OK;
  while (up && res == ESP_OK) {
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
  free(buf);
  return res;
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
  mtx = xSemaphoreCreateMutex();
  if (!jpg || !mtx) { free(jpg); jpg = nullptr; return false; }
  jpgLen = 0;
  seq = 0;
  nViewers = 0;
  up = true;

  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.server_port = 80;
  c.ctrl_port = 32768;
  c.max_uri_handlers = 8;
  c.stack_size = 6144;
  if (httpd_start(&ctl, &c) == ESP_OK) {
    reg(ctl, "/", pageH);
    reg(ctl, "/status", statusH);
    reg(ctl, "/capture", captureH);
    reg(ctl, "/cmd", cmdH);
    reg(ctl, "/stream", redirectH);
  }
  c.server_port = 81;                         // the stream holds its connection, so it gets its own server
  c.ctrl_port = 32769;
  if (httpd_start(&strm, &c) == ESP_OK) reg(strm, "/stream", streamH);
  return true;
}

void CamServer::stop() {
  if (!up) return;
  up = false;
  vTaskDelay(pdMS_TO_TICKS(250));             // let stream handlers notice and return
  if (strm) { httpd_stop(strm); strm = nullptr; }
  if (ctl) { httpd_stop(ctl); ctl = nullptr; }
  free(jpg); jpg = nullptr;
  if (mtx) { vSemaphoreDelete(mtx); mtx = nullptr; }
}

bool CamServer::running() { return up; }
int CamServer::viewers() { return nViewers; }

void CamServer::publish(const uint8_t *data, size_t len) {
  if (!up || !mtx || len > JPG_MAX) return;
  if (xSemaphoreTake(mtx, pdMS_TO_TICKS(50))) {
    memcpy(jpg, data, len);
    jpgLen = len;
    seq++;
    xSemaphoreGive(mtx);
  }
}
