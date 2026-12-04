#pragma once
// New-tales LED breathing with a dark gap (FW 3.7.37; pure, native-tested:
// test/test_pulse_timing).
//
// One cycle = fade in over rampMs (0 -> 255), fade out over rampMs
// (255 -> 0), then fully dark for darkMs; repeats. elapsedMs counts from the
// pulse's start, so a fresh pulse always opens with a fade-in.
//
// Same triangle shape and integer math as common_led_util's PulseEffect
// (level = e * 255 / half), only the timing differs: until 3.7.36 the purple
// pulse was PulseEffect with period LED_PULSE_STEP_MS * (255 / LED_PULSE_SPEED)
// = 1020 ms (510 ms in + 510 ms out, no gap).
#include <stdint.h>

// Brightness factor 0..255 at elapsedMs into the pulse.
uint8_t gapPulseLevel(uint32_t elapsedMs, uint32_t rampMs, uint32_t darkMs);
// Length of one cycle: 2 * rampMs + darkMs (at least 1).
uint32_t gapPulsePeriod(uint32_t rampMs, uint32_t darkMs);
