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

// ── 1.3.0: board v4.5 ───────────────────────────────────────────────────────
static void test_rev_rules() {
  TEST_ASSERT_EQUAL(7, (int)REV_COUNT);   // NVS index: v4.5 appended, the old ones unchanged
  TEST_ASSERT_EQUAL(3, (int)REV_V42);
  for (uint8_t r = REV_V3; r <= REV_V44; r++) {
    TEST_ASSERT_FALSE(revHasUsbSense(r));
    TEST_ASSERT_TRUE(revHasTouchPad(r));
    TEST_ASSERT_FALSE(revPullupsOnVccSw(r));
  }
  TEST_ASSERT_TRUE(revHasUsbSense(REV_V45));
  TEST_ASSERT_FALSE(revHasTouchPad(REV_V45));
  TEST_ASSERT_TRUE(revPullupsOnVccSw(REV_V45));
  TEST_ASSERT_FALSE(revHasUsbSense(REV_COUNT));
  TEST_ASSERT_EQUAL(PULL_FIXED, revPullFit(REV_V3));
  TEST_ASSERT_EQUAL(PULL_FIXED, revPullFit(REV_V41));
  TEST_ASSERT_EQUAL(PULL_SOLDER_JP, revPullFit(REV_V42));
  TEST_ASSERT_EQUAL(PULL_SOLDER_JP, revPullFit(REV_V43));
  TEST_ASSERT_EQUAL(PULL_0R_JP, revPullFit(REV_V44));
  TEST_ASSERT_EQUAL(PULL_SOLDER_3PAD, revPullFit(REV_V45));
}

static void test_jumper_hints() {
  // 1.4.0: v4.5 amendment 2 -- JP2 ships bridged, JP1 open, JP5 TOUCH34_PWR = VCC
  TEST_ASSERT_NOT_NULL(strstr(knobPullHint(REV_V45), "JP2 BTN39 centre+UP, bridged as shipped"));
  TEST_ASSERT_NOT_NULL(strstr(knobPullHint(REV_V42), "bridge JP3 BTN39 UP"));
  TEST_ASSERT_NOT_NULL(strstr(knobPullHint(REV_V44), "0R"));
  TEST_ASSERT_NOT_NULL(strstr(knobPullHint(REV_V3), "R10"));
  TEST_ASSERT_NOT_NULL(strstr(dinPullHint(REV_V45), "JP1 SW34 open as shipped"));
  TEST_ASSERT_NULL(strstr(dinPullHint(REV_V45), "all open"));
  TEST_ASSERT_NOT_NULL(strstr(dinPullHint(REV_V43), "never both"));
  TEST_ASSERT_NOT_NULL(strstr(dinPullHint(REV_V41), "R9"));
  TEST_ASSERT_NOT_NULL(strstr(ttpPowerHint(REV_V45), "TOUCH34_PWR"));
  TEST_ASSERT_NOT_NULL(strstr(ttpPowerHint(REV_V45), "VCC_SW"));
  TEST_ASSERT_NOT_NULL(strstr(ttpPowerHint(REV_V44), "J22"));
  TEST_ASSERT_NOT_NULL(strstr(ttpPowerHint(REV_V4), "before v4.1"));
  // the knob hint ends up in a 96-char report line after "GPIO39 floating at idle (NN flips): "
  for (uint8_t r = 0; r < REV_COUNT; r++) TEST_ASSERT_TRUE(strlen(knobPullHint(r)) <= 56);
}

// ── 1.4.0 ───────────────────────────────────────────────────────────────────
static void test_rev_rules_140() {
  for (uint8_t r = REV_V3; r <= REV_V44; r++) {
    TEST_ASSERT_FALSE(revTouchPwrJumper(r));
    TEST_ASSERT_FALSE(revTtpAlwaysOn(r));
  }
  TEST_ASSERT_TRUE(revTouchPwrJumper(REV_V45));
  TEST_ASSERT_TRUE(revTtpAlwaysOn(REV_V45));
  TEST_ASSERT_FALSE(revAmpOnBoard(REV_V42));
  TEST_ASSERT_TRUE(revAmpOnBoard(REV_V43));
  TEST_ASSERT_TRUE(revAmpOnBoard(REV_V45));
  TEST_ASSERT_FALSE(revHasProtection(REV_V43));
  TEST_ASSERT_TRUE(revHasProtection(REV_V44));
  TEST_ASSERT_TRUE(revHasProtection(REV_V45));
  TEST_ASSERT_FALSE(revHasProtection(REV_COUNT));
  TEST_ASSERT_EQUAL(20, revAmpGainDb(REV_V43));
  TEST_ASSERT_EQUAL(13, revAmpGainDb(REV_V44));
  TEST_ASSERT_EQUAL(13, revAmpGainDb(REV_V45));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, ampGainComp(REV_V42));
  TEST_ASSERT_FLOAT_WITHIN(0.0005f, 2.3214f, ampGainComp(REV_V45));
  // TaleLight's 13 dB ceiling (amp_gain.h: 0.1066 x 65/28 = 0.2474)
  TEST_ASSERT_FLOAT_WITHIN(0.0005f, 0.2474f, 0.1066f * ampGainComp(REV_V45));
}

static void test_level_band() {
  TEST_ASSERT_EQUAL(LB_LOW, levelBand(0, 3300));
  TEST_ASSERT_EQUAL(LB_LOW, levelBand(824, 3300));
  TEST_ASSERT_EQUAL(LB_MID, levelBand(825, 3300));
  TEST_ASSERT_EQUAL(LB_MID, levelBand(1750, 3300));   // S1: R_mod 10K -> ~1.7-1.8 V
  TEST_ASSERT_EQUAL(LB_MID, levelBand(2475, 3300));
  TEST_ASSERT_EQUAL(LB_HIGH, levelBand(2476, 3300));
  TEST_ASSERT_EQUAL_STRING("MID", bandName(LB_MID));
}

static void test_sleep_levels() {
  char why[112];
  // v4.5 as shipped, TaleLight without a module pull-up: knob HIGH, TTP223 LOW, VCC_SW ~0
  SleepLevels ok = {3150, 20, 100, 0, 100, 30};
  Verdict v = evalSleepLevels(REV_V45, true, ok, why, sizeof why);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_EQUAL_STRING("", why);
  TEST_ASSERT_TRUE(strlen(v.text) < 58);
  // S1: the screen module's own 10K SW pull-up to VCC_SW against R10 -> mid-rail
  SleepLevels mid = {1750, 20, 100, 0, 100, 150};
  v = evalSleepLevels(REV_V45, true, mid, why, sizeof why);
  TEST_ASSERT_EQUAL(ST_WARN, v.status);
  TEST_ASSERT_NOT_NULL(strstr(why, "knob-wake risk"));
  TEST_ASSERT_NOT_NULL(strstr(v.text, "MID"));
  // ... digital level noisy but the ADC says HIGH: still a risk
  SleepLevels noisy = {2600, 20, 60, 0, 100, 30};
  TEST_ASSERT_EQUAL(ST_WARN, evalSleepLevels(REV_V45, true, noisy, why, sizeof why).status);
  // knob LOW (4.7K module pull-up): wake can't be armed; for TalkieClockie (no knob) not judged
  SleepLevels low = {1100 / 2, 20, 0, 0, 100, 30};
  TEST_ASSERT_EQUAL(ST_WARN, evalSleepLevels(REV_V45, true, low, why, sizeof why).status);
  TEST_ASSERT_NOT_NULL(strstr(why, "can't be armed"));
  TEST_ASSERT_EQUAL(ST_PASS, evalSleepLevels(REV_V45, false, low, why, sizeof why).status);
  // GPIO34 HIGH = ext0 would fire at once
  SleepLevels hi34 = {3150, 3200, 100, 100, 100, 30};
  TEST_ASSERT_EQUAL(ST_WARN, evalSleepLevels(REV_V45, true, hi34, why, sizeof why).status);
  TEST_ASSERT_NOT_NULL(strstr(why, "wake at once"));
  // v4.5: a floating GPIO34 = the TTP223 has no supply with the rail off (JP5)
  SleepLevels fl34 = {3150, 1400, 100, 40, 100, 30};
  TEST_ASSERT_EQUAL(ST_WARN, evalSleepLevels(REV_V45, true, fl34, why, sizeof why).status);
  TEST_ASSERT_NOT_NULL(strstr(why, "JP5"));
  // ...expected before v4.5 (J10.2 = VCC_SW), and the back-powered VCC_SW is not judged there
  SleepLevels v42 = {3150, 1400, 100, 40, 100, 1150};
  TEST_ASSERT_EQUAL(ST_PASS, evalSleepLevels(REV_V42, true, v42, why, sizeof why).status);
  // v4.5: VCC_SW fed with the rail off
  SleepLevels fed = {3150, 20, 100, 0, 100, 160};
  TEST_ASSERT_EQUAL(ST_WARN, evalSleepLevels(REV_V45, true, fed, why, sizeof why).status);
  TEST_ASSERT_NOT_NULL(strstr(why, "VCC_SW 160"));
  // the first reason wins
  SleepLevels both = {1750, 3200, 50, 100, 100, 160};
  evalSleepLevels(REV_V45, true, both, why, sizeof why);
  TEST_ASSERT_NOT_NULL(strstr(why, "GPIO39"));
  TEST_ASSERT_TRUE(strlen(why) < sizeof why);
}

static void test_wake_eval() {
  // quiet round: the timer must win
  TEST_ASSERT_EQUAL(ST_PASS, evalWake(WE_QUIET, WC_TIMER, 5030, 5000).status);
  Verdict v = evalWake(WE_QUIET, WC_EXT0, 40, 5000);
  TEST_ASSERT_EQUAL(ST_FAIL, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "WAKE-LOOP"));
  v = evalWake(WE_QUIET, WC_EXT1, 2500, 5000);
  TEST_ASSERT_EQUAL(ST_FAIL, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "spurious"));
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_QUIET, WC_TIMER, 1200, 5000).status);   // timer far too early
  // knob round
  v = evalWake(WE_KNOB, WC_EXT1, 3400, 30000);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "3.4s"));
  v = evalWake(WE_KNOB, WC_EXT1, 120, 30000);
  TEST_ASSERT_EQUAL(ST_FAIL, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "WAKE-LOOP"));
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_KNOB, WC_EXT0, 4000, 30000).status);    // the TTP223 woke it
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_KNOB, WC_TIMER, 30000, 30000).status);  // no knob wake
  // TTP223 round
  TEST_ASSERT_EQUAL(ST_PASS, evalWake(WE_TOUCH, WC_EXT0, 2100, 30000).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_TOUCH, WC_EXT0, 900, 30000).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_TOUCH, WC_EXT1, 2100, 30000).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_TOUCH, WC_UNDEF, 0, 30000).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalWake(WE_TOUCH, WC_OTHER, 2100, 30000).status);
  const WakeCause cs[] = {WC_UNDEF, WC_TIMER, WC_EXT0, WC_EXT1, WC_OTHER};
  for (int e = 0; e < 3; e++)
    for (WakeCause c : cs) TEST_ASSERT_TRUE(strlen(evalWake((WakeExpect)e, c, 123456, 30000).text) < 56);
}

static void test_mute_eval() {
  MuteTiming good = {true, -30, 2, 40, 3100};
  Verdict v = evalMute(REV_V45, good);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_EQUAL(ST_INFO, evalMute(REV_V42, good).status);   // no mute network before v4.3
  MuteTiming m = good;
  m.vccUp = false;
  TEST_ASSERT_EQUAL(ST_FAIL, evalMute(REV_V45, m).status);
  m = good;
  m.vccUpMs = 40;   // the rail comes up after the amp un-mutes
  TEST_ASSERT_EQUAL(ST_FAIL, evalMute(REV_V43, m).status);
  m = good;
  m.i2sAfterFullMs = 30;
  TEST_ASSERT_EQUAL(ST_FAIL, evalMute(REV_V45, m).status);
  m.i2sAfterFullMs = 22;   // inside the 6 ms margin
  TEST_ASSERT_EQUAL(ST_WARN, evalMute(REV_V45, m).status);
  m.i2sAfterFullMs = -1;
  TEST_ASSERT_EQUAL(ST_FAIL, evalMute(REV_V45, m).status);
  m = good;
  m.stopToLowMs = 0;
  TEST_ASSERT_EQUAL(ST_FAIL, evalMute(REV_V45, m).status);
  m = good;
  m.vccSwOff1msMv = 1900;
  TEST_ASSERT_EQUAL(ST_WARN, evalMute(REV_V45, m).status);
  m.vccSwOff1msMv = -1;   // not sampled: not judged
  TEST_ASSERT_EQUAL(ST_PASS, evalMute(REV_V45, m).status);
}

static void test_g1_eval() {
  TEST_ASSERT_EQUAL(ST_SKIP, evalG1(0, 5, true).status);
  TEST_ASSERT_EQUAL(ST_PASS, evalG1(10, 10, true).status);
  Verdict v = evalG1(10, 9, true);
  TEST_ASSERT_EQUAL(ST_FAIL, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "latched"));
  TEST_ASSERT_EQUAL(ST_WARN, evalG1(10, 11, true).status);    // bounce: more boots than insertions
  TEST_ASSERT_EQUAL(ST_PASS, evalG1(10, 12, false).status);   // no USB sense: USB boots counted too
  TEST_ASSERT_EQUAL(ST_WARN, evalG1(10, 13, false).status);
  TEST_ASSERT_EQUAL(ST_WARN, evalG1(5, 5, true).status);      // fewer than 10 tries
}

static void test_g2_eval() {
  TEST_ASSERT_EQUAL(0, g2Slot(G2K_LOAD, 4180));
  TEST_ASSERT_EQUAL(1, g2Slot(G2K_LOAD, 3600));
  TEST_ASSERT_EQUAL(2, g2Slot(G2K_LOAD, 3300));
  TEST_ASSERT_EQUAL(3, g2Slot(G2K_RAIL, 4180));
  TEST_ASSERT_EQUAL_STRING("load 3.6V", g2SlotName(1));
  G2Rec r = {G2K_LOAD, G2_NONE, 0, 600, 0, 4150, 4150};
  TEST_ASSERT_EQUAL(ST_SKIP, evalG2(r).status);
  r.state = G2_DONE;
  r.done = 600;
  r.vMinMv = 3890;
  Verdict v = evalG2(r);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "600s"));
  r.state = G2_LOST;
  r.done = 215;
  v = evalG2(r);
  TEST_ASSERT_EQUAL(ST_FAIL, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "215/600"));
  r.state = G2_RUNNING;   // never closed = lost
  TEST_ASSERT_EQUAL(ST_FAIL, evalG2(r).status);
  r.state = G2_USB;
  TEST_ASSERT_EQUAL(ST_WARN, evalG2(r).status);
  G2Rec rail = {G2K_RAIL, G2_DONE, 0, 200, 200, 4190, 4020};
  v = evalG2(rail);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "200 rail-ons"));
  TEST_ASSERT_TRUE(strlen(v.text) < 58);
}

static void test_usb_present() {
  Verdict v = evalUsbPresent(50, 50, 2990);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "2990 mV"));
  TEST_ASSERT_EQUAL(ST_PASS, evalUsbPresent(50, 50, -1).status);   // ADC2 busy: digital decides
  TEST_ASSERT_EQUAL(ST_WARN, evalUsbPresent(50, 50, 2500).status);  // high but no margin
  TEST_ASSERT_EQUAL(ST_FAIL, evalUsbPresent(0, 50, 0).status);      // divider / /5V missing
  TEST_ASSERT_EQUAL(ST_FAIL, evalUsbPresent(31, 50, 1800).status);  // unstable
  TEST_ASSERT_EQUAL(ST_FAIL, evalUsbPresent(0, 0, 0).status);
  TEST_ASSERT_TRUE(strlen(evalUsbPresent(31, 50, 1800).text) < 58);
  const int his[] = {0, 31, 50}, mvs[] = {-1, 0, 2500, 3100};
  for (int hi : his)
    for (int mv : mvs) TEST_ASSERT_TRUE(strlen(evalUsbPresent(hi, 50, mv).text) <= 42);
}

static void test_usb_absent() {
  UsbOffRun r = {true, 8000, 40, 0, true};
  Verdict v = evalUsbAbsent(r);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_NOT_NULL(strstr(v.text, "40 mV"));
  r.maxMv = 0;
  TEST_ASSERT_EQUAL(ST_PASS, evalUsbAbsent(r).status);
  r.maxMv = 450;   // B3: < 0.3 V
  TEST_ASSERT_EQUAL(ST_WARN, evalUsbAbsent(r).status);
  r.maxMv = 1200;  // above VIL: a "no USB" that might read HIGH
  TEST_ASSERT_EQUAL(ST_FAIL, evalUsbAbsent(r).status);
  r.maxMv = 100;
  r.highs = 1;
  TEST_ASSERT_EQUAL(ST_FAIL, evalUsbAbsent(r).status);
  r.highs = 0;
  r.back = false;
  TEST_ASSERT_EQUAL(ST_WARN, evalUsbAbsent(r).status);
  r.back = true;
  r.offMs = 2500;  // replugged before the settle window ended
  TEST_ASSERT_EQUAL(ST_WARN, evalUsbAbsent(r).status);
  UsbOffRun none = {false, 0, -1, 0, false};
  TEST_ASSERT_EQUAL(ST_WARN, evalUsbAbsent(none).status);
  UsbOffRun noAdc = {true, 6000, -1, 0, true};
  TEST_ASSERT_EQUAL(ST_PASS, evalUsbAbsent(noAdc).status);
  // the combined summary text ("in HIGH 2990 mV; " + this) must fit a 58-char cell
  UsbOffRun big = {true, 119000, 299, 0, true};
  TEST_ASSERT_TRUE(strlen(evalUsbAbsent(big).text) + strlen("in HIGH 2990 mV; ") < 58);
  const UsbOffRun cases[] = {{true, 119000, 3300, 9, true}, {true, 119000, 824, 0, true}, {true, 119000, 299, 0, false},
                             {false, 0, -1, 0, false}, {true, 3999, -1, 0, true}};
  for (const UsbOffRun &c : cases) TEST_ASSERT_TRUE(strlen(evalUsbAbsent(c).text) + strlen("in unstable 2990 mV; ") <= 58);
}

static void test_worse() {
  TEST_ASSERT_EQUAL(ST_FAIL, worse(ST_PASS, ST_FAIL));
  TEST_ASSERT_EQUAL(ST_FAIL, worse(ST_FAIL, ST_WARN));
  TEST_ASSERT_EQUAL(ST_WARN, worse(ST_PASS, ST_WARN));
  TEST_ASSERT_EQUAL(ST_PASS, worse(ST_PASS, ST_SKIP));
  TEST_ASSERT_EQUAL(ST_PASS, worse(ST_SKIP, ST_PASS));
}

static void test_rail_off_io() {
  // v4.2: back-powered ~1.1 V, lines HIGH, OLED ACK = INFO, never a FAIL
  Verdict v = evalRailOffIo(REV_V42, 1193, true, true, true);
  TEST_ASSERT_EQUAL(ST_INFO, v.status);
  TEST_ASSERT_EQUAL(ST_INFO, evalRailOffIo(REV_V44, 1085, false, false, false).status);
  // v4.5: < 100 mV and lines LOW = PASS
  v = evalRailOffIo(REV_V45, 0, false, false, false);
  TEST_ASSERT_EQUAL(ST_PASS, v.status);
  TEST_ASSERT_EQUAL(ST_PASS, evalRailOffIo(REV_V45, 99, false, false, false).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalRailOffIo(REV_V45, 100, false, false, false).status);
  TEST_ASSERT_EQUAL(ST_FAIL, evalRailOffIo(REV_V45, 1193, true, true, true).status);   // a v4.4-style board
  TEST_ASSERT_EQUAL(ST_FAIL, evalRailOffIo(REV_V45, 20, true, false, false).status);
  TEST_ASSERT_EQUAL(ST_PASS, evalRailOffIo(REV_V45, 20, false, false, true).status);   // OLED ACK: reported only
  TEST_ASSERT_TRUE(strlen(evalRailOffIo(REV_V42, 3124, true, true, true).text) < 58);
  TEST_ASSERT_TRUE(strlen(evalRailOffIo(REV_V45, 3124, true, true, true).text) < 58);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_rev_rules);
  RUN_TEST(test_jumper_hints);
  RUN_TEST(test_rev_rules_140);
  RUN_TEST(test_level_band);
  RUN_TEST(test_sleep_levels);
  RUN_TEST(test_wake_eval);
  RUN_TEST(test_mute_eval);
  RUN_TEST(test_g1_eval);
  RUN_TEST(test_g2_eval);
  RUN_TEST(test_usb_present);
  RUN_TEST(test_usb_absent);
  RUN_TEST(test_worse);
  RUN_TEST(test_rail_off_io);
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
