#pragma once
#include <stdint.h>
#include <math.h>

// Reverse RSSI is relayed by the Deck. A new selection invalidates old packets;
// packet age includes time spent at the beacon and in the Deck's queue.
struct ReverseHomingSample {
  uint32_t token=0, sequence=0, at=0, age=0;
  uint8_t target=0;
  float rssi=0;
  bool seen=false;
  void clear() { *this=ReverseHomingSample{}; }
  void select(uint8_t id,uint32_t session) { clear(); target=id; token=session; }
  bool update(uint32_t session,uint8_t id,uint32_t seq,float signal,uint32_t sourceAge,uint32_t now) {
    if (!token || session!=token || id!=target || !seq ||
        (seen && int32_t(seq-sequence)<=0) || !isfinite(signal) || signal < -127 || signal > 0 || sourceAge>=1500) return false;
    rssi=signal; age=sourceAge; at=now; sequence=seq; seen=true; return true;
  }
  bool reading(uint32_t now,float &signal,uint32_t &sourceAge) const {
    uint32_t elapsed=now-at;
    if (!seen || elapsed>=1500 || age>=1500-elapsed) return false;
    signal=rssi; sourceAge=age+elapsed; return true;
  }
};
