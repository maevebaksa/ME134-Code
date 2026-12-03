#include "../src/squarefind.h"
#include "../src/beacon_protocol.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

using namespace SquareFind;
void pixel(std::vector<uint8_t> &image, int i, int r, int g, int b) {
  uint16_t word = ((r & 248) << 8) | ((g & 252) << 3) | (b >> 3);
  image[2*i] = word >> 8; image[2*i+1] = word & 255;
}
int main() {
  std::vector<uint8_t> image(N*2), mask(N), tmp(N);
  std::vector<uint16_t> queue(N);
  Buffers buffers{mask.data(), tmp.data(), queue.data()};
  for (int angle = 0; angle < 90; angle += 2) {
    float a = angle * 3.14159265f / 180;
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
      float u = (x-80)*cosf(a) + (y-60)*sinf(a), v = -(x-80)*sinf(a) + (y-60)*cosf(a);
      bool inside = fabsf(u)<20 && fabsf(v)<20;
      pixel(image, y*W+x, inside?235:200, inside?215:200, inside?40:200);
    }
    auto result = find(image.data(), buffers, .5f);
    if (!result.found) { fprintf(stderr,"Missed rotation %d\n",angle); return 1; }
  }
  for (int shape = 0; shape < 4; ++shape) {
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
      int dx=x-80, dy=y-60;
      bool in = shape==0 ? dx*dx+dy*dy<24*24 : shape==1 ? abs(dx)<40&&abs(dy)<5 : shape==2 ? abs(dx)<20&&abs(dy)<20 : (x*7+y*13)%23==0;
      pixel(image,y*W+x,in?235:200,in?(shape==2?30:215):200,in?40:200);
    }
    assert(!find(image.data(),buffers,.5f).found);
  }
  uint8_t payload[] = {255,255,'F','I','S',1,16}; uint8_t id=0;
  for (int y=0;y<H;y++) for (int x=0;x<W;x++) {
    bool in=abs(x-80)<20&&abs(y-60)<20;
    pixel(image,y*W+x,in?235:200,in?215:200,in?40:200);
  }
  assert(find(image.data(),buffers,.5f).found);
  assert(!find(image.data(),buffers,.5f,100,150).found);
  assert(find(image.data(),buffers,.5f,20,90,.2f,.2f).found);
  assert(decodeBeacon(payload,7,id) && id==16);
  assert(!decodeBeacon(payload,6,id)); payload[6]=0; assert(!decodeBeacon(payload,7,id));
  puts("45 square rotations, circle/bar/red/noise rejection, beacon payload validation passed");
}
