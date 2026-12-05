// FW 3.7.58: pure strip geometry (see led_layout.h). Built for the device and
// for [env:native] (test/test_led_layout).
#include "led_layout.h"

int ledPercentIndex(int percent, int n) {
  if (n <= 0) return 0;
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  int idx = (percent * n) / 100;
  if (idx >= n) idx = n - 1;
  return idx;
}

bool ledScanLit(int i, int start, int width, int n, bool wrap) {
  if (n <= 0 || i < 0 || i >= n || width <= 0) return false;
  if (!wrap) return i >= start && i < start + width;
  if (width >= n) return true;
  int s = start % n;
  if (s < 0) s += n;
  int d = i - s;
  if (d < 0) d += n;
  return d < width;
}

int ledScanStart(uint32_t step, int n) {
  return n > 0 ? (int)(step % (uint32_t)n) : 0;
}

uint16_t ledRainbowHue(int i, int n, uint16_t offset) {
  return (uint16_t)(offset + (uint16_t)((uint32_t)i * 65536 / (n > 0 ? n : 1)));
}
