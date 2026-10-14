#pragma once
#include "settings.h"

// Captive Wi-Fi setup portal: AP "Flapper-Setup" (password below), page at http://192.168.4.1
// Lets you pick the Wi-Fi network, static IP, UDP port, poll interval and flap tuning,
// and has live Flap/Stop/bias buttons to test tuning before saving.
namespace Portal {
typedef String (*CmdHook)(const String &cmd);

void begin(Config &cfg, CmdHook hook);
bool loop();            // services DNS + HTTP; returns true when the portal timed out
bool active();
void end();
}
