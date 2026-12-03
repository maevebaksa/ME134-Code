#include "tags.h"
#include "camserver.h"
#include "diagnostics.h"
#include <Arduino.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <img_converters.h>
#include <math.h>
#include <atomic>

extern "C" {
#include "apriltag.h"
#include "tag36h11.h"
#include "apriltag_pose.h"
#include "common/image_u8.h"
#include "common/zarray.h"
#include "common/matd.h"
}

#if FLAPPER_LOG
#define LOG(...) Serial.printf(__VA_ARGS__)
#else
#define LOG(...)
#endif

namespace {

const int W = 640, H = 480;                 // VGA grayscale
const int MAXTAGS = 4;                      // pose is computed for at most this many tags per frame
const uint32_t DETECT_STACK = 36 * 1024;    // AprilTag needs a big stack

TagCfg C;
Tags::ActionCb actionCb = nullptr;
std::atomic<bool> running{false}, capDone{true}, detDone{true};
portMUX_TYPE cfgMux = portMUX_INITIALIZER_UNLOCKED;
TaskHandle_t detTask = nullptr;

uint8_t *small = nullptr;                   // half-resolution copy that is JPEG-encoded for the stream
uint8_t *rgb = nullptr;                     // the same as grey RGB888 (the encoder's grayscale mode turns out green)
uint8_t *work = nullptr;                    // copy of the newest frame handed to the detector
std::atomic<bool> workBusy{false};
uint32_t workAt = 0; // published with workBusy's release/acquire synchronization

SemaphoreHandle_t resMtx = nullptr;
Tags::Info res;
uint32_t resAt = 0;
float detFps = 0;

// ---------------------------------------------------------------- detector task

float polyArea(const float p[4][2]) {
  float a = 0;
  for (int i = 0; i < 4; i++) { int j = (i + 1) & 3; a += p[i][0] * p[j][1] - p[j][0] * p[i][1]; }
  return fabsf(a) * 0.5f;
}

void detectorTask(void *) {
  apriltag_family_t *tf = tag36h11_create();
  apriltag_detector_t *td = apriltag_detector_create();
  if (!tf || !td) {
    Diag::event("tag detector allocation failed heap=%u",ESP.getFreeHeap());
    if (td) apriltag_detector_destroy(td);
    if (tf) tag36h11_destroy(tf);
    if (actionCb) actionCb(Tags::ACT_STOP);
    // Keep this notification target alive until capture stops during mode teardown.
    while (running || !capDone) vTaskDelay(pdMS_TO_TICKS(20));
    detDone = true; vTaskDelete(nullptr); return;
  }
  apriltag_detector_add_family_bits(td, tf, 2);        // allow up to 2 bit errors
  td->quad_sigma = 0.8f;
  td->refine_edges = 1;
  td->decode_sharpening = 0.25;
  td->nthreads = 1;
  td->debug = 0;
  td->qtp.min_white_black_diff = 4;                    // tolerant of low contrast (default 5)

  // Test the decoder independently of optics, screen reflections and mounting orientation.
  image_u8_t *code=apriltag_to_image(tf,0), *test=image_u8_create(160,160);
  if (code && test) {
    memset(test->buf,255,test->stride*test->height);
    for (int y=0;y<code->height*8;y++) for (int x=0;x<code->width*8;x++)
      if (x+32<160 && y+32<160) test->buf[(y+32)*test->stride+x+32]=code->buf[(y/8)*code->stride+x/8];
    td->quad_decimate=2;
    zarray_t *found=apriltag_detector_detect(td,test); bool passed=false;
    if (found) { for (int i=0;i<zarray_size(found);i++) { apriltag_detection_t *tag; zarray_get(found,i,&tag); passed|=tag->id==0; } apriltag_detections_destroy(found); }
    Diag::event("tag decoder selftest=%s family=36h11",passed ? "pass" : "FAIL");
  } else Diag::event("tag selftest allocation failed");
  if (code) image_u8_destroy(code);
  if (test) image_u8_destroy(test);

  int action = Tags::ACT_STOP;
  uint32_t lastActionTag = 0, fpsT = millis();
  int dets = 0;

  while (running) {
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200)) || !workBusy) continue;

    portENTER_CRITICAL(&cfgMux);
    TagCfg c = C;
    portEXIT_CRITICAL(&cfgMux);
    td->quad_decimate = c.decimate;

    image_u8_t im = {
      .width = W,
      .height = H,
      .stride = W,
      .buf = work
    };

    uint32_t t0 = millis();
    zarray_t *d = apriltag_detector_detect(td, &im);
    uint32_t dt = millis() - t0;
    if (!d) { Diag::event("tag detector returned null"); workBusy=false; if (actionCb) actionCb(Tags::ACT_STOP); continue; }

    Tags::Info out;
    int n = zarray_size(d);
    DIAG_EVERY(10000,"tag detect_ms=%lu count=%d stack=%u",(unsigned long)dt,n,(unsigned)uxTaskGetStackHighWaterMark(nullptr));
    int bestAct = -1;
    float bestArea = 0;
    bool stopSeen = false;

    for (int i = 0; i < n; i++) {
      apriltag_detection_t *det;
      zarray_get(d, i, &det);

      float corners[4][2];
      for (int k = 0; k < 4; k++) { corners[k][0] = det->p[k][0]; corners[k][1] = det->p[k][1]; }
      float area = polyArea(corners);

      // Which action does this tag trigger?
      if (det->id == c.idStop) stopSeen = true;
      else {
        int a = det->id == c.idFlap ? Tags::ACT_FLAP : det->id == c.idRight ? Tags::ACT_RIGHT
              : det->id == c.idLeft ? Tags::ACT_LEFT : -1;
        if (a >= 0 && area > bestArea) { bestAct = a; bestArea = area; }
      }

      if (out.n >= MAXTAGS) continue;
      Tags::Tag &t = out.tag[out.n++];
      t.id = det->id;
      memcpy(t.corner, corners, sizeof corners);
      t.sidePx = sqrtf(area);

      // Pose: orientation of the tag and the camera's position in the tag's frame (as in the library's example).
      apriltag_detection_info_t info;
      info.det = det;
      info.tagsize = c.size;
      info.fx = c.fx; info.fy = c.fy; info.cx = c.cx; info.cy = c.cy;
      apriltag_pose_t pose = {};
      double error = estimate_tag_pose(&info, &pose);
      if (!pose.R || !pose.t || !isfinite(error)) {
        if (pose.R) matd_destroy(pose.R);
        if (pose.t) matd_destroy(pose.t);
        continue;
      }
      t.yaw = atan2(MATD_EL(pose.R, 1, 0), MATD_EL(pose.R, 0, 0)) * RAD_TO_DEG;
      t.pitch = atan2(-MATD_EL(pose.R, 2, 0), sqrt(pow(MATD_EL(pose.R, 2, 1), 2) + pow(MATD_EL(pose.R, 2, 2), 2))) * RAD_TO_DEG;
      t.roll = atan2(MATD_EL(pose.R, 2, 1), MATD_EL(pose.R, 2, 2)) * RAD_TO_DEG;
      t.dist = sqrtf(MATD_EL(pose.t, 0, 0) * MATD_EL(pose.t, 0, 0) + MATD_EL(pose.t, 1, 0) * MATD_EL(pose.t, 1, 0) +
                     MATD_EL(pose.t, 2, 0) * MATD_EL(pose.t, 2, 0));
      matd_t *Rt = matd_transpose(pose.R);
      for (int r = 0; r < pose.t->nrows; r++) MATD_EL(pose.t, r, 0) = -MATD_EL(pose.t, r, 0);
      matd_t *cam = matd_multiply(Rt, pose.t);
      t.x = MATD_EL(cam, 0, 0); t.y = MATD_EL(cam, 1, 0); t.z = MATD_EL(cam, 2, 0);
      matd_destroy(cam);
      matd_destroy(Rt);
      matd_destroy(pose.R);
      matd_destroy(pose.t);
    }
    apriltag_detections_destroy(d);

    // Decide the action: a stop tag always wins, otherwise the biggest (nearest) action tag; if nothing
    // relevant is seen the last action is held for holdMs and then the tail stops.
    uint32_t now = millis();
    int next = action;
    if (now - workAt > c.holdMs) next = Tags::ACT_STOP; // don't act on a stale image after a slow detection
    else if (stopSeen)      { next = Tags::ACT_STOP; lastActionTag = workAt; }
    else if (bestAct >= 0)  { next = bestAct;        lastActionTag = workAt; }
    else if (now - lastActionTag > c.holdMs) next = Tags::ACT_STOP;
    action = next;
    if (actionCb) actionCb(action); // refresh even if unchanged; queue loss must not latch motion

    out.action = action;
    out.detectMs = dt;
    dets++;
    if (now - fpsT >= 2000) { detFps = dets * 1000.0f / (now - fpsT); dets = 0; fpsT = now; }
    if (xSemaphoreTake(resMtx, pdMS_TO_TICKS(50))) { res = out; resAt = now; xSemaphoreGive(resMtx); }

    workBusy = false;
  }

  while (!capDone) vTaskDelay(pdMS_TO_TICKS(5));      // the capture task may still notify us; outlive it
  apriltag_detector_destroy(td);
  tag36h11_destroy(tf);
  detDone = true;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------- capture task: video at full rate, detector fed when idle

void captureTask(void *) {
  uint32_t lastVideo=0;
  while (running) {
    uint32_t captureAt=millis();
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) { Diag::count(Diag::CaptureFail); DIAG_EVERY(5000,"tag capture timeout ms=%lu",(unsigned long)(millis()-captureAt)); vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    Diag::count(Diag::CaptureOK);

    bool valid = fb->format == PIXFORMAT_GRAYSCALE && fb->width == W && fb->height == H && fb->len == (size_t)W * H;
    if (!valid) { Diag::count(Diag::InvalidFrame); DIAG_EVERY(5000,"tag invalid frame fmt=%d size=%ux%u len=%u",int(fb->format),(unsigned)fb->width,(unsigned)fb->height,(unsigned)fb->len); }
    if (running && !workBusy && valid) {   // hand the detector a copy when it is free
      memcpy(work, fb->buf, fb->len);
      workAt = millis();
      workBusy = true;
      xTaskNotifyGive(detTask);                                // detTask stays valid until end() has seen us exit
    }
    if (CamServer::viewers() > 0 && small && valid && millis()-lastVideo>=200) {
      lastVideo=millis();
      // The software JPEG encoder is slow, so stream a 2x2-averaged half-resolution (320x240) copy, about 4x faster.
      // (Detection still uses the full 640x480; the page draws tag outlines from the full-size coordinates.)
      uint32_t hist[256] = {0};
      for (int y = 0; y < H / 2; y++) {
        const uint8_t *r0 = fb->buf + (size_t)(2 * y) * W, *r1 = r0 + W;
        uint8_t *o = small + (size_t)y * (W / 2);
        for (int x = 0; x < W / 2; x++) { o[x] = (r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1]) >> 2; hist[o[x]]++; }
      }
      // Return the sole camera buffer before the slow JPEG conversion and HTTP copy.
      esp_camera_fb_return(fb); fb=nullptr;
      // Display-only contrast stretch (1st..99th percentile -> 0..255) so a dim, hazy scene is readable.
      const uint32_t total = (W / 2) * (H / 2);
      uint32_t acc = 0; int lo = 0, hi = 255;
      for (int v = 0; v < 256; v++) { acc += hist[v]; if (acc * 100 >= total) { lo = v; break; } }
      acc = 0;
      for (int v = 255; v >= 0; v--) { acc += hist[v]; if (acc * 100 >= total) { hi = v; break; } }
      if (hi < lo + 24) hi = lo + 24;                      // don't blow up pure noise
      uint8_t lut[256];
      for (int v = 0; v < 256; v++) lut[v] = constrain((v - lo) * 255 / (hi - lo), 0, 255);
      // Encode as RGB (grey in all three channels). The grayscale mode of the encoder leaves the colour channels
      // empty, which shows up as a green picture.
      uint8_t *p = rgb;
      for (uint32_t i = 0; i < total; i++) { uint8_t g = lut[small[i]]; *p++ = g; *p++ = g; *p++ = g; }

      uint8_t *jpg = nullptr;
      size_t jl = 0;
      uint32_t encodeAt=millis();
      if (fmt2jpg(rgb, total * 3, W / 2, H / 2, PIXFORMAT_RGB888, 65, &jpg, &jl) && jl) CamServer::publish(jpg, jl);
      else { Diag::count(Diag::EncodeFail); DIAG_EVERY(5000,"tag jpeg failed heap=%u largest=%u",ESP.getFreeHeap(),ESP.getMaxAllocHeap()); }
      DIAG_EVERY(10000,"tag jpeg_ms=%lu bytes=%u stack=%u",(unsigned long)(millis()-encodeAt),(unsigned)jl,(unsigned)uxTaskGetStackHighWaterMark(nullptr));
      if (jpg) free(jpg);
    }
    if (fb) esp_camera_fb_return(fb);
    vTaskDelay(1);
  }
  capDone = true;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------- web page + status

const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Flapper AprilTag</title>
<style>body{margin:0;background:#0f1418;color:#e6edf3;font:16px system-ui;text-align:center}
.vid{position:relative;max-width:640px;margin:12px auto 0}.vid img,.vid canvas{width:100%;display:block;border-radius:12px;background:#000}
.vid canvas{position:absolute;left:0;top:0;background:transparent;pointer-events:none}
.card{max-width:640px;margin:12px auto;padding:14px;background:#1a222a;border-radius:16px;text-align:left}
.big{font-size:28px;font-weight:700}small{color:#9aa7b3}table{width:100%;border-collapse:collapse;font-size:14px}
td,th{padding:4px 6px;text-align:right}th:first-child,td:first-child{text-align:left}
button{font:inherit;padding:10px 12px;margin:4px 4px 4px 0;border:0;border-radius:12px;background:#2b6fb5;color:#fff}
input[type=text]{font:inherit;padding:9px;border-radius:10px;border:1px solid #3a4652;background:#0f1418;color:#e6edf3;width:60%}
.g{background:#3a4652}</style></head><body>
<div class=card><b>Control mode</b><br>
<button class=g onclick="m('udp')">UDP sender (camera off)</button><button class=g onclick="m('yellow')">Yellow square</button><button>AprilTag</button></div>
<div class=vid><img id=v alt="video"><canvas id=cv></canvas></div>
<div class=card><label><input id=mirror type=checkbox onchange="c('tagmirror '+Number(this.checked))">Mirror</label>
<label><input id=flip type=checkbox onchange="c('tagflip '+Number(this.checked))">Flip vertically</label><button onclick="c('save')">Save</button></div>
<div class=card><div class=big id=st>...</div><small id=info></small>
<table id=tb><tr><th>ID<th>dist m<th>x m<th>y m<th>z m<th>yaw<th>pitch<th>roll</table></div>
<div class=card><b>Tune</b><br><small>Tag IDs: 1 flap, 2 right, 3 left, 4 stop (change with <code>tagmap 1 2 3 4</code>).
Tag size and distance calibration make the metres accurate.</small><br>
<input type=text id=cmd placeholder="e.g. tagsize 17.3   or   calibtag 50   or   tagmap 1 2 3 4"> <button onclick="c(cmd.value)">Send</button><br>
<button class=g onclick="c('tagsize 17.27')">Tag = 17.27 cm</button>
<button class=g onclick="c('tagdecimate 4')">Faster (decimate 4)</button>
<button class=g onclick="c('tagdecimate 2')">Longer range (decimate 2)</button>
<button class=g onclick="c('save')">Save to robot</button><br><small id=out></small></div>
<script>
const $=id=>document.getElementById(id),v=$('v'),cv=$('cv'),cx=cv.getContext('2d');
// Video: a loop of independent still frames. One slow or lost request costs one frame, never the whole feed.
const im=new Image();let nf=0,last=Date.now();
im.onload=()=>{v.src=im.src;last=Date.now();setTimeout(next,80)};im.onerror=()=>setTimeout(next,400);
function next(){im.src='/capture?'+(nf++)+'_'+Date.now()}next();
function m(x){if(x=='udp'&&!confirm('Switch to UDP mode? The camera and this page turn off.'))return;c(x);if(x!='udp')waitReload(x=='tag'?'tags':'slow')}
async function waitReload(key){$('out').textContent='switching... this page reloads when the robot is ready';
 await new Promise(r=>setTimeout(r,1500));
 for(let i=0;i<40;i++){try{const t=await (await fetch('/status',{cache:'no-store'})).text();if(t.includes('"'+key+'"')){location.reload();return}}catch(e){}
  await new Promise(r=>setTimeout(r,700))}$('out').textContent='robot did not come back - check it is powered and on Wi-Fi'}
async function c(x){if(!x)return;try{$('out').textContent=await (await fetch('/cmd?c='+encodeURIComponent(x))).text()}catch(e){$('out').textContent='failed'}}
const ACT=['STOP','FLAP','TURN LEFT','TURN RIGHT'];
function draw(s){cv.width=v.clientWidth;cv.height=v.clientHeight;const k=cv.width/640;cx.clearRect(0,0,cv.width,cv.height);
 cx.lineWidth=3;cx.font='bold 16px system-ui';
 for(const t of s.tags){cx.strokeStyle='#3cff6b';cx.fillStyle='#3cff6b';cx.beginPath();
  t.c.forEach((p,i)=>i?cx.lineTo(p[0]*k,p[1]*k):cx.moveTo(p[0]*k,p[1]*k));cx.closePath();cx.stroke();
  cx.fillText('ID '+t.id+'  '+t.d.toFixed(2)+' m',t.c[0][0]*k,t.c[0][1]*k-8);}}
async function tick(){try{const s=await (await fetch('/status')).json();
 $('mirror').checked=!!s.mirror;$('flip').checked=!!s.flip;
 $('st').textContent=(s.tags.length?'TAG '+s.tags.map(t=>t.id).join(', '):'no tag')+'  →  '+ACT[s.action];
 $('info').textContent='detect '+s.ms+' ms  |  '+s.fps.toFixed(1)+' det/s  |  tag '+(s.size*100).toFixed(2)+' cm  |  fx '+s.fx.toFixed(0)+'  |  video '+(Date.now()-last<2500?'live':'reconnecting');
 $('tb').innerHTML='<tr><th>ID<th>dist m<th>x m<th>y m<th>z m<th>yaw<th>pitch<th>roll</tr>'+s.tags.map(t=>'<tr><td>'+t.id+'<td>'+t.d.toFixed(2)+'<td>'+t.x.toFixed(2)+'<td>'+t.y.toFixed(2)+'<td>'+t.z.toFixed(2)+'<td>'+t.yaw.toFixed(0)+'<td>'+t.pitch.toFixed(0)+'<td>'+t.roll.toFixed(0)).join('');
 draw(s);}catch(e){}setTimeout(tick,400)}tick();
</script></body></html>)HTML";

size_t statusJson(char *b, size_t n) {
  Tags::Info i = Tags::info();
  portENTER_CRITICAL(&cfgMux);
  TagCfg c = C;
  portEXIT_CRITICAL(&cfgMux);
  int len = snprintf(b, n, "{\"action\":%d,\"ms\":%u,\"fps\":%.1f,\"size\":%.4f,\"fx\":%.1f,\"mirror\":%u,\"flip\":%u,\"cam\":\"auto exposure\",\"tags\":[",
                     i.action, (unsigned)i.detectMs, i.fps, c.size, c.fx,(unsigned)c.hmirror,(unsigned)c.vflip);
  for (int k = 0; k < i.n && len < (int)n - 330; k++) {
    const Tags::Tag &t = i.tag[k];
    len += snprintf(b + len, n - len,
                    "%s{\"id\":%d,\"c\":[[%.0f,%.0f],[%.0f,%.0f],[%.0f,%.0f],[%.0f,%.0f]],\"d\":%.3f,\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,"
                    "\"yaw\":%.1f,\"pitch\":%.1f,\"roll\":%.1f}",
                    k ? "," : "", t.id, t.corner[0][0], t.corner[0][1], t.corner[1][0], t.corner[1][1],
                    t.corner[2][0], t.corner[2][1], t.corner[3][0], t.corner[3][1], t.dist, t.x, t.y, t.z, t.yaw, t.pitch, t.roll);
  }
  len += snprintf(b + len, n - len, "]}");
  return len;
}

void applySensor(sensor_t *s, const TagCfg &c) {
  s->set_hmirror(s, c.hmirror ? 1 : 0);
  s->set_vflip(s, c.vflip ? 1 : 0);
  s->set_brightness(s, 0);
  s->set_contrast(s, 1);                      // slightly more contrast helps
  s->set_exposure_ctrl(s, 1);                 // auto exposure on
  s->set_aec2(s, 1);                          // better auto exposure algorithm
  s->set_ae_level(s, 0);
  s->set_gain_ctrl(s, 1);
  s->set_gainceiling(s, GAINCEILING_4X);      // limits noise in dim light
  s->set_lenc(s, 1);                          // lens shading correction
}

}  // namespace

// ---------------------------------------------------------------- public API

bool Tags::begin(const TagCfg &cfg, ActionCb cb, CamServer::CmdFn cmd) {
  if (running) return true;
  portENTER_CRITICAL(&cfgMux);
  C = cfg;
  portEXIT_CRITICAL(&cfgMux);
  actionCb = cb;
  res = Info();

  if (!psramFound()) { Diag::event("tag no PSRAM"); return false; }

  // The detector makes thousands of small allocations. By default anything under 4 KB goes to the scarce internal
  // RAM, which starved the video stream (14 KB left with a viewer connected). Send nearly everything to PSRAM.
  heap_caps_malloc_extmem_enable(256);

  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_7;
  c.ledc_timer = LEDC_TIMER_3;
  c.pin_d0 = 15; c.pin_d1 = 17; c.pin_d2 = 18; c.pin_d3 = 16;
  c.pin_d4 = 14; c.pin_d5 = 12; c.pin_d6 = 11; c.pin_d7 = 48;
  c.pin_xclk = 10; c.pin_pclk = 13; c.pin_vsync = 38; c.pin_href = 47;
  c.pin_sccb_sda = 40; c.pin_sccb_scl = 39;
  c.pin_pwdn = -1; c.pin_reset = -1;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_GRAYSCALE;       // AprilTag works on grayscale
  c.frame_size = FRAMESIZE_VGA;
  c.fb_count = 1;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t e = esp_camera_init(&c);
  if (e != ESP_OK) { Diag::event("tag camera init error=0x%x",e); return false; }
  applySensor(esp_camera_sensor_get(), C);

  work = (uint8_t *)ps_malloc((size_t)W * H);
  small = (uint8_t *)ps_malloc((size_t)(W / 2) * (H / 2));
  rgb = (uint8_t *)ps_malloc((size_t)(W / 2) * (H / 2) * 3);
  resMtx = xSemaphoreCreateMutex();
  if (!work || !small || !rgb || !resMtx || !CamServer::start(PAGE, statusJson, cmd)) {
    Diag::event("tag buffer/server allocation failed heap=%u psram=%u",ESP.getFreeHeap(),ESP.getFreePsram());
    free(work); work = nullptr;
    free(small); small = nullptr;
    free(rgb); rgb = nullptr;
    if (resMtx) { vSemaphoreDelete(resMtx); resMtx = nullptr; }
    esp_camera_deinit();
    return false;
  }

  running = true;
  workBusy = false;
  capDone = true; detDone = false;
  if (xTaskCreatePinnedToCore(detectorTask, "apriltag", DETECT_STACK, nullptr, 1, &detTask, 1) != pdPASS) {
    Diag::event("tag detector task allocation failed");
    detDone = true; Tags::end(); return false;
  }
  capDone = false;
  if (xTaskCreatePinnedToCore(captureTask, "tagcam", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    Diag::event("tag capture task allocation failed");
    capDone = true; Tags::end(); return false;
  }
  LOG("tags: running (free heap %u, psram %u), video at http://<ip>/\n", ESP.getFreeHeap(), ESP.getFreePsram());
  Diag::event("tag camera started");
  return true;
}

void Tags::end() {
  if (!running) return;
  running = false;
  Diag::event("tag camera stopping");
  // The capture task notifies the detector task, so wait for the capture task to be gone first; the detector
  // notices `running == false` on its own within 200 ms.
  while (!(capDone && detDone)) vTaskDelay(pdMS_TO_TICKS(20)); // workers must finish before buffers are freed
  detTask = nullptr;
  CamServer::stop();
  esp_camera_deinit();
  free(work); work = nullptr;
  free(small); small = nullptr;
  free(rgb); rgb = nullptr;
  if (resMtx) { vSemaphoreDelete(resMtx); resMtx = nullptr; }
  LOG("tags: stopped\n");
  Diag::event("tag camera stopped");
}

bool Tags::active() { return running; }

void Tags::setParams(const TagCfg &cfg) {
  portENTER_CRITICAL(&cfgMux);
  C = cfg;
  portEXIT_CRITICAL(&cfgMux);
  if (running) { sensor_t *s = esp_camera_sensor_get(); if (s) {
    s->set_hmirror(s,C.hmirror ? 1 : 0); s->set_vflip(s,C.vflip ? 1 : 0);
  } }
}

Tags::Info Tags::info() {
  Info i;
  if (resMtx && xSemaphoreTake(resMtx, pdMS_TO_TICKS(50))) {
    i = res;
    i.ageMs = millis() - resAt;
    i.fps = detFps;
    xSemaphoreGive(resMtx);
  }
  return i;
}

// Put the tag straight on at a known distance: focal length in pixels = apparent side (px) * distance / real side.
bool Tags::calibrateFocal(TagCfg &cfg, float distM, char *msg, size_t n) {
  Info i = info();
  if (!running || i.n == 0 || i.ageMs > 1000) { snprintf(msg, n, "no fresh tag in view"); return false; }
  const Tag *best = &i.tag[0];
  for (int k = 1; k < i.n; k++) if (i.tag[k].sidePx > best->sidePx) best = &i.tag[k];
  // Mean edge length is a better "side" than sqrt(area) when the tag is slightly tilted.
  float e = 0;
  for (int k = 0; k < 4; k++) {
    int j = (k + 1) & 3;
    e += hypotf(best->corner[j][0] - best->corner[k][0], best->corner[j][1] - best->corner[k][1]);
  }
  e /= 4;
  cfg.fx = cfg.fy = e * distM / cfg.size;
  tagSanitize(cfg);
  portENTER_CRITICAL(&cfgMux);
  C = cfg;
  portEXIT_CRITICAL(&cfgMux);
  snprintf(msg, n, "ok focal length fx=fy=%.1f px (tag ID %d is %.0f px wide at %.2f m). Face the tag straight on for best results",
           cfg.fx, best->id, e, distM);
  return true;
}
