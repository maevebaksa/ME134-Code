#include "vision.h"
#include "camserver.h"
#include "diagnostics.h"
#include "squarefind.h"
#include <Arduino.h>
#include <esp_camera.h>
#include <img_converters.h>
#include <jpeg_decoder.h>
#include <atomic>
#include <math.h>

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

namespace {

using SquareFind::W;
using SquareFind::H;
using SquareFind::N;

const uint32_t LOST_HOLD_MS = 500;          // the square must be gone this long before the tail stops
const float STOP_HYST_PCT = 3.0f;           // resume flapping this far below the stop size

VisionCfg P;
Vision::TargetCb targetCb = nullptr;
std::atomic<bool> running{false}, taskDone{true};
portMUX_TYPE infoMux = portMUX_INITIALIZER_UNLOCKED;
Vision::Info inf;

uint8_t *rgb565 = nullptr;                  // 160 x 120 analysis image (decoded straight from the camera JPEG)
SquareFind::Buffers B = {nullptr, nullptr, nullptr};
void freeBuffers() {
  free(rgb565); free(B.mask); free(B.tmp); free(B.queue);
  rgb565 = nullptr; B.mask = B.tmp = nullptr; B.queue = nullptr;
}

// ---------------------------------------------------------------- capture + control task

void captureTask(void *) {
  float ema = 0;                            // smoothed square size, % of the view
  uint32_t lastSeen = 0;
  bool tooClose = false;
  uint32_t fpsT = millis();
  int frames = 0;

  while (running) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) { Diag::count(Diag::CaptureFail); DIAG_EVERY(5000,"yellow capture timeout"); vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    Diag::count(Diag::CaptureOK);

    CamServer::publish(fb->buf, fb->len);
    // jpg2rgb565 uses native little-endian words; SquareFind consumes high byte first.
    // Explicit decoding also bounds writes if a malformed JPEG reports a larger image.
    esp_jpeg_image_cfg_t decode = {};
    decode.indata = fb->buf; decode.indata_size = fb->len;
    decode.outbuf = rgb565; decode.outbuf_size = N * 2;
    decode.out_format = JPEG_IMAGE_FORMAT_RGB565; decode.out_scale = JPEG_IMAGE_SCALE_1_4;
    decode.flags.swap_color_bytes = 1;
    esp_jpeg_image_output_t output = {};
    bool ok = esp_jpeg_decode(&decode, &output) == ESP_OK && output.width == W && output.height == H;
    esp_camera_fb_return(fb);
    if (!ok) { Diag::count(Diag::DecodeFail); DIAG_EVERY(5000,"yellow JPEG decode failed size=%ux%u",(unsigned)output.width,(unsigned)output.height); vTaskDelay(1); continue; }
    DIAG_EVERY(10000,"yellow capture stack=%u",(unsigned)uxTaskGetStackHighWaterMark(nullptr));

    portENTER_CRITICAL(&infoMux);
    VisionCfg p = P;
    portEXIT_CRITICAL(&infoMux);
    SquareFind::Result r = SquareFind::find(rgb565, B, p.minPct,p.hueMin,p.hueMax,p.saturation,p.value);
    uint32_t now = millis();

    if (r.found) {
      lastSeen = now;
      ema = ema > 0 ? ema * 0.5f + r.areaPct * 0.5f : r.areaPct;
    }
    bool seen = ema > 0 && (now - lastSeen) <= LOST_HOLD_MS;

    uint8_t status;
    float hz = 0;
    if (!seen) {
      ema = 0;
      tooClose = false;
      status = r.yellowPct >= p.minPct ? 4 : 0;   // 4: something yellow, but not a square -> still no action
    } else if (tooClose ? ema > p.stopPct - STOP_HYST_PCT : ema >= p.stopPct) {
      tooClose = true;
      status = 3;                               // square fills the view: stop completely
    } else {
      tooClose = false;
      status = 1;
      // Bigger square -> slower, smaller -> faster; the ramp runs from minPct to slowPct, then holds fmin until stopPct.
      float t = constrain((ema - p.minPct) / (p.slowPct - p.minPct), 0.0f, 1.0f);
      hz = p.fmax + (p.fmin - p.fmax) * t;
    }

    portENTER_CRITICAL(&infoMux);
    inf.status = status;
    inf.areaPct = r.found ? r.areaPct : 0;
    inf.yellowPct = r.yellowPct;
    inf.hz = hz;
    if (r.found) { inf.box[0] = r.x0; inf.box[1] = r.y0; inf.box[2] = r.x1; inf.box[3] = r.y1; }
    else { inf.box[0] = inf.box[1] = inf.box[2] = inf.box[3] = 0; }
    frames++;
    if (now - fpsT >= 2000) { inf.fps = frames * 1000.0f / (now - fpsT); frames = 0; fpsT = now; }
    portEXIT_CRITICAL(&infoMux);

    if (targetCb) {  // periodic refresh recovers from a full command queue and feeds the watchdog
      targetCb(hz);
    }
  }
  taskDone = true;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------- web page + status

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Flapper yellow square</title>
<style>body{margin:0;background:#0f1418;color:#e6edf3;font:16px system-ui;text-align:center}
.vid{position:relative;max-width:640px;margin:12px auto 0}.vid img,.vid canvas{width:100%;display:block;border-radius:12px;background:#000;min-height:120px}
.vid canvas{position:absolute;left:0;top:0;background:transparent;pointer-events:none}
.card{max-width:640px;margin:12px auto;padding:14px;background:#1a222a;border-radius:16px;text-align:left}
.big{font-size:26px;font-weight:700}.bar{height:14px;background:#2b3641;border-radius:8px;position:relative;overflow:hidden;margin-top:8px}
.fill{height:100%;background:#ffd400;width:0}.mark{position:absolute;top:0;bottom:0;width:2px;background:#ff5252}
small{color:#9aa7b3}button{font:inherit;padding:10px 12px;margin:4px 4px 4px 0;border:0;border-radius:12px;background:#2b6fb5;color:#fff}
.g{background:#3a4652}</style></head><body>
<div class=card><b>Control mode</b><br>
<button class=g onclick="m('udp')">UDP sender (camera off)</button><button>Yellow square</button><button class=g onclick="m('tag')">AprilTag</button></div>
<div class=vid><img id=v alt="video"><canvas id=cv></canvas></div>
<div class=card><label><input id=mirror type=checkbox onchange="c('yellowmirror '+Number(this.checked))">Mirror</label>
<label><input id=flip type=checkbox onchange="c('yellowflip '+Number(this.checked))">Flip vertically</label><button onclick="c('save')">Save</button></div>
<div class=card><div class=big id=st>...</div>
<div class=bar><div class=fill id=f></div><div class=mark id=mk></div></div>
<small id=info></small><br><small id=out></small></div>
<script>
const $=id=>document.getElementById(id),v=$('v'),cv=$('cv'),cx=cv.getContext('2d');
// Video: a loop of independent still frames. One slow or lost request costs one frame, never the whole feed.
const im=new Image();let nf=0,last=Date.now();
im.onload=()=>{v.src=im.src;last=Date.now();setTimeout(next,60)};im.onerror=()=>setTimeout(next,400);
function next(){im.src='/capture?'+(nf++)+'_'+Date.now()}next();
async function c(x){try{$('out').textContent=await (await fetch('/cmd?c='+encodeURIComponent(x))).text()}catch(e){$('out').textContent='failed'}}
function m(x){if(x=='udp'&&!confirm('Switch to UDP mode? The camera and this page turn off.'))return;c(x);if(x!='udp')waitReload(x=='tag'?'tags':'box')}
async function waitReload(key){$('out').textContent='switching... this page reloads when the robot is ready';
 await new Promise(r=>setTimeout(r,1500));
 for(let i=0;i<40;i++){try{const t=await (await fetch('/status',{cache:'no-store'})).text();if(t.includes('"'+key+'"')){location.reload();return}}catch(e){}
  await new Promise(r=>setTimeout(r,700))}$('out').textContent='robot did not come back - check it is powered and on Wi-Fi'}
const NAME={0:'NO YELLOW',1:'SQUARE - TRACKING',3:'TOO CLOSE - TAIL STOPPED',4:'YELLOW, BUT NOT A SQUARE'};
async function tick(){try{const s=await (await fetch('/status',{cache:'no-store'})).json();
 $('mirror').checked=!!s.mirror;$('flip').checked=!!s.flip;
 $('st').textContent=NAME[s.status]||'?';
 $('f').style.width=Math.min(100,s.area)+'%';$('mk').style.left=s.stop+'%';
 $('info').textContent='square '+s.area.toFixed(1)+'% of view  |  tail '+s.hz.toFixed(1)+' Hz  |  '+s.fps.toFixed(0)+' fps  |  video '+(Date.now()-last<1500?'live':'reconnecting')
 cv.width=v.clientWidth;cv.height=v.clientHeight;cx.clearRect(0,0,cv.width,cv.height);
 if(s.status==1||s.status==3){const k=cv.width/160,b=s.box;cx.strokeStyle='#ffd400';cx.lineWidth=3;cx.strokeRect(b[0]*k,b[1]*k,(b[2]-b[0]+1)*k,(b[3]-b[1]+1)*k)}
}catch(e){}setTimeout(tick,500)}tick();
</script></body></html>)HTML";

size_t statusJson(char *b, size_t n) {
  portENTER_CRITICAL(&infoMux);
  VisionCfg p = P;
  auto snapshot = inf;
  portEXIT_CRITICAL(&infoMux);
  return snprintf(b, n,
           "{\"status\":%u,\"area\":%.1f,\"yellow\":%.1f,\"hz\":%.2f,\"fps\":%.1f,\"stop\":%.1f,\"min\":%.1f,\"slow\":%.1f,"
           "\"fmax\":%.1f,\"fmin\":%.1f,\"mirror\":%u,\"flip\":%u,\"box\":[%d,%d,%d,%d]}",
           snapshot.status, snapshot.areaPct, snapshot.yellowPct, snapshot.hz, snapshot.fps, p.stopPct, p.minPct, p.slowPct, p.fmax, p.fmin,
           (unsigned)p.hmirror,(unsigned)p.vflip,snapshot.box[0], snapshot.box[1], snapshot.box[2], snapshot.box[3]);
}

}  // namespace

// ---------------------------------------------------------------- public API

bool Vision::begin(const VisionCfg &cfg, TargetCb cb, CamServer::CmdFn cmd) {
  if (running) return true;
  P = cfg;
  targetCb = cb;
  inf = Info();

  if (!psramFound()) { LOG("vision: no PSRAM (enable OPI PSRAM)\n"); return false; }

  rgb565 = (uint8_t *)ps_malloc((size_t)N * 2);
  B.mask = (uint8_t *)ps_malloc(N);
  B.tmp = (uint8_t *)ps_malloc(N);
  B.queue = (uint16_t *)ps_malloc((size_t)N * 2);
  if (!rgb565 || !B.mask || !B.tmp || !B.queue) {
    free(rgb565); free(B.mask); free(B.tmp); free(B.queue);
    rgb565 = nullptr; B.mask = B.tmp = nullptr; B.queue = nullptr;
    return false;
  }

  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_7;            // XIAO ESP32S3 Sense camera pins
  c.ledc_timer = LEDC_TIMER_3;
  c.pin_d0 = 15; c.pin_d1 = 17; c.pin_d2 = 18; c.pin_d3 = 16;
  c.pin_d4 = 14; c.pin_d5 = 12; c.pin_d6 = 11; c.pin_d7 = 48;
  c.pin_xclk = 10; c.pin_pclk = 13; c.pin_vsync = 38; c.pin_href = 47;
  c.pin_sccb_sda = 40; c.pin_sccb_scl = 39;
  c.pin_pwdn = -1; c.pin_reset = -1;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = FRAMESIZE_VGA;
  c.jpeg_quality = 12;
  c.fb_count = 2;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) { Diag::event("yellow camera init error=0x%x",e); freeBuffers(); return false; }

  // Stock automatic settings (auto exposure, gain and white balance) give the normal, clean picture.
  // Detection handles tint and brightness itself; nothing here fights the sensor.
  sensor_t *s = esp_camera_sensor_get();
  s->set_hmirror(s,cfg.hmirror ? 1 : 0); s->set_vflip(s,cfg.vflip ? 1 : 0);
  s->set_whitebal(s, 1);
  s->set_awb_gain(s, 1);
  s->set_wb_mode(s, 0);
  s->set_exposure_ctrl(s, 1);
  s->set_aec2(s, 1);
  s->set_gain_ctrl(s, 1);
  s->set_brightness(s, 0);
  s->set_contrast(s, 0);
  s->set_saturation(s, 1);

  if (!CamServer::start(PAGE, statusJson, cmd)) { esp_camera_deinit(); freeBuffers(); return false; }

  running = true;
  taskDone = false;
  if (xTaskCreatePinnedToCore(captureTask, "vision", 8192, nullptr, 1, nullptr, 1) != pdPASS) {
    Diag::event("yellow capture task allocation failed");
    running = false; taskDone = true;
    CamServer::stop(); esp_camera_deinit(); freeBuffers(); return false;
  }
  LOG("vision: running, video at http://<ip>/\n");
  Diag::event("yellow camera started");
  return true;
}

void Vision::end() {
  if (!running) return;
  running = false;
  Diag::event("yellow camera stopping");
  while (!taskDone) vTaskDelay(pdMS_TO_TICKS(20)); // never free memory while the worker still uses it
  CamServer::stop();
  esp_camera_deinit();
  freeBuffers();
  LOG("vision: stopped\n");
  Diag::event("yellow camera stopped");
}

bool Vision::active() { return running; }
void Vision::setParams(const VisionCfg &cfg) {
  portENTER_CRITICAL(&infoMux); bool orientation=P.hmirror!=cfg.hmirror || P.vflip!=cfg.vflip; P = cfg; portEXIT_CRITICAL(&infoMux);
  if (running && orientation) { sensor_t *s=esp_camera_sensor_get(); if (s) {
    s->set_hmirror(s,cfg.hmirror ? 1 : 0); s->set_vflip(s,cfg.vflip ? 1 : 0);
  } }
}
Vision::Info Vision::info() { portENTER_CRITICAL(&infoMux); auto i = inf; portEXIT_CRITICAL(&infoMux); return i; }

// ---------------------------------------------------------------- self test (no camera needed)

namespace {

void put(uint8_t *img, int x, int y, int r, int g, int b) {
  if (x < 0 || x >= W || y < 0 || y >= H) return;
  int i = y * W + x;
  img[2 * i] = (r & 0xF8) | (g >> 5);
  img[2 * i + 1] = ((g & 0x1C) << 3) | (b >> 3);
}

enum Shape { SQUARE, ROTATED, CIRCLE, TRIANGLE, THIN, SPECKLE, BIG };

void scene(uint8_t *img, Shape sh, int bg[3], int fg[3]) {
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) put(img, x, y, bg[0], bg[1], bg[2]);
  const int cx = 80, cy = 60;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int dx = x - cx, dy = y - cy;
      bool in = false;
      switch (sh) {
        case SQUARE:   in = abs(dx) < 20 && abs(dy) < 20; break;                          // 40x40
        case ROTATED:  in = (abs(dx) + abs(dy)) < 28; break;                              // diamond ~ 40 px side
        case CIRCLE:   in = dx * dx + dy * dy < 24 * 24; break;
        case TRIANGLE: in = dy > -25 && dy < 25 && abs(dx) * 50 < (dy + 25) * 25; break;
        case THIN:     in = abs(dx) < 40 && abs(dy) < 5; break;                           // 80 x 10
        case SPECKLE:  in = ((x * 7 + y * 13) % 23) == 0; break;                          // scattered pixels
        case BIG:      in = abs(dx) < 62 && abs(dy) < 50; break;                          // cropped, > 50 % of view
      }
      if (in) put(img, x, y, fg[0], fg[1], fg[2]);
    }
  }
}

}  // namespace

// `selftest`: runs the real detector on synthetic images and reports what it found.
bool Vision::selfTest(char *msg, size_t n) {
  uint8_t *img = (uint8_t *)ps_malloc((size_t)N * 2);
  SquareFind::Buffers b = {(uint8_t *)ps_malloc(N), (uint8_t *)ps_malloc(N), (uint16_t *)ps_malloc((size_t)N * 2)};
  if (!img || !b.mask || !b.tmp || !b.queue) { free(img); free(b.mask); free(b.tmp); free(b.queue); snprintf(msg, n, "no memory"); return false; }

  struct Case { const char *name; Shape sh; int bg[3]; int fg[3]; bool want; };
  const Case cases[] = {
    {"square",            SQUARE,   {200, 200, 200}, {235, 215, 40},  true},
    {"rotated square",    ROTATED,  {200, 200, 200}, {235, 215, 40},  true},
    {"orange-ish square", SQUARE,   {200, 200, 200}, {232, 150, 20},  true},
    {"blue-tint square",  SQUARE,   {150, 165, 215}, {170, 170, 90},  true},
    {"dim square",        SQUARE,   {70, 70, 70},    {120, 105, 15},  true},
    {"big cropped",       BIG,      {200, 200, 200}, {235, 215, 40},  true},
    {"circle",            CIRCLE,   {200, 200, 200}, {235, 215, 40},  false},
    {"triangle",          TRIANGLE, {200, 200, 200}, {235, 215, 40},  false},
    {"thin bar",          THIN,     {200, 200, 200}, {235, 215, 40},  false},
    {"speckle",           SPECKLE,  {200, 200, 200}, {235, 215, 40},  false},
    {"red square",        SQUARE,   {200, 200, 200}, {220, 30, 30},   false},
  };
  int pass = 0, total = 0;
  String out;
  for (const Case &c : cases) {
    int bg[3] = {c.bg[0], c.bg[1], c.bg[2]}, fg[3] = {c.fg[0], c.fg[1], c.fg[2]};
    scene(img, c.sh, bg, fg);
    SquareFind::Result r = SquareFind::find(img, b, 0.5f);
    bool ok = r.found == c.want;
    total++; pass += ok;
    char t[80];
    snprintf(t, sizeof t, "%s%s:%s", out.length() ? " | " : "", c.name, ok ? "ok" : (c.want ? "MISSED" : "FALSE"));
    out += t;
    if (r.found) { snprintf(t, sizeof t, "(%.1f%%)", r.areaPct); out += t; }
  }
  free(img); free(b.mask); free(b.tmp); free(b.queue);
  snprintf(msg, n, "%d/%d: %s", pass, total, out.c_str());
  return pass == total;
}
