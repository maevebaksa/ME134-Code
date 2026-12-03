#pragma once

// Logical intent, before neutral trim/reversal. This does not measure movement.
inline const char *motionIntent(bool running, int strength, float hz, int bias) {
  if (!running || strength <= 0 || !(hz > 0)) return "stopped";
  return bias < 0 ? "left" : bias > 0 ? "right" : "forward";
}
