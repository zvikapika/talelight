// Host-side tests for FW 3.7.44: audio power sequencing around the peripheral
// rail for PCB soundapp v4.3's RC mute (src/rail_seq.cpp) --
// pio test -e native -f test_rail_seq
//
// A recorder RailHw with a fake millisecond clock logs every step; an RC model
// of the v4.3 /MUTE_N network (R19 100K from VCC_SW, C15 1 uF, R20 1M to GND,
// D1 + R22 100R to POWER_CTRL; the soundapp v4.3 PCB change notes) driven
// by the recorded POWER_CTRL waveform (20 kHz PWM ramp included) gives the
// moments the amp's SHDN and the DAC's XSMT release.
#include <unity.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "rail_seq.h"

// ── recorder ────────────────────────────────────────────────────────────────
enum Op {
  OP_DELAY, OP_PWM_BEGIN, OP_PWM_WRITE, OP_PWM_END_HIGH, OP_PIN_HIGH, OP_PIN_LOW, OP_PIN_RELEASE,
  OP_BROWNOUT, OP_LED_FORCE, OP_STAGE, OP_I2S_START, OP_I2S_STOP, OP_FADE_STOP, OP_ON_STEP, OP_PARK,
};
struct Ev { double tMs; Op op; uint32_t arg; };

struct Rec {
  double now = 0;            // ms
  std::vector<Ev> ev;
  bool pwmOk = true;
  bool i2s = false;          // driver installed
  bool playing = false;
  double i2sStartCostMs = 1.0;   // i2s_driver_install + set_pin + zero
  double fadeCostMs = 216.0;     // 30 ms fade + 186 ms ring play-out
  void log(Op op, uint32_t a = 0) { ev.push_back({now, op, a}); }
};
static Rec R;

static uint32_t rNow(void *) { return (uint32_t)R.now; }
static void rDelay(void *, uint32_t ms) { R.log(OP_DELAY, ms); R.now += ms; }
static bool rPwmBegin(void *, uint32_t d) { R.log(OP_PWM_BEGIN, d); return R.pwmOk; }
static void rPwmWrite(void *, uint32_t d) { R.log(OP_PWM_WRITE, d); }
static void rPwmEndHigh(void *) { R.log(OP_PWM_END_HIGH); }
static void rPinHigh(void *) { R.log(OP_PIN_HIGH); }
static void rPinLow(void *) { R.log(OP_PIN_LOW); }
static void rPinRelease(void *) { R.log(OP_PIN_RELEASE); }
static void rBrownout(void *, uint32_t ms) { R.log(OP_BROWNOUT, ms); }
static void rLedForce(void *) { R.log(OP_LED_FORCE); }
static void rStage(void *, RailStage s) { R.log(OP_STAGE, s); }
static bool rI2sOn(void *) { return R.i2s; }
static bool rI2sStart(void *) { R.log(OP_I2S_START); R.now += R.i2sStartCostMs; R.i2s = true; return true; }
static bool rPlaying(void *) { return R.playing; }
static void rFadeStop(void *, uint32_t ms) { R.log(OP_FADE_STOP, ms); R.now += R.fadeCostMs; R.playing = false; }
static void rI2sStop(void *) { R.log(OP_I2S_STOP); R.i2s = false; }
static void rPark(void *) { R.log(OP_PARK); }   // 3.7.61
static void onStep() { R.log(OP_ON_STEP); R.now += 0.6; }   // one 16-px frame

static const RailHw HW = {nullptr,   rNow,     rDelay,     rPwmBegin, rPwmWrite, rPwmEndHigh,
                          rPinHigh,  rPinLow,  rPinRelease, rBrownout, rLedForce, rStage,
                          rI2sOn,    rI2sStart, rPlaying,  rFadeStop, rI2sStop,  rPark};

// The firmware's values (constants.h).
static const RailTiming T = {150, 75, 1023, 1500, 20, 30, 50, 40, 5};

static void reset() { R = Rec(); }
static int find(Op op, int from = 0) {
  for (int i = from; i < (int)R.ev.size(); i++)
    if (R.ev[i].op == op) return i;
  return -1;
}
static int count(Op op) {
  int n = 0;
  for (auto &e : R.ev) n += e.op == op;
  return n;
}

// ── v4.3 mute network model ────────────────────────────────────────────────
// POWER_CTRL waveform from the recorded events: off until pwmBegin, then the
// recorded duty at 20 kHz, HIGH after pwmEndHigh / pinHigh, LOW (driven) after
// pinLow, floating after pinRelease. VCC_SW is taken as fully up (3.3 V) from
// the first PWM pulse: the worst case (fastest un-mute). D1 is a Schottky
// modelled as 0.25 V + R22; when the pin floats D1 cannot sink.
struct MuteTimes { double shdnMs = -1, xsmtMs = -1, below04AfterLowMs = -1; double vAtEnd = 0; };
static MuteTimes simulateMute(double untilMs) {
  const double R19 = 100e3, R20 = 1e6, R22 = 100, C = 1e-6, VSW = 3.3, VF = 0.25, PERIOD_US = 50;
  enum { OFF, PWM, HIGH_, LOW_, FLOAT_ } mode = OFF;
  double duty = 0, segT0 = 0, lowAt = -1;
  bool railUp = false;
  size_t k = 0;
  double v = 0;
  MuteTimes m;
  const double dtUs = 0.5;
  for (double tUs = 0; tUs < untilMs * 1000; tUs += dtUs) {
    const double tMs = tUs / 1000;
    while (k < R.ev.size() && R.ev[k].tMs <= tMs) {
      const Ev &e = R.ev[k++];
      switch (e.op) {
        case OP_PWM_BEGIN: mode = PWM; duty = e.arg / 1023.0; segT0 = tUs; railUp = true; break;
        case OP_PWM_WRITE: duty = e.arg / 1023.0; break;
        case OP_PWM_END_HIGH: case OP_PIN_HIGH: mode = HIGH_; railUp = true; break;
        case OP_PIN_LOW: mode = LOW_; lowAt = tMs; break;
        case OP_PIN_RELEASE: mode = FLOAT_; break;
        default: break;
      }
    }
    bool pinHigh = mode == HIGH_ || (mode == PWM && fmod(tUs - segT0, PERIOD_US) < duty * PERIOD_US);
    bool pinDrivenLow = mode == LOW_ || (mode == PWM && !pinHigh) || mode == OFF;
    double vsw = (railUp && mode != LOW_ && mode != FLOAT_) ? VSW : 0;   // rail collapse: ignored (D1 dominates)
    double i = (vsw - v) / R19 - v / R20;
    if (pinDrivenLow && v > VF) i -= (v - VF) / R22;
    v += i / C * dtUs * 1e-6;
    if (v < 0) v = 0;
    if (m.shdnMs < 0 && v >= 1.4) m.shdnMs = tMs;    // PAM8403 SHDN typ. switch point (VIH min 1.5 V)
    if (m.xsmtMs < 0 && v >= 2.31) m.xsmtMs = tMs;   // PCM5102A XSMT VIH = 0.7 x DVDD
    if (lowAt >= 0 && m.below04AfterLowMs < 0 && v <= 0.4) m.below04AfterLowMs = tMs - lowAt;
  }
  m.vAtEnd = v;
  return m;
}

static double muteAt(double tMs) {   // /MUTE_N at tMs (same model)
  MuteTimes m = simulateMute(tMs);
  return m.vAtEnd;
}

// ── switch-on ───────────────────────────────────────────────────────────────
void test_on_order_keeps_3722_ramp_and_led(void) {
  reset();
  bool on = false;
  RailOnResult r = railSeqOn(HW, T, on, onStep);
  TEST_ASSERT_TRUE(on);
  TEST_ASSERT_FALSE(r.already);
  TEST_ASSERT_TRUE(r.pwm);
  // brownout hold for ramp + settle is the very first step, before any pulse
  TEST_ASSERT_EQUAL(OP_BROWNOUT, R.ev[0].op);
  TEST_ASSERT_EQUAL_UINT32(150 + 1500, R.ev[0].arg);
  TEST_ASSERT_EQUAL(OP_STAGE, R.ev[1].op);
  TEST_ASSERT_EQUAL_UINT32(RAIL_STAGE_ON, R.ev[1].arg);
  TEST_ASSERT_EQUAL(OP_PWM_BEGIN, R.ev[2].op);
  TEST_ASSERT_EQUAL_UINT32(0, R.ev[2].arg);
  // 75 steps of 2 ms, rising to full duty
  TEST_ASSERT_EQUAL(75, count(OP_PWM_WRITE));
  uint32_t last = 0;
  for (auto &e : R.ev)
    if (e.op == OP_PWM_WRITE) { TEST_ASSERT_TRUE(e.arg > last); last = e.arg; }
  TEST_ASSERT_EQUAL_UINT32(1023, last);
  const int end = find(OP_PWM_END_HIGH);
  TEST_ASSERT_TRUE(end > 0);
  TEST_ASSERT_TRUE(fabs((R.ev[end].tMs) - (150.0)) < 1e-6);
  // then: settle hold, LED re-send -- as in 3.7.22/3.7.41
  TEST_ASSERT_EQUAL(OP_BROWNOUT, R.ev[end + 1].op);
  TEST_ASSERT_EQUAL_UINT32(1500, R.ev[end + 1].arg);
  TEST_ASSERT_EQUAL(OP_LED_FORCE, R.ev[end + 2].op);
  // 3.7.44: I2S silence at once, inside the LED settle wait...
  TEST_ASSERT_EQUAL(OP_I2S_START, R.ev[end + 3].op);
  TEST_ASSERT_TRUE(fabs(R.ev[end + 3].tMs - 150.0) < 1e-6);
  TEST_ASSERT_EQUAL(OP_DELAY, R.ev[end + 4].op);
  TEST_ASSERT_EQUAL_UINT32(19, R.ev[end + 4].arg);   // 20 ms minus the 1 ms install
  // ...so the lamp frame still goes out 20 ms after fully on (3.7.22)
  TEST_ASSERT_EQUAL(OP_ON_STEP, R.ev[end + 5].op);
  TEST_ASSERT_TRUE(fabs(R.ev[end + 5].tMs - 170.0) < 1e-6);
  TEST_ASSERT_EQUAL(OP_STAGE, R.ev[end + 6].op);
  TEST_ASSERT_EQUAL_UINT32(RAIL_STAGE_ON_DONE, R.ev[end + 6].arg);
  TEST_ASSERT_EQUAL((int)R.ev.size(), end + 7);
  TEST_ASSERT_EQUAL(1, count(OP_I2S_START));
  TEST_ASSERT_EQUAL(0, count(OP_I2S_STOP));
}

// Card requirement: I2S silence within ~100 ms of GPIO27 going (steadily)
// high; never before the rail is fully on.
void test_on_i2s_silence_within_100ms(void) {
  for (int withStep = 0; withStep < 2; withStep++) {
    reset();
    bool on = false;
    RailOnResult r = railSeqOn(HW, T, on, withStep ? onStep : nullptr);
    const int end = find(OP_PWM_END_HIGH), i2s = find(OP_I2S_START);
    TEST_ASSERT_TRUE(i2s > end);
    const double after = R.ev[i2s].tMs - R.ev[end].tMs;
    printf("  rail on (%s): ramp %u ms, I2S silence at +%.1f ms after fully on, %.1f ms after the first pulse\n",
           withStep ? "touch wake, lamp frame" : "no LED step", r.rampMs, after, R.ev[i2s].tMs);
    TEST_ASSERT_TRUE(after <= 100.0);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)after, r.i2sAfterMs);
    TEST_ASSERT_TRUE(after == 0.0);   // no wait in front of it on either path
  }
}

// The real point of (1): clocks + zeros reach the DAC before the v4.3 mute
// network releases the amp (SHDN) and the DAC (XSMT).
void test_on_i2s_before_v43_unmute(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, onStep);
  const double rampEnd = R.ev[find(OP_PWM_END_HIGH)].tMs, i2s = R.ev[find(OP_I2S_START)].tMs;
  MuteTimes m = simulateMute(rampEnd + 400);
  printf("  v4.3 model: /MUTE_N %.2f V at the end of the ramp\n", muteAt(rampEnd));
  printf("  v4.3 model: SHDN releases at %.1f ms (+%.1f after ramp end), XSMT at %.1f ms (+%.1f); I2S at %.1f ms\n",
         m.shdnMs, m.shdnMs - rampEnd, m.xsmtMs, m.xsmtMs - rampEnd, i2s);
  TEST_ASSERT_TRUE(m.shdnMs > 0 && m.xsmtMs > 0);
  // the PWM low phases keep /MUTE_N discharged: nothing releases during the ramp
  TEST_ASSERT_TRUE(m.shdnMs > rampEnd);
  TEST_ASSERT_TRUE(muteAt(rampEnd) < 0.6);   // the Schottky floor (~VF), far below SHDN VIH min 1.5 V
  TEST_ASSERT_TRUE(i2s < m.shdnMs - 30);   // >= 30 ms of zeros before the amp wakes
  TEST_ASSERT_TRUE(i2s < m.xsmtMs - 100);  // >= 100 ms before the DAC un-mutes
  // sanity of the model against CHANGES.md (57 ms typ SHDN, ~135 ms XSMT)
  TEST_ASSERT_TRUE(m.shdnMs - rampEnd > 40 && m.shdnMs - rampEnd < 70);
  TEST_ASSERT_TRUE(m.xsmtMs - rampEnd > 115 && m.xsmtMs - rampEnd < 145);
}

void test_on_hard_switch_fallback(void) {
  reset();
  R.pwmOk = false;
  bool on = false;
  RailOnResult r = railSeqOn(HW, T, on, nullptr);
  TEST_ASSERT_FALSE(r.pwm);
  TEST_ASSERT_EQUAL(0, count(OP_PWM_WRITE));
  const int hi = find(OP_PIN_HIGH), i2s = find(OP_I2S_START);
  TEST_ASSERT_TRUE(hi >= 0 && i2s > hi);
  TEST_ASSERT_TRUE(on);
}

// Rail-on never happens with the I2S already streaming: a driver still
// installed (no path leaves one) is stopped before the first pulse.
void test_on_stops_stray_i2s_before_rail(void) {
  reset();
  R.i2s = true;
  bool on = false;
  RailOnResult r = railSeqOn(HW, T, on, nullptr);
  TEST_ASSERT_TRUE(r.i2sWasOn);
  const int stop = find(OP_I2S_STOP), begin = find(OP_PWM_BEGIN), start = find(OP_I2S_START);
  TEST_ASSERT_TRUE(stop >= 0 && stop < begin && begin < start);
  TEST_ASSERT_EQUAL(0, stop);
}

void test_on_already_on_only_reasserts(void) {
  reset();
  bool on = true;
  RailOnResult r = railSeqOn(HW, T, on, onStep);
  TEST_ASSERT_TRUE(r.already);
  TEST_ASSERT_EQUAL(1, (int)R.ev.size());
  TEST_ASSERT_EQUAL(OP_PIN_HIGH, R.ev[0].op);
}

// ── switch-off (deep sleep) ─────────────────────────────────────────────────
void test_off_playing_fades_and_stops_before_low(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, onStep);
  R.ev.clear();
  R.playing = true;
  RailOffResult r = railSeqOff(HW, T, on, true);
  TEST_ASSERT_FALSE(on);
  TEST_ASSERT_TRUE(r.faded && r.i2sWasOn && r.wasOn);
  const int fade = find(OP_FADE_STOP), stop = find(OP_I2S_STOP), low = find(OP_PIN_LOW), rel = find(OP_PIN_RELEASE);
  TEST_ASSERT_EQUAL(0, fade);
  TEST_ASSERT_EQUAL_UINT32(30, R.ev[fade].arg);
  TEST_ASSERT_TRUE(fade < stop && stop < low && low < rel);
  // >= 20 ms of zeros after the fade has played, before the clocks stop
  TEST_ASSERT_TRUE(R.ev[stop].tMs - (R.ev[fade].tMs + R.fadeCostMs) >= 20.0);
  // clocks stopped AUDIO_RAIL_OFF_QUIET_MS before POWER_CTRL goes low
  TEST_ASSERT_TRUE(fabs((R.ev[low].tMs - R.ev[stop].tMs) - (40.0)) < 1e-6);
  // driven LOW >= 1 ms (5) before it is released
  TEST_ASSERT_TRUE(R.ev[rel].tMs - R.ev[low].tMs >= 1.0);
  TEST_ASSERT_TRUE(fabs((R.ev[rel].tMs - R.ev[low].tMs) - (5.0)) < 1e-6);
  const int st = find(OP_STAGE);
  TEST_ASSERT_TRUE(st >= 0 && st < low);
  TEST_ASSERT_EQUAL_UINT32(RAIL_STAGE_OFF, R.ev[st].arg);
  TEST_ASSERT_EQUAL(OP_LED_FORCE, R.ev.back().op);
}

void test_off_idle_i2s_quiets_without_fade(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, nullptr);
  R.ev.clear();
  RailOffResult r = railSeqOff(HW, T, on, true);
  TEST_ASSERT_FALSE(r.faded);
  TEST_ASSERT_EQUAL(-1, find(OP_FADE_STOP));
  const int stop = find(OP_I2S_STOP), low = find(OP_PIN_LOW);
  TEST_ASSERT_TRUE(stop >= 0 && stop < low);
  TEST_ASSERT_TRUE(fabs(R.ev[stop].tMs - R.ev[0].tMs - 50.0) < 1e-6);   // zeros since the call
  TEST_ASSERT_EQUAL_UINT32(90, r.quietMs);
  TEST_ASSERT_EQUAL_UINT32(95, r.totalMs);
}

// False wake / timer path before the rail: just LOW -> INPUT, no waiting.
void test_off_never_on_is_instant(void) {
  reset();
  bool on = false;
  RailOffResult r = railSeqOff(HW, T, on, true);
  TEST_ASSERT_FALSE(r.wasOn);
  TEST_ASSERT_EQUAL_UINT32(0, r.totalMs);
  TEST_ASSERT_EQUAL(0, count(OP_DELAY));
  TEST_ASSERT_EQUAL(0, count(OP_STAGE));
  TEST_ASSERT_EQUAL(OP_PARK, R.ev[0].op);   // 3.7.61: pins parked even if the rail was never on
  TEST_ASSERT_EQUAL(OP_PIN_LOW, R.ev[1].op);
  TEST_ASSERT_EQUAL(OP_PIN_RELEASE, R.ev[2].op);
}

// The v4.3 mute is fully engaged (/MUTE_N < 0.4 V) long before the pin is released.
void test_off_mute_discharged_before_release(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, onStep);
  R.now += 1000;   // awake a while: /MUTE_N settled at ~3.0 V
  railSeqOff(HW, T, on, true);
  const int low = find(OP_PIN_LOW), rel = find(OP_PIN_RELEASE);
  MuteTimes m = simulateMute(R.ev[rel].tMs + 1);
  printf("  v4.3 model: /MUTE_N below 0.4 V %.2f ms after POWER_CTRL LOW (held %.0f ms)\n", m.below04AfterLowMs,
         R.ev[rel].tMs - R.ev[low].tMs);
  TEST_ASSERT_TRUE(m.below04AfterLowMs > 0 && m.below04AfterLowMs < 1.0);
  TEST_ASSERT_TRUE(m.below04AfterLowMs < R.ev[rel].tMs - R.ev[low].tMs);
}

// ── esp_restart() shutdown handler ──────────────────────────────────────────
void test_restart_holds_low_into_reset(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, nullptr);
  R.ev.clear();
  const double t0 = R.now;
  RailOffResult r = railSeqOff(HW, T, on, false);
  TEST_ASSERT_EQUAL(-1, find(OP_PIN_RELEASE));   // stays driven LOW into the reset
  TEST_ASSERT_EQUAL(0, count(OP_STAGE));         // keeps the caller's breadcrumb for ev=crash
  const int stop = find(OP_I2S_STOP), low = find(OP_PIN_LOW);
  TEST_ASSERT_TRUE(stop >= 0 && stop < low);
  // "restart" happens when the handler returns: LOW for >= 1 ms (5) by then
  TEST_ASSERT_TRUE(t0 + r.totalMs - R.ev[low].tMs >= 1.0);
  TEST_ASSERT_TRUE(fabs((t0 + r.totalMs - R.ev[low].tMs) - (5.0)) < 1e-6);
  TEST_ASSERT_FALSE(on);
}

void test_restart_while_playing_fades_first(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, nullptr);
  R.ev.clear();
  R.playing = true;
  railSeqOff(HW, T, on, false);
  TEST_ASSERT_EQUAL(OP_FADE_STOP, R.ev[0].op);
  TEST_ASSERT_TRUE(find(OP_I2S_STOP) < find(OP_PIN_LOW));
}

// Restart with the rail already off (OTA released audio, rail never on):
// just LOW, nothing to wait for.
void test_restart_rail_off_no_wait(void) {
  reset();
  bool on = false;
  RailOffResult r = railSeqOff(HW, T, on, false);
  TEST_ASSERT_EQUAL_UINT32(0, r.totalMs);
  TEST_ASSERT_EQUAL(OP_PARK, R.ev[0].op);
  TEST_ASSERT_EQUAL(OP_PIN_LOW, R.ev[1].op);
  TEST_ASSERT_EQUAL(-1, find(OP_PIN_RELEASE));
}

// 3.7.61 (bus_park.h): on every rail-off path the switched-rail pins are
// parked exactly once, after the I2S driver is gone (its pins are parked) and
// before POWER_CTRL goes LOW (no pin drives a device while its rail falls).
static void checkParkOrder(bool playing, bool release) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, nullptr);
  R.ev.clear();
  R.playing = playing;
  railSeqOff(HW, T, on, release);
  TEST_ASSERT_EQUAL(1, count(OP_PARK));
  const int park = find(OP_PARK), stop = find(OP_I2S_STOP), low = find(OP_PIN_LOW);
  TEST_ASSERT_TRUE(stop >= 0 && stop < park);
  TEST_ASSERT_TRUE(park < low);
  if (playing) TEST_ASSERT_TRUE(find(OP_FADE_STOP) < park);
  // no switch-on step after the park
  for (int i = park; i < (int)R.ev.size(); i++)
    TEST_ASSERT_TRUE(R.ev[i].op != OP_PIN_HIGH && R.ev[i].op != OP_PWM_BEGIN && R.ev[i].op != OP_I2S_START);
}
void test_park_sleep_idle(void) { checkParkOrder(false, true); }
void test_park_sleep_playing(void) { checkParkOrder(true, true); }
void test_park_restart_idle(void) { checkParkOrder(false, false); }
void test_park_restart_playing(void) { checkParkOrder(true, false); }

// Switch-on never parks (re-init happens in the callers after the ramp).
void test_on_never_parks(void) {
  reset();
  bool on = false;
  railSeqOn(HW, T, on, onStep);
  TEST_ASSERT_EQUAL(0, count(OP_PARK));
}

// A whole wake: I2S runs only while the rail is on, every cycle.
void test_cycles_i2s_only_with_rail(void) {
  reset();
  bool on = false;
  for (int c = 0; c < 3; c++) {
    railSeqOn(HW, T, on, c & 1 ? onStep : nullptr);
    TEST_ASSERT_TRUE(R.i2s);
    R.playing = c == 1;
    railSeqOff(HW, T, on, true);
    TEST_ASSERT_FALSE(R.i2s);
  }
  // replay: rail state vs I2S state at every event
  bool rail = false, i2s = false;
  for (auto &e : R.ev) {
    if (e.op == OP_PWM_END_HIGH || e.op == OP_PIN_HIGH) rail = true;
    if (e.op == OP_PIN_LOW) { TEST_ASSERT_FALSE(i2s); rail = false; }
    if (e.op == OP_I2S_START) { TEST_ASSERT_TRUE(rail); i2s = true; }
    if (e.op == OP_I2S_STOP) i2s = false;
  }
  TEST_ASSERT_EQUAL(3, count(OP_I2S_START));
  TEST_ASSERT_EQUAL(3, count(OP_I2S_STOP));
  TEST_ASSERT_EQUAL(1, count(OP_FADE_STOP));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_on_order_keeps_3722_ramp_and_led);
  RUN_TEST(test_on_i2s_silence_within_100ms);
  RUN_TEST(test_on_i2s_before_v43_unmute);
  RUN_TEST(test_on_hard_switch_fallback);
  RUN_TEST(test_on_stops_stray_i2s_before_rail);
  RUN_TEST(test_on_already_on_only_reasserts);
  RUN_TEST(test_off_playing_fades_and_stops_before_low);
  RUN_TEST(test_off_idle_i2s_quiets_without_fade);
  RUN_TEST(test_off_never_on_is_instant);
  RUN_TEST(test_off_mute_discharged_before_release);
  RUN_TEST(test_restart_holds_low_into_reset);
  RUN_TEST(test_restart_while_playing_fades_first);
  RUN_TEST(test_restart_rail_off_no_wait);
  RUN_TEST(test_cycles_i2s_only_with_rail);
  RUN_TEST(test_park_sleep_idle);
  RUN_TEST(test_park_sleep_playing);
  RUN_TEST(test_park_restart_idle);
  RUN_TEST(test_park_restart_playing);
  RUN_TEST(test_on_never_parks);
  return UNITY_END();
}
