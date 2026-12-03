#include "../src/reverse_homing.h"
#include <assert.h>
int main() {
  ReverseHomingSample sample; float rssi; uint32_t age;
  assert(!sample.reading(0,rssi,age));
  sample.select(4,123);
  assert(!sample.update(122,4,1,-65,0,100));
  assert(!sample.update(123,3,1,-65,0,100));
  assert(!sample.update(123,4,1,NAN,0,100));
  assert(!sample.update(123,4,1,-65,1500,100));
  assert(sample.update(123,4,1,-65,200,100));
  assert(sample.reading(1399,rssi,age) && age==1499 && rssi==-65);
  assert(!sample.reading(1400,rssi,age)); // source age counts against the lease
  assert(!sample.update(123,4,1,-65,0,1400)); // duplicate cannot renew
  assert(sample.update(123,4,2,-60,0,1400));
  sample.select(5,456);
  assert(!sample.update(123,4,3,-60,0,1401));
  assert(!sample.reading(1401,rssi,age));
  assert(sample.update(456,5,1,-60,0,UINT32_MAX-100));
  assert(sample.reading(100,rssi,age) && age==201);
  sample.clear(); assert(!sample.update(456,5,2,-60,0,101));
}
