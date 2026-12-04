// FW 3.7.48 (t_4d10d8d9): the no-tales guidance screen -- its rows, the
// short press (knob click / touch tap) that shows it for 2.5 s, the way back
// to the QR, and the hold-to-sync that still works on both screens.
//   pio test -e native -f test_guide_screen -v
// The pixels are checked by the render harness (scripts/oled_render/render.sh).
#include <unity.h>
#include <string.h>
#include "constants.h"
#include "guide_screen.h"
#include "activation_state.h"
#include "touch_logic.h"

void setUp() {}
void tearDown() {}

static void test_rows_verbatim() {
  GuideText t;
  guideBuildText(t);
  TEST_ASSERT_EQUAL(6, GUIDE_LINES);
  TEST_ASSERT_EQUAL_STRING("Scan QR to", t.line[0]);
  TEST_ASSERT_EQUAL_STRING("record new Tale", t.line[1]);
  TEST_ASSERT_EQUAL_STRING(" ", t.line[2]);   // the blank row
  TEST_ASSERT_EQUAL_STRING("Hold touch", t.line[3]);
  TEST_ASSERT_EQUAL_STRING("for 5 seconds to", t.line[4]);
  TEST_ASSERT_EQUAL_STRING("download tales", t.line[5]);
}

// Built-in 6x8 font: 6 px per char, 8 px per row.
static void test_fits_128x64() {
  GuideText t;
  guideBuildText(t);
  for (int i = 0; i < GUIDE_LINES; i++) TEST_ASSERT_TRUE_MESSAGE((int)strlen(t.line[i]) * 6 <= 128, t.line[i]);
  TEST_ASSERT_TRUE(GUIDE_LINES * 8 <= 64);
  // and the text matches the 5 s hold it describes
  TEST_ASSERT_EQUAL_UINT32(5000, TOUCH_SYNC_HOLD_MS);
}

static void test_short_press_on_the_empty_light_qr_shows_the_guide() {
  // synced, activated, no tales: the home screen is the QR
  TEST_ASSERT_EQUAL(ASCR_DEVICE_QR, actHomeScreen(false, 0, false));
  // knob click / touch tap -> the guide; again on the guide -> the guide (timer restarts)
  TEST_ASSERT_EQUAL(ACLK_SHOW_GUIDE, actClickWhileBrowsing(ASCR_DEVICE_QR, false, 0));
  TEST_ASSERT_EQUAL(ACLK_SHOW_GUIDE, actClickWhileBrowsing(ASCR_GUIDE, false, 0));
  TEST_ASSERT_TRUE(actTapShowsGuide(ASCR_DEVICE_QR, false, 0));
  TEST_ASSERT_TRUE(actTapShowsGuide(ASCR_GUIDE, false, 0));
  // not for a light with tales (QR -> list as before), an unactivated one
  // (its code view), or any other screen
  TEST_ASSERT_EQUAL(ACLK_SHOW_LIST, actClickWhileBrowsing(ASCR_DEVICE_QR, false, 2));
  TEST_ASSERT_EQUAL(ACLK_SHOW_LIST, actClickWhileBrowsing(ASCR_GUIDE, false, 2));   // tales came during the guide
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(ASCR_DEVICE_QR, true, 0));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_DEVICE_QR, false, 2));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_DEVICE_QR, true, 0));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_LIST, false, 0));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_ACT_TEXT, true, 0));
  TEST_ASSERT_FALSE(actTapShowsGuide(ASCR_ACT_QR, true, 0));
}

static void test_guide_for_2500_ms_then_the_qr() {
  TEST_ASSERT_EQUAL_UINT32(2500, GUIDE_SCREEN_MS);
  const uint32_t at = 100000;
  TEST_ASSERT_FALSE(guideExpired(at, at));
  TEST_ASSERT_FALSE(guideExpired(at, at + 2499));
  TEST_ASSERT_TRUE(guideExpired(at, at + 2500));
  TEST_ASSERT_FALSE(guideExpired(0xFFFFFF00u, 0x00000100u));   // millis() wrap: 512 ms
  TEST_ASSERT_TRUE(guideExpired(0xFFFFFF00u, 0xFFFFFF00u + 2500));
  // what loop() shows then: showHome() -> the QR (or the list, if a sync brought tales)
  TEST_ASSERT_EQUAL(ASCR_DEVICE_QR, actHomeScreen(false, 0, false));
  TEST_ASSERT_EQUAL(ASCR_LIST, actHomeScreen(false, 1, false));
}

// The tap that shows the guide is the start of a hold: held on, the
// hold-to-sync still fires at 5 s -- on the guide (< 2.5 s) or back on the
// QR (the guide timed out after 2.5 s, the finger stayed on).
static void test_hold_to_sync_from_both_screens() {
  TouchHoldTimer h;
  h.begin(TOUCH_SYNC_HOLD_MS, 0);
  uint32_t t = 1000;
  TEST_ASSERT_FALSE(h.update(false, t - 100));    // awake, pad up
  TEST_ASSERT_FALSE(h.update(true, t));           // the press edge: guide shown
  bool fired = false;
  uint32_t firedAt = 0;
  for (uint32_t ms = t; ms <= t + 6000 && !fired; ms += 20) {
    if (h.update(true, ms)) { fired = true; firedAt = ms; }
  }
  TEST_ASSERT_TRUE(fired);
  TEST_ASSERT_TRUE(firedAt - t >= TOUCH_SYNC_HOLD_MS);
  TEST_ASSERT_TRUE(guideExpired(t, firedAt));     // the guide had already given way to the QR
  // a short tap never syncs
  TouchHoldTimer s;
  s.begin(TOUCH_SYNC_HOLD_MS, 0);
  TEST_ASSERT_FALSE(s.update(false, 0));
  TEST_ASSERT_FALSE(s.update(true, 100));
  TEST_ASSERT_FALSE(s.update(false, 250));
  TEST_ASSERT_FALSE(s.update(false, 9000));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_rows_verbatim);
  RUN_TEST(test_fits_128x64);
  RUN_TEST(test_short_press_on_the_empty_light_qr_shows_the_guide);
  RUN_TEST(test_guide_for_2500_ms_then_the_qr);
  RUN_TEST(test_hold_to_sync_from_both_screens);
  return UNITY_END();
}
