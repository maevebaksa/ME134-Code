#include "../src/steering.h"
#include "../src/stroke.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
int main() {
  for (float hz : {.2f,2.5f,20.f}) for (int bias=-100;bias<=100;bias++) {
    auto a=planStroke(50,hz,bias,0,false,false);
    auto b=planStroke(50,hz,bias,0,true,false);
    assert(a.ms[0]>=10 && a.ms[1]>=10);
    assert(a.ms[0]+a.ms[1]==uint32_t(1000.f/hz+.5f));
    assert(abs(int(a.ms[0])-int(b.ms[1]))<=1);
    auto c=planStroke(100,hz,bias,0,false,true);
    assert(c.duty[0]<=255 && c.duty[1]<=255);
    if (bias>0) assert(c.duty[0]<c.duty[1]);
    if (bias<0) assert(c.duty[0]>c.duty[1]);
  }
  assert(steeringBias(0, 12, false) == 12);
  assert(steeringBias(0, 12, true) == 12); // reversing turns preserves neutral trim
  assert(steeringBias(-60, 12, false) == -48);
  assert(steeringBias(-60, 12, true) == 72);
  assert(steeringBias(60, 12, true) == -48);
  assert(steeringBias(100, 50, false) == 100);
  assert(steeringBias(100, -50, true) == -100);
  for (int command=-100; command<=100; ++command) {
    assert(steeringBias(command, 0, false) == command);
    for (int trim=-50; trim<=50; ++trim)
      for (bool reverse : {false, true}) {
        int effective = steeringBias(command, trim, reverse);
        assert(effective >= -100 && effective <= 100);
      }
  }
  puts("Neutral trim, reversed turns, saturation and legacy defaults passed");
}
