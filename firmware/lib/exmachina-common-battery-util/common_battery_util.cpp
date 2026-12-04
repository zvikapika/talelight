#include "common_battery_util.h"
#include <driver/adc.h>

// Tracks which channel (if any) has been configured, so calling with a
// different channel re-configures instead of silently reusing the first
// channel's config -- matters if a product ever reads two different ADC1
// pins across its lifetime (unusual, but cheap to get right).
static bool s_configured   = false;
static int  s_configuredCh = -1;

void batterySetup(int adc1ChannelNum) {
  if (s_configured && s_configuredCh == adc1ChannelNum) return;
  adc1_config_width(ADC_WIDTH_BIT_12);
  // 11 dB attenuation covers the ~0-2.6V full-scale window either product's
  // divider output falls into (TalkieClockie's ~1.5-2.1V pin window included).
  // ADC_ATTEN_DB_12 is the non-deprecated name for the exact same attenuation
  // level -- ADC_ATTEN_DB_11 is kept only as a deprecated alias in newer IDF
  // headers ("behaves the same as ADC_ATTEN_DB_12" per its own deprecation
  // note), so this is a pure rename, not a behavior change.
  adc1_config_channel_atten((adc1_channel_t)adc1ChannelNum, ADC_ATTEN_DB_12);
  s_configured   = true;
  s_configuredCh = adc1ChannelNum;
}

uint32_t readBatteryMv(int adc1ChannelNum, float dividerRatio, int sampleCount) {
  batterySetup(adc1ChannelNum);

  int32_t sum = 0;
  for (int i = 0; i < sampleCount; i++) {
    int raw = adc1_get_raw((adc1_channel_t)adc1ChannelNum);
    if (raw < 0) raw = 0;   // -1 on error; treat as 0V rather than crash/hang
    sum += raw;
  }
  // 12-bit raw (0-4095) -> volts at the ADC pin -> millivolts -> scale by divider.
  float avgRaw   = (float)sum / (float)sampleCount;
  float pinVolts = avgRaw * 3.3f / 4095.0f;
  return (uint32_t)(pinVolts * 1000.0f * dividerRatio);
}

bool isBatteryLow(int adc1ChannelNum, float dividerRatio, uint32_t thresholdMv, int sampleCount) {
  return readBatteryMv(adc1ChannelNum, dividerRatio, sampleCount) < thresholdMv;
}
