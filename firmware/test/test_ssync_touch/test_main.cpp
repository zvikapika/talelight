// FW 3.7.33: touch during a background (hourly silent) sync, replayed on the
// host through the REAL awake tracker (touch_logic.cpp) + the silent-sync gate
// and confirmation (silent_sync.cpp) + the sleep-arming check.
// pio test -e native -f test_ssync_touch
//
// Logged sequences (the private debug log, unit A, FW 3.7.31, 11-10):
//  - 21:58 hourly sync: ev=tpress n=1 a1_st=1 (PRESS, lamp off, OLED off)
//    base 1020, lowest 511, line 980, logged at uptime 7 s; ev=ssync
//    result=woke first=touch latch_ms=3351 touch_n=1 lamp_step=1, sync 12.7 s,
//    lease_cached=0 (full DHCP connect). Nobody touched it.
//  - 12:58 hourly sync: ev=tpress PRESS x5, lowest 840/527/536 (uptime 11)
//    and 703/561 (uptime 25), base 1021/1022, line 981/982; ev=ssync woke
//    first=touch latch_ms=9002 touch_n=5 lamp_step=1, sync 32.3 s with a
//    2.2 MB tale download (ev=dl 15.6 s).
//  - 22:58 hourly sync: ev=tpress PRESS x2 (lamp off, OLED off) lowest 714 /
//    520 vs base 1021/1020; ev=ssync woke first=touch latch_ms=14353
//    touch_n=2 lamp_step=1, sync 19.2 s, lease_cached=0. The light then stayed
//    awake 29 min, lamp lit, screen off (ev=sched 23:28:02, uptime 1778 s),
//    with NO touch attempt logged until a press with the OLED on (after the
//    encoder click) at 23:27:31.
//  - every timer wake: tracker seeded at ~1170 (ev=tarm old_base 1165-1172),
//    rail on +146..+154 (ev=tstepx rail_on_d), armed on a steady window at
//    base 1014-1018 (ev=tarm), ~0.8-1.1 s after app start.
//  - calibration in use: base 1021, press 919 (10 %), release 970, ptp 1,
//    sleep_drop 20 (ev=cal 11-10 11:39).
//  - sleeps: rail-off reference 1075-1087, wake line 968-981 (ev=wake
//    sleep_base/sleep_thr, ev=stats last_sleep_thr); real touch wakes read
//    first_raw 600-771.
// The logs give each phantom's base and LOWEST reading only, not its shape,
// so every phantom below is replayed in several shapes (a 30 ms spike, a
// 60 ms burst, a long noisy burst, a long flat dip, one next to a sync phase
// step). The long flat dip is indistinguishable from a finger sample by
// sample -- it is the quiet confirmation that removes it.
#include <unity.h>
#include "touch_logic.h"
#include "silent_sync.h"

void setUp() {}
void tearDown() {}

static const uint8_t SRC_LED = 4, SRC_WIFI_ON = 5, SRC_WIFI_OFF = 6, SRC_RAIL_ON = 7, SRC_NET = 8, SRC_SD = 9;
static const uint32_t CAL = 1021, SEED = 1170, PRE_RAIL = 868, SYNC_LEVEL = 1018;

static TouchCal cal1110() {
  TouchCal c{};
  c.baseline = CAL; c.pressPct = 10; c.releasePct = 5; c.pressCounts = 20; c.releaseCounts = 10; c.sleepCounts = 20;
  c.ptp = 1; c.noiseX10 = 5;
  return c;
}
// touch_sense.cpp kTiming on 3.7.29+ (constants.h TOUCH_*).
static TouchLogicConfig timing() {
  return TouchLogicConfig{0, 0, 0, 3, 4, 30000, 0, 10, 2000, 0, 80, 6, 150, 2000, 1, 15, 15, 20, 1,
                          250, 8, 2000, 1};
}
static TouchLogicConfig awakeCfg() { return touchAwakeConfig(cal1110(), timing(), 0, 40); }   // 4.0 % awake line
static SilentTouchGateCfg gateCfg() {
  SilentTouchGateCfg g;
  g.dropPct = 10; g.minDropCounts = 20; g.minMs = 80; g.stepGuardMs = 250; g.maxCrossings = 2;
  return g;
}

// A disturbance of the pad reading (counts subtracted from the untouched level).
struct Dip {
  uint32_t at = 0, dur = 0, depth = 0;
  int shape = 0;   // 0 flat, 1 noisy (depth * 0.2 .. 1.0, pseudo-random per sample)
};

// One background sync of the light, 10 ms samples through the driver's IIR
// (alpha 1/2), every firmware state change announced the way touch_sense.cpp
// does (hold-off 80 ms, 250 ms before arming).
struct SyncSim {
  TouchTracker t; SilentTouchGate g; SilentSyncInput in; SilentTouchConfirm cf;
  TouchLogicConfig cfg;
  uint32_t now = 0, smooth = 0, lastStep = 0, rng = 12345;
  bool railOn = false;
  Dip dips[8]; int nDips = 0;
  // finger: counts pressed in [fingerAt, fingerAt + fingerDur)
  uint32_t fingerAt[4] = {}, fingerDur[4] = {}, fingerDepth[4] = {}; int nFingers = 0;
  // 3.7.31/3.7.32 criterion (main.cpp silentMonitorTask + SilentSyncInput up to 3.7.32): a tracker press
  // edge with the tracker armed, or a press down and hold-eligible -> latched -> lamp step at the end.
  bool oldLatched = false; uint32_t oldLatchAt = 0; int oldPresses = 0;
  bool newLatched = false; uint32_t newLatchAt = 0;
  uint16_t quietQual = 0;

  void note(uint8_t src) {
    uint32_t hold = 80;
    if (!t.armed() && hold < 250) hold = 250;
    t.noteStateChange(now + hold, src, now ? now : 1);
    lastStep = now ? now : 1;
  }
  int32_t untouched() const { return railOn ? (int32_t)SYNC_LEVEL : (int32_t)PRE_RAIL; }
  uint32_t disturbance() {
    uint32_t d = 0;
    for (int i = 0; i < nDips; i++) {
      const Dip &p = dips[i];
      if (now >= p.at && now < p.at + p.dur) {
        uint32_t v = p.depth;
        if (p.shape == 1) { rng = rng * 1103515245u + 12345u; v = p.depth * (20 + (rng >> 16) % 81) / 100; }
        if (v > d) d = v;
      }
    }
    return d;
  }
  uint32_t finger() const {
    for (int i = 0; i < nFingers; i++) if (now >= fingerAt[i] && now < fingerAt[i] + fingerDur[i]) return fingerDepth[i];
    return 0;
  }
  void addDip(uint32_t at, uint32_t dur, uint32_t depth, int shape = 0) { Dip d; d.at = at; d.dur = dur; d.depth = depth; d.shape = shape; dips[nDips++] = d; }
  void addFinger(uint32_t at, uint32_t dur, uint32_t depth) { fingerAt[nFingers] = at; fingerDur[nFingers] = dur; fingerDepth[nFingers] = depth; nFingers++; }

  // One sample: tracker, gate, both latch rules. Returns gate qualifications.
  uint8_t sample() {
    now += 10;
    int32_t raw = untouched() - (int32_t)disturbance() - (int32_t)finger();
    if (raw < 0) raw = 0;
    smooth = (smooth + (uint32_t)raw) / 2;
    const bool was = t.down();
    const bool d = t.update(smooth, now);
    if (d && !was) oldPresses++;
    if (!oldLatched && t.armed() && ((d && !was) || (d && t.holdEligible()))) { oldLatched = true; oldLatchAt = now; }
    SilentTouchSample s;
    s.t = now; s.raw = smooth; s.armed = t.armed(); s.down = d; s.eligible = t.holdEligible();
    s.blanked = t.learning(); s.base = d ? t.prePress() : t.baseline();
    if (d && !s.base) s.base = t.baseline();
    s.lastStepMs = lastStep;
    TouchRebaseEvent e; while (t.takeEvent(e)) {}
    TouchAttempt a; while (t.takeAttempt(a)) {}
    return g.feed(s) ? 1 : 0;
  }
  void runTo(uint32_t until) {
    while (now < until) {
      SilentPoll p; p.touchQualified = sample(); p.touchArmed = t.armed(); p.touchDown = t.down();
      if (in.onPoll(p, now) && !newLatched) { newLatched = true; newLatchAt = now; }
    }
  }
  // Timer wake -> rail on -> arm -> Wi-Fi on -> sync phases (state changes at the given times).
  void begin() {
    cfg = awakeCfg();
    t.begin(cfg, SEED, false, 0); t.setReference(CAL); t.bootBegin();
    g.begin(gateCfg()); in.begin();
    smooth = PRE_RAIL; now = 0;
  }
  void bootAndConnect(uint32_t wifiAt = 1300) {
    runTo(150); railOn = true; note(SRC_RAIL_ON);
    runTo(160); t.armRequest(now + 80, now);
    runTo(wifiAt); note(SRC_WIFI_ON); note(SRC_NET);   // STA start + SPH_WIFI
  }
  // After the sync: Wi-Fi off, 150 ms settle, quiet window (touchSenseUpdate loop in main.cpp).
  SilentConfirmState quiet(uint32_t windowMs = 3000) {
    note(SRC_WIFI_OFF);
    runTo(now + 150);
    g.beginQuiet(now, now);
    cf.begin(now, windowMs);
    while (cf.state() == SCONF_PENDING) {
      uint8_t q = sample();
      quietQual = (uint16_t)(quietQual + q);
      cf.poll(now, q, false);
    }
    return cf.state();
  }
  SilentOutcome finish() {
    const bool confirmed = in.needsTouchConfirm() ? (quiet() == SCONF_TOUCH) : false;
    return in.finish(t.down(), false, confirmed);
  }
};

// ── the 11-10 21:58 phantom (base 1020, lowest 511, latch 3.35 s into the sync) ──
static void sync2158(SyncSim &s, uint32_t dur, int shape, uint32_t offsetFromStep = 900) {
  s.begin();
  s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET);            // STA connected (full DHCP)
  s.runTo(3700); s.note(SRC_NET);            // got IP
  const uint32_t at = 3700 + offsetFromStep; // ~ latch 3351 ms after the sync start (~1.3 s)
  s.addDip(at, dur, 1018 - 511, shape);
  s.runTo(5200); s.note(SRC_NET);            // SPH_CLOCK
  s.runTo(7000); s.note(SRC_NET);            // SPH_REPORT / MANIFEST
  s.runTo(12000); s.note(SRC_NET);           // commit, log upload
  s.runTo(14000);
}

void test_3733_2158_old_rule_latched_every_shape() {
  // What 3.7.31 did with each shape: the 4 % press edge after arming latched.
  const uint32_t durs[] = {30, 60, 400, 600};
  const int shapes[] = {0, 0, 1, 0};
  for (int i = 0; i < 4; i++) {
    SyncSim s; sync2158(s, durs[i], shapes[i]);
    TEST_ASSERT_TRUE_MESSAGE(s.t.armed(), "armed");
    TEST_ASSERT_TRUE_MESSAGE(s.oldLatched, "3.7.31 latched the phantom (lamp step at the end)");
  }
}

void test_3733_2158_short_spikes_never_qualify() {
  const uint32_t durs[] = {30, 60};
  for (int i = 0; i < 2; i++) {
    SyncSim s; sync2158(s, durs[i], 0);
    TEST_ASSERT_FALSE(s.newLatched);
    TEST_ASSERT_EQUAL_UINT16(0, s.g.qualified());
    TEST_ASSERT_TRUE(s.g.pressesSeen() >= 1);
    TEST_ASSERT_EQUAL_UINT16(1, s.g.rejected(STR_SHORT));
    SilentOutcome o = s.finish();
    TEST_ASSERT_FALSE(o.wake);
    TEST_ASSERT_FALSE(o.lampStep);
  }
}

void test_3733_2158_noisy_burst_never_lights_the_lamp() {
  // A 400 ms burst bouncing between 20 % and 100 % of the 507-count dip: the
  // driver's IIR keeps it mostly under the line, so it may qualify (blink,
  // abort) -- the quiet confirmation still finds nothing.
  SyncSim s; sync2158(s, 400, 1);
  SilentOutcome o = s.finish();
  TEST_ASSERT_EQUAL_UINT16(0, s.quietQual);
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_FALSE(o.lampStep);
}

void test_3733_2158_long_flat_phantom_is_not_confirmed_no_lamp() {
  // Sample by sample a 600 ms flat dip looks like a finger: it qualifies and
  // the blink starts (the sync is aborted) -- but nothing presses in the
  // quiet state, so: no wake, no lamp.
  SyncSim s; sync2158(s, 600, 0);
  TEST_ASSERT_TRUE(s.newLatched);
  TEST_ASSERT_TRUE(s.in.needsTouchConfirm());
  SilentOutcome o = s.finish();
  TEST_ASSERT_EQUAL_UINT8(SCONF_TIMEOUT, s.cf.state());
  TEST_ASSERT_EQUAL_UINT16(0, s.quietQual);
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_TRUE(o.touchPhantom);
}

void test_3733_dip_next_to_a_phase_step_is_a_state_change() {
  // The same 600 ms dip starting 100 ms after a sync phase step: tainted.
  SyncSim s; sync2158(s, 600, 0, 100);
  TEST_ASSERT_FALSE(s.newLatched);
  TEST_ASSERT_EQUAL_UINT16(1, s.g.rejected(STR_STEP));
}

// ── the 11-10 12:58 phantoms: five "presses" during a 2.2 MB download ──
void test_3733_1258_five_phantoms_no_lamp() {
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET); s.runTo(3100); s.note(SRC_NET);
  s.runTo(5000); s.note(SRC_NET); s.runTo(6500); s.note(SRC_SD);   // download starts (SD bursts)
  const uint32_t lows[] = {840, 527, 536, 703, 561};
  const uint32_t at[] = {9000, 9700, 10400, 22000, 23500};
  const uint32_t dur[] = {40, 60, 30, 400, 600};
  const int shape[] = {0, 0, 0, 1, 0};
  for (int i = 0; i < 5; i++) s.addDip(at[i], dur[i], SYNC_LEVEL - lows[i], shape[i]);
  s.runTo(22000 - 2000); s.runTo(24500 + 1000);
  s.note(SRC_SD); s.runTo(29000); s.note(SRC_NET); s.runTo(32000);
  TEST_ASSERT_TRUE(s.oldLatched);              // 3.7.31: latched at the first one
  TEST_ASSERT_TRUE(s.oldPresses >= 4);
  SilentOutcome o = s.finish();
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_TRUE(s.g.rejected(STR_SHORT) >= 3);
}

// ── a real hand during the sync still works ──
void test_3733_real_tap_then_tap_in_the_quiet_window_steps_the_lamp() {
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET);
  s.addFinger(4000, 250, 250);       // a firm single finger, 250 ms (awake depths 117-494 logged)
  s.runTo(6000);
  TEST_ASSERT_TRUE(s.newLatched);
  // ... the user sees the blink and taps again, 1 s into the quiet window
  // (6000 + 150 ms settle -> window opens at 6160).
  s.addFinger(7200, 200, 250);
  SilentOutcome o = s.finish();
  TEST_ASSERT_EQUAL_UINT8(SCONF_TOUCH, s.cf.state());
  TEST_ASSERT_TRUE(o.wake);
  TEST_ASSERT_TRUE(o.lampStep);
}

void test_3733_finger_held_across_the_end_of_the_sync_is_confirmed() {
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET);
  s.addFinger(5000, 3000, 300);
  s.runTo(6000);                     // the abort stopped the sync ~1 s after the touch
  TEST_ASSERT_TRUE(s.newLatched);
  SilentOutcome o = s.finish();
  TEST_ASSERT_EQUAL_UINT8(SCONF_TOUCH, s.cf.state());
  TEST_ASSERT_TRUE(o.lampStep);
  TEST_ASSERT_TRUE(s.cf.elapsedMs() <= 200);   // re-qualified right at the quiet start
}

void test_3733_single_quick_tap_alone_is_not_enough() {
  // The price of the confirmation: one tap during the sync gets the blink,
  // not the lamp; the light sleeps and the next tap wakes it from deep sleep.
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET);
  s.addFinger(4000, 200, 250);
  s.runTo(6000);
  TEST_ASSERT_TRUE(s.newLatched);
  SilentOutcome o = s.finish();
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_TRUE(o.touchPhantom);
}

void test_3733_light_touch_below_the_calibrated_line_does_not_latch() {
  // 60 counts = 5.9 %: an awake tap (4 % line), not a silent-sync interaction.
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2600); s.note(SRC_NET);
  s.addFinger(4000, 300, 60);
  s.runTo(6000);
  TEST_ASSERT_TRUE(s.oldLatched);
  TEST_ASSERT_FALSE(s.newLatched);
  TEST_ASSERT_EQUAL_UINT16(1, s.g.rejected(STR_SHALLOW));
}

void test_3733_press_before_arming_never_counts() {
  SyncSim s; s.begin();
  s.addFinger(200, 400, 300);        // during the boot phase
  s.bootAndConnect(1300);
  s.runTo(3000);
  TEST_ASSERT_FALSE(s.newLatched);
}

void test_3733_trace_records_the_first_press() {
  SyncSim s; sync2158(s, 60, 0);
  TEST_ASSERT_EQUAL_UINT8(SilentTouchGate::kTrace, s.g.traceN());
  TEST_ASSERT_EQUAL_UINT8(2 + STR_SHORT, s.g.traceResult());
  TEST_ASSERT_UINT32_WITHIN(3, 1018, s.g.traceBase());   // the sync-state level the tracker armed on
  TEST_ASSERT_EQUAL_UINT32(touchThresholdBelow(s.g.traceBase(), 10, 20), s.g.traceLine());   // the calibrated 10 % line
  TEST_ASSERT_TRUE(s.g.trace()[0] >= 1010);          // before the edge
  TEST_ASSERT_TRUE(s.g.minRaw() < 700);
}

// ── sleep arming after a silent sync (touch wake must work afterwards) ──
void test_3733_pad_held_at_sleep_still_arms_touch_wake() {
  // A phantom press the tracker still holds at sleep entry made the 10 s
  // release wait run out: up to 3.7.32 that sleep had NO touch wake (only the
  // knob). Now the sleep-state window (rail off) is checked against the
  // previous sleep's reference and armed with the normal line.
  const uint32_t prevBase = 1082;
  TouchSleepArmCheck c = touchSleepArmCheck(1085, 1084, 1087, 1, true, true, prevBase, 10, 20, 4);
  TEST_ASSERT_TRUE(c.steady);
  TEST_ASSERT_FALSE(c.looksTouched);
  TEST_ASSERT_TRUE(c.accept);
  const uint32_t thr = touchSleepWakeLine(1085, 10, 20);
  TEST_ASSERT_EQUAL_UINT32(977, thr);                // = the logged 19:13 sleep (base 1085, thr 977)
  // The logged real touch wakes read 600 / 748 / 771 first: all below it, confirmed.
  const uint32_t firsts[] = {600, 748, 771};
  for (int i = 0; i < 3; i++) {
    TouchWakeConfirm w; w.begin(thr, 2);
    w.feed(firsts[i]);
    TEST_ASSERT_TRUE(w.feed(firsts[i] + 10));
  }
}

void test_3733_sleep_window_with_a_finger_is_not_taken_as_the_reference() {
  // Pad held because a finger really is on it: the rail-off window is below
  // the previous sleep's press line -> not accepted (the caller resamples).
  TouchSleepArmCheck c = touchSleepArmCheck(800, 795, 806, 1, true, true, 1082, 10, 20, 4);
  TEST_ASSERT_TRUE(c.looksTouched);
  TEST_ASSERT_FALSE(c.accept);
  TEST_ASSERT_EQUAL_UINT32(974, c.prevLine);
  // A released pad after a normal wake (tracker vouched): no comparison, as before.
  TouchSleepArmCheck n = touchSleepArmCheck(1060, 1058, 1062, 1, true, false, 1082, 10, 20, 4);
  TEST_ASSERT_TRUE(n.accept);
  TEST_ASSERT_FALSE(n.looksTouched);
}

void test_3733_unsteady_window_is_not_accepted() {
  TouchSleepArmCheck c = touchSleepArmCheck(1080, 1020, 1120, 1, false, false, 1082, 10, 20, 4);
  TEST_ASSERT_FALSE(c.steady);
  TEST_ASSERT_FALSE(c.accept);
}

void test_3733_whole_hour_cycle_sync_phantom_sleep_then_tap_wakes() {
  // 21:58 replay end to end: phantom during the sync -> no lamp -> sleep armed
  // from the rail-off window -> a tap an hour later crosses the armed line.
  SyncSim s; sync2158(s, 600, 0);
  SilentOutcome o = s.finish();
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_FALSE(o.lampStep);
  const bool padHeld = s.t.down();     // whatever the tracker holds now
  TouchSleepArmCheck c = touchSleepArmCheck(1086, 1085, 1088, 1, true, padHeld, 1082, 10, 20, 4);
  TEST_ASSERT_TRUE(c.accept);
  const uint32_t thr = touchSleepWakeLine(1086, 10, 20);
  TouchWakeConfirm w; w.begin(thr, 2);
  w.feed(748);
  TEST_ASSERT_TRUE(w.feed(760));
  TEST_ASSERT_EQUAL_UINT8(TWAKE_CONFIRMED, touchClassifyWake(true, 748, 1086, thr, true, 10, 3));
}

// ── the 11-10 22:58 phantoms: two near the end of a 19.2 s sync (full DHCP) ──
void test_3733_2258_two_phantoms_near_the_end_no_lamp() {
  SyncSim s; s.begin(); s.bootAndConnect(1300);
  s.runTo(2700); s.note(SRC_NET); s.runTo(3900); s.note(SRC_NET);   // connected, got IP (no cached lease)
  s.runTo(5500); s.note(SRC_NET); s.runTo(8000); s.note(SRC_NET);   // clock, manifest
  s.addDip(15300, 50, SYNC_LEVEL - 714);            // ~14.35 s after the sync start (~1.3 s)
  s.addDip(16100, 300, SYNC_LEVEL - 520);           // a long flat one
  s.runTo(17500); s.note(SRC_NET); s.runTo(20500);  // log upload, end
  TEST_ASSERT_TRUE(s.oldLatched);
  TEST_ASSERT_EQUAL_UINT32(15300, s.oldLatchAt - (s.oldLatchAt % 100));   // 3.7.31 latched at the first dip
  SilentOutcome o = s.finish();
  TEST_ASSERT_FALSE(o.wake);       // 3.7.31: woke, lamp level 1, then 29 min awake
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_EQUAL_UINT16(0, s.quietQual);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_3733_2258_two_phantoms_near_the_end_no_lamp);
  RUN_TEST(test_3733_2158_old_rule_latched_every_shape);
  RUN_TEST(test_3733_2158_short_spikes_never_qualify);
  RUN_TEST(test_3733_2158_noisy_burst_never_lights_the_lamp);
  RUN_TEST(test_3733_2158_long_flat_phantom_is_not_confirmed_no_lamp);
  RUN_TEST(test_3733_dip_next_to_a_phase_step_is_a_state_change);
  RUN_TEST(test_3733_1258_five_phantoms_no_lamp);
  RUN_TEST(test_3733_real_tap_then_tap_in_the_quiet_window_steps_the_lamp);
  RUN_TEST(test_3733_finger_held_across_the_end_of_the_sync_is_confirmed);
  RUN_TEST(test_3733_single_quick_tap_alone_is_not_enough);
  RUN_TEST(test_3733_light_touch_below_the_calibrated_line_does_not_latch);
  RUN_TEST(test_3733_press_before_arming_never_counts);
  RUN_TEST(test_3733_trace_records_the_first_press);
  RUN_TEST(test_3733_pad_held_at_sleep_still_arms_touch_wake);
  RUN_TEST(test_3733_sleep_window_with_a_finger_is_not_taken_as_the_reference);
  RUN_TEST(test_3733_unsteady_window_is_not_accepted);
  RUN_TEST(test_3733_whole_hour_cycle_sync_phantom_sleep_then_tap_wakes);
  return UNITY_END();
}
