#include "oled_logic.h"
#include <string.h>

int oledListWindowTop(int top, int selected, int visibleRows, int count) {
  if (count <= 0 || visibleRows <= 0) return 0;
  if (selected < 0) selected = 0;
  if (selected >= count) selected = count - 1;

  if (selected < top) top = selected;
  if (selected >= top + visibleRows) top = selected - visibleRows + 1;
  if (top < 0) top = 0;

  int maxTop = count - visibleRows;
  if (maxTop < 0) maxTop = 0;
  if (top > maxTop) top = maxTop;
  return top;
}

int oledScrollOffset(uint32_t elapsedSinceSelectMs, uint32_t lingerMs,
                      uint32_t stepMs, int stepPx,
                      int textWidthPx, int viewWidthPx, int gapPx) {
  if (textWidthPx <= viewWidthPx) return 0;          // fits — never scrolls
  if (elapsedSinceSelectMs <= lingerMs) return 0;    // still lingering
  if (stepMs == 0 || stepPx == 0) return 0;

  uint32_t scrollElapsed = elapsedSinceSelectMs - lingerMs;
  uint32_t steps         = scrollElapsed / stepMs;
  uint32_t totalPx       = steps * (uint32_t)stepPx;

  int wrapAt = textWidthPx + gapPx;
  if (wrapAt <= 0) return 0;
  return (int)(totalPx % (uint32_t)wrapAt);
}

size_t oledTruncateToWidth(char *dst, size_t dstSize, const char *src,
                            int maxWidthPx, const char *ellipsis,
                            OledMeasureFn measure, void *ctx) {
  if (!dst || dstSize == 0 || !src) return 0;

  // v1.6.0: UTF-8 aware -- the copy and every shortening step cut at a
  // character boundary (a continuation byte 10xxxxxx never ends the string).
  size_t n = strlen(src);
  if (n >= dstSize) {
    n = dstSize - 1;
    while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;
  }
  memcpy(dst, src, n);
  dst[n] = '\0';

  if (measure(dst, ctx) <= maxWidthPx) return n;

  int    dotsW = ellipsis ? measure(ellipsis, ctx) : 0;
  size_t len   = n;
  while (len > 0 && measure(dst, ctx) + dotsW > maxWidthPx) {
    do { len--; } while (len > 0 && ((uint8_t)dst[len] & 0xC0) == 0x80);
    dst[len] = '\0';
  }

  if (ellipsis) {
    size_t ellipsisLen = strlen(ellipsis);
    if (len + ellipsisLen < dstSize) {
      memcpy(dst + len, ellipsis, ellipsisLen + 1);
      len += ellipsisLen;
    }
  }
  return len;
}

bool oledStackLines(const int *heights, int count, int screenH, int *tops) {
  if (count <= 0 || !heights || !tops) return true;
  int total = 0;
  for (int i = 0; i < count; i++) total += heights[i] > 0 ? heights[i] : 0;
  const int spare = screenH - total;
  if (spare < 0) {
    int y = 0;
    for (int i = 0; i < count; i++) { tops[i] = y; y += heights[i] > 0 ? heights[i] : 0; }
    return false;
  }
  const int slots = count + 1;
  const int base  = spare / slots;
  int rem         = spare % slots;
  const int inner = count - 1;             // gaps between lines get the remainder first
  int innerExtra  = rem < inner ? rem : inner;
  rem -= innerExtra;
  int y = base + (rem > 0 ? 1 : 0);        // what is left after the inner gaps: top margin
  for (int i = 0; i < count; i++) {
    tops[i] = y;
    y += heights[i] > 0 ? heights[i] : 0;
    if (i < inner) {
      y += base;
      if (innerExtra > 0) { y++; innerExtra--; }
    }
  }
  return true;
}
