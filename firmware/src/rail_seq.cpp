// FW 3.7.44: rail + audio power sequencing order -- see rail_seq.h.
#include "rail_seq.h"

RailOnResult railSeqOn(const RailHw &hw, const RailTiming &t, bool &railOn, void (*onStep)()) {
  RailOnResult r = {};
  if (railOn) {
    hw.pinHigh(hw.ctx);
    r.already = true;
    return r;
  }
  const uint32_t t0 = hw.nowMs(hw.ctx);
  // Never let the DAC see clocks before its rail: an I2S driver still
  // installed now (no path leaves one -- railSeqOff() uninstalls it) is
  // stopped before the switch-on and started again after it.
  if (hw.i2sOn(hw.ctx)) {
    r.i2sWasOn = true;
    hw.i2sStop(hw.ctx);
  }
  // 3.7.22: brownout detector held for the whole ramp + settle, tied to THIS
  // switch-on; the second hold restarts the settle time at "fully on".
  hw.brownoutHold(hw.ctx, t.rampMs + t.brownoutSettleMs);
  hw.stage(hw.ctx, RAIL_STAGE_ON);
  r.pwm = hw.pwmBegin(hw.ctx, 0);
  if (r.pwm) {
    const uint32_t stepMs = t.rampMs / t.rampSteps;
    for (uint32_t i = 1; i <= t.rampSteps; i++) {
      hw.pwmWrite(hw.ctx, (uint32_t)((uint64_t)t.fullDuty * i / t.rampSteps));
      hw.delayMs(hw.ctx, stepMs);
    }
    hw.pwmEndHigh(hw.ctx);
  } else {
    hw.pinHigh(hw.ctx);
  }
  const uint32_t tFull = hw.nowMs(hw.ctx);
  r.rampMs = tFull - t0;
  hw.brownoutHold(hw.ctx, t.brownoutSettleMs);
  // 3.7.41: the strip powered up dark -- re-send whatever frame went last.
  hw.ledForceNextFrame(hw.ctx);
  // 3.7.44: I2S silence the moment the rail is fully on (+ the ~1 ms driver
  // install): the v4.3 mute releases the amp at ~+45-60 ms and the DAC at
  // ~+120-135 ms. It runs inside the 3.7.22 LED settle wait (the wait is
  // shortened by the install time), so the lamp frame still goes out
  // RAIL_LED_SETTLE_MS after fully on.
  const uint32_t tI2s = hw.nowMs(hw.ctx);
  r.i2sOk = hw.i2sSilenceStart(hw.ctx);
  r.i2sAfterMs = tI2s - tFull;
  if (onStep) {
    const uint32_t spent = hw.nowMs(hw.ctx) - tFull;
    hw.delayMs(hw.ctx, spent < t.ledSettleMs ? t.ledSettleMs - spent : 0);   // 3.7.22: first LED frame once settled
    onStep();
  }
  railOn = true;
  r.totalMs = hw.nowMs(hw.ctx) - t0;
  hw.stage(hw.ctx, RAIL_STAGE_ON_DONE);
  return r;
}

RailOffResult railSeqOff(const RailHw &hw, const RailTiming &t, bool &railOn, bool release) {
  RailOffResult r = {};
  const uint32_t t0 = hw.nowMs(hw.ctx);
  r.wasOn = railOn;
  // Audio first (3.7.15 quiet-down; 3.7.44: fade instead of a cut, and on
  // every path -- railOff() is the only way the rail goes off).
  if (hw.playing(hw.ctx)) {
    r.faded = true;
    hw.fadeStop(hw.ctx, t.fadeMs);
  }
  r.i2sWasOn = hw.i2sOn(hw.ctx);
  if (r.i2sWasOn || r.faded) {
    hw.delayMs(hw.ctx, t.silenceMs);   // zeros clock out (>= 20 ms per v4.3 CHANGES)
    hw.i2sStop(hw.ctx);                // BCK/LRCK stop
    hw.delayMs(hw.ctx, t.quietMs);
  }
  r.quietMs = hw.nowMs(hw.ctx) - t0;
  // 3.7.61: no pin may drive or pull up a device on VCC_SW / VBAT_SW once
  // the rail is off (bus_park.h). After the I2S uninstall (its pins are in
  // the plan), before POWER_CTRL goes LOW -- on every path, rail on or not.
  hw.parkPins(hw.ctx);
  if (release && railOn) hw.stage(hw.ctx, RAIL_STAGE_OFF);
  hw.pinLow(hw.ctx);
  // v4.3: D1 + R22 discharge the mute network in ~0.35 ms with the pin
  // DRIVEN low; released at once it would only follow VCC_SW down.
  if (railOn) hw.delayMs(hw.ctx, t.lowHoldMs);
  if (release) hw.pinRelease(hw.ctx);
  railOn = false;
  hw.ledForceNextFrame(hw.ctx);   // 3.7.41: the strip is unpowered (dark) now
  r.totalMs = hw.nowMs(hw.ctx) - t0;
  return r;
}
