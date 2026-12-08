#pragma once
// FW 3.7.61: the ESP32 pins that go to a device on the SWITCHED rails, and how
// each one is left before the rail goes off (pure: native-tested,
// test/test_bus_park). rail_power.cpp applies the plan on every rail-off
// (rail_seq.cpp: after the audio quiet-down, before POWER_CTRL goes LOW).
//
// Why (PCB soundapp v3..v4.4 netlists): VCC_SW (Q3, from the D32 3V3) feeds
// the OLED (J11), the SD card holder + its pull-ups R3-R7, the DAC module
// (U2), the encoder / knob-button / digital-input modules (J7-J10); VBAT_SW
// (Q2) feeds the LED strip (J5) and the amp. With the rail OFF, an ESP32 pin
// that is driven HIGH or has its internal pull-up on, and connects to one of
// those devices, powers it through the device's input protection diodes
// ("back-powering"): battery drain in deep sleep, and a half-powered device
// that may start in a bad state at the next rail-on. So before every
// rail-off: the bus drivers are stopped (Wire.end(), SD.end() + SPI.end(),
// the I2S driver is already uninstalled by the audio quiet-down, encoder
// interrupts detached) and every such pin is left undriven with no pull
// (PARK_FLOAT: input AND output disabled, so a pin resting at a mid level
// also draws no input-buffer current), except the LED data line, which is
// driven LOW (WS2812 idle level; never HIGH into the unpowered strip).
// In deep sleep the RTC-capable PARK_FLOAT pins are also isolated
// (rtc_gpio_isolate: pulls off, pad disabled, held); the hold is released
// at the top of setup() (railParkReleaseHolds()), before anything uses them.
//
// NOT fixable in firmware: the I2C pull-ups R8 / R12 (4.7K) go to the
// ALWAYS-ON VCC on every board revision (v3..v4.4), while the OLED sits on
// VCC_SW. With the rail off they hold SDA/SCL near 3.3 V and feed the OLED
// through its SDA/SCL protection diodes whatever the ESP32 pins do (driving
// the lines LOW instead would cost 2 x 0.7 mA through the pull-ups -- more
// than the back-powering itself). That path needs a board change (R8/R12 to
// VCC_SW, or the OLED to VCC).
//
// Pins deliberately NOT in the plan: POWER_CTRL (rail_seq.cpp owns it), the
// touch pad (GPIO15, no module), PIN_KNOB_BTN (39) and DIGITAL_INPUT_PIN (34)
// (input-only, no internal pulls exist, and they are deep-sleep wake inputs),
// SD_MISO (36, input-only, no pulls), the battery ADC (35), the RTC crystal
// (32/33), BACK / CONFIRM (5 / 26: only on the D32 header, no switched-rail
// device on them).
#include <stdint.h>
#include <stddef.h>

enum ParkHow : uint8_t { PARK_FLOAT = 1, PARK_LOW };

struct ParkPin {
  uint8_t gpio;
  ParkHow how;
  bool rtcIsolate;   // deep sleep: rtc_gpio_isolate() (RTC-capable PARK_FLOAT pins)
  const char *net;   // PCB net name (logs)
};

// The plan, from constants.h. Order = the order the pins are parked.
const ParkPin *busParkPins(size_t *n);

// ESP32 (classic) RTC GPIOs: 0, 2, 4, 12-15, 25-27, 32-39.
bool busParkIsRtcGpio(uint8_t gpio);
