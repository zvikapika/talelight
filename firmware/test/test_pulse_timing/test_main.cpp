// Host-side unit tests for src/pulse_timing.cpp (FW 3.7.37): pio test -e native
// New-tales purple: fades twice as slow as the old 1020 ms pulse, then 3 s dark.
#include <unity.h>
#include "pulse_timing.h"
#include "constants.h"

void setUp() {}
void tearDown() {}

// The pre-3.7.37 curve: common_led_util PulseEffect, triangle over periodMs.
static uint8_t oldPulse(uint32_t ms, uint32_t periodMs) {
  uint32_t e = ms % periodMs, half = periodMs / 2;
  return e < half ? (uint8_t)(e * 255 / half) : (uint8_t)(255 - (e - half) * 255 / half);
}

static void test_constants_are_twice_as_slow_plus_3s_dark() {
  const uint32_t oldPeriod = LED_PULSE_STEP_MS * (255 / LED_PULSE_SPEED);
  TEST_ASSERT_EQUAL_UINT32(1020, oldPeriod);               // 510 in + 510 out
  TEST_ASSERT_EQUAL_UINT32(2 * (oldPeriod / 2), LED_NEWMSG_RAMP_MS);   // each fade 2x
  TEST_ASSERT_EQUAL_UINT32(3000, LED_NEWMSG_DARK_MS);
  TEST_ASSERT_EQUAL_UINT32(5040, gapPulsePeriod(LED_NEWMSG_RAMP_MS, LED_NEWMSG_DARK_MS));
}

static void test_shape_over_one_cycle() {
  const uint32_t R = LED_NEWMSG_RAMP_MS, D = LED_NEWMSG_DARK_MS;
  TEST_ASSERT_EQUAL_UINT8(0, gapPulseLevel(0, R, D));           // a fresh pulse opens with the fade-in
  TEST_ASSERT_EQUAL_UINT8(127, gapPulseLevel(R / 2, R, D));
  TEST_ASSERT_EQUAL_UINT8(255, gapPulseLevel(R, R, D));         // peak
  TEST_ASSERT_EQUAL_UINT8(128, gapPulseLevel(R + R / 2, R, D));
  TEST_ASSERT_EQUAL_UINT8(1, gapPulseLevel(2 * R - 1, R, D));
  for (uint32_t t = 2 * R; t < 2 * R + D; t += 7)               // fully dark for 3 s
    TEST_ASSERT_EQUAL_UINT8(0, gapPulseLevel(t, R, D));
  TEST_ASSERT_EQUAL_UINT8(0, gapPulseLevel(2 * R + D - 1, R, D));
  TEST_ASSERT_EQUAL_UINT8(0, gapPulseLevel(2 * R + D, R, D));   // next cycle starts
  TEST_ASSERT_EQUAL_UINT8(127, gapPulseLevel(2 * R + D + R / 2, R, D));
  uint8_t prev = 0;
  for (uint32_t t = 0; t <= R; t++) { uint8_t v = gapPulseLevel(t, R, D); TEST_ASSERT_TRUE(v >= prev); prev = v; }
  for (uint32_t t = R; t < 2 * R; t++) { uint8_t v = gapPulseLevel(t, R, D); TEST_ASSERT_TRUE(v <= prev); prev = v; }
}

static void test_same_brightness_scaling_as_old_pulse() {
  // With the old half-period and no gap, the new curve IS the old PulseEffect curve.
  for (uint32_t t = 0; t < 3000; t++) TEST_ASSERT_EQUAL_UINT8(oldPulse(t, 1020), gapPulseLevel(t, 510, 0));
  // New timing = the old curve stretched 2x in time: same levels, same peak.
  for (uint32_t t = 0; t < 1020; t++) TEST_ASSERT_EQUAL_UINT8(oldPulse(t, 1020), gapPulseLevel(2 * t, 1020, 3000));
}

static void test_wraps_and_degenerate() {
  const uint32_t P = gapPulsePeriod(1020, 3000);
  TEST_ASSERT_EQUAL_UINT8(gapPulseLevel(700, 1020, 3000), gapPulseLevel(700 + 1000 * P, 1020, 3000));
  TEST_ASSERT_EQUAL_UINT8(0, gapPulseLevel(123, 0, 3000));   // no ramp: dark, no divide by zero
  TEST_ASSERT_EQUAL_UINT32(1, gapPulsePeriod(0, 0));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_constants_are_twice_as_slow_plus_3s_dark);
  RUN_TEST(test_shape_over_one_cycle);
  RUN_TEST(test_same_brightness_scaling_as_old_pulse);
  RUN_TEST(test_wraps_and_degenerate);
  return UNITY_END();
}
