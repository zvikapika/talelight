// FW 3.7.39 native tests: UI-first boot order, SD fail-fast guard, the
// activation screen time + code validity, and the digital-input defaults.
//   pio test -e native -f test_boot_seq -v
#include <unity.h>
#include <string.h>
#include <stdio.h>
#include <initializer_list>
#include "boot_seq.h"
#include "sd_guard.h"
#include "digital_input.h"
#include "device_config.h"
#include "auth_canon.h"

void setUp() {}
void tearDown() {}

// ── boot order ─────────────────────────────────────────────────────────────
static BootPlan plan(BootWake w, bool needsAct, bool silent = false, bool postOta = false) {
  BootPlanIn in{w, silent, needsAct, postOta};
  return bootPlan(in);
}

static void test_interactive_wakes_draw_the_screen_before_any_sd_work() {
  for (BootWake w : {BW_COLD, BW_KNOB, BW_TOUCH}) {
    for (int act = 0; act <= 1; act++) {
      BootPlan p = plan(w, act == 1);
      TEST_ASSERT_TRUE(p.uiFirst);
      const int enc = bootStepIndex(p, BS_ENCODER), oled = bootStepIndex(p, BS_OLED), ui = bootStepIndex(p, BS_EARLY_UI);
      const int sd = bootStepIndex(p, BS_SD_MOUNT), cfg = bootStepIndex(p, BS_SD_CONFIG), cat = bootStepIndex(p, BS_CATALOG);
      TEST_ASSERT_TRUE(enc >= 0 && oled >= 0 && ui >= 0 && sd >= 0 && cfg >= 0 && cat >= 0);
      TEST_ASSERT_TRUE(enc < ui && oled < ui);                    // input + panel up, then the screen
      TEST_ASSERT_TRUE(ui < sd && ui < cfg && ui < cat);          // ... before any SD access
      TEST_ASSERT_TRUE(sd < cfg && cfg < cat);
      TEST_ASSERT_TRUE(bootStepIndex(p, BS_SD_HINT) > cat);       // the hint once the card was tried
      TEST_ASSERT_TRUE(bootStepIndex(p, BS_VIEW) > cat);          // the list needs the catalog
      TEST_ASSERT_TRUE(bootStepIndex(p, BS_NET_CFG) > ui);
    }
  }
}

static void test_early_screen_choice() {
  TEST_ASSERT_EQUAL(BES_ACTIVATION, plan(BW_KNOB, true).early);    // the reported case
  TEST_ASSERT_EQUAL(BES_ACTIVATION, plan(BW_TOUCH, true).early);   // any wake of an unactivated light
  TEST_ASSERT_EQUAL(BES_NONE, plan(BW_KNOB, false).early);         // activated: list after the catalog
  TEST_ASSERT_EQUAL(BES_NONE, plan(BW_TOUCH, false).early);        // activated touch wake: lamp only
  TEST_ASSERT_EQUAL(BES_STARTING, plan(BW_COLD, false).early);
  TEST_ASSERT_EQUAL(BES_NONE, plan(BW_COLD, false, false, true).early);   // post-OTA draws "Updated to"
  // 3.7.45: the activation state now survives resets, but a cold boot still
  // says "Starting..." (its sync + home screen follow) and post-OTA "Updated to"
  TEST_ASSERT_EQUAL(BES_STARTING, plan(BW_COLD, true).early);
  TEST_ASSERT_EQUAL(BES_NONE, plan(BW_COLD, true, false, true).early);
}

static void test_timer_wakes_keep_the_old_order_and_silent_sync_has_no_oled() {
  BootPlan p = plan(BW_TIMER, true);
  TEST_ASSERT_FALSE(p.uiFirst);
  TEST_ASSERT_EQUAL(BES_NONE, p.early);
  TEST_ASSERT_EQUAL(-1, bootStepIndex(p, BS_EARLY_UI));
  TEST_ASSERT_EQUAL(-1, bootStepIndex(p, BS_SD_HINT));
  TEST_ASSERT_EQUAL(0, bootStepIndex(p, BS_SD_MOUNT));
  TEST_ASSERT_TRUE(bootStepIndex(p, BS_OLED) > bootStepIndex(p, BS_CATALOG));
  BootPlan s = plan(BW_TIMER, false, true);
  TEST_ASSERT_EQUAL(-1, bootStepIndex(s, BS_OLED));
  TEST_ASSERT_TRUE(bootStepIndex(s, BS_ENCODER) >= 0);
}

// ── simulated boot of Zvika's 2026-11-30 unit (unactivated, bad SD card) ────
// Each FatFs call on a card that mounted and then stopped answering: status
// check fails (SEND_STATUS: 3 x 100 ms + waits, ~500 ms), then FatFs asks the
// driver to re-initialise (2x GO_IDLE + the 3 s ACMD41 loop, ~3500 ms).
// 3.7.38 made 13 such calls before the screen (setupSD 2, device.json 5,
// catalog 6). Costs of the other steps are generous bench values.
struct Sim {
  uint32_t now = 0;
  bool useGuard;
  SdGuard g;
  uint32_t sdCalls = 0;
  explicit Sim(bool guard) : useGuard(guard) { SdGuardCfg c; g.configure(c); g.markMounted(); }
  void fatfsCall() {
    sdCalls++;
    if (useGuard && !g.allowOp()) return;        // dead: fails at once
    now += 500;                                  // status fails
    if (useGuard) {
      g.note(false, 500);
      if (!g.allowReinit()) return;              // no re-init after the mount
    }
    now += 3500;                                 // driver re-init attempt
    if (useGuard) g.note(false, 3500);
  }
  void step(BootStep s) {
    switch (s) {
      case BS_ENCODER: now += 80; break;          // incl. the 70 ms start-up drain
      case BS_OLED: now += 60; break;
      case BS_EARLY_UI: now += 40; break;
      case BS_SD_MOUNT: now += 300; for (int i = 0; i < 2; i++) fatfsCall(); break;
      case BS_SD_CONFIG: for (int i = 0; i < 5; i++) fatfsCall(); break;
      case BS_CATALOG: for (int i = 0; i < 6; i++) fatfsCall(); break;
      default: now += 5; break;
    }
  }
};

static void test_bad_card_no_longer_stalls_the_screen_or_the_boot() {
  // 3.7.38 order (SD first) without the guard: the screen came after ~52 s.
  {
    Sim old(false);
    const BootStep order[] = {BS_SD_MOUNT, BS_SD_CONFIG, BS_CATALOG, BS_CONSOLE, BS_ENCODER, BS_OLED, BS_NET_CFG,
                              BS_VIEW, BS_EARLY_UI};
    for (BootStep s : order) old.step(s);
    TEST_ASSERT_TRUE(old.now > 45000);
    printf("[sim] 3.7.38 order, bad card: screen at %lu ms\n", (unsigned long)old.now);
  }
  // 3.7.39: plan order + guard.
  Sim s(true);
  BootPlan p = plan(BW_KNOB, true);
  uint32_t uiAt = 0;
  for (int i = 0; i < p.n; i++) {
    s.step(p.steps[i]);
    if (p.steps[i] == BS_EARLY_UI) uiAt = s.now;
  }
  printf("[sim] 3.7.39, bad card: activation screen at %lu ms, setup done at %lu ms, guard dead=%d after %u failure(s)\n",
         (unsigned long)uiAt, (unsigned long)s.now, s.g.dead(), (unsigned)s.g.failures());
  TEST_ASSERT_TRUE(uiAt < 1000);                  // the 'what to do' screen within ~1 s
  TEST_ASSERT_TRUE(s.g.dead());
  TEST_ASSERT_TRUE(s.now < 2000);                 // and the whole setup, input live after it
  TEST_ASSERT_EQUAL_UINT32(13, s.sdCalls);        // every call still made -- they just fail at once
}

// ── SD guard rules ─────────────────────────────────────────────────────────
static void test_guard_one_retry_then_dead() {
  SdGuard g; SdGuardCfg c; g.configure(c);
  TEST_ASSERT_TRUE(g.allowReinit());              // the mount itself may initialise
  g.markMounted();
  TEST_ASSERT_FALSE(g.note(false, 10));           // first failure: one retry allowed
  TEST_ASSERT_TRUE(g.allowOp());
  TEST_ASSERT_TRUE(g.note(false, 10));            // second consecutive: dead (latched now)
  TEST_ASSERT_FALSE(g.allowOp());
  TEST_ASSERT_FALSE(g.note(false, 10));           // latches only once
  TEST_ASSERT_TRUE(g.dead());
}

static void test_guard_success_resets_the_retry_and_budget_caps_slow_failures() {
  SdGuard g; SdGuardCfg c; g.configure(c); g.markMounted();
  g.note(false, 20); g.note(true, 5); g.note(false, 20); g.note(true, 5);
  TEST_ASSERT_FALSE(g.dead());                    // isolated glitches on a working card
  TEST_ASSERT_EQUAL_UINT16(2, g.failures());
  SdGuard s; s.configure(c); s.markMounted();
  TEST_ASSERT_TRUE(s.note(false, 1600));          // one slow failure exceeds the 1.5 s budget
  SdGuard r; r.configure(c); r.markMounted();
  TEST_ASSERT_FALSE(r.allowReinit());             // after the mount: refused, counts as a failure
  TEST_ASSERT_FALSE(r.dead());
  TEST_ASSERT_FALSE(r.allowReinit());
  TEST_ASSERT_TRUE(r.dead());
  r.reset();
  TEST_ASSERT_FALSE(r.dead()); TEST_ASSERT_FALSE(r.mounted());
}

static void test_mount_retry_only_after_a_fast_failure() {
  TEST_ASSERT_TRUE(sdMountRetryWorthIt(400, 2000));     // no card: fails in ~0.3-1.5 s -> retry once
  TEST_ASSERT_FALSE(sdMountRetryWorthIt(3600, 2000));   // a card that answers then times out: no retry
  TEST_ASSERT_EQUAL_STRING("no card", sdFaultName(SDF_NO_CARD));
  TEST_ASSERT_EQUAL_STRING("unreadable", sdFaultName(SDF_IO));
}

// ── activation screen: 2 minutes, code valid for all of it ─────────────────
static void test_activation_screen_stays_two_minutes() {
  TEST_ASSERT_EQUAL_UINT32(120000, screenOffAfterMs(30, true));     // owner's 30 s -> 2 min on the activation screen
  TEST_ASSERT_EQUAL_UINT32(30000, screenOffAfterMs(30, false));     // every other screen unchanged
  TEST_ASSERT_EQUAL_UINT32(600000, screenOffAfterMs(600, true));    // a longer owner setting wins
  TEST_ASSERT_EQUAL_UINT32(120000, ACTIVATION_SCREEN_MIN_MS);
}

static void test_code_shown_only_while_valid_for_the_screen_time() {
  uint32_t left = 0;
  TEST_ASSERT_TRUE(tlParseCodeLeft("1799", left)); TEST_ASSERT_EQUAL_UINT32(1799, left);
  TEST_ASSERT_FALSE(tlParseCodeLeft("", left));
  TEST_ASSERT_FALSE(tlParseCodeLeft("-5", left));
  TEST_ASSERT_TRUE(tlParseCodeLeft("90000", left));    // 3.7.46: 24 h codes; the cap is 2 days
  TEST_ASSERT_FALSE(tlParseCodeLeft("172801", left));
  const uint32_t t = 1796066000, margin = 180;   // 2 min screen + 60 s (constants.h DEVICE_AUTH_CODE_MARGIN_S)
  // the 3.7.21 bug: a code re-sent 20 min into its 30-min life was shown for 25 more minutes
  uint32_t exp = tlCodeExpiry(t, true, 10 * 60, 25 * 60);
  TEST_ASSERT_EQUAL_UINT32(t + 600, exp);
  TEST_ASSERT_TRUE(tlCodeShowable(t + 600 - margin, t, exp, margin));
  TEST_ASSERT_FALSE(tlCodeShowable(t + 600 - margin + 1, t, exp, margin));   // would die on screen
  // old server (no header): arrival + 25 min, as before
  exp = tlCodeExpiry(t, false, 0, 25 * 60);
  TEST_ASSERT_TRUE(tlCodeShowable(t + 25 * 60 - margin, t, exp, margin));
  TEST_ASSERT_FALSE(tlCodeShowable(t - 1, t, exp, margin));                  // clock went backwards
  // a code with 5 min left is still shown (> margin); 3.7.46: the server
  // re-issues below 10 min instead of extending (device_auth.js CODE_FRESH_BELOW_MS)
  TEST_ASSERT_TRUE(tlCodeShowable(t, t, tlCodeExpiry(t, true, 300, 0), margin));
}

// ── default input: digital GPIO34, fixed active HIGH, 30 ms ─────────────────
static void test_factory_default_is_the_digital_module_active_high() {
  TouchInputCfg d = tinFactoryDefault();
  TEST_ASSERT_EQUAL(TIN_DIGITAL, d.mode);
  TEST_ASSERT_TRUE(d.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, d.debounceMs);
  // no NVS copy: factory default -- except a touch-pad wake (that light was capacitive)
  TEST_ASSERT_TRUE(tinCfgEqual(d, tinBootCfg(0, false)));
  TouchInputCfg tp = tinBootCfg(0, true);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, tp.mode);
  // an explicit NVS copy is kept (mode), its level / debounce normalised
  TouchInputCfg cap; cap.mode = TIN_CAPACITIVE;
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, tinBootCfg(tinCfgPack(cap), false).mode);
  TouchInputCfg lo; lo.mode = TIN_DIGITAL; lo.activeHigh = false; lo.debounceMs = 60;   // a 3.7.35 / admin-LOW copy
  TouchInputCfg got = tinBootCfg(tinCfgPack(lo), false);
  TEST_ASSERT_EQUAL(TIN_DIGITAL, got.mode);
  TEST_ASSERT_TRUE(got.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, got.debounceMs);
  // sleep wake for the default: ext0 on HIGH; while it reads pressed (HIGH: a
  // finger, or a v3 R9 pull-up with no module) 3.7.57 arms the release (LOW)
  // instead -- never the level the line is at, so no wake loop
  TinWakePlan p = tinPlanSleepWake(d, false);
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(1, p.ext0Level); TEST_ASSERT_FALSE(p.touchPad);
  p = tinPlanSleepWake(d, true);
  TEST_ASSERT_TRUE(p.ext0); TEST_ASSERT_EQUAL(0, p.ext0Level); TEST_ASSERT_EQUAL(DIN_ARM_RELEASE, p.arm);
  // a held-at-boot line is classified HELD (ignored until released), never a wake
  TEST_ASSERT_EQUAL(DIN_BOOT_HELD, dinClassifyBoot(false, true));
}

static void test_legacy_sd_file_keeps_a_capacitive_light_capacitive() {
  const char *f33 = "{\"touchPressDropPct\":14.5,\"fw\":\"3.7.33\",\"savedAt\":7}\n";
  DevCfgRead r = deviceConfigParse(f33, strlen(f33));
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_TRUE(r.inputImplicit);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, r.input.mode);
  const char *f24 = "{\"touchSensitivity\":5}";
  r = deviceConfigParse(f24, strlen(f24));
  TEST_ASSERT_TRUE(r.hasInput && r.inputImplicit && r.input.mode == TIN_CAPACITIVE);
  // no / empty / junk file: no input info -> the boot mode (factory default) stays
  TEST_ASSERT_FALSE(deviceConfigParse("{}", 2).hasInput);
  TEST_ASSERT_FALSE(deviceConfigParse("", 0).hasInput);
  // a 3.7.35-38 file with digital + low: digital, but HIGH / 30 ms now
  const char *f36 = "{\"touchPressDropPct\":null,\"touchInput\":\"digital\",\"digitalActiveLevel\":\"low\",\"digitalDebounceMs\":80}";
  r = deviceConfigParse(f36, strlen(f36));
  TEST_ASSERT_TRUE(r.hasInput); TEST_ASSERT_FALSE(r.inputImplicit);
  TEST_ASSERT_EQUAL(TIN_DIGITAL, r.input.mode);
  TEST_ASSERT_TRUE(r.input.activeHigh);
  TEST_ASSERT_EQUAL_UINT16(30, r.input.debounceMs);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_interactive_wakes_draw_the_screen_before_any_sd_work);
  RUN_TEST(test_early_screen_choice);
  RUN_TEST(test_timer_wakes_keep_the_old_order_and_silent_sync_has_no_oled);
  RUN_TEST(test_bad_card_no_longer_stalls_the_screen_or_the_boot);
  RUN_TEST(test_guard_one_retry_then_dead);
  RUN_TEST(test_guard_success_resets_the_retry_and_budget_caps_slow_failures);
  RUN_TEST(test_mount_retry_only_after_a_fast_failure);
  RUN_TEST(test_activation_screen_stays_two_minutes);
  RUN_TEST(test_code_shown_only_while_valid_for_the_screen_time);
  RUN_TEST(test_factory_default_is_the_digital_module_active_high);
  RUN_TEST(test_legacy_sd_file_keeps_a_capacitive_light_capacitive);
  return UNITY_END();
}
