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
