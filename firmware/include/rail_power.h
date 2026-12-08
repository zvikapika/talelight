#pragma once
// Peripheral rail (VCC_SW / VBAT_SW, PERIPHERAL_POWER_PIN) switching --
// see constants.h "Peripheral rail switching" for the circuit, polarity and
// the PWM frequency choice. Every path that powers the rail up or drops it
// before deep sleep goes through these two calls.
#include <Arduino.h>

// Ramp the rail 0 -> 100 % over RAIL_ON_RAMP_MS (soft start, FW 3.7.13), then
// leave the pin a plain digital HIGH output. No-op (just re-asserts HIGH) if
// it is already on. 3.7.22: the brownout detector is held off from the start
// of the ramp until RAIL_BROWNOUT_SETTLE_MS after the rail is fully on
// (brownout_guard.h), on every switch-on. onStep (optional) is called ONCE,
// RAIL_LED_SETTLE_MS after the rail is fully on -- used to send the lamp
// colour (3.7.15-3.7.21 also called it every RAIL_ON_HOOK_MS during the ramp,
// lighting the strip into the inrush). 3.7.44: the I2S silence starts as
// soon as the rail is fully on (audioSilenceStart(): clocks + zeros, no
// decoder; inside the LED settle wait) -- before PCB v4.3's mute network
// releases the amp (~+45-60 ms) and the DAC (~+120-135 ms). Order: rail_seq.h.
void railSoftOn(void (*onStep)() = nullptr);

// Plain switch-off (3.7.15; 3.7.13-3.7.14 ramped it down over 1 s first).
// 3.7.44: the audio quiet-down runs HERE first, on every path (playback
// faded out over AUDIO_STOP_FADE_MS, AUDIO_RAIL_OFF_SILENCE_MS of zeros, I2S
// uninstalled, AUDIO_RAIL_OFF_QUIET_MS; no time spent if I2S was off), then
// the pin is driven LOW for RAIL_OFF_LOW_HOLD_MS (v4.3 mute discharge) and
// released to INPUT (deep sleep leaves the pin undriven, and the touch wake
// baseline must be measured in that state). If the rail was never switched
// on this boot (false wake / timer path before setup() powered it) this is
// just the LOW -> INPUT part, no hold.
void railOff();

// 3.7.61: release the deep-sleep isolation railOff() put on the RTC-capable
// switched-rail pins (bus_park.h). Called at the top of setup() on every
// boot, before anything touches I2C / SD / I2S (the hold survives deep
// sleep AND esp_restart(); only a power-on / EN reset clears it).
void railParkReleaseHolds();

bool railIsOn();

// 3.7.44: register the esp_restart() shutdown handler (call once, early in
// setup()): every software restart runs the same audio quiet-down and leaves
// POWER_CTRL driven LOW (>= RAIL_OFF_LOW_HOLD_MS) into the reset.
void railRegisterRestartHook();
