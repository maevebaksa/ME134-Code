// Copy this file to secrets.h (git-ignored) and fill in your networks.
// The robot scans, then connects to the first of these (top = highest priority) that is in range.
// A network saved through the setup portal is tried last.
// Format: {SSID, password, static IP, gateway, mask}  -  use nullptr for the last three to get DHCP.
#pragma once
#define KNOWN_NETWORKS { \
  {"HomeOrClassNetwork", "password",  "192.168.0.110", "192.168.0.1", "255.255.255.0"}, \
  {"PhoneHotspot",       "password2", nullptr,         nullptr,       nullptr}, \
}
