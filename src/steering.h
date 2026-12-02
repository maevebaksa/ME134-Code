#pragma once
// Trim corrects the physical tail asymmetry; reversal changes commanded turns
// without changing that neutral correction. Apply exactly once in the motor.
inline int steeringBias(int command, int trim, bool reverse) {
  int bias = trim + (reverse ? -command : command);
  return bias < -100 ? -100 : bias > 100 ? 100 : bias;
}
