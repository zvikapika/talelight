#include "pulse_timing.h"

uint32_t gapPulsePeriod(uint32_t rampMs, uint32_t darkMs) {
  uint32_t p = 2 * rampMs + darkMs;
  return p ? p : 1;
}

uint8_t gapPulseLevel(uint32_t elapsedMs, uint32_t rampMs, uint32_t darkMs) {
  if (rampMs == 0) return 0;
  uint32_t e = elapsedMs % gapPulsePeriod(rampMs, darkMs);
  if (e < rampMs) return (uint8_t)(e * 255 / rampMs);                       // fade in
  if (e < 2 * rampMs) return (uint8_t)(255 - (e - rampMs) * 255 / rampMs);  // fade out
  return 0;                                                                  // dark gap
}
