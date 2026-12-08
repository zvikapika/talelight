// Host-side tests for FW 3.7.61: the switched-rail pin plan (src/bus_park.cpp,
// include/bus_park.h) -- pio test -e native -f test_bus_park
//
// Expected nets from the PCB soundapp v4.2 netlist (pcb/soundapp-v4.2/
// soundapp-v4.2.kicad_pcb; v3/v4.3/v4.4 identical for these):
// devices on VCC_SW: OLED J11 (I2C_SDA/I2C_SCL), SD J6 (SD_CS/MOSI/CLK/MISO,
// pull-ups R3-R7 to VCC_SW), DAC U2 (BCK/DIN/LCK), encoder J7/J8 (ENC_A/B),
// knob button J9 (BTN, GPIO39), digital input J10 (SW, GPIO34); on VBAT_SW:
// LED strip J5 (NEOPIXEL via R11 from GPIO13).
#include <unity.h>
#include <set>
#include "bus_park.h"
#include "constants.h"

static const ParkPin *find(uint8_t g) {
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  for (size_t i = 0; i < n; i++)
    if (p[i].gpio == g) return &p[i];
  return nullptr;
}

void test_every_output_capable_switched_rail_pin_is_parked(void) {
  const uint8_t floatPins[] = {I2C_SDA_PIN, I2C_SCL_PIN, SD_CS_PIN, SD_MOSI_PIN, SD_CLK_PIN,
                               I2S_LRC,     I2S_DOUT,    I2S_BCLK,  ENCODER_A_PIN, ENCODER_B_PIN};
  for (uint8_t g : floatPins) {
    const ParkPin *p = find(g);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, "switched-rail pin missing from the plan");
    TEST_ASSERT_EQUAL_MESSAGE(PARK_FLOAT, p->how, p->net);
  }
}

void test_led_data_driven_low_never_float(void) {
  const ParkPin *p = find(LED_PIN);
  TEST_ASSERT_NOT_NULL(p);
  TEST_ASSERT_EQUAL(PARK_LOW, p->how);
  TEST_ASSERT_FALSE(p->rtcIsolate);   // it is held LOW by gpio_hold_en(), not isolated
}

void test_pins_owned_elsewhere_are_not_in_the_plan(void) {
  // POWER_CTRL (rail_seq), touch pad, wake inputs (input-only, no pulls),
  // SD_MISO (input-only), battery ADC, RTC crystal, BACK / CONFIRM.
  const uint8_t excluded[] = {PERIPHERAL_POWER_PIN, TOUCH_PIN, PIN_KNOB_BTN, DIGITAL_INPUT_PIN, SD_MISO_PIN,
                              BATTERY_ADC_PIN,      32,        33,           PIN_BACK_BTN,      PIN_CONFIRM_BTN};
  for (uint8_t g : excluded) TEST_ASSERT_NULL(find(g));
}

void test_no_duplicates_and_nets_named(void) {
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  TEST_ASSERT_EQUAL(11, n);
  std::set<uint8_t> seen;
  for (size_t i = 0; i < n; i++) {
    TEST_ASSERT_TRUE(seen.insert(p[i].gpio).second);
    TEST_ASSERT_NOT_NULL(p[i].net);
    TEST_ASSERT_TRUE(p[i].gpio < 34);   // 34-39 are input-only: nothing to park
  }
}

void test_isolation_only_on_rtc_float_pins(void) {
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  int iso = 0;
  for (size_t i = 0; i < n; i++) {
    if (!p[i].rtcIsolate) {
      // every RTC-capable float pin is isolated
      if (p[i].how == PARK_FLOAT) TEST_ASSERT_FALSE_MESSAGE(busParkIsRtcGpio(p[i].gpio), p[i].net);
      continue;
    }
    iso++;
    TEST_ASSERT_TRUE_MESSAGE(busParkIsRtcGpio(p[i].gpio), p[i].net);
    TEST_ASSERT_EQUAL(PARK_FLOAT, p[i].how);
  }
  TEST_ASSERT_EQUAL(3, iso);   // SCL 14, SD_CLK 25, LCK 4
  TEST_ASSERT_TRUE(find(I2C_SCL_PIN)->rtcIsolate);
  TEST_ASSERT_TRUE(find(SD_CLK_PIN)->rtcIsolate);
  TEST_ASSERT_TRUE(find(I2S_LRC)->rtcIsolate);
}

void test_rtc_gpio_table(void) {
  const uint8_t rtc[] = {0, 2, 4, 12, 13, 14, 15, 25, 26, 27, 32, 33, 34, 35, 36, 37, 38, 39};
  std::set<uint8_t> s(rtc, rtc + sizeof(rtc));
  for (uint8_t g = 0; g < 40; g++) TEST_ASSERT_EQUAL_MESSAGE(s.count(g) == 1, busParkIsRtcGpio(g), "rtc gpio table");
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_every_output_capable_switched_rail_pin_is_parked);
  RUN_TEST(test_led_data_driven_low_never_float);
  RUN_TEST(test_pins_owned_elsewhere_are_not_in_the_plan);
  RUN_TEST(test_no_duplicates_and_nets_named);
  RUN_TEST(test_isolation_only_on_rtc_float_pins);
  RUN_TEST(test_rtc_gpio_table);
  return UNITY_END();
}
