// Host tests for the pure logic: pio test -e native
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "hwtest_logic.h"

using namespace hwt;

void setUp() {}
void tearDown() {}

static void test_tokenize_basic() {
  char t[kMaxTokens][kTokLen];
  int n = tokenize("  tone_l   extra\r\n", t, kMaxTokens);
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_EQUAL_STRING("tone_l", t[0]);
  TEST_ASSERT_EQUAL_STRING("extra", t[1]);
  TEST_ASSERT_EQUAL(0, tokenize("   ", t, kMaxTokens));
  TEST_ASSERT_EQUAL(0, tokenize(nullptr, t, kMaxTokens));
}

static void test_tokenize_quotes_and_limits() {
  char t[kMaxTokens][kTokLen];
  int n = tokenize("wifi \"My Home Net\" p@ss \"a\\\"b\"", t, kMaxTokens);
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL_STRING("My Home Net", t[1]);
  TEST_ASSERT_EQUAL_STRING("p@ss", t[2]);
  TEST_ASSERT_EQUAL_STRING("a\"b", t[3]);
  n = tokenize("a b c d e f g h", t, 3);
  TEST_ASSERT_EQUAL(3, n);
  char longTok[200];
  memset(longTok, 'x', sizeof longTok - 1);
  longTok[sizeof longTok - 1] = 0;
  n = tokenize(longTok, t, kMaxTokens);
  TEST_ASSERT_EQUAL(1, n);
  TEST_ASSERT_EQUAL(kTokLen - 1, (int)strlen(t[0]));
}

static void test_mask_secrets() {
  char o[96];
  TEST_ASSERT_EQUAL_STRING("wifi MyNet ****", maskSecrets("wifi MyNet hunter2", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("wifi \"My Net\" ****", maskSecrets("  wifi \"My Net\" hunter 2", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("wifi OpenNet", maskSecrets("wifi OpenNet", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("wifi", maskSecrets("wifi", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("WIFI x ****", maskSecrets("WIFI x y", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("wifiscan abc", maskSecrets("wifiscan abc", o, sizeof o));
  TEST_ASSERT_EQUAL_STRING("tone_l", maskSecrets("tone_l", o, sizeof o));
  TEST_ASSERT_NULL(strstr(maskSecrets("wifi a secretpw", o, sizeof o), "secretpw"));
}

static void test_answers_and_ints() {
  TEST_ASSERT_EQUAL(ANS_YES, parseAnswer("y"));
  TEST_ASSERT_EQUAL(ANS_YES, parseAnswer(" YES \r"));
  TEST_ASSERT_EQUAL(ANS_NO, parseAnswer("n"));
  TEST_ASSERT_EQUAL(ANS_NO, parseAnswer("No"));
  TEST_ASSERT_EQUAL(ANS_SKIP, parseAnswer(""));
  TEST_ASSERT_EQUAL(ANS_SKIP, parseAnswer("  \r"));
  TEST_ASSERT_EQUAL(ANS_INVALID, parseAnswer("maybe"));
  long v = 0;
  TEST_ASSERT_TRUE(parseInt(" 16 ", &v));
  TEST_ASSERT_EQUAL(16, v);
  TEST_ASSERT_TRUE(parseInt("-3", &v));
  TEST_ASSERT_EQUAL(-3, v);
  TEST_ASSERT_FALSE(parseInt("12a", &v));
  TEST_ASSERT_FALSE(parseInt("", &v));
}

static void test_encoder_eval() {
  TEST_ASSERT_EQUAL(ST_PASS, evalEncoder(20, -20, 5, 4).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalEncoder(-20, 20, 5, 4).status);   // swapped A/B
  TEST_ASSERT_EQUAL(ST_FAIL, evalEncoder(0, 0, 5, 4).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalEncoder(20, 0, 5, 4).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalEncoder(20, 20, 5, 4).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalEncoder(12, -20, 5, 4).status);   // 3 detents, expected 5
  TEST_ASSERT_EQUAL(ST_WARN, evalEncoder(19, -20, 5, 4).status);   // rounds to 5, partial
  TEST_ASSERT_EQUAL(ST_PASS, evalEncoder(8, -12, 0, 4).status);    // 0 = any count
}

static void test_touch_eval() {
  TEST_ASSERT_EQUAL(ST_PASS, evalTouch(1000, 3, 600, 10).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalTouch(1000, 3, 950, 10).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalTouch(1000, 50, 700, 10).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalTouch(0, 0, 0, 10).status);
}

static void test_battery_eval() {
  TEST_ASSERT_EQUAL(ST_FAIL, evalBattery(0).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalBattery(2900).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalBattery(3200).status);
  TEST_ASSERT_EQUAL(ST_PASS, evalBattery(3300).status);
  TEST_ASSERT_EQUAL(ST_PASS, evalBattery(4250).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalBattery(4300).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalBattery(4350).status);
  // 1.2.0: no cell (USB charger output only) is SKIP "no cell", not FAIL.
  Verdict nc = evalBattery(4756);
  TEST_ASSERT_EQUAL(ST_SKIP, nc.status);
  TEST_ASSERT_NOT_NULL(strstr(nc.text, "no cell"));
  TEST_ASSERT_EQUAL(ST_SKIP, evalBattery(4351).status);
  TEST_ASSERT_EQUAL(ST_SKIP, evalBattery(5300).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalBattery(5301).status);
}

static void test_no_cell_guard() {
  TEST_ASSERT_FALSE(cellMissing(0));       // no reading: not "no cell" (the battery test FAILs it)
  TEST_ASSERT_FALSE(cellMissing(3700));
  TEST_ASSERT_FALSE(cellMissing(4200));    // full cell on the charger
  TEST_ASSERT_FALSE(cellMissing(4350));
  TEST_ASSERT_TRUE(cellMissing(4351));
  TEST_ASSERT_TRUE(cellMissing(4756));     // the v4.2 bench board, USB only
}

static void test_xtal_math() {
  TEST_ASSERT_EQUAL_UINT32(32768, slowClockHz(16000000));
  TEST_ASSERT_EQUAL(0, xtalPpm(16000000));
  // 20 ppm fast: period shorter -> cal smaller.
  uint32_t cal20 = (uint32_t)(16000000.0 / 1.000020 + 0.5);
  TEST_ASSERT_INT_WITHIN(1, 20, xtalPpm(cal20));
  TEST_ASSERT_EQUAL(ST_PASS, evalXtal(true, 900, cal20, 100).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalXtal(false, -1, 0, 100).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalXtal(true, 900, 0, 100).status);
  uint32_t calFar = (uint32_t)(16000000.0 / 1.0005);   // +500 ppm
  TEST_ASSERT_EQUAL(ST_WARN, evalXtal(true, 900, calFar, 100).status);
  TEST_ASSERT_EQUAL(0u, slowClockHz(0));
}

static void test_sweep() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 100.0f, sweepFreq(100, 8000, 0, 4));
  TEST_ASSERT_FLOAT_WITHIN(1.0f, 8000.0f, sweepFreq(100, 8000, 4, 4));
  TEST_ASSERT_FLOAT_WITHIN(1.0f, 894.4f, sweepFreq(100, 8000, 2, 4));   // geometric mean
  TEST_ASSERT_FLOAT_WITHIN(1.0f, 8000.0f, sweepFreq(100, 8000, 9, 4));  // clamped
}

static void test_debouncer() {
  Debouncer d;
  d.begin(true, 30, false, 0);
  TEST_ASSERT_FALSE(d.stable);
  TEST_ASSERT_EQUAL(0, d.update(true, 10));    // edge, starts timer
  TEST_ASSERT_EQUAL(0, d.update(true, 30));    // 20 ms: not yet
  TEST_ASSERT_EQUAL(1, d.update(true, 41));    // 31 ms: press
  TEST_ASSERT_EQUAL(0, d.update(false, 50));   // bounce
  TEST_ASSERT_EQUAL(0, d.update(true, 55));
  TEST_ASSERT_EQUAL(0, d.update(true, 100));   // still pressed
  TEST_ASSERT_EQUAL(0, d.update(false, 200));
  TEST_ASSERT_EQUAL(-1, d.update(false, 231));
  TEST_ASSERT_EQUAL_UINT32(1, d.presses);
  TEST_ASSERT_EQUAL_UINT32(1, d.releases);
  // Active-low button idle HIGH.
  d.begin(false, 25, true, 0);
  TEST_ASSERT_FALSE(d.stable);
  d.update(false, 5);
  TEST_ASSERT_EQUAL(1, d.update(false, 31));
}

static const char *nameOf(uint8_t t) {
  static const char *n[] = {"chip", "battery", "a_very_long_test_name"};
  return t < 3 ? n[t] : "?";
}
static int gLines;
static char gLast[160];
static bool gSawLongCut;
static void emit(void *, const char *l) {
  gLines++;
  snprintf(gLast, sizeof gLast, "%s", l);
  if (strstr(l, "a_very_long_") && !strstr(l, "a_very_long_test_name")) gSawLongCut = true;
  TEST_ASSERT_TRUE(strlen(l) <= 84);
}

static void test_results_and_summary() {
  Result r[3];
  int n = 0;
  TEST_ASSERT_TRUE(putResult(r, &n, 3, 0, ST_PASS, "ESP32 rev3"));
  TEST_ASSERT_TRUE(putResult(r, &n, 3, 1, ST_FAIL, "0 mV"));
  TEST_ASSERT_TRUE(putResult(r, &n, 3, 1, ST_PASS, "3900 mV"));   // re-run replaces
  TEST_ASSERT_EQUAL(2, n);
  TEST_ASSERT_TRUE(putResult(r, &n, 3, 2, ST_SKIP, "operator skipped; this value text is far too long to fit in the table"));
  TEST_ASSERT_FALSE(putResult(r, &n, 3, 7, ST_PASS, "full"));
  Tally t = tally(r, n);
  TEST_ASSERT_EQUAL(2, t.pass);
  TEST_ASSERT_EQUAL(0, t.fail);
  TEST_ASSERT_EQUAL(1, t.skip);
  gLines = 0;
  gSawLongCut = false;
  formatSummary(r, n, nameOf, emit, nullptr);
  TEST_ASSERT_EQUAL(3 + 3 + 1 + 1, gLines);
  TEST_ASSERT_TRUE(gSawLongCut);
  TEST_ASSERT_NOT_NULL(strstr(gLast, "NO FAILURES"));
  putResult(r, &n, 3, 0, ST_FAIL, "x");
  formatSummary(r, n, nameOf, emit, nullptr);
  TEST_ASSERT_NOT_NULL(strstr(gLast, "BOARD FAILED"));
}

// ── LED patterns (1.1.0): default 64 driven, every pattern reads on 13 ──────
// What a 13-LED strip shows: pixels 0..12 of the driven pattern.
static void test_leds_default_is_64() {
  TEST_ASSERT_EQUAL(64, ledsDriven(0));
  TEST_ASSERT_EQUAL(13, ledsDriven(13));
  TEST_ASSERT_EQUAL(1, ledsDriven(1));
  TEST_ASSERT_EQUAL(64, ledsDriven(64));
  TEST_ASSERT_EQUAL(64, ledsDriven(65));
  TEST_ASSERT_EQUAL(64, ledsDriven(-3));
}

static void test_leds_fill_on_13_of_64() {
  for (int i = 0; i < 13; i++) TEST_ASSERT_EQUAL_HEX32(0x1A0000, ledPatternColor(LP_FILL, i, 64, false, 0, 0x1A0000));
  for (int i = 0; i < 13; i++) TEST_ASSERT_EQUAL_HEX32(0x1A0000, ledPatternColor(LP_FILL, i, 13, true, 0, 0x1A0000));
  TEST_ASSERT_EQUAL_HEX32(0, ledPatternColor(LP_FILL, 13, 13, true, 0, 0x1A0000));   // past n: dark
  TEST_ASSERT_EQUAL_HEX32(0, ledPatternColor(LP_FILL, 64, 64, false, 0, 0x1A0000));
}

// Running dots: on the first 13 pixels, at every phase, the lit pixels are
// the same whether 13 or 64 are driven, there are 2 or 3 of them (never 0),
// and over 5 phases every one of the 13 lights exactly once.
static void test_leds_dots_on_13() {
  int seen[13] = {0};
  for (uint32_t ph = 0; ph < 5; ph++) {
    int lit = 0;
    for (int i = 0; i < 13; i++) {
      uint32_t a = ledPatternColor(LP_DOTS, i, 64, false, ph, 0);
      TEST_ASSERT_EQUAL_HEX32(a, ledPatternColor(LP_DOTS, i, 13, true, ph, 0));
      if (a) { lit++; seen[i]++; TEST_ASSERT_EQUAL_HEX32(kLedDot, a); }
    }
    TEST_ASSERT_TRUE(lit == 2 || lit == 3);
  }
  for (int i = 0; i < 13; i++) TEST_ASSERT_EQUAL(1, seen[i]);
  // moves toward the far end: the dot at i in phase p is at i+1 in phase p+1
  TEST_ASSERT_NOT_EQUAL(0, ledPatternColor(LP_DOTS, 2, 64, false, 2, 0));
  TEST_ASSERT_NOT_EQUAL(0, ledPatternColor(LP_DOTS, 3, 64, false, 3, 0));
  TEST_ASSERT_EQUAL_HEX32(ledPatternColor(LP_DOTS, 0, 64, false, 0, 0), ledPatternColor(LP_DOTS, 0, 64, false, 5, 0));
}

// Count pattern on 13: green at LEDs 5 and 10 (index 4, 9), dim white
// elsewhere; LED 13 red only when `leds 13` is set; with the 64 default no
// red anywhere on the 13 real LEDs (the red would be LED 64).
static void test_leds_count_pattern_on_13() {
  for (int i = 0; i < 13; i++) {
    uint32_t def = ledPatternColor(LP_COUNT, i, 64, false, 0, 0);
    TEST_ASSERT_EQUAL_HEX32((i == 4 || i == 9) ? kLedMarker : kLedBase, def);
    uint32_t set = ledPatternColor(LP_COUNT, i, 13, true, 0, 0);
    if (i == 12) TEST_ASSERT_EQUAL_HEX32(kLedLast, set);
    else TEST_ASSERT_EQUAL_HEX32(def, set);
  }
  // 64 driven with no count set: markers every 5th all the way, no red
  int greens = 0, reds = 0;
  for (int i = 0; i < 64; i++) {
    uint32_t c = ledPatternColor(LP_COUNT, i, 64, false, 0, 0);
    greens += c == kLedMarker;
    reds += c == kLedLast;
    TEST_ASSERT_NOT_EQUAL(0, c);
  }
  TEST_ASSERT_EQUAL(12, greens);   // 5, 10, ... 60
  TEST_ASSERT_EQUAL(0, reds);
  // `leds 64`: LED 64 red; `leds 10`: the last LED is red even on a marker
  TEST_ASSERT_EQUAL_HEX32(kLedLast, ledPatternColor(LP_COUNT, 63, 64, true, 0, 0));
  TEST_ASSERT_EQUAL_HEX32(kLedLast, ledPatternColor(LP_COUNT, 9, 10, true, 0, 0));
  TEST_ASSERT_EQUAL_HEX32(kLedMarker, ledPatternColor(LP_COUNT, 4, 10, true, 0, 0));
  TEST_ASSERT_EQUAL_HEX32(0, ledPatternColor(LP_COUNT, 10, 10, true, 0, 0));
}

static void test_leds_verdict() {
  Verdict v = evalLeds(ANS_YES, ANS_YES, true, 13, 0);   // default 64, a 13-LED strip
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "13 LEDs (no leds N set)"));
  TEST_ASSERT_TRUE(strlen(v.text) < 58);
  v = evalLeds(ANS_YES, ANS_YES, true, 13, 13);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "13 LEDs (expected 13)"));
  TEST_ASSERT_EQUAL(ST_FAIL, evalLeds(ANS_YES, ANS_YES, true, 12, 13).status);   // a dead tail
  TEST_ASSERT_EQUAL(ST_FAIL, evalLeds(ANS_NO, ANS_YES, true, 13, 0).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalLeds(ANS_YES, ANS_NO, true, 13, 0).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalLeds(ANS_YES, ANS_YES, true, 0, 0).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalLeds(ANS_YES, ANS_YES, true, 65, 0).status);
  TEST_ASSERT_EQUAL(ST_SKIP, evalLeds(ANS_YES, ANS_SKIP, true, 13, 0).status);
  TEST_ASSERT_EQUAL(ST_SKIP, evalLeds(ANS_YES, ANS_YES, false, -1, 13).status);
  v = evalLeds(ANS_NO, ANS_NO, true, 64, 64);
  TEST_ASSERT_TRUE(strlen(v.text) < 58);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_leds_default_is_64);
  RUN_TEST(test_leds_fill_on_13_of_64);
  RUN_TEST(test_leds_dots_on_13);
  RUN_TEST(test_leds_count_pattern_on_13);
  RUN_TEST(test_leds_verdict);
  RUN_TEST(test_tokenize_basic);
  RUN_TEST(test_tokenize_quotes_and_limits);
  RUN_TEST(test_mask_secrets);
  RUN_TEST(test_answers_and_ints);
  RUN_TEST(test_encoder_eval);
  RUN_TEST(test_touch_eval);
  RUN_TEST(test_battery_eval);
  RUN_TEST(test_no_cell_guard);
  RUN_TEST(test_xtal_math);
  RUN_TEST(test_sweep);
  RUN_TEST(test_debouncer);
  RUN_TEST(test_results_and_summary);
  return UNITY_END();
}
