#pragma once

// battery_util — legacy-ADC1 battery-voltage read for ESP32 products with a
// resistive divider from VBAT into an ADC1-capable pin (e.g. the Lolin D32's
// prebuilt divider onto GPIO36 / ADC1_CHANNEL_0, or TalkieClockie's onboard
// divider onto GPIO35 / ADC1_CHANNEL_7 — the divider ratio and pin/channel
// are runtime parameters precisely so either wiring works with this one
// library).
//
// Uses the LEGACY adc1_* driver, not analogReadMilliVolts() (which uses the
// new driver_ng API): IDF 5.x / Arduino-ESP32 3.x's initArduino() boot path
// initializes the legacy ADC1 driver before setup() runs (its random-seed
// path). Once legacy is active, driver_ng calls are rejected outright with
// "CONFLICT! driver_ng is not allowed to be used with the legacy driver" —
// an abort/reboot loop, not a soft failure. Staying fully on the legacy API
// (adc1_config_width / adc1_config_channel_atten / adc1_get_raw) avoids the
// conflict entirely. These functions are deprecated but present in IDF 5.x
// and compile with only a warning. (Originally written up in StoryBox's and
// TalkieClockie's own battery_util — both had independently hit and solved
// the same conflict; this library merges them into one shared module.)
//
// The ADC1 channel is a plain int (not the driver's adc1_channel_t enum) so
// this header stays includable from host-only unit-test builds that pull it
// in transitively but never link against the ESP32 framework (driver/adc.h
// isn't available there) — matches TalkieClockie's existing convention.

#include <Arduino.h>

// One-time ADC1 config for the given channel. Safe to call multiple times
// (a static guard inside no-ops repeat calls) and safe to omit entirely —
// readBatteryMv()/isBatteryLow() call it lazily on first use if you never
// call it yourself.
void batterySetup(int adc1ChannelNum);

// Averages batterySampleCount ADC1 reads of adc1ChannelNum and scales by
// dividerRatio (e.g. 2.0 for a straight 1:2 divider) to return resting
// battery voltage in millivolts. batterySampleCount defaults to 16 reads,
// matching both products' original tuning.
uint32_t readBatteryMv(int adc1ChannelNum, float dividerRatio, int sampleCount = 16);

// Convenience wrapper: true if readBatteryMv(...) is below thresholdMv.
bool isBatteryLow(int adc1ChannelNum, float dividerRatio, uint32_t thresholdMv, int sampleCount = 16);
