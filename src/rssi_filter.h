#pragma once
#include <stdint.h>
#include <math.h>

// Five-packet median rejects impulses; time-based EMA behaves consistently
// when Wi-Fi coexistence changes the BLE packet rate. Reset after signal loss.
struct RssiFilter {
  float samples[5] = {}, value = 0;
  uint32_t at = 0;
  unsigned count = 0, next = 0;
  float update(float raw, uint32_t now) {
    if (!count || now - at >= 3000) {
      count = next = 0;
      value = raw;
    }
    samples[next] = raw;
    next = (next + 1) % 5;
    if (count < 5) ++count;
    float sorted[5];
    for (unsigned i = 0; i < count; ++i) {
      sorted[i] = samples[i];
      for (unsigned j = i; j && sorted[j] < sorted[j-1]; --j) {
        float t = sorted[j]; sorted[j] = sorted[j-1]; sorted[j-1] = t;
      }
    }
    float median = count % 2 ? sorted[count/2] : (sorted[count/2-1]+sorted[count/2])*.5f;
    float alpha = 1.f - expf(-float(now-at)/600.f);
    value += alpha * (median - value);
    at = now;
    return value;
  }
};
