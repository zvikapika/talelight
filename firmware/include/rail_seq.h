#pragma once
// FW 3.7.44: the ORDER of the peripheral rail switch-on / switch-off and the
// audio steps around them, as pure code (native-tested: test/test_rail_seq).
// rail_power.cpp binds RailHw to the real pin, LEDC, brownout guard, LED
// strip and audio_util; the tests bind it to a recorder with a fake clock.
//
// Why (PCB soundapp v4.3, the soundapp v4.3 PCB change notes): an RC
// network on POWER_CTRL (GPIO27) holds the on-board PAM8403's SHDN and the
// DAC's XSMT low (muted) until ~63 ms / ~135 ms after GPIO27 is steadily high,
// and a diode pulls it low within ~0.35 ms of GPIO27 going LOW. So:
//  1. ON:  I2S silence (clocks + zeros) starts right after the rail is fully
//          on (end of the soft-start ramp; during the ramp the PWM low phases
//          keep the mute network discharged), well before the amp/DAC un-mute.
//          Never before: a DAC on a rail that is not up yet gets no clocks.
//  2. OFF: playback fades to zero and stops, the ring plays out zeros, the
//          I2S driver is uninstalled (3.7.15's quiet-down), THEN GPIO27 LOW.
//  3. GPIO27 is held LOW (driven) for lowHoldMs before it is released for
//          deep sleep, and stays LOW (driven) into esp_restart(), so the RC
//          network has discharged and the next power-up starts muted.
// Older boards (v3 / v4.0-4.2: XSMT tied high, plug-in amp module) see the
// same I2S stream, only earlier in the wake; nothing here depends on the board.
#include <stdint.h>

enum RailStage : uint8_t { RAIL_STAGE_ON = 1, RAIL_STAGE_ON_DONE, RAIL_STAGE_OFF };

struct RailHw {
  void *ctx;
  uint32_t (*nowMs)(void *ctx);
  void (*delayMs)(void *ctx, uint32_t ms);
  // POWER_CTRL pin
  bool (*pwmBegin)(void *ctx, uint32_t duty);   // LEDC attach at duty; false -> hard switch
  void (*pwmWrite)(void *ctx, uint32_t duty);
  void (*pwmEndHigh)(void *ctx);                // LEDC -> plain GPIO output HIGH
  void (*pinHigh)(void *ctx);                   // OUTPUT, HIGH
  void (*pinLow)(void *ctx);                    // OUTPUT, LOW (driven)
  void (*pinRelease)(void *ctx);                // INPUT (undriven, as in deep sleep)
  // side effects that must keep their 3.7.22 / 3.7.41 order
  void (*brownoutHold)(void *ctx, uint32_t ms);
  void (*ledForceNextFrame)(void *ctx);
  void (*stage)(void *ctx, RailStage s);        // crash breadcrumb
  // audio (audio_util.cpp)
  bool (*i2sOn)(void *ctx);                     // I2S driver may be installed
  bool (*i2sSilenceStart)(void *ctx);           // install I2S, zeroed DMA, clocks running
  bool (*playing)(void *ctx);
  void (*fadeStop)(void *ctx, uint32_t fadeMs); // fade to zero + stop the decoder task
  void (*i2sStop)(void *ctx);                   // uninstall the driver: BCK/LRCK stop
  // 3.7.61: stop I2C / SD / encoder drivers and leave every pin that goes to a
  // switched-rail device undriven, no pull (LED data LOW) -- bus_park.h.
  void (*parkPins)(void *ctx);
};

struct RailTiming {
  uint32_t rampMs;            // RAIL_ON_RAMP_MS
  uint32_t rampSteps;         // RAIL_ON_RAMP_STEPS
  uint32_t fullDuty;          // 2^res - 1
  uint32_t brownoutSettleMs;  // RAIL_BROWNOUT_SETTLE_MS
  uint32_t ledSettleMs;       // RAIL_LED_SETTLE_MS
  uint32_t fadeMs;            // AUDIO_STOP_FADE_MS
  uint32_t silenceMs;         // AUDIO_RAIL_OFF_SILENCE_MS
  uint32_t quietMs;           // AUDIO_RAIL_OFF_QUIET_MS
  uint32_t lowHoldMs;         // RAIL_OFF_LOW_HOLD_MS
};

struct RailOnResult {
  bool already;          // rail was on: pin re-asserted HIGH, nothing else
  bool pwm;              // false: LEDC attach failed, hard switch-on
  bool i2sWasOn;         // I2S was installed with the rail off (stopped first)
  bool i2sOk;            // silence started
  uint32_t rampMs;       // switch-on start -> rail fully on (pin steady HIGH)
  uint32_t i2sAfterMs;   // rail fully on -> I2S silence started
  uint32_t totalMs;
};

struct RailOffResult {
  bool wasOn;
  bool faded;            // playback was running: faded out first
  bool i2sWasOn;
  uint32_t quietMs;      // audio part (fade + zeros + uninstall + quiet)
  uint32_t totalMs;
};

// railSoftOn(): 3.7.22 ramp + brownout holds + 3.7.41 LED re-send unchanged;
// 3.7.44 adds the I2S silence right after the ramp (inside the LED settle wait,
// which is shortened by the install time: the lamp frame stays at +20 ms).
RailOnResult railSeqOn(const RailHw &hw, const RailTiming &t, bool &railOn, void (*onStep)());

// railOff() (release = true: deep sleep) and the esp_restart() shutdown
// handler (release = false: the pin stays driven LOW into the reset; no
// breadcrumb, so the next boot's ev=crash keeps the stage the restart came
// from). Audio first, then (3.7.61) the switched-rail pins are parked
// (parkPins, on every call: rail on or not), then LOW, held lowHoldMs if the
// rail was on.
RailOffResult railSeqOff(const RailHw &hw, const RailTiming &t, bool &railOn, bool release);
