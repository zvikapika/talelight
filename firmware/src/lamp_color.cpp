#include "lamp_color.h"
#include "constants.h"

uint32_t lampScale(uint32_t rgb, uint8_t s) {
  const uint32_t r = ((rgb >> 16) & 0xFF) * s / 255;
  const uint32_t g = ((rgb >> 8) & 0xFF) * s / 255;
  const uint32_t b = (rgb & 0xFF) * s / 255;
  return (r << 16) | (g << 8) | b;
}

uint32_t lampScaleRound(uint32_t rgb, uint8_t s) {
  const uint32_t r = (((rgb >> 16) & 0xFF) * s + 127) / 255;
  const uint32_t g = (((rgb >> 8) & 0xFF) * s + 127) / 255;
  const uint32_t b = ((rgb & 0xFF) * s + 127) / 255;
  return (r << 16) | (g << 8) | b;
}

uint32_t lampLevelColor(int level) {
  static const uint8_t kPwm[LAMP_LEVELS] = {LAMP_LEVEL_PWM_1, LAMP_LEVEL_PWM_2, LAMP_LEVEL_PWM_3};
  if (level < 0 || level >= LAMP_LEVELS) return 0;
  return lampScaleRound(LAMP_COLOR, kPwm[level]);
}

uint16_t lampChannelSum(uint32_t rgb) {
  return (uint16_t)(((rgb >> 16) & 0xFF) + ((rgb >> 8) & 0xFF) + (rgb & 0xFF));
}
