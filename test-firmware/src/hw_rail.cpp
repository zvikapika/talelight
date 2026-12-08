// POWER_CTRL (GPIO27) rail switching, modelled on TaleLight-nextgen 3.7.44
// (rail_power.cpp / rail_seq.cpp / brownout_guard.cpp), reduced to what a
// bench test needs. 1.2.0: compared step by step with TaleLight 3.7.59 and
// TalkieClockie 1.9.86 / 1.9.90 (README "Rail soft start"). The default
// (1.2.2) is TalkieClockie 1.9.90's sequence = TaleLight's with a 75 ms ramp
// (up to 1.2.1: TaleLight's 150 ms):
//   I2S driver stopped + I2S pins undriven (TalkieClockie 1.9.86)
//   -> brownout detector off for ramp + 1500 ms
//   -> LEDC 20 kHz, 10 bit, duty 0 -> 1023 in 75 steps over 75 ms (1 ms/step)
//   -> GPIO latch HIGH, LEDC detached, plain OUTPUT HIGH
//   -> brownout hold restarted: 1500 ms from "fully on"
//   -> I2S silence (when asked) at once, first LED frame 20 ms after fully on.
// `ramp <ms>` / `rail on <ms>` / `railhz <hz>` / `bo hold|keep` change the
// ramp, PWM frequency and brownout hold for experiments (RAM only: a reset
// goes back to the product values).
#include "hwtest.h"
#include <driver/gpio.h>
#include <esp_timer.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/gpio_struct.h>
#include <esp_rom_sys.h>

RailCfg gRailCfg = {kRailRampMsDefault, kRailPwmHzDefault, true};
RailTrace *gRailTrace = nullptr;   // 1.4.0 `mute`: sampled during the ramp
static int64_t sOffLowUs = 0, sI2sStopUs = 0;
int64_t railLastOffLowUs() { return sOffLowUs; }
int64_t railLastI2sStopUs() { return sI2sStopUs; }

// 1.4.0: wait until `ms` after t0, sampling the rail trace (if any) about
// every millisecond instead of only sleeping.
static void waitTraced(uint32_t t0, uint32_t ms) {
  while (millis() - t0 < ms) {
    if (gRailTrace && gRailTrace->sample) gRailTrace->sample();
    delay(1);
  }
}

static bool sOn = false;
static const uint32_t kPwmBits = 10, kFull = (1UL << 10) - 1;
static const uint32_t kRampStepsMin = 75;          // TaleLight RAIL_ON_RAMP_STEPS
static const uint32_t kBrownoutSettleMs = 1500;    // RAIL_BROWNOUT_SETTLE_MS
static const uint32_t kLedSettleMs = 20;           // RAIL_LED_SETTLE_MS
static const uint32_t kOffSilenceMs = 50, kOffQuietMs = 40, kOffLowHoldMs = 5;

// Brownout detector off while the rail's bulk capacitance charges (a hard
// switch-on sags 3V3 at a low cell: brownout reset loop on the lab light).
// Same deadline semantics as TaleLight's brownout_guard: a later hold only
// ever extends the window.
static esp_timer_handle_t sBoTimer = nullptr;
static int64_t sBoDeadlineUs = 0;
static void boRearm(void *) {
  int64_t remain = sBoDeadlineUs - esp_timer_get_time();
  if (remain > 1000) { esp_timer_start_once(sBoTimer, (uint64_t)remain); return; }
  SET_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
}
static void brownoutHold(uint32_t ms) {
  if (!gRailCfg.boHold) return;
  if (!sBoTimer) {
    esp_timer_create_args_t a = {};
    a.callback = boRearm;
    a.name = "bo_hold";
    if (esp_timer_create(&a, &sBoTimer) != ESP_OK) sBoTimer = nullptr;
  }
  CLEAR_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
  const int64_t until = esp_timer_get_time() + (int64_t)ms * 1000;
  if (until > sBoDeadlineUs) sBoDeadlineUs = until;
  if (sBoTimer) {
    esp_timer_stop(sBoTimer);
    esp_timer_start_once(sBoTimer, (uint64_t)(sBoDeadlineUs - esp_timer_get_time()));
  }
}

// TalkieClockie 1.9.86: nothing may drive the DAC module's inputs while
// VCC_SW is down (back-powering it through its input clamps). The legacy
// driver leaves BCK/LRCK/DIN routed to I2S0 after an uninstall.
static void i2sPinsUndriven() {
  pinMode(PIN_I2S_BCLK, INPUT);
  pinMode(PIN_I2S_LRCK, INPUT);
  pinMode(PIN_I2S_DOUT, INPUT);
}

static uint32_t sLastRampMs = 0;
static void ramp(uint32_t rampMs) {
  const uint32_t hz = gRailCfg.pwmHz;
  brownoutHold(rampMs + kBrownoutSettleMs);
  const uint32_t t0 = millis();
  if (gRailTrace) gRailTrace->startUs = esp_timer_get_time();
  if (rampMs > 0 && ledcAttach(PIN_POWER_CTRL, hz, kPwmBits)) {
    ledcWrite(PIN_POWER_CTRL, 0);
    // TaleLight: 75 steps (150 ms = 2 ms/step, 75 ms = 1 ms/step). Longer
    // experimental ramps keep >= one step per 2 ms instead of 26 ms jumps,
    // but never more than one step per 2 PWM periods (ledcWrite waits for the
    // period end: 1000 steps at 200 Hz took 10 s instead of 2 s).
    uint32_t steps = rampMs / 2 > kRampStepsMin ? rampMs / 2 : kRampStepsMin;
    const uint32_t maxSteps = (uint32_t)((uint64_t)rampMs * hz / 2000);
    if (steps > maxSteps) steps = maxSteps > 0 ? maxSteps : 1;
    for (uint32_t i = 1; i <= steps; i++) {
      ledcWrite(PIN_POWER_CTRL, (uint32_t)((uint64_t)kFull * i / steps));
      const uint32_t due = (uint32_t)((uint64_t)rampMs * i / steps);
      waitTraced(t0, due);
    }
    gpio_set_level((gpio_num_t)PIN_POWER_CTRL, 1);
    ledcDetach(PIN_POWER_CTRL);
  } else if (rampMs > 0) {
    con("  [rail] ledcAttach(%lu Hz) failed: hard switch\n", (unsigned long)hz);
  }
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, HIGH);
  sLastRampMs = millis() - t0;
  if (gRailTrace) gRailTrace->fullUs = esp_timer_get_time();
  brownoutHold(kBrownoutSettleMs);
}

void railOn(bool i2sSilence, uint32_t rampMs) {
  if (sOn) {
    if (i2sSilence && !audioRunning()) audioBegin();
    return;
  }
  if (!rampMs) rampMs = gRailCfg.rampMs;
  if (audioRunning()) audioEnd();   // never clock the DAC before its rail
  i2sPinsUndriven();
  ramp(rampMs);
  const uint32_t tFull = millis();
  bool ok = true;
  if (i2sSilence) ok = audioBegin();
  if (gRailTrace && i2sSilence) gRailTrace->i2sUs = esp_timer_get_time();
  sOn = true;
  const uint32_t spent = millis() - tFull;
  delay(spent < kLedSettleMs ? kLedSettleMs - spent : 0);   // first LED frame at +20 ms
  con("  [rail] ON (ramp %lu ms @ %lu Hz, brownout %s%s)\n", (unsigned long)sLastRampMs,
      (unsigned long)gRailCfg.pwmHz, gRailCfg.boHold ? "held to +1500 ms" : "NOT held",
      i2sSilence ? (ok ? ", I2S silence +0 ms" : ", I2S start FAILED") : ", no I2S");
}

void railOff() {
  sI2sStopUs = 0;
  if (audioRunning()) {
    audioSilenceMs(kOffSilenceMs);
    audioEnd();
    sI2sStopUs = esp_timer_get_time();
    delay(kOffQuietMs);
  }
  i2sPinsUndriven();
  if (!sOn) {
    pinMode(PIN_POWER_CTRL, INPUT);
    return;
  }
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, LOW);
  sOffLowUs = esp_timer_get_time();
  delay(kOffLowHoldMs);
  pinMode(PIN_POWER_CTRL, INPUT);
  sOn = false;
  con("  [rail] OFF\n");
}

bool railIsOn() { return sOn; }

void railOnRaw() {
  if (sOn) return;
  if (audioRunning()) audioEnd();
  i2sPinsUndriven();
  ramp(gRailCfg.rampMs);
  sOn = true;
}

void railCutRaw() {
  pinMode(PIN_POWER_CTRL, INPUT);   // released, I2S (if any) still clocking
  sOn = false;
}

void railPulse(uint32_t us, uint32_t count, uint32_t gapMs) {
  if (sOn) { con("  [rail] pulse: rail is ON -- `rail off` first\n"); return; }
  if (audioRunning()) audioEnd();
  i2sPinsUndriven();
  brownoutHold(count * (gapMs + us / 1000 + 1) + kBrownoutSettleMs);
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, LOW);
  const uint32_t mask = 1UL << PIN_POWER_CTRL;   // GPIO27 < 32: out_w1ts/out_w1tc
  for (uint32_t i = 0; i < count; i++) {
    if (us <= 2000) {   // exact width: no interrupt may stretch it
      portDISABLE_INTERRUPTS();
      GPIO.out_w1ts = mask;
      esp_rom_delay_us(us);
      GPIO.out_w1tc = mask;
      portENABLE_INTERRUPTS();
    } else {
      GPIO.out_w1ts = mask;
      delayMicroseconds(us);
      GPIO.out_w1tc = mask;
    }
    if (gapMs) delay(gapMs);
  }
  delay(kOffLowHoldMs);
  pinMode(PIN_POWER_CTRL, INPUT);
  con("  [rail] pulse done: %lu x %lu us HIGH, %lu ms apart (rail off again)\n", (unsigned long)count,
      (unsigned long)us, (unsigned long)gapMs);
}
