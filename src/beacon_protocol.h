#pragma once
#include <stdint.h>
#include <stddef.h>
// Experimental manufacturer payload: test company ID, protocol magic/version, ID.
// IDs 1..16. No credentials or coordinates are broadcast.
inline bool decodeBeacon(const uint8_t *p, size_t n, uint8_t &id) {
  if (n != 7 || p[0] != 0xff || p[1] != 0xff || p[2] != 'F' ||
      p[3] != 'I' || p[4] != 'S' || p[5] != 1 || p[6] < 1 || p[6] > 16) return false;
  id = p[6];
  return true;
}

// Separate fish advertisement format; never mistaken for an anchor packet.
inline bool decodeFish(const uint8_t *p, size_t n, uint8_t mac[6]) {
  if (n != 12 || p[0] != 0xff || p[1] != 0xff || p[2] != 'F' ||
      p[3] != 'S' || p[4] != 'H' || p[5] != 1) return false;
  for (unsigned i=0;i<6;++i) mac[i]=p[6+i];
  return true;
}
