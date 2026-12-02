#include "../src/steering.h"
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
int main() {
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
