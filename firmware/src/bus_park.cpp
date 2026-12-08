// FW 3.7.61: switched-rail pin plan -- see bus_park.h.
#include "bus_park.h"
#include "constants.h"

static const ParkPin kPins[] = {
    {I2C_SDA_PIN, PARK_FLOAT, false, "I2C_SDA"},   // OLED J11 (pull-up R12 to VCC, see header)
    {I2C_SCL_PIN, PARK_FLOAT, true, "I2C_SCL"},    // OLED J11 (pull-up R8 to VCC)
    {SD_CS_PIN, PARK_FLOAT, false, "SD_CS"},       // SD J6; SD.begin() leaves it a HIGH output
    {SD_MOSI_PIN, PARK_FLOAT, false, "SD_MOSI"},   // SD J6
    {SD_CLK_PIN, PARK_FLOAT, true, "SD_CLK"},      // SD J6
    {I2S_LRC, PARK_FLOAT, true, "LCK"},            // DAC U2
    {I2S_DOUT, PARK_FLOAT, false, "DIN"},          // DAC U2
    {I2S_BCLK, PARK_FLOAT, false, "BCK"},          // DAC U2
    {ENCODER_A_PIN, PARK_FLOAT, false, "ENC_A"},   // encoder module J7 (INPUT_PULLUP while awake)
    {ENCODER_B_PIN, PARK_FLOAT, false, "ENC_B"},   // encoder module J8
    {LED_PIN, PARK_LOW, false, "NEOPIXEL"},        // strip J5 on VBAT_SW: LOW, never HIGH
};

const ParkPin *busParkPins(size_t *n) {
  if (n) *n = sizeof(kPins) / sizeof(kPins[0]);
  return kPins;
}

bool busParkIsRtcGpio(uint8_t g) {
  return g == 0 || g == 2 || g == 4 || (g >= 12 && g <= 15) || (g >= 25 && g <= 27) || (g >= 32 && g <= 39);
}
