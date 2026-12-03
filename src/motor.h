#pragma once
#include "settings.h"

// H-bridge: IN1=D0, IN2=D1 (PWM), EEP=D9 (HIGH = driver awake, LOW = driver asleep).
namespace Motor {
void begin();                       // release deep-sleep pin holds, driver asleep, outputs low
void setTune(const Tune &t);        // takes effect on the next stroke
void flapStart(const Tune &t);
void flapStop();                    // outputs low, PWM detached, driver asleep
bool running();
const char *intendedMotion();       // active logical command, before trim/reversal
void service();                     // call whenever msToNext() elapses (or any time)
uint32_t msToNext();                // ms until the next stroke edge, UINT32_MAX if not flapping
void holdForDeepSleep();            // latch EEP/IN1/IN2 low through deep sleep
}
