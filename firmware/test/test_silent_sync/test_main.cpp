// Host-side unit tests for src/silent_sync.cpp (FW 3.7.31): input during the
// hourly silent content sync. pio test -e native
// 3.7.33: touch latches only on a SilentTouchGate-qualified press, and the lamp
// steps only once that touch is confirmed in the quiet state (the gate itself
// and the logged 11-10 sequences: test_ssync_touch).
#include <unity.h>
#include "silent_sync.h"

void setUp() {}
void tearDown() {}

static SilentPoll idle(bool armed = true) { SilentPoll p; p.touchArmed = armed; return p; }
// A press the gate qualified in this batch (downAfter = still on the pad).
static SilentPoll touchQual(bool downAfter = true) {
  SilentPoll p; p.touchArmed = true; p.touchQualified = 1; p.touchDown = downAfter; return p;
}
// The tracker holds a press the gate has not qualified (yet / ever).
static SilentPoll touchHeld() { SilentPoll p; p.touchArmed = true; p.touchDown = true; return p; }

void test_no_input_sleeps() {
  SilentSyncInput s; s.begin();
  for (uint32_t t = 0; t < 20000; t += 10) TEST_ASSERT_FALSE(s.onPoll(idle(t > 300), t));
  TEST_ASSERT_FALSE(s.latched());
  SilentOutcome o = s.finish(false, false, false);
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_FALSE(o.homeScreen);
  TEST_ASSERT_FALSE(o.touchPhantom);
}

void test_touch_before_arming_is_ignored() {
  // Boot phase (rail on, Wi-Fi starting): nothing counts until the tracker armed.
  SilentSyncInput s; s.begin();
  SilentPoll p = touchQual(); p.touchArmed = false;
  TEST_ASSERT_FALSE(s.onPoll(p, 50));
  TEST_ASSERT_FALSE(s.latched());
  TEST_ASSERT_FALSE(s.finish(false, false, true).wake);
}

void test_tracker_press_alone_never_latches() {
  // 3.7.31/3.7.32 latched on the tracker's press edge / an eligible held
  // press; 3.7.33 only on what the gate qualified.
  SilentSyncInput s; s.begin();
  for (uint32_t t = 100; t < 3000; t += 10) TEST_ASSERT_FALSE(s.onPoll(touchHeld(), t));
  TEST_ASSERT_FALSE(s.latched());
  TEST_ASSERT_FALSE(s.needsTouchConfirm());
  TEST_ASSERT_FALSE(s.finish(true, false, true).wake);
}

void test_qualified_touch_latches_once_and_counts() {
  SilentSyncInput s; s.begin();
  s.onPoll(idle(), 1000);
  TEST_ASSERT_TRUE(s.onPoll(touchQual(), 1010));          // latch -> start blinking
  for (uint32_t t = 1020; t < 1400; t += 10) TEST_ASSERT_FALSE(s.onPoll(touchHeld(), t));
  TEST_ASSERT_EQUAL_UINT16(1, s.touchCount());
  s.onPoll(idle(), 1400);
  TEST_ASSERT_FALSE(s.onPoll(touchQual(false), 1600));
  TEST_ASSERT_EQUAL_UINT16(2, s.touchCount());
  TEST_ASSERT_TRUE(s.needsTouchConfirm());
}

void test_confirmed_touch_steps_the_lamp_once() {
  SilentSyncInput s; s.begin();
  s.onPoll(touchQual(false), 1010);
  s.onPoll(touchQual(false), 1500);
  SilentOutcome o = s.finish(false, false, true);
  TEST_ASSERT_TRUE(o.wake);
  TEST_ASSERT_TRUE(o.lampStep);         // ONE lamp step, however many taps
  TEST_ASSERT_FALSE(o.homeScreen);
  TEST_ASSERT_FALSE(o.needRelease);
  TEST_ASSERT_FALSE(o.touchPhantom);
}

void test_unconfirmed_touch_is_a_phantom_no_lamp_no_wake() {
  // 11-10 (3.7.31): the latched "touch" stepped the lamp on at the end of the
  // sync. Unconfirmed in the quiet state now -> back to sleep, lamp untouched.
  SilentSyncInput s; s.begin();
  TEST_ASSERT_TRUE(s.onPoll(touchQual(false), 3351));
  SilentOutcome o = s.finish(false, false, false);
  TEST_ASSERT_FALSE(o.wake);
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_TRUE(o.touchPhantom);
}

void test_finger_still_on_pad_at_the_end_needs_release() {
  SilentSyncInput s; s.begin();
  s.onPoll(touchQual(), 500);
  SilentOutcome o = s.finish(true, false, true);
  TEST_ASSERT_TRUE(o.wake);
  TEST_ASSERT_TRUE(o.lampStep);
  TEST_ASSERT_TRUE(o.needRelease);
}

void test_encoder_turn_wakes_to_home_screen() {
  SilentSyncInput s; s.begin();
  SilentPoll p = idle(); p.encDetents = -2;
  TEST_ASSERT_TRUE(s.onPoll(p, 4000));
  TEST_ASSERT_EQUAL_UINT8(SILENT_FIRST_KNOB, s.first());
  p.encDetents = 1;
  TEST_ASSERT_FALSE(s.onPoll(p, 4010));
  TEST_ASSERT_EQUAL_UINT16(3, s.knobCount());
  TEST_ASSERT_FALSE(s.needsTouchConfirm());   // the encoder needs no confirmation
  SilentOutcome o = s.finish(false, false, false);
  TEST_ASSERT_TRUE(o.wake);
  TEST_ASSERT_TRUE(o.homeScreen);
  TEST_ASSERT_FALSE(o.lampStep);
  TEST_ASSERT_FALSE(o.swallowKnob);
}

void test_knob_press_held_to_the_end_is_swallowed() {
  SilentSyncInput s; s.begin();
  SilentPoll p = idle(); p.knobPressed = true;
  TEST_ASSERT_TRUE(s.onPoll(p, 700));
  SilentOutcome o = s.finish(false, true, false);
  TEST_ASSERT_TRUE(o.homeScreen);
  TEST_ASSERT_TRUE(o.swallowKnob);   // its release must not start a tale
}

void test_knob_down_without_a_knob_interaction_isnt_swallowed() {
  SilentSyncInput s; s.begin();
  s.onPoll(touchQual(false), 700);
  SilentOutcome o = s.finish(false, true, true);
  TEST_ASSERT_FALSE(o.swallowKnob);
  TEST_ASSERT_FALSE(o.homeScreen);
}

void test_touch_then_knob_does_both_when_confirmed() {
  SilentSyncInput s; s.begin();
  TEST_ASSERT_TRUE(s.onPoll(touchQual(false), 1000));
  SilentPoll p = idle(); p.encDetents = 1;
  TEST_ASSERT_FALSE(s.onPoll(p, 1500));   // already blinking
  TEST_ASSERT_EQUAL_UINT8(SILENT_FIRST_TOUCH, s.first());
  SilentOutcome o = s.finish(false, false, true);
  TEST_ASSERT_TRUE(o.lampStep);
  TEST_ASSERT_TRUE(o.homeScreen);
}

void test_phantom_touch_plus_knob_wakes_the_screen_only() {
  SilentSyncInput s; s.begin();
  s.onPoll(touchQual(false), 1000);
  SilentPoll p = idle(); p.knobPressed = true;
  s.onPoll(p, 2000);
  SilentOutcome o = s.finish(true, false, false);
  TEST_ASSERT_TRUE(o.wake);
  TEST_ASSERT_TRUE(o.homeScreen);
  TEST_ASSERT_FALSE(o.lampStep);      // the touch was not confirmed
  TEST_ASSERT_TRUE(o.touchPhantom);
  TEST_ASSERT_TRUE(o.needRelease);    // the pad reads down: it must lift before it counts
}

void test_simultaneous_touch_and_knob_latch_as_touch() {
  SilentSyncInput s; s.begin();
  SilentPoll p = touchQual(); p.knobPressed = true;
  TEST_ASSERT_TRUE(s.onPoll(p, 10));
  TEST_ASSERT_EQUAL_UINT8(SILENT_FIRST_TOUCH, s.first());
  TEST_ASSERT_TRUE(s.touchSeen());
  TEST_ASSERT_TRUE(s.knobSeen());
}

void test_begin_resets() {
  SilentSyncInput s; s.begin();
  s.onPoll(touchQual(), 10);
  s.begin();
  TEST_ASSERT_FALSE(s.latched());
  TEST_ASSERT_EQUAL_UINT16(0, s.touchCount());
  TEST_ASSERT_FALSE(s.finish(true, true, true).wake);
}

void test_confirm_window_states() {
  SilentTouchConfirm c;
  c.begin(1000, 3000);
  TEST_ASSERT_EQUAL_UINT8(SCONF_PENDING, c.poll(1500, 0, false));
  TEST_ASSERT_EQUAL_UINT8(SCONF_TOUCH, c.poll(1600, 1, false));
  TEST_ASSERT_EQUAL_UINT8(SCONF_TOUCH, c.poll(5000, 0, true));   // sticky
  TEST_ASSERT_EQUAL_UINT32(600, c.elapsedMs());
  c.begin(1000, 3000);
  TEST_ASSERT_EQUAL_UINT8(SCONF_KNOB, c.poll(2000, 0, true));
  c.begin(1000, 3000);
  TEST_ASSERT_EQUAL_UINT8(SCONF_PENDING, c.poll(3990, 0, false));
  TEST_ASSERT_EQUAL_UINT8(SCONF_TIMEOUT, c.poll(4000, 0, false));
}

void test_blink_rhythm_1hz_half_duty() {
  TEST_ASSERT_TRUE(silentBlinkOn(0));      // starts ON: the answer is immediate
  TEST_ASSERT_TRUE(silentBlinkOn(499));
  TEST_ASSERT_FALSE(silentBlinkOn(500));
  TEST_ASSERT_FALSE(silentBlinkOn(999));
  TEST_ASSERT_TRUE(silentBlinkOn(1000));
  TEST_ASSERT_TRUE(silentBlinkOn(60250));
  TEST_ASSERT_FALSE(silentBlinkOn(60750));
  uint32_t on = 0;
  for (uint32_t t = 0; t < 10000; t++) on += silentBlinkOn(t) ? 1 : 0;
  TEST_ASSERT_EQUAL_UINT32(5000, on);
}

void test_blink_green_follows_brightness() {
  TEST_ASSERT_EQUAL_UINT8(102, silentBlinkGreen(40));   // the default 40 %
  TEST_ASSERT_EQUAL_UINT8(255, silentBlinkGreen(100));
  TEST_ASSERT_EQUAL_UINT8(127, silentBlinkGreen(50));
  TEST_ASSERT_EQUAL_UINT8(2, silentBlinkGreen(1));
  TEST_ASSERT_EQUAL_UINT8(0, silentBlinkGreen(0));
  TEST_ASSERT_EQUAL_UINT8(255, silentBlinkGreen(150));  // clamped
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_no_input_sleeps);
  RUN_TEST(test_touch_before_arming_is_ignored);
  RUN_TEST(test_tracker_press_alone_never_latches);
  RUN_TEST(test_qualified_touch_latches_once_and_counts);
  RUN_TEST(test_confirmed_touch_steps_the_lamp_once);
  RUN_TEST(test_unconfirmed_touch_is_a_phantom_no_lamp_no_wake);
  RUN_TEST(test_finger_still_on_pad_at_the_end_needs_release);
  RUN_TEST(test_encoder_turn_wakes_to_home_screen);
  RUN_TEST(test_knob_press_held_to_the_end_is_swallowed);
  RUN_TEST(test_knob_down_without_a_knob_interaction_isnt_swallowed);
  RUN_TEST(test_touch_then_knob_does_both_when_confirmed);
  RUN_TEST(test_phantom_touch_plus_knob_wakes_the_screen_only);
  RUN_TEST(test_simultaneous_touch_and_knob_latch_as_touch);
  RUN_TEST(test_begin_resets);
  RUN_TEST(test_confirm_window_states);
  RUN_TEST(test_blink_rhythm_1hz_half_duty);
  RUN_TEST(test_blink_green_follows_brightness);
  return UNITY_END();
}
