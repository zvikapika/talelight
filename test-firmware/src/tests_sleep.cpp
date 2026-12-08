// Deep sleep + wake tests. The pending test lives in RTC memory (gRun), so
// after the wake setup() completes it and `all` carries on.
#include "hwtest.h"
#include <esp_sleep.h>
#include <sys/time.h>
#include <driver/rtc_io.h>

using namespace hwt;

static int64_t nowMs() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);   // kept by the RTC timer through deep sleep
  return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void sleepNow(SleepKind kind, uint64_t timerUs, uint8_t testIdx) {
  railOff();
  ledsOff();
  gRun.pendingTest = testIdx;
  gRun.sleepKind = kind;
  gRun.sleepTimerMs = (uint32_t)(timerUs / 1000);
  esp_sleep_enable_timer_wakeup(timerUs);
  con("  ... deep sleep now (timer %lu s%s). Keep the monitor open.\n", (unsigned long)(timerUs / 1000000ULL),
      kind == SLEEP_TIMER ? "" : " = fallback if the wake source never fires");
  Serial.flush();
  delay(50);
  gRun.sleepStartMs = nowMs();
  esp_deep_sleep_start();
}

static const char *causeName(esp_sleep_wakeup_cause_t c) {
  switch (c) {
    case ESP_SLEEP_WAKEUP_TIMER: return "timer";
    case ESP_SLEEP_WAKEUP_EXT0: return "ext0 (GPIO34)";
    case ESP_SLEEP_WAKEUP_EXT1: return "ext1 (GPIO39)";
    case ESP_SLEEP_WAKEUP_TOUCHPAD: return "touch";
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "none (reset)";
    default: return "other";
  }
}

void sleepFinishPending() {
  if (gRun.pendingTest == kNoTest) return;
  esp_sleep_wakeup_cause_t c = esp_sleep_get_wakeup_cause();
  int64_t slept = nowMs() - gRun.sleepStartMs;
  gCurTest = gRun.pendingTest;
  SleepKind k = (SleepKind)gRun.sleepKind;
  gRun.pendingTest = kNoTest;
  gRun.sleepKind = SLEEP_NONE;
  con("\n== %s (after wake): cause %s, slept %lld ms\n", testName(gCurTest), causeName(c), (long long)slept);
  if (c == ESP_SLEEP_WAKEUP_UNDEFINED) {
    report(ST_FAIL, "came back via reset, not a wake");
    return;
  }
  switch (k) {
    case SLEEP_TIMER: {
      bool ok = c == ESP_SLEEP_WAKEUP_TIMER && slept >= 4000 && slept <= 8000;
      report(ok ? ST_PASS : ST_FAIL, "wake %s after %lld ms (5000 armed)", causeName(c), (long long)slept);
      break;
    }
    case SLEEP_DIN:
      report(c == ESP_SLEEP_WAKEUP_EXT0 ? ST_PASS : ST_FAIL, "wake %s after %lld ms", causeName(c), (long long)slept);
      break;
    case SLEEP_KNOB:
      report(c == ESP_SLEEP_WAKEUP_EXT1 ? ST_PASS : ST_FAIL, "wake %s after %lld ms", causeName(c), (long long)slept);
      break;
    case SLEEP_TOUCH:
      report(c == ESP_SLEEP_WAKEUP_TOUCHPAD ? ST_PASS : ST_FAIL, "wake %s after %lld ms", causeName(c),
             (long long)slept);
      break;
    default:
      report(ST_FAIL, "unknown pending sleep kind %u", (unsigned)k);
  }
}

void tSleepTimer() { sleepNow(SLEEP_TIMER, 5ULL * 1000000ULL, gCurTest); }

static bool ready(const char *how) {
  con("  The board will deep-sleep (rails off) and must wake when you %s within 30 s.\n", how);
  Answer a = askYN("Ready?");
  if (a != ANS_YES) {
    report(ST_SKIP, "operator not ready");
    return false;
  }
  return true;
}

void tSleepDin() {
  pinMode(PIN_DIGITAL_IN, INPUT);
  delay(5);
  if (digitalRead(PIN_DIGITAL_IN)) {
    report(ST_FAIL, "GPIO34 HIGH (active) before sleep: can't arm ext0");
    return;
  }
  con("  The TTP223 must be powered from J22 (always-on 3V3, v4.1+): J10.2 is off in deep sleep.\n");
  if (!ready("TAP the digital touch sensor")) return;
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_34, 1);
  sleepNow(SLEEP_DIN, 30ULL * 1000000ULL, gCurTest);
}

void tSleepKnob() {
  pinMode(PIN_KNOB_BTN, INPUT);
  delay(5);
  if (!digitalRead(PIN_KNOB_BTN)) {
    con("  pull-up on board %s: %s\n", boardName(gSet.board), knobPullHint(gSet.board));
    report(ST_FAIL, "GPIO39 LOW before sleep (pressed / no pull-up): can't arm ext1");
    return;
  }
  if (!ready("PRESS the knob button")) return;
  esp_sleep_enable_ext1_wakeup(1ULL << PIN_KNOB_BTN, ESP_EXT1_WAKEUP_ALL_LOW);
  sleepNow(SLEEP_KNOB, 30ULL * 1000000ULL, gCurTest);
}

void tSleepTouch() {
  // 1.3.0: never touchRead GPIO15 on v4.5 (it is the USB sense there).
  if (!revHasTouchPad(gSet.board)) {
    report(ST_SKIP, "board %s: no touch pad; TTP223 wake = sleep_din", boardName(gSet.board));
    return;
  }
  // Best effort, like the products: on classic ESP32 the Arduino 3.3 core
  // ignores the threshold argument and wakes ~1.5 % below the reading of the
  // FIRST touchRead() of the boot (its benchmark).
  uint32_t base = 0;
  for (int i = 0; i < 16; i++) {
    base += touchRead(PIN_TOUCH);
    delay(10);
  }
  base /= 16;
  con("  untouched %lu (wake threshold set by the core's benchmark)\n", (unsigned long)base);
  if (!ready("TOUCH the capacitive pad")) return;
  touchSleepWakeUpEnable(PIN_TOUCH, (touch_value_t)(base * 9 / 10));
  sleepNow(SLEEP_TOUCH, 30ULL * 1000000ULL, gCurTest);
}
