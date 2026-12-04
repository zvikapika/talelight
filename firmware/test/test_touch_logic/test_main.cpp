// Host-side unit tests for src/touch_logic.cpp: pio test -e native
#include <unity.h>
#include <stdio.h>
#include <math.h>
#include "touch_logic.h"
#include "constants.h"   // 3.7.29: TOUCH_SLEEP_DROP_PCT / TOUCH_WAKE_TAP_* (pure macros)

static const TouchLogicConfig CFG = {
  /*pressDropPct*/   6,
  /*releaseDropPct*/ 3,
  /*minDropCounts*/  20,
  /*pressPolls*/     3,
  /*releasePolls*/   5,
  /*stuckMs*/        30000,
};
static const uint32_t STEP_MS = 20;   // handleTouch() cadence

void setUp() {}
void tearDown() {}

// Feeds `raw` n times at STEP_MS; returns the final debounced state.
static bool feedN(TouchTracker &t, uint32_t raw, int n, uint32_t &now) {
  bool d = t.down();
  for (int i = 0; i < n; i++) { now += STEP_MS; d = t.update(raw, now); }
  return d;
}

// ── threshold math ──────────────────────────────────────────────────────────
void test_threshold_is_percent_below_baseline() {
  TEST_ASSERT_EQUAL_UINT32(940, touchThresholdBelow(1000, 6, 20));
  TEST_ASSERT_EQUAL_UINT32(900, touchThresholdBelow(1000, 10, 20));
}

void test_threshold_keeps_min_drop_counts() {
  // 3 % of 200 = 6 counts < 20 -> forced 20 below
  TEST_ASSERT_EQUAL_UINT32(180, touchThresholdBelow(200, 3, 20));
}

void test_threshold_clamps_at_zero() {
  TEST_ASSERT_EQUAL_UINT32(0, touchThresholdBelow(10, 6, 20));
  TEST_ASSERT_EQUAL_UINT32(0, touchThresholdBelow(0, 6, 20));
}

// ── press / release ─────────────────────────────────────────────────────────
void test_untouched_noise_never_presses() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  // +-1.5 % noise for a minute
  for (int i = 0; i < 3000; i++) {
    now += STEP_MS;
    uint32_t raw = 1000 + ((i * 7919) % 31) - 15;
    TEST_ASSERT_FALSE(t.update(raw, now));
  }
}

void test_press_needs_consecutive_polls() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  TEST_ASSERT_FALSE(feedN(t, 880, 2, now));   // 12 % drop, 2 polls: not yet
  TEST_ASSERT_TRUE(feedN(t, 880, 1, now));    // 3rd poll: pressed
}

void test_single_dropout_does_not_press() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  for (int i = 0; i < 50; i++) {
    feedN(t, 880, 2, now);
    TEST_ASSERT_FALSE(feedN(t, 1000, 1, now));
  }
}

void test_release_needs_consecutive_polls() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  feedN(t, 880, 3, now);
  TEST_ASSERT_TRUE(feedN(t, 1000, 4, now));
  TEST_ASSERT_FALSE(feedN(t, 1000, 1, now));
}

void test_usb_touch_reading_zero_presses() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  TEST_ASSERT_TRUE(feedN(t, 0, 3, now));
  TEST_ASSERT_FALSE(feedN(t, 1000, 5, now));
}

void test_hysteresis_holds_press_between_thresholds() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  feedN(t, 900, 3, now);
  TEST_ASSERT_TRUE(t.down());
  // 4.5 % drop: above the press threshold (940) but below release (970)
  TEST_ASSERT_TRUE(feedN(t, 955, 50, now));
}

void test_hover_between_thresholds_does_not_press() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  TEST_ASSERT_FALSE(feedN(t, 955, 50, now));
}

// ── baseline tracking ───────────────────────────────────────────────────────
void test_baseline_follows_upward_step_quickly() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 900, false, now);          // e.g. seeded while the rail was off
  feedN(t, 1000, 50, now);                // 1 s at the new untouched level
  TEST_ASSERT_UINT32_WITHIN(5, 1000, t.baseline());
  // a press relative to the NEW level is detected
  TEST_ASSERT_TRUE(feedN(t, 920, 3, now));
}

void test_slow_downward_drift_never_presses() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  // -15 % over 10 minutes (battery sag / temperature)
  const int n = 10 * 60 * 1000 / STEP_MS;
  for (int i = 0; i <= n; i++) {
    now += STEP_MS;
    uint32_t raw = 1000 - (uint32_t)(150LL * i / n);
    TEST_ASSERT_FALSE(t.update(raw, now));
  }
  TEST_ASSERT_UINT32_WITHIN(10, 850, t.baseline());
}

void test_small_downward_step_is_absorbed() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  // 5 % step (rail switching on, WiFi): between release and press thresholds
  TEST_ASSERT_FALSE(feedN(t, 950, 60 * 1000 / STEP_MS, now));
  TEST_ASSERT_UINT32_WITHIN(10, 950, t.baseline());
  TEST_ASSERT_TRUE(feedN(t, 880, 3, now));   // a real press still works
}

void test_baseline_frozen_while_pressed() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  feedN(t, 850, 3 + 250, now);              // 5 s hold
  TEST_ASSERT_TRUE(t.down());
  TEST_ASSERT_EQUAL_UINT32(1000, t.baseline());
}

void test_stuck_press_rebases_after_stuck_ms() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  // a large downward step (> press threshold) that never comes back
  feedN(t, 900, 3, now);
  TEST_ASSERT_TRUE(t.down());
  TEST_ASSERT_TRUE(feedN(t, 900, (int)(29000 / STEP_MS), now));
  bool sawRebase = false;
  for (int i = 0; i < 200 && t.down(); i++) { now += STEP_MS; t.update(900, now); sawRebase |= t.stuckRebased(); }
  TEST_ASSERT_TRUE(sawRebase);
  TEST_ASSERT_FALSE(t.down());
  TEST_ASSERT_UINT32_WITHIN(2, 900, t.baseline());
  TEST_ASSERT_TRUE(feedN(t, 820, 3, now));   // presses work at the new level
}

void test_seeded_down_releases_normally() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, true, now);            // touch wake: finger already on
  TEST_ASSERT_TRUE(feedN(t, 850, 10, now));
  TEST_ASSERT_FALSE(feedN(t, 1000, 5, now));
}

// ── rapid taps through the driver's IIR filter ──────────────────────────────
// touchRead() returns the core's smoothed value: every 10 ms
// smooth = smooth - smooth/4 + raw/4 (IDF touch_version_specific.c).
void test_twenty_quick_taps_give_twenty_presses() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, now);
  uint32_t smooth = 1000;
  int presses = 0; bool was = false;
  for (int tap = 0; tap < 20; tap++) {
    for (int ms = 0; ms < 300; ms += 10) {   // 120 ms touch, 180 ms gap (~3.3 taps/s)
      uint32_t raw = ms < 120 ? 870 : 1000;   // only a 13 % drop (through the wall)
      smooth = smooth - smooth / 4 + raw / 4;
      now += 10;
      if (now % STEP_MS == 0) {
        bool d = t.update(smooth, now);
        if (d && !was) presses++;
        was = d;
      }
    }
  }
  TEST_ASSERT_EQUAL_INT(20, presses);
}

// ── wake confirmation ───────────────────────────────────────────────────────
void test_wake_confirm_needs_consecutive_samples() {
  TouchWakeConfirm c;
  c.begin(940, 2);
  TEST_ASSERT_FALSE(c.feed(900));
  TEST_ASSERT_FALSE(c.feed(1000));   // run broken
  TEST_ASSERT_FALSE(c.feed(900));
  TEST_ASSERT_TRUE(c.feed(930));
}

void test_wake_confirm_rejects_untouched_reading() {
  TouchWakeConfirm c;
  c.begin(940, 2);
  for (int i = 0; i < 30; i++) TEST_ASSERT_FALSE(c.feed(990 + (i % 3) * 10));
}

// ── sleep margin adaptation ─────────────────────────────────────────────────
void test_false_wake_widens_margin_up_to_max() {
  TEST_ASSERT_EQUAL_UINT8(12, touchNextSleepMargin(8, false, 8, 4, 24));
  TEST_ASSERT_EQUAL_UINT8(24, touchNextSleepMargin(22, false, 8, 4, 24));
  TEST_ASSERT_EQUAL_UINT8(24, touchNextSleepMargin(24, false, 8, 4, 24));
}

void test_confirmed_wake_narrows_margin_down_to_default() {
  TEST_ASSERT_EQUAL_UINT8(15, touchNextSleepMargin(16, true, 8, 4, 24));
  TEST_ASSERT_EQUAL_UINT8(8, touchNextSleepMargin(8, true, 8, 4, 24));
  TEST_ASSERT_EQUAL_UINT8(8, touchNextSleepMargin(3, true, 8, 4, 24));   // corrupt/old value
}

// ── dynamic calibration (3.7.12) ────────────────────────────────────────────
static const TouchCalParams CALP = {
  /*minSamples*/ 32, /*baseMin*/ 150, /*baseMax*/ 4000,
  /*maxOutlierPct*/ 20, /*maxNoisePct*/ 4, /*maxPressPct*/ 25, /*maxDriftPct*/ 2,
  /*kNoise*/ 6, /*kSleepNoise*/ 12, /*pressPct*/ 3,
  /*minCounts*/ 20, /*maxCounts*/ 400,
};
static const int N = 64;
static uint32_t gRng = 1;
// Deterministic, roughly Gaussian noise in [-2a, 2a] (sum of 4 uniforms / 2).
static int noise(int a) {
  if (a <= 0) return 0;
  int s = 0;
  for (int k = 0; k < 4; k++) { gRng = gRng * 1103515245u + 12345u; s += (int)((gRng >> 16) % (2 * a + 1)) - a; }
  return s / 2;
}
static void fill(uint32_t *buf, uint32_t base, int amp, uint32_t seed) {
  gRng = seed;
  for (int i = 0; i < N; i++) buf[i] = (uint32_t)((int)base + noise(amp));
}
static TouchCal defaultsCal() { return touchCalDefaults(6, 3, 20); }

static TouchLogicConfig cfgFromCal(const TouchCal &c) {
  return TouchLogicConfig{c.pressPct, c.releasePct, c.pressCounts, 3, 5, 30000, c.releaseCounts};
}

void test_cal_quiet_pad_gets_tight_thresholds() {
  uint32_t s[N], w[N]; fill(s, 1000, 2, 7);
  TouchCalResult r = touchCalibrate(s, N, w, CALP, defaultsCal(), 0);
  TEST_ASSERT_EQUAL_INT(CAL_OK, r.reason);
  TEST_ASSERT_UINT32_WITHIN(2, 1000, r.cal.baseline);
  TEST_ASSERT_EQUAL_UINT16(20, r.cal.pressCounts);        // noise tiny -> the floor
  TEST_ASSERT_EQUAL_UINT8(3, r.cal.pressPct);
  // effective press threshold: 3 % below 1000 -- tighter than 3.7.8's fixed 6 %
  TEST_ASSERT_UINT32_WITHIN(2, 970, touchThresholdBelow(r.cal.baseline, r.cal.pressPct, r.cal.pressCounts));
  TEST_ASSERT_TRUE(touchCalPlausible(r.cal, CALP));
}

void test_cal_noisy_pad_gets_wider_thresholds() {
  uint32_t s[N], w[N]; fill(s, 800, 14, 3);   // stddev ~8 counts (~1 %)
  TouchCalResult r = touchCalibrate(s, N, w, CALP, defaultsCal(), 0);
  TEST_ASSERT_EQUAL_INT(CAL_OK, r.reason);
  float sd = r.cal.noiseX10 / 10.0f;
  TEST_ASSERT_TRUE(sd > 4.0f);
  TEST_ASSERT_TRUE(r.cal.pressCounts >= (uint16_t)(6 * sd));    // noise-derived, not the floor
  TEST_ASSERT_TRUE(r.cal.pressCounts >= r.cal.ptp);             // beyond the whole untouched band
  TEST_ASSERT_TRUE(r.cal.sleepCounts >= (uint16_t)(12 * sd));
  TEST_ASSERT_TRUE(r.cal.releaseCounts < r.cal.pressCounts);
  // wider than the quiet pad's 3 %, relative to the baseline
  TEST_ASSERT_TRUE(r.cal.pressCounts * 100 > r.cal.baseline * 3);
  TEST_ASSERT_TRUE(touchCalPlausible(r.cal, CALP));
}

void test_cal_rejects_outliers_without_shifting_baseline() {
  uint32_t s[N], w[N]; fill(s, 1000, 2, 11);
  // 8 / 64 = 12.5 % spikes and dropouts (WiFi/LED glitches)
  s[3] = 1400; s[9] = 1390; s[17] = 600; s[25] = 1410; s[33] = 580; s[41] = 1405; s[50] = 610; s[60] = 1399;
  TouchCalResult r = touchCalibrate(s, N, w, CALP, defaultsCal(), 0);
  TEST_ASSERT_EQUAL_INT(CAL_OK, r.reason);
  TEST_ASSERT_EQUAL_UINT16(8, r.outliers);
  TEST_ASSERT_UINT32_WITHIN(2, 1000, r.cal.baseline);
  TEST_ASSERT_EQUAL_UINT16(20, r.cal.pressCounts);   // spikes didn't inflate the noise
}

void test_cal_too_many_outliers_is_unstable() {
  uint32_t s[N], w[N]; fill(s, 1000, 2, 5);
  for (int i = 0; i < 16; i++) s[i * 4] = (i & 1) ? 1500 : 500;   // 25 %
  TouchCalResult r = touchCalibrate(s, N, w, CALP, defaultsCal(), 0);
  TEST_ASSERT_EQUAL_INT(CAL_UNSTABLE, r.reason);
}

void test_cal_rejected_when_touched() {
  TouchCal ref = defaultsCal();
  ref.baseline = 1000; ref.pressPct = 3; ref.pressCounts = 20;
  uint32_t s[N], w[N]; fill(s, 900, 2, 9);             // steady, but 10 % below the untouched level
  TouchCalResult r = touchCalibrate(s, N, w, CALP, ref, 1000);
  TEST_ASSERT_EQUAL_INT(CAL_TOUCHED, r.reason);
  // without a reference (or after the level-shift rule drops it) it is accepted
  r = touchCalibrate(s, N, w, CALP, ref, 0);
  TEST_ASSERT_EQUAL_INT(CAL_OK, r.reason);
}

void test_cal_higher_than_reference_is_accepted() {
  // previous calibration was taken with a finger near the pad: higher is fine
  TouchCal ref = defaultsCal(); ref.baseline = 900;
  uint32_t s[N], w[N]; fill(s, 1000, 2, 13);
  TouchCalResult r = touchCalibrate(s, N, w, CALP, ref, 900);
  TEST_ASSERT_EQUAL_INT(CAL_OK, r.reason);
}

void test_cal_rejected_when_drifting() {
  uint32_t s[N], w[N];
  for (int i = 0; i < N; i++) s[i] = 1000 - (uint32_t)(i * 50 / N);   // finger approaching: -5 %
  TouchCalResult r = touchCalibrate(s, N, w, CALP, defaultsCal(), 0);
  TEST_ASSERT_EQUAL_INT(CAL_DRIFTING, r.reason);
}

void test_cal_rejected_when_out_of_range() {
  uint32_t s[N], w[N];
  fill(s, 60, 1, 1);    // USB-touched-like / shorted pad
  TEST_ASSERT_EQUAL_INT(CAL_OUT_OF_RANGE, touchCalibrate(s, N, w, CALP, defaultsCal(), 0).reason);
  fill(s, 5000, 2, 1);
  TEST_ASSERT_EQUAL_INT(CAL_OUT_OF_RANGE, touchCalibrate(s, N, w, CALP, defaultsCal(), 0).reason);
}

void test_cal_rejected_when_too_noisy() {
  uint32_t s[N], w[N]; fill(s, 600, 60, 2);   // stddev ~5 % of the baseline
  TEST_ASSERT_EQUAL_INT(CAL_NOISY, touchCalibrate(s, N, w, CALP, defaultsCal(), 0).reason);
}

void test_cal_too_few_samples() {
  uint32_t s[N], w[N]; fill(s, 1000, 2, 1);
  TEST_ASSERT_EQUAL_INT(CAL_TOO_FEW, touchCalibrate(s, 10, w, CALP, defaultsCal(), 0).reason);
}

void test_cal_plausibility_guards_stored_values() {
  TEST_ASSERT_FALSE(touchCalPlausible(defaultsCal(), CALP));   // baseline 0 = never measured
  uint32_t s[N], w[N]; fill(s, 1000, 2, 7);
  TouchCal c = touchCalibrate(s, N, w, CALP, defaultsCal(), 0).cal;
  TEST_ASSERT_TRUE(touchCalPlausible(c, CALP));
  TouchCal bad = c; bad.pressCounts = 0;        TEST_ASSERT_FALSE(touchCalPlausible(bad, CALP));
  bad = c; bad.releaseCounts = bad.pressCounts;  TEST_ASSERT_FALSE(touchCalPlausible(bad, CALP));
  bad = c; bad.pressCounts = 390;                TEST_ASSERT_FALSE(touchCalPlausible(bad, CALP));  // > 25 % of 1000
  bad = c; bad.baseline = 9000;                  TEST_ASSERT_FALSE(touchCalPlausible(bad, CALP));
}

void test_calibrated_tracker_catches_weak_press_378_missed() {
  // Long wire: a press through the wall only drops ~4.5 %. 3.7.8's fixed 6 %
  // never saw it; a quiet pad's calibration (3 %) does.
  uint32_t s[N], w[N]; fill(s, 700, 1, 4);
  TouchCal c = touchCalibrate(s, N, w, CALP, defaultsCal(), 0).cal;
  TouchTracker old, cal; uint32_t now = 0, now2 = 0;
  old.begin(CFG, 700, false, 0);
  cal.begin(cfgFromCal(c), c.baseline, false, 0);
  TEST_ASSERT_FALSE(feedN(old, 668, 10, now));
  TEST_ASSERT_TRUE(feedN(cal, 668, 10, now2));
}

void test_noisy_calibration_never_presses_on_its_own_noise() {
  uint32_t s[N], w[N]; fill(s, 800, 14, 3);
  TouchCal c = touchCalibrate(s, N, w, CALP, defaultsCal(), 0).cal;
  TouchTracker t; uint32_t now = 0;
  t.begin(cfgFromCal(c), c.baseline, false, 0);
  gRng = 99;
  for (int i = 0; i < 3000; i++) { now += STEP_MS; TEST_ASSERT_FALSE(t.update((uint32_t)(800 + noise(14)), now)); }
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().presses);
}

void test_tracker_stats_count_presses_glitches_near_misses() {
  TouchTracker t; uint32_t now = 0;
  t.begin(CFG, 1000, false, 0);              // press < 940, release >= 970
  feedN(t, 880, 5, now); feedN(t, 1000, 10, now);   // a real press, depth 120
  feedN(t, 900, 1, now); feedN(t, 1000, 10, now);   // 1-sample dip below 940: glitch
  feedN(t, 955, 6, now); feedN(t, 1000, 10, now);   // below release, never 940: near miss
  const TouchTrackerStats &st = t.stats();
  TEST_ASSERT_EQUAL_UINT16(1, st.presses);
  TEST_ASSERT_EQUAL_UINT16(1, st.glitches);
  TEST_ASSERT_EQUAL_UINT16(1, st.nearMisses);
  TEST_ASSERT_EQUAL_UINT16(120, st.depthMax);
  TEST_ASSERT_EQUAL_UINT32(120, st.depthSum);
  t.clearStats();
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().presses);
}

// ── hold-to-sync timer (3.7.13) ─────────────────────────────────────────────
// 3.7.23: TOUCH_SYNC_HOLD_MS is 5 s (was 10 s); keep this equal to constants.h.
static const uint32_t HOLD_MS = 5000, HOLD_GAP_MS = 600;

// Feeds the same state from now (exclusive) to untilMs (inclusive) at STEP_MS.
// Returns the time the hold fired, or 0.
static uint32_t holdFeed(TouchHoldTimer &h, bool down, uint32_t &now, uint32_t untilMs) {
  uint32_t firedAt = 0;
  while (now + STEP_MS <= untilMs) { now += STEP_MS; if (h.update(down, now) && !firedAt) firedAt = now; }
  return firedAt;
}

void test_hold_fires_after_5s_of_continuous_touch_from_the_press_edge() {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  uint32_t now = 1000;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, false, now, 2000));
  uint32_t pressAt = now + STEP_MS;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, pressAt + HOLD_MS - STEP_MS));   // 4.98 s: not yet
  TEST_ASSERT_EQUAL_UINT32(pressAt + HOLD_MS, holdFeed(h, true, now, pressAt + HOLD_MS));
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, pressAt + 3 * HOLD_MS));          // once per hold
}

void test_hold_release_resets_the_timer() {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  uint32_t now = 0;
  holdFeed(h, false, now, 100);
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 4100));     // 4 s
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, false, now, 4200));    // released
  uint32_t second = now + STEP_MS;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 8200));     // 4 s again: 8 s of touch in total, not continuous
  TEST_ASSERT_EQUAL_UINT32(second + HOLD_MS, holdFeed(h, true, now, second + HOLD_MS));
}

void test_hold_after_wake_measured_from_the_wake_press() {
  // Touch wake confirmed 250 ms into setup(); setup() takes until 1800 ms, then
  // the finger stays on: the sync comes 5 s after the wake press, not earlier.
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(250);
  uint32_t now = 1800;
  TEST_ASSERT_FALSE(h.update(true, now));
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 250 + HOLD_MS - STEP_MS));
  uint32_t firedAt = holdFeed(h, true, now, 250 + HOLD_MS + 100);   // first 20 ms sample at/after 5.25 s
  TEST_ASSERT_TRUE(firedAt >= 250 + HOLD_MS && firedAt < 250 + HOLD_MS + STEP_MS);
}

void test_hold_wake_tap_release_then_retouch_starts_fresh() {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(250);
  uint32_t now = 1800;
  TEST_ASSERT_FALSE(h.update(false, now));                        // tap already lifted
  holdFeed(h, false, now, 3000);
  uint32_t retouch = now + STEP_MS;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 250 + HOLD_MS + 500));   // wake press no longer counts
  TEST_ASSERT_EQUAL_UINT32(retouch + HOLD_MS, holdFeed(h, true, now, retouch + HOLD_MS));
}

void test_hold_wake_release_between_short_presses_never_syncs() {
  // Quick taps after a touch wake (lamp cycling) must never add up to a sync.
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(250);
  uint32_t now = 1800;
  h.update(true, now);
  for (int i = 0; i < 40; i++) {
    TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, now + 600));
    TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, false, now, now + 200));
  }
}

void test_hold_needs_an_observed_edge() {
  // Pad reads down from the very first sample with no wake press behind it
  // (stuck / held through a non-touch wake): no hold until it is released.
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  uint32_t now = 0;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 30000));
  holdFeed(h, false, now, 30100);
  uint32_t pressAt = now + STEP_MS;
  TEST_ASSERT_EQUAL_UINT32(pressAt + HOLD_MS, holdFeed(h, true, now, pressAt + HOLD_MS));
}

void test_hold_restarts_after_a_sampling_gap() {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  uint32_t now = 0;
  holdFeed(h, false, now, 100);
  holdFeed(h, true, now, 3100);                                   // 3 s held
  now += 2000;                                                    // loop() blocked 2 s
  TEST_ASSERT_FALSE(h.update(true, now));
  uint32_t restart = now;
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, restart + HOLD_MS - STEP_MS));
  TEST_ASSERT_EQUAL_UINT32(restart + HOLD_MS, holdFeed(h, true, now, restart + HOLD_MS));
}

void test_hold_cancel_needs_a_release() {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  uint32_t now = 0;
  holdFeed(h, false, now, 100);
  holdFeed(h, true, now, 3000);
  h.cancel();
  TEST_ASSERT_EQUAL_UINT32(0, holdFeed(h, true, now, 20000));
}

void test_hold_with_tracker_wake_held_continuously() {
  // End to end with the tracker as the firmware seeds it on a confirmed touch
  // wake (down = true): finger kept on -> sync exactly 5 s after the wake press.
  TouchTracker t; t.begin(CFG, 1000, true, 0);
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(250);
  uint32_t now = 1800, firedAt = 0;
  while (now < 7000) { now += STEP_MS; if (h.update(t.update(850, now), now) && !firedAt) firedAt = now; }
  TEST_ASSERT_TRUE(firedAt >= 250 + HOLD_MS && firedAt < 250 + HOLD_MS + STEP_MS);
}

void test_hold_with_tracker_wake_tap_released() {
  // Wake tap already lifted when loop() starts: the seeded press is released
  // after the release debounce and nothing syncs.
  TouchTracker t; t.begin(CFG, 1000, true, 0);
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(250);
  uint32_t now = 1800; bool fired = false;
  while (now < 20000) { now += STEP_MS; fired |= h.update(t.update(1000, now), now); }
  TEST_ASSERT_FALSE(fired);
  TEST_ASSERT_FALSE(t.down());
}

// ── 3.7.15: awake taps (production config, 10 ms background sampling) ───────
// Calibrated config like Zvika's unit in 3.7.13 (press 3 %, release 1.5 %).
static const TouchLogicConfig CAL3 = {3, 1, 20, 3, 5, 30000, 10};
// Calibrated config as 3.7.15 builds it (touch_sense.cpp cfgFromCal): press
// 10 %, release 5 %, counts floors 20 / 10, press 3 x 10 ms, release 4 x 10 ms,
// stuck 30 s, sample period 10 ms, shallow-press guard 2 s.
static const TouchLogicConfig CAL15 = {10, 5, 20, 3, 4, 30000, 10, 10, 2000};
static const uint32_t SAMPLE_MS = 10;

// Driver IIR (every 10 ms: smooth = smooth - smooth/4 + raw/4), sampled every
// 10 ms like the 3.7.15 sampler. Feeds `raw` for `ms`; counts press/release
// edges.
struct Sim {
  TouchTracker t; uint32_t now = 0, smooth = 0; int presses = 0, releases = 0;
  void begin(const TouchLogicConfig &c, uint32_t base) { t.begin(c, base, false, 0); smooth = base; }
  void feed(uint32_t raw, uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += SAMPLE_MS) {
      smooth = smooth - smooth / 4 + raw / 4;
      now += SAMPLE_MS;
      bool was = t.down(), d = t.update(smooth, now);
      if (d && !was) presses++;
      if (!d && was) releases++;
    }
  }
};

void test_3715_short_tap_40ms_registers() {
  // 40 ms of contact, 50 % drop (wake presses read 380-924 on ~1190).
  Sim s; s.begin(CAL15, 1200);
  s.feed(1200, 1000);
  for (int i = 0; i < 20; i++) { s.feed(600, 40); s.feed(1200, 200); }
  TEST_ASSERT_EQUAL_INT(20, s.presses);
  TEST_ASSERT_EQUAL_INT(20, s.releases);
}

void test_3715_light_tap_15pct_registers() {
  // A light tap: only 15 % (180 counts) for 120 ms -- 3x shallower than the
  // shallowest press in the remote logs (485 counts).
  Sim s; s.begin(CAL15, 1200);
  s.feed(1200, 1000);
  for (int i = 0; i < 20; i++) { s.feed(1020, 120); s.feed(1200, 250); }
  TEST_ASSERT_EQUAL_INT(20, s.presses);
}

void test_3715_quick_double_taps_both_count() {
  // ~4 taps/s: 80 ms on, 150 ms off.
  Sim s; s.begin(CAL15, 1200);
  s.feed(1200, 500);
  for (int i = 0; i < 20; i++) { s.feed(650, 80); s.feed(1200, 150); }
  TEST_ASSERT_EQUAL_INT(20, s.presses);
}

void test_3715_noisy_baseline_never_presses_but_taps_do() {
  // Untouched pad with noise up to +-4 % for 10 minutes: no press.
  TouchTracker t; uint32_t now = 0;
  t.begin(CAL15, 1200, false, 0);
  gRng = 1234;
  for (int i = 0; i < 60000; i++) {
    now += SAMPLE_MS;
    TEST_ASSERT_FALSE(t.update((uint32_t)(1200 + noise(24)), now));
  }
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().presses);
  // ...and a short real tap on top of the noise still counts.
  int presses = 0; bool was = false; uint32_t smooth = 1200;
  for (int ms = 0; ms < 400; ms += 10) {
    uint32_t raw = (uint32_t)((ms < 50 ? 600 : 1200) + noise(24));
    smooth = smooth - smooth / 4 + raw / 4;
    now += SAMPLE_MS;
    bool d = t.update(smooth, now);
    if (d && !was) presses++;
    was = d;
  }
  TEST_ASSERT_EQUAL_INT(1, presses);
}

void test_3715_level_shift_7pct_is_not_a_press() {
  // The 3.7.13 field values: untouched pad steady at 1131 against a tracked
  // 1221 (7.4 %). 3 %: a "press" held for 30 s. 10 %: nothing.
  Sim s; s.begin(CAL15, 1221);
  s.feed(1221, 2000);
  s.feed(1131, 60000);
  TEST_ASSERT_EQUAL_INT(0, s.presses);
  TEST_ASSERT_UINT32_WITHIN(15, 1131, s.t.baseline());    // tracked down meanwhile
  s.feed(600, 60); s.feed(1131, 300);                       // a real tap still works
  TEST_ASSERT_EQUAL_INT(1, s.presses);
}

void test_3715_old_3pct_tracker_misses_taps_during_a_shift() {
  // Root cause in one picture: 3.7.14's tracker (3 %, 20 ms) on the same
  // 7.4 % shift sits "pressed", so 10 taps during the next 20 s make no
  // press edge; 3.7.15's makes all 10.
  TouchTracker old; uint32_t now = 0;
  old.begin(CAL3, 1221, false, 0);
  int oldPresses = 0; bool was = false;
  auto feedOld = [&](uint32_t raw, uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += STEP_MS) {
      now += STEP_MS; bool d = old.update(raw, now);
      if (d && !was) oldPresses++;
      was = d;
    }
  };
  feedOld(1221, 2000);
  feedOld(1131, 1000);                     // the shift: one phantom press
  int phantom = oldPresses;
  for (int i = 0; i < 10; i++) { feedOld(600, 100); feedOld(1131, 1900); }
  TEST_ASSERT_EQUAL_INT(1, phantom);
  TEST_ASSERT_EQUAL_INT(phantom, oldPresses);   // none of the 10 taps registered

  Sim s; s.begin(CAL15, 1221);
  s.feed(1221, 2000);
  s.feed(1131, 1000);
  for (int i = 0; i < 10; i++) { s.feed(600, 100); s.feed(1131, 1900); }
  TEST_ASSERT_EQUAL_INT(10, s.presses);
}

void test_3715_press_ending_on_a_shifted_level_releases_in_2s() {
  // A finger lifts, but the untouched level is now 6.25 % lower (1125: below
  // the 5 % release line 1140, above the 10 % press line 1080). The shallow
  // guard re-baselines after 2 s instead of the 30 s stuck guard.
  Sim s; s.begin(CAL15, 1200);
  s.feed(1200, 1000);
  s.feed(600, 500);
  TEST_ASSERT_TRUE(s.t.down());
  uint32_t lift = s.now;
  while (s.t.down() && s.now - lift < 5000) s.feed(1125, SAMPLE_MS);
  TEST_ASSERT_FALSE(s.t.down());
  TEST_ASSERT_TRUE(s.now - lift >= 2000 && s.now - lift <= 2200);
  TEST_ASSERT_EQUAL_UINT16(1, s.t.stats().shallowRebases);
  TEST_ASSERT_EQUAL_UINT16(0, s.t.stats().stuck);
  TEST_ASSERT_UINT32_WITHIN(5, 1125, s.t.baseline());
  s.feed(1125, 300); s.feed(600, 60); s.feed(1125, 300);
  TEST_ASSERT_EQUAL_INT(2, s.presses);
}

void test_3715_long_real_hold_is_not_cut_by_the_shallow_guard() {
  Sim s; s.begin(CAL15, 1200);
  s.feed(1200, 500);
  s.feed(600, 20000);                      // 20 s deep hold
  TEST_ASSERT_TRUE(s.t.down());
  TEST_ASSERT_EQUAL_INT(1, s.presses);
  TEST_ASSERT_EQUAL_UINT16(0, s.t.stats().shallowRebases);
}

void test_3715_near_miss_counts_dips_past_half_the_press_drop() {
  // Press line 1080, near-miss line 1140 (half-way). Raw values, no IIR, so
  // the depth is exact.
  TouchTracker t; uint32_t now = 0;
  t.begin(CAL15, 1200, false, 0);
  TEST_ASSERT_EQUAL_UINT32(1080, t.pressThreshold());
  TEST_ASSERT_EQUAL_UINT32(1140, t.nearMissThreshold());
  for (int i = 0; i < 50; i++) { now += SAMPLE_MS; t.update(1200, now); }
  for (int i = 0; i < 10; i++) { now += SAMPLE_MS; t.update(1110, now); }   // 90 deep, 100 ms
  for (int i = 0; i < 50; i++) { now += SAMPLE_MS; t.update(1200, now); }
  for (int i = 0; i < 10; i++) { now += SAMPLE_MS; t.update(1150, now); }   // 50: not even half-way
  for (int i = 0; i < 50; i++) { now += SAMPLE_MS; t.update(1200, now); }
  for (int i = 0; i < 10; i++) { now += SAMPLE_MS; t.update(1130, now); }   // 70 deep
  for (int i = 0; i < 50; i++) { now += SAMPLE_MS; t.update(1200, now); }
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().presses);
  TEST_ASSERT_EQUAL_UINT16(2, t.stats().nearMisses);
  TEST_ASSERT_UINT16_WITHIN(2, 90, t.stats().nearMissDepthMax);   // the baseline creeps ~1 count meanwhile
  TEST_ASSERT_UINT16_WITHIN(2, 70, t.stats().nearMissDepthMin);
}

void test_3715_baseline_rates_scale_with_the_sample_period() {
  // Same time constants at 10 ms as the 20 ms tests above.
  TouchTracker t; uint32_t now = 0;
  t.begin(CAL15, 900, false, now);
  for (int i = 0; i < 100; i++) { now += SAMPLE_MS; t.update(1000, now); }   // 1 s
  TEST_ASSERT_UINT32_WITHIN(5, 1000, t.baseline());
  TouchTracker d; now = 0;
  d.begin(CAL15, 1000, false, 0);
  const int n = 10 * 60 * 1000 / SAMPLE_MS;   // -15 % over 10 minutes
  for (int i = 0; i <= n; i++) { now += SAMPLE_MS; TEST_ASSERT_FALSE(d.update(1000 - (uint32_t)(150LL * i / n), now)); }
  TEST_ASSERT_UINT32_WITHIN(10, 850, d.baseline());
}

void test_3715_cal_upgrade_raises_an_old_3pct_floor() {
  TouchCal old = touchCalDefaults(3, 1, 20);
  old.baseline = 1205; old.pressCounts = 24; old.releaseCounts = 12; old.sleepCounts = 24;
  TouchCal u = touchCalUpgrade(old, 10);
  TEST_ASSERT_EQUAL_UINT8(10, u.pressPct);
  TEST_ASSERT_EQUAL_UINT8(5, u.releasePct);
  TEST_ASSERT_EQUAL_UINT32(1205, u.baseline);
  TEST_ASSERT_EQUAL_UINT16(24, u.pressCounts);
  TEST_ASSERT_TRUE(touchCalPlausible(u, CALP));
  TouchCal same = touchCalUpgrade(u, 10);
  TEST_ASSERT_EQUAL_UINT8(10, same.pressPct);
  TouchCal higher = old; higher.pressPct = 12; higher.releasePct = 6;
  TEST_ASSERT_EQUAL_UINT8(12, touchCalUpgrade(higher, 10).pressPct);   // never lowered
  // The upgraded thresholds on Zvika's ~1205 baseline: press < 1085, release >= 1145.
  TouchTracker t; t.begin(cfgFromCal(u), u.baseline, false, 0);
  TEST_ASSERT_EQUAL_UINT32(1085, t.pressThreshold());
  TEST_ASSERT_EQUAL_UINT32(1145, t.releaseThreshold());
}

// ── 3.7.16: hold-to-sync on sharp-edged presses; first press after a wake ───
// Zvika's unit (remote logs): awake baseline ~1220, press line 10 % (1098),
// release line 5 % (1159). Presses in the 3.7.14 stats windows were 149-165
// counts deep on average, 238 at most (12-20 %); 3.7.14-3.7.15's hold-to-sync
// gate needed >= 15 % (1037) and dropped out after 100 ms above it.
//
// Dev = one 10 ms sample through the driver IIR -> tracker -> hold timer, the
// way touch_sense.cpp + main.cpp chain them (touchHold.update(down &&
// pressSharp(), now, continuous)), plus the lamp: every press edge cycles
// off -> 1 -> 2 -> 3 -> off (lamp -1, 0, 1, 2), a fired hold restores the
// level from before that press (main.cpp runHoldSync()).
static const uint32_t BASE16 = 1220;

struct Dev {
  TouchTracker t; TouchHoldTimer h;
  uint32_t now = 0, smooth = 0;
  int lamp = -1, lampBefore = -1, presses = 0, syncs = 0;
  uint32_t lastPressAt = 0, firedAt = 0;
  bool sampling = true;   // false: nothing reads the pad (3.7.15 setup() after a touch wake)
  static int next(int l) { return l + 1 >= 3 ? -1 : l + 1; }
  void begin(int level) {
    t.begin(CAL15, BASE16, false, 0); h.begin(HOLD_MS, HOLD_GAP_MS);
    smooth = BASE16; lamp = level; now = 0;
  }
  // Confirmed touch wake: touchSenseBegin() seeds the tracker pressed + sharp,
  // setup() steps the lamp and starts the hold at the confirm.
  void wake(int levelBefore, uint32_t fingerRaw, uint32_t confirmMs) {
    t.begin(CAL15, BASE16, true, confirmMs); t.seedSharp(true);
    h.begin(HOLD_MS, HOLD_GAP_MS); h.wakePress(confirmMs);
    lampBefore = levelBefore; lamp = next(levelBefore);
    smooth = fingerRaw; now = confirmMs;
  }
  void feed(uint32_t raw, uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += SAMPLE_MS) {
      smooth = smooth - smooth / 4 + raw / 4;   // the driver's IIR runs regardless
      now += SAMPLE_MS;
      if (!sampling) continue;
      bool was = t.down(), d = t.update(smooth, now);
      if (d && !was) { presses++; lastPressAt = now; lampBefore = lamp; lamp = next(lamp); }
      if (h.update(d && t.pressSharp(), now, true)) { syncs++; firedAt = now; lamp = lampBefore; }
    }
  }
  // A resting finger that eases and presses again: 13-18 % (1000-1060),
  // crossing the old 15 % deep line (1037) every 600 ms.
  void lightHold(uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += 600) { feed(1000, 300); feed(1060, 300); }
  }
};

void test_3716_wake_quick_second_press_answered_like_later_presses() {
  // Wake press (off -> 1) confirmed at 80 ms, finger off at 200 ms, then the
  // 1 -> 2 tap at 450 ms, 2 -> 3 at 1500 ms, 3 -> off at 2500 ms (100 ms
  // taps, 50 % deep). 3.7.16 samples from the rail-on at ~240 ms: each step
  // is detected the same 30 ms (3 x 10 ms debounce + IIR) after the finger.
  Dev d; d.wake(-1, 610, 80);
  TEST_ASSERT_EQUAL_INT(0, d.lamp);                  // level 1 from the wake press
  d.sampling = false; d.feed(610, 120); d.feed(BASE16, 40);   // up to 240 ms: rail ramping, not sampled
  d.sampling = true;  d.feed(BASE16, 210);                    // the seeded wake press releases
  TEST_ASSERT_FALSE(d.t.down());
  uint32_t lat[3]; const uint32_t at[3] = {450, 1500, 2500};
  for (int i = 0; i < 3; i++) {
    d.feed(BASE16, at[i] - d.now);
    uint32_t down = d.now; int before = d.presses;
    d.feed(610, 100); d.feed(BASE16, 300);
    TEST_ASSERT_EQUAL_INT(before + 1, d.presses);
    lat[i] = d.lastPressAt - down;
  }
  TEST_ASSERT_EQUAL_INT(-1, d.lamp);                 // 1 -> 2 -> 3 -> off
  TEST_ASSERT_EQUAL_UINT32(lat[1], lat[0]);          // 1 -> 2 as quick as 2 -> 3 ...
  TEST_ASSERT_EQUAL_UINT32(lat[2], lat[0]);          // ... and 3 -> off
  TEST_ASSERT_TRUE(lat[0] <= 40);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
}

void test_3716_old_315_setup_window_loses_or_merges_the_second_press() {
  // The 3.7.15 picture: nothing sampled until setup() ended (say 900 ms).
  // (a) A tap inside that window is gone: the tracker only sees "up" and
  //     releases the seeded wake press.
  Dev a; a.wake(-1, 610, 80);
  a.sampling = false;
  a.feed(610, 120); a.feed(BASE16, 250); a.feed(610, 100); a.feed(BASE16, 350);   // tap at 450-550 ms
  a.sampling = true; a.feed(BASE16, 300);
  TEST_ASSERT_EQUAL_INT(0, a.presses);               // 1 -> 2 never happened
  TEST_ASSERT_EQUAL_INT(0, a.lamp);
  // (b) A tap still held when setup() ends merges into the wake press: no edge,
  //     no step until the NEXT tap.
  Dev b; b.wake(-1, 610, 80);
  b.sampling = false;
  b.feed(610, 120); b.feed(BASE16, 500); b.feed(610, 200);   // second press from 700 ms, held over 900
  b.sampling = true; b.feed(610, 100); b.feed(BASE16, 300);
  TEST_ASSERT_EQUAL_INT(0, b.presses);
  TEST_ASSERT_EQUAL_INT(0, b.lamp);
  // 3.7.16 (sampling from the rail-on) on the same two sequences: one step each.
  Dev c; c.wake(-1, 610, 80);
  c.sampling = false; c.feed(610, 120); c.feed(BASE16, 40);
  c.sampling = true;  c.feed(BASE16, 210); c.feed(610, 100); c.feed(BASE16, 650);
  TEST_ASSERT_EQUAL_INT(1, c.presses);
  TEST_ASSERT_EQUAL_INT(1, c.lamp);
  Dev e; e.wake(-1, 610, 80);
  e.sampling = false; e.feed(610, 120); e.feed(BASE16, 40);
  e.sampling = true;  e.feed(BASE16, 460); e.feed(610, 300); e.feed(BASE16, 300);
  TEST_ASSERT_EQUAL_INT(1, e.presses);
  TEST_ASSERT_EQUAL_INT(1, e.lamp);
}

void test_3716_light_hold_5s_awake_from_each_level_syncs_once() {
  const int levels[4] = {-1, 0, 1, 2};   // off, 1, 2, 3
  for (int k = 0; k < 4; k++) {
    Dev d; d.begin(levels[k]);
    d.feed(BASE16, 1000);
    d.lightHold(5800);
    TEST_ASSERT_EQUAL_INT(1, d.presses);             // one press: no release/re-press while easing
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_EQUAL_UINT32(d.lastPressAt + HOLD_MS, d.firedAt);   // 5 s from the press edge (3.7.23)
    TEST_ASSERT_EQUAL_INT(levels[k], d.lamp);        // sync restores the pre-press level
    d.lightHold(6000);                               // keep holding: still exactly one
    d.feed(BASE16, 1000);
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
  }
}

void test_3716_firm_hold_5s_awake_from_each_level_syncs_once() {
  const int levels[4] = {-1, 0, 1, 2};
  for (int k = 0; k < 4; k++) {
    Dev d; d.begin(levels[k]);
    d.feed(BASE16, 1000);
    d.feed(600, 7000);
    d.feed(BASE16, 2000);
    TEST_ASSERT_EQUAL_INT(1, d.presses);
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_EQUAL_UINT32(d.lastPressAt + HOLD_MS, d.firedAt);
    TEST_ASSERT_EQUAL_INT(levels[k], d.lamp);
  }
}

void test_3716_press_keeps_its_release_hysteresis() {
  // 3.7.15 took the release reference from the last pre-press sample above
  // the press line -- with the IIR that is a sample half-way down the edge,
  // so release sat AT the press line. A finger easing to 9.4 % (1105: above
  // the press line 1098, below the release line 1159) released at once and
  // the next dip was a new press (lamp step, hold restart). Now it stays one
  // press (the 2 s shallow guard still ends a pad that really sits there).
  Dev d; d.begin(0);
  d.feed(BASE16, 500);
  d.feed(1050, 300);
  TEST_ASSERT_TRUE(d.t.down());
  TEST_ASSERT_UINT32_WITHIN(2, BASE16, d.t.prePress());   // the untouched level, not the edge
  for (int i = 0; i < 8; i++) { d.feed(1105, 150); d.feed(1050, 150); }
  TEST_ASSERT_TRUE(d.t.down());
  TEST_ASSERT_EQUAL_INT(1, d.presses);
  d.feed(BASE16, 200);
  TEST_ASSERT_FALSE(d.t.down());
}

void test_3716_hold_from_sleep_syncs_once_5s_after_the_wake_press() {
  // Wake by touch, keep holding (light 13-18 % awake): one sync, timed from
  // the confirm at 80 ms. setup() drains the sampler only between its init
  // steps (gaps of 300-700 ms) -- no samples lost, so no hold restart.
  for (int light = 0; light < 2; light++) {
    Dev d; d.wake(1, 1000, 80);                      // level 2 -> 3
    TEST_ASSERT_EQUAL_INT(2, d.lamp);
    d.sampling = false; d.feed(1000, 160);
    d.sampling = true;
    if (light) d.lightHold(6400); else d.feed(700, 6400);
    TEST_ASSERT_EQUAL_INT(0, d.presses);             // the wake press itself, no new edge
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_TRUE(d.firedAt >= 80 + HOLD_MS && d.firedAt < 80 + HOLD_MS + SAMPLE_MS);
    TEST_ASSERT_EQUAL_INT(1, d.lamp);                // back to level 2
  }
}

void test_3716_hold_gap_ignored_when_no_samples_were_lost() {
  // handleTouch() calls during setup() 300-700 ms apart with the sampler
  // running: continuous = true, the wake hold keeps its start. Samples lost
  // (ring overflow): restart conservatively, as before.
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  h.wakePress(80);
  const uint32_t calls[] = {300, 650, 1350, 1700, 2100};
  for (uint32_t c : calls) TEST_ASSERT_FALSE(h.update(true, c, true));
  uint32_t now = 2100, firedAt = 0;
  while (now < 6000) { now += SAMPLE_MS; if (h.update(true, now, true) && !firedAt) firedAt = now; }
  TEST_ASSERT_TRUE(firedAt >= 80 + HOLD_MS && firedAt < 80 + HOLD_MS + SAMPLE_MS);
  TouchHoldTimer g; g.begin(HOLD_MS, HOLD_GAP_MS);
  g.wakePress(80);
  for (uint32_t c : calls) g.update(true, c, false);
  TEST_ASSERT_EQUAL_UINT32(2100 - 1350, g.heldMs(2100));   // restarted at 1350 (650 -> 1350: 700 ms gap)
}

void test_3716_slow_drift_without_an_edge_never_syncs() {
  // The untouched level sinks 20 % over 6 s (much faster than anything in the
  // logs) and stays there for a minute: the tracker may call it a press, but
  // it has no sharp edge, so the hold never starts.
  Dev d; d.begin(0);
  d.feed(BASE16, 1000);
  for (int i = 0; i < 600; i++) d.feed(BASE16 - (uint32_t)(244 * i / 600), SAMPLE_MS);
  d.feed(976, 60000);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  // A slow 0.2 %/s drift over 2 minutes is tracked: not even a press.
  Dev s; s.begin(0);
  for (int i = 0; i < 12000; i++) s.feed(BASE16 - (uint32_t)(290LL * i / 12000), SAMPLE_MS);
  TEST_ASSERT_EQUAL_INT(0, s.presses);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
}

void test_3716_drift_press_is_not_sharp_but_a_finger_is() {
  Dev d; d.begin(0);
  d.feed(BASE16, 1000);
  // 20 % in 2 s: ~1.2 counts per sample, ~20 inside the pre-press window.
  for (int i = 0; i < 200 && !d.t.down(); i++) d.feed(BASE16 - (uint32_t)(244 * i / 200), SAMPLE_MS);
  for (int i = 0; i < 1000 && !d.t.down(); i++) d.feed(976, SAMPLE_MS);
  TEST_ASSERT_TRUE(d.t.down());
  TEST_ASSERT_FALSE(d.t.pressSharp());
  TEST_ASSERT_TRUE(d.t.edgeDrop() < 61);
  Dev f; f.begin(0);
  f.feed(BASE16, 1000);
  f.feed(1060, 100);                                 // a light 13 % touch
  TEST_ASSERT_TRUE(f.t.down());
  TEST_ASSERT_TRUE(f.t.pressSharp());
  // A finger found on the pad (non-touch wake, touchNeedRelease) is not an edge.
  TouchTracker t; t.begin(CAL15, BASE16, true, 0);
  TEST_ASSERT_FALSE(t.pressSharp());
}

void test_3716_release_before_5s_never_syncs() {
  Dev d; d.begin(1);
  d.feed(BASE16, 1000);
  d.feed(700, 4500);
  d.feed(BASE16, 3000);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  d.lightHold(4600);                                 // a second, separate 4.6 s hold
  d.feed(BASE16, 3000);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  TEST_ASSERT_EQUAL_INT(2, d.presses);
  // From sleep: wake press held ~4 s, released.
  Dev w; w.wake(0, 800, 80);
  w.sampling = false; w.feed(800, 160); w.sampling = true;
  w.feed(800, 3800); w.feed(BASE16, 3000);
  TEST_ASSERT_EQUAL_INT(0, w.syncs);
}

// 3.7.23: the hold is 5 s (Zvika 2026-11-02, was 10 s). Production config end
// to end: a firm press released just short of 5 s never syncs; the next one,
// kept on, syncs exactly 5 s after its edge -- once, well before the old 10 s.
void test_3723_hold_is_5s_from_the_edge_and_just_under_is_not_enough() {
  TEST_ASSERT_EQUAL_UINT32(5000, HOLD_MS);
  Dev d; d.begin(0);
  d.feed(BASE16, 1000);
  d.feed(700, 4800);                                 // edge ~40 ms in, release ~120 ms after lift: ~4.88 s held
  d.feed(BASE16, 2000);
  TEST_ASSERT_EQUAL_INT(1, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  d.feed(700, 5200);
  TEST_ASSERT_EQUAL_INT(2, d.presses);
  TEST_ASSERT_EQUAL_INT(1, d.syncs);
  TEST_ASSERT_EQUAL_UINT32(d.lastPressAt + 5000, d.firedAt);
  d.feed(700, 6000);                                 // still held past 10 s in total: still one sync
  d.feed(BASE16, 1000);
  TEST_ASSERT_EQUAL_INT(1, d.syncs);
}

void test_3716_post_sync_level_shift_never_syncs_again() {
  // 3.7.14's double sync, end to end on the production config: a 5 s hold
  // -> sync (blocking 9 s, no samples) -> finger lifted -> the untouched pad
  // jumps 7.4 % low in one step (1130) and stays there a minute. The step
  // is sharp but never reaches the 10 % press line: no press, no sync.
  Dev d; d.begin(0);
  d.feed(BASE16, 1000);
  d.feed(700, 5500);
  TEST_ASSERT_EQUAL_INT(1, d.syncs);
  d.sampling = false; d.feed(BASE16, 9000); d.sampling = true;   // the sync itself
  d.feed(BASE16, 500);
  d.feed(1130, 60000);
  TEST_ASSERT_EQUAL_INT(1, d.syncs);
  TEST_ASSERT_EQUAL_INT(1, d.presses);
  // The 3.7.13 field case 1170 vs 1215 (3.7 %), and a LED-load step while awake.
  Dev s; s.begin(0);
  s.feed(BASE16, 2000);
  s.feed(1175, 40000);
  TEST_ASSERT_EQUAL_INT(0, s.presses);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
}

void test_3716_quick_taps_after_a_wake_never_sync() {
  Dev d; d.wake(-1, 610, 80);
  d.sampling = false; d.feed(610, 160); d.sampling = true;
  d.feed(BASE16, 300);
  for (int i = 0; i < 40; i++) { d.feed(650, 80); d.feed(BASE16, 150); }
  TEST_ASSERT_EQUAL_INT(40, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
}

void test_3716_latency_summary() {
  TouchLatency l;
  TEST_ASSERT_EQUAL_UINT16(0, l.avg());
  l.add(30); l.add(40); l.add(500);
  TEST_ASSERT_EQUAL_UINT16(3, l.n);
  TEST_ASSERT_EQUAL_UINT16(190, l.avg());
  TEST_ASSERT_EQUAL_UINT16(500, l.max);
  l.add(100000);
  TEST_ASSERT_EQUAL_UINT16(0xFFFF, l.max);
}

// ── 3.7.17: pre-sleep release wait vs a stale seeded press ─────────────────
// Field case (3.7.16 OTA, ev=sleep pad_held_no_touch_wake base=1286
// spread(raw)=1126): the confirmed wake press was seeded against base 1286;
// the pad then read a steady 1126 (= the calibrated untouched level) and the
// tracker never released it within the 10 s wait.
void test_3717_stale_seeded_press_never_releases_but_untouched_run_does() {
  TouchTracker t; t.begin(CAL15, 1286, true, 0);
  uint32_t calLine = touchThresholdBelow(1126, 10, 20);   // press line of the calibration (1014)
  TouchUntouchedRun u; u.begin(calLine, 25);
  uint32_t now = 0; int doneAt = -1;
  for (int i = 0; i < 1000; i++) {            // the whole 10 s wait, 10 ms apart
    now += SAMPLE_MS;
    TEST_ASSERT_TRUE(t.update(1126 + (i % 3), now));   // the tracker alone: still "pressed"
    if (u.feed(1126 + (i % 3)) && doneAt < 0) doneAt = i;
  }
  TEST_ASSERT_EQUAL_INT(24, doneAt);          // 250 ms in, not 10 s
  t.rebase(1126);
  TEST_ASSERT_FALSE(t.down());
}

void test_3717_untouched_run_ignores_a_real_finger_and_no_calibration() {
  uint32_t calLine = touchThresholdBelow(1126, 10, 20);
  TouchUntouchedRun u; u.begin(calLine, 25);
  for (int i = 0; i < 1000; i++) TEST_ASSERT_FALSE(u.feed(800 + (i % 40)));   // held finger (depth 150-370 seen)
  // One dip below the line restarts the run.
  for (int i = 0; i < 24; i++) TEST_ASSERT_FALSE(u.feed(1120));
  TEST_ASSERT_FALSE(u.feed(1000));
  for (int i = 0; i < 24; i++) TEST_ASSERT_FALSE(u.feed(1120));
  TEST_ASSERT_TRUE(u.feed(1120));
  // No calibration (line 0): never declares untouched (old behaviour).
  TouchUntouchedRun none; none.begin(0, 25);
  for (int i = 0; i < 100; i++) TEST_ASSERT_FALSE(none.feed(1200));
}

// ── 3.7.24 / 3.7.25: touch sensitivity (owner slider, awake taps only) ──────
// 3.7.25 stores the PHYSICAL awake press drop (x10 = tenths of a % of the
// untouched baseline, 0 = calibrated default) instead of 3.7.24's 1..9 level.
// The 3.7.23 awake config exactly as touch_sense.cpp built it (cfgFromCal).
static TouchLogicConfig cfg3723(const TouchCal &c) {
  return TouchLogicConfig{c.pressPct, c.releasePct, c.pressCounts, 3, 4, 30000,
                          c.releaseCounts, 10, 2000};
}
static TouchLogicConfig kTiming3724() {
  return TouchLogicConfig{0, 0, 0, 3, 4, 30000, 0, 10, 2000, 0};
}
static TouchCal calWith(uint32_t base, uint16_t pressCounts) {
  TouchCal c{};
  c.baseline = base; c.pressPct = 10; c.releasePct = 5;
  c.pressCounts = pressCounts; c.releaseCounts = (uint16_t)(pressCounts / 2 ? pressCounts / 2 : 1);
  c.sleepCounts = 20;
  return c;
}
static void thrAt(const TouchLogicConfig &cfg, uint32_t base, uint32_t &p, uint32_t &r) {
  TouchTracker t; t.begin(cfg, base, false, 0);
  p = t.pressThreshold(); r = t.releaseThreshold();
}
// One tap `depth` counts deep for 120 ms on an untouched level `base` (10 ms samples).
static uint16_t tapPresses(const TouchLogicConfig &cfg, uint32_t base, uint32_t depth) {
  TouchTracker t; t.begin(cfg, base, false, 0);
  uint32_t now = 0;
  for (int i = 0; i < 100; i++) { now += 10; t.update(base, now); }
  for (int i = 0; i < 12; i++)  { now += 10; t.update(base - depth, now); }
  for (int i = 0; i < 50; i++)  { now += 10; t.update(base, now); }
  return t.stats().presses;
}
// 3.7.24's own math (copied verbatim, frozen) for the migration check.
static uint32_t drop3724(uint32_t d0, uint32_t b, uint16_t floor_, int level) {
  static const uint16_t s[9] = {200, 170, 145, 120, 100, 85, 70, 55, 40};
  if (level == 5) return d0;
  uint32_t d = (d0 * s[level - 1] + 50) / 100;
  uint32_t hi = b * 25 / 100; if (d > hi) d = hi;
  uint32_t lo = b * 4 / 100; if (lo < floor_) lo = floor_; if (d < lo) d = lo;
  return d;
}

void test_3725_default_and_10pct_are_exactly_the_3723_threshold() {
  const uint32_t bases[] = {150, 300, 959, 1025, 1147, 1200, 2500, 4000};
  const uint16_t floors[] = {20, 21, 47, 120, 200, 400};
  for (uint32_t b : bases) for (uint16_t f : floors) {
    TouchCal c = calWith(b, f);
    uint32_t p0, r0, pd, rd, p10, r10;
    thrAt(cfg3723(c), b, p0, r0);
    thrAt(touchAwakeConfig(c, kTiming3724(), kTouchDropDefaultX10), b, pd, rd);   // unset
    thrAt(touchAwakeConfig(c, kTiming3724(), 100), b, p10, r10);                  // 10.0 % stored
    TEST_ASSERT_EQUAL_UINT32(p0, pd);  TEST_ASSERT_EQUAL_UINT32(r0, rd);
    TEST_ASSERT_EQUAL_UINT32(p0, p10); TEST_ASSERT_EQUAL_UINT32(r0, r10);
    TEST_ASSERT_EQUAL_UINT32(touchThresholdBelow(b, 10, f), pd);
  }
  // Zvika's unit (11-02 log): base 1147, pressCounts 20 -> press < 1033 (drop 114).
  uint32_t p, r; thrAt(touchAwakeConfig(calWith(1147, 20), kTiming3724(), 0), 1147, p, r);
  TEST_ASSERT_EQUAL_UINT32(1033, p);
}

void test_3725_conversion_and_clamping() {
  // x10 clamp: <= 0 = default, else 40..250
  TEST_ASSERT_EQUAL_UINT16(0, touchDropClampX10(0));
  TEST_ASSERT_EQUAL_UINT16(0, touchDropClampX10(-5));
  TEST_ASSERT_EQUAL_UINT16(40, touchDropClampX10(1));
  TEST_ASSERT_EQUAL_UINT16(40, touchDropClampX10(40));
  TEST_ASSERT_EQUAL_UINT16(145, touchDropClampX10(145));
  TEST_ASSERT_EQUAL_UINT16(250, touchDropClampX10(250));
  TEST_ASSERT_EQUAL_UINT16(250, touchDropClampX10(251));
  TEST_ASSERT_EQUAL_UINT16(250, touchDropClampX10(100000));
  // percent -> x10 (stored/transmitted float), rounded to 0.1 %
  TEST_ASSERT_EQUAL_UINT16(100, touchDropPctToX10(10.0));
  TEST_ASSERT_EQUAL_UINT16(145, touchDropPctToX10(14.5));
  TEST_ASSERT_EQUAL_UINT16(103, touchDropPctToX10(10.26));
  TEST_ASSERT_EQUAL_UINT16(102, touchDropPctToX10(10.24));
  TEST_ASSERT_EQUAL_UINT16(40, touchDropPctToX10(4.0));
  TEST_ASSERT_EQUAL_UINT16(40, touchDropPctToX10(0.1));      // below the floor -> 4 %
  TEST_ASSERT_EQUAL_UINT16(250, touchDropPctToX10(25.0));
  TEST_ASSERT_EQUAL_UINT16(250, touchDropPctToX10(80.0));    // above the cap -> 25 %
  TEST_ASSERT_EQUAL_UINT16(250, touchDropPctToX10(1e300));
  TEST_ASSERT_EQUAL_UINT16(0, touchDropPctToX10(0.0));       // unset / junk -> default
  TEST_ASSERT_EQUAL_UINT16(0, touchDropPctToX10(-3.0));
  TEST_ASSERT_EQUAL_UINT16(0, touchDropPctToX10(0.0 / 0.0));
  TEST_ASSERT_EQUAL_UINT16(0, touchDropPctToX10(1.0 / 0.0));
  // the tracker config clamps too (a raw x10 from anywhere)
  TEST_ASSERT_EQUAL_UINT16(250, touchAwakeConfig(calWith(1000, 20), kTiming3724(), 9999).pressDropX10);
  TEST_ASSERT_EQUAL_UINT16(40, touchAwakeConfig(calWith(1000, 20), kTiming3724(), 3).pressDropX10);
  // 3.7.24 level -> physical (frozen table; 5 and 0 = default; junk clamped like 3.7.24 did)
  const uint16_t want[10] = {0, 200, 170, 145, 120, 0, 85, 70, 55, 40};
  for (int lv = 0; lv <= 9; lv++) TEST_ASSERT_EQUAL_UINT16(want[lv], touchDropFromLegacyLevel(lv));
  TEST_ASSERT_EQUAL_UINT16(200, touchDropFromLegacyLevel(-7));
  TEST_ASSERT_EQUAL_UINT16(40, touchDropFromLegacyLevel(42));
}

void test_3725_migrated_level_keeps_the_3724_threshold() {
  // Every 3.7.24 level, converted, lands within 1 count of what 3.7.24 did
  // (3.7.24 rounded d0 x scale; 3.7.25 floors baseline x pct), on the
  // calibrations where the 10 % floor sets d0 (Zvika's unit: 1147 / 20).
  const uint32_t bases[] = {300, 959, 1025, 1147, 2000, 4000};
  for (uint32_t b : bases) for (int lv = 1; lv <= 9; lv++) {
    TouchCal c = calWith(b, 20);
    if (b / 10 < 20) continue;   // noise floor sets d0: 3.7.24 scaled counts, see the noisy case below
    uint32_t d0 = b - touchThresholdBelow(b, 10, 20);
    uint32_t p, r; thrAt(touchAwakeConfig(c, kTiming3724(), touchDropFromLegacyLevel(lv)), b, p, r);
    int32_t diff = (int32_t)(b - p) - (int32_t)drop3724(d0, b, 20, lv);
    TEST_ASSERT_TRUE(diff >= -1 && diff <= 1);
    TEST_ASSERT_TRUE(r > p && r < b);
  }
  // Zvika's unit, by level: 3.7.25 drops 229/194/166/137/114/97/80/63/45 counts.
  const uint32_t z[9] = {229, 194, 166, 137, 114, 97, 80, 63, 45};
  for (int lv = 1; lv <= 9; lv++) {
    uint32_t p, r; thrAt(touchAwakeConfig(calWith(1147, 20), kTiming3724(), touchDropFromLegacyLevel(lv)), 1147, p, r);
    TEST_ASSERT_EQUAL_UINT32(z[lv - 1], 1147 - p);
  }
}

void test_3725_bigger_drop_is_less_sensitive() {
  const uint32_t bases[] = {300, 1025, 1147, 3000};
  for (uint32_t b : bases) {
    TouchCal c = calWith(b, 20);
    uint32_t prevP = 0xFFFFFFFFu;
    for (uint16_t x10 = kTouchDropMinX10; x10 <= kTouchDropMaxX10; x10++) {
      uint32_t p, r; thrAt(touchAwakeConfig(c, kTiming3724(), x10), b, p, r);
      TEST_ASSERT_TRUE(p <= prevP);   // press line moves down = bigger drop needed
      prevP = p;
    }
  }
  uint32_t p, r;
  thrAt(touchAwakeConfig(calWith(1147, 20), kTiming3724(), 145), 1147, p, r);
  TEST_ASSERT_EQUAL_UINT32(1147 - 166, p);   // 14.5 % of 1147 = 166.3 -> 166
  thrAt(touchAwakeConfig(calWith(1147, 20), kTiming3724(), 40), 1147, p, r);
  TEST_ASSERT_EQUAL_UINT32(1147 - 45, p);    // 4.0 % -> 45
  thrAt(touchAwakeConfig(calWith(1147, 20), kTiming3724(), 250), 1147, p, r);
  TEST_ASSERT_EQUAL_UINT32(1147 - 286, p);   // 25.0 % -> 286
}

void test_3725_extremes_and_noise_floor() {
  // never above 25 % / below 4 % of the baseline, whatever x10 says
  TEST_ASSERT_EQUAL_UINT32(250, touchSensPressDrop(100, 1000, 20, 999));
  TEST_ASSERT_EQUAL_UINT32(40, touchSensPressDrop(100, 1000, 20, 1));
  TEST_ASSERT_EQUAL_UINT32(80, touchSensPressDrop(100, 2000, 20, 40));
  // a noisy pad: the calibrated noise floor wins over a small stored drop
  TEST_ASSERT_EQUAL_UINT32(120, touchSensPressDrop(120, 1000, 120, 40));
  TEST_ASSERT_EQUAL_UINT32(120, touchSensPressDrop(120, 1000, 120, 100));
  TEST_ASSERT_EQUAL_UINT32(200, touchSensPressDrop(120, 1000, 120, 200));   // physical: 20 % is 200 counts
  // x10 0 -> d0 unchanged
  TEST_ASSERT_EQUAL_UINT32(123, touchSensPressDrop(123, 1000, 20, 0));
  // release follows the press ratio; default untouched
  TEST_ASSERT_EQUAL_UINT32(57, touchSensReleaseDrop(57, 114, 114));
  TEST_ASSERT_EQUAL_UINT32(29, touchSensReleaseDrop(57, 114, 57));
  TEST_ASSERT_EQUAL_UINT32(1, touchSensReleaseDrop(1, 1000, 1));
  // the whole grid: drop >= noise floor and >= 4 %, hysteresis kept
  const double noises[] = {0.0, 0.4, 1.3, 3.0, 8.0, 15.0, 30.0};
  const uint32_t bases[] = {400, 959, 1147, 2000, 4000};
  for (double sigma : noises) for (uint32_t b : bases) {
    uint32_t k = (uint32_t)(6 * sigma + 0.999); if (k < 20) k = 20;
    if (k * 100 > b * 25) continue;            // the calibration would reject this pad (too noisy)
    TouchCal c = calWith(b, (uint16_t)k);
    for (uint16_t x10 = 0; x10 <= 260; x10 += 5) {
      uint32_t p, r; thrAt(touchAwakeConfig(c, kTiming3724(), x10), b, p, r);
      uint32_t drop = b - p;
      TEST_ASSERT_TRUE(drop >= k);
      TEST_ASSERT_TRUE(drop >= b * kTouchSensMinPct / 100);
      TEST_ASSERT_TRUE(drop <= (k > b * kTouchSensMaxPct / 100 ? k : b * kTouchSensMaxPct / 100) || x10 == 0);
      TEST_ASSERT_TRUE(r > p && r < b);
    }
  }
}

void test_3725_awake_lamp_off_tap_uses_the_slider() {
  // Zvika's clarification: "awake" = not in deep sleep, lamp on OR off. One
  // tracker, one config, no lamp input; the lamp only moves the untouched
  // level (~1025 lamp off / ~1147 lamp on, 11-02 log). A light tap 66 counts
  // deep (his near misses were 55-86):
  TouchCal c = calWith(1025, 20);
  TouchLogicConfig def = touchAwakeConfig(c, kTiming3724(), 0);
  TouchLogicConfig hi  = touchAwakeConfig(c, kTiming3724(), 55);   // 5.5 % (= 3.7.24 level 8)
  TEST_ASSERT_EQUAL_UINT16(0, tapPresses(def, 1025, 66));
  TEST_ASSERT_EQUAL_UINT16(1, tapPresses(hi, 1025, 66));
  TEST_ASSERT_EQUAL_UINT16(0, tapPresses(def, 1147, 66));
  TEST_ASSERT_EQUAL_UINT16(1, tapPresses(hi, 1147, 66));
  // a real 20 %-deep press is a press at every setting up to 20 %
  for (uint16_t x10 = 40; x10 <= 200; x10 += 5) {
    TouchLogicConfig k = touchAwakeConfig(c, kTiming3724(), x10);
    TEST_ASSERT_EQUAL_UINT16(1, tapPresses(k, 1025, 230));
    TEST_ASSERT_EQUAL_UINT16(1, tapPresses(k, 1147, 240));
  }
  // bigger drop = less sensitive: a 120-count tap the default takes is missed at 20 %
  TEST_ASSERT_EQUAL_UINT16(1, tapPresses(def, 1025, 120));
  TEST_ASSERT_EQUAL_UINT16(0, tapPresses(touchAwakeConfig(c, kTiming3724(), 200), 1025, 120));
}

void test_3725_sensitivity_leaves_the_sleep_math_alone() {
  // The deep-sleep wake line is touchThresholdBelow(sleepBase, margin %, sleepCounts)
  // in touch_sense.cpp; nothing in it takes a sensitivity. The calibration's
  // own outputs are the same at every value too (it never sees it).
  TouchCal c = calWith(1036, 20);
  for (uint16_t x10 = 0; x10 <= 250; x10 += 10) {
    TouchLogicConfig k = touchAwakeConfig(c, kTiming3724(), x10);
    TEST_ASSERT_EQUAL_UINT8(c.pressPct, k.pressDropPct);
    TEST_ASSERT_EQUAL_UINT16(c.pressCounts, k.minDropCounts);
  }
  TEST_ASSERT_EQUAL_UINT32(985, touchThresholdBelow(1036, 5, 20));   // 11-02 log: sleep_base 1036 -> sleep_thr 985
}

// ══════════════════════════════════════════════════════════════════════════
//  FW 3.7.26: docs/touch.md fixes 1 (state-change re-baseline) and 2 (the
//  self-locking wrong baseline). Numbers from the remote logs quoted in
//  docs/touch.md §11.1 / F1 / F2.
// ══════════════════════════════════════════════════════════════════════════
// The awake config touch_sense.cpp builds in 3.7.26 (cfgFromCal + kTiming).
static const TouchLogicConfig CFG26 = {10, 5, 20, 3, 4, 30000, 10, 10, 2000, 0,
                                       /*stepHoldOffMs*/ 150, /*stepLearnSamples*/ 8,
                                       /*stepPressedFlatMs*/ 300, /*untouchedFlatMs*/ 2000};
// The same with every 3.7.26 rule off = the 3.7.25 tracker.
static const TouchLogicConfig CFG25 = {10, 5, 20, 3, 4, 30000, 10, 10, 2000, 0};
static const TouchCalParams CALP26 = {32, 150, 4000, 20, 4, 25, 2, 6, 12, /*pressPct*/ 10, 20, 400};
static const uint8_t SRC_LED = 4, SRC_AUDIO_ON = 0, SRC_OLED_ON = 2;   // touch_sense.h TouchStateSrc

// One light, sampled every 10 ms through the driver IIR, with an untouched
// level that depends on the lamp level (lampOff, permille of base0) -- the
// F1 effect -- and the firmware announcing every lamp step
// (led_util.cpp: ledFadeTo -> touchSenseNoteStateChange(LED, 250 ms fade)).
struct Dev26 {
  TouchTracker t; TouchHoldTimer h;
  TouchLogicConfig cfg = CFG26;
  uint32_t now = 0, smooth = 0, base0 = BASE16;
  int lamp = -1, lampBefore = -1, presses = 0, syncs = 0;
  uint32_t lastPressAt = 0, firedAt = 0;
  int32_t lampOff[4] = {0, 0, 0, 0};   // untouched offset per lamp off/1/2/3, permille
  bool notes = true;
  static int next(int l) { return l + 1 >= 3 ? -1 : l + 1; }
  uint32_t untouched() const { return (uint32_t)((int32_t)base0 + (int32_t)base0 * lampOff[lamp + 1] / 1000); }
  void begin(int level, uint32_t ref) {
    lamp = level;
    t.begin(cfg, untouched(), false, 0); t.setReference(ref);
    h.begin(HOLD_MS, HOLD_GAP_MS);
    smooth = untouched(); now = 0;
  }
  void step(uint32_t extraMs, uint8_t src) { if (notes) t.noteStateChange(now + 150 + extraMs, src); }
  // depth = permille below the CURRENT untouched level (0 = no finger)
  void feed(int depth, uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += SAMPLE_MS) {
      uint32_t u = untouched();
      uint32_t raw = depth ? u * (uint32_t)(1000 - depth) / 1000 : u;
      smooth = smooth - smooth / 4 + raw / 4;
      now += SAMPLE_MS;
      bool was = t.down(), d = t.update(smooth, now);
      if (d && !was) {
        presses++; lastPressAt = now; lampBefore = lamp; lamp = next(lamp);
        step(250, SRC_LED);                     // cycleLamp() -> ledFadeTo(250 ms)
      }
      if (h.update(d && t.pressSharp(), now, true)) { syncs++; firedAt = now; lamp = lampBefore; }
    }
  }
  void lightHold(uint32_t ms) { for (uint32_t e = 0; e < ms; e += 600) { feed(160, 300); feed(130, 300); } }
};

static int countEvents(TouchTracker &t, uint8_t reason) {
  TouchRebaseEvent e; int n = 0;
  while (t.takeEvent(e)) if (e.reason == reason) n++;
  return n;
}

// ── F2: 11-03 21:50-22:05, Zvika's unit (unit B, 3.7.25) ────────────────────
// calibration 1126 (21:50:52); tracker base 1620-1642 for 15 minutes while
// every direct untouched measurement read 1092-1158; three hold-to-syncs
// fired with the pad at the untouched level (raw 1214 / 1189 / 1125), the
// 22:01 one 5 s after a touch wake (edge_drop 0).
static const uint32_t CAL1103 = 1126, WRONG1103 = 1627, PAD1103 = 1127, SLEEP1103 = 1134;

void test_3726_1103_wake_seed_no_longer_carries_the_wrong_baseline() {
  // 3.7.25 seeded the wake press from rtcAwakeBase = 1627.
  TouchWakeSeed s = touchWakeSeed(SLEEP1103, WRONG1103, 0, false, CAL1103, 10, 20, 727);
  TEST_ASSERT_TRUE(s.fallback);
  TEST_ASSERT_FALSE(s.awakeOk);
  TEST_ASSERT_EQUAL_UINT32(CAL1103, s.seed);              // rail-off 1134 + (1126 - 1134)
  // with a remembered good offset (awake 1150 vs rail-off 1120 on an earlier sleep): +30
  s = touchWakeSeed(SLEEP1103, WRONG1103, 30, true, CAL1103, 10, 20, 727);
  TEST_ASSERT_EQUAL_UINT32(SLEEP1103 + 30, s.seed);
  // a plausible stored awake baseline is used as before (3.7.25 behaviour)
  s = touchWakeSeed(SLEEP1103, 1150, 0, false, CAL1103, 10, 20, 727);
  TEST_ASSERT_FALSE(s.fallback);
  TEST_ASSERT_EQUAL_UINT32(1150, s.seed);
  TEST_ASSERT_EQUAL_INT32(1150 - (int32_t)SLEEP1103, s.offset);
  // first boot (no rail-off base yet): the calibration, not a wild awake value
  s = touchWakeSeed(0, WRONG1103, 0, false, CAL1103, 10, 20, 727);
  TEST_ASSERT_EQUAL_UINT32(CAL1103, s.seed);
  s = touchWakeSeed(0, 0, 0, false, 0, 10, 20, 727);       // nothing known at all
  TEST_ASSERT_EQUAL_UINT32(727, s.seed);
}

// The 22:01 sync: a confirmed touch wake, the press seeded against 1627, the
// finger off after ~200 ms, the pad back at 1127 and flat.
static void wakeLockIn(const TouchLogicConfig &cfg, uint32_t seed, int &syncs, uint32_t &releasedAt, TouchTracker &t) {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  t.begin(cfg, seed, true, 80); t.seedSharp(true); t.setReference(CAL1103);
  h.wakePress(80);
  uint32_t now = 80, smooth = 727;
  syncs = 0; releasedAt = 0;
  for (; now < 12000; ) {
    uint32_t raw = now < 280 ? 727 : PAD1103 + (now / 10 % 3);   // finger 0-200 ms, then the bare pad (+-1)
    smooth = smooth - smooth / 4 + raw / 4;
    now += SAMPLE_MS;
    bool d = t.update(smooth, now);
    if (!d && !releasedAt) releasedAt = now;
    if (h.update(d && t.pressSharp(), now, true)) syncs++;
  }
}

void test_3726_1103_locked_wake_press_is_reclassified_before_a_sync() {
  int syncs; uint32_t rel; TouchTracker t;
  // 3.7.25: seeded at 1627, never releases, the hold fires 5 s after the wake.
  wakeLockIn(CFG25, WRONG1103, syncs, rel, t);
  TEST_ASSERT_EQUAL_INT(1, syncs);
  // 3.7.26 with the SAME wrong seed (worst case: the seed guard didn't catch
  // it): the press sits flat at the calibrated untouched level -> reclassified
  // at ~2 s, no sync, the baseline lands on the pad.
  TouchTracker u;
  wakeLockIn(CFG26, WRONG1103, syncs, rel, u);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_TRUE(rel > 0 && rel < 80 + HOLD_MS);
  TEST_ASSERT_TRUE(rel <= 280 + 300 + 2000 + 100);          // IIR settle + flat 2 s
  TEST_ASSERT_UINT32_WITHIN(4, PAD1103, u.baseline());
  TEST_ASSERT_EQUAL_INT(1, countEvents(u, REB_UNTOUCHED));
  TEST_ASSERT_EQUAL_UINT16(1, u.stats().reclassified);
  // 3.7.26 with the 3.7.26 seed (touchWakeSeed -> 1126): a normal release.
  TouchTracker w;
  wakeLockIn(CFG26, touchWakeSeed(SLEEP1103, WRONG1103, 0, false, CAL1103, 10, 20, 727).seed, syncs, rel, w);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_TRUE(rel > 0 && rel < 600);
  TEST_ASSERT_EQUAL_INT(0, countEvents(w, REB_UNTOUCHED));
}

void test_3726_1103_knob_wake_wrong_base_gives_no_sync_and_taps_work_again() {
  // After the 21:54 knob wake the tracker base was 1627 with the pad at 1127.
  // Every sample is then a "press"; it has no observed edge (the 1627 was
  // never read), so it can't hold-to-sync, and it is reclassified at 2 s.
  for (int rev = 0; rev < 2; rev++) {
    const TouchLogicConfig &cfg = rev ? CFG26 : CFG25;
    TouchTracker t; TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
    t.begin(cfg, WRONG1103, false, 0); t.setReference(CAL1103);
    uint32_t now = 0, smooth = PAD1103; int syncs = 0;
    for (int i = 0; i < 1500; i++) {             // 15 s untouched
      now += SAMPLE_MS; smooth = smooth - smooth / 4 + PAD1103 / 4;
      bool d = t.update(smooth, now);
      if (h.update(d && t.pressSharp(), now, true)) syncs++;
    }
    TEST_ASSERT_EQUAL_INT(0, syncs);
    if (!rev) { TEST_ASSERT_TRUE(t.down()); continue; }   // 3.7.25: still "pressed" (blind) after 15 s
    TEST_ASSERT_FALSE(t.down());
    TEST_ASSERT_UINT32_WITHIN(3, PAD1103, t.baseline());
    // a real tap now counts and is sharp
    uint16_t p0 = t.stats().presses; bool sharp = false;
    for (int i = 0; i < 12; i++) { now += SAMPLE_MS; smooth = smooth - smooth / 4 + 900 / 4; t.update(smooth, now); sharp |= t.pressSharp(); }
    for (int i = 0; i < 40; i++) { now += SAMPLE_MS; smooth = smooth - smooth / 4 + PAD1103 / 4; t.update(smooth, now); }
    TEST_ASSERT_EQUAL_UINT16(p0 + 1, t.stats().presses);
    TEST_ASSERT_TRUE(sharp);
  }
}

void test_3726_1103_calibration_overrules_the_wrong_tracker() {
  // 21:55:09 / 22:05:32: steady pad at 1127-1129 (sigma 0) rejected as
  // "touched" against the tracker's 1627 / 1620.
  uint32_t s[N], w[N]; fill(s, 1128, 0, 3);
  TouchCal ref = calWith(CAL1103, 20);
  TouchCalResult old = touchCalibrate(s, N, w, CALP26, ref, WRONG1103);   // 3.7.25's reference
  TEST_ASSERT_EQUAL_INT(CAL_TOUCHED, old.reason);
  for (int down = 0; down < 2; down++) {
    TouchCalCtx c; c.goodBase = CAL1103; c.trackerBase = down ? WRONG1103 : 1620; c.trackerDown = down;
    TouchCalDecision d = touchCalDecide(s, N, w, CALP26, ref, c);
    TEST_ASSERT_EQUAL_INT(CAL_OK_TRACKER_WRONG, d.r.reason);
    TEST_ASSERT_TRUE(touchCalAccepted(d.r.reason));
    TEST_ASSERT_TRUE(d.conflict);
    TEST_ASSERT_TRUE(d.rebaseTracker);
    TEST_ASSERT_EQUAL_UINT32(CAL1103, d.refBase);
    TEST_ASSERT_UINT32_WITHIN(1, 1128, d.r.cal.baseline);
  }
  // 10-28 17:32/17:33 (3.7.16): pad steady at 1128 (sigma 0.4), tracker
  // "pressed" against a sane-looking base -> was rejected "pressed".
  fill(s, 1128, 1, 5);
  TouchCalCtx c; c.goodBase = 1126; c.trackerBase = 1196; c.trackerDown = true;
  TouchCalDecision d = touchCalDecide(s, N, w, CALP26, ref, c);
  TEST_ASSERT_EQUAL_INT(CAL_OK_TRACKER_WRONG, d.r.reason);
  TEST_ASSERT_TRUE(d.rebaseTracker);
  // a finger really on the pad still rejects (vs the good calibration)
  fill(s, 980, 1, 6);
  d = touchCalDecide(s, N, w, CALP26, ref, c);
  TEST_ASSERT_EQUAL_INT(CAL_TOUCHED, d.r.reason);
  TEST_ASSERT_EQUAL_UINT8(1, d.touchedRun);
  // no good calibration yet: the 3.7.12 "pressed" rule stands
  fill(s, 1128, 1, 5);
  TouchCalCtx n; n.trackerBase = 1130; n.trackerDown = true;
  d = touchCalDecide(s, N, w, CALP26, touchCalDefaults(10, 5, 20), n);
  TEST_ASSERT_EQUAL_INT(CAL_PRESSED, d.r.reason);
  TEST_ASSERT_FALSE(d.rebaseTracker);
  // agreeing tracker, released: plain OK, tracker re-set to the result (3.7.12)
  TouchCalCtx g; g.goodBase = 1126; g.trackerBase = 1140;
  d = touchCalDecide(s, N, w, CALP26, ref, g);
  TEST_ASSERT_EQUAL_INT(CAL_OK, d.r.reason);
  TEST_ASSERT_FALSE(d.conflict);
  TEST_ASSERT_TRUE(d.rebaseTracker);
  TEST_ASSERT_EQUAL_UINT32(1140, d.refBase);
}

void test_3726_calibration_far_above_the_last_good_one_needs_two_attempts() {
  // A steady 1627 (whatever made the tracker learn it on 11-03) would have
  // been accepted as a calibration by 3.7.25. Now: rejected once, accepted
  // only if the next attempt agrees.
  uint32_t s[N], w[N]; fill(s, WRONG1103, 1, 9);
  TouchCal ref = calWith(CAL1103, 20);
  TouchCalCtx c; c.goodBase = CAL1103;
  TouchCalDecision d = touchCalDecide(s, N, w, CALP26, ref, c);
  TEST_ASSERT_EQUAL_INT(CAL_FAR, d.r.reason);
  TEST_ASSERT_FALSE(touchCalAccepted(d.r.reason));
  TEST_ASSERT_UINT32_WITHIN(2, WRONG1103, d.farCand);
  c.farCand = d.farCand;
  d = touchCalDecide(s, N, w, CALP26, ref, c);
  TEST_ASSERT_EQUAL_INT(CAL_OK_SHIFT, d.r.reason);
  TEST_ASSERT_EQUAL_UINT32(0, d.farCand);
  // a different far value on the second attempt: still not accepted
  fill(s, 1500, 1, 10);
  d = touchCalDecide(s, N, w, CALP26, ref, c);
  TEST_ASSERT_EQUAL_INT(CAL_FAR, d.r.reason);
  // within 2 press drops (+15 %): accepted at once, as before
  fill(s, 1295, 1, 11);
  TouchCalCtx e; e.goodBase = CAL1103;
  TEST_ASSERT_EQUAL_INT(CAL_OK, touchCalDecide(s, N, w, CALP26, ref, e).r.reason);
}

void test_3726_rebase_now_is_checked_against_the_last_good_calibration() {
  uint8_t why = 0;
  // near the calibration: used as is
  TEST_ASSERT_EQUAL_UINT32(1150, touchRebaseCheck(1150, 6, 0, UINT32_MAX, CAL1103, 10, 20, &why));
  TEST_ASSERT_EQUAL_UINT8(REB_NOW, why);
  // far: the caller must look longer (returns 0) ...
  TEST_ASSERT_EQUAL_UINT32(0, touchRebaseCheck(WRONG1103, 4, 0, UINT32_MAX, CAL1103, 10, 20, &why));
  // ... steady and agreeing: accepted (a real level shift), logged
  TEST_ASSERT_EQUAL_UINT32(1630, touchRebaseCheck(WRONG1103, 4, 1630, 6, CAL1103, 10, 20, &why));
  TEST_ASSERT_EQUAL_UINT8(REB_NOW_FAR_ACCEPTED, why);
  // ... a transient (loose contact / settling): the calibration instead
  TEST_ASSERT_EQUAL_UINT32(CAL1103, touchRebaseCheck(WRONG1103, 4, 1400, 300, CAL1103, 10, 20, &why));
  TEST_ASSERT_EQUAL_UINT8(REB_NOW_FAR_REJECTED, why);
  // never calibrated: no reference, used as is
  TEST_ASSERT_EQUAL_UINT32(WRONG1103, touchRebaseCheck(WRONG1103, 4, 0, UINT32_MAX, 0, 10, 20, &why));
}

// ── F1: a state step as big as the press line ──────────────────────────────
// Second unit (unit A, 3.7.23) 11-02: awake baseline 1147, the same pad
// calibrated at 1025 (-10.6 %) right after; 11:13 a hold-to-sync fired with
// raw 1023 / base 1147 and nobody on the pad.
static const uint32_t AWAKE1102 = 1147, STEP1102 = 1025;

static void stateStep(const TouchLogicConfig &cfg, bool announce, int &presses, int &syncs, TouchTracker &t) {
  TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
  t.begin(cfg, AWAKE1102, false, 0); t.setReference(1150);
  uint32_t now = 0, smooth = AWAKE1102; presses = syncs = 0;
  for (int i = 0; i < 300; i++) { now += SAMPLE_MS; smooth = smooth - smooth / 4 + AWAKE1102 / 4; t.update(smooth, now); }
  if (announce) t.noteStateChange(now + 150, SRC_AUDIO_ON);   // e.g. the I2S coming up
  for (int i = 0; i < 1000; i++) {             // 10 s at the new level, nobody touching
    now += SAMPLE_MS; smooth = smooth - smooth / 4 + STEP1102 / 4;
    bool was = t.down(), d = t.update(smooth, now);
    if (d && !was) presses++;
    if (h.update(d && t.pressSharp(), now, true)) syncs++;
  }
}

void test_3726_state_step_phantom_press_and_sync_are_gone() {
  int presses, syncs; TouchTracker t;
  stateStep(CFG25, false, presses, syncs, t);   // 3.7.25: a sharp phantom press -> a sync at 5 s
  TEST_ASSERT_EQUAL_INT(1, presses);
  TEST_ASSERT_EQUAL_INT(1, syncs);
  TouchTracker u;
  stateStep(CFG26, true, presses, syncs, u);    // 3.7.26: announced -> re-learnt, nothing else
  TEST_ASSERT_EQUAL_INT(0, presses);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_UINT32_WITHIN(3, STEP1102, u.baseline());
  TouchRebaseEvent e; bool learned = false;
  while (u.takeEvent(e)) if (e.reason == REB_STEP_LEARNED) {
    learned = true;
    TEST_ASSERT_EQUAL_UINT8(SRC_AUDIO_ON, e.src);
    TEST_ASSERT_UINT32_WITHIN(2, AWAKE1102, e.oldBase);
    TEST_ASSERT_UINT32_WITHIN(3, STEP1102, e.newBase);
  }
  TEST_ASSERT_TRUE(learned);
  // and a light tap (12 %) right after still counts
  uint32_t now = 20000, smooth = STEP1102; uint16_t p0 = u.stats().presses;
  for (int i = 0; i < 12; i++) { now += 10; smooth = smooth - smooth / 4 + 900 / 4; u.update(smooth, now); }
  for (int i = 0; i < 40; i++) { now += 10; smooth = smooth - smooth / 4 + STEP1102 / 4; u.update(smooth, now); }
  TEST_ASSERT_EQUAL_UINT16(p0 + 1, u.stats().presses);
}

void test_3726_state_step_up_and_down_with_near_misses() {
  // The 172 near misses vs 110 presses: steps of d/2..d (5-7 %). Up/down
  // steps of 3, 5, 7, 9 % announced: no press, no near miss, the baseline
  // follows each one.
  const int pct[] = {-3, 5, -7, 9, -5, 3, -9, 7};
  TouchTracker t; t.begin(CFG26, 1150, false, 0); t.setReference(1150);
  uint32_t now = 0, smooth = 1150, level = 1150;
  for (int k = 0; k < 8; k++) {
    for (int i = 0; i < 200; i++) { now += 10; smooth = smooth - smooth / 4 + level / 4; t.update(smooth, now); }
    level = (uint32_t)((int32_t)level + (int32_t)level * pct[k] / 100);
    t.noteStateChange(now + 150, SRC_OLED_ON);
  }
  for (int i = 0; i < 200; i++) { now += 10; smooth = smooth - smooth / 4 + level / 4; t.update(smooth, now); }
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().presses);
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().nearMisses);
  TEST_ASSERT_EQUAL_UINT16(0, t.stats().glitches);
  TEST_ASSERT_UINT32_WITHIN(3, level, t.baseline());
  // 3.7.25 on the same sequence: phantom presses / near misses
  TouchTracker o; o.begin(CFG25, 1150, false, 0);
  now = 0; smooth = 1150; level = 1150;
  for (int k = 0; k < 8; k++) {
    for (int i = 0; i < 200; i++) { now += 10; smooth = smooth - smooth / 4 + level / 4; o.update(smooth, now); }
    level = (uint32_t)((int32_t)level + (int32_t)level * pct[k] / 100);
  }
  for (int i = 0; i < 200; i++) { now += 10; smooth = smooth - smooth / 4 + level / 4; o.update(smooth, now); }
  printf("3.7.25 on the same steps: presses=%u near_miss=%u glitches=%u\n", o.stats().presses, o.stats().nearMisses, o.stats().glitches);
  TEST_ASSERT_EQUAL_UINT16(2, o.stats().nearMisses);
}

void test_3726_lamp_step_during_a_tap_no_blind_period() {
  // The lamp steps ON the press edge; if its new level reads 6 % lower, the
  // lifted finger leaves the reading between the press and release lines.
  // 3.7.25: still "pressed" until the 2 s shallow guard -- a tap 600 ms later
  // is lost. 3.7.26: released ~300 ms after the lift, re-learnt, the next
  // tap counts.
  for (int rev = 0; rev < 2; rev++) {
    Dev26 d; d.cfg = rev ? CFG26 : CFG25; d.notes = rev;
    d.lampOff[1] = -60;                          // level 1 reads 6 % below off
    d.begin(-1, BASE16);
    d.feed(0, 1000);
    d.feed(400, 120);                            // tap: off -> 1
    d.feed(0, 600);
    d.feed(400, 120);                            // 600 ms later: 1 -> 2
    d.feed(0, 1500);
    TEST_ASSERT_EQUAL_INT(rev ? 2 : 1, d.presses);
    TEST_ASSERT_EQUAL_INT(0, d.syncs);
    if (rev) TEST_ASSERT_UINT32_WITHIN(4, d.untouched(), d.t.baseline());
  }
}

// ── gesture regression with the 3.7.26 config and lamp-dependent levels ────
// Lamp off/1/2/3 read 0 / -2 / -4 / -6 % (made up, inside the logged 3-11 %),
// every lamp step announced on its press edge.
static void levels(Dev26 &d) { d.lampOff[0] = 0; d.lampOff[1] = -20; d.lampOff[2] = -40; d.lampOff[3] = -60; }

void test_3726_gestures_taps_cycle_the_levels() {
  Dev26 d; levels(d); d.begin(-1, BASE16);
  d.feed(0, 1000);
  for (int i = 0; i < 20; i++) { d.feed(450, 100); d.feed(0, 250); }   // 100 ms taps, 250 ms apart
  TEST_ASSERT_EQUAL_INT(20, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  TEST_ASSERT_EQUAL_INT(-1, d.lamp);             // 20 steps from off = 5 x (off->1->2->3->off)
  // quick double taps: exactly as many count as on 3.7.25 at every gap
  // (with this model's IIR the release needs ~120 ms), both from 120 ms on.
  for (int gap = 40; gap <= 200; gap += 20) {
    int got[2];
    for (int rev = 0; rev < 2; rev++) {
      Dev26 q; levels(q); q.cfg = rev ? CFG26 : CFG25; q.notes = rev; q.begin(-1, BASE16);
      q.feed(0, 1000); q.feed(450, 80); q.feed(0, gap); q.feed(450, 80); q.feed(0, 800);
      got[rev] = q.presses;
    }
    TEST_ASSERT_EQUAL_INT(got[0], got[1]);
    if (gap >= 120) TEST_ASSERT_EQUAL_INT(2, got[1]);
  }
  int p0 = d.presses;
  d.feed(0, 1000); d.feed(450, 80); d.feed(0, 120); d.feed(450, 80); d.feed(0, 800);
  TEST_ASSERT_EQUAL_INT(p0 + 2, d.presses);
  // a light tap (12 %) at every level
  for (int i = 0; i < 4; i++) { p0 = d.presses; d.feed(120, 120); d.feed(0, 800); TEST_ASSERT_EQUAL_INT(p0 + 1, d.presses); }
}

void test_3726_gestures_hold_5s_from_any_level_syncs_exactly_once() {
  const int lv[4] = {-1, 0, 1, 2};
  for (int k = 0; k < 4; k++) for (int light = 0; light < 2; light++) {
    Dev26 d; levels(d); d.begin(lv[k], BASE16);
    d.feed(0, 1000);
    if (light) d.lightHold(5800); else d.feed(500, 5800);
    TEST_ASSERT_EQUAL_INT(1, d.presses);
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_EQUAL_UINT32(d.lastPressAt + HOLD_MS, d.firedAt);
    TEST_ASSERT_EQUAL_INT(lv[k], d.lamp);
    if (light) d.lightHold(6000); else d.feed(500, 6000);   // keep holding: still one
    d.feed(0, 1000);
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_FALSE(d.t.down());
  }
}

void test_3726_gestures_release_before_5s_resets_and_never_syncs() {
  Dev26 d; levels(d); d.begin(0, BASE16);
  d.feed(0, 1000);
  for (int i = 0; i < 5; i++) { d.feed(400, 4800); d.feed(0, 400); }
  TEST_ASSERT_EQUAL_INT(5, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
}

void test_3726_gestures_wake_first_press_and_hold_from_sleep() {
  // Confirmed touch wake (seed = the rail-off base + offset = right level),
  // the rail-on announced while the wake press is held.
  for (int holdIt = 0; holdIt < 2; holdIt++) {
    Dev26 d; levels(d); d.lamp = 0;              // woke from level 1 -> 2 (lampBefore 0)
    d.t.begin(d.cfg, BASE16, true, 80); d.t.seedSharp(true); d.t.setReference(BASE16);
    d.h.begin(HOLD_MS, HOLD_GAP_MS); d.h.wakePress(80);
    d.lampBefore = 0; d.lamp = 1; d.now = 80; d.smooth = 700;
    d.t.noteStateChange(d.now + 150, 7 /*rail_on*/);
    if (holdIt) {
      d.feed(450, 6000);                         // hold from sleep: one sync, 5 s after the confirm
      TEST_ASSERT_EQUAL_INT(1, d.syncs);
      TEST_ASSERT_TRUE(d.firedAt >= 80 + HOLD_MS && d.firedAt < 80 + HOLD_MS + SAMPLE_MS);
      TEST_ASSERT_EQUAL_INT(0, d.lamp);
      d.feed(0, 1000);
      TEST_ASSERT_EQUAL_INT(1, d.syncs);
    } else {
      d.feed(450, 120); d.feed(0, 400);          // wake tap released
      TEST_ASSERT_FALSE(d.t.down());
      d.feed(450, 100); d.feed(0, 500);          // first press after the wake: 2 -> 3
      TEST_ASSERT_EQUAL_INT(1, d.presses);
      TEST_ASSERT_EQUAL_INT(2, d.lamp);
      TEST_ASSERT_EQUAL_INT(0, d.syncs);
    }
  }
}

void test_3726_gestures_drift_without_an_edge_never_syncs() {
  Dev26 d; d.begin(0, BASE16);
  d.feed(0, 1000);
  for (int i = 0; i < 600; i++) { d.base0 = BASE16 - (uint32_t)(244 * i / 600); d.feed(0, SAMPLE_MS); }
  d.feed(0, 60000);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
}

void test_3726_real_finger_is_never_reclassified() {
  // A resting finger 12-25 % deep held 20 s, the tracker's baseline right at
  // the calibration: never reclassified, one press, one sync.
  const int depth[] = {120, 160, 250};
  for (int k = 0; k < 3; k++) {
    Dev26 d; d.begin(-1, BASE16);
    d.feed(0, 1000);
    d.feed(depth[k], 20000);
    TEST_ASSERT_TRUE(d.t.down());
    TEST_ASSERT_EQUAL_INT(1, d.presses);
    TEST_ASSERT_EQUAL_INT(1, d.syncs);
    TEST_ASSERT_EQUAL_UINT16(0, d.t.stats().reclassified);
  }
}

void test_3726_step_learn_far_from_calibration_needs_confirmation() {
  // An announced change that lands 30 % above the last good calibration:
  // two agreeing windows -> accepted (logged far); a moving one -> kept.
  TouchTracker t; t.begin(CFG26, 1130, false, 0); t.setReference(CAL1103);
  uint32_t now = 0;
  for (int i = 0; i < 100; i++) { now += 10; t.update(1130, now); }
  t.noteStateChange(now + 150, SRC_LED);
  for (int i = 0; i < 60; i++) { now += 10; t.update(1480, now); }
  TEST_ASSERT_EQUAL_UINT32(1480, t.baseline());
  TEST_ASSERT_EQUAL_INT(1, countEvents(t, REB_STEP_FAR_ACCEPTED));
  TouchTracker u; u.begin(CFG26, 1130, false, 0); u.setReference(CAL1103);
  now = 0;
  for (int i = 0; i < 100; i++) { now += 10; u.update(1130, now); }
  u.noteStateChange(now + 150, SRC_LED);
  for (int i = 0; i < 14; i++) { now += 10; u.update(1130, now); }   // hold-off (150 ms: the 15th sample is the first one learnt)
  for (int i = 0; i < 8; i++)  { now += 10; u.update(1480, now); }   // window 1
  for (int i = 0; i < 8; i++)  { now += 10; u.update(1380, now); }   // window 2 disagrees
  TEST_ASSERT_EQUAL_INT(1, countEvents(u, REB_STEP_FAR_REJECTED));
  TEST_ASSERT_FALSE(u.learning());
}

// ══════════════════════════════════════════════════════════════════════════
//  FW 3.7.27: single-finger taps on the brass pin (Zvika 11-07, unit A on
//  3.7.26). Numbers from that unit's 3.7.26 remote log (docs/touch.md §14):
//  calibrations 1070 / 1073 (OLED on, audio up; noise 1.3-1.5, ptp 5);
//  ev=tstep oled_on_d -122 / -125 (OLED off reads ~122 higher), led_d
//  +15 / +42; touch wakes: sleep_base 1114-1133, first_raw 702-793; seed
//  1202 (ev=hold base 1202 at uptime 5 s, raw 740); presses that counted
//  123-462 deep (cupping), near misses 55-92 deep = single-finger dips.
// ══════════════════════════════════════════════════════════════════════════
static const uint32_t U1107 = 1070, OLED1107 = 122, SEED1107 = 1202;
static const uint8_t SRC_OLED_OFF = 3, SRC_RAIL_ON = 7;
static TouchLogicConfig timing26() { return TouchLogicConfig{0, 0, 0, 3, 4, 30000, 0, 10, 2000, 0, 150, 8, 300, 2000}; }
static TouchLogicConfig timing27() { return TouchLogicConfig{0, 0, 0, 3, 4, 30000, 0, 10, 2000, 0, 80, 6, 150, 2000, 1, 15, 15, 20, 1}; }
// 3.7.28: + the boot phase (TOUCH_BOOT_STEP_HOLDOFF_MS 250, arming 8 samples, 2 s max)
static TouchLogicConfig timing28() {
  TouchLogicConfig k = timing27(); k.bootHoldOffMs = 250; k.armLearnSamples = 8; k.armMaxMs = 2000; return k;
}
// 3.7.29: + the wake press continues (TOUCH_WAKE_PRESS_CONTINUES)
static TouchLogicConfig timing29() { TouchLogicConfig k = timing28(); k.wakeContinue = 1; return k; }
static bool g29 = false;   // 3.7.29 regression runs (with g28): the 3.7.29 config
// 3.7.28 regression runs: every 3.7.27 test below once more on the 3.7.28
// config, the tracker started in the boot phase and armed by its first
// samples (Dev27::begin), i.e. awake behaviour after arming must not change.
static bool g28 = false;
// Exactly what touch_sense.cpp builds from the 11-07 calibration (base 1070, pressCounts 20):
static TouchLogicConfig cfgB26() { return touchAwakeConfig(calWith(U1107, 20), timing26(), 0); }       // 10 %
static TouchLogicConfig cfgB27() { return touchAwakeConfig(calWith(U1107, 20), g29 ? timing29() : g28 ? timing28() : timing27(), 0, 40); }   // 4.0 %
// 3.7.26's rules and hold-offs, but the 3.7.27 line: what the line alone fixes.
static TouchLogicConfig cfgB26at4() { return touchAwakeConfig(calWith(U1107, 20), timing26(), 40); }

// One light (unit A), 10 ms samples through the driver's IIR (alpha 1/2), its
// untouched level depending on the OLED and the lamp level; every lamp step
// (on the press edge) and every OLED change announced like the firmware does.
struct Dev27 {
  TouchTracker t; TouchHoldTimer h;
  TouchLogicConfig cfg;
  uint32_t now = 0, smooth = 0;
  bool oled = true; int lamp = -1, lampBefore = -1;
  int32_t lampOff[4] = {15, 30, 45, 0};   // counts for lamp level 1/2/3 and off (index lamp + 1 wraps below)
  int32_t extra = 0;                      // other offsets (audio, unannounced steps)
  int presses = 0, syncs = 0, noiseAmp = 0; uint32_t lastPressAt = 0, firedAt = 0;
  bool notes = true;
  explicit Dev27(const TouchLogicConfig &c) : cfg(c) {}
  int32_t lampOffset() const { return lamp < 0 ? lampOff[3] : lampOff[lamp]; }
  uint32_t untouched() const { return (uint32_t)((int32_t)U1107 + (oled ? 0 : (int32_t)OLED1107) + lampOffset() + extra); }
  void begin(bool oledOn, int level) {
    oled = oledOn; lamp = level;
    t.begin(cfg, untouched(), false, 0); t.setReference(U1107);
    if (cfg.armLearnSamples) { t.bootBegin(); t.armRequest(80, 0); }   // 3.7.28 regression runs: armed at ~160 ms
    h.begin(HOLD_MS, HOLD_GAP_MS); smooth = untouched(); now = 0;
  }
  void note(uint32_t extraMs, uint8_t src) { if (notes) t.noteStateChange(now + cfg.stepHoldOffMs + extraMs, src, now ? now : 1); }
  void setOled(bool on) { oled = on; note(0, on ? SRC_OLED_ON : SRC_OLED_OFF); }
  void feed(uint32_t finger, uint32_t ms) {
    for (uint32_t e = 0; e < ms; e += SAMPLE_MS) {
      int32_t u = (int32_t)untouched() + noise(noiseAmp);
      uint32_t raw = u > (int32_t)finger ? (uint32_t)u - finger : 0;
      smooth = (smooth + raw) / 2;
      now += SAMPLE_MS;
      bool was = t.down(), d = t.update(smooth, now);
      if (d && !was) {
        presses++; lastPressAt = now; lampBefore = lamp; lamp = Dev26::next(lamp);
        note(250, SRC_LED);                       // cycleLamp() -> ledFadeTo(250 ms)
      }
      if (h.update(d && t.holdEligible(), now, true)) { syncs++; firedAt = now; lamp = lampBefore; }   // (== pressSharp() on 3.7.27)
    }
  }
  void tap(uint32_t finger, uint32_t ms = 120, uint32_t gap = 500) { feed(finger, ms); feed(0, gap); }
  // a resting single finger: 60 / 80 counts, 300 ms each
  void lightHold(uint32_t ms) { for (uint32_t e = 0; e < ms; e += 600) { feed(80, 300); feed(60, 300); } }
};

void test_3727_default_line_numbers() {
  // 4.0 % of the tracked untouched level, never below the calibrated 20 counts.
  uint32_t p, r;
  thrAt(cfgB27(), U1107, p, r);              TEST_ASSERT_EQUAL_UINT32(U1107 - 42, p);   // 1028
  TEST_ASSERT_EQUAL_UINT32(U1107 - 21, r);                                              // release 2 %
  thrAt(cfgB27(), U1107 + OLED1107, p, r);   TEST_ASSERT_EQUAL_UINT32(1192 - 47, p);    // OLED off: 1145
  thrAt(cfgB26(), U1107, p, r);              TEST_ASSERT_EQUAL_UINT32(U1107 - 107, p);  // 3.7.26: 963
  // the owner's 10.0 % is still 3.7.26 bit for bit
  thrAt(touchAwakeConfig(calWith(U1107, 20), timing27(), 100, 40), U1107, p, r);
  TEST_ASSERT_EQUAL_UINT32(963, p);
  // single-finger dips logged (55-92) are all deeper than the new line, none
  // reached the old one; the untouched peak-to-peak (5) is 8x below it.
  TEST_ASSERT_TRUE(55 > U1107 - 1028 && 92 < U1107 - 963 && 5 * 8 <= 42);
}

// a) OLED on, awake: a single finger on the pin did nothing; cupping worked.
void test_3727_a_oled_on_single_finger_taps() {
  const uint32_t finger[] = {55, 60, 75, 92};
  for (int rev = 0; rev < 2; rev++) {
    Dev27 d(rev ? cfgB27() : cfgB26()); d.begin(true, -1);
    d.feed(0, 1000);
    for (int k = 0; k < 4; k++) for (int i = 0; i < 5; i++) d.tap(finger[k]);
    if (!rev) {
      TEST_ASSERT_EQUAL_INT(0, d.presses);                       // 3.7.26: all 20 lost ...
      // ... as near misses (13 logged 11-07); the 55s sit right at the
      // near-miss line (b - 53), so not every one of them is counted
      TEST_ASSERT_TRUE(d.t.stats().nearMisses >= 15);
    } else {
      TEST_ASSERT_EQUAL_INT(20, d.presses);                      // 3.7.27: all 20 count
      TEST_ASSERT_EQUAL_UINT16(0, d.t.stats().unsharp);
    }
    TEST_ASSERT_EQUAL_INT(0, d.syncs);
    int p0 = d.presses; d.tap(150);                              // cupped (123+): both
    TEST_ASSERT_EQUAL_INT(p0 + 1, d.presses);
  }
}

// b) Touch wake from sleep (lights off): the wake works; the taps after it,
// screen off, did nothing. Timeline as setup() runs it (ev=wake 11-07:
// confirm 95 ms, rail 111, lit 282, ready 830-1088): seeded pressed at 1202,
// rail_on noted while held, setupOled() at 400 (oled_on), screenOff() at 520
// (oled_off), setupAudio() at 700 (audio_on, -4). Wake finger off at 250;
// then a single-finger tap (70) every 400 ms from 500 ms.
static void wakeTaps(const TouchLogicConfig &cfg, int32_t lampAfter, uint32_t seed, int &taps, int &presses,
                     int &syncs, bool &downAt3s) {
  Dev27 d(cfg);
  d.oled = false; d.lamp = 0; d.lampBefore = -1; d.lampOff[0] = lampAfter;
  d.t.begin(cfg, seed, true, 90); d.t.seedSharp(true); d.t.setReference(U1107);
  d.h.begin(HOLD_MS, HOLD_GAP_MS); d.h.wakePress(90);
  d.now = 90; d.smooth = d.untouched() - 400;
  taps = 0; downAt3s = false;
  while (d.now < 5000) {
    const uint32_t t = d.now;
    if (t == 110) d.note(0, SRC_RAIL_ON);
    if (t == 400) d.setOled(true);
    if (t == 520) d.setOled(false);
    if (t == 700) { d.extra = -4; d.note(0, SRC_AUDIO_ON); }
    uint32_t finger = 0;
    if (t < 250) finger = 400;                   // the wake press (11-07: raw 740 vs 1202)
    else if (t >= 500) { uint32_t ph = (t - 500) % 400; if (ph < 120) finger = 70; if (ph == 0) taps++; }
    if (t == 3200) downAt3s = d.t.down() && finger == 0;   // (between two taps)
    d.feed(finger, SAMPLE_MS);
  }
  presses = d.presses; syncs = d.syncs;
}

void test_3727_b_taps_after_a_touch_wake_screen_off() {
  int taps, p26, p26at4, p27, syncs; bool down3;
  wakeTaps(cfgB26(), 15, SEED1107, taps, p26, syncs, down3);
  TEST_ASSERT_EQUAL_INT(12, taps);
  TEST_ASSERT_EQUAL_INT(0, p26);                   // 3.7.26: 10 % of ~1200 = 120 > a 70-count finger
  TEST_ASSERT_EQUAL_INT(0, syncs);
  wakeTaps(cfgB26at4(), 15, SEED1107, taps, p26at4, syncs, down3);
  wakeTaps(cfgB27(), 15, SEED1107, taps, p27, syncs, down3);
  printf("taps after a wake: 12 taps -> 3.7.26 %d, 3.7.26 rules at 4 %% %d, 3.7.27 %d\n", p26, p26at4, p27);
  // every tap but the one at 500 ms, which lands 20 ms before screenOff()'s
  // step (its dip is indistinguishable from the step: blanked, as designed)
  TEST_ASSERT_EQUAL_INT(11, p27);
  TEST_ASSERT_TRUE(p26at4 < p27);                  // 3.7.26's 230 ms re-learn windows swallowed more
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_FALSE(down3);
}

void test_3727_b_wake_press_seeded_above_the_new_level_still_releases() {
  // The lamp went 3 -> off on this wake (the stored offset was measured with
  // it lit): the untouched level now sits 80 below the seed, under the
  // release line (seed - 21). The rise rule ends the wake press anyway.
  int taps, p, syncs; bool down3;
  wakeTaps(cfgB27(), -80, SEED1107 + 15, taps, p, syncs, down3);
  TEST_ASSERT_FALSE(down3);
  TEST_ASSERT_EQUAL_INT(11, p);                    // (the 500 ms tap: see above)
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TouchLogicConfig norise = cfgB27(); norise.stepRiseBandPct = 0; norise.seededRiseBandPct = 0;
  wakeTaps(norise, -80, SEED1107 + 15, taps, p, syncs, down3);
  TEST_ASSERT_TRUE(down3);                         // without it: stuck "pressed", taps invisible
}

// c) Lamp lit, screen off ("asleep with the lamp on" = awake, rail on: deep
// sleep cuts VBAT_SW, the strip can't glow in it): same story as (b).
void test_3727_c_lamp_on_screen_off_single_finger_taps() {
  for (int lvl = 0; lvl < 3; lvl++) for (int rev = 0; rev < 2; rev++) {
    Dev27 d(rev ? cfgB27() : cfgB26()); d.begin(false, lvl);
    d.feed(0, 1000);
    for (int i = 0; i < 8; i++) d.tap(55 + 5 * (uint32_t)i);
    TEST_ASSERT_EQUAL_INT(rev ? 8 : 0, d.presses);
    TEST_ASSERT_EQUAL_INT(0, d.syncs);
  }
}

void test_3727_hold_with_the_screen_off_is_no_longer_cut_at_2s() {
  // The OLED-off level is 11 % above the calibration (taken with it on), so
  // 3.7.26 called a cupped 150-count hold "flat above the calibrated press
  // line" and reclassified it at 2 s: no sync. 3.7.27: syncs at 5 s; a
  // single-finger hold too; neither is reclassified in 20 s.
  for (int rev = 0; rev < 2; rev++) {
    Dev27 d(rev ? cfgB27() : cfgB26()); d.lampOff[0] = d.lampOff[1] = d.lampOff[2] = 0; d.begin(false, -1);
    d.feed(0, 1000);
    d.feed(150, 6000);
    TEST_ASSERT_EQUAL_INT(1, d.presses);
    TEST_ASSERT_EQUAL_INT(rev ? 1 : 0, d.syncs);
    TEST_ASSERT_EQUAL_UINT16(rev ? 0 : 1, d.t.stats().reclassified);
  }
  Dev27 s(cfgB27()); s.begin(false, -1); s.feed(0, 1000);
  s.lightHold(20000);
  TEST_ASSERT_EQUAL_INT(1, s.presses);
  TEST_ASSERT_EQUAL_INT(1, s.syncs);
  TEST_ASSERT_EQUAL_UINT32(s.lastPressAt + HOLD_MS, s.firedAt);
  TEST_ASSERT_EQUAL_UINT16(0, s.t.stats().reclassified);
  TEST_ASSERT_TRUE(s.t.down());
}

// ── 3.7.26's false-positive fixes, re-run on the 3.7.27 config ─────────────
void test_3727_untouched_and_announced_steps_never_press() {
  // untouched noise (+-3, worse than the logged ptp 5) in every state, 20 s each
  for (int st = 0; st < 4; st++) {
    Dev27 d(cfgB27()); d.noiseAmp = 3; d.begin(st & 1, st < 2 ? -1 : 1);
    d.feed(0, 20000);
    TEST_ASSERT_EQUAL_INT(0, d.presses);
    TEST_ASSERT_EQUAL_UINT16(0, d.t.stats().nearMisses);
    TEST_ASSERT_EQUAL_UINT16(0, d.t.stats().unsharp);
  }
  // every firmware step the light makes, announced: OLED +-122, lamp levels
  // (incl. one 6 % below off), audio -4, Wi-Fi +-60 -- 60 s, nobody touching.
  Dev27 d(cfgB27()); d.noiseAmp = 2; d.lampOff[1] = -64; d.begin(true, -1);
  for (int k = 0; k < 20; k++) {
    d.feed(0, 700); d.setOled(!d.oled);
    d.feed(0, 700); d.lamp = Dev26::next(d.lamp); d.note(250, SRC_LED);
    d.feed(0, 700); d.extra = (k & 1) ? 0 : -4; d.note(0, SRC_AUDIO_ON);
    d.feed(0, 700); d.extra += (k & 1) ? 60 : -60; d.note(0, 5 /*wifi_on*/);
    d.feed(0, 200); d.extra -= (k & 1) ? 60 : -60; d.note(0, 6 /*wifi_off*/);
  }
  d.feed(0, 1000);
  TEST_ASSERT_EQUAL_INT(0, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  TEST_ASSERT_UINT32_WITHIN(4, d.untouched(), d.t.baseline());
}

void test_3727_phantom_regressions_from_3726() {
  int presses, syncs; TouchTracker t;
  // unit A 11-02: 1147 -> 1025 (-10.6 %), announced: no press, no sync
  stateStep(cfgB27(), true, presses, syncs, t);
  TEST_ASSERT_EQUAL_INT(0, presses);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_UINT32_WITHIN(3, STEP1102, t.baseline());
  // 11-03 locked wake press (seed 1627, pad 1127): reclassified, no sync
  uint32_t rel; TouchTracker u;
  wakeLockIn(cfgB27(), WRONG1103, syncs, rel, u);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_TRUE(rel > 0 && rel < 80 + HOLD_MS);
  TEST_ASSERT_UINT32_WITHIN(4, PAD1103, u.baseline());
  // ... and with the 3.7.26 seed (1126): a normal release
  TouchTracker w;
  wakeLockIn(cfgB27(), touchWakeSeed(SLEEP1103, WRONG1103, 0, false, CAL1103, 10, 20, 727).seed, syncs, rel, w);
  TEST_ASSERT_EQUAL_INT(0, syncs);
  TEST_ASSERT_TRUE(rel > 0 && rel < 600);
  // 11-03 knob wake with the tracker at 1627, pad 1127: no press, no sync,
  // the level is absorbed (no sharp edge) and the next tap counts, sharp
  {
    TouchTracker k; TouchHoldTimer h; h.begin(HOLD_MS, HOLD_GAP_MS);
    k.begin(cfgB27(), WRONG1103, false, 0); k.setReference(CAL1103);
    uint32_t now = 0, smooth = PAD1103; int sy = 0;
    for (int i = 0; i < 1500; i++) {
      now += SAMPLE_MS; smooth = (smooth + PAD1103) / 2;
      bool d = k.update(smooth, now);
      if (h.update(d && k.pressSharp(), now, true)) sy++;
    }
    TEST_ASSERT_EQUAL_INT(0, sy);
    TEST_ASSERT_EQUAL_UINT16(0, k.stats().presses);
    TEST_ASSERT_FALSE(k.down());
    TEST_ASSERT_UINT32_WITHIN(3, PAD1103, k.baseline());
    bool sharp = false;
    for (int i = 0; i < 12; i++) { now += SAMPLE_MS; smooth = (smooth + PAD1103 - 70) / 2; k.update(smooth, now); sharp |= k.pressSharp(); }
    for (int i = 0; i < 40; i++) { now += SAMPLE_MS; smooth = (smooth + PAD1103) / 2; k.update(smooth, now); }
    TEST_ASSERT_EQUAL_UINT16(1, k.stats().presses);
    TEST_ASSERT_TRUE(sharp);
  }
  // a drift without an edge (-20 % over 6 s, unannounced) never presses or syncs
  Dev27 d(cfgB27()); d.begin(true, -1); d.feed(0, 1000);
  for (int i = 0; i < 600; i++) { d.extra = -(int32_t)(214 * i / 600); d.feed(0, SAMPLE_MS); }
  d.feed(0, 30000);
  TEST_ASSERT_EQUAL_INT(0, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  TEST_ASSERT_TRUE(d.t.stats().unsharp > 0);
}

// ── gesture suite on the 3.7.27 config, single finger (60-92 counts) ───────
void test_3727_gestures() {
  // 20 taps cycle the levels and land back on off
  Dev27 d(cfgB27()); d.begin(true, -1); d.feed(0, 1000);
  for (int i = 0; i < 20; i++) { d.feed(70, 100); d.feed(0, 250); }
  TEST_ASSERT_EQUAL_INT(20, d.presses);
  TEST_ASSERT_EQUAL_INT(0, d.syncs);
  TEST_ASSERT_EQUAL_INT(-1, d.lamp);
  // quick double taps both count from a 120 ms gap on, in both screen states
  for (int scr = 0; scr < 2; scr++) for (uint32_t gap = 120; gap <= 200; gap += 20) {
    Dev27 q(cfgB27()); q.begin(scr, -1); q.feed(0, 1000);
    q.feed(70, 80); q.feed(0, gap); q.feed(70, 80); q.feed(0, 800);
    TEST_ASSERT_EQUAL_INT(2, q.presses);
  }
  // single-finger and cupped 5 s holds from every level, screen on and off:
  // exactly one sync, 5 s after the edge, lamp restored, released after
  const int lv[3] = {-1, 0, 1};
  for (int scr = 0; scr < 2; scr++) for (int k = 0; k < 3; k++) for (int firm = 0; firm < 2; firm++) {
    Dev27 h(cfgB27()); h.begin(scr, lv[k]); h.feed(0, 1000);
    if (firm) h.feed(300, 5800); else h.lightHold(5800);
    TEST_ASSERT_EQUAL_INT(1, h.presses);
    TEST_ASSERT_EQUAL_INT(1, h.syncs);
    TEST_ASSERT_EQUAL_UINT32(h.lastPressAt + HOLD_MS, h.firedAt);
    TEST_ASSERT_EQUAL_INT(lv[k], h.lamp);
    h.feed(0, 1000);
    TEST_ASSERT_FALSE(h.t.down());
    TEST_ASSERT_EQUAL_INT(1, h.syncs);
  }
  // releases before 5 s never sync
  Dev27 r(cfgB27()); r.begin(false, 0); r.feed(0, 1000);
  for (int i = 0; i < 5; i++) { r.feed(75, 4800); r.feed(0, 400); }
  TEST_ASSERT_EQUAL_INT(5, r.presses);
  TEST_ASSERT_EQUAL_INT(0, r.syncs);
  // hold from sleep: the wake press held 6 s -> one sync, 5 s after the confirm
  int taps, p, syncs; bool down3;
  {
    Dev27 w(cfgB27()); w.oled = false; w.lamp = 0; w.lampBefore = -1;
    w.t.begin(w.cfg, SEED1107, true, 90); w.t.seedSharp(true); w.t.setReference(U1107);
    w.h.begin(HOLD_MS, HOLD_GAP_MS); w.h.wakePress(90); w.now = 90; w.smooth = w.untouched() - 400;
    w.feed(400, 20); w.note(0, SRC_RAIL_ON);
    w.feed(400, 6000);
    TEST_ASSERT_EQUAL_INT(1, w.syncs);
    TEST_ASSERT_TRUE(w.firedAt >= 90 + HOLD_MS && w.firedAt < 90 + HOLD_MS + 2 * SAMPLE_MS);
    TEST_ASSERT_EQUAL_INT(-1, w.lamp);           // restored to the pre-wake level
    TEST_ASSERT_EQUAL_INT(0, w.presses);
  }
  (void)taps; (void)p; (void)syncs; (void)down3;
}

void test_3727_lamp_step_down_under_the_finger_releases() {
  // A lamp level that reads 70 below the previous one (6.5 %, more than the
  // 2 % hysteresis): the lifted finger leaves the reading under the release
  // line. The rise rule releases it; without it the next tap is lost.
  for (int rule = 0; rule < 2; rule++) {
    TouchLogicConfig c = cfgB27(); if (!rule) c.stepRiseBandPct = 0;
    Dev27 d(c); d.lampOff[0] = -70; d.begin(true, -1);
    d.feed(0, 1000);
    d.tap(80, 120, 600);                         // off -> 1 (70 lower)
    d.tap(80, 120, 1500);                        // 600 ms later: 1 -> 2
    TEST_ASSERT_EQUAL_INT(rule ? 2 : 1, d.presses);
    TEST_ASSERT_EQUAL_INT(0, d.syncs);
  }
}

void test_3727_state_change_during_a_landing_finger_is_deferred() {
  // A finger closing in over 400 ms (a slow, light touch) while the firmware
  // announces a change 200 ms in (the dip began ~120 ms before it): 3.7.26
  // blanked it; 3.7.27 defers the re-learn and the touch counts -- also
  // when the change is the 122-count OLED step, and the next tap counts too.
  for (int big = 0; big < 2; big++) for (int rev = 0; rev < 2; rev++) {
    Dev27 d(rev ? cfgB27() : cfgB26at4()); d.begin(!big, -1); d.feed(0, 1000);
    for (uint32_t e = 0; e < 600; e += SAMPLE_MS) {
      if (e == 200) { if (big) d.setOled(true); else { d.extra = -4; d.note(0, SRC_AUDIO_ON); } }
      d.feed(e < 400 ? 75 * e / 400 : 75, SAMPLE_MS);
    }
    d.feed(0, 800);
    if (rev) {
      TEST_ASSERT_EQUAL_INT(1, d.presses);
      TEST_ASSERT_FALSE(d.t.down());
      TEST_ASSERT_UINT32_WITHIN(4, d.untouched(), d.t.baseline());
      d.tap(70);
      TEST_ASSERT_EQUAL_INT(2, d.presses);
    } else {
      TEST_ASSERT_EQUAL_INT(0, d.presses);
    }
    TEST_ASSERT_EQUAL_INT(0, d.syncs);
  }
}

void test_3727_tap_landing_inside_a_relearn_window_counts() {
  // OLED change at t, tap 100 ms later (inside 3.7.26's 150 ms hold-off +
  // 80 ms window; in 3.7.27's 60 ms collection): 3.7.26 rules lose it.
  for (int rev = 0; rev < 2; rev++) {
    Dev27 d(rev ? cfgB27() : cfgB26at4()); d.begin(true, -1); d.feed(0, 1000);
    d.setOled(false);
    d.feed(0, 100);
    d.tap(70);
    TEST_ASSERT_EQUAL_INT(rev ? 1 : 0, d.presses);
  }
}

void test_3727_attempt_log_entries() {
  // what ev=tpress records for a near miss (3.7.26 line) and a press (3.7.27)
  Dev27 o(cfgB26()); o.begin(true, -1); o.feed(0, 1000);
  TouchAttempt a; while (o.t.takeAttempt(a)) {}
  o.tap(60);
  TEST_ASSERT_TRUE(o.t.takeAttempt(a));
  TEST_ASSERT_EQUAL_UINT8(ATT_NEAR_MISS, a.result);
  TEST_ASSERT_UINT32_WITHIN(3, U1107, a.base);
  TEST_ASSERT_UINT32_WITHIN(5, U1107 - 60, a.minRaw);
  TEST_ASSERT_UINT32_WITHIN(2, 963, a.thr);
  Dev27 n(cfgB27()); n.begin(true, -1); n.feed(0, 1000);
  while (n.t.takeAttempt(a)) {}
  n.tap(60, 200);
  TEST_ASSERT_TRUE(n.t.takeAttempt(a));
  TEST_ASSERT_EQUAL_UINT8(ATT_PRESS, a.result);
  TEST_ASSERT_UINT32_WITHIN(3, U1107, a.base);
  TEST_ASSERT_UINT32_WITHIN(5, U1107 - 60, a.minRaw);
  TEST_ASSERT_UINT32_WITHIN(2, 1028, a.thr);
  TEST_ASSERT_TRUE(a.durMs >= 150 && a.durMs <= 260);
  // an unannounced drift crossing the line: one "unsharp" entry
  Dev27 u(cfgB27()); u.begin(true, -1); u.feed(0, 1000);
  while (u.t.takeAttempt(a)) {}
  for (int i = 0; i < 300; i++) { u.extra = -(int32_t)(80 * i / 300); u.feed(0, SAMPLE_MS); }
  u.feed(0, 500);
  bool sawUnsharp = false;
  while (u.t.takeAttempt(a)) if (a.result == ATT_UNSHARP) sawUnsharp = true;
  TEST_ASSERT_TRUE(sawUnsharp);
  TEST_ASSERT_EQUAL_INT(0, u.presses);
}

// ══════════════════════════════════════════════════════════════════════════
//  FW 3.7.28: phantom lamp steps + sync right after a wake (Zvika 11-07 on
//  3.7.27: "from a completely off state it wakes, steps to level 1, then to
//  level 2 untouched, then often syncs"). The 3.7.27 remote log (14:40-14:43)
//  holds no cold boot (one ev=boot, reset_reason 3 = the OTA reset, boots=1):
//  the reports are touch wakes from deep sleep with the lamp off. Numbers:
//  ev=wake confirm 95, rail 111, lit 283, ready 1105-1143 ms; ev=tapl
//  old_wait 525-550 ms (the "first press" of the wake at ~575 ms, every time);
//  seed 1082 (ev=tpress 10101 base 1082, min 1082: no sample below it, the
//  finger was gone when sampling began); rail on, before the OLED/I2C
//  bring-up 1202 (ev=hold base 1202/1203; ev=tstepx max_up +124..+127, a led
//  re-learn); after it 1075-1077 with the screen on OR off (ev=hold raw
//  1075/1076, ev=rebase stuck new_base 1077, ev=cal 1075-1077; ev=tstep
//  oled_off -6..-8 -- so 3.7.27's "screen off reads +122" model was the
//  pre-bring-up level, frozen in base_now by a held phantom press). The three
//  syncs: ev=hold sync_fired raw 1075/1076/1076, base 1202/1203/1203, depth
//  127, edge_drop 92/97/98, held 5005-5007 ms, uptime 5 s.
// ══════════════════════════════════════════════════════════════════════════
static const uint32_t CAL1107B = 1077;

// A touch wake as setup() runs it (main.cpp), 10 ms samples through the IIR.
struct BootSim {
  int32_t preOled = 1202, oledStep = -116, offStep = -7, audioStep = -4;   // 1202 -> 1075
  uint32_t beginAt = 90, railAt = 280, fingerOff = 250;
  uint32_t oledAt = 550, oledDur = 40, offAt = 640, audioAt = 700, audioDur = 30, readyAt = 830;
  // the bring-up's step: 0 instant at the call, 1 ramp over the call,
  // 2 ramp of rampMs after the call returns, 3 instant and never announced
  int oledMode = 0; uint32_t rampMs = 120;
  bool preAnnounce = true, armAtReady = true;   // 3.7.28 main.cpp / audio_util.cpp / touchSenseArmRequest()
  uint32_t seed = 1082, ref = CAL1107B, wakeFinger = 400;
  int noiseAmp = 0; uint32_t rng = 7;
  TouchTracker t; TouchHoldTimer h; TouchLogicConfig cfg{};
  uint32_t now = 0, smooth = 0;
  int lamp = 0, lampBefore = -1, presses = 0, syncs = 0;
  uint32_t firstPressAt = 0, firedAt = 0, armedAt = 0, holdBase = 0, holdRaw = 0, holdEdge = 0;
  bool armReqDone = false;
  int ev[REB_REASON_COUNT] = {};   // rebase events as they come (the tracker queue holds 8)
  void drain() { TouchRebaseEvent e; while (t.takeEvent(e)) if (e.reason < REB_REASON_COUNT) ev[e.reason]++; }
  int nz() { if (!noiseAmp) return 0; rng = rng * 1103515245u + 12345u; return (int)((rng >> 16) % (2 * noiseAmp + 1)) - noiseAmp; }
  int32_t untouchedAt(uint32_t ms) const {
    int32_t u = preOled;
    const uint32_t end = oledAt + oledDur;
    if (oledMode == 0 || oledMode == 3) { if (ms >= oledAt) u += oledStep; }
    else if (oledMode == 1) { if (ms >= end) u += oledStep; else if (ms >= oledAt) u += oledStep * (int32_t)(ms - oledAt) / (int32_t)oledDur; }
    else { if (ms >= end + rampMs) u += oledStep; else if (ms >= end) u += oledStep * (int32_t)(ms - end) / (int32_t)rampMs; }
    if (ms >= offAt) u += offStep;
    if (ms >= audioAt + audioDur / 2) u += audioStep;
    return u;
  }
  void note(uint8_t src, uint32_t extra = 0) { t.noteStateChange(now + cfg.stepHoldOffMs + extra, src, now); }
  void begin(const TouchLogicConfig &c) {
    cfg = c;
    t.begin(cfg, seed, true, beginAt); t.seedSharp(true); t.setReference(ref); t.bootBegin();
    h.begin(HOLD_MS, HOLD_GAP_MS); h.wakePress(beginAt);
    now = railAt; smooth = (uint32_t)(untouchedAt(now) - (railAt < fingerOff ? (int32_t)wakeFinger : 0));
    note(SRC_LED); note(SRC_RAIL_ON);
  }
  void step(uint32_t finger) {
    now += SAMPLE_MS;
    if (now == oledAt && preAnnounce && oledMode != 3) note(SRC_OLED_ON);
    if (now == oledAt + oledDur && oledMode != 3) note(SRC_OLED_ON);
    if (now == offAt) note(SRC_OLED_OFF);
    if (now == audioAt && preAnnounce) note(SRC_AUDIO_ON);
    if (now == audioAt + audioDur) note(SRC_AUDIO_ON);
    if (now == readyAt && armAtReady && !armReqDone) { t.armRequest(now + 80, now); armReqDone = true; }
    if (now < fingerOff) finger = wakeFinger;
    int32_t u = untouchedAt(now) + nz();
    uint32_t raw = u > (int32_t)finger ? (uint32_t)(u - (int32_t)finger) : 0;
    smooth = (smooth + raw) / 2;
    bool was = t.down(), d = t.update(smooth, now);
    drain();
    if (d && !was) {
      presses++; if (!firstPressAt) firstPressAt = now;
      lampBefore = lamp; lamp = Dev26::next(lamp);
      note(SRC_LED, 250);
    }
    if (!armedAt && armReqDone && t.armed()) armedAt = now;
    if (h.update(d && t.holdEligible(), now, true)) {
      syncs++;
      if (!firedAt) { firedAt = now; holdBase = t.baseline(); holdRaw = smooth; holdEdge = t.edgeDrop(); }
      lamp = lampBefore;
    }
  }
  void run(uint32_t untilMs, uint32_t finger = 0) { while (now < untilMs) step(finger); }
  void tap(uint32_t finger, uint32_t ms, uint32_t gap) {
    uint32_t e = now + ms; while (now < e) step(finger);
    e = now + gap; while (now < e) step(0);
  }
};
static TouchLogicConfig cfgW27() { return touchAwakeConfig(calWith(CAL1107B, 20), timing27(), 0, 40); }
static TouchLogicConfig cfgW28() { return touchAwakeConfig(calWith(CAL1107B, 20), g29 ? timing29() : timing28(), 0, 40); }

void test_3728_wake_phantom_reproduced_on_3727() {
  // 3.7.27 rules, the OLED announced only after setupOled() returned, the
  // drop inside the call (instant / ramp) or never announced: one phantom
  // press ~570-600 ms after app start (log: ~575 ms), and nobody touching,
  // a hold-to-sync exactly 5 s later against base 1202 at raw 1075 (log:
  // 1202/1203, 1075/1076, edge 92-98). A ramp AFTER the call is learnt (the
  // 3.7.26-style re-learn) -- so the logged drop happened inside setupOled().
  const int modes[] = {0, 1, 3};
  for (int m : modes) {
    BootSim s; s.oledMode = m; s.preAnnounce = false; s.armAtReady = false;
    s.begin(cfgW27());
    s.run(60000);
    TEST_ASSERT_EQUAL_INT(1, s.presses);
    TEST_ASSERT_TRUE(s.firstPressAt >= 560 && s.firstPressAt <= 610);
    TEST_ASSERT_EQUAL_INT(1, s.syncs);
    TEST_ASSERT_EQUAL_UINT32(s.firstPressAt + HOLD_MS, s.firedAt);
    TEST_ASSERT_UINT32_WITHIN(2, 1202, s.holdBase);
    TEST_ASSERT_UINT32_WITHIN(2, 1075, s.holdRaw);
    TEST_ASSERT_TRUE(s.holdEdge >= 48 / 2);       // "sharp" (half the 48-count press drop)
  }
  BootSim a; a.oledMode = 2; a.preAnnounce = false; a.armAtReady = false; a.begin(cfgW27()); a.run(60000);
  TEST_ASSERT_EQUAL_INT(0, a.presses);
  TEST_ASSERT_EQUAL_INT(0, a.syncs);
}

void test_3728_wake_no_phantom_untouched_for_a_minute() {
  // 3.7.28: the same four step shapes, nobody touching for 60 s after the wake
  for (int m = 0; m < 4; m++) for (int nz = 0; nz < 2; nz++) {
    BootSim s; s.oledMode = m; s.noiseAmp = nz ? 3 : 0;
    s.begin(cfgW28());
    s.run(60000);
    TEST_ASSERT_EQUAL_INT(0, s.syncs);
    TEST_ASSERT_FALSE(s.t.down());
    TEST_ASSERT_TRUE(s.t.armed());
    TEST_ASSERT_UINT32_WITHIN(4, 1075, s.t.baseline());
    // armed at most ~0.4 s after setup() ends (model: 1110 ms after app start, 280 after ready)
    TEST_ASSERT_TRUE(s.armedAt > s.readyAt && s.armedAt <= s.readyAt + 400);
    if (m != 3) {
      TEST_ASSERT_EQUAL_INT(0, s.presses);     // no phantom lamp step at all
    } else {
      // never announced: the drop still steps the lamp once (a press in the
      // boot phase), but it can't sync and arming releases it
      TEST_ASSERT_EQUAL_INT(1, s.presses);
      TEST_ASSERT_EQUAL_UINT16(1, s.t.preArmPresses());
      TEST_ASSERT_EQUAL_INT(1, s.ev[REB_ARM_RECLASSIFIED]);
    }
    if (m == 0 && !nz) printf("3.7.28 touch wake: armed %u ms after app start (setup() ended at %u)\n", s.armedAt, s.readyAt);
  }
}

void test_3728_wake_then_tap_and_hold_after_arming() {
  for (int m = 0; m < 4; m++) {
    // a tap right after arming steps the lamp (1 -> 2) ...
    BootSim s; s.oledMode = m; s.begin(cfgW28());
    while (!s.t.armed()) s.step(0);
    const int p0 = s.presses, l0 = s.lamp;
    s.tap(70, 120, 600);
    TEST_ASSERT_EQUAL_INT(p0 + 1, s.presses);
    TEST_ASSERT_EQUAL_INT(Dev26::next(l0), s.lamp);
    TEST_ASSERT_EQUAL_INT(0, s.syncs);
    // ... a single-finger hold right after arming syncs once, 5 s from its edge
    BootSim q; q.oledMode = m; q.begin(cfgW28());
    while (!q.t.armed()) q.step(0);
    const int q0 = q.presses; q.firstPressAt = 0;
    q.tap(60, 6000, 1000);
    TEST_ASSERT_EQUAL_INT(q0 + 1, q.presses);
    TEST_ASSERT_EQUAL_INT(1, q.syncs);
    TEST_ASSERT_EQUAL_UINT32(q.firstPressAt + HOLD_MS, q.firedAt);
  }
}

void test_3728_wake_taps_during_setup_still_count() {
  // 3.7.16's taps answered during setup(): a 70-count tap every 400 ms from
  // 500 ms. Only the one landing in the OLED bring-up's blanked window is lost.
  BootSim s; s.begin(cfgW28());
  int taps = 0;
  while (s.now < 5000) {
    uint32_t f = 0;
    if (s.now >= 500) { uint32_t ph = (s.now - 500) % 400; if (ph < 120) f = 70; if (ph == 0) taps++; }
    s.step(f);
  }
  TEST_ASSERT_EQUAL_INT(12, taps);
  TEST_ASSERT_EQUAL_INT(11, s.presses);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
  TEST_ASSERT_TRUE(s.t.armed());
}

void test_3728_hold_from_sleep_still_syncs_once() {
  // the confirmed wake press is a real (hardware) edge: held 6 s it syncs
  // once, 5 s after the confirmation, also while the boot phase runs
  BootSim w; w.fingerOff = 6200; w.begin(cfgW28());
  w.run(9000);
  TEST_ASSERT_EQUAL_INT(1, w.syncs);
  TEST_ASSERT_TRUE(w.firedAt >= w.beginAt + HOLD_MS && w.firedAt < w.beginAt + HOLD_MS + 3 * SAMPLE_MS);
  TEST_ASSERT_EQUAL_INT(0, w.presses);
  TEST_ASSERT_TRUE(w.t.armed());
}

void test_3728_press_before_arming_never_syncs() {
  // a real finger landing in the boot phase (460 ms: already dipping when
  // setupOled() is announced, so the edge guard keeps it a press) and held
  // 8 s: the lamp steps, no sync (its edge predates arming), it is not
  // reclassified (it reads below the calibration's press line); after its
  // release the next 5 s hold syncs once. (A finger landing INSIDE a boot
  // window, 520-1100 ms here, is not a press at all: blanked, or learnt as
  // the level and dropped on its release -- the boot phase is blind there.)
  BootSim s; s.begin(cfgW28());
  s.run(460);
  s.tap(80, 8000, 1000);
  TEST_ASSERT_EQUAL_INT(1, s.presses);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
  TEST_ASSERT_EQUAL_INT(0, s.ev[REB_ARM_RECLASSIFIED]);
  TEST_ASSERT_TRUE(s.t.armed());
  s.firstPressAt = 0;
  s.tap(70, 5500, 800);
  TEST_ASSERT_EQUAL_INT(2, s.presses);
  TEST_ASSERT_EQUAL_INT(1, s.syncs);
}

// Cold boot / reset (no touch wake): power-on, the rail, the OLED bring-up,
// the cold-boot sync (Wi-Fi on/off), setupAudio(), the calibration, then
// touchSenseArmNow(). Levels: rail off 1131 (sleep_base), rail on 1202, after
// the bring-up 1075 (as above); Wi-Fi +-60 and a slow settling drift of the
// pad over the first 20 s (-15 counts, unannounced) are assumptions (no cold
// boot is logged on 3.7.26/3.7.27). Fed = the tracker sees every sample of
// the boot (firmware: it sees none until arming -- worst case here).
struct ColdSim {
  TouchTracker t; TouchHoldTimer h; TouchLogicConfig cfg{};
  uint32_t now = 0, smooth = 1131, armedAt = 0, armReqAt = 0, firedAt = 0, lastPressAt = 0;
  int presses = 0, syncs = 0, noiseAmp = 3; uint32_t rng = 11;
  bool fed = true;
  int32_t extra = 0;
  int ev[REB_REASON_COUNT] = {};
  int nz() { rng = rng * 1103515245u + 12345u; return (int)((rng >> 16) % (2 * noiseAmp + 1)) - noiseAmp; }
  int32_t level(uint32_t ms) const {
    if (ms < 150) return 1131;                                   // rail off
    int32_t u = 1202;
    if (ms >= 600) u -= 127;                                     // OLED/I2C bring-up (instant, inside the call)
    if (ms >= 1200 && ms < 7000) u += 60;                        // Wi-Fi on for the sync (assumed)
    if (ms >= 7100) u -= 4;                                      // setupAudio()
    u -= (int32_t)(15 * (ms < 20000 ? ms : 20000) / 20000);      // settling drift (assumed)
    return u + extra;
  }
  void note(uint8_t src) { if (fed) t.noteStateChange(now + cfg.stepHoldOffMs, src, now); }
  void begin(const TouchLogicConfig &c) {
    cfg = c; t.begin(cfg, CAL1107B, false, 0); t.setReference(CAL1107B); t.bootBegin(); h.begin(HOLD_MS, HOLD_GAP_MS);
  }
  void step(uint32_t finger) {
    now += SAMPLE_MS;
    if (now == 150) note(SRC_RAIL_ON);
    if (now == 590 || now == 640) note(SRC_OLED_ON);             // before and after setupOled()
    if (now == 1200) note(5 /*wifi_on*/);
    if (now == 7000) note(6 /*wifi_off*/);
    if (now == 7100 || now == 7130) note(SRC_AUDIO_ON);
    if (now == 8000) {                                           // end of setup(): touchSenseArmNow()
      if (t.down()) t.rebase(t.baseline());
      t.armRequest(now + 80, now); armReqAt = now; fed = true;
    }
    int32_t u = level(now) + nz();
    uint32_t raw = u > (int32_t)finger ? (uint32_t)(u - (int32_t)finger) : 0;
    smooth = (smooth + raw) / 2;
    if (!fed) return;
    bool was = t.down(), d = t.update(smooth, now);
    { TouchRebaseEvent e; while (t.takeEvent(e)) if (e.reason < REB_REASON_COUNT) ev[e.reason]++; }
    if (d && !was) { presses++; lastPressAt = now; }
    if (!armedAt && armReqAt && t.armed()) armedAt = now;
    if (h.update(d && t.holdEligible(), now, true)) { syncs++; firedAt = now; }
  }
  void run(uint32_t until, uint32_t finger = 0) { while (now < until) step(finger); }
};

void test_3728_cold_boot_drift_no_press_no_sync() {
  for (int fed = 0; fed < 2; fed++) {
    ColdSim c; c.fed = fed; c.begin(cfgW28());
    c.run(8000);
    TEST_ASSERT_EQUAL_INT(0, c.syncs);                           // nothing can sync before arming
    const int p0 = c.presses;
    c.run(8000 + 60000);                                         // a minute untouched after setup()
    TEST_ASSERT_TRUE(c.t.armed());
    TEST_ASSERT_TRUE(c.armedAt - c.armReqAt <= 200);
    TEST_ASSERT_EQUAL_INT(p0, c.presses);
    TEST_ASSERT_EQUAL_INT(0, c.syncs);
    TEST_ASSERT_UINT32_WITHIN(6, (uint32_t)c.level(c.now), c.t.baseline());
    if (!fed) {
      TEST_ASSERT_EQUAL_INT(0, c.presses);
      printf("3.7.28 cold boot: armed %u ms after touchSenseArmNow() started\n", c.armedAt - c.armReqAt);
    }
    // then a tap: lamp level 1; a 5 s hold: exactly one sync
    c.run(c.now + 120, 70); c.run(c.now + 600);
    TEST_ASSERT_EQUAL_INT(p0 + 1, c.presses);
    c.run(c.now + 5500, 60); c.run(c.now + 1000);
    TEST_ASSERT_EQUAL_INT(p0 + 2, c.presses);
    TEST_ASSERT_EQUAL_INT(1, c.syncs);
    TEST_ASSERT_EQUAL_UINT32(c.lastPressAt + HOLD_MS, c.firedAt);
  }
  // the same boot on 3.7.27 rules, fed: the Wi-Fi and bring-up steps are
  // re-learnt, but a held boot press could sync -- shown by a finger landing
  // at 2.5 s and held: 3.7.27 syncs at 7.5 s, 3.7.28 never (pre-arm edge)
  for (int rev = 0; rev < 2; rev++) {
    ColdSim c; c.begin(rev ? cfgW28() : cfgW27());
    c.run(2500); c.run(9000, 80);
    TEST_ASSERT_EQUAL_INT(rev ? 0 : 1, c.syncs);
  }
}

void test_3728_press_right_after_arming() {
  // touchSenseArmNow() at the end of a cold boot, then taps 0 / 50 / 150 ms
  // after it armed: each one counts (lamp step)
  const uint32_t delays[] = {0, 50, 150};
  for (uint32_t dly : delays) {
    ColdSim c; c.fed = false; c.begin(cfgW28());
    c.run(8000);
    while (!c.t.armed()) c.step(0);
    c.run(c.now + dly);
    c.run(c.now + 120, 70); c.run(c.now + 500);
    TEST_ASSERT_EQUAL_INT(1, c.presses);
    TEST_ASSERT_EQUAL_INT(0, c.syncs);
  }
}

void test_3728_arm_timeout_and_far_level() {
  // a pad that never sits still (+-80 counts raw) arms on the deadline, 2 s after
  // the request, keeping its baseline (touch_sense then runs the 3.7.26
  // calibration-checked rebase)
  ColdSim c; c.fed = false; c.noiseAmp = 80; c.begin(cfgW28());
  c.run(8000);
  while (!c.t.armed() && c.now < 12000) c.step(0);
  TEST_ASSERT_TRUE(c.t.armed());
  TEST_ASSERT_UINT32_WITHIN(20, 2000, c.armedAt - c.armReqAt);
  TEST_ASSERT_EQUAL_INT(1, c.ev[REB_ARM_TIMEOUT]);
  // a steady level far (+30 %) from the calibration needs two agreeing windows
  ColdSim f; f.fed = false; f.extra = 330; f.noiseAmp = 1; f.begin(cfgW28());
  f.run(8000);
  while (!f.t.armed() && f.now < 12000) f.step(0);
  TEST_ASSERT_TRUE(f.t.armed());
  TEST_ASSERT_TRUE(f.t.armWindows() >= 2);
  TEST_ASSERT_UINT32_WITHIN(4, (uint32_t)f.level(f.now), f.t.baseline());
  TEST_ASSERT_EQUAL_INT(1, f.ev[REB_ARMED]);
}

void test_3728_off_by_default() {
  // every 3.7.28 field 0 = the 3.7.27 tracker: bootBegin() is a no-op
  TouchTracker t; t.begin(cfgW27(), 1077, false, 0); t.bootBegin();
  TEST_ASSERT_TRUE(t.armed());
  uint32_t now = 0, sm = 1077;
  for (int i = 0; i < 30; i++) { now += 10; t.update(sm, now); }
  for (int i = 0; i < 10; i++) { now += 10; sm = (sm + 1007) / 2; t.update(sm, now); }
  TEST_ASSERT_TRUE(t.holdEligible());
}

// 3.7.28 regression: the 3.7.27 suites on the 3.7.28 config (armed first)
#define RUN28(fn) do { g28 = true; fn(); g28 = false; } while (0)
void test_3728_regression_3727_a_b_c() {
  RUN28(test_3727_a_oled_on_single_finger_taps);
  RUN28(test_3727_b_taps_after_a_touch_wake_screen_off);
  RUN28(test_3727_b_wake_press_seeded_above_the_new_level_still_releases);
  RUN28(test_3727_c_lamp_on_screen_off_single_finger_taps);
}
void test_3728_regression_3727_holds_and_phantoms() {
  RUN28(test_3727_hold_with_the_screen_off_is_no_longer_cut_at_2s);
  RUN28(test_3727_untouched_and_announced_steps_never_press);
  RUN28(test_3727_phantom_regressions_from_3726);
}
void test_3728_regression_3727_gestures() {
  RUN28(test_3727_gestures);
  RUN28(test_3727_lamp_step_down_under_the_finger_releases);
  RUN28(test_3727_state_change_during_a_landing_finger_is_deferred);
  RUN28(test_3727_tap_landing_inside_a_relearn_window_counts);
  RUN28(test_3727_attempt_log_entries);
}

// ══════════════════════════════════════════════════════════════════════════
// 3.7.29 (docs/touch.md §16). Zvika, 11-07, on 3.7.28: (A1) a short tap
// doesn't wake the light; (A2) a longer touch wakes it at level 1 and then
// it steps to level 2 at once. No 3.7.28 record is on the server yet (the
// unit took the OTA at 16:47 and hasn't synced since), so A2 is modelled
// on the 3.7.27 touch-wake timeline (BootSim) with a finger that stays on
// through the rail coming up: the rail-on level is ~1202 against a seed of
// ~1082, so the seeded wake press "releases" with the finger still on, the
// level WITH the finger is learnt, and the finger pressing a little harder
// is a new sharp press (the lamp steps 1 -> 2). Finger depths with the rail
// on: single finger 55-92 (ev=tpress 11-07), the 16:52 wake hold 189.
// A1: the 11-07 wake records (unit A, 3.7.26/3.7.27).
// ══════════════════════════════════════════════════════════════════════════
static TouchLogicConfig cfgW29() { return touchAwakeConfig(calWith(CAL1107B, 20), timing29(), 0, 40); }

// Finger shapes for a wake touch (counts below the untouched level, rail on)
static uint32_t fingerProfile(int mode, uint32_t t, uint32_t f0, uint32_t dur) {
  if (t >= dur) return 0;
  if (mode == 0) return f0;                                   // constant
  if (mode == 1) return t < 450 ? f0 : f0 + 70;               // presses harder after ~0.45 s
  if (mode == 2) { double s = sin(6.2831853 * t / 400.0); return (uint32_t)((int)f0 + (int)(20 * s)); }  // +-20 wobble
  if (mode == 3) return t < 700 ? f0 + 70 : f0;               // firm, then eases off a little (still on)
  return f0;
}
struct WakeRun { int extraPresses = 0, syncs = 0; uint32_t firedAt = 0, beginAt = 0; bool nextTapOnce = false; };
static WakeRun wakeTouch(const TouchLogicConfig &cfg, int mode, uint32_t f0, uint32_t durMs) {
  BootSim s; s.wakeFinger = fingerProfile(mode, s.railAt, f0, durMs); s.fingerOff = s.railAt + 1;
  s.begin(cfg);
  while (s.now < durMs + 3000) s.step(fingerProfile(mode, s.now + SAMPLE_MS, f0, durMs));
  WakeRun r; r.extraPresses = s.presses; r.syncs = s.syncs; r.firedAt = s.firedAt; r.beginAt = s.beginAt;
  const int p0 = s.presses; const int l0 = s.lamp;
  s.tap(70, 120, 600);
  r.nextTapOnce = s.presses == p0 + 1 && s.lamp == Dev26::next(l0);
  return r;
}

void test_3729_longer_wake_touch_steps_twice_on_3728() {
  // A2 reproduced: a single finger that stays on and presses a little harder
  // (+70 at 0.45 s) -> one extra lamp step on 3.7.28, none on 3.7.29
  const uint32_t fingers[] = {50, 60, 100};
  const uint32_t durs[] = {700, 1000, 1600, 3000};
  for (uint32_t f : fingers) for (uint32_t d : durs) {
    TEST_ASSERT_EQUAL_INT(1, wakeTouch(cfgW28(), 1, f, d).extraPresses);
    TEST_ASSERT_EQUAL_INT(0, wakeTouch(cfgW29(), 1, f, d).extraPresses);
  }
  // and a light finger held from sleep never synced on 3.7.28 (the seeded
  // press released at the rail-on rise); 3.7.29: once, 5 s after the wake
  WakeRun h28 = wakeTouch(cfgW28(), 0, 60, 6000), h29 = wakeTouch(cfgW29(), 0, 60, 6000);
  TEST_ASSERT_EQUAL_INT(0, h28.syncs);
  TEST_ASSERT_EQUAL_INT(1, h29.syncs);
}

void test_3729_wake_touch_is_exactly_one_step() {
  // every finger shape / depth / duration: no lamp step beyond the wake one,
  // the next real tap steps exactly once, and the touch syncs (once, 5 s
  // after the wake confirmation) iff it was held past that
  const uint32_t fingers[] = {50, 60, 100, 190};
  int n = 0;
  for (int mode = 0; mode < 4; mode++) for (uint32_t f : fingers)
    for (uint32_t d = 400; d <= 6400; d += 300) {
      WakeRun r = wakeTouch(cfgW29(), mode, f, d);
      TEST_ASSERT_EQUAL_INT(0, r.extraPresses);
      TEST_ASSERT_TRUE(r.nextTapOnce);
      TEST_ASSERT_TRUE(r.syncs <= 1);
      const bool longEnough = d > r.beginAt + HOLD_MS + 2 * SAMPLE_MS;
      if (!longEnough) TEST_ASSERT_EQUAL_INT(0, r.syncs);
      else if (!(mode == 2 && f == 50)) {   // (a 30-70 count wobble: barely touching, may drop out)
        TEST_ASSERT_EQUAL_INT(1, r.syncs);
        TEST_ASSERT_TRUE(r.firedAt >= r.beginAt + HOLD_MS && r.firedAt <= r.beginAt + HOLD_MS + 3 * SAMPLE_MS);
      }
      n++;
    }
  printf("3.7.29 wake touches: %d shapes x depths x durations, each one lamp step\n", n);
}

void test_3729_release_then_next_tap_steps_to_level_2() {
  // finger 100 held 1.5 s from sleep, lifted: released (R1, the rise), the
  // baseline is the untouched level again; a tap 200 ms or 600 ms after the
  // lift steps 1 -> 2 exactly once
  const uint32_t gaps[] = {200, 600};
  for (uint32_t g : gaps) {
    BootSim s; s.wakeFinger = 100; s.fingerOff = s.railAt + 1; s.begin(cfgW29());
    s.lamp = 0;                                   // level 1 (setup() stepped it for the wake)
    while (s.now < 1500) s.step(100);
    while (s.now < 1500 + g) s.step(0);
    TEST_ASSERT_FALSE(s.t.down());
    TEST_ASSERT_FALSE(s.t.wakeContinuing());
    TEST_ASSERT_EQUAL_UINT8(1, s.t.wakeEndReason());
    TEST_ASSERT_UINT32_WITHIN(8, 1075, s.t.baseline());
    s.tap(70, 120, 600);
    TEST_ASSERT_EQUAL_INT(1, s.presses);
    TEST_ASSERT_EQUAL_INT(1, s.lamp);             // level 2
    TEST_ASSERT_EQUAL_INT(0, s.syncs);
  }
}

void test_3729_short_wake_tap_then_nobody_touches() {
  // the wake finger gone before the first sample (250 ms), nobody touching
  // for a minute, all four bring-up shapes, +-0/3 noise: no lamp step (also
  // when the bring-up isn't announced: merged), no sync, the continuing
  // press ends at arming on the untouched reference (R2)
  for (int m = 0; m < 4; m++) for (int nz = 0; nz < 2; nz++) {
    BootSim s; s.oledMode = m; s.noiseAmp = nz ? 3 : 0;
    s.begin(cfgW29());
    s.run(60000);
    TEST_ASSERT_EQUAL_INT(0, s.presses);
    TEST_ASSERT_EQUAL_INT(0, s.syncs);
    TEST_ASSERT_FALSE(s.t.down());
    TEST_ASSERT_TRUE(s.t.armed());
    TEST_ASSERT_UINT32_WITHIN(4, 1075, s.t.baseline());
    if (m != 3) {
      TEST_ASSERT_EQUAL_UINT8(2, s.t.wakeEndReason());   // at the arming window: 1110 ms (setup() ends 830)
      TEST_ASSERT_TRUE(s.t.wakeEndMs() >= s.armedAt && s.t.wakeEndMs() <= s.armedAt + 60);
    } else {
      // never announced: the merged phantom press is reclassified when arming
      // is requested (880 ms; armed 980) -- it ends the continuing press too
      TEST_ASSERT_EQUAL_UINT8(3, s.t.wakeEndReason());
      TEST_ASSERT_EQUAL_INT(1, s.ev[REB_ARM_RECLASSIFIED]);
      TEST_ASSERT_TRUE(s.t.wakeEndMs() <= s.armedAt);
    }
    if (m == 0 && !nz) printf("3.7.29 short wake tap: the wake press ends at %u ms (armed %u)\n", s.t.wakeEndMs(), s.armedAt);
  }
}

void test_3729_taps_during_setup_after_a_short_wake_tap() {
  // the 3.7.28 test's taps (70 counts every 400 ms from 500 ms) after a wake
  // tap that was gone before sampling began: the first one is taken as the
  // wake press continuing (the wake finger's lift was never seen); its own
  // lift ends that, and every later tap counts. 3.7.28 counted 11 of 12.
  BootSim s; s.begin(cfgW29());
  int taps = 0;
  while (s.now < 5000) {
    uint32_t f = 0;
    if (s.now >= 500) { uint32_t ph = (s.now - 500) % 400; if (ph < 120) f = 70; if (ph == 0) taps++; }
    s.step(f);
  }
  TEST_ASSERT_EQUAL_INT(12, taps);
  printf("3.7.29: taps during setup after a short wake tap: %d of 12 counted\n", s.presses);
  TEST_ASSERT_TRUE(s.presses >= 10);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
  TEST_ASSERT_TRUE(s.t.armed());
}

void test_3729_finger_back_on_after_a_short_wake_tap() {
  // the 3.7.28 case "a finger landing at 460 ms and held 8 s": the lift of
  // the wake finger (before 290 ms) was never sampled, so this is the wake
  // press continuing -- no lamp step, and it syncs once, 5 s from the wake
  // (3.7.28: one lamp step, no sync). Lifted, the next 5 s hold syncs again.
  BootSim s; s.begin(cfgW29());
  s.run(460);
  s.tap(80, 8000, 1000);
  TEST_ASSERT_EQUAL_INT(0, s.presses);
  TEST_ASSERT_EQUAL_INT(1, s.syncs);
  TEST_ASSERT_TRUE(s.firedAt >= s.beginAt + HOLD_MS && s.firedAt <= s.beginAt + HOLD_MS + 3 * SAMPLE_MS);
  TEST_ASSERT_FALSE(s.t.wakeContinuing());
  s.firstPressAt = 0; s.firedAt = 0;
  s.tap(70, 5500, 800);
  TEST_ASSERT_EQUAL_INT(1, s.presses);
  TEST_ASSERT_EQUAL_INT(2, s.syncs);
}

void test_3729_phantom_bringup_press_is_merged_not_synced() {
  // the 3.7.27 phantom (bring-up drop never announced, learnt pre-OLED 1202)
  // inside the continuing wake press: no lamp step, no sync, baseline 1075
  BootSim s; s.oledMode = 3; s.begin(cfgW29());
  s.run(60000);
  TEST_ASSERT_EQUAL_INT(0, s.presses);
  TEST_ASSERT_EQUAL_INT(0, s.syncs);
  TEST_ASSERT_UINT32_WITHIN(4, 1075, s.t.baseline());
  TEST_ASSERT_TRUE(s.t.wakeMerged() <= 1);
}

void test_3729_short_tap_wake_from_the_logged_numbers() {
  // The 14 false wakes on record (both units; first_raw, sleep_base, margin
  // logged after its +4). 11-07 unit A: each followed by a confirmed wake 0-2 s
  // later. 3.7.29: armed on the 10 % line, every one of them is a TAP.
  struct W { uint32_t first, base; uint8_t loggedMargin; };
  const W fw[] = {{1132, 1117, 24}, {1132, 1131, 24}, {1130, 1131, 24}, {1062, 1117, 21}, {1132, 1118, 18},
                  {1029, 1112, 15}, {1123, 1131, 13}, {1124, 1120, 9}, {1130, 1118, 9}, {1130, 1121, 9},
                  {1152, 1157, 9}, {1105, 1132, 9}, {1191, 1184, 9}, {1188, 1195, 9}};
  for (const W &w : fw) {
    const uint32_t thr29 = touchThresholdBelow(w.base, TOUCH_SLEEP_DROP_PCT, 20);
    TEST_ASSERT_EQUAL_UINT8(TWAKE_TAP, touchClassifyWake(false, w.first, w.base, thr29, true,
                                                         TOUCH_WAKE_TAP_MIN_PCT, TOUCH_WAKE_TAP_ABOVE_PCT));
    // with the line it really had: >= 10 % deep -> TAP, the 5 % ones -> FALSE (shallow line)
    const uint8_t armed = (uint8_t)(w.loggedMargin - 4);
    const uint32_t thrLog = touchThresholdBelow(w.base, armed, 20);
    TEST_ASSERT_EQUAL_UINT8(armed >= 10 ? TWAKE_TAP : TWAKE_FALSE,
                            touchClassifyWake(false, w.first, w.base, thrLog, true, TOUCH_WAKE_TAP_MIN_PCT,
                                              TOUCH_WAKE_TAP_ABOVE_PCT));
  }
  // the confirmed ones stay confirmed; the guard still rejects the rest
  TEST_ASSERT_EQUAL_UINT8(TWAKE_CONFIRMED, touchClassifyWake(true, 731, 1132, 1019, true, 10, 3));
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FALSE, touchClassifyWake(false, 1130, 1131, 1018, false, 10, 3));   // unsteady sleep reference
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FALSE, touchClassifyWake(false, 1180, 1131, 1018, true, 10, 3));    // read 4.3 % ABOVE it
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FALSE, touchClassifyWake(false, 1130, 1131, 1075, true, 10, 3));    // 5 % line
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FALSE, touchClassifyWake(false, 1130, 0, 0, true, 10, 3));          // no reference
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FALSE, touchClassifyWake(false, 1130, 1131, 1018, true, 0, 3));     // feature off
  // the line: 10 % of the logged sleep bases (1112-1135) = 112-114 counts;
  // confirmed wake first readings that day were 696-793 (338-435 below)
  TEST_ASSERT_EQUAL_UINT32(1131 - 113, touchThresholdBelow(1131, TOUCH_SLEEP_DROP_PCT, 20));
}

void test_3729_margin_no_longer_ratchets_on_taps() {
  // 11-07 14:40-16:52 in order (F = false, C = confirmed): 3.7.27 went 5 -> 24 %
  const char seq[] = "FFCCFCFCFFCFFC";
  uint8_t m27 = 5, m29 = TOUCH_SLEEP_DROP_PCT;
  for (const char *p = seq; *p; p++) {
    m27 = touchNextSleepMargin(m27, *p == 'C', 5, TOUCH_SLEEP_DROP_STEP_PCT, TOUCH_SLEEP_DROP_MAX_PCT);
    m29 = touchNextSleepMargin(m29, true, TOUCH_SLEEP_DROP_PCT, TOUCH_SLEEP_DROP_STEP_PCT,
                               TOUCH_SLEEP_DROP_MAX_PCT);   // F = a tap now
  }
  TEST_ASSERT_TRUE(m27 >= 20);
  TEST_ASSERT_EQUAL_UINT8(10, m29);
  // a real false wake still widens it, up to 24 %
  TEST_ASSERT_EQUAL_UINT8(14, touchNextSleepMargin(10, false, 10, 4, 24));
  TEST_ASSERT_EQUAL_UINT8(24, touchNextSleepMargin(22, false, 10, 4, 24));
}

void test_3729_off_by_default() {
  TouchTracker t; t.begin(cfgW28(), 1082, true, 90); t.seedSharp(true); t.bootBegin();
  TEST_ASSERT_FALSE(t.wakeContinuing());
  TouchTracker u; u.begin(cfgW29(), 1082, true, 90); u.seedSharp(true); u.bootBegin();
  TEST_ASSERT_TRUE(u.wakeContinuing());
  TouchTracker v; v.begin(cfgW29(), 1082, true, 90); v.seedSharp(false); v.bootBegin();   // a finger found on the pad
  TEST_ASSERT_FALSE(v.wakeContinuing());
  TouchTracker w; w.begin(cfgW29(), 1082, false, 90); w.bootBegin();                       // tap wake: seeded released
  TEST_ASSERT_FALSE(w.wakeContinuing());
}

// 3.7.29 regression: the 3.7.28 and 3.7.27 suites on the 3.7.29 config
#define RUN29(fn) do { g28 = true; g29 = true; fn(); g29 = false; g28 = false; } while (0)
void test_3729_regression_3728() {
  RUN29(test_3728_wake_then_tap_and_hold_after_arming);
  RUN29(test_3728_hold_from_sleep_still_syncs_once);
  RUN29(test_3728_cold_boot_drift_no_press_no_sync);
  RUN29(test_3728_press_right_after_arming);
  RUN29(test_3728_arm_timeout_and_far_level);
}
void test_3729_regression_3727() {
  RUN29(test_3727_a_oled_on_single_finger_taps);
  RUN29(test_3727_b_taps_after_a_touch_wake_screen_off);
  RUN29(test_3727_b_wake_press_seeded_above_the_new_level_still_releases);
  RUN29(test_3727_c_lamp_on_screen_off_single_finger_taps);
  RUN29(test_3727_hold_with_the_screen_off_is_no_longer_cut_at_2s);
  RUN29(test_3727_untouched_and_announced_steps_never_press);
  RUN29(test_3727_phantom_regressions_from_3726);
  RUN29(test_3727_gestures);
  RUN29(test_3727_lamp_step_down_under_the_finger_releases);
  RUN29(test_3727_state_change_during_a_landing_finger_is_deferred);
  RUN29(test_3727_tap_landing_inside_a_relearn_window_counts);
  RUN29(test_3727_attempt_log_entries);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_threshold_is_percent_below_baseline);
  RUN_TEST(test_threshold_keeps_min_drop_counts);
  RUN_TEST(test_threshold_clamps_at_zero);
  RUN_TEST(test_untouched_noise_never_presses);
  RUN_TEST(test_press_needs_consecutive_polls);
  RUN_TEST(test_single_dropout_does_not_press);
  RUN_TEST(test_release_needs_consecutive_polls);
  RUN_TEST(test_usb_touch_reading_zero_presses);
  RUN_TEST(test_hysteresis_holds_press_between_thresholds);
  RUN_TEST(test_hover_between_thresholds_does_not_press);
  RUN_TEST(test_baseline_follows_upward_step_quickly);
  RUN_TEST(test_slow_downward_drift_never_presses);
  RUN_TEST(test_small_downward_step_is_absorbed);
  RUN_TEST(test_baseline_frozen_while_pressed);
  RUN_TEST(test_stuck_press_rebases_after_stuck_ms);
  RUN_TEST(test_seeded_down_releases_normally);
  RUN_TEST(test_twenty_quick_taps_give_twenty_presses);
  RUN_TEST(test_wake_confirm_needs_consecutive_samples);
  RUN_TEST(test_wake_confirm_rejects_untouched_reading);
  RUN_TEST(test_false_wake_widens_margin_up_to_max);
  RUN_TEST(test_confirmed_wake_narrows_margin_down_to_default);
  RUN_TEST(test_cal_quiet_pad_gets_tight_thresholds);
  RUN_TEST(test_cal_noisy_pad_gets_wider_thresholds);
  RUN_TEST(test_cal_rejects_outliers_without_shifting_baseline);
  RUN_TEST(test_cal_too_many_outliers_is_unstable);
  RUN_TEST(test_cal_rejected_when_touched);
  RUN_TEST(test_cal_higher_than_reference_is_accepted);
  RUN_TEST(test_cal_rejected_when_drifting);
  RUN_TEST(test_cal_rejected_when_out_of_range);
  RUN_TEST(test_cal_rejected_when_too_noisy);
  RUN_TEST(test_cal_too_few_samples);
  RUN_TEST(test_cal_plausibility_guards_stored_values);
  RUN_TEST(test_calibrated_tracker_catches_weak_press_378_missed);
  RUN_TEST(test_noisy_calibration_never_presses_on_its_own_noise);
  RUN_TEST(test_tracker_stats_count_presses_glitches_near_misses);
  RUN_TEST(test_hold_fires_after_5s_of_continuous_touch_from_the_press_edge);
  RUN_TEST(test_hold_release_resets_the_timer);
  RUN_TEST(test_hold_after_wake_measured_from_the_wake_press);
  RUN_TEST(test_hold_wake_tap_release_then_retouch_starts_fresh);
  RUN_TEST(test_hold_wake_release_between_short_presses_never_syncs);
  RUN_TEST(test_hold_needs_an_observed_edge);
  RUN_TEST(test_hold_restarts_after_a_sampling_gap);
  RUN_TEST(test_hold_cancel_needs_a_release);
  RUN_TEST(test_hold_with_tracker_wake_held_continuously);
  RUN_TEST(test_hold_with_tracker_wake_tap_released);
  RUN_TEST(test_3715_short_tap_40ms_registers);
  RUN_TEST(test_3715_light_tap_15pct_registers);
  RUN_TEST(test_3715_quick_double_taps_both_count);
  RUN_TEST(test_3715_noisy_baseline_never_presses_but_taps_do);
  RUN_TEST(test_3715_level_shift_7pct_is_not_a_press);
  RUN_TEST(test_3715_old_3pct_tracker_misses_taps_during_a_shift);
  RUN_TEST(test_3715_press_ending_on_a_shifted_level_releases_in_2s);
  RUN_TEST(test_3715_long_real_hold_is_not_cut_by_the_shallow_guard);
  RUN_TEST(test_3715_near_miss_counts_dips_past_half_the_press_drop);
  RUN_TEST(test_3715_baseline_rates_scale_with_the_sample_period);
  RUN_TEST(test_3715_cal_upgrade_raises_an_old_3pct_floor);
  RUN_TEST(test_3716_wake_quick_second_press_answered_like_later_presses);
  RUN_TEST(test_3716_old_315_setup_window_loses_or_merges_the_second_press);
  RUN_TEST(test_3716_light_hold_5s_awake_from_each_level_syncs_once);
  RUN_TEST(test_3716_firm_hold_5s_awake_from_each_level_syncs_once);
  RUN_TEST(test_3716_press_keeps_its_release_hysteresis);
  RUN_TEST(test_3716_hold_from_sleep_syncs_once_5s_after_the_wake_press);
  RUN_TEST(test_3716_hold_gap_ignored_when_no_samples_were_lost);
  RUN_TEST(test_3716_slow_drift_without_an_edge_never_syncs);
  RUN_TEST(test_3716_drift_press_is_not_sharp_but_a_finger_is);
  RUN_TEST(test_3716_release_before_5s_never_syncs);
  RUN_TEST(test_3723_hold_is_5s_from_the_edge_and_just_under_is_not_enough);
  RUN_TEST(test_3716_post_sync_level_shift_never_syncs_again);
  RUN_TEST(test_3716_quick_taps_after_a_wake_never_sync);
  RUN_TEST(test_3716_latency_summary);
  RUN_TEST(test_3717_stale_seeded_press_never_releases_but_untouched_run_does);
  RUN_TEST(test_3717_untouched_run_ignores_a_real_finger_and_no_calibration);
  RUN_TEST(test_3725_default_and_10pct_are_exactly_the_3723_threshold);
  RUN_TEST(test_3725_conversion_and_clamping);
  RUN_TEST(test_3725_migrated_level_keeps_the_3724_threshold);
  RUN_TEST(test_3725_bigger_drop_is_less_sensitive);
  RUN_TEST(test_3725_extremes_and_noise_floor);
  RUN_TEST(test_3725_awake_lamp_off_tap_uses_the_slider);
  RUN_TEST(test_3725_sensitivity_leaves_the_sleep_math_alone);
  RUN_TEST(test_3726_1103_wake_seed_no_longer_carries_the_wrong_baseline);
  RUN_TEST(test_3726_1103_locked_wake_press_is_reclassified_before_a_sync);
  RUN_TEST(test_3726_1103_knob_wake_wrong_base_gives_no_sync_and_taps_work_again);
  RUN_TEST(test_3726_1103_calibration_overrules_the_wrong_tracker);
  RUN_TEST(test_3726_calibration_far_above_the_last_good_one_needs_two_attempts);
  RUN_TEST(test_3726_rebase_now_is_checked_against_the_last_good_calibration);
  RUN_TEST(test_3726_state_step_phantom_press_and_sync_are_gone);
  RUN_TEST(test_3726_state_step_up_and_down_with_near_misses);
  RUN_TEST(test_3726_lamp_step_during_a_tap_no_blind_period);
  RUN_TEST(test_3726_gestures_taps_cycle_the_levels);
  RUN_TEST(test_3726_gestures_hold_5s_from_any_level_syncs_exactly_once);
  RUN_TEST(test_3726_gestures_release_before_5s_resets_and_never_syncs);
  RUN_TEST(test_3726_gestures_wake_first_press_and_hold_from_sleep);
  RUN_TEST(test_3726_gestures_drift_without_an_edge_never_syncs);
  RUN_TEST(test_3726_real_finger_is_never_reclassified);
  RUN_TEST(test_3726_step_learn_far_from_calibration_needs_confirmation);
  RUN_TEST(test_3727_default_line_numbers);
  RUN_TEST(test_3727_a_oled_on_single_finger_taps);
  RUN_TEST(test_3727_b_taps_after_a_touch_wake_screen_off);
  RUN_TEST(test_3727_b_wake_press_seeded_above_the_new_level_still_releases);
  RUN_TEST(test_3727_c_lamp_on_screen_off_single_finger_taps);
  RUN_TEST(test_3727_hold_with_the_screen_off_is_no_longer_cut_at_2s);
  RUN_TEST(test_3727_untouched_and_announced_steps_never_press);
  RUN_TEST(test_3727_phantom_regressions_from_3726);
  RUN_TEST(test_3727_gestures);
  RUN_TEST(test_3727_lamp_step_down_under_the_finger_releases);
  RUN_TEST(test_3727_state_change_during_a_landing_finger_is_deferred);
  RUN_TEST(test_3727_tap_landing_inside_a_relearn_window_counts);
  RUN_TEST(test_3727_attempt_log_entries);
  RUN_TEST(test_3728_wake_phantom_reproduced_on_3727);
  RUN_TEST(test_3728_wake_no_phantom_untouched_for_a_minute);
  RUN_TEST(test_3728_wake_then_tap_and_hold_after_arming);
  RUN_TEST(test_3728_wake_taps_during_setup_still_count);
  RUN_TEST(test_3728_hold_from_sleep_still_syncs_once);
  RUN_TEST(test_3728_press_before_arming_never_syncs);
  RUN_TEST(test_3728_cold_boot_drift_no_press_no_sync);
  RUN_TEST(test_3728_press_right_after_arming);
  RUN_TEST(test_3728_arm_timeout_and_far_level);
  RUN_TEST(test_3728_off_by_default);
  RUN_TEST(test_3728_regression_3727_a_b_c);
  RUN_TEST(test_3728_regression_3727_holds_and_phantoms);
  RUN_TEST(test_3728_regression_3727_gestures);
  RUN_TEST(test_3729_longer_wake_touch_steps_twice_on_3728);
  RUN_TEST(test_3729_wake_touch_is_exactly_one_step);
  RUN_TEST(test_3729_release_then_next_tap_steps_to_level_2);
  RUN_TEST(test_3729_short_wake_tap_then_nobody_touches);
  RUN_TEST(test_3729_taps_during_setup_after_a_short_wake_tap);
  RUN_TEST(test_3729_finger_back_on_after_a_short_wake_tap);
  RUN_TEST(test_3729_phantom_bringup_press_is_merged_not_synced);
  RUN_TEST(test_3729_short_tap_wake_from_the_logged_numbers);
  RUN_TEST(test_3729_margin_no_longer_ratchets_on_taps);
  RUN_TEST(test_3729_off_by_default);
  RUN_TEST(test_3729_regression_3728);
  RUN_TEST(test_3729_regression_3727);
  return UNITY_END();
}
