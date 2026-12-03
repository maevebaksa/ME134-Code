#pragma once
#include "settings.h"
#if !defined(FLAPPER_PUBLIC_BUILD) && __has_include("secrets.h")
#include "secrets.h"
#endif

struct Net { const char *ssid, *pass, *ip, *gw, *mask; };
static constexpr int MAX_NETS = 12;
// Shared credentials, but never share a robot's static IP with a beacon.
inline int networkList(const Config &cfg, Net out[MAX_NETS], bool beacon = false) {
  int n = 0;
#ifdef KNOWN_NETWORKS
  static const Net known[] = KNOWN_NETWORKS;
  for (const auto &net : known) {
    if (n >= MAX_NETS - 1) break;
    if (net.ssid[0]) out[n++] = net;
  }
#elif defined(DEFAULT_WIFI_SSID) && defined(DEFAULT_WIFI_PASS)
  out[n++] = {DEFAULT_WIFI_SSID, DEFAULT_WIFI_PASS, nullptr, nullptr, nullptr};
#endif
  bool duplicate = false;
  for (int i = 0; i < n; ++i) duplicate |= !strcmp(out[i].ssid, cfg.ssid);
  if (cfg.ssid[0] && !duplicate)
    out[n++] = {cfg.ssid, cfg.pass, cfg.useStatic ? cfg.ip : nullptr, cfg.gw, cfg.mask};
  if (beacon) for (int i = 0; i < n; ++i) out[i].ip = out[i].gw = out[i].mask = nullptr;
  return n;
}
