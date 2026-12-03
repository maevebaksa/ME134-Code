#include "../src/motion.h"
#include <cassert>
#include <cstring>
#include <cstdio>

int main() {
  assert(!strcmp(motionIntent(false, 45, 2.5f, -65), "stopped"));
  assert(!strcmp(motionIntent(true, 0, 2.5f, 65), "stopped"));
  assert(!strcmp(motionIntent(true, 45, 0, 0), "stopped"));
  assert(!strcmp(motionIntent(true, 45, 2.5f, 0), "forward"));
  assert(!strcmp(motionIntent(true, 45, 2.5f, -65), "left"));
  assert(!strcmp(motionIntent(true, 45, 2.5f, 65), "right"));
  puts("Active motor intent and stopped/zero-output cases passed");
}
