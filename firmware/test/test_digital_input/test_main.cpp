// FW 3.7.34: the DIGITAL touch input (GPIO34: TTP223 module / microswitch).
// pio test -e native -f test_digital_input
//
// What is replayed here, on the host, through the REAL firmware logic:
//  - the software debounce (digital_input.cpp DigitalDebouncer);
//  - the gestures exactly as main.cpp handleTouch() drives them: a 2 ms
//    sampler into the debouncer, a 10 ms loop pass that drains the edges
//    (TouchEdges semantics), lamp step per press edge, TouchHoldTimer
//    (touch_logic.cpp, 5 s / 600 ms gap) for hold-to-sync, touchNeedRelease;
//  - the silent-sync input latch (silent_sync.cpp SilentSyncInput) fed the
//    way the monitor task feeds it in digital mode;
//  - the boot classification + deep-sleep wake plan in BOTH modes, and the
//    held-at-sleep sequence that must not become a wake loop;
//  - the config round trip server deviceState -> firmware parse -> SD file
//    -> boot parse (+ NVS copy), from the SAME fixture the functions test
//    (firebase/functions/test/touch_input.test.js) checks the server against.
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "digital_input.h"
#include "constants.h"   // 3.7.57: DIN_RELEASE_WAKE_MAX
#include "touch_logic.h"
#include "silent_sync.h"
#include "device_config.h"
#include "catalog_json.h"

void setUp() {}
void tearDown() {}

static const uint32_t HOLD_MS = 5000, GAP_MS = 600, SAMPLE_MS = 2, LOOP_MS = 10;

// ── debounce ───────────────────────────────────────────────────────────────
static void test_debounce_active_high_and_low() {
  DigitalDebouncer d;
  d.begin(true, 30, false, 0);
  TEST_ASSERT_EQUAL(0, d.update(true, 0));
  TEST_ASSERT_EQUAL(0, d.update(true, 29));
  TEST_ASSERT_EQUAL(1, d.update(true, 30));           // press edge after 30 ms continuous
  TEST_ASSERT_TRUE(d.pressed());
  TEST_ASSERT_EQUAL(0, d.update(false, 40));
  TEST_ASSERT_EQUAL(0, d.update(true, 50));           // back before 30 ms: wait restarts
  TEST_ASSERT_EQUAL(0, d.update(false, 60));
  TEST_ASSERT_EQUAL(0, d.update(false, 89));
  TEST_ASSERT_EQUAL(-1, d.update(false, 90));         // 30 ms continuous from 60
  TEST_ASSERT_FALSE(d.pressed());
  // active LOW (switch to GND with a pull-up)
  d.begin(false, 30, false, 1000);
  TEST_ASSERT_EQUAL(0, d.update(true, 1000));         // HIGH = released
  TEST_ASSERT_EQUAL(0, d.update(false, 1010));
  TEST_ASSERT_EQUAL(1, d.update(false, 1040));
  TEST_ASSERT_TRUE(d.pressed());
  // seeded pressed (wake press): no press edge for it
  d.begin(true, 30, true, 0);
  for (uint32_t t = 0; t < 200; t += 2) TEST_ASSERT_EQUAL(0, d.update(true, t));
  TEST_ASSERT_EQUAL(-1, [&]() { int8_t e = 0; for (uint32_t t = 200; t <= 240 && !e; t += 2) e = d.update(false, t); return (int)e; }());
}

// ── gesture harness (main.cpp handleTouch() in digital mode) ────────────────
struct Light {
  DigitalDebouncer deb;
  TouchHoldTimer hold;
  uint8_t presses = 0, releases = 0;
  bool needRelease = false, wakeHold = false;
  int lampSteps = 0, syncs = 0;
  uint32_t lastLoop = 0, lastSample = 0;
  void boot(bool activeHigh, uint16_t db, DinBoot cls, uint32_t now) {
    const bool startPressed = cls == DIN_BOOT_WAKE_HELD || cls == DIN_BOOT_HELD;
    deb.begin(activeHigh, db, startPressed, now);
    hold.begin(HOLD_MS, GAP_MS);
    if (cls == DIN_BOOT_WAKE_HELD || cls == DIN_BOOT_WAKE_TAP) {
      lampSteps++;                                   // setup(): the wake's lamp step
      wakeHold = cls == DIN_BOOT_WAKE_HELD;
      if (wakeHold) hold.wakePress(now);             // tinWakeConfirmMs()
    }
    if (cls == DIN_BOOT_HELD) needRelease = true;
    lastLoop = lastSample = now;
  }
  void sample(bool raw, uint32_t now) {
    const int8_t e = deb.update(raw, now);
    if (e > 0) presses++;
    if (e < 0) releases++;
  }
  void loopPass(uint32_t now) {                      // handleTouch()
    // TouchEdges (touch_sense.h, Arduino-only) as tinUpdate() fills it
    struct { uint8_t presses, releases; bool continuous; } e{presses, releases, true};
    presses = releases = 0;
    const bool isDown = deb.pressed();
    if (needRelease) {
      if (e.releases || !isDown) { needRelease = false; hold.update(false, now); }
      else { hold.cancel(); return; }
    }
    if (wakeHold) wakeHold = false;
    lampSteps += e.presses;
    if (e.releases && isDown) hold.update(false, now);
    if (hold.update(isDown /* tinHoldEligible() */, now, e.continuous)) syncs++;
  }
  // Drive a raw waveform: level(t) for [t0, t1).
  template <class F> void run(uint32_t t0, uint32_t t1, F level) {
    for (uint32_t t = t0; t < t1; t += SAMPLE_MS) {
      sample(level(t), t);
      if (t - lastLoop >= LOOP_MS) { loopPass(t); lastLoop = t; }
    }
  }
};

static void test_gesture_taps_step_the_lamp_once_each() {
  Light L; L.boot(true, 30, DIN_BOOT_IDLE, 0);
  L.run(0, 5000, [](uint32_t t) {
    // 4 taps of 150 ms, 600 ms apart (TTP223 output: clean edges)
    for (int i = 0; i < 4; i++) { uint32_t s = 500 + i * 750; if (t >= s && t < s + 150) return true; }
    return false;
  });
  TEST_ASSERT_EQUAL(4, L.lampSteps);
  TEST_ASSERT_EQUAL(0, L.syncs);
}

static void test_gesture_bouncy_microswitch_is_one_press() {
  Light L; L.boot(false, 30, DIN_BOOT_IDLE, 0);   // active LOW
  L.run(0, 3000, [](uint32_t t) {
    // press at 1000 with 8 ms of contact bounce, release at 1300 with 6 ms bounce
    if (t < 1000) return true;
    if (t < 1008) return (t / 2) % 2 == 0;
    if (t < 1300) return false;
    if (t < 1306) return (t / 2) % 2 == 1;
    return true;
  });
  TEST_ASSERT_EQUAL(1, L.lampSteps);
  TEST_ASSERT_EQUAL(0, L.syncs);
}

static void test_gesture_spike_shorter_than_debounce_is_ignored() {
  Light L; L.boot(true, 30, DIN_BOOT_IDLE, 0);
  L.run(0, 2000, [](uint32_t t) { return (t >= 500 && t < 520) || (t >= 900 && t < 928); });
  TEST_ASSERT_EQUAL(0, L.lampSteps);
}

static void test_gesture_hold_5s_syncs_exactly_once_and_release_resets() {
  Light L; L.boot(true, 30, DIN_BOOT_IDLE, 0);
  // hold 12 s continuous: one lamp step (the press), exactly ONE sync
  L.run(0, 14000, [](uint32_t t) { return t >= 1000 && t < 13000; });
  TEST_ASSERT_EQUAL(1, L.lampSteps);
  TEST_ASSERT_EQUAL(1, L.syncs);
  // 4.9 s, release, 4.9 s again: no sync (release resets the hold)
  Light M; M.boot(true, 30, DIN_BOOT_IDLE, 0);
  M.run(0, 12000, [](uint32_t t) { return (t >= 1000 && t < 5900) || (t >= 6200 && t < 11100); });
  TEST_ASSERT_EQUAL(2, M.lampSteps);
  TEST_ASSERT_EQUAL(0, M.syncs);
  // a second full hold after a release syncs again (one each)
  Light N; N.boot(true, 30, DIN_BOOT_IDLE, 0);
  N.run(0, 16000, [](uint32_t t) { return (t >= 1000 && t < 6500) || (t >= 8000 && t < 14000); });
  TEST_ASSERT_EQUAL(2, N.syncs);
}

static void test_gesture_hold_from_every_lamp_level() {
  // The hold doesn't care about the lamp state: the same 5 s from any level
  // (main.cpp runHoldSync() restores the pre-press level afterwards).
  for (int startSteps = 0; startSteps < 4; startSteps++) {
    Light L; L.boot(true, 30, DIN_BOOT_IDLE, 0);
    uint32_t t0 = 0;
    for (int i = 0; i < startSteps; i++) {
      const uint32_t s = t0 + 200;
      L.run(t0, t0 + 600, [s](uint32_t t) { return t >= s && t < s + 150; });
      t0 += 600;
    }
    TEST_ASSERT_EQUAL(startSteps, L.lampSteps);
    L.run(t0, t0 + 7000, [t0](uint32_t t) { return t >= t0 + 100 && t < t0 + 6000; });
    TEST_ASSERT_EQUAL(1, L.syncs);
  }
}

static void test_gesture_from_sleep_wake_press_and_tap() {
  // ext0 wake, still held: the wake's lamp step, no second step for the same
  // press, the hold counts from the wake -> sync 5 s after it.
  Light L; L.boot(true, 30, DIN_BOOT_WAKE_HELD, 50);
  L.run(52, 4900, [](uint32_t) { return true; });
  TEST_ASSERT_EQUAL(0, L.syncs);
  L.run(4900, 5200, [](uint32_t) { return true; });
  TEST_ASSERT_EQUAL(1, L.syncs);
  TEST_ASSERT_EQUAL(1, L.lampSteps);
  L.run(5200, 6000, [](uint32_t t) { return t < 5400; });
  TEST_ASSERT_EQUAL(1, L.syncs);
  // the FIRST press after the wake is a new, normal step
  L.run(6000, 7000, [](uint32_t t) { return t >= 6300 && t < 6450; });
  TEST_ASSERT_EQUAL(2, L.lampSteps);
  // short tap that was already released at boot: one step, nothing held
  Light T; T.boot(true, 30, DIN_BOOT_WAKE_TAP, 50);
  T.run(52, 7000, [](uint32_t) { return false; });
  TEST_ASSERT_EQUAL(1, T.lampSteps);
  TEST_ASSERT_EQUAL(0, T.syncs);
}

static void test_gesture_held_at_boot_needs_release() {
  // Non-input wake (knob / timer / power-on) with the input already held
  // (e.g. a toggle-mode TTP223 latched on): ignored until released once.
  Light L; L.boot(true, 30, DIN_BOOT_HELD, 0);
  L.run(0, 8000, [](uint32_t t) { return t < 7000; });
  TEST_ASSERT_EQUAL(0, L.lampSteps);
  TEST_ASSERT_EQUAL(0, L.syncs);
  L.run(8000, 9000, [](uint32_t t) { return t >= 8200 && t < 8400; });
  TEST_ASSERT_EQUAL(1, L.lampSteps);
}

// ── silent sync (3.7.31/3.7.32 abort-on-interaction) in digital mode ────────
static void test_silent_sync_press_latches_and_wakes() {
  DigitalDebouncer d; d.begin(true, 30, false, 0);
  SilentSyncInput in; in.begin();
  uint8_t qualified = 0;
  bool latched = false;
  uint32_t latchAt = 0;
  for (uint32_t t = 0; t < 4000; t += SAMPLE_MS) {
    const bool raw = t >= 1500 && t < 1700;
    if (d.update(raw, t) > 0) qualified++;
    if (t % LOOP_MS == 0) {                           // silentMonitorTask, TOUCH_SAMPLE_MS
      SilentPoll p; p.touchArmed = true /* tinArmed() */; p.touchQualified = qualified; p.touchDown = d.pressed();
      qualified = 0;
      if (in.onPoll(p, t)) { latched = true; latchAt = t; }
    }
  }
  TEST_ASSERT_TRUE(latched);
  TEST_ASSERT_TRUE(latchAt >= 1530 && latchAt <= 1545);   // within one debounce + one poll
  TEST_ASSERT_TRUE(in.needsTouchConfirm());
  // digital mode: confirmed without the quiet window (main.cpp)
  SilentOutcome o = in.finish(false, false, true);
  TEST_ASSERT_TRUE(o.wake && o.lampStep && !o.touchPhantom && !o.needRelease);
  TEST_ASSERT_EQUAL(1, in.touchCount());
}

static void test_silent_sync_input_held_since_boot_does_not_latch() {
  DigitalDebouncer d; d.begin(true, 30, true /* DIN_BOOT_HELD */, 0);
  SilentSyncInput in; in.begin();
  for (uint32_t t = 0; t < 4000; t += LOOP_MS) {
    SilentPoll p; p.touchArmed = true; p.touchQualified = d.update(true, t) > 0 ? 1 : 0; p.touchDown = d.pressed();
    TEST_ASSERT_FALSE(in.onPoll(p, t));
  }
  SilentOutcome o = in.finish(true, false, false);
  TEST_ASSERT_FALSE(o.wake);
}

// ── boot classification + sleep wake, both modes ──────────────────────────
static void test_boot_classification() {
  TEST_ASSERT_EQUAL(DIN_BOOT_IDLE, dinClassifyBoot(false, false));
  TEST_ASSERT_EQUAL(DIN_BOOT_HELD, dinClassifyBoot(false, true));
  TEST_ASSERT_EQUAL(DIN_BOOT_WAKE_HELD, dinClassifyBoot(true, true));
  TEST_ASSERT_EQUAL(DIN_BOOT_WAKE_TAP, dinClassifyBoot(true, false));
}

static void test_sleep_wake_plan_both_modes() {
  TouchInputCfg cap;   // default = capacitive
  TinWakePlan p = tinPlanSleepWake(cap, false);
  TEST_ASSERT_TRUE(p.touchPad); TEST_ASSERT_FALSE(p.ext0);
  p = tinPlanSleepWake(cap, true);                     // held pad: still touch wake (3.7.33 rule)
  TEST_ASSERT_TRUE(p.touchPad); TEST_ASSERT_FALSE(p.ext0); TEST_ASSERT_FALSE(p.ext0Skipped);

  TouchInputCfg hi; hi.mode = TIN_DIGITAL; hi.activeHigh = true;
  p = tinPlanSleepWake(hi, false);
  TEST_ASSERT_FALSE(p.touchPad); TEST_ASSERT_TRUE(p.ext0);
  TEST_ASSERT_EQUAL(1, p.ext0Level); TEST_ASSERT_FALSE(p.ext0Skipped);
  TEST_ASSERT_EQUAL(DIN_ARM_PRESS, p.arm);
  p = tinPlanSleepWake(hi, true);                      // reads pressed -> 3.7.57: wake on the RELEASE (LOW)
  TEST_ASSERT_FALSE(p.touchPad); TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level);
  TEST_ASSERT_FALSE(p.ext0Skipped); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
  TEST_ASSERT_EQUAL_STRING("press", dinArmName(DIN_ARM_PRESS));
  TEST_ASSERT_EQUAL_STRING("release", dinArmName(DIN_ARM_RELEASE));
  TEST_ASSERT_EQUAL_STRING("none", dinArmName(DIN_ARM_NONE));

  TouchInputCfg dflt; dflt.mode = TIN_DIGITAL;         // 3.7.36 default level = HIGH (3.7.35: LOW)
  TEST_ASSERT_TRUE(dflt.activeHigh);
  TouchInputCfg lo; lo.mode = TIN_DIGITAL; lo.activeHigh = false;
  p = tinPlanSleepWake(lo, false);
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level); TEST_ASSERT_FALSE(p.ext0Skipped);
  p = tinPlanSleepWake(lo, true);                      // active LOW, held: wake on the release (HIGH)
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(1, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
}

// A level-triggered ext0 wake armed at the level the pin is AT fires at once.
static bool ext0FiresImmediately(const TinWakePlan &p, bool pinLevel) {
  return p.ext0 && p.ext0Level == (pinLevel ? 1 : 0);
}

// GPIO34 has no internal pull. Pull resistor by board: v3 R9 10k pull-up to the
// always-on 3.3 V (fitted or removed); v4.2 SW34 UP / DN / open. The level the
// line sits at, by wiring (P_NONE + an undriven line = floating: either level):
enum Pull { P_UP, P_DOWN, P_NONE };
enum Wiring { W_SWITCH_HELD, W_SWITCH_OPEN, W_TTP_ALWAYS_ON, W_TTP_ON_VCC_SW };
static bool lineLevel(Wiring w, Pull pull, bool moduleActiveHigh, bool railOn, bool touching, bool floatLevel) {
  const bool undriven = pull == P_UP ? true : pull == P_DOWN ? false : floatLevel;
  switch (w) {
    case W_SWITCH_HELD: return false;                  // NO -> GND
    case W_SWITCH_OPEN: return undriven;
    case W_TTP_ALWAYS_ON: return touching == moduleActiveHigh;   // push-pull output
    case W_TTP_ON_VCC_SW: return railOn ? (touching == moduleActiveHigh) : undriven;   // unpowered in sleep
  }
  return true;
}

// The sleep-entry check reads the line after railOff(): activeSeen = line == active level.
static TinWakePlan sleepEntry(const TouchInputCfg &c, bool lineAfterRailOff) {
  return tinPlanSleepWake(c, lineAfterRailOff == c.activeHigh);
}

static void test_held_or_stuck_at_sleep_is_never_a_wake_loop() {
  for (int ah = 0; ah <= 1; ah++) {
    TouchInputCfg c; c.mode = TIN_DIGITAL; c.activeHigh = ah == 1;
    for (int w = W_SWITCH_HELD; w <= W_TTP_ON_VCC_SW; w++)
      for (int pl = P_UP; pl <= P_NONE; pl++)
        for (int fl = 0; fl <= 1; fl++)
          for (int touching = 0; touching <= 1; touching++) {
            const bool lvl = lineLevel((Wiring)w, (Pull)pl, c.activeHigh, false, touching == 1, fl == 1);
            const TinWakePlan p = sleepEntry(c, lvl);
            // the invariant: whatever the wiring, never arm a wake at the level the line is at
            TEST_ASSERT_FALSE(ext0FiresImmediately(p, lvl));
            TEST_ASSERT_TRUE(p.ext0 != p.ext0Skipped);
          }
  }
  // 3.7.35's reported case: active HIGH + TTP223 powered from VCC_SW on a v3
  // board with R9 fitted -> in sleep the module is off, R9 pulls HIGH =
  // "pressed" -> 3.7.57: only the release (LOW) is armed, which that line
  // never reaches: no input wake, no loop (3.7.35-3.7.56: nothing armed)
  TouchInputCfg hi; hi.mode = TIN_DIGITAL;             // default = HIGH
  const bool r9 = lineLevel(W_TTP_ON_VCC_SW, P_UP, true, false, false, false);
  TinWakePlan p = sleepEntry(hi, r9);
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
  TEST_ASSERT_FALSE(ext0FiresImmediately(p, lineLevel(W_TTP_ON_VCC_SW, P_UP, true, false, true, false)));
  // a finger still on an always-on TTP223 at sleep entry: wake on the release
  p = sleepEntry(hi, lineLevel(W_TTP_ALWAYS_ON, P_NONE, true, false, true, false));
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
  TEST_ASSERT_TRUE(ext0FiresImmediately(p, lineLevel(W_TTP_ALWAYS_ON, P_NONE, true, false, false, false)));
  // a microswitch still held at sleep entry (active LOW): wake on its release (HIGH)
  TouchInputCfg lo; lo.mode = TIN_DIGITAL; lo.activeHigh = false;
  p = sleepEntry(lo, lineLevel(W_SWITCH_HELD, P_UP, false, false, false, false));
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(1, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
}

static void test_recommended_wiring_wakes_from_sleep() {
  // 3.7.36 default: TTP223 AS-IS (active HIGH, push-pull), VCC from the
  // always-on 3.3 V, no pull-up (v3 R9 removed / v4.2 SW34 DN or open):
  // idle LOW -> armed HIGH; a touch wakes
  TouchInputCfg hi; hi.mode = TIN_DIGITAL;
  TEST_ASSERT_TRUE(hi.activeHigh);
  for (int pl = P_DOWN; pl <= P_NONE; pl++) {
    TinWakePlan p = sleepEntry(hi, lineLevel(W_TTP_ALWAYS_ON, (Pull)pl, true, false, false, false));
    TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(1, p.ext0Level);
    TEST_ASSERT_TRUE(ext0FiresImmediately(p, lineLevel(W_TTP_ALWAYS_ON, (Pull)pl, true, false, true, false)));
  }
  // and that wake is a normal input wake
  TEST_ASSERT_EQUAL(DIN_BOOT_WAKE_HELD, dinClassifyBoot(true, true));
  // microswitch COM->GND, NO->GPIO34 + pull-up (v3 R9 fitted / v4.2 SW34 UP),
  // active LOW: open at sleep -> armed LOW; pressing it wakes
  TouchInputCfg lo; lo.mode = TIN_DIGITAL; lo.activeHigh = false;
  TinWakePlan p = sleepEntry(lo, lineLevel(W_SWITCH_OPEN, P_UP, false, false, false, false));
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level);
  TEST_ASSERT_TRUE(ext0FiresImmediately(p, lineLevel(W_SWITCH_HELD, P_UP, false, false, false, false)));
  // TTP223 active HIGH on VCC_SW with a pull-DOWN: armed, but the unpowered
  // module can't drive it -> no touch wake from sleep (knob only), no loop
  p = sleepEntry(hi, lineLevel(W_TTP_ON_VCC_SW, P_DOWN, true, false, false, false));
  TEST_ASSERT_TRUE(p.ext0);
  TEST_ASSERT_FALSE(ext0FiresImmediately(p, lineLevel(W_TTP_ON_VCC_SW, P_DOWN, true, false, true, false)));
}

// ── config ─────────────────────────────────────────────────────────────────
static void test_cfg_helpers_and_nvs_pack() {
  TEST_ASSERT_EQUAL_UINT16(30, dinClampDebounce(0));
  TEST_ASSERT_EQUAL_UINT16(30, dinClampDebounce(-4));
  TEST_ASSERT_EQUAL_UINT16(5, dinClampDebounce(1));
  TEST_ASSERT_EQUAL_UINT16(200, dinClampDebounce(5000));
  TouchInputCfg out;
  TEST_ASSERT_FALSE(tinCfgUnpack(0, &out));            // key missing -> defaults
  for (int m = 0; m <= 1; m++)
    for (int h = 0; h <= 1; h++)
      for (uint16_t db : {5, 30, 45, 200}) {
        TouchInputCfg c; c.mode = (uint8_t)m; c.activeHigh = h == 1; c.debounceMs = db;
        TEST_ASSERT_TRUE(tinCfgUnpack(tinCfgPack(c), &out));
        TEST_ASSERT_TRUE(tinCfgEqual(c, out));
      }
  TouchInputCfg a, b;
  b.debounceMs = 50;
  TEST_ASSERT_FALSE(tinCfgNeedsReinit(a, b));          // debounce alone: in place
  b.mode = TIN_DIGITAL;
  TEST_ASSERT_TRUE(tinCfgNeedsReinit(a, b));
  a.mode = TIN_DIGITAL;
  TEST_ASSERT_FALSE(tinCfgNeedsReinit(a, b));
  b.activeHigh = false;                                // 3.7.36: default is HIGH, so flip to LOW
  TEST_ASSERT_TRUE(tinCfgNeedsReinit(a, b));
  TouchInputCfg d;                                     // 3.7.36 defaults
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, d.mode);
  TEST_ASSERT_TRUE(d.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, d.debounceMs);
}

struct NoTracks { int n = 0; };
static void noTrack(const SrvTrack &, void *ctx) { ((NoTracks *)ctx)->n++; }

static DsConfig parseDs(const std::string &body) {
  MemSource src(body.data(), body.size());
  DsConfig cfg; DsStats st; NoTracks nt;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, noTrack, &nt, &st));
  TEST_ASSERT_TRUE(cfg.present);
  return cfg;
}

static std::string readFixture(const char *name) {
  std::string path = std::string("test/test_digital_input/") + name;
  FILE *f = fopen(path.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path.c_str());
  std::string s;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

static void test_config_round_trip_server_sd_boot() {
  // 1. what the 3.7.39 server sends (fixture shared with the functions test):
  // level / debounce still sent (fixed high / 30) for FW 3.7.34-3.7.38
  const std::string body = readFixture("fixture_deviceState_digital.json");
  DsConfig ds = parseDs(body);
  TEST_ASSERT_TRUE(ds.hasTouchInput && ds.touchInputDigital);
  TEST_ASSERT_TRUE(ds.hasActiveLevel && ds.activeHigh);
  TEST_ASSERT_TRUE(ds.hasDebounce && ds.debounceMs == 30);
  TEST_ASSERT_TRUE(ds.hasPressDropPct && ds.hasSleepTimeout && ds.hasTouchSensitivity);   // all 9 keys fit the pool
  TouchInputCfg cur;   // the light was capacitive
  const TouchInputCfg want = dsConfigInputCfg(ds, cur);
  TEST_ASSERT_EQUAL(TIN_DIGITAL, want.mode);
  TEST_ASSERT_TRUE(want.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, want.debounceMs);
  const uint16_t x10 = dsConfigPressDropX10(ds);
  TEST_ASSERT_EQUAL_UINT16(125, x10);
  // 2. the light writes /config/device.json
  char file[192];
  int n = deviceConfigFormatInput(file, sizeof(file), x10, want, "3.7.34", 1794405815UL);
  TEST_ASSERT_TRUE(n > 0 && n < 192);
  TEST_ASSERT_EQUAL_STRING("{\"touchPressDropPct\":12.5,\"touchInput\":\"digital\",\"digitalActiveLevel\":\"high\","
                           "\"digitalDebounceMs\":30,\"fw\":\"3.7.34\",\"savedAt\":1794405815}\n", file);
  // 3. next boot reads it back
  DevCfgRead r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_EQUAL_UINT16(125, r.pressDropX10);
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_TRUE(tinCfgEqual(want, r.input));
  // ... and the NVS copy setup() reads before the card is up
  TouchInputCfg nv;
  TEST_ASSERT_TRUE(tinCfgUnpack(tinCfgPack(r.input), &nv));
  TEST_ASSERT_TRUE(tinCfgEqual(want, nv));
  // the longest possible file still fits the 192 B buffer (and a 3.7.25-33 reader)
  TouchInputCfg longest; longest.mode = TIN_CAPACITIVE; longest.debounceMs = 200;
  TEST_ASSERT_TRUE(deviceConfigFormatInput(file, sizeof(file), 250, longest, "3.7.100", 4294967295UL) > 0);

  // 4. back to capacitive from the server (fixture 2): the switch is delivered too
  DsConfig ds2 = parseDs(readFixture("fixture_deviceState_capacitive.json"));
  const TouchInputCfg back = dsConfigInputCfg(ds2, want);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, back.mode);
  TEST_ASSERT_TRUE(back.activeHigh);                  // 3.7.36 server default: HIGH
  TEST_ASSERT_EQUAL_UINT16(30, back.debounceMs);
  TEST_ASSERT_EQUAL_UINT16(0, dsConfigPressDropX10(ds2));   // null = default
}

static void test_config_old_server_and_old_file_keep_capacitive() {
  // a 3.7.33 server (no touch input keys): the light keeps what it has
  DsConfig ds = parseDs("{\"deviceId\":\"x\",\"config\":{\"brightnessPct\":40,\"touchPressDropPct\":null,"
                        "\"touchSensitivity\":5},\"tracks\":[]}");
  TEST_ASSERT_FALSE(ds.hasTouchInput || ds.hasActiveLevel || ds.hasDebounce);
  TouchInputCfg dig = tinFactoryDefault();
  TEST_ASSERT_TRUE(tinCfgEqual(dig, dsConfigInputCfg(ds, dig)));
  // junk values are ignored; 3.7.39: level / debounce always fixed (HIGH, 30 ms)
  DsConfig j = parseDs("{\"config\":{\"touchInput\":\"laser\",\"digitalActiveLevel\":1,\"digitalDebounceMs\":9999},"
                       "\"tracks\":[]}");
  TouchInputCfg got = dsConfigInputCfg(j, dig);
  TEST_ASSERT_EQUAL(TIN_DIGITAL, got.mode);
  TEST_ASSERT_TRUE(got.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, got.debounceMs);
  // a 3.7.25-3.7.33 SD file: no touchInput -> 3.7.39: implicit CAPACITIVE
  // (that firmware only knew the pad; the factory default is digital now)
  const char *f33 = "{\"touchPressDropPct\":14.5,\"fw\":\"3.7.33\",\"savedAt\":7}\n";
  DevCfgRead r = deviceConfigParse(f33, strlen(f33));
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_TRUE(r.inputImplicit);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, r.input.mode);
  // a digital file without the optional keys: defaults (3.7.36: active HIGH, 30 ms)
  const char *fmin = "{\"touchPressDropPct\":null,\"touchInput\":\"digital\"}";
  r = deviceConfigParse(fmin, strlen(fmin));
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_EQUAL(TIN_DIGITAL, r.input.mode);
  TEST_ASSERT_TRUE(r.input.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, r.input.debounceMs);
  // 3.7.39: any stored level (junk / "low" / "high") -> HIGH
  const char *fjunk = "{\"touchInput\":\"digital\",\"digitalActiveLevel\":\"LOW\"}";
  TEST_ASSERT_TRUE(deviceConfigParse(fjunk, strlen(fjunk)).input.activeHigh);
  const char *flo = "{\"touchInput\":\"digital\",\"digitalActiveLevel\":\"low\"}";
  TEST_ASSERT_TRUE(deviceConfigParse(flo, strlen(flo)).input.activeHigh);
  const char *fhi = "{\"touchInput\":\"digital\",\"digitalActiveLevel\":\"high\"}";
  TEST_ASSERT_TRUE(deviceConfigParse(fhi, strlen(fhi)).input.activeHigh);
  // 3.7.39: neither a LOW from a <= 3.7.38 server nor a LOW in use survives
  TouchInputCfg loCur; loCur.mode = TIN_DIGITAL; loCur.activeHigh = false;
  DsConfig lol = parseDs("{\"config\":{\"touchInput\":\"digital\",\"digitalActiveLevel\":\"low\"},\"tracks\":[]}");
  TEST_ASSERT_TRUE(dsConfigInputCfg(lol, loCur).activeHigh);
  DsConfig nolvl = parseDs("{\"config\":{\"touchInput\":\"digital\"},\"tracks\":[]}");
  TEST_ASSERT_TRUE(dsConfigInputCfg(nolvl, loCur).activeHigh);
  TEST_ASSERT_TRUE(dsConfigInputCfg(nolvl, TouchInputCfg()).activeHigh);   // nothing stored: default HIGH
}

// ── 3.7.57 regression (TalkieClockie t_5ee41c9f, ported): a press at sleep
// entry must not leave the light deaf to the input ─────────────────────────
//
// Replays one deep sleep the way the ESP32 runs it: the sleep-entry plan
// (judged with the rail off) from the line level at entry, then the line
// follows `levels` (raw level, one entry per step). A level-triggered ext0
// fires when the line reaches the armed level. On a wake: line active = a
// press (the normal wake path runs: the result); line released = main.cpp's
// release-wake path, which re-plans the sleep from the line as it is now and
// goes straight back to sleep. Returns the step of the press wake, -1 = never
// woken by a press (deaf until the knob / timer), -2 = woke at once at sleep
// entry (a wake loop).
static int simulateSleep(const TouchInputCfg &c, bool levelAtEntry, const bool *levels, int n,
                         int *releaseWakes = nullptr) {
  if (releaseWakes) *releaseWakes = 0;
  TinWakePlan p = sleepEntry(c, levelAtEntry);
  if (ext0FiresImmediately(p, levelAtEntry)) return -2;
  for (int i = 0; i < n; i++) {
    if (!ext0FiresImmediately(p, levels[i])) continue;
    if (levels[i] == c.activeHigh) return i;   // a press wake
    if (releaseWakes) (*releaseWakes)++;
    p = sleepEntry(c, levels[i]);              // release wake: re-arm, sleep again
    if (ext0FiresImmediately(p, levels[i])) return -2;
  }
  return -1;
}

static void test_finger_on_at_sleep_entry_then_a_later_tap_still_wakes() {
  // TTP223 on the always-on 3.3 V (active HIGH): the line reads HIGH while the
  // light goes to sleep (finger still on, or a module blip at the rail cut),
  // then it is released, then a tap. 3.7.35-3.7.56: no ext0 was armed for
  // that sleep -> the tap did nothing until the knob or the next timer wake.
  TouchInputCfg hi; hi.mode = TIN_DIGITAL;
  const bool lift_then_tap[] = {true, false, false, true, false};
  TEST_ASSERT_EQUAL(3, simulateSleep(hi, /*levelAtEntry=*/true, lift_then_tap, 5));
  // the ordinary case is unchanged: released at entry -> the tap wakes it
  const bool tap[] = {false, true, false};
  TEST_ASSERT_EQUAL(1, simulateSleep(hi, false, tap, 3));
}

static void test_release_wake_takes_exactly_one_extra_boot_and_no_loop() {
  TouchInputCfg hi; hi.mode = TIN_DIGITAL;
  int rw = 0;
  const bool lift_then_tap[] = {true, true, false, false, true};
  TEST_ASSERT_EQUAL(4, simulateSleep(hi, true, lift_then_tap, 5, &rw));
  TEST_ASSERT_EQUAL(1, rw);
  // a line stuck HIGH (v3 R9 / v4.2 SW34 UP, no module): no press wake and no
  // wake at all (the release arm never fires) -- no loop; knob / timer wake it
  const bool stuck[] = {true, true, true, true};
  TEST_ASSERT_EQUAL(-1, simulateSleep(hi, true, stuck, 4, &rw));
  TEST_ASSERT_EQUAL(0, rw);
}

static void test_release_wake_classifier() {
  TEST_ASSERT_TRUE(dinIsReleaseWake(/*ext0Wake=*/true, DIN_ARM_RELEASE, /*activeNow=*/false));
  TEST_ASSERT_FALSE(dinIsReleaseWake(true, DIN_ARM_RELEASE, true));    // pressed again: a real press
  TEST_ASSERT_FALSE(dinIsReleaseWake(true, DIN_ARM_PRESS, false));     // a press wake already released = a tap
  TEST_ASSERT_FALSE(dinIsReleaseWake(false, DIN_ARM_RELEASE, false));  // knob / timer: their own path
  TEST_ASSERT_FALSE(dinIsReleaseWake(true, DIN_ARM_NONE, false));
}

static void test_release_arm_cap_falls_back_to_knob_and_timer_only() {
  TouchInputCfg hi; hi.mode = TIN_DIGITAL;
  TinWakePlan p = tinPlanSleepWake(hi, /*activeSeen=*/true, /*releaseAllowed=*/false);
  TEST_ASSERT_FALSE(p.ext0); TEST_ASSERT_TRUE(p.ext0Skipped); TEST_ASSERT_EQUAL(DIN_ARM_NONE, p.arm);
  TEST_ASSERT_TRUE(DIN_RELEASE_WAKE_MAX >= 2);
  // the cap never blocks the press arm
  p = tinPlanSleepWake(hi, false, false);
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(1, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_PRESS, p.arm);
  // capacitive is untouched by any of it
  TouchInputCfg cap;
  p = tinPlanSleepWake(cap, true, false);
  TEST_ASSERT_TRUE(p.touchPad); TEST_ASSERT_FALSE(p.ext0);
}

static void test_resume_sleep_secs_clamped() {
  TEST_ASSERT_EQUAL_UINT32(600, dinResumeSleepSecs(1800000600LL, 1800000000LL));
  TEST_ASSERT_EQUAL_UINT32(1, dinResumeSleepSecs(1800000000LL, 1800000000LL));     // due now
  TEST_ASSERT_EQUAL_UINT32(1, dinResumeSleepSecs(0, 1800000000LL));                // unknown plan
  TEST_ASSERT_EQUAL_UINT32(86400, dinResumeSleepSecs(1900000000LL, 1800000000LL)); // never past 24 h
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_debounce_active_high_and_low);
  RUN_TEST(test_gesture_taps_step_the_lamp_once_each);
  RUN_TEST(test_gesture_bouncy_microswitch_is_one_press);
  RUN_TEST(test_gesture_spike_shorter_than_debounce_is_ignored);
  RUN_TEST(test_gesture_hold_5s_syncs_exactly_once_and_release_resets);
  RUN_TEST(test_gesture_hold_from_every_lamp_level);
  RUN_TEST(test_gesture_from_sleep_wake_press_and_tap);
  RUN_TEST(test_gesture_held_at_boot_needs_release);
  RUN_TEST(test_silent_sync_press_latches_and_wakes);
  RUN_TEST(test_silent_sync_input_held_since_boot_does_not_latch);
  RUN_TEST(test_boot_classification);
  RUN_TEST(test_sleep_wake_plan_both_modes);
  RUN_TEST(test_held_or_stuck_at_sleep_is_never_a_wake_loop);
  RUN_TEST(test_recommended_wiring_wakes_from_sleep);
  RUN_TEST(test_cfg_helpers_and_nvs_pack);
  RUN_TEST(test_config_round_trip_server_sd_boot);
  RUN_TEST(test_config_old_server_and_old_file_keep_capacitive);
  RUN_TEST(test_finger_on_at_sleep_entry_then_a_later_tap_still_wakes);
  RUN_TEST(test_release_wake_takes_exactly_one_extra_boot_and_no_loop);
  RUN_TEST(test_release_wake_classifier);
  RUN_TEST(test_release_arm_cap_falls_back_to_knob_and_timer_only);
  RUN_TEST(test_resume_sleep_secs_clamped);
  return UNITY_END();
}
