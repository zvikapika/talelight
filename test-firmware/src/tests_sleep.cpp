// Deep sleep + wake tests. The pending test lives in RTC memory (gRun), so
// after the wake setup() completes it and `all` carries on.
// 1.4.0: `levels` (rail-off GPIO39 / GPIO34 / VCC_SW, v4.5 review S1) and
// `sleep` (ext1 knob + ext0 TTP223 armed together, as the products sleep: a
// quiet round that must end on the timer, then one round per wake source;
// an ext wake within kWakeLoopMs of sleep entry = wake-loop FAIL).
#include "hwtest.h"
#include <esp_sleep.h>
#include <sys/time.h>
#include <driver/rtc_io.h>

using namespace hwt;

void i2cRelease();   // tests_core.cpp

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

static WakeCause wakeCause(esp_sleep_wakeup_cause_t c) {
  switch (c) {
    case ESP_SLEEP_WAKEUP_UNDEFINED: return WC_UNDEF;
    case ESP_SLEEP_WAKEUP_TIMER: return WC_TIMER;
    case ESP_SLEEP_WAKEUP_EXT0: return WC_EXT0;
    case ESP_SLEEP_WAKEUP_EXT1: return WC_EXT1;
    default: return WC_OTHER;
  }
}

// ── Rail-off levels (1.4.0, S1) ─────────────────────────────────────────────
// The deep-sleep state as far as an awake MCU can reproduce it: rail off,
// every pin that could feed VCC_SW released (as sleepNow / the products'
// bus_park leave them). GPIO34/39 have no internal pulls, so what they read
// here is what the board itself holds them at in deep sleep.
void parkPinsRailOff() {
  railOff();
  i2cRelease();
  for (uint8_t p : {PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK, PIN_ENC_A, PIN_ENC_B, PIN_I2S_BCLK, PIN_I2S_LRCK, PIN_I2S_DOUT})
    pinMode(p, INPUT);
  rtc_gpio_deinit(GPIO_NUM_34);   // after a deep-sleep wake they may still be RTC-muxed
  rtc_gpio_deinit(GPIO_NUM_39);
  pinMode(PIN_DIGITAL_IN, INPUT);
  pinMode(PIN_KNOB_BTN, INPUT);
}

static uint32_t sLevelsDecayMs = 0;
static void measureLevels(SleepLevels &l) {
  parkPinsRailOff();
  const uint32_t t0 = millis();
  if (revPullupsOnVccSw(gSet.board)) {   // v4.5: let VCC_SW bleed down (as `i2c` does), up to 5 s
    uint32_t v;
    while ((v = readVccSwLowMvPub()) >= kVccSwOffV45MaxMv && millis() - t0 < 5000) delay(20);
    l.vccSwMv = v >= 1100 ? (int)readVccSwMv() : (int)v;
  } else {
    delay(300);
    l.vccSwMv = (int)readVccSwMv();
  }
  sLevelsDecayMs = millis() - t0;
  l.n = 100;
  l.g39Highs = l.g34Highs = 0;
  for (int i = 0; i < l.n; i++) {
    l.g39Highs += digitalRead(PIN_KNOB_BTN);
    l.g34Highs += digitalRead(PIN_DIGITAL_IN);
    delay(1);
  }
  l.g39Mv = readAdc1PinMv(PIN_KNOB_BTN);
  l.g34Mv = readAdc1PinMv(PIN_DIGITAL_IN);
}

static void printLevels(const SleepLevels &l) {
  const int lo = kVddNomMv / 4, hi = kVddNomMv * 3 / 4;
  con("  INFO rail OFF, pins parked (%lu ms): VIL %d / VIH %d mV (0.25 / 0.75 x %d mV nominal VDD)\n",
      (unsigned long)sLevelsDecayMs, lo, hi, kVddNomMv);
  con("  INFO GPIO39 knob   %4d mV %-3s  digital %3d/%d HIGH  (%s)\n", l.g39Mv, bandName(levelBand(l.g39Mv, kVddNomMv)),
      l.g39Highs, l.n, knobPullHint(gSet.board));
  con("  INFO GPIO34 TTP223 %4d mV %-3s  digital %3d/%d HIGH  (%s)\n", l.g34Mv, bandName(levelBand(l.g34Mv, kVddNomMv)),
      l.g34Highs, l.n, ttpPowerHint(gSet.board));
  con("  INFO VCC_SW (R6/GPIO36) %d mV%s\n", l.vccSwMv,
      revPullupsOnVccSw(gSet.board) ? " (v4.5: < 100 expected; S1: a screen module's SW pull-up can feed it via R10)"
                                    : " (before v4.5: back-powered via SDA/SCL, not judged)");
}

void tLevels() {
  SleepLevels l;
  measureLevels(l);
  printLevels(l);
  char why[112];
  const Verdict v = evalSleepLevels(gSet.board, gSet.profile == PROF_TALELIGHT, l, why, sizeof why);
  if (why[0]) con("  WARN %s\n", why);
  if (gSet.profile == PROF_TALELIGHT && revPullFit(gSet.board) == PULL_SOLDER_3PAD)
    con("  S1 (v4.5 review; amendment 3: R10 10K -> 2.2K): run this on the TaleLight build WITH the real screen module\n"
        "  on J9. Expected GPIO39 ~2.70-2.76 V against a 10K module pull-up (HIGH, > 2.5 V wanted); mid-rail means the\n"
        "  module's own SW pull-up is below ~6.6K. The ~0.27 mA through R10 -> module also lifts VCC_SW: judge B1\n"
        "  (VCC_SW < 100 mV) on a board without the knob module.\n");
  else if (gSet.profile == PROF_TALELIGHT)
    con("  S1: run this on the TaleLight build WITH the real screen module on J9; GPIO39 must be > 2.5 V.\n");
  report(v.status, "%s", v.text);
}

// ── `sleep` (1.4.0): both wake sources armed, one round per source ─────────
static const char *const kRoundName[3] = {"quiet", "knob", "TTP223"};
// gAutoOnly is set by runAll(), which runs only AFTER sleepFinishPending() on a wake.
static bool autoRun() { return gAutoOnly || gRun.mode == RUN_AUTO; }

static void dualArm() {
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  if (gRun.dualArmed & 1) esp_sleep_enable_ext0_wakeup(GPIO_NUM_34, 1);
  if (gRun.dualArmed & 2) esp_sleep_enable_ext1_wakeup(1ULL << PIN_KNOB_BTN, ESP_EXT1_WAKEUP_ALL_LOW);
}

static void dualStartRound(uint8_t r) {
  gRun.dualRound = r;
  gRun.dualTodo &= (uint8_t)~(1u << r);
  dualArm();
  sleepNow(SLEEP_DUAL, r == WE_QUIET ? (uint64_t)kQuietSleepMs * 1000ULL : 30ULL * 1000000ULL, gCurTest);
}

// Prompt for round r; false = operator not ready (the round is SKIP).
static bool dualPrompt(uint8_t r) {
  if (autoRun()) return r == WE_QUIET;
  if (r == WE_QUIET)
    con("  Round quiet: deep sleep %lu s with %s armed. Hands OFF the knob and the TTP223: it must wake on the TIMER.\n",
        (unsigned long)(kQuietSleepMs / 1000), (gRun.dualArmed & 3) == 3 ? "ext0 GPIO34 + ext1 GPIO39" : (gRun.dualArmed & 1) ? "ext0 GPIO34" : "ext1 GPIO39");
  else
    con("  Round %s: after 'deep sleep now', count to 3, then %s (within 30 s). Both sources stay armed.\n",
        kRoundName[r], r == WE_KNOB ? "PRESS the knob button" : "TAP the TTP223");
  Answer a = askYN("Ready?");
  if (a == ANS_YES) return true;
  gRun.dualSt[r] = ST_SKIP;
  snprintf(gRun.dualTxt[r], sizeof gRun.dualTxt[r], "%s: skipped", kRoundName[r]);
  return false;
}

// Runs the next pending round (never returns) or, when none is left,
// reports the combined result.
static void dualNext() {
  for (uint8_t r = 0; r < 3; r++) {
    if (!(gRun.dualTodo & (1u << r))) continue;
    if (gAbort || !dualPrompt(r)) {
      gRun.dualTodo &= (uint8_t)~(1u << r);
      if (gAbort && gRun.dualSt[r] == ST_NONE) {
        gRun.dualSt[r] = ST_SKIP;
        snprintf(gRun.dualTxt[r], sizeof gRun.dualTxt[r], "%s: aborted", kRoundName[r]);
      }
      continue;
    }
    dualStartRound(r);
  }
  Status s = ST_NONE;
  char txt[96] = "";
  const char *firstBad = nullptr;
  for (uint8_t r = 0; r < 3; r++) {
    if (gRun.dualSt[r] == ST_NONE) continue;
    s = s == ST_NONE ? (Status)gRun.dualSt[r] : worse(s, (Status)gRun.dualSt[r]);
    const size_t l = strlen(txt);
    snprintf(txt + l, sizeof txt - l, "%s%s %s", l ? ", " : "", kRoundName[r], statusName((Status)gRun.dualSt[r]));
    if (!firstBad && (gRun.dualSt[r] == ST_FAIL || gRun.dualSt[r] == ST_WARN)) firstBad = gRun.dualTxt[r];
    con("     %-6s %-4s %s\n", kRoundName[r], statusName((Status)gRun.dualSt[r]), gRun.dualTxt[r]);
  }
  if (firstBad) {
    const size_t l = strlen(txt);
    snprintf(txt + l, sizeof txt - l, "; %s", firstBad);
  }
  if (s == ST_NONE) s = ST_SKIP;
  if (s == ST_PASS && !autoRun() && gSet.profile == PROF_TALELIGHT && gRun.dualSt[WE_KNOB] != ST_PASS) s = ST_WARN;
  if (s == ST_PASS && !autoRun() && gRun.dualSt[WE_TOUCH] != ST_PASS) s = ST_WARN;
  report(s, "%s", txt);
}

static void dualFinish(esp_sleep_wakeup_cause_t c, int64_t slept) {
  const uint8_t r = gRun.dualRound < 3 ? gRun.dualRound : 0;
  WakeCause wc = wakeCause(c);
  if (wc == WC_EXT1 && !(esp_sleep_get_ext1_wakeup_status() & (1ULL << PIN_KNOB_BTN))) wc = WC_OTHER;
  parkPinsRailOff();
  con("     after wake: GPIO39 %s, GPIO34 %s\n", digitalRead(PIN_KNOB_BTN) ? "HIGH" : "LOW",
      digitalRead(PIN_DIGITAL_IN) ? "HIGH" : "LOW");
  const Verdict v = evalWake((WakeExpect)r, wc, slept, gRun.sleepTimerMs);
  gRun.dualSt[r] = v.status;
  snprintf(gRun.dualTxt[r], sizeof gRun.dualTxt[r], "%s", v.text);
  con("  round %s: %s  %s\n", kRoundName[r], statusName(v.status), v.text);
  if (v.status == ST_FAIL && wc != WC_TIMER && slept < kWakeLoopMs)
    con("  A wake this fast is a wake-loop in the products: the pin was already at its wake level at sleep entry.\n");
  dualNext();
}

void tSleep() {
  memset(gRun.dualSt, 0, sizeof gRun.dualSt);
  memset(gRun.dualTxt, 0, sizeof gRun.dualTxt);
  SleepLevels l;
  measureLevels(l);
  printLevels(l);
  char why[112];
  evalSleepLevels(gSet.board, gSet.profile == PROF_TALELIGHT, l, why, sizeof why);
  if (why[0]) con("  WARN %s\n", why);
  const bool knob = gSet.profile == PROF_TALELIGHT;
  const bool ext0 = l.g34Highs == 0;              // TTP223 idle LOW: ext0 (HIGH) armable
  const bool ext1 = knob && l.g39Highs == l.n;     // knob idle HIGH: ext1 (all-low) armable
  gRun.dualArmed = (ext0 ? 1 : 0) | (ext1 ? 2 : 0);
  gRun.dualTodo = 0;
  if (!ext0) {
    gRun.dualSt[WE_TOUCH] = ST_FAIL;
    snprintf(gRun.dualTxt[WE_TOUCH], sizeof gRun.dualTxt[WE_TOUCH], "GPIO34 HIGH %d/%d at entry: no ext0", l.g34Highs, l.n);
    con("  GPIO34 is not LOW with the rail off: ext0 would wake at once, not armed. %s\n", ttpPowerHint(gSet.board));
  } else if (!autoRun()) {
    gRun.dualTodo |= 1u << WE_TOUCH;
  }
  if (knob && !ext1) {
    gRun.dualSt[WE_KNOB] = ST_FAIL;
    snprintf(gRun.dualTxt[WE_KNOB], sizeof gRun.dualTxt[WE_KNOB], "GPIO39 HIGH %d/%d at entry: no ext1", l.g39Highs, l.n);
    con("  GPIO39 is not HIGH with the rail off: the knob wake is not armed (as the products refuse to). %s\n",
        knobPullHint(gSet.board));
  } else if (knob && !autoRun()) {
    gRun.dualTodo |= 1u << WE_KNOB;
  }
  if (!gRun.dualArmed) {
    report(ST_FAIL, "no wake source armable: GPIO34 %d/%d HIGH, GPIO39 %d/%d HIGH", l.g34Highs, l.n, l.g39Highs, l.n);
    return;
  }
  gRun.dualTodo |= 1u << WE_QUIET;
  con("  Armed together like the products: %s%s%s. A wake within %ld ms of sleep entry = wake-loop (FAIL).\n",
      ext0 ? "ext0 GPIO34 HIGH (TTP223)" : "", ext0 && ext1 ? " + " : "", ext1 ? "ext1 GPIO39 LOW (knob)" : "",
      (long)kWakeLoopMs);
  dualNext();   // never returns while a round is left to run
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
  if (c == ESP_SLEEP_WAKEUP_UNDEFINED && k != SLEEP_DUAL) {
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
    case SLEEP_DUAL:
      dualFinish(c, slept);   // may sleep again (next round): then never returns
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
  parkPinsRailOff();
  delay(5);
  if (digitalRead(PIN_DIGITAL_IN)) {
    report(ST_FAIL, "GPIO34 HIGH (active) before sleep: can't arm ext0");
    return;
  }
  // 1.4.0: per revision (v4.5: J10.2 = TOUCH34_PWR via JP5, VCC as shipped; up to v4.4: wire it to J22).
  con("  TTP223 supply: %s\n", ttpPowerHint(gSet.board));
  if (!ready("TAP the digital touch sensor")) return;
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(GPIO_NUM_34, 1);
  sleepNow(SLEEP_DIN, 30ULL * 1000000ULL, gCurTest);
}

void tSleepKnob() {
  parkPinsRailOff();
  delay(5);
  if (!digitalRead(PIN_KNOB_BTN)) {
    con("  pull-up on board %s: %s\n", boardName(gSet.board), knobPullHint(gSet.board));
    report(ST_FAIL, "GPIO39 LOW before sleep (pressed / no pull-up): can't arm ext1");
    return;
  }
  if (!ready("PRESS the knob button")) return;
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext1_wakeup(1ULL << PIN_KNOB_BTN, ESP_EXT1_WAKEUP_ALL_LOW);
  sleepNow(SLEEP_KNOB, 30ULL * 1000000ULL, gCurTest);
}

void tSleepTouch() {
  // 1.3.0: never touchRead GPIO15 on v4.5 (it is the USB sense there).
  if (!revHasTouchPad(gSet.board)) {
    report(ST_SKIP, "board %s: no touch pad; TTP223 wake = sleep / sleep_din", boardName(gSet.board));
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
