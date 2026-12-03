#include "../src/beacon_protocol.h"
#include <assert.h>
#include <string.h>
int main() {
  uint8_t payload[]={255,255,'F','S','H',1,1,2,3,4,5,6}, mac[6], id;
  assert(decodeFish(payload,sizeof payload,mac));
  assert(memcmp(mac,payload+6,6)==0);
  assert(!decodeBeacon(payload,sizeof payload,id));
  for (size_t n=0;n<sizeof payload;++n) assert(!decodeFish(payload,n,mac));
  payload[5]=2; assert(!decodeFish(payload,sizeof payload,mac));
  const uint8_t anchor[]={255,255,'F','I','S',1,2};
  assert(decodeBeacon(anchor,sizeof anchor,id)); assert(id==2);
  assert(!decodeFish(anchor,sizeof anchor,mac));
}
