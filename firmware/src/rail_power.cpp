// Peripheral rail switching -- see rail_power.h / constants.h. 3.7.44: the
// order of every step (ramp, brownout holds, LED re-send, I2S silence, audio
// quiet-down, LOW hold) lives in rail_seq.cpp (pure, native-tested); this
// file binds it to the hardware.
//
// Switch-on (railSeqOn): 3.7.22 brownout detector off for the whole ramp +
// settle, tied to THIS switch-on (was: a fixed 3 s window from boot, which a
// slow boot outran -- see brownout_guard.h); the second hold restarts the
// settle time from the moment the rail is fully on. The strip stays dark
// while the rail ramps (3.7.15-3.7.21 re-sent the lamp colour every
// RAIL_ON_HOOK_MS during the ramp, adding the LEDs' current to the bulk-
// capacitance inrush); first frame RAIL_LED_SETTLE_MS after fully on. 3.7.41:
// the strip powered up dark -- whatever frame the gate last sent is re-sent.
// 3.7.44: then the I2S silence starts.
//
// Switch-off (railSeqOff): 3.7.15 a plain switch-off (3.7.13 ramped the PWM
// duty 100 % -> 0 % over 1 s; it did not cure the click and cost a second on
// every sleep). Audio quiet-down first (3.7.44: inside railOff(), so no path
// can skip it), digital LOW (3.7.44: held RAIL_OFF_LOW_HOLD_MS), then
// undriven: the way deep sleep leaves the pin, and the state the touch wake
// baseline is measured in (touchSenseArmSleepWake() waits TOUCH_ARM_SETTLE_MS
// after this).
#include "rail_power.h"
#include "rail_seq.h"
#include "constants.h"
#include "log_util.h"
#include "crash_diag.h"
#include "brownout_guard.h"   // 3.7.22
#include "led_util.h"         // 3.7.41: ledForceNextFrame()
#include "audio_util.h"       // 3.7.44: I2S silence / quiet-down
#include "bus_park.h"         // 3.7.61: switched-rail pins parked at rail-off
#include "sd_util.h"          // 3.7.61: sdPowerDown()
#include "encoder_util.h"     // 3.7.61: encoderPark()
#include <Wire.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_system.h>       // esp_register_shutdown_handler()

static bool sRailOn = false;
static bool sIsolated = false;   // 3.7.61: RTC pads of the plan isolated (deep sleep only)

// ledcWrite() maps duty >= 2^res - 1 to 2^res = constantly high (core 3.x).
static const uint32_t kFull = (1UL << RAIL_PWM_RES_BITS) - 1;

static const RailTiming kTiming = {
    RAIL_ON_RAMP_MS,           RAIL_ON_RAMP_STEPS,      kFull,
    RAIL_BROWNOUT_SETTLE_MS,   RAIL_LED_SETTLE_MS,      AUDIO_STOP_FADE_MS,
    AUDIO_RAIL_OFF_SILENCE_MS, AUDIO_RAIL_OFF_QUIET_MS, RAIL_OFF_LOW_HOLD_MS,
};

// ── hardware bindings ───────────────────────────────────────────────────────
static uint32_t hwNow(void *) { return millis(); }
static void hwDelay(void *, uint32_t ms) { delay(ms); }

// Attach LEDC to the pin at the given starting duty. Returns false if LEDC
// could not be attached (then the sequence falls back to a hard switch).
static bool hwPwmBegin(void *, uint32_t duty) {
  if (!ledcAttach(PERIPHERAL_POWER_PIN, RAIL_PWM_FREQ_HZ, RAIL_PWM_RES_BITS)) {
    LOGLN("[rail] ledcAttach failed -- hard switching instead");
    return false;
  }
  ledcWrite(PERIPHERAL_POWER_PIN, duty);
  return true;
}
static void hwPwmWrite(void *, uint32_t duty) { ledcWrite(PERIPHERAL_POWER_PIN, duty); }

// Hand the pin back from LEDC to a plain GPIO output HIGH. The GPIO output
// latch is set first, so the hand-over doesn't glitch the opposite way.
static void hwPwmEndHigh(void *) {
  gpio_set_level((gpio_num_t)PERIPHERAL_POWER_PIN, HIGH);
  ledcDetach(PERIPHERAL_POWER_PIN);
  pinMode(PERIPHERAL_POWER_PIN, OUTPUT);
  digitalWrite(PERIPHERAL_POWER_PIN, HIGH);
}
static void hwPinHigh(void *) {
  pinMode(PERIPHERAL_POWER_PIN, OUTPUT);
  digitalWrite(PERIPHERAL_POWER_PIN, HIGH);
}
static void hwPinLow(void *) {
  pinMode(PERIPHERAL_POWER_PIN, OUTPUT);
  digitalWrite(PERIPHERAL_POWER_PIN, LOW);
}
static void hwPinRelease(void *) { pinMode(PERIPHERAL_POWER_PIN, INPUT); }
static void hwBrownout(void *, uint32_t ms) { brownoutHoldFor(ms); }
static void hwLedForce(void *) { ledForceNextFrame(); }
static void hwStage(void *, RailStage s) {
  crashStage(s == RAIL_STAGE_ON ? CS_RAIL_ON : s == RAIL_STAGE_ON_DONE ? CS_RAIL_ON_DONE : CS_RAIL_OFF);
}
static bool hwI2sOn(void *) { return audioI2sMaybeOn(); }
static bool hwI2sStart(void *) { return audioSilenceStart(); }
static bool hwPlaying(void *) { return audioTaleRunning(); }
static void hwFadeStop(void *, uint32_t ms) { audioFadeStopForRailOff(ms); }
static void hwI2sStop(void *) { audioI2sStop(); }

// 3.7.61: bus_park.h. Drivers first (the OLED is already off: every sleep
// path calls screenOff() before; Wire.end() also drops the internal pull-ups
// Wire.begin() set), then the pins. PARK_FLOAT: pinMode(INPUT) hands the pin
// back from any bus (periman) with both pulls off, then GPIO_MODE_DISABLE cuts
// the input buffer too (SCL rests at a mid level with the rail off: pull-up
// R8 to VCC into the unpowered OLED).
static void hwParkPins(void *) {
  Wire.end();
  sdPowerDown();
  encoderPark();
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  for (size_t i = 0; i < n; i++) {
    const gpio_num_t g = (gpio_num_t)p[i].gpio;
    if (p[i].how == PARK_LOW) {
      pinMode(p[i].gpio, OUTPUT);
      digitalWrite(p[i].gpio, LOW);
    } else {
      pinMode(p[i].gpio, INPUT);
      gpio_pullup_dis(g);
      gpio_pulldown_dis(g);
      gpio_set_direction(g, GPIO_MODE_DISABLE);
    }
  }
}

static const RailHw kHw = {
    nullptr,  hwNow,      hwDelay,     hwPwmBegin, hwPwmWrite, hwPwmEndHigh,
    hwPinHigh, hwPinLow,  hwPinRelease, hwBrownout, hwLedForce, hwStage,
    hwI2sOn,  hwI2sStart, hwPlaying,   hwFadeStop, hwI2sStop,  hwParkPins,
};

void railSoftOn(void (*onStep)()) {
  if (sIsolated) railParkReleaseHolds();   // never expected (rail-off = sleep / restart), but safe
  RailOnResult r = railSeqOn(kHw, kTiming, sRailOn, onStep);
  if (r.already) return;
  LOGF("[rail] on (soft start %lu ms%s, brownout held %lu ms more); I2S silence %s %lu ms after fully on%s\n",
       (unsigned long)r.rampMs, r.pwm ? "" : ", hard switch", (unsigned long)RAIL_BROWNOUT_SETTLE_MS,
       r.i2sOk ? "started" : "FAILED", (unsigned long)r.i2sAfterMs,
       r.i2sWasOn ? " [I2S was still on with the rail off -- stopped first]" : "");
}

void railOff() {
  RailOffResult r = railSeqOff(kHw, kTiming, sRailOn, true);
  if (r.wasOn || r.i2sWasOn)
    LOGF("[rail] off: audio quiet %lu ms%s, LOW held %lu ms, total %lu ms\n", (unsigned long)r.quietMs,
         r.faded ? " (playback faded out)" : "", (unsigned long)(r.wasOn ? RAIL_OFF_LOW_HOLD_MS : 0),
         (unsigned long)r.totalMs);
  // 3.7.61: railOff() always leads into deep sleep: isolate the RTC-capable
  // parked pads (pulls off, pad disabled, held through the sleep).
  if (!sIsolated) {
    size_t n = 0;
    const ParkPin *p = busParkPins(&n);
    for (size_t i = 0; i < n; i++)
      if (p[i].rtcIsolate) rtc_gpio_isolate((gpio_num_t)p[i].gpio);
    sIsolated = true;
    LOGLN("[rail] switched-rail pins parked (I2C/SD/I2S/encoder undriven, no pull; LED data LOW)");
  }
}

void railParkReleaseHolds() {
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  for (size_t i = 0; i < n; i++) {
    if (!p[i].rtcIsolate) continue;
    rtc_gpio_hold_dis((gpio_num_t)p[i].gpio);
    rtc_gpio_deinit((gpio_num_t)p[i].gpio);   // pad back to the digital GPIO matrix
  }
  sIsolated = false;
}

bool railIsOn() { return sRailOn; }

// esp_restart() runs the registered shutdown handlers first, with the
// scheduler still running (ESP-IDF 5.5 esp_system.c). That covers every
// software restart: OTA (ota-util reboots right after onDone), the deleted-
// device reset, the BACK-hold Wi-Fi erase, WiFiManager's own reboots, the
// debug console. Panics, watchdogs and brownouts reset without it (the pin
// then floats; the v4.3 mute follows VCC_SW down).
static void onShutdown() {
  RailOffResult r = railSeqOff(kHw, kTiming, sRailOn, false);
  LOGF("[rail] restart: audio quiet %lu ms%s, POWER_CTRL driven LOW for %lu ms before the reset\n",
       (unsigned long)r.quietMs, r.faded ? " (playback faded out)" : "", (unsigned long)(r.totalMs - r.quietMs));
}

void railRegisterRestartHook() {
  static bool done = false;
  if (done) return;
  esp_err_t e = esp_register_shutdown_handler(onShutdown);
  done = e == ESP_OK;
  if (!done) LOGF("[rail] esp_register_shutdown_handler failed (%d)\n", (int)e);
}
