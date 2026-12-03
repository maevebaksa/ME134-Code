#pragma once
#include <stdint.h>
#include "steering.h"

struct StrokePlan { uint32_t ms[2]; uint8_t duty[2]; };
inline StrokePlan planStroke(int strength, float hz, int bias, int trim, bool reverse, bool amplitude) {
  if (!(hz >= .2f)) hz = .2f;
  if (hz > 20) hz = 20;
  strength = strength < 0 ? 0 : strength > 100 ? 100 : strength;
  const uint32_t period = uint32_t(1000.f/hz + .5f);
  const int b = steeringBias(bias, trim, reverse);
  uint32_t first = period/2;
  if (!amplitude) {
    int proposed = int(period * (.5f - b/200.f));
    first = proposed < 10 ? 10 : proposed > int(period-10) ? period-10 : proposed;
  }
  const int full = strength*255/100;
  StrokePlan out = {{first,period-first},{uint8_t(full),uint8_t(full)}};
  if (amplitude && b > 0) out.duty[0] = full*(100-b)/100;
  if (amplitude && b < 0) out.duty[1] = full*(100+b)/100;
  return out;
}
