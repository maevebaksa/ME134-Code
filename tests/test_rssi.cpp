#include "../src/rssi_filter.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main() {
  RssiFilter f;
  for (int i=0;i<20;++i) f.update(-60,i*100);
  assert(fabsf(f.update(-20,2000)+60)<.01f); // isolated spike
  for (int i=21;i<50;++i) f.update(-45,i*100);
  assert(fabsf(f.value+45)<1); // sustained movement follows
  assert(f.update(-80,9000)==-80); // stale history resets
  RssiFilter fast;
  for (int i=0;i<20;++i) fast.update(-70,i*100);
  for (int i=20;i<=25;++i) fast.update(-60,i*100);
  assert(fabsf(fast.value+60)<1.5f); // follow a sustained 10 dB change within 0.5 s
  RssiFilter wrap;
  wrap.update(-60,UINT32_MAX-50);
  assert(isfinite(wrap.update(-61,49))); // timer wraparound
  puts("RSSI impulse, convergence, stale reset and timer wrap checks passed");
}
