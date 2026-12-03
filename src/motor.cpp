#include "motor.h"
#include "steering.h"
#include "motion.h"
#include <driver/gpio.h>

static const int IN1 = D0;
static const int IN2 = D1;
static const int EEP = D9;
static const int PWM_FREQ = 6000;
static const int PWM_RES  = 8;

static Tune     tune;
static bool     flapActive = false;
static uint8_t  phase = 0;      // 0 = IN1 stroke ("left"), 1 = IN2 stroke ("right")
static uint32_t phaseEnd = 0;

static void idlePins() {
  pinMode(IN1, OUTPUT); digitalWrite(IN1, LOW);
  pinMode(IN2, OUTPUT); digitalWrite(IN2, LOW);
  pinMode(EEP, OUTPUT); digitalWrite(EEP, LOW);
}

void Motor::begin() {
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)EEP);
  gpio_hold_dis((gpio_num_t)IN1);
  gpio_hold_dis((gpio_num_t)IN2);
  idlePins();
}

void Motor::setTune(const Tune &t) { tune = t; }

static void startPhase() {
  float period = 1000.0f / tune.freq;
  float split  = 0.5f;                         // fraction of the period spent on stroke 0
  float scale0 = 1.0f, scale1 = 1.0f;
  float b = steeringBias(tune.bias, tune.trim, tune.reverse) / 100.0f;

  if (tune.biasMode == 0) {
    split = constrain(0.5f - b / 2.0f, 0.05f, 0.95f);   // +bias: spend longer on stroke 1
  } else {
    if (b > 0) scale0 = 1.0f - b;              // +bias: weaken stroke 0
    if (b < 0) scale1 = 1.0f + b;              // -bias: weaken stroke 1
  }

  uint32_t dur = max(10.0f, period * (phase == 0 ? split : 1.0f - split));
  uint32_t now = millis();
  phaseEnd = (int32_t)(now - phaseEnd) > (int32_t)dur ? now + dur : phaseEnd + dur;  // no drift, resync if late

  uint32_t full = tune.strength * 255 / 100;
  if (phase == 0) {
    ledcWrite(IN2, 0);
    ledcWrite(IN1, (uint32_t)(full * scale0));
  } else {
    ledcWrite(IN1, 0);
    ledcWrite(IN2, (uint32_t)(full * scale1));
  }
}

void Motor::flapStart(const Tune &t) {
  tune = t;
  digitalWrite(EEP, HIGH);
  ledcAttach(IN1, PWM_FREQ, PWM_RES);
  ledcAttach(IN2, PWM_FREQ, PWM_RES);
  ledcWrite(IN1, 0);
  ledcWrite(IN2, 0);
  delay(2);                                    // driver wake-up time
  flapActive = true;
  phase = 0;
  phaseEnd = millis();
  startPhase();
}

void Motor::flapStop() {
  if (flapActive) {
    ledcWrite(IN1, 0);
    ledcWrite(IN2, 0);
    ledcDetach(IN1);
    ledcDetach(IN2);
    flapActive = false;
  }
  idlePins();
}

bool Motor::running() { return flapActive; }
const char *Motor::intendedMotion() {
  return motionIntent(flapActive, tune.strength, tune.freq, tune.bias);
}

void Motor::service() {
  if (!flapActive) return;
  if ((int32_t)(millis() - phaseEnd) >= 0) {
    phase ^= 1;
    startPhase();
  }
}

uint32_t Motor::msToNext() {
  if (!flapActive) return UINT32_MAX;
  int32_t d = (int32_t)(phaseEnd - millis());
  return d > 0 ? d : 0;
}

void Motor::holdForDeepSleep() {
  idlePins();
  gpio_hold_en((gpio_num_t)EEP);
  gpio_hold_en((gpio_num_t)IN1);
  gpio_hold_en((gpio_num_t)IN2);
  gpio_deep_sleep_hold_en();
}
