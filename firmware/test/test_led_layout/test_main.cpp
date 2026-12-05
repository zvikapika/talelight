// FW 3.7.58: strip geometry at the real LED_COUNT (13) -- pio test -e native
//
// Every positional LED pattern (silent-sync green centre blink, purple tale
// scan, orange 4-px firmware scan, percent scans, playback rainbow) derives
// from LED_COUNT through led_layout.h. These tests pin what each one looks
// like on the 13-pixel band, and that none of them addresses a pixel past
// the end.
#include <unity.h>
#include "led_layout.h"
#include "constants.h"

void setUp() {}
void tearDown() {}

static void test_led_count_is_13() {
  TEST_ASSERT_EQUAL_INT(13, LED_COUNT);
}

// Odd count: one true centre pixel, the same number of pixels on each side.
static void test_centre_is_true_centre_at_13() {
  TEST_ASSERT_EQUAL_INT(6, ledCentreIndex(13));
  TEST_ASSERT_EQUAL_INT(6, SILENT_BLINK_PIXEL);
  int left = SILENT_BLINK_PIXEL;                    // pixels 0..5
  int right = LED_COUNT - 1 - SILENT_BLINK_PIXEL;   // pixels 7..12
  TEST_ASSERT_EQUAL_INT(left, right);
  static_assert(ledCentreIndex(LED_COUNT) == SILENT_BLINK_PIXEL, "centre is compile-time");
}

// Any odd length gets a symmetric centre; even lengths keep 3.7.57's rule
// (first pixel past the midpoint, 16 -> 8).
static void test_centre_other_lengths() {
  for (int n = 1; n <= 64; n += 2) TEST_ASSERT_EQUAL_INT(n - 1 - ledCentreIndex(n), ledCentreIndex(n));
  TEST_ASSERT_EQUAL_INT(8, ledCentreIndex(16));
  TEST_ASSERT_EQUAL_INT(0, ledCentreIndex(1));
  TEST_ASSERT_EQUAL_INT(0, ledCentreIndex(0));
}

// The silent blink frame: exactly one lit pixel, the centre.
static void test_silent_blink_frame_lights_only_centre() {
  int lit = 0;
  for (int i = 0; i < LED_COUNT; i++) {
    bool on = (i == SILENT_BLINK_PIXEL);   // ledSilentSinglePixel(idx): (int)i == idx
    if (on) lit++;
  }
  TEST_ASSERT_EQUAL_INT(1, lit);
}

static int litCount(int start, int width, bool wrap) {
  int c = 0;
  for (int i = 0; i < LED_COUNT; i++) c += ledScanLit(i, start, width, LED_COUNT, wrap);
  return c;
}

// Purple tale scan (1 px, wrap): one lap = 13 steps, every pixel exactly once,
// step 13 is back at pixel 0.
static void test_purple_scan_lap_is_13_steps() {
  int seen[LED_COUNT] = {0};
  for (uint32_t step = 0; step < LED_COUNT; step++) {
    int start = ledScanStart(step, LED_COUNT);
    TEST_ASSERT_EQUAL_INT(1, litCount(start, 1, true));
    for (int i = 0; i < LED_COUNT; i++) if (ledScanLit(i, start, 1, LED_COUNT, true)) seen[i]++;
  }
  for (int i = 0; i < LED_COUNT; i++) TEST_ASSERT_EQUAL_INT(1, seen[i]);
  TEST_ASSERT_EQUAL_INT(0, ledScanStart(13, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(12, ledScanStart(12, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(1, ledScanStart(14, LED_COUNT));
}

// Orange firmware scan (4 px, wrap): always 4 lit pixels, including the steps
// where the block crosses the end (10,11,12 + 0 at step 10).
static void test_orange_scan_wraps_with_4_pixels() {
  for (uint32_t step = 0; step < 3 * LED_COUNT; step++)
    TEST_ASSERT_EQUAL_INT(4, litCount(ledScanStart(step, LED_COUNT), 4, true));
  int s = ledScanStart(10, LED_COUNT);
  TEST_ASSERT_TRUE(ledScanLit(10, s, 4, LED_COUNT, true));
  TEST_ASSERT_TRUE(ledScanLit(12, s, 4, LED_COUNT, true));
  TEST_ASSERT_TRUE(ledScanLit(0, s, 4, LED_COUNT, true));
  TEST_ASSERT_FALSE(ledScanLit(1, s, 4, LED_COUNT, true));
  TEST_ASSERT_FALSE(ledScanLit(9, s, 4, LED_COUNT, true));
}

// No pattern addresses a pixel that doesn't exist; a block wider than the
// strip lights each real pixel once.
static void test_scans_never_past_the_end() {
  TEST_ASSERT_FALSE(ledScanLit(13, 12, 4, LED_COUNT, true));
  TEST_ASSERT_FALSE(ledScanLit(-1, 0, 4, LED_COUNT, true));
  TEST_ASSERT_EQUAL_INT(1, litCount(12, 4, false));   // clipped (no wrap): only pixel 12
  TEST_ASSERT_EQUAL_INT(13, litCount(5, 20, true));
}

// Percent scans: 0 % = first pixel, 100 % = last real pixel (12), monotonic.
static void test_percent_index_at_13() {
  TEST_ASSERT_EQUAL_INT(0, ledPercentIndex(0, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(6, ledPercentIndex(50, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(12, ledPercentIndex(100, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(12, ledPercentIndex(150, LED_COUNT));
  TEST_ASSERT_EQUAL_INT(0, ledPercentIndex(-5, LED_COUNT));
  int prev = 0;
  for (int p = 0; p <= 100; p++) {
    int idx = ledPercentIndex(p, LED_COUNT);
    TEST_ASSERT_TRUE(idx >= prev && idx < LED_COUNT);
    prev = idx;
  }
}

// Rainbow: one full hue circle over 13 pixels, evenly spaced (65536/13 =
// 5041), no two pixels the same hue, the last pixel one step short of the
// first (so the band reads as a continuous ring), offset shifts all alike.
static void test_rainbow_spacing_at_13() {
  for (int i = 0; i < LED_COUNT; i++)
    TEST_ASSERT_EQUAL_UINT16((uint16_t)((uint32_t)i * 65536 / 13), ledRainbowHue(i, LED_COUNT, 0));
  for (int i = 1; i < LED_COUNT; i++) {
    uint16_t d = (uint16_t)(ledRainbowHue(i, LED_COUNT, 0) - ledRainbowHue(i - 1, LED_COUNT, 0));
    TEST_ASSERT_UINT16_WITHIN(1, 5041, d);
  }
  uint16_t wrapGap = (uint16_t)(ledRainbowHue(0, LED_COUNT, 0) - ledRainbowHue(12, LED_COUNT, 0));
  TEST_ASSERT_UINT16_WITHIN(1, 5041, wrapGap);
  TEST_ASSERT_EQUAL_UINT16((uint16_t)(ledRainbowHue(3, LED_COUNT, 0) + 1000), ledRainbowHue(3, LED_COUNT, 1000));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_led_count_is_13);
  RUN_TEST(test_centre_is_true_centre_at_13);
  RUN_TEST(test_centre_other_lengths);
  RUN_TEST(test_silent_blink_frame_lights_only_centre);
  RUN_TEST(test_purple_scan_lap_is_13_steps);
  RUN_TEST(test_orange_scan_wraps_with_4_pixels);
  RUN_TEST(test_scans_never_past_the_end);
  RUN_TEST(test_percent_index_at_13);
  RUN_TEST(test_rainbow_spacing_at_13);
  return UNITY_END();
}
