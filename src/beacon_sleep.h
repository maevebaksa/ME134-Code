#pragma once
#include <stdint.h>
inline bool beaconSleepDue(uint32_t now, uint32_t bootAt, bool listening,
                           uint32_t awakeUntil, bool pending, uint32_t sleepAt) {
  if (pending) return (int32_t)(now-sleepAt) >= 0;
  if (listening) return (int32_t)(now-awakeUntil) >= 0;
  return now-bootAt >= 8000;
}
