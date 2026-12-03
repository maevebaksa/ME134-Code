#pragma once
#include <stdint.h>
#include <math.h>

// Three-packet median rejects impulses; time-based EMA behaves consistently
// when Wi-Fi coexistence changes the BLE packet rate. Reset after signal loss.
struct RssiFilter {
  float samples[3] = {}, value = 0;
  uint32_t at = 0;
  unsigned count = 0, next = 0;
  float update(float raw, uint32_t now) {
    if (!count || now - at >= 3000) {
      count = next = 0;
      value = raw;
    }
    samples[next] = raw;
    next = (next + 1) % 3;
    if (count < 3) ++count;
    float sorted[3];
    for (unsigned i = 0; i < count; ++i) {
      sorted[i] = samples[i];
      for (unsigned j = i; j && sorted[j] < sorted[j-1]; --j) {
        float t = sorted[j]; sorted[j] = sorted[j-1]; sorted[j-1] = t;
      }
    }
    float median = count % 2 ? sorted[count/2] : (sorted[count/2-1]+sorted[count/2])*.5f;
    float alpha = 1.f - expf(-float(now-at)/250.f);
    value += alpha * (median - value);
    at = now;
    return value;
  }
};
