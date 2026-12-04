// Host-side unit tests for src/lamp_color.cpp (3.7.29; 3.7.30: level 1 = the levels 2-3 white): pio test -e native
// Colour math on the WS2812B's own primaries (Worldsemi WS2812B datasheet:
// red 620-625 nm 390-420 mcd, green 522-525 nm 660-720 mcd, blue 465-467 nm
// 180-200 mcd; mid values, CIE 1931 spectral-locus chromaticity at the mid
// dominant wavelength). Same model as scripts/lamp_color.py.
#include <unity.h>
#include <stdio.h>
#include <math.h>
#include "lamp_color.h"
#include "constants.h"

void setUp() {}
void tearDown() {}

struct Prim { double x, y, Y; };
static const Prim kR = {0.6950, 0.3050, 405.0}, kG = {0.1020, 0.8290, 690.0}, kB = {0.1333, 0.0435, 190.0};

struct Chroma { double x, y, Y; };
static Chroma mix(uint32_t rgb) {
  const double w[3] = {((rgb >> 16) & 0xFF) / 255.0, ((rgb >> 8) & 0xFF) / 255.0, (rgb & 0xFF) / 255.0};
  const Prim *p[3] = {&kR, &kG, &kB};
  double X = 0, Y = 0, Z = 0;
  for (int i = 0; i < 3; i++) {
    const double Yi = p[i]->Y * w[i];
    X += p[i]->x / p[i]->y * Yi; Y += Yi; Z += (1 - p[i]->x - p[i]->y) / p[i]->y * Yi;
  }
  const double s = X + Y + Z;
  return {X / s, Y / s, Y};
}
static double mccamy(double x, double y) {
  const double n = (x - 0.3320) / (0.1858 - y);
  return 449 * n * n * n + 3525 * n * n + 6823.3 * n + 5520.33;
}
// Planckian locus (Kim et al. cubic spline, 1667-4000 K)
static void planck(double T, double &x, double &y) {
  x = -0.2661239e9 / (T * T * T) - 0.2343589e6 / (T * T) + 0.8776956e3 / T + 0.179910;
  if (T >= 2222) y = -0.9549476 * x * x * x - 1.37418593 * x * x + 2.09137015 * x - 0.16748867;
  else           y = -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683;
}
// signed distance from the locus in CIE 1960 uv (+ = above it: green; - = below: pink)
static double duv(double x, double y) {
  const double u = 4 * x / (-2 * x + 12 * y + 3), v = 6 * y / (-2 * x + 12 * y + 3);
  double best = 1e9, sgn = 1;
  for (double T = 1670; T <= 4000; T += 5) {
    double px, py; planck(T, px, py);
    const double pu = 4 * px / (-2 * px + 12 * py + 3), pv = 6 * py / (-2 * px + 12 * py + 3);
    const double d = sqrt((u - pu) * (u - pu) + (v - pv) * (v - pv));
    if (d < best) { best = d; sgn = v > pv ? 1 : -1; }
  }
  return best * sgn;
}
static uint8_t R(uint32_t c) { return (c >> 16) & 0xFF; }
static uint8_t G(uint32_t c) { return (c >> 8) & 0xFF; }
static uint8_t B(uint32_t c) { return c & 0xFF; }
// led_util.cpp: ledDim(c, 255 * pct / 100), per channel c * d / 255
static uint32_t dimmed(uint32_t c, uint8_t pct) { return lampScale(c, (uint8_t)(255 * pct / 100)); }

// 3.7.29's level 1: its own colour 0xFFA008 at PWM 52, truncated
static const uint32_t kL1_3729 = 0x342001;   // 52,32,1

void test_level_values() {
  TEST_ASSERT_EQUAL_HEX32(0xFFC81C, LAMP_COLOR);
  TEST_ASSERT_EQUAL_UINT8(45, LAMP_LEVEL_PWM_1);
  TEST_ASSERT_EQUAL_HEX32(0x2D2305, lampLevelColor(0));   // 255,200,28 x 45/255 rounded = 45,35,5
  TEST_ASSERT_EQUAL_HEX32(0x2D2304, lampScale(LAMP_COLOR, 45));   // truncated: blue 4 (yellower)
  TEST_ASSERT_EQUAL_HEX32(0x5C480A, lampLevelColor(1));   // 255,200,28 x 92/255 = 92,72,10 (= 3.7.29)
  TEST_ASSERT_EQUAL_HEX32(0xFFC81C, lampLevelColor(2));   // (= 3.7.29)
  TEST_ASSERT_EQUAL_HEX32(lampScale(LAMP_COLOR, LAMP_LEVEL_PWM_2), lampLevelColor(1));   // rounding changes nothing on 2-3
  TEST_ASSERT_EQUAL_HEX32(kL1_3729, lampScale(0xFFA008, 52));
  TEST_ASSERT_EQUAL_HEX32(0, lampLevelColor(-1));
  TEST_ASSERT_EQUAL_HEX32(0, lampLevelColor(3));
  // the 3.7.28 math, bit for bit, on its own colour (its level 1 PWM was 40)
  TEST_ASSERT_EQUAL_HEX32(0x282800, lampScale(0xFFFF00, 40));
  TEST_ASSERT_EQUAL_HEX32(0x5C5C00, lampScale(0xFFFF00, LAMP_LEVEL_PWM_2));
  TEST_ASSERT_EQUAL_HEX32(0x282800, lampScaleRound(0xFFFF00, 40));
  // red (the brightness-carrying channel) keeps the 3 perceptual levels exactly
  TEST_ASSERT_EQUAL_UINT8(LAMP_LEVEL_PWM_1, R(lampLevelColor(0)));
  TEST_ASSERT_EQUAL_UINT8(LAMP_LEVEL_PWM_2, R(lampLevelColor(1)));
  TEST_ASSERT_EQUAL_UINT8(LAMP_LEVEL_PWM_3, R(lampLevelColor(2)));
}

void test_levels_get_brighter() {
  const double y1 = mix(lampLevelColor(0)).Y, y2 = mix(lampLevelColor(1)).Y, y3 = mix(lampLevelColor(2)).Y;
  TEST_ASSERT_TRUE(y1 < y2 && y2 < y3);
  // vs 3.7.28 at the same level (its PWM 40/92/255 on 0xFFFF00): level 1 the
  // same (99 %), levels 2-3 88 % (the current cap: a whiter mix has fewer
  // lumens per mA)
  const uint8_t oldPwm[3] = {40, LAMP_LEVEL_PWM_2, LAMP_LEVEL_PWM_3};
  for (int i = 0; i < 3; i++) {
    const double old = mix(lampScale(0xFFFF00, oldPwm[i])).Y, now = mix(lampLevelColor(i)).Y;
    printf("level %d: luminance %.0f%% of 3.7.28\n", i + 1, 100.0 * now / old);
    TEST_ASSERT_TRUE(now <= 1.01 * old && now >= 0.85 * old);
  }
  TEST_ASSERT_TRUE(mix(lampLevelColor(0)).Y >= 0.97 * mix(lampScale(0xFFFF00, 40)).Y);
  // 3.7.30: level 1 as bright as 3.7.29's level 1, at full and at the default
  // 40 % brightness (on the strip: 18,14,2 vs 20,12,0)
  const uint8_t pcts[2] = {100, DEFAULT_BRIGHTNESS_PCT};
  for (int i = 0; i < 2; i++) {
    const double old = mix(dimmed(kL1_3729, pcts[i])).Y, now = mix(dimmed(lampLevelColor(0), pcts[i])).Y;
    printf("level 1 at %u%%: luminance %.0f%% of 3.7.29\n", pcts[i], 100.0 * now / old);
    TEST_ASSERT_TRUE(now >= 0.97 * old && now <= 1.08 * old);
  }
}

void test_current_at_level_3_not_above_3728() {
  // strip current ~ R+G+B (constant-current channels)
  TEST_ASSERT_EQUAL_UINT16(510, lampChannelSum(0xFFFF00));
  TEST_ASSERT_EQUAL_UINT16(483, lampChannelSum(lampLevelColor(2)));
  TEST_ASSERT_EQUAL_UINT16(174, lampChannelSum(lampLevelColor(1)));   // 3.7.28: 184
  TEST_ASSERT_EQUAL_UINT16(85, lampChannelSum(lampLevelColor(0)));    // 3.7.28: 80, 3.7.29: 85
  TEST_ASSERT_TRUE(lampChannelSum(lampLevelColor(2)) <= 510);
  // at the default 40 % brightness
  TEST_ASSERT_EQUAL_UINT16(204, lampChannelSum(dimmed(0xFFFF00, DEFAULT_BRIGHTNESS_PCT)));
  TEST_ASSERT_TRUE(lampChannelSum(dimmed(lampLevelColor(2), DEFAULT_BRIGHTNESS_PCT)) <= 204);
}

void test_warm_white_on_the_strip_primaries() {
  const Chroma c3 = mix(lampLevelColor(2)), c1 = mix(lampLevelColor(0)), old = mix(0xFFFF00);
  const double t3 = mccamy(c3.x, c3.y), t1 = mccamy(c1.x, c1.y);
  printf("levels 2-3: x=%.4f y=%.4f CCT %.0f K Duv %+.4f | level 1: CCT %.0f K Duv %+.4f | 3.7.28: Duv %+.4f\n",
         c3.x, c3.y, t3, duv(c3.x, c3.y), t1, duv(c1.x, c1.y), duv(old.x, old.y));
  TEST_ASSERT_TRUE(t3 >= 2700 && t3 <= 3300);
  TEST_ASSERT_TRUE(fabs(duv(c3.x, c3.y)) < 0.006);      // on the white line
  TEST_ASSERT_TRUE(fabs(t1 - t3) < 100);                 // 3.7.30: level 1 = the same white (3.7.29: ~2250 K)
  TEST_ASSERT_TRUE(fabs(duv(c1.x, c1.y)) < 0.006);
  TEST_ASSERT_TRUE(duv(old.x, old.y) > 0.02);            // 0xFFFF00: well above the line (greenish yellow)
  // the display/sRGB "warm white" values land well BELOW the line on this
  // linear strip (pinkish): why they weren't used as-is
  const Chroma s = mix(0xFFB46B);
  TEST_ASSERT_TRUE(duv(s.x, s.y) < -0.02);
}

// CIE 1960 uv distance between the colours of two strip values
static double dUv(uint32_t a, uint32_t b) {
  const Chroma ca = mix(a), cb = mix(b);
  const double ua = 4 * ca.x / (-2 * ca.x + 12 * ca.y + 3), va = 6 * ca.y / (-2 * ca.x + 12 * ca.y + 3);
  const double ub = 4 * cb.x / (-2 * cb.x + 12 * cb.y + 3), vb = 6 * cb.y / (-2 * cb.x + 12 * cb.y + 3);
  return sqrt((ua - ub) * (ua - ub) + (va - vb) * (va - vb));
}

void test_level_1_same_white_as_levels_2_3_on_the_strip() {
  TEST_ASSERT_TRUE(B(lampLevelColor(0)) * 100 <= R(lampLevelColor(0)) * 15);   // moderate blue, like 2-3
  for (int i = 1; i < 3; i++) TEST_ASSERT_TRUE(B(lampLevelColor(i)) * 100 <= R(lampLevelColor(i)) * 15);
  // at the default 40 % brightness: level 1 = exactly half of level 2 -> same chromaticity
  TEST_ASSERT_EQUAL_HEX32(0x120E02, dimmed(lampLevelColor(0), DEFAULT_BRIGHTNESS_PCT));   // 18,14,2 (3.7.29: 20,12,0)
  TEST_ASSERT_EQUAL_HEX32(0x241C04, dimmed(lampLevelColor(1), DEFAULT_BRIGHTNESS_PCT));   // 36,28,4
  TEST_ASSERT_EQUAL_HEX32(0x140C00, dimmed(kL1_3729, DEFAULT_BRIGHTNESS_PCT));
  TEST_ASSERT_EQUAL_HEX32(0x66500B, dimmed(lampLevelColor(2), DEFAULT_BRIGHTNESS_PCT));   // 102,80,11
  // after the owner's brightness (ledDim, truncating), 20-100 %: level 1 stays
  // within 0.011 uv of LAMP_COLOR (3.7.29's level 1: 0.04-0.05, no blue).
  // Below ~20 % blue rounds to 0 on level 1 -- the 8-bit floor.
  double worst = 0, worstOld = 1;
  for (int p = 20; p <= 100; p += 5) {
    const double d = dUv(dimmed(lampLevelColor(0), p), LAMP_COLOR);
    const double dOld = dUv(dimmed(kL1_3729, p), LAMP_COLOR);
    if (d > worst) worst = d;
    if (dOld < worstOld) worstOld = dOld;
    TEST_ASSERT_TRUE(B(dimmed(lampLevelColor(0), p)) >= 1);
  }
  printf("level 1 vs LAMP_COLOR at 20-100%% brightness: worst duv %.4f (3.7.29 best %.4f)\n", worst, worstOld);
  TEST_ASSERT_TRUE(worst < 0.011);
  TEST_ASSERT_TRUE(worstOld > 0.04);
  TEST_ASSERT_TRUE(dUv(dimmed(lampLevelColor(0), DEFAULT_BRIGHTNESS_PCT), dimmed(lampLevelColor(1), DEFAULT_BRIGHTNESS_PCT)) < 1e-9);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_level_values);
  RUN_TEST(test_levels_get_brighter);
  RUN_TEST(test_current_at_level_3_not_above_3728);
  RUN_TEST(test_warm_white_on_the_strip_primaries);
  RUN_TEST(test_level_1_same_white_as_levels_2_3_on_the_strip);
  return UNITY_END();
}
