#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

// Finds a yellow SQUARE in a 160 x 120 RGB565 image. Header-only and free of hardware dependencies.
//
//  1. Gray-world white balance, estimated from the scene's own neutral (low saturation) pixels, so a blue or
//     warm tint from the lens / acrylic / lighting does not move yellow out of the detection window.
//  2. Yellow pixels (hue 28..78 degrees, enough saturation and brightness) -> 3x3 majority filter against speckle.
//  3. Connected blobs. For each blob big enough, the smallest enclosing rectangle over 18 orientations gives
//        fill   = blob area / rectangle area     (square ~1.0, circle 0.78, triangle 0.5)
//        aspect = short side / long side         (square 1.0)
//     A blob is a square if fill >= 0.82 and aspect >= 0.55. A blob covering >= 20 % of the view may be a square
//     that is cropped by the frame edges, so only its fill is checked.
//  4. The largest square blob wins; its area is the distance cue.
namespace SquareFind {

constexpr int W = 160, H = 120, N = W * H;

struct Buffers {
  uint8_t *mask;      // N bytes
  uint8_t *tmp;       // N bytes
  uint16_t *queue;    // N entries
};

struct Result {
  bool found = false;
  int area = 0;                    // pixels in the square blob
  float areaPct = 0;               // % of the view
  float yellowPct = 0;             // % of the view that is yellow at all (square or not)
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  float fill = 0, aspect = 0;
};

inline void hsv(float r, float g, float b, float &h, float &s, float &v) {
  float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
  float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
  float d = mx - mn;
  v = mx / 255.0f;
  s = mx > 0 ? d / mx : 0;
  if (d < 1) { h = 0; return; }
  if (mx == r)      h = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
  else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
  else              h = 60.0f * ((r - g) / d + 4.0f);
}

inline void unpack(const uint8_t *p, int i, int &r, int &g, int &b) {
  uint8_t hi = p[2 * i], lo = p[2 * i + 1];
  r = hi & 0xF8;
  g = ((hi & 0x07) << 5) | ((lo & 0xE0) >> 3);
  b = (lo & 0x1F) << 3;
}

inline Result find(const uint8_t *rgb565, const Buffers &B, float minPct,
                   float hueMin=28, float hueMax=78, float saturation=.35f, float value=.25f) {
  Result res;

  // 1. gray-world gains from neutral pixels
  long sr = 0, sg = 0, sb = 0, cnt = 0;
  for (int i = 0; i < N; i++) {
    int r, g, b;
    unpack(rgb565, i, r, g, b);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (mx >= 40 && mx <= 240 && (mx - mn) * 100 < mx * 35) { sr += r; sg += g; sb += b; cnt++; }
  }
  float gR = 1, gG = 1, gB = 1;
  if (cnt * 20 >= N) {                                   // at least 5 % neutral pixels
    float aR = (float)sr / cnt, aG = (float)sg / cnt, aB = (float)sb / cnt;
    float m = (aR + aG + aB) / 3.0f;
    auto cl = [](float x) { return x < 0.5f ? 0.5f : x > 2.0f ? 2.0f : x; };
    gR = cl(m / aR); gG = cl(m / aG); gB = cl(m / aB);
  }

  // 2. yellow mask
  int yellow = 0;
  for (int i = 0; i < N; i++) {
    int r, g, b;
    unpack(rgb565, i, r, g, b);
    float rr = r * gR, gg = g * gG, bb = b * gB;
    if (rr > 255) rr = 255;
    if (gg > 255) gg = 255;
    if (bb > 255) bb = 255;
    float h, s, v;
    hsv(rr, gg, bb, h, s, v);
    B.tmp[i] = (s >= saturation && v >= value && h >= hueMin && h <= hueMax) ? 1 : 0;
  }
  // 3x3 majority filter: a pixel stays yellow only if at least 5 of its 9 neighbourhood are
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      int c = 0;
      for (int dy = -1; dy <= 1; dy++) {
        int yy = y + dy;
        if (yy < 0 || yy >= H) continue;
        for (int dx = -1; dx <= 1; dx++) {
          int xx = x + dx;
          if (xx < 0 || xx >= W) continue;
          c += B.tmp[yy * W + xx];
        }
      }
      B.mask[y * W + x] = c >= 5 ? 1 : 0;
      yellow += c >= 5;
    }
  }
  res.yellowPct = yellow * 100.0f / N;

  // 3. blobs
  int minPx = (int)(minPct * N / 100.0f);
  if (minPx < 12) minPx = 12;
  constexpr int ANGLES = 18;  // 5-degree steps: squares between the old 15-degree bins were rejected
  float cs[ANGLES], sn[ANGLES];
  for (int k = 0; k < ANGLES; k++) { cs[k] = cosf(k * 5 * 3.14159265f / 180.0f); sn[k] = sinf(k * 5 * 3.14159265f / 180.0f); }

  int bestN = 0;
  for (int seed = 0; seed < N; seed++) {
    if (B.mask[seed] != 1) continue;
    int head = 0, tail = 0;
    B.queue[tail++] = (uint16_t)seed;
    B.mask[seed] = 2;
    while (head < tail) {
      int p = B.queue[head++];
      int x = p % W, y = p / W;
      if (x > 0     && B.mask[p - 1] == 1) { B.mask[p - 1] = 2; B.queue[tail++] = (uint16_t)(p - 1); }
      if (x < W - 1 && B.mask[p + 1] == 1) { B.mask[p + 1] = 2; B.queue[tail++] = (uint16_t)(p + 1); }
      if (y > 0     && B.mask[p - W] == 1) { B.mask[p - W] = 2; B.queue[tail++] = (uint16_t)(p - W); }
      if (y < H - 1 && B.mask[p + W] == 1) { B.mask[p + W] = 2; B.queue[tail++] = (uint16_t)(p + W); }
    }
    int n = tail;
    if (n < minPx || n <= bestN) continue;

    // smallest enclosing rectangle over a few orientations
    float bestRect = 1e9f, bw = 1, bh = 1;
    int x0 = W, y0 = H, x1 = 0, y1 = 0;
    for (int k = 0; k < ANGLES; k++) {
      float umin = 1e9f, umax = -1e9f, vmin = 1e9f, vmax = -1e9f;
      for (int i = 0; i < n; i++) {
        int p = B.queue[i];
        float x = (float)(p % W), y = (float)(p / W);
        float u = x * cs[k] + y * sn[k], v = -x * sn[k] + y * cs[k];
        if (u < umin) umin = u;
        if (u > umax) umax = u;
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
        if (k == 0) {
          int xi = (int)x, yi = (int)y;
          if (xi < x0) x0 = xi;
          if (xi > x1) x1 = xi;
          if (yi < y0) y0 = yi;
          if (yi > y1) y1 = yi;
        }
      }
      float w = umax - umin + 1, h = vmax - vmin + 1;
      if (w * h < bestRect) { bestRect = w * h; bw = w; bh = h; }
    }
    float fill = n / bestRect;
    float aspect = (bw < bh ? bw : bh) / (bw < bh ? bh : bw);
    bool big = n * 5 >= N;                                  // >= 20 % of the view: may be cropped by the frame
    if (fill >= 0.82f && (aspect >= 0.55f || big)) {
      bestN = n;
      res.found = true;
      res.area = n;
      res.areaPct = n * 100.0f / N;
      res.x0 = x0; res.y0 = y0; res.x1 = x1; res.y1 = y1;
      res.fill = fill; res.aspect = aspect;
    }
  }
  return res;
}

}  // namespace SquareFind
