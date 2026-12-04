#pragma once

// oled_logic — pure, hardware-free math extracted from the OLED renderer:
// list windowing, marquee-scroll timing, and width-based text truncation.
// No Arduino/Adafruit includes here on purpose — this is exactly what's
// unit-testable on the native PlatformIO env (see test/test_oled_logic).

#include <stdint.h>
#include <stddef.h>

// Clamp/compute the first visible row index ("top") so `selected` stays
// within a `visibleRows`-tall window over `count` items. Mirrors TaleLight's
// original oledShowList() windowing logic (_top adjustment), generalized to
// take the geometry as parameters instead of a #define'd VISIBLE_ROWS.
int oledListWindowTop(int top, int selected, int visibleRows, int count);

// Marquee scroll pixel offset, as a PURE function of elapsed time since the
// selection last changed — unlike the original's incrementing `_scrollPx`
// static, which depended on being ticked at a particular cadence. Returns 0
// until `lingerMs` has elapsed AND the text actually overflows the view
// (textWidthPx > viewWidthPx); otherwise advances at `stepPx` per `stepMs`,
// wrapping every (textWidthPx + gapPx) pixels — one full cycle of "scroll
// the repeated copy fully past, then restart at 0", matching the original's
// wrap-at-(_scrollTextW + 24) behaviour with `gapPx` generalized from the
// hardcoded 24.
int oledScrollOffset(uint32_t elapsedSinceSelectMs, uint32_t lingerMs,
                      uint32_t stepMs, int stepPx,
                      int textWidthPx, int viewWidthPx, int gapPx);

// Caller-supplied pixel-width measurement (e.g. a GFXfont advance-width
// sum on real hardware, or a synthetic "n chars * k px" stub in tests).
typedef int (*OledMeasureFn)(const char *text, void *ctx);

// Copies `src` into `dst` (capacity `dstSize`), truncating from the right
// and appending `ellipsis` if `measure(src) > maxWidthPx` — mirrors the
// original oledDownload()'s inline truncation loop. Returns the final
// string length (excluding the NUL). Safe with dst == overlapping src? No —
// pass distinct buffers.
size_t oledTruncateToWidth(char *dst, size_t dstSize, const char *src,
                            int maxWidthPx, const char *ellipsis,
                            OledMeasureFn measure, void *ctx);

// v1.4.0: vertical layout for drawLines(). `heights[i]` is line i's height
// in pixels (its text's bounding box); writes the top y of each line into
// `tops[i]`. The spare height (screenH - sum of heights) is spread evenly
// over count + 1 slots -- above the first line, between the lines and below
// the last -- the remainder going to the gaps between lines, top first, so
// the block sits centered. Returns false when the lines don't fit
// (sum > screenH); the lines are then stacked from y = 0 with no gaps.
// count <= 0 -> true, nothing written.
bool oledStackLines(const int *heights, int count, int screenH, int *tops);
