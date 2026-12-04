// POWER_CTRL (GPIO27) rail switching, modelled on TaleLight-nextgen 3.7.44
// (rail_power.cpp / rail_seq.cpp / brownout_guard.cpp), reduced to what a
// bench test needs.
#include "hwtest.h"
#include <driver/gpio.h>
#include <esp_timer.h>
#include <soc/rtc_cntl_reg.h>

static bool sOn = false;
static const uint32_t kPwmHz = 20000, kPwmBits = 10, kFull = (1UL << 10) - 1;
static const uint32_t kRampMs = 150, kRampSteps = 75;
static const uint32_t kBrownoutSettleMs = 1500;
static const uint32_t kOffSilenceMs = 50, kOffQuietMs = 40, kOffLowHoldMs = 5;

// Brownout detector off while the rail's bulk capacitance charges (a hard
// switch-on sags 3V3 at a low cell: brownout reset loop on the lab light).
static esp_timer_handle_t sBoTimer = nullptr;
static void boRearm(void *) { SET_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA); }
static void brownoutHold(uint32_t ms) {
  if (!sBoTimer) {
    esp_timer_create_args_t a = {};
    a.callback = boRearm;
    a.name = "bo_hold";
    if (esp_timer_create(&a, &sBoTimer) != ESP_OK) sBoTimer = nullptr;
  }
  CLEAR_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
  if (sBoTimer) {
    esp_timer_stop(sBoTimer);
    esp_timer_start_once(sBoTimer, (uint64_t)ms * 1000ULL);
  }
}

static void ramp() {
  brownoutHold(kRampMs + kBrownoutSettleMs);
  if (ledcAttach(PIN_POWER_CTRL, kPwmHz, kPwmBits)) {
    for (uint32_t i = 1; i <= kRampSteps; i++) {
      ledcWrite(PIN_POWER_CTRL, (uint32_t)((uint64_t)kFull * i / kRampSteps));
      delay(kRampMs / kRampSteps);
    }
    gpio_set_level((gpio_num_t)PIN_POWER_CTRL, 1);
    ledcDetach(PIN_POWER_CTRL);
  } else {
    con("  [rail] ledcAttach failed: hard switch\n");
  }
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, HIGH);
  brownoutHold(kBrownoutSettleMs);
}

void railOn(bool i2sSilence) {
  if (sOn) {
    if (i2sSilence && !audioRunning()) audioBegin();
    return;
  }
  if (audioRunning()) audioEnd();   // never clock the DAC before its rail
  const uint32_t t0 = millis();
  ramp();
  const uint32_t tFull = millis();
  bool ok = true;
  if (i2sSilence) ok = audioBegin();
  sOn = true;
  delay(20);   // TaleLight RAIL_LED_SETTLE_MS before the first LED frame
  con("  [rail] ON (ramp %lu ms%s)\n", (unsigned long)(tFull - t0),
      i2sSilence ? (ok ? ", I2S silence +0 ms" : ", I2S start FAILED") : ", no I2S");
}

void railOff() {
  if (audioRunning()) {
    audioSilenceMs(kOffSilenceMs);
    audioEnd();
    delay(kOffQuietMs);
  }
  if (!sOn) {
    pinMode(PIN_POWER_CTRL, INPUT);
    return;
  }
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, LOW);
  delay(kOffLowHoldMs);
  pinMode(PIN_POWER_CTRL, INPUT);
  sOn = false;
  con("  [rail] OFF\n");
}

bool railIsOn() { return sOn; }

void railOnRaw() {
  if (sOn) return;
  if (audioRunning()) audioEnd();
  ramp();
  sOn = true;
}

void railCutRaw() {
  pinMode(PIN_POWER_CTRL, INPUT);   // released, I2S (if any) still clocking
  sOn = false;
}
