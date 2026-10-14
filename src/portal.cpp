#include "portal.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>

static const char *AP_SSID = "Flapper-Setup";
static const char *AP_PASS = "flapper1234";
static const uint32_t PORTAL_TIMEOUT_MS = 5UL * 60UL * 1000UL;

static WebServer   server(80);
static DNSServer   dns;
static Config     *cfgp = nullptr;
static Portal::CmdHook hook = nullptr;
static bool        isActive = false;
static uint32_t    startedAt = 0, restartAt = 0;

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Flapper setup</title>
<style>body{font:16px system-ui;max-width:30rem;margin:1rem auto;padding:0 1rem}
label{display:block;margin:.6rem 0 .2rem;font-weight:600}input,select,button{width:100%;padding:.5rem;font-size:1rem;box-sizing:border-box}
button{margin-top:.6rem}.row{display:flex;gap:.5rem}h2{margin-top:1.6rem}small{color:#666}</style></head><body>
<h1>Flapper setup</h1>
<form method=post action=/api/save>
<h2>Wi-Fi</h2>
<label>Network</label><select id=nets onchange="ssid.value=this.value"><option>(tap Scan)</option></select>
<button type=button onclick=scan()>Scan networks</button>
<label>SSID</label><input name=ssid id=ssid>
<label>Password</label><input name=pass type=password placeholder="(leave blank to keep saved)">
<label><input type=checkbox name=static id=static style="width:auto"> Use static IP (faster, lower power)</label>
<label>IP</label><input name=ip id=ip placeholder=192.168.0.50>
<label>Gateway</label><input name=gw id=gw placeholder=192.168.0.1>
<label>Subnet mask</label><input name=mask id=mask>
<label>UDP port</label><input name=port id=port type=number>
<label>Sleep poll interval (s) <small>longer = less power, slower wake</small></label><input name=poll id=poll type=number min=1 max=3600>
<h2>Flap tuning</h2>
<label>Strength (%) <span id=sv></span></label><input name=str id=str type=range min=0 max=100 oninput="sv.textContent=this.value;c('strength '+this.value)">
<label>Frequency (Hz) <span id=fv></span></label><input name=freq id=freq type=range min=0.5 max=10 step=0.1 oninput="fv.textContent=this.value;c('freq '+this.value)">
<label>Left / right bias <span id=bv></span> <small>(-100 left .. +100 right)</small></label><input name=bias id=bias type=range min=-100 max=100 oninput="bv.textContent=this.value;c('bias '+this.value)">
<label>Bias mode</label><select name=bmode id=bmode onchange="c('mode '+(this.value=='1'?'amp':'time'))"><option value=0>Stroke time</option><option value=1>Stroke strength</option></select>
<div class=row><button type=button onclick="c('flap')">Test flap</button><button type=button onclick="c('standby')">Stop</button></div>
<small id=msg></small>
<button type=submit>Save &amp; reboot</button>
</form>
<form method=post action=/api/reset onsubmit="return confirm('Erase Wi-Fi and all settings?')"><button type=submit>Reset to defaults</button></form>
<script>
const $=id=>document.getElementById(id);
async function c(x){try{$('msg').textContent=await (await fetch('/api/cmd?c='+encodeURIComponent(x))).text()}catch(e){}}
async function scan(){$('nets').innerHTML='<option>scanning...</option>';
 const r=await (await fetch('/api/scan')).json();
 $('nets').innerHTML='<option value="">-- choose --</option>'+r.map(n=>`<option value="${n.s.replace(/"/g,'&quot;')}">${n.s} (${n.r} dBm)</option>`).join('')}
(async()=>{const s=await (await fetch('/api/state')).json();
 for(const k of ['ssid','ip','gw','mask','port','poll','str','freq','bias','bmode'])$(k).value=s[k];
 $('static').checked=s.static;$('sv').textContent=s.str;$('fv').textContent=s.freq;$('bv').textContent=s.bias;})();
</script></body></html>)HTML";

static String esc(const char *s) {
  String o;
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') o += '\\';
    if ((uint8_t)*s >= 0x20) o += *s;
  }
  return o;
}

static void sendState() {
  const Config &c = *cfgp;
  String j = "{";
  j += "\"ssid\":\"" + esc(c.ssid) + "\",";
  j += "\"static\":" + String(c.useStatic ? "true" : "false") + ",";
  j += "\"ip\":\"" + esc(c.ip) + "\",\"gw\":\"" + esc(c.gw) + "\",\"mask\":\"" + esc(c.mask) + "\",";
  j += "\"port\":" + String(c.port) + ",\"poll\":" + String(c.pollSec) + ",";
  j += "\"str\":" + String(c.tune.strength) + ",\"freq\":" + String(c.tune.freq, 1) + ",";
  j += "\"bias\":" + String(c.tune.bias) + ",\"bmode\":" + String(c.tune.biasMode) + "}";
  server.send(200, "application/json", j);
}

static void sendScan() {
  int n = WiFi.scanNetworks();
  String j = "[";
  for (int i = 0; i < n; i++) {
    if (i) j += ',';
    j += "{\"s\":\"" + esc(WiFi.SSID(i).c_str()) + "\",\"r\":" + String(WiFi.RSSI(i)) + "}";
  }
  j += "]";
  WiFi.scanDelete();
  server.send(200, "application/json", j);
}

static void handleSave() {
  Config &c = *cfgp;
  if (server.hasArg("ssid")) strlcpy(c.ssid, server.arg("ssid").c_str(), sizeof c.ssid);
  if (server.arg("pass").length()) strlcpy(c.pass, server.arg("pass").c_str(), sizeof c.pass);
  c.useStatic = server.hasArg("static");
  strlcpy(c.ip,   server.arg("ip").c_str(),   sizeof c.ip);
  strlcpy(c.gw,   server.arg("gw").c_str(),   sizeof c.gw);
  strlcpy(c.mask, server.arg("mask").c_str(), sizeof c.mask);
  // Only accept sane values; a blank/invalid field keeps what is already stored.
  long port = server.arg("port").toInt();
  if (port >= 1024 && port <= 65535) c.port = port;
  long poll = server.arg("poll").toInt();
  if (poll >= 1 && poll <= 3600) c.pollSec = poll;
  if (server.arg("str").length())   c.tune.strength = server.arg("str").toInt();
  if (server.arg("freq").length())  c.tune.freq     = server.arg("freq").toFloat();
  if (server.arg("bias").length())  c.tune.bias     = server.arg("bias").toInt();
  if (server.arg("bmode").length()) c.tune.biasMode = server.arg("bmode").toInt();
  tuneSanitize(c.tune);
  settingsSave(c);
  server.send(200, "text/html", "<meta name=viewport content=\"width=device-width\"><h2>Saved. Rebooting...</h2>");
  restartAt = millis() + 1500;
}

void Portal::begin(Config &cfg, CmdHook h) {
  cfgp = &cfg;
  hook = h;
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  dns.start(53, "*", WiFi.softAPIP());

  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", PAGE); });
  server.on("/api/state", HTTP_GET, sendState);
  server.on("/api/scan", HTTP_GET, sendScan);
  server.on("/api/save", HTTP_POST, handleSave);
  server.on("/api/reset", HTTP_POST, []() {      // wipe saved settings back to defaults
    settingsErase();
    server.send(200, "text/html", "<meta name=viewport content=\"width=device-width\"><h2>Reset. Rebooting...</h2>");
    restartAt = millis() + 1500;
  });
  server.on("/api/cmd", HTTP_GET, []() {
    server.send(200, "text/plain", hook ? hook(server.arg("c")) : String("n/a"));
  });
  server.onNotFound([]() {                       // captive-portal redirect
    server.sendHeader("Location", "http://192.168.4.1/");
    server.send(302, "text/plain", "");
  });
  server.begin();
  isActive = true;
  startedAt = millis();
  restartAt = 0;
}

bool Portal::loop() {
  dns.processNextRequest();
  server.handleClient();
  if (restartAt && (int32_t)(millis() - restartAt) >= 0) ESP.restart();
  return millis() - startedAt > PORTAL_TIMEOUT_MS;
}

bool Portal::active() { return isActive; }

void Portal::end() {
  server.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  isActive = false;
}
