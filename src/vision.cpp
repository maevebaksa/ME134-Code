#include "vision.h"
#include "camserver.h"
#include <Arduino.h>
#include <esp_camera.h>
#include <img_converters.h>
#include <math.h>

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

namespace {

// Image is shrunk 8x by the JPEG decoder to 80 x 60 so each frame is cheap to analyse.
const int SW = 80, SH = 60, PATCH = 3;
const uint32_t LOST_HOLD_MS = 400;          // square must be gone this long before the tail stops
const float STOP_HYST_PCT = 3.0f;           // resume flapping this far below the stop size
const uint32_t SETTLE_MS = 1500;            // let auto white balance converge, then freeze it

uint8_t small565[SW * SH * 2];

VisionCfg P;
Vision::TargetCb targetCb = nullptr;
volatile bool running = false;
TaskHandle_t task = nullptr;
Vision::Info inf;

// White balance lock: after the settle time the auto gains are read back and written as manual gains, so the
// square's colour cannot drift when the scene changes. `locked` = those frozen gains are in use.
bool locked = false;
float lockedGain[3] = {1, 1, 1};
bool autoExp = false;                       // true after `unlock`: exposure and gain run automatically
bool lockPending = false;                   // freeze white balance once the settle time has passed

// ---------------------------------------------------------------- detection

// Hue (degrees), saturation and value (0..1) of an RGB pixel.
void toHsv(int r, int g, int b, float &h, float &s, float &v) {
  int mx = max(r, max(g, b)), mn = min(r, min(g, b));
  float d = mx - mn;
  v = mx / 255.0f;
  s = mx ? d / mx : 0;
  if (d < 1) { h = 0; return; }
  if (mx == r)      h = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
  else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
  else              h = 60.0f * ((r - g) / d + 4.0f);
}

// Hue-based, so an orange-ish or tinted yellow (e.g. RGB 132,77,44) still counts, unlike fixed RGB ratios.
bool isYellow(int r, int g, int b, const VisionCfg &p) {
  float h, s, v;
  toHsv(r, g, b, h, s, v);
  return s >= p.satMin && v >= p.valMin && h >= p.hueLo && h <= p.hueHi;
}

// Yellow area in tenths of a percent + average colour of the centre patch.
uint16_t analyze(camera_fb_t *fb, const VisionCfg &p, uint8_t &ar, uint8_t &ag, uint8_t &ab) {
  ar = ag = ab = 0;
  if (!jpg2rgb565(fb->buf, fb->len, small565, JPG_SCALE_8X)) return 0;

  int yellow = 0, cnt = 0;
  long sr = 0, sg = 0, sb = 0;
  for (int y = 0; y < SH; y++) {
    for (int x = 0; x < SW; x++) {
      int i = (y * SW + x) * 2;
      uint8_t hi = small565[i], lo = small565[i + 1];
      int r = hi & 0xF8;
      int g = ((hi & 0x07) << 5) | ((lo & 0xE0) >> 3);
      int b = (lo & 0x1F) << 3;
      if (isYellow(r, g, b, p)) yellow++;
      if (y >= SH / 2 - PATCH && y < SH / 2 + PATCH && x >= SW / 2 - PATCH && x < SW / 2 + PATCH) {
        sr += r; sg += g; sb += b; cnt++;
      }
    }
  }
  if (cnt) { ar = sr / cnt; ag = sg / cnt; ab = sb / cnt; }
  return (uint32_t)yellow * 1000 / (SW * SH);
}

// ---------------------------------------------------------------- camera settings

// OV3660 / OV5640-family AWB gain registers: 12-bit, 0x400 = 1.0x (R 0x3400, G 0x3402, B 0x3404).
float readGain(sensor_t *s, int reg) {
  int hi = s->get_reg(s, reg, 0xFF), lo = s->get_reg(s, reg + 1, 0xFF);
  if (hi < 0 || lo < 0) return 1.0f;
  return (((hi & 0x0F) << 8) | lo) / 1024.0f;
}

void writeGain(sensor_t *s, int reg, float g) {
  int v = constrain((int)(g * 1024.0f), 0, 0xFFF);
  s->set_reg(s, reg, 0xFF, v >> 8);
  s->set_reg(s, reg + 1, 0xFF, v & 0xFF);
}

void writeGains(sensor_t *s, float r, float g, float b) {
  s->set_whitebal(s, 0);                      // auto white balance off, then force these gains
  s->set_awb_gain(s, 0);
  writeGain(s, 0x3400, r);
  writeGain(s, 0x3402, g);
  writeGain(s, 0x3404, b);
}

// Saved manual gains win, then the frozen auto gains, otherwise auto white balance is left running.
void applyWb(sensor_t *s) {
  if (P.wbManual)  writeGains(s, P.gainR, P.gainG, P.gainB);
  else if (locked) writeGains(s, lockedGain[0], lockedGain[1], lockedGain[2]);
  else { s->set_whitebal(s, 1); s->set_awb_gain(s, 1); }
}

// Locked (default): exposure and gain are fixed so brightness cannot change the square's colour either.
// Unlocked: the camera's automatic exposure and gain run.
void applySensor(sensor_t *s) {
  s->set_brightness(s, 0);
  s->set_contrast(s, 1);
  s->set_saturation(s, 2);
  s->set_gainceiling(s, GAINCEILING_2X);
  s->set_ae_level(s, 0);
  if (autoExp) {
    s->set_gain_ctrl(s, 1);
    s->set_exposure_ctrl(s, 1);
    s->set_aec2(s, 1);
  } else {
    s->set_gain_ctrl(s, 0);                   // auto gain off
    s->set_agc_gain(s, 0);
    s->set_exposure_ctrl(s, 0);               // auto exposure off
    s->set_aec2(s, 0);
    s->set_aec_value(s, P.exposure);
  }
  applyWb(s);
}

// Freeze white balance at what the auto algorithm has settled on right now.
void lockWb(sensor_t *s) {
  lockedGain[0] = readGain(s, 0x3400);
  lockedGain[1] = readGain(s, 0x3402);
  lockedGain[2] = readGain(s, 0x3404);
  locked = true;
  applyWb(s);
  LOG("vision: white balance locked R %.2f G %.2f B %.2f\n", lockedGain[0], lockedGain[1], lockedGain[2]);
}

// ---------------------------------------------------------------- capture + control task

void captureTask(void *) {
  float ema = 0;                              // smoothed yellow area %
  uint32_t lastSeen = 0;
  bool tooClose = false;
  float lastHz = -1;
  uint32_t startT = millis(), fpsT = startT;
  int frames = 0;
  lockPending = !P.wbManual && !locked;       // nothing to wait for if gains are already fixed

  while (running) {
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }

    VisionCfg p = P;
    uint8_t r, g, b;
    float a = analyze(fb, p, r, g, b) / 10.0f;
    CamServer::publish(fb->buf, fb->len);
    esp_camera_fb_return(fb);

    uint32_t now = millis();
    if (lockPending && now - startT >= SETTLE_MS) {
      lockPending = false;
      sensor_t *s = esp_camera_sensor_get();
      if (s) lockWb(s);
    }

    if (a >= p.minPct) {
      lastSeen = now;
      ema = ema > 0 ? ema * 0.5f + a * 0.5f : a;
    }
    bool seen = ema > 0 && (now - lastSeen) <= LOST_HOLD_MS;

    uint8_t status;
    float hz = 0;
    if (!seen) {
      ema = 0;
      tooClose = false;
      status = 0;                             // no square: stop
    } else if (tooClose ? ema > p.stopPct - STOP_HYST_PCT : ema >= p.stopPct) {
      tooClose = true;
      status = 3;                             // square fills the view: stop completely
    } else {
      tooClose = false;
      status = 1;
      // Bigger square -> slower, smaller -> faster. The ramp covers minPct..slowPct (default 1..10 %), so a
      // few percent of area change is a clearly visible speed change; beyond slowPct it holds fmin until stopPct.
      float t = constrain((ema - p.minPct) / (p.slowPct - p.minPct), 0.0f, 1.0f);
      hz = p.fmax + (p.fmin - p.fmax) * t;
    }

    inf.status = status; inf.areaPct = a; inf.hz = hz; inf.r = r; inf.g = g; inf.b = b;
    frames++;
    if (now - fpsT >= 2000) { inf.fps = frames * 1000.0f / (now - fpsT); frames = 0; fpsT = now; }

    if (((hz > 0) != (lastHz > 0) || fabsf(hz - lastHz) >= 0.15f) && targetCb) {
      lastHz = hz;
      targetCb(hz);
    }
  }
  task = nullptr;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------- web page + status

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Flapper vision</title>
<style>body{margin:0;background:#0f1418;color:#e6edf3;font:16px system-ui;text-align:center}
img{width:100%;max-width:640px;background:#000;border-radius:12px;margin-top:12px}
.card{max-width:640px;margin:12px auto;padding:14px;background:#1a222a;border-radius:16px;text-align:left}
.big{font-size:28px;font-weight:700}.bar{height:14px;background:#2b3641;border-radius:8px;position:relative;overflow:hidden}
.fill{height:100%;background:#ffd400;width:0}.mark{position:absolute;top:0;bottom:0;width:2px;background:#ff5252}
small{color:#9aa7b3}button{font:inherit;padding:10px 12px;margin:4px 4px 4px 0;border:0;border-radius:12px;background:#2b6fb5;color:#fff}
.g{background:#3a4652}label{display:block;margin-top:10px}input[type=range]{width:100%}</style></head><body>
<div class=card><b>Control mode</b><br>
<button class=g onclick="m('udp')">UDP sender (camera off)</button><button>Yellow square</button><button class=g onclick="m('tag')">AprilTag</button></div>
<img id=v alt="video"><div><button class=g onclick="reconnect()">Reconnect video</button></div><div class=card><div class=big id=st>...</div>
<div class=bar><div class=fill id=f></div><div class=mark id=m></div></div>
<small id=info></small></div>
<div class=card><b>Tune</b><br><small>The camera locks its white balance, exposure and gain about 1.5 s after start so the
square's colour stays put. Put the yellow square in the centre, then:</small><br>
<button onclick="c('calibrate')">Calibrate yellow</button><br>
<small>Camera: <b id=cam></b></small><br>
<button class=g onclick="c('unlock')">Unlock (auto exposure / WB / gain)</button>
<button onclick="c('lock')">Lock now</button>
<br><small>Aim at plain white paper in the centre, then:</small><br>
<button onclick="c('whitecal')">White balance</button><button class=g onclick="c('wb auto')">Auto WB</button>
<label>Slow-down range ends at <b id=sl></b>% <small>(speed ramps from ~1% to this)</small>
<input type=range id=slow min=3 max=40 step=1 onchange="c('slowarea '+this.value)"></label>
<label>Tail stops at <b id=sp></b>% of view
<input type=range id=stop min=10 max=90 step=1 onchange="c('stoparea '+this.value)"></label>
<label>Exposure <b id=ex></b> <input type=range id=exp min=100 max=1200 step=25 onchange="c('exposure '+this.value)"></label>
<button class=g onclick="c('save')">Save to robot</button><br><small id=out></small></div>
<script>
const v=document.getElementById('v');v.src='http://'+location.hostname+':81/stream';
v.onerror=()=>setTimeout(()=>v.src='http://'+location.hostname+':81/stream?'+Date.now(),1000);
const $=id=>document.getElementById(id);let busy=0;
function m(x){if(x=='udp'&&!confirm('Switch to UDP mode? The camera and this page turn off.'))return;c(x);if(x!='udp')waitReload(x=='tag'?'tags':'slow')}
async function waitReload(key){$('out').textContent='switching... this page reloads when the robot is ready';
 await new Promise(r=>setTimeout(r,1500));
 for(let i=0;i<40;i++){try{const t=await (await fetch('/status',{cache:'no-store'})).text();if(t.includes('"'+key+'"')){location.reload();return}}catch(e){}
  await new Promise(r=>setTimeout(r,700))}$('out').textContent='robot did not come back - check it is powered and on Wi-Fi'}
function reconnect(){v.src='http://'+location.hostname+':81/stream?'+Date.now()}
async function c(x){try{$('out').textContent=await (await fetch('/cmd?c='+encodeURIComponent(x))).text()}catch(e){$('out').textContent='failed'}busy=Date.now()+2500}
async function tick(){try{const s=await (await fetch('/status')).json();
 if(Date.now()>busy){$('slow').value=s.slow;$('stop').value=s.stop;$('exp').value=s.exp}
 $('sl').textContent=$('slow').value;$('sp').textContent=$('stop').value;$('ex').textContent=$('exp').value;
 const n=['NO SQUARE - tail stopped','TRACKING','','TOO CLOSE - tail stopped'];
 $('st').textContent=n[s.status]||'?';
 $('cam').textContent=s.cam;
 $('f').style.width=Math.min(100,s.area)+'%';
 $('m').style.left=s.stop+'%';
 $('info').textContent='yellow '+s.area.toFixed(1)+'%  |  tail '+s.hz.toFixed(1)+' Hz  |  centre RGB '+s.r+','+s.g+','+s.b+'  |  '+s.fps.toFixed(0)+' fps'
}catch(e){}setTimeout(tick,500)}tick();
</script></body></html>)HTML";

size_t statusJson(char *b, size_t n) {
  VisionCfg p = P;
  return snprintf(b, n,
           "{\"status\":%u,\"area\":%.1f,\"hz\":%.2f,\"r\":%u,\"g\":%u,\"b\":%u,\"fps\":%.1f,"
           "\"stop\":%.1f,\"min\":%.1f,\"slow\":%.1f,\"fmax\":%.1f,\"fmin\":%.1f,\"exp\":%u,\"cam\":\"%s\"}",
           inf.status, inf.areaPct, inf.hz, inf.r, inf.g, inf.b, inf.fps, p.stopPct, p.minPct, p.slowPct, p.fmax, p.fmin,
           p.exposure, autoExp ? "AUTO (unlocked)" : lockPending ? "settling..." : "LOCKED");
}

}  // namespace

// ---------------------------------------------------------------- public API

bool Vision::begin(const VisionCfg &cfg, TargetCb cb, CamServer::CmdFn cmd) {
  if (running) return true;
  P = cfg;
  targetCb = cb;
  inf = Info();
  locked = false;
  autoExp = false;

  if (!psramFound()) { LOG("vision: no PSRAM (enable OPI PSRAM)\n"); return false; }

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
  c.jpeg_quality = 10;
  c.fb_count = 2;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) { LOG("vision: camera init failed 0x%x\n", e); return false; }
  applySensor(esp_camera_sensor_get());

  if (!CamServer::start(PAGE, statusJson, cmd)) { esp_camera_deinit(); return false; }

  running = true;
  xTaskCreatePinnedToCore(captureTask, "vision", 8192, nullptr, 1, &task, 1);
  LOG("vision: running, video at http://<ip>/ (stream :81/stream)\n");
  return true;
}

void Vision::end() {
  if (!running) return;
  running = false;
  for (int i = 0; i < 50 && task; i++) vTaskDelay(pdMS_TO_TICKS(20));   // wait for the capture task to exit
  CamServer::stop();
  esp_camera_deinit();
  locked = false;
  LOG("vision: stopped\n");
}

bool Vision::active() { return running; }

void Vision::setParams(const VisionCfg &cfg) {
  P = cfg;
  if (running) {
    sensor_t *s = esp_camera_sensor_get();
    if (s) { if (!autoExp) s->set_aec_value(s, P.exposure); applyWb(s); }
  }
}

// `exposure N`: take manual control of exposure and gain at this value.
void Vision::setExposure(const VisionCfg &cfg) {
  P = cfg;
  autoExp = false;
  if (running) { sensor_t *s = esp_camera_sensor_get(); if (s) applySensor(s); }
}

// `wb auto`: only white balance goes back to automatic (exposure and gain stay as they are).
void Vision::unlockWb(VisionCfg &cfg) {
  cfg.wbManual = false;
  P.wbManual = false;
  locked = false;
  lockPending = false;
  if (running) { sensor_t *s = esp_camera_sensor_get(); if (s) applyWb(s); }
}

// `unlock`: white balance, exposure and gain all run automatically so the camera can re-adapt to the scene.
bool Vision::unlock(VisionCfg &cfg, char *msg, size_t n) {
  if (!running) { snprintf(msg, n, "not tracking"); return false; }
  autoExp = true;
  unlockWb(cfg);
  applySensor(esp_camera_sensor_get());
  snprintf(msg, n, "ok camera UNLOCKED: auto white balance, exposure and gain. Send `lock` to freeze it again");
  return true;
}

// `lock`: freeze white balance, exposure and gain at whatever the camera is doing right now (the current auto
// result), so the square's colour stops changing. Replaces any saved manual white-balance gains.
bool Vision::lockNow(VisionCfg &cfg, char *msg, size_t n) {
  if (!running) { snprintf(msg, n, "not tracking"); return false; }
  sensor_t *s = esp_camera_sensor_get();
  if (!s) { snprintf(msg, n, "no camera"); return false; }

  // Exposure registers (OV3660, 20-bit, low 4 bits fractional). Switching auto exposure/gain off holds these values.
  int e0 = s->get_reg(s, 0x3500, 0x0F), e1 = s->get_reg(s, 0x3501, 0xFF), e2 = s->get_reg(s, 0x3502, 0xF0);
  autoExp = false;
  s->set_exposure_ctrl(s, 0);
  s->set_aec2(s, 0);
  s->set_gain_ctrl(s, 0);
  if (e0 >= 0 && e1 >= 0 && e2 >= 0) cfg.exposure = constrain((((e0 & 0x0F) << 12) | (e1 << 4) | (e2 >> 4)), 0, 1200);
  cfg.wbManual = false;
  P.wbManual = false;
  P.exposure = cfg.exposure;
  lockPending = false;
  lockWb(s);
  snprintf(msg, n, "ok camera LOCKED: white balance R %.2f G %.2f B %.2f, exposure ~%u, gain fixed",
           lockedGain[0], lockedGain[1], lockedGain[2], cfg.exposure);
  return true;
}

// Fit the yellow hue/saturation/brightness window to what the camera currently sees in the centre patch.
bool Vision::calibrateYellow(VisionCfg &cfg, char *msg, size_t n) {
  if (!running) { snprintf(msg, n, "not tracking"); return false; }
  float h, s, v;
  toHsv(inf.r, inf.g, inf.b, h, s, v);
  if (s < 0.15f || v < 0.08f) {
    snprintf(msg, n, "centre is not coloured enough (RGB %u,%u,%u): put the square in the middle", inf.r, inf.g, inf.b);
    return false;
  }
  cfg.hueLo = h - 18.0f;
  cfg.hueHi = h + 18.0f;
  cfg.satMin = max(0.20f, s * 0.6f);
  cfg.valMin = max(0.08f, v * 0.5f);
  visionSanitize(cfg);
  snprintf(msg, n, "ok yellow = RGB %u,%u,%u -> hue %.0f..%.0f sat>=%.2f val>=%.2f",
           inf.r, inf.g, inf.b, cfg.hueLo, cfg.hueHi, cfg.satMin, cfg.valMin);
  return true;
}

// Point the camera at plain white paper, centred: sets manual R/G/B gains so that patch becomes neutral grey/white.
bool Vision::whiteBalance(VisionCfg &cfg, char *msg, size_t n) {
  if (!running) { snprintf(msg, n, "not tracking"); return false; }
  sensor_t *s = esp_camera_sensor_get();
  if (inf.r < 25 || inf.g < 25 || inf.b < 25) { snprintf(msg, n, "centre too dark (RGB %u,%u,%u)", inf.r, inf.g, inf.b); return false; }
  float gr, gg, gb;
  if (cfg.wbManual)  { gr = cfg.gainR; gg = cfg.gainG; gb = cfg.gainB; }
  else if (locked)   { gr = lockedGain[0]; gg = lockedGain[1]; gb = lockedGain[2]; }
  else               { gr = readGain(s, 0x3400); gg = readGain(s, 0x3402); gb = readGain(s, 0x3404); }
  float avg = (inf.r + inf.g + inf.b) / 3.0f;
  cfg.gainR = gr * avg / inf.r;
  cfg.gainG = gg * avg / inf.g;
  cfg.gainB = gb * avg / inf.b;
  cfg.wbManual = true;
  visionSanitize(cfg);
  snprintf(msg, n, "ok white balance: gains R %.2f G %.2f B %.2f (patch was RGB %u,%u,%u)",
           cfg.gainR, cfg.gainG, cfg.gainB, inf.r, inf.g, inf.b);
  return true;
}

Vision::Info Vision::info() { return inf; }
