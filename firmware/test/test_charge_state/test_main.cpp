// Host-side unit tests for src/charge_state.cpp (FW 3.7.62): pio test -e native -f test_charge_state
#include <unity.h>
#include <math.h>
#include <stdio.h>
#include <string>
#include "charge_state.h"
#include "constants.h"
#include "catalog_json.h"

void setUp() {}
void tearDown() {}

// ── the admin setting through the real deviceState parser ───────────────────
// Fixture shared with firebase/functions/test/charge_sense.test.js (byte-exact server output).
struct NoTracks { int n = 0; };
static void noTrack(const SrvTrack &, void *ctx) { ((NoTracks *)ctx)->n++; }
static DsConfig parseDs(const std::string &body) {
  MemSource src(body.data(), body.size());
  DsConfig cfg = {}; DsStats st; NoTracks nt;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, noTrack, &nt, &st));
  TEST_ASSERT_TRUE(cfg.present);
  return cfg;
}
static std::string readFile(const char *path) {
  FILE *f = fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string s;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

static void test_ds_charge_sense_parsed() {
  const std::string body = readFile("test/test_charge_state/fixture_deviceState_charge.json");
  DsConfig on = parseDs(body);
  TEST_ASSERT_TRUE(on.hasChargeSense);
  TEST_ASSERT_TRUE(on.chargeSense);
  // all 12 keys still fit the 32/64-bit pools
  TEST_ASSERT_TRUE(on.hasAmpGain && on.hasScreenRotation && on.hasTouchInput && on.hasDebounce && on.hasSleepTimeout);
  TEST_ASSERT_TRUE(on.hasBrightness && on.hasVolume && on.hasOledTimeout);
  std::string offBody = body;
  offBody.replace(offBody.find("\"chargeSense\":true"), 18, "\"chargeSense\":false");
  DsConfig off = parseDs(offBody);
  TEST_ASSERT_TRUE(off.hasChargeSense && !off.chargeSense);
  // junk / older servers: absent -> the light keeps its stored value
  std::string junk = body;
  junk.replace(junk.find("\"chargeSense\":true"), 18, "\"chargeSense\":1");
  TEST_ASSERT_FALSE(parseDs(junk).hasChargeSense);
  std::string old = body;
  old.replace(old.find(",\"chargeSense\":true"), 19, "");
  DsConfig o = parseDs(old);
  TEST_ASSERT_FALSE(o.hasChargeSense);
  TEST_ASSERT_TRUE(o.hasAmpGain);
}

static ChargeCfg cfg() { return ChargeCfg(); }

// ── USB debounce ────────────────────────────────────────────────────────────
static void test_usb_debounce_200ms() {
  ChargeTracker t;
  t.begin(cfg(), false, 1000);
  TEST_ASSERT_EQUAL(CHG_ON_BATTERY, t.state());
  TEST_ASSERT_FALSE(t.feedUsb(true, 1000));
  TEST_ASSERT_FALSE(t.feedUsb(true, 1199));            // 199 ms: not yet
  TEST_ASSERT_TRUE(t.feedUsb(true, 1200));             // 200 ms stable -> plugged in
  TEST_ASSERT_TRUE(t.usb());
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  // a 150 ms glitch low is ignored
  TEST_ASSERT_FALSE(t.feedUsb(false, 2000));
  TEST_ASSERT_FALSE(t.feedUsb(false, 2150));
  TEST_ASSERT_FALSE(t.feedUsb(true, 2151));
  TEST_ASSERT_FALSE(t.feedUsb(true, 3000));
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  // a real unplug
  TEST_ASSERT_FALSE(t.feedUsb(false, 4000));
  TEST_ASSERT_TRUE(t.feedUsb(false, 4200));
  TEST_ASSERT_EQUAL(CHG_ON_BATTERY, t.state());
}

static void test_boot_read_is_trusted() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);   // woke by the plug-in: already present
  TEST_ASSERT_TRUE(t.usb());
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
}

static void test_millis_wrap_debounce() {
  ChargeTracker t;
  t.begin(cfg(), false, 0xFFFFFF00u);
  t.feedUsb(true, 0xFFFFFFF0u);
  TEST_ASSERT_TRUE(t.feedUsb(true, 0xFFFFFFF0u + 200u));   // wraps past 0
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
}

// ── CHARGING -> CHARGED ─────────────────────────────────────────────────────
// feed a constant VBAT every 2 s from t0 for durMs; returns the time of the first state change (0 = none)
static uint32_t feedConst(ChargeTracker &t, uint16_t mv, uint32_t t0, uint32_t durMs) {
  for (uint32_t now = t0; now <= t0 + durMs; now += 2000)
    if (t.feedVbat(mv, now)) return now;
  return 0;
}

static void test_charged_after_3_min_steady() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  TEST_ASSERT_EQUAL_UINT32(0, feedConst(t, 3900, 0, 600000));   // CC phase: stays CHARGING
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  t.begin(cfg(), true, 0);
  const uint32_t at = feedConst(t, 4190, 0, 400000);
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  TEST_ASSERT_TRUE(at >= 180000 && at <= 182000);
}

static void test_still_rising_is_charging() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  // above the line but rising 10 mV per 20 s (30 mV/min): never steady for 3 min
  uint16_t mv = 4150;
  bool charged = false;
  for (uint32_t now = 0; now < 200000; now += 2000) {
    if (now % 20000 == 0) mv += 10;
    if (t.feedVbat(mv, now)) charged = true;
  }
  TEST_ASSERT_FALSE(charged);
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  // then it flattens: CHARGED 3 min after the last rise
  uint32_t flatAt = 200000;
  uint32_t at = feedConst(t, mv, flatAt, 400000);
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  TEST_ASSERT_TRUE(at > flatAt + 150000 && at < flatAt + 200000);
}

static void test_dip_below_line_restarts_hold() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  feedConst(t, 4190, 0, 120000);              // 2 min at the line
  for (int k = 0; k < 8; k++) t.feedVbat(3900, 122000 + k * 2000);   // EMA drops under 4150
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  const uint32_t at = feedConst(t, 4190, 140000, 400000);
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  TEST_ASSERT_TRUE(at >= 140000 + 180000);    // a fresh 3 min, not the old 2
}

// ── hysteresis ──────────────────────────────────────────────────────────────
static void test_charged_hysteresis() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  feedConst(t, 4190, 0, 200000);
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  // drops to 4100 (TP4054 terminated, cell relaxing): still CHARGED (>= 4080)
  TEST_ASSERT_EQUAL_UINT32(0, feedConst(t, 4100, 202000, 600000));
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  // below 4080 for 1 min -> CHARGING again (the charger restarts)
  const uint32_t at = feedConst(t, 4040, 804000, 200000);
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());
  TEST_ASSERT_TRUE(at >= 804000 + 60000 && at <= 804000 + 80000);
}

static void test_short_dip_in_charged_kept() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  feedConst(t, 4190, 0, 200000);
  for (int k = 0; k < 10; k++) t.feedVbat(3950, 202000 + k * 2000);   // 20 s under (audio playing)
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  TEST_ASSERT_EQUAL_UINT32(0, feedConst(t, 4190, 224000, 120000));
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
}

static void test_unplug_resets_everything() {
  ChargeTracker t;
  t.begin(cfg(), true, 0);
  feedConst(t, 4190, 0, 200000);
  TEST_ASSERT_EQUAL(CHG_CHARGED, t.state());
  t.feedUsb(false, 300000);
  TEST_ASSERT_TRUE(t.feedUsb(false, 300200));
  TEST_ASSERT_EQUAL(CHG_ON_BATTERY, t.state());
  TEST_ASSERT_FALSE(t.feedVbat(4190, 302000));   // ignored on battery
  TEST_ASSERT_EQUAL(CHG_ON_BATTERY, t.state());
  t.feedUsb(true, 400000);
  TEST_ASSERT_TRUE(t.feedUsb(true, 400200));
  TEST_ASSERT_EQUAL(CHG_CHARGING, t.state());    // replug: CHARGING until 3 min steady again
  const uint32_t at = feedConst(t, 4190, 402000, 300000);
  TEST_ASSERT_TRUE(at >= 402000 + 180000);
}

static void test_names() {
  TEST_ASSERT_EQUAL_STRING("on_battery", chargeStateName(CHG_ON_BATTERY));
  TEST_ASSERT_EQUAL_STRING("charging", chargeStateName(CHG_CHARGING));
  TEST_ASSERT_EQUAL_STRING("charged", chargeStateName(CHG_CHARGED));
  TEST_ASSERT_EQUAL_STRING("on_battery", chargeStateName(9));
}

// ── lamp pulse range ────────────────────────────────────────────────────────
static void test_pulse_zvika_example() {
  const float L[3] = {30, 80, 150};
  LampPulse p = chargeLampPulse(L, 3, 0, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 24, p.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 40, p.high);
  p = chargeLampPulse(L, 3, 1, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 70, p.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 94, p.high);
  p = chargeLampPulse(L, 3, 2, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 136, p.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 180, p.high);
  p = chargeLampPulse(L, 3, 2, 170);   // current cap
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 170, p.high);
}

static void test_pulse_real_table() {
  const float L[LAMP_LEVELS] = {LAMP_LEVEL_PWM_1, LAMP_LEVEL_PWM_2, LAMP_LEVEL_PWM_3};
  TEST_ASSERT_EQUAL(3, LAMP_LEVELS);
  // default brightness 40 %: cap = 255 x 100 / 40 = 637.5, so the top level gets its full x1.2
  const float cap40 = chargeLampCapPwm(LAMP_LEVEL_PWM_3, 40);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 637.5f, cap40);
  LampPulse p1 = chargeLampPulse(L, 3, 0, cap40);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 36.0f, p1.low);    // 45 x 0.8
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 54.4f, p1.high);   // 45 + 47 x 0.2
  LampPulse p2 = chargeLampPulse(L, 3, 1, cap40);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 82.6f, p2.low);    // 92 - 47 x 0.2
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 124.6f, p2.high);  // 92 + 163 x 0.2
  LampPulse p3 = chargeLampPulse(L, 3, 2, cap40);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 222.4f, p3.low);   // 255 - 163 x 0.2
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 306.0f, p3.high);  // 255 x 1.2
  // ranges never overlap: the levels stay distinguishable while pulsing
  TEST_ASSERT_TRUE(p1.high < p2.low && p2.high < p3.low);
  // at 100 % brightness the top level is already the strip's maximum: it only pulses down
  LampPulse p100 = chargeLampPulse(L, 3, 2, chargeLampCapPwm(LAMP_LEVEL_PWM_3, 100));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 222.4f, p100.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 255.0f, p100.high);
  // 90 %: cap 283.3 < 306
  LampPulse p90 = chargeLampPulse(L, 3, 2, chargeLampCapPwm(LAMP_LEVEL_PWM_3, 90));
  TEST_ASSERT_FLOAT_WITHIN(0.1f, 283.3f, p90.high);
}

static void test_pulse_n_levels_and_bad_input() {
  const float L4[4] = {10, 20, 40, 80};
  LampPulse p = chargeLampPulse(L4, 4, 2, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 36, p.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 48, p.high);
  const float L1[1] = {100};
  p = chargeLampPulse(L1, 1, 0, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 80, p.low);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 120, p.high);
  p = chargeLampPulse(L4, 4, 4, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0, p.high);
  p = chargeLampPulse(L4, 4, -1, 1000);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0, p.high);
  p = chargeLampPulse(L4, 4, 3, 50);   // cap below the level: stays AT the level, never above it
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 80, p.high);
}

// ── breathing curve ─────────────────────────────────────────────────────────
static void test_breathe_starts_at_level_and_spans_range() {
  const float lo = 82.6f, hi = 124.6f, start = 92.0f;
  const uint32_t T = LED_CHARGE_BREATHE_MS;
  TEST_ASSERT_TRUE(T >= 3000 && T <= 4000);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, start, breatheValue(lo, hi, start, T, 0));
  TEST_ASSERT_TRUE(breatheValue(lo, hi, start, T, 20) > start);   // rises first
  float mn = 1e9f, mx = -1e9f;
  for (uint32_t e = 0; e < T; e += 5) {
    const float v = breatheValue(lo, hi, start, T, e);
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  TEST_ASSERT_FLOAT_WITHIN(0.05f, lo, mn);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, hi, mx);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, start, breatheValue(lo, hi, start, T, T));        // periodic
  TEST_ASSERT_FLOAT_WITHIN(0.05f, start, breatheValue(lo, hi, start, T, 7 * T));
  // smooth: no step larger than one 33 ms frame of a sine at full swing (pi x range x 33 / T)
  const float maxStep = 3.1416f * (hi - lo) * 33.0f / (float)T + 0.01f;
  for (uint32_t e = 0; e < T; e += 33) {
    const float d = fabsf(breatheValue(lo, hi, start, T, e + 33) - breatheValue(lo, hi, start, T, e));
    TEST_ASSERT_TRUE(d <= maxStep);
  }
}

static void test_breathe_edges() {
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 10, breatheValue(10, 100, 10, 3500, 0));    // amber from its floor
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 100, breatheValue(10, 100, 100, 3500, 0));  // start at the top
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 100, breatheValue(10, 100, 500, 3500, 0));  // clamped
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 100, breatheValue(10, 100, 10, 3500, 1750)); // half period = top
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 5, breatheValue(5, 5, 5, 3500, 100));       // flat
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 5, breatheValue(5, 9, 7, 0, 100));          // no period
}

// ── wake layout + classification (no wake loop) ─────────────────────────────
static void test_wake_layout_plan() {
  TEST_ASSERT_EQUAL(CHGW_NONE, chgPlanWakeLayout(false, true, false, 0));     // charge sense off: unchanged
  TEST_ASSERT_EQUAL(CHGW_SWAP, chgPlanWakeLayout(true, true, false, 0));      // din press armed
  TEST_ASSERT_EQUAL(CHGW_USB_EXT0, chgPlanWakeLayout(true, true, false, 2));  // din not armed
  TEST_ASSERT_EQUAL(CHGW_NONE, chgPlanWakeLayout(true, true, false, 1));      // din release owns ext0
  // USB already present at sleep entry: never arm a level wake at the level the line reads
  TEST_ASSERT_EQUAL(CHGW_NONE, chgPlanWakeLayout(true, false, false, 0));
  // false-USB-wake cap reached
  TEST_ASSERT_EQUAL(CHGW_NONE, chgPlanWakeLayout(true, true, true, 0));
}

static void test_wake_classify() {
  const uint64_t b34 = 1ULL << 34, b15 = 1ULL << 15;
  // default layout: as before (ext0 = GPIO34 input, ext1 = knob)
  TEST_ASSERT_EQUAL(CHGWK_DIN, chgClassifyWake(CHGW_NONE, 2, 0, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_KNOB, chgClassifyWake(CHGW_NONE, 3, 0, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_OTHER, chgClassifyWake(CHGW_NONE, 4, 0, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_OTHER, chgClassifyWake(CHGW_NONE, 0, 0, 34, 15));
  // swapped: ext0 = knob, ext1 = {34, 15}
  TEST_ASSERT_EQUAL(CHGWK_KNOB, chgClassifyWake(CHGW_SWAP, 2, 0, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_DIN, chgClassifyWake(CHGW_SWAP, 3, b34, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_USB, chgClassifyWake(CHGW_SWAP, 3, b15, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_DIN, chgClassifyWake(CHGW_SWAP, 3, b15 | b34, 34, 15));   // press wins
  TEST_ASSERT_EQUAL(CHGWK_OTHER, chgClassifyWake(CHGW_SWAP, 4, 0, 34, 15));
  // ext0 = USB
  TEST_ASSERT_EQUAL(CHGWK_USB, chgClassifyWake(CHGW_USB_EXT0, 2, 0, 34, 15));
  TEST_ASSERT_EQUAL(CHGWK_KNOB, chgClassifyWake(CHGW_USB_EXT0, 3, 0, 34, 15));
}

static void test_divider_self_test() {
  TEST_ASSERT_TRUE(chgDividerPresent(false, false));   // v4.5, USB absent: the 100 nF holds 0 V
  TEST_ASSERT_TRUE(chgDividerPresent(true, true));     // v4.5, USB present: ~3.0 V
  TEST_ASSERT_FALSE(chgDividerPresent(false, true));   // open pin follows the pull: v3 board
  TEST_ASSERT_FALSE(chgDividerPresent(true, false));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_usb_debounce_200ms);
  RUN_TEST(test_boot_read_is_trusted);
  RUN_TEST(test_millis_wrap_debounce);
  RUN_TEST(test_charged_after_3_min_steady);
  RUN_TEST(test_still_rising_is_charging);
  RUN_TEST(test_dip_below_line_restarts_hold);
  RUN_TEST(test_charged_hysteresis);
  RUN_TEST(test_short_dip_in_charged_kept);
  RUN_TEST(test_unplug_resets_everything);
  RUN_TEST(test_names);
  RUN_TEST(test_pulse_zvika_example);
  RUN_TEST(test_pulse_real_table);
  RUN_TEST(test_pulse_n_levels_and_bad_input);
  RUN_TEST(test_breathe_starts_at_level_and_spans_range);
  RUN_TEST(test_breathe_edges);
  RUN_TEST(test_wake_layout_plan);
  RUN_TEST(test_wake_classify);
  RUN_TEST(test_divider_self_test);
  RUN_TEST(test_ds_charge_sense_parsed);
  return UNITY_END();
}
