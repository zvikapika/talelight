// FW 3.7.45 (t_6d2ac9fa): the activation state survives resets; every wake
// of an unactivated light shows the activation TEXT view first, the waking
// click doesn't toggle, later clicks / taps do.
//   pio test -e native -f test_activation_state -v
#include <unity.h>
#include <string.h>
#include <initializer_list>
#include "activation_state.h"
#include "activation_screen.h"
#include "boot_seq.h"
#include "auth_canon.h"

void setUp() {}
void tearDown() {}

// ── a model of the light: RTC copy + NVS record + key ───────────────────────
// Mirrors device_auth.cpp: deviceAuthOnResponse() -> RTC + actPersistAfterVerdict(),
// deviceAuthRestore() at boot, resetAsNewDevice() -> NVS cleared + deviceAuthMarkWiped().
struct Light {
  DevAuthState rtc = DA_UNKNOWN;
  char rtcCode[8] = "";
  uint32_t rtcCodeAt = 0, rtcCodeExp = 0;
  ActPersist nvs;               // "tlact"
  bool keyStored = false;       // "tlauth"/"seed"
  bool persistEnabled = true;   // false = the 3.7.44 firmware (RTC only)
  int nvsWrites = 0;
  int viewCount = 0;

  void answer(DevAuthState v, const char *code = nullptr, uint32_t now = 0, uint32_t left = 0) {
    keyStored = true;   // a signed request needs the key
    rtc = v;
    if (v == DA_OK) rtcCode[0] = 0;
    if (v == DA_ACTIVATE && code) {
      strcpy(rtcCode, code);
      rtcCodeAt = now;
      rtcCodeExp = tlCodeExpiry(now, true, left, 25 * 60);
    }
    if (persistEnabled && actPersistAfterVerdict(nvs, v, (v == DA_ACTIVATE) ? code : nullptr, rtcCodeAt, rtcCodeExp))
      nvsWrites++;
  }
  void deepSleep() {}           // RTC memory kept
  void reset() { rtc = DA_UNKNOWN; rtcCode[0] = 0; rtcCodeAt = rtcCodeExp = 0; }   // OTA / brownout / power loss
  void boot() {                 // deviceAuthRestore()
    if (!persistEnabled) return;
    DevAuthState s = actRestoreState(rtc, nvs, keyStored);
    if (actRestoreCode(s, rtcCode, nvs)) { strcpy(rtcCode, nvs.code); rtcCodeAt = nvs.codeAt; rtcCodeExp = nvs.codeExp; }
    rtc = s;
  }
  void wipe() {                 // 3.7.42 resetAsNewDevice(): tl/tlauth/tlota cleared, then 3.7.45 marks it
    keyStored = false;
    viewCount = 0;
    if (persistEnabled) { nvs = actPersistAfterWipe(); nvsWrites++; }
    reset();                    // ESP.restart()
  }
  bool needs() const { return rtc == DA_ACTIVATE; }
  const char *code(uint32_t now) const {   // deviceAuthCode()
    if (rtc != DA_ACTIVATE || !rtcCode[0]) return "";
    return tlCodeShowable(now, rtcCodeAt, rtcCodeExp, 180) ? rtcCode : "";
  }
};

// What the screen shows right after setup() for a wake (main.cpp: bootPlan()'s
// early screen, then the wake branch: knob -> showHome(); touch -> keeps the
// early screen (activation) or dark; timer -> dark).
enum Shown : uint8_t { SH_DARK = 0, SH_ACT_TEXT, SH_ACT_QR, SH_DEVICE_QR, SH_LIST, SH_GUIDE };
static Shown fromScreen(ActScreen s) {
  switch (s) {
    case ASCR_ACT_TEXT: return SH_ACT_TEXT;
    case ASCR_ACT_QR: return SH_ACT_QR;
    case ASCR_DEVICE_QR: return SH_DEVICE_QR;
    default: return SH_LIST;
  }
}
static Shown wakeScreen(Light &l, BootWake w, bool silent = false) {
  l.boot();
  BootPlanIn in{w, silent, l.needs(), false};
  BootPlan p = bootPlan(in);
  if (w == BW_TIMER) return SH_DARK;                                  // background syncs: no UI
  if (w == BW_TOUCH) return p.early == BES_ACTIVATION ? SH_ACT_QR : SH_DARK;   // 3.7.50: the QR first
  return fromScreen(actHomeScreen(l.needs(), l.viewCount, false));    // knob (and cold after its sync)
}
static Shown click(Shown cur, const Light &l) {
  ActScreen s = cur == SH_ACT_TEXT ? ASCR_ACT_TEXT : cur == SH_ACT_QR ? ASCR_ACT_QR
              : cur == SH_DEVICE_QR ? ASCR_DEVICE_QR : cur == SH_GUIDE ? ASCR_GUIDE : ASCR_LIST;
  switch (actClickWhileBrowsing(s, l.needs(), l.viewCount)) {
    case ACLK_SHOW_ACT_QR: return SH_ACT_QR;
    case ACLK_SHOW_ACT_TEXT: return SH_ACT_TEXT;
    case ACLK_SHOW_DEVICE_QR: return SH_DEVICE_QR;
    case ACLK_SHOW_GUIDE: return SH_GUIDE;   // 3.7.48
    default: return SH_LIST;
  }
}

static const uint32_t T0 = 1796184006;   // a valid clock (2026-12-02)

// ── the reported case ──────────────────────────────────────────────────────
static void test_reported_case_3_7_44_forgot_activation_on_the_ota_reset() {
  // Unit unit C...: wiped by the 410, then hourly syncs answered "activate";
  // the 06:07 interactive sync found an update and rebooted into it (the
  // post-OTA boot skips its sync), then a knob wake.
  Light old; old.persistEnabled = false;
  old.answer(DA_ACTIVATE, "NJWD-RY", T0, 1800);
  old.reset();
  Shown s = wakeScreen(old, BW_KNOB);
  TEST_ASSERT_EQUAL(SH_DEVICE_QR, s);                 // only the QR ...
  TEST_ASSERT_EQUAL(SH_GUIDE, click(s, old));         // ... and a click shows no code (3.7.44: the same QR again; 3.7.48: the no-tales guide)
  // 3.7.45
  Light l;
  l.answer(DA_ACTIVATE, "NJWD-RY", T0, 1800);
  l.reset();
  s = wakeScreen(l, BW_KNOB);
  TEST_ASSERT_EQUAL(SH_ACT_QR, s);
  TEST_ASSERT_EQUAL_STRING("NJWD-RY", l.code(T0 + 60));   // the code came back too
  s = click(s, l); TEST_ASSERT_EQUAL(SH_ACT_TEXT, s);   // 3.7.50: a knob press -> the code view (3 s)
  s = click(s, l); TEST_ASSERT_EQUAL(SH_ACT_QR, s);     // 3.7.51: again -> straight back to the QR
}

// ── wake paths x stored state ──────────────────────────────────────────────
static void test_every_wake_path_after_deep_sleep_and_after_reset() {
  for (int afterReset = 0; afterReset <= 1; afterReset++) {
    // unactivated (server said so before)
    {
      Light l; l.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
      if (afterReset) l.reset(); else l.deepSleep();
      TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(l, BW_KNOB));
      if (afterReset) l.reset();
      TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(l, BW_TOUCH));
      if (afterReset) l.reset();
      TEST_ASSERT_EQUAL(SH_DARK, wakeScreen(l, BW_TIMER, true));    // hourly silent sync
      TEST_ASSERT_TRUE(l.needs());                                   // ... but it knows
      if (afterReset) l.reset();
      TEST_ASSERT_EQUAL(SH_DARK, wakeScreen(l, BW_TIMER, false));   // 02:00 sync
      TEST_ASSERT_TRUE(l.needs());
    }
    // activated light, with tales / without
    for (int tales = 0; tales <= 1; tales++) {
      Light l; l.viewCount = tales ? 5 : 0; l.answer(DA_OK);
      if (afterReset) l.reset();
      TEST_ASSERT_EQUAL(tales ? SH_LIST : SH_DEVICE_QR, wakeScreen(l, BW_KNOB));
      if (afterReset) l.reset();
      TEST_ASSERT_EQUAL(SH_DARK, wakeScreen(l, BW_TOUCH));          // lamp only, as before
      TEST_ASSERT_FALSE(l.needs());
    }
  }
}

static void test_factory_fresh_and_after_410_wipe() {
  // never activated, never synced: no key in NVS
  Light fresh;
  TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(fresh, BW_KNOB));
  TEST_ASSERT_EQUAL_STRING("", fresh.code(T0));                   // no code yet: the text view's hint line
  ActText t; actBuildText(t, fresh.code(T0), false);
  TEST_ASSERT_EQUAL_STRING("Getting code...", t.line[ACT_CODE_LINE]);
  fresh.reset();
  TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(fresh, BW_TOUCH));
  // activated and later deleted by the admin -> 410 x2 -> wipe -> restart
  Light l; l.viewCount = 4; l.answer(DA_OK);
  l.answer(DA_DELETED);
  TEST_ASSERT_EQUAL(ACTS_ACTIVATED, l.nvs.state);                 // a 410 alone changes nothing stored
  l.wipe();
  TEST_ASSERT_EQUAL(ACTS_NEEDS, l.nvs.state);
  TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(l, BW_KNOB));         // even before any sync
  // the first sync makes a new key; the server answers "activate" + code
  l.answer(DA_ACTIVATE, "NJWD-RY", T0, 1800);
  l.reset();                                                      // brownout / power-cycle
  TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(l, BW_KNOB));
}

// ── activated meanwhile (web app) -> background sync -> next wake ──────────
static void test_background_sync_learns_activation_and_the_next_wake_leaves_the_screen() {
  Light l; l.viewCount = 0;
  l.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
  TEST_ASSERT_EQUAL(SH_DARK, wakeScreen(l, BW_TIMER, true));
  l.answer(DA_OK);                                                // the silent sync's deviceState
  TEST_ASSERT_EQUAL(ACTS_ACTIVATED, l.nvs.state);
  TEST_ASSERT_EQUAL_STRING("", l.nvs.code);
  l.deepSleep();
  TEST_ASSERT_EQUAL(SH_DEVICE_QR, wakeScreen(l, BW_KNOB));
  l.reset();
  TEST_ASSERT_EQUAL(SH_DEVICE_QR, wakeScreen(l, BW_KNOB));        // and after a reset too
  // un-bound again later (owner re-paired another key): back to the screen
  l.answer(DA_ACTIVATE, "WXYZ-12", T0 + 7200, 1800);
  l.reset();
  TEST_ASSERT_EQUAL(SH_ACT_QR, wakeScreen(l, BW_KNOB));
}

// ── waking click ───────────────────────────────────────────────────────────
static void test_waking_click_does_not_toggle_and_later_clicks_do() {
  Light l; l.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
  // knob wake, the press still held when the input comes up
  KnobWakeGate g;
  g.onInputUp(true);
  Shown s = wakeScreen(l, BW_KNOB);
  TEST_ASSERT_EQUAL(SH_ACT_QR, s);
  TEST_ASSERT_FALSE(g.click(false, true));      // still held
  TEST_ASSERT_FALSE(g.click(true, false));      // its release: swallowed
  TEST_ASSERT_EQUAL(SH_ACT_QR, s);
  TEST_ASSERT_TRUE(g.click(true, false));       // the next real click
  s = click(s, l); TEST_ASSERT_EQUAL(SH_ACT_TEXT, s);   // 3.7.50: the code view
  TEST_ASSERT_TRUE(g.click(true, false));
  s = click(s, l); TEST_ASSERT_EQUAL(SH_ACT_QR, s);     // 3.7.51: re-press -> back to the QR
  // a short wake click, already released (and drained) before the input came up
  KnobWakeGate q;
  q.onInputUp(false);
  TEST_ASSERT_FALSE(q.click(false, false));
  TEST_ASSERT_TRUE(q.click(true, false));       // first real click toggles at once
  // released without a release event (debounce lost it): the gate still opens
  KnobWakeGate r; r.onInputUp(true);
  TEST_ASSERT_FALSE(r.click(false, false));
  TEST_ASSERT_FALSE(r.swallow);
  TEST_ASSERT_TRUE(r.click(true, false));
  // onInputUp(false) never cancels a silent-sync arm
  KnobWakeGate a; a.arm(); a.onInputUp(false);
  TEST_ASSERT_TRUE(a.swallow);
}

static void test_clicks_on_each_screen() {
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_QR, actClickWhileBrowsing(ASCR_ACT_TEXT, true, 0));     // 3.7.51: code view -> the QR (3.7.50 restarted the 3 s)
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(ASCR_ACT_QR, true, 0));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(ASCR_DEVICE_QR, true, 0));   // a plain QR on an unactivated light -> the code
  TEST_ASSERT_EQUAL(ACLK_SHOW_LIST, actClickWhileBrowsing(ASCR_DEVICE_QR, false, 3));
  TEST_ASSERT_EQUAL(ACLK_SHOW_GUIDE, actClickWhileBrowsing(ASCR_DEVICE_QR, false, 0));   // 3.7.48: no tales -> the guide
  TEST_ASSERT_EQUAL(ACLK_START_TALE, actClickWhileBrowsing(ASCR_LIST, false, 3));
  TEST_ASSERT_EQUAL(ACLK_SHOW_DEVICE_QR, actClickWhileBrowsing(ASCR_LIST, false, 0));
  // home screens
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 0, false));     // 3.7.50: the QR first
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 7, false));
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 0, true));    // right after Wi-Fi setup
  TEST_ASSERT_EQUAL(ASCR_DEVICE_QR, actHomeScreen(false, 0, false));
  TEST_ASSERT_EQUAL(ASCR_DEVICE_QR, actHomeScreen(false, 3, true));
  TEST_ASSERT_EQUAL(ASCR_LIST, actHomeScreen(false, 3, false));
}

// ── NVS writes: only on change ─────────────────────────────────────────────
static void test_nvs_written_only_when_something_changes() {
  Light l;
  l.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
  TEST_ASSERT_EQUAL(1, l.nvsWrites);
  TEST_ASSERT_EQUAL_UINT32(T0, l.nvs.codeAt);
  TEST_ASSERT_EQUAL_UINT32(T0 + 1800, l.nvs.codeExp);
  l.answer(DA_ACTIVATE, "ABCD-EF", T0 + 5, 1796);    // checkUpdate a few s later: same code, +-1 s
  l.answer(DA_ACTIVATE, "ABCD-EF", T0 + 10, 1791);  // jitter only
  TEST_ASSERT_EQUAL(1, l.nvsWrites);
  TEST_ASSERT_EQUAL_UINT32(T0, l.nvs.codeAt);        // first arrival kept
  l.answer(DA_ACTIVATE, "ABCD-EF", T0 + 1700, 300);  // server extended it to now + 5 min
  TEST_ASSERT_EQUAL(2, l.nvsWrites);
  TEST_ASSERT_EQUAL_UINT32(T0 + 2000, l.nvs.codeExp);
  l.answer(DA_ACTIVATE, nullptr, T0 + 1800);         // no code in this answer: keep the stored one
  TEST_ASSERT_EQUAL(2, l.nvsWrites);
  TEST_ASSERT_EQUAL_STRING("ABCD-EF", l.nvs.code);
  l.answer(DA_ACTIVATE, "GHJK-MN", T0 + 2100, 1800); // a new code
  TEST_ASSERT_EQUAL(3, l.nvsWrites);
  for (DevAuthState v : {DA_UNSIGNED, DA_INVALID, DA_DELETED, DA_UNKNOWN}) l.answer(v);
  TEST_ASSERT_EQUAL(3, l.nvsWrites);                 // never touch the stored state
  TEST_ASSERT_EQUAL(ACTS_NEEDS, l.nvs.state);
  l.answer(DA_OK);
  TEST_ASSERT_EQUAL(4, l.nvsWrites);
  l.answer(DA_OK);
  TEST_ASSERT_EQUAL(4, l.nvsWrites);
}

// ── the stored code after a reset: shown only while valid ──────────────────
static void test_restored_code_only_while_valid() {
  Light l; l.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
  l.reset(); l.boot();
  TEST_ASSERT_EQUAL_STRING("ABCD-EF", l.code(T0 + 600));
  TEST_ASSERT_EQUAL_STRING("", l.code(T0 + 1800 - 179));   // would expire on screen -> hint line
  l.reset(); l.boot();
  TEST_ASSERT_EQUAL_STRING("", l.code(5));                 // power loss: clock unset (< arrival)
  TEST_ASSERT_TRUE(l.needs());                              // ... the screen still comes up
  // a deep-sleep wake keeps the newer RTC code over the stored one
  Light d; d.answer(DA_ACTIVATE, "ABCD-EF", T0, 1800);
  strcpy(d.rtcCode, "ZZZZ-ZZ");
  d.boot();
  TEST_ASSERT_EQUAL_STRING("ZZZZ-ZZ", d.rtcCode);
}

// ── restore + post-OTA rules ───────────────────────────────────────────────
static void test_restore_rules_and_post_ota_sync() {
  ActPersist none, needs = actPersistAfterWipe(), ok;
  ok.state = ACTS_ACTIVATED;
  TEST_ASSERT_EQUAL(DA_ACTIVATE, actRestoreState(DA_UNKNOWN, none, false));   // no key: never activated
  TEST_ASSERT_EQUAL(DA_UNKNOWN, actRestoreState(DA_UNKNOWN, none, true));     // key, nothing stored (pre-3.7.45)
  TEST_ASSERT_EQUAL(DA_ACTIVATE, actRestoreState(DA_UNKNOWN, needs, true));
  TEST_ASSERT_EQUAL(DA_OK, actRestoreState(DA_UNKNOWN, ok, true));
  for (DevAuthState r : {DA_OK, DA_ACTIVATE, DA_UNSIGNED, DA_INVALID, DA_DELETED})
    TEST_ASSERT_EQUAL(r, actRestoreState(r, ok, true));                      // deep sleep: the RTC copy wins
  TEST_ASSERT_TRUE(actPostOtaBootSyncs(false, ok));        // no key: make one (3.7.21)
  TEST_ASSERT_TRUE(actPostOtaBootSyncs(true, none));       // first 3.7.45 boot: learn the state
  TEST_ASSERT_FALSE(actPostOtaBootSyncs(true, needs));
  TEST_ASSERT_FALSE(actPostOtaBootSyncs(true, ok));
  // the wiped record
  TEST_ASSERT_EQUAL(ACTS_NEEDS, needs.state);
  TEST_ASSERT_EQUAL_STRING("", needs.code);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_reported_case_3_7_44_forgot_activation_on_the_ota_reset);
  RUN_TEST(test_every_wake_path_after_deep_sleep_and_after_reset);
  RUN_TEST(test_factory_fresh_and_after_410_wipe);
  RUN_TEST(test_background_sync_learns_activation_and_the_next_wake_leaves_the_screen);
  RUN_TEST(test_waking_click_does_not_toggle_and_later_clicks_do);
  RUN_TEST(test_clicks_on_each_screen);
  RUN_TEST(test_nvs_written_only_when_something_changes);
  RUN_TEST(test_restored_code_only_while_valid);
  RUN_TEST(test_restore_rules_and_post_ota_sync);
  return UNITY_END();
}
