#pragma once
// Lamp colour per level (pure, native-tested: test/test_lamp_color).
// 3.7.30: every level = LAMP_COLOR (constants.h) scaled by that level's
// perceptual PWM (LAMP_LEVEL_PWM_1/2/3), per channel, ROUNDED
// (c * pwm + 127) / 255, so level 1 keeps levels 2-3's white point: at PWM 45
// truncation would drop blue 4.94 -> 4 (yellower), rounding gives 5. Levels
// 2-3 come out bit-identical to 3.7.29. (3.7.29 used a separate, warmer
// level-1 colour, 0xFFA008.) The owner's brightness (led_util.cpp ledDim(),
// truncating) is applied on top, as before.
#include <stdint.h>

// rgb (0xRRGGBB) scaled per channel by s/255, truncated (the ledDim() math).
uint32_t lampScale(uint32_t rgb, uint8_t s);
// rgb scaled per channel by s/255, rounded to nearest (the lamp-level math).
uint32_t lampScaleRound(uint32_t rgb, uint8_t s);
// Lamp colour for level 0..LAMP_LEVELS-1 (0 = level 1); 0 (off) otherwise.
uint32_t lampLevelColor(int level);
// R + G + B: the strip's LED current scales with it (each WS2812B channel
// sinks the same constant current at full duty).
uint16_t lampChannelSum(uint32_t rgb);
