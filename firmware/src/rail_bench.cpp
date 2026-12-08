// FW 3.7.61: `railpark` console command (bench check of bus_park.h) -- see
// rail_bench.h. Compiled only with LOG_ENABLED (the console's own gate).
#include "rail_bench.h"
#include "constants.h"

#if LOG_ENABLED
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <driver/adc.h>
#include <esp_adc_cal.h>
#include <soc/gpio_struct.h>
#include <soc/gpio_periph.h>
#include <soc/io_mux_reg.h>
#include "bus_park.h"
#include "rail_power.h"
#include "log_util.h"

// VCC_SW through R6 (10K VCC_SW -> SD_MISO = GPIO36 = ADC1_CH0), as the soundapp
// test firmware 1.2.3 reads it. Legacy ADC1 (same driver as battery-util).
static uint32_t vccSwMv() {
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    adc1_config_width(ADC_WIDTH_BIT_12);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);   // (re)routes the pad from SPI
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    int r = adc1_get_raw(ADC1_CHANNEL_0);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  return esp_adc_cal_raw_to_voltage((sum + 16) / 32, &chars);
}

// Knob BTN (GPIO39 = ADC1_CH3): its idle pull-up is the J9 module (on VCC_SW)
// unless JP3 / R10 ties it to the always-on VCC.
static uint32_t btnMv() {
  vccSwMv();   // ADC1 width set once
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc1_config_channel_atten(ADC1_CHANNEL_3, ADC_ATTEN_DB_12);
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    int r = adc1_get_raw(ADC1_CHANNEL_3);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  return esp_adc_cal_raw_to_voltage((sum + 16) / 32, &chars);
}

// SCL (GPIO14 = ADC2_CH6); Wi-Fi must be off. -1 if ADC2 is busy.
static int sclMv() {
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    esp_adc_cal_characterize(ADC_UNIT_2, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc2_config_channel_atten(ADC2_CHANNEL_6, ADC_ATTEN_DB_12);
  uint32_t sum = 0;
  int ok = 0;
  for (int i = 0; i < 16; i++) {
    int r = 0;
    if (adc2_get_raw(ADC2_CHANNEL_6, ADC_WIDTH_BIT_12, &r) == ESP_OK) { sum += r; ok++; }
  }
  return ok ? (int)esp_adc_cal_raw_to_voltage((sum + ok / 2) / ok, &chars) : -1;
}

// Pin state of every pin in the plan: OUT1/OUT0 (GPIO output), PERI (a
// peripheral drives it), in, off (input + output disabled); +pu / +pd.
static void printPins(const char *label) {
  Serial.printf("  %-26s", label);
  size_t n = 0;
  const ParkPin *p = busParkPins(&n);
  for (size_t i = 0; i < n; i++) {
    const uint8_t g = p[i].gpio;
    const uint32_t mux = REG_READ(GPIO_PIN_MUX_REG[g]);
    const bool oe = (GPIO.enable >> g) & 1, hi = (GPIO.out >> g) & 1, ie = mux & FUN_IE;
    const unsigned sel = GPIO.func_out_sel_cfg[g].func_sel;
    const char *st = oe ? (sel == 256 ? (hi ? "OUT1" : "OUT0") : "PERI") : (ie ? "in" : "off");
    Serial.printf(" %s=%s%s%s", p[i].net, st, (mux & FUN_PU) ? "+pu" : "", (mux & FUN_PD) ? "+pd" : "");
  }
  Serial.println();
}

static bool oledAcks() {
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  Wire.beginTransmission(0x3C);
  const bool ack = Wire.endTransmission() == 0;
  Wire.end();
  return ack;
}

void railParkBench() {
  Serial.println("[railpark] bench: VCC_SW with the rail off, before (3.7.60) and after (3.7.61) the pin park");
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);   // ADC2 (SCL) needs Wi-Fi off
  printPins("rail on, as running:");
  const uint32_t vOn = vccSwMv();
  const uint32_t btnOn = btnMv();
  // A: what 3.7.60 did -- POWER_CTRL LOW with every pin as the awake firmware
  // left it (SD CS high, Wire + encoder pull-ups, I2S, LED data).
  pinMode(PERIPHERAL_POWER_PIN, OUTPUT);
  digitalWrite(PERIPHERAL_POWER_PIN, LOW);
  delay(300);
  const uint32_t vA = vccSwMv();
  const uint32_t btnA = btnMv();
  printPins("A rail off, unparked:");
  // B: 3.7.61 -- the real railOff() (audio quiet-down, park, LOW hold, release, isolate).
  railOff();
  printPins("B railOff(), parked:");
  railParkReleaseHolds();   // the ADC / Wire probe below need the pads
  delay(300);
  const uint32_t vB = vccSwMv();
  const int sB = sclMv();
  const bool ackB = oledAcks();
  Serial.printf("[railpark] VCC_SW: rail on %lu mV | A off unparked %lu mV | B off parked %lu mV (SCL %d mV, "
                "OLED 0x3C %s)\n",
                (unsigned long)vOn, (unsigned long)vA, (unsigned long)vB, sB, ackB ? "ACK" : "silent");
  Serial.printf("[railpark] knob BTN (GPIO39) mV: rail on %lu | A off unparked %lu | B off parked %lu\n",
                (unsigned long)btnOn, (unsigned long)btnA, (unsigned long)btnMv());
  if (ackB)
    Serial.println("[railpark] OLED still fed via the I2C pull-ups R8/R12 (always-on VCC): board-level, not firmware");
  // Park + isolate again, then restart: the next boot must release the holds
  // (railParkReleaseHolds() at the top of setup()) or the OLED stays dark.
  railOff();
  Serial.println("[railpark] pins parked + isolated again; restarting (check the OLED comes back)");
  Serial.flush();
  ESP.restart();
}
#endif
