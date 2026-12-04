// FW 3.7.43: the activation screen's text view and its click/tap toggle.
// FW 3.7.50 (t_508d5500): the QR is the default view; only a knob press shows
// the code view, for ACT_CODE_VIEW_MS (3 s), a re-press restarts it, and a
// touch tap does nothing to the views.
// FW 3.7.51 (t_e887948d): a press ON the code view goes straight back to the
// QR (toggle) instead of restarting the 3 s.
// pio test -e native -f test_activation_screen
// The pixels are checked by the render harness (scripts/oled_render/render.sh,
// real common_oled_util + Adafruit GFX on the host -> PNG, exit != 0 on a clip).
#include <unity.h>
#include <string.h>
#include "activation_screen.h"
#include "activation_state.h"

void setUp() {}
void tearDown() {}

static void test_lines_verbatim_with_code() {   // 3.7.50 text (orchestrator decision)
  ActText t;
  actBuildText(t, "7KQ2-M9", false);
  TEST_ASSERT_EQUAL_STRING("Activate this", t.line[0]);
  TEST_ASSERT_EQUAL_STRING("TaleLight with", t.line[1]);
  TEST_ASSERT_EQUAL_STRING("this code in", t.line[2]);
  TEST_ASSERT_EQUAL_STRING("the app:", t.line[3]);
  TEST_ASSERT_EQUAL_STRING("7KQ2-M9", t.line[4]);
  for (int i = 0; i < 4; i++) { TEST_ASSERT_FALSE(t.bold[i]); TEST_ASSERT_FALSE(t.large[i]); }
  TEST_ASSERT_TRUE(t.bold[ACT_CODE_LINE]);
  TEST_ASSERT_TRUE(t.large[ACT_CODE_LINE]);   // OLED_FONT_LARGE
}

static void test_code_formatting() {
  char b[8];
  TEST_ASSERT_TRUE(actFormatCode("ABCD-EF", b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("ABCD-EF", b);
  TEST_ASSERT_TRUE(actFormatCode("ABCDEF", b, sizeof(b)));   // bare 6 -> dashed
  TEST_ASSERT_EQUAL_STRING("ABCD-EF", b);
  TEST_ASSERT_FALSE(actFormatCode("", b, sizeof(b)));
  TEST_ASSERT_EQUAL_STRING("", b);
  TEST_ASSERT_FALSE(actFormatCode(nullptr, b, sizeof(b)));
  TEST_ASSERT_FALSE(actFormatCode("ABC-DEF", b, sizeof(b)));
  TEST_ASSERT_FALSE(actFormatCode("abcd-ef", b, sizeof(b)));   // the server sends upper case
  TEST_ASSERT_FALSE(actFormatCode("ABCD-EFG", b, sizeof(b)));
  TEST_ASSERT_FALSE(actFormatCode("ABCD-EF", b, 7));            // no room
}

static void test_no_code_says_getting_code() {   // 3.7.46: was "Code: hold lamp 5 s"
  ActText t;
  actBuildText(t, "", false);
  TEST_ASSERT_EQUAL_STRING("the app:", t.line[3]);
  TEST_ASSERT_EQUAL_STRING("Getting code...", t.line[4]);
  TEST_ASSERT_FALSE(t.large[ACT_CODE_LINE]);   // too wide for the large font: small bold
  actBuildText(t, nullptr, false);
  TEST_ASSERT_EQUAL_STRING("Getting code...", t.line[4]);
}

static void test_sd_fault_named_on_the_hint_line() {
  ActText t;
  actBuildText(t, "7KQ2-M9", true);
  TEST_ASSERT_EQUAL_STRING("the app: SD error", t.line[3]);
  TEST_ASSERT_EQUAL_STRING("7KQ2-M9", t.line[4]);
}

// Every line fits the 128 px panel for ANY code (all codes have the same
// length): 6x8 = 6 px per char, small bold 7 px pitch, large 12 px per char.
// Height: 4 x 8 + 16 = 48 <= 64.
static void test_lines_fit_width() {
  const bool sd[] = {false, true};
  const char *codes[] = {"WWWW-WW", ""};
  for (bool s : sd)
    for (const char *c : codes) {
      ActText t;
      actBuildText(t, c, s);
      int h = 0;
      for (int i = 0; i < ACT_TEXT_LINES; i++) {
        const int w = t.large[i] ? (int)strlen(t.line[i]) * 12 : (int)strlen(t.line[i]) * (t.bold[i] ? 7 : 6) - 1;
        TEST_ASSERT_TRUE_MESSAGE(w <= 128, t.line[i]);
        h += t.large[i] ? 16 : 8;
      }
      TEST_ASSERT_TRUE(h <= 64);
    }
}

// ── 3.7.50: the views ──────────────────────────────────────────────────────
static void test_code_view_timer() {
  TEST_ASSERT_EQUAL_UINT32(3000, ACT_CODE_VIEW_MS);
  ActCodeView v;
  TEST_ASSERT_FALSE(v.expired(0));
  TEST_ASSERT_FALSE(v.expired(99999));          // not shown: never "expired"
  v.press(1000);
  TEST_ASSERT_FALSE(v.expired(1000));
  TEST_ASSERT_FALSE(v.expired(3999));
  TEST_ASSERT_TRUE(v.expired(4000));
  v.hide();
  TEST_ASSERT_FALSE(v.expired(4000));
  v.press(0xFFFFFF00u);                         // millis() wrap
  TEST_ASSERT_FALSE(v.expired(0x00000100u));
  TEST_ASSERT_TRUE(v.expired(0xFFFFFF00u + ACT_CODE_VIEW_MS));
}

static void test_only_the_knob_press_shows_the_code() {
  TEST_ASSERT_TRUE(actInputShowsCode(ACTIN_KNOB_PRESS));
  TEST_ASSERT_FALSE(actInputShowsCode(ACTIN_TOUCH_TAP));
  TEST_ASSERT_FALSE(actInputShowsCode(ACTIN_KNOB_TURN));
  // a tap on either activation view is ignored; elsewhere it is not
  TEST_ASSERT_TRUE(actTapIgnoredOn(ASCR_ACT_QR));
  TEST_ASSERT_TRUE(actTapIgnoredOn(ASCR_ACT_TEXT));
  TEST_ASSERT_FALSE(actTapIgnoredOn(ASCR_DEVICE_QR));
  TEST_ASSERT_FALSE(actTapIgnoredOn(ASCR_LIST));
  TEST_ASSERT_FALSE(actTapIgnoredOn(ASCR_GUIDE));
  // and it never shows the guide there
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_ACT_QR, true, 0));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_ACT_TEXT, true, 0));
  // the knob press on the QR -> the code view; on the code view -> the QR (3.7.51)
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(ASCR_ACT_QR, true, 0));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(ASCR_ACT_QR, true, 5));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_QR, actClickWhileBrowsing(ASCR_ACT_TEXT, true, 0));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_QR, actClickWhileBrowsing(ASCR_ACT_TEXT, true, 5));
  // every wake / sync of an unactivated light starts on the QR
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 0, false));
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 7, false));
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, actHomeScreen(true, 0, true));
}

// A model of main.cpp's handlers on the activation screen: handleTouch()
// (tap -> lamp step; actTapIgnoredOn() -> nothing else), handleEncoder()
// (KnobWakeGate, release -> actClickWhileBrowsing()), loop()'s expiry check.
struct ScreenSim {
  ActScreen cur = ASCR_ACT_QR;
  ActCodeView v;
  KnobWakeGate gate;
  int lamp = 0;
  int draws = 0;
  void draw(ActScreen s, uint32_t now, bool press) {
    if (s == ASCR_ACT_TEXT && (press || !v.shown)) v.press(now);
    if (s == ASCR_ACT_QR) v.hide();
    cur = s;
    draws++;
  }
  void wake(uint32_t now, bool knobHeld) {
    gate.onInputUp(knobHeld);
    draw(actHomeScreen(true, 0, false), now, false);
  }
  void tap() {
    lamp++;                                   // cycleLamp()
    if (actTapIgnoredOn(cur)) return;         // 3.7.50
    TEST_FAIL_MESSAGE("a tap reached a view change");
  }
  void knobRelease(uint32_t now, bool stillHeld = false) {
    if (!gate.click(true, stillHeld)) return; // the waking click
    switch (actClickWhileBrowsing(cur, true, 0)) {
      case ACLK_SHOW_ACT_TEXT: draw(ASCR_ACT_TEXT, now, true);  break;
      case ACLK_SHOW_ACT_QR:   draw(ASCR_ACT_QR, now, false);   break;   // 3.7.51
      default: TEST_FAIL_MESSAGE("a press left the activation screen");
    }
  }
  void loop(uint32_t now) {
    if (cur == ASCR_ACT_TEXT && v.expired(now)) draw(ASCR_ACT_QR, now, false);
  }
  void runTo(uint32_t &now, uint32_t until) { for (; now < until; now += 10) loop(now); }
};

static void test_touch_ignored_on_the_activation_screen() {
  ScreenSim s;
  uint32_t now = 0;
  s.wake(now, false);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);
  const int d = s.draws;
  for (int i = 0; i < 5; i++) { s.tap(); s.runTo(now, now + 700); }
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // still the QR
  TEST_ASSERT_EQUAL(d, s.draws);                // nothing redrawn
  TEST_ASSERT_EQUAL(5, s.lamp);                 // the lamp still steps
  // on the code view too: a tap neither hides it nor extends it
  s.knobRelease(now);
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  const uint32_t shownAt = now;
  s.runTo(now, shownAt + 1500);
  s.tap();
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, shownAt + ACT_CODE_VIEW_MS + 20);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // back on time, the tap didn't restart it
}

static void test_knob_shows_the_code_3s_then_qr() {
  ScreenSim s;
  uint32_t now = 1000;
  s.wake(now, true);                            // a knob wake: the press is still down
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // QR first
  s.knobRelease(now + 80);                      // the waking click's release: not a press
  now += 100;
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);
  s.runTo(now, 5000);
  s.knobRelease(now);                           // a real press
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  const uint32_t at = now;
  s.runTo(now, at + ACT_CODE_VIEW_MS - 10);
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);      // the full 3 s
  s.runTo(now, at + ACT_CODE_VIEW_MS + 10);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // then the QR by itself
  s.runTo(now, at + 60000);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // and it stays there
}

// 3.7.51: QR --press--> code view --press OR 3 s--> QR (was: a re-press restarted the 3 s)
static void test_repress_goes_straight_back_to_the_qr() {
  ScreenSim s;
  uint32_t now = 0;
  s.wake(now, false);
  s.knobRelease(now);
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, 1000);
  s.knobRelease(now);                           // 1 s in: the second press
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // straight back to the QR
  TEST_ASSERT_FALSE(s.v.shown);                 // timer stopped
  s.runTo(now, 10000);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // and it stays there
  // a third press: the code view again, with a fresh full 3 s
  s.knobRelease(now);
  const uint32_t t3 = now;
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, t3 + ACT_CODE_VIEW_MS - 10);
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, t3 + ACT_CODE_VIEW_MS + 10);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);        // 3 s elapsed -> QR
  // quick press-press-press alternates
  s.knobRelease(now); TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  now += 50;
  s.knobRelease(now); TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);
  now += 50;
  s.knobRelease(now); TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, now + ACT_CODE_VIEW_MS + 20);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);
  // a redraw of the code view (new code from a poll, rotation) keeps the timer
  s.knobRelease(now);
  const uint32_t t1 = now;
  s.runTo(now, t1 + 2500);
  s.draw(ASCR_ACT_TEXT, now, false);
  TEST_ASSERT_EQUAL(ASCR_ACT_TEXT, s.cur);
  s.runTo(now, t1 + ACT_CODE_VIEW_MS + 10);
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, s.cur);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_lines_verbatim_with_code);
  RUN_TEST(test_code_formatting);
  RUN_TEST(test_no_code_says_getting_code);
  RUN_TEST(test_sd_fault_named_on_the_hint_line);
  RUN_TEST(test_lines_fit_width);
  RUN_TEST(test_code_view_timer);
  RUN_TEST(test_only_the_knob_press_shows_the_code);
  RUN_TEST(test_touch_ignored_on_the_activation_screen);
  RUN_TEST(test_knob_shows_the_code_3s_then_qr);
  RUN_TEST(test_repress_goes_straight_back_to_the_qr);
  return UNITY_END();
}
