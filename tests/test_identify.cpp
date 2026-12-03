#include "../src/beacon_identify.h"
#include "../src/beacon_sleep.h"
#include <assert.h>
#include <stdio.h>
int main() {
  BeaconIdentify blink;
  assert(!blink.on(0));
  blink.start(100);
  assert(blink.on(100));
  assert(!blink.on(350));
  assert(blink.on(600));
  assert(!blink.on(8100));
  assert(!blink.active);
  blink.start(UINT32_MAX-99);
  assert(blink.on(0));
  assert(!blink.on(150));
  assert(!blink.on(7900));
  blink.start(9000);
  assert(blink.on(9000));
  assert(!beaconSleepDue(7999,0,false,0,false,0));
  assert(beaconSleepDue(8000,0,false,0,false,0)); // bounded Wi-Fi reconnect attempt
  assert(!beaconSleepDue(8000,0,true,9000,false,0)); // full command window after joining
  assert(beaconSleepDue(9000,0,true,9000,false,0));
  assert(!beaconSleepDue(100,0,true,9000,true,350)); // allow sleep ACK to transmit
  assert(beaconSleepDue(350,0,true,9000,true,350));
  assert(!beaconSleepDue(UINT32_MAX-10,0,true,100,false,0));
  assert(beaconSleepDue(100,0,true,100,false,0)); // deadline across millis wrap
  puts("Identification blink timing, restart and timer wrap checks passed");
}
