// Automatic tests: chip, battery, rail, I2C, 32 kHz crystal, Wi-Fi.
#include "hwtest.h"
#include <Wire.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_chip_info.h>
#include <driver/adc.h>
#include <esp_adc_cal.h>
#include <soc/rtc.h>
#include <esp_private/esp_clk.h>
#include <soc/gpio_struct.h>
#include <soc/gpio_periph.h>
#include <soc/io_mux_reg.h>
#include <initializer_list>
#include <Preferences.h>
#include <driver/gpio.h>

using namespace hwt;

// ── chip ────────────────────────────────────────────────────────────────────
void tChip() {
  esp_chip_info_t ci;
  esp_chip_info(&ci);
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  uint32_t flash = ESP.getFlashChipSize();
  unsigned rev = ci.revision;   // IDF 5: major * 100 + minor
  con("  model %s, rev v%u.%u, %d cores, %lu MHz, SDK %s\n", ESP.getChipModel(), rev / 100, rev % 100, ci.cores,
      (unsigned long)ESP.getCpuFreqMHz(), ESP.getSdkVersion());
  con("  flash %lu KB @ %lu MHz, PSRAM %s\n", (unsigned long)(flash / 1024),
      (unsigned long)(ESP.getFlashChipSpeed() / 1000000), psramFound() ? "FOUND" : "none");
  con("  MAC %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  con("  heap free %lu, min free %lu, largest block %lu\n", (unsigned long)ESP.getFreeHeap(),
      (unsigned long)ESP.getMinFreeHeap(), (unsigned long)ESP.getMaxAllocHeap());
  con("  ADC eFuse: two-point %s, Vref %s\n", esp_adc_cal_check_efuse(ESP_ADC_CAL_VAL_EFUSE_TP) == ESP_OK ? "yes" : "no",
      esp_adc_cal_check_efuse(ESP_ADC_CAL_VAL_EFUSE_VREF) == ESP_OK ? "yes" : "no");
  bool ok = ci.model == CHIP_ESP32 && flash >= 4UL * 1024 * 1024 && ESP.getFreeHeap() > 100000;
  report(ok ? (psramFound() ? ST_WARN : ST_PASS) : ST_FAIL, "%s v%u.%u %luMB %02X%02X%02X%02X%02X%02X heap %luk%s",
         ESP.getChipModel(), rev / 100, rev % 100, (unsigned long)(flash >> 20), mac[0], mac[1], mac[2], mac[3],
         mac[4], mac[5], (unsigned long)(ESP.getFreeHeap() / 1024), psramFound() ? " PSRAM?!" : "");
}

// ── battery (legacy ADC1 + esp_adc_cal, as TalkieClockie 1.9.76) ───────────
uint32_t readVbatMv(uint32_t *rawOut, int *calTypeOut) {
  static esp_adc_cal_characteristics_t chars;
  static int calType = -1;
  if (calType < 0) {
    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten((adc1_channel_t)BATTERY_ADC1_CH, ADC_ATTEN_DB_12);
    calType = (int)esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
  }
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    int r = adc1_get_raw((adc1_channel_t)BATTERY_ADC1_CH);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  uint32_t raw = (sum + 16) / 32;
  if (rawOut) *rawOut = raw;
  if (calTypeOut) *calTypeOut = calType;
  if (raw == 0) return 0;
  return esp_adc_cal_raw_to_voltage(raw, &chars) * BATTERY_DIVIDER;
}

uint32_t readVccSwMv() {
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  // (re)routes the pad to the ADC each time: SPI may have taken GPIO36 since
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    int r = adc1_get_raw(ADC1_CHANNEL_0);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  uint32_t raw = (sum + 16) / 32;
  return raw ? esp_adc_cal_raw_to_voltage(raw, &chars) : 0;
}

// SCL (GPIO14 = ADC2_CH6) as a voltage: the rail-off line sits near the
// ESP32's VIH (0.75 x 3.3 V = 2.48 V), so its digital level alone is a coin
// flip. ADC2 is shared with Wi-Fi: -1 when it is busy. Leaves the pin INPUT.
static int readSclMv() {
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
  pinMode(PIN_I2C_SCL, INPUT);
  if (!ok) return -1;
  return (int)esp_adc_cal_raw_to_voltage((sum + ok / 2) / ok, &chars);
}

// 1.3.0: VCC_SW on the 0 dB range (0 .. ~950 mV) for the v4.5 rail-off
// criterion (< 100 mV): the 12 dB range's calibration floor is ~140 mV.
// raw 0 -> 0 mV; otherwise the calibrated value (its floor is ~75 mV);
// clipped -> 1100. readVccSwMv() puts the channel back to 12 dB itself.
static uint32_t readVccSwLowMv() {
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    adc1_config_width(ADC_WIDTH_BIT_12);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_0, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_0);
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    int r = adc1_get_raw(ADC1_CHANNEL_0);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  const uint32_t raw = (sum + 16) / 32;
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);
  if (raw == 0) return 0;
  if (raw >= 4090) return 1100;
  return esp_adc_cal_raw_to_voltage(raw, &chars);
}
uint32_t readVccSwLowMvPub() { return readVccSwLowMv(); }

// 1.4.0: any ADC1 pin (GPIO 32-39) in mV on the 12 dB range, 32 reads.
// adc1_config_channel_atten() hands the pad to the RTC/analog side: the pin
// is set back to a plain digital input (no pulls) afterwards.
int readAdc1PinMv(uint8_t pin) {
  static const int8_t kCh[8] = {4, 5, 6, 7, 0, 1, 2, 3};   // GPIO32..39 -> ADC1 channel
  if (pin < 32 || pin > 39) return -1;
  const adc1_channel_t ch = (adc1_channel_t)kCh[pin - 32];
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    adc1_config_width(ADC_WIDTH_BIT_12);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc1_config_channel_atten(ch, ADC_ATTEN_DB_12);
  uint32_t sum = 0;
  for (int i = 0; i < 32; i++) {
    const int r = adc1_get_raw(ch);
    sum += r > 0 ? (uint32_t)r : 0;
  }
  const uint32_t raw = (sum + 16) / 32;
  pinMode(pin, INPUT);
  return raw ? (int)esp_adc_cal_raw_to_voltage(raw, &chars) : 0;
}

// ── USB-present sense, GPIO15 (v4.5+) ──────────────────────────────────────
// Input with NO pull: GPIO15 (MTDO) comes out of reset with its pull-up on,
// and the ~45K pull-up against R28 150K || (R27 + the D32's R5) would read
// ~2.2 V with no USB (v4.5 CHANGES section 3).
static void usbPinInput() {
  pinMode(PIN_USB_SENSE, INPUT);
  gpio_pullup_dis((gpio_num_t)PIN_USB_SENSE);
  gpio_pulldown_dis((gpio_num_t)PIN_USB_SENSE);
}

int readGpio15Mv() {
  static esp_adc_cal_characteristics_t chars;
  static bool init = false;
  if (!init) {
    esp_adc_cal_characterize(ADC_UNIT_2, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &chars);
    init = true;
  }
  adc2_config_channel_atten((adc2_channel_t)USB_SENSE_ADC2_CH, ADC_ATTEN_DB_12);
  uint32_t sum = 0;
  int ok = 0;
  for (int i = 0; i < 16; i++) {
    int r = 0;
    if (adc2_get_raw((adc2_channel_t)USB_SENSE_ADC2_CH, ADC_WIDTH_BIT_12, &r) == ESP_OK) { sum += r; ok++; }
  }
  usbPinInput();
  if (!ok) return -1;
  const uint32_t raw = (sum + ok / 2) / ok;
  return raw ? (int)esp_adc_cal_raw_to_voltage(raw, &chars) : 0;
}

static const char *kUsbKey = "usbres";   // NVS (namespace "hwtest"): "<status>|<text>"
static void usbSave(Status s, const char *txt) {
  Preferences p;
  if (!p.begin("hwtest", false)) return;
  char b[80];
  snprintf(b, sizeof b, "%u|%s", (unsigned)s, txt);
  p.putString(kUsbKey, b);
  p.end();
}
static void usbClear() {
  Preferences p;
  if (!p.begin("hwtest", false)) return;
  if (p.isKey(kUsbKey)) p.remove(kUsbKey);
  p.end();
}

void usbFinishPending(uint8_t idx) {
  Preferences p;
  if (!p.begin("hwtest", true)) return;   // namespace absent (fresh board)
  String v = p.isKey(kUsbKey) ? p.getString(kUsbKey, "") : String("");
  p.end();
  if (!v.length()) return;
  usbClear();
  const char *bar = strchr(v.c_str(), '|');
  const int st = atoi(v.c_str());
  gCurTest = idx;
  con("\n== usb (cell-only check, finished before this boot):\n");
  report(st >= ST_PASS && st <= ST_INFO ? (Status)st : ST_FAIL, "%s", bar ? bar + 1 : "?");
  gCurTest = kNoTest;
}

// Cell-only phase: the operator unplugs USB, waits, plugs it back in. The
// console is dead meanwhile (the CH340 hangs off USB); the board runs on the
// cell and samples GPIO15 every 20 ms. Samples are committed to the verdict
// only kUsbSettleMs after the unplug (VBUS bleeds down through the D32's
// R5 100K) and 100 ms late, so the replug edge itself is never judged.
static UsbOffRun usbCellOnlyRun() {
  UsbOffRun r = {false, 0, -1, 0, false};
  static const int kLag = 5;   // 5 x 20 ms
  int pendMv[kLag], pendHi[kLag];
  uint32_t pendAt[kLag];
  int nPend = 0, backRun = 0;
  const uint32_t t0 = millis();
  uint32_t offAt = 0;
  for (;;) {
    const uint32_t now = millis();
    const bool hi = digitalRead(PIN_USB_SENSE);
    const int mv = readGpio15Mv();
    const bool unplugged = !hi || (mv >= 0 && mv < kUsbUnplugMv);
    if (!r.seen) {
      if (unplugged) { r.seen = true; offAt = now; }
      else if (now - t0 > 30000) break;   // never unplugged
    }
    if (r.seen) {
      if (!unplugged) {
        if (++backRun >= kLag) { r.back = true; break; }   // HIGH for 100 ms: plugged back in
      } else {
        backRun = 0;
        r.offMs = now - offAt;
        if (nPend == kLag) {   // commit the oldest sample
          if (pendAt[0] - offAt >= kUsbSettleMs) {
            if (pendMv[0] > r.maxMv) r.maxMv = pendMv[0];
            r.highs += pendHi[0];
          }
          for (int i = 1; i < kLag; i++) { pendMv[i - 1] = pendMv[i]; pendHi[i - 1] = pendHi[i]; pendAt[i - 1] = pendAt[i]; }
          nPend--;
        }
        pendMv[nPend] = mv;
        pendHi[nPend] = hi;
        pendAt[nPend] = now;
        nPend++;
        if (r.offMs > 120000) break;   // no replug within 2 min
      }
    }
    delay(20);
  }
  return r;
}

void tUsb() {
  if (!revHasUsbSense(gSet.board)) {
    report(ST_SKIP, "board %s: no USB sense (GPIO15 = touch pad)", boardName(gSet.board));
    return;
  }
  usbPinInput();
  delay(50);   // C17 100n: tau 6 ms with USB (60K), ~9 ms without (86K) after the reset-default pull-up
  const int n = 50;
  int highs = 0;
  for (int i = 0; i < n; i++) {
    highs += digitalRead(PIN_USB_SENSE);
    delay(1);
  }
  const int mv = readGpio15Mv();
  con("  GPIO15 (input, no pull): %d/%d HIGH, %d mV. R27 100K / R28 150K from /5V: ~3000 mV with USB.\n", highs, n, mv);
  const Verdict in = evalUsbPresent(highs, n, mv);
  con("  USB in (this console runs over it): %s  %s\n", statusName(in.status), in.text);
  if (gAutoOnly || gRun.mode == RUN_ALL) {
    if (!gAutoOnly) con("  Cell-only check: run `usb` on its own (unplugging USB can reset the board via the monitor).\n");
    report(in.status, "%s", in.text);
    return;
  }
  uint32_t lo;
  const uint32_t vb = vbatPeakMv(&lo);
  if (cellMissing(vb)) {
    con("  No 18650 cell (VBAT %lu mV): the cell-only check needs one (unplugging would power the board off).\n",
        (unsigned long)vb);
    report(in.status, "%.42s; cell: no cell", in.text);
    return;
  }
  con("  Cell-only check (v4.5 B3): after `y`, UNPLUG the USB cable, wait ~8 s, plug it back in.\n"
      "  The board keeps sampling GPIO15 on the cell (expect < 300 mV). The console is gone meanwhile. If your\n"
      "  monitor resets the board when it reconnects, the result prints at the next boot (kept in NVS).\n");
  if (askYN("Unplug USB now?") != ANS_YES) {
    report(in.status, "%.42s; cell: skipped", in.text);
    return;
  }
  usbSave(ST_FAIL, "reset while USB was unplugged (cell? brownout?)");   // overwritten below
  Serial.flush();
  const UsbOffRun r = usbCellOnlyRun();
  const Verdict off = evalUsbAbsent(r);
  char txt[96];
  snprintf(txt, sizeof txt, "in %s %d mV; %s", highs == n ? "HIGH" : highs == 0 ? "LOW" : "unstable", mv, off.text);
  const Status s = worse(in.status, off.status);
  usbSave(s, txt);
  delay(1500);   // USB re-enumerates; give the monitor a moment
  while (Serial.available()) Serial.read();   // RX floated while the CH340 was unpowered
  con("\n  cell-only: unplug %s, off %lu ms, max %d mV after %lu ms, %d HIGH samples, %s\n", r.seen ? "seen" : "NOT seen",
      (unsigned long)r.offMs, r.maxMv, (unsigned long)kUsbSettleMs, r.highs, r.back ? "HIGH again on replug" : "no replug seen");
  // 1.4.0 (v4.5 review S4): the USB-absent level is D32 leakage (B5819 reverse current, TP4054 BAT->VCC),
  // which roughly doubles every 8-10 degC.
  con("  S4: repeat this check WARM (~45 degC, warm air on the D32) with the cell at ~4.2 V: still < 300 mV = PASS;\n"
      "  0.3-0.825 V = WARN (leakage margin, consider R27/R28 lower next revision); above 0.825 V (VIL) = FAIL.\n");
  report(s, "%s", txt);
  usbClear();
}

uint32_t vbatPeakMv(uint32_t *minOut) {
  uint32_t hi = 0, lo = 0xFFFFFFFF;
  for (int i = 0; i < 20; i++) {
    uint32_t mv = readVbatMv();
    if (mv > hi) hi = mv;
    if (mv < lo) lo = mv;
    delay(10);
  }
  if (minOut) *minOut = lo;
  return hi;
}

void tBattery() {
  bool wasOn = railIsOn();
  if (wasOn) railOff();
  delay(100);
  uint32_t raw;
  int ct;
  uint32_t mv = readVbatMv(&raw, &ct);
  static const char *kCal[] = {"eFuse Vref", "eFuse two-point", "default Vref"};
  con("  VBAT %lu mV (raw %lu, cal %s), rail off\n", (unsigned long)mv, (unsigned long)raw,
      ct >= 0 && ct <= 2 ? kCal[ct] : "?");
  if (revHasUsbSense(gSet.board)) {
    usbPinInput();
    delay(50);   // C17 was charged by the reset-default pull-up: tau ~9 ms through R28 || (R27 + R5)
    const bool hi = digitalRead(PIN_USB_SENSE);
    con("  USB 5V: GPIO15 sense %s (%d mV); `usb` tests it\n", hi ? "HIGH = USB in" : "LOW = no USB", readGpio15Mv());
  } else {
    con("  USB 5V: not sensed on board %s (no GPIO on /5V before v4.5)\n", boardName(gSet.board));
  }
  // 1.2.0: a single read can catch a dip of the no-cell charger output; judge
  // "no cell" on the peak of 20 reads (a cell never reads above ~4.25 V).
  uint32_t lo, peak = vbatPeakMv(&lo);
  if (cellMissing(peak)) {
    con("  20 reads: %lu-%lu mV\n", (unsigned long)lo, (unsigned long)peak);
    mv = peak;
  }
  Verdict v = evalBattery(mv);
  if (cellMissing(mv) && v.status == ST_SKIP)
    con("  No 18650 cell detected: VBAT is the D32's USB charger output. Insert a charged cell to test it.\n");
  report(v.status, "%s", v.text);
}

// ── I2C helpers ─────────────────────────────────────────────────────────────
static bool sWire = false;
void i2cBegin() {
  if (sWire) return;
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 100000);
  Wire.setTimeOut(20);
  sWire = true;
}
bool i2cProbe(uint8_t addr) {
  i2cBegin();
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static bool profileHasOled() { return gSet.profile == PROF_TALELIGHT; }

// ── Rail-off I/O (1.2.3) ────────────────────────────────────────────────────
// Netlist, every soundapp revision v3-v4.4: the SDA/SCL pull-ups R12/R8 4.7K
// go to the ALWAYS-ON 3V3 (VCC), but the OLED header J11 is powered from
// VCC_SW. With the rail off, 3V3 -> R12/R8 -> SDA/SCL -> the OLED module
// (its own pull-ups / ESD clamps) -> VCC_SW: the bus lines feed the switched
// rail and everything on it (DAC module, SD pull-ups R3-R7, J7-J10), and the
// OLED runs on that. The lines then sit between VCC_SW and 3V3, near the
// ESP32's VIH, so their rail-off digital level means nothing: the pull-up
// check and the OLED probe run with the rail ON; rail-off levels are INFO.
// v4.5: R12/R8 go to VCC_SW. Nothing feeds the rail when it is off, so
// VCC_SW < 100 mV and SDA/SCL LOW are PASS criteria (evalRailOffIo).
void i2cRelease() {
  if (sWire) {   // release the pins from the I2C peripheral first
    Wire.end();
    sWire = false;
  }
  pinMode(PIN_I2C_SDA, INPUT);
  pinMode(PIN_I2C_SCL, INPUT);
  delay(2);
}

static const uint32_t kI2cSettleMs = 1000;   // after rail on: OLED POR + the USB link back after its drop
// VCC_SW through R6: fully on reads ~3100 (ADC clips); back-powered rail-off
// ~1200 on the v4.2 bench board (2700 with the SD pins driven HIGH).
static const uint32_t kVccSwOnMinMv = 2800, kVccSwOffMaxMv = 2800;
// v4.5: after rail off, VCC_SW only bleeds down through its loads (OLED, DAC
// module, SD card): wait up to this long for it to fall below 100 mV.
static const uint32_t kVccSwDecayMaxMs = 5000;

struct RailOffIo {
  uint32_t vccSwMv;   // v4.5: the 0 dB reading (readVccSwLowMv), else the 12 dB one
  uint32_t decayMs;   // v4.5: time until VCC_SW < 100 mV (or the budget)
  int sclMv;
  bool sda, scl, oled;
};
static RailOffIo railOffIo() {
  RailOffIo r;
  i2cRelease();
  // nothing else feeding VCC_SW (SD pins; encoder pins: a module's own pull-ups may sit on J9's supply)
  for (uint8_t p : {PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK, PIN_ENC_A, PIN_ENC_B}) pinMode(p, INPUT);
  delay(50);
  r.decayMs = 0;
  if (revPullupsOnVccSw(gSet.board)) {
    const uint32_t t0 = millis();
    while ((r.vccSwMv = readVccSwLowMv()) >= kVccSwOffV45MaxMv && millis() - t0 < kVccSwDecayMaxMs) delay(20);
    r.decayMs = millis() - t0 + 50;
    if (r.vccSwMv >= 1100) r.vccSwMv = readVccSwMv();   // 0 dB range clipped: read it on 12 dB
  } else {
    r.vccSwMv = readVccSwMv();
  }
  r.sda = digitalRead(PIN_I2C_SDA);
  r.scl = digitalRead(PIN_I2C_SCL);
  r.sclMv = readSclMv();
  r.oled = i2cProbe(OLED_I2C_ADDR);
  i2cRelease();
  return r;
}
static void printRailOffIo(const RailOffIo &r) {
  if (revPullupsOnVccSw(gSet.board)) {
    con("  rail OFF (v4.5, pull-ups on VCC_SW): VCC_SW %lu mV (R6/GPIO36, 0 dB range, %lu ms after off), SDA %s, SCL %s "
        "(%d mV), OLED 0x3C %s\n",
        (unsigned long)r.vccSwMv, (unsigned long)r.decayMs, r.sda ? "HIGH" : "LOW", r.scl ? "HIGH" : "LOW", r.sclMv,
        r.oled ? "answers" : "silent");
    if (r.oled) con("  INFO OLED answered the rail-off probe (Wire's internal pull-ups feed the bus while it runs)\n");
    return;
  }
  con("  INFO rail OFF: VCC_SW %lu mV (R6/GPIO36), SDA %s, SCL %s (%d mV), OLED 0x3C %s\n",
      (unsigned long)r.vccSwMv, r.sda ? "HIGH" : "LOW", r.scl ? "HIGH" : "LOW", r.sclMv, r.oled ? "answers" : "silent");
  if (r.oled || r.vccSwMv >= 300)
    con("  INFO VCC_SW back-powered via I/O (3V3 -> R12/R8 4.7K -> SDA/SCL -> OLED -> VCC_SW): expected before v4.5\n");
}

// ── rail ────────────────────────────────────────────────────────────────────
void ledsShowFirst(uint32_t rgb);   // tests_io.cpp

void tRail() {
  railOff();
  delay(300);
  uint32_t mvOff = readVbatMv();
  const RailOffIo off = railOffIo();
  railOn(false);
  delay(kI2cSettleMs);   // OLED power-on; the USB link is back after its drop
  uint32_t mvOn = readVbatMv();
  const uint32_t swOn = readVccSwMv();
  bool oledOn = i2cProbe(OLED_I2C_ADDR);
  con("  VBAT rail off %lu mV, rail on %lu mV (sag %ld mV)\n", (unsigned long)mvOff, (unsigned long)mvOn,
      (long)mvOff - (long)mvOn);
  const bool v45 = revPullupsOnVccSw(gSet.board);
  con("  VCC_SW (R6/GPIO36): rail off %lu mV%s, rail on %lu mV\n", (unsigned long)off.vccSwMv,
      v45 ? " (0 dB range; v4.5 limit < 100)" : "", (unsigned long)swOn);
  con("  OLED 0x3C answers: rail off %s, rail on %s\n", off.oled ? "YES" : "no", oledOn ? "YES" : "no");
  if (off.oled && !v45)
    con("  INFO OLED answers with the rail off: back-powered via I/O (SDA/SCL pull-ups on the always-on 3V3)\n");
  // 1.2.3: the rail is judged on VCC_SW itself. Rail-off VCC_SW is not 0 on
  // a v3-v4.4 board (fed through SDA/SCL and the OLED, ~1.2 V on the v4.2
  // bench board), but stays well below the switched-on rail. 1.3.0, v4.5:
  // the pull-ups moved to VCC_SW, so rail-off VCC_SW must be < 100 mV.
  Status autoSt;
  const char *autoTxt;
  if (swOn < kVccSwOnMinMv) { autoSt = ST_FAIL; autoTxt = "VCC_SW does not come up"; }
  else if (!v45 && off.vccSwMv >= kVccSwOffMaxMv) { autoSt = ST_FAIL; autoTxt = "VCC_SW stays up with the rail off (Q3?)"; }
  else if (v45 && off.vccSwMv >= kVccSwOffV45MaxMv) {
    autoSt = ST_FAIL;
    autoTxt = off.vccSwMv >= kVccSwOffMaxMv ? "VCC_SW stays up with the rail off (Q3?)" : "rail off: VCC_SW >= 100 mV (fed)";
  }
  else if (v45) { autoSt = ST_PASS; autoTxt = "VCC_SW follows rail; off < 100 mV"; }
  else { autoSt = ST_PASS; autoTxt = off.oled ? "VCC_SW follows rail; off: OLED back-powered" : "VCC_SW follows rail"; }
  if (profileHasOled() && !oledOn && autoSt == ST_PASS) { autoSt = ST_WARN; autoTxt = "VCC_SW ok, OLED silent"; }
  Status humSt = ST_SKIP;
  if (!gAutoOnly) {
    ledsShowFirst(0x001800);   // LED 1 dim green
    Answer a1 = askYN("Rail ON: is LED 1 lit (dim green)?");
    Answer a2 = ANS_SKIP;
    if (!gAbort) {
      railOff();
      ledsShowFirst(0x001800);   // keep sending the frame into the dead strip
      a2 = askYN("Rail OFF: is the LED dark now?");
    }
    if (a1 == ANS_NO || a2 == ANS_NO) humSt = ST_FAIL;
    else if (a1 == ANS_YES && a2 == ANS_YES) humSt = ST_PASS;
  }
  railOff();
  ledsOff();
  Status s = (autoSt == ST_FAIL || humSt == ST_FAIL) ? ST_FAIL
             : (humSt == ST_PASS || autoSt == ST_PASS) ? (autoSt == ST_WARN ? ST_WARN : ST_PASS)
             : autoSt == ST_WARN ? ST_WARN : ST_SKIP;
  report(s, "%s; LEDs %s; sag %ld mV", autoTxt, humSt == ST_PASS ? "on/off ok" : humSt == ST_FAIL ? "WRONG" : "-",
         (long)mvOff - (long)mvOn);
}

// ── I2C scan ────────────────────────────────────────────────────────────────
void tI2c() {
  railOff();
  const RailOffIo off = railOffIo();
  printRailOffIo(off);
  // 1.3.0: v4.5 judges the rail-off picture (VCC_SW < 100 mV, SDA/SCL LOW); before v4.5 it is INFO.
  const Verdict offV = evalRailOffIo(gSet.board, off.vccSwMv, off.sda, off.scl, off.oled);
  railOn(false);
  delay(kI2cSettleMs);
  i2cRelease();
  const bool sdaHi = digitalRead(PIN_I2C_SDA), sclHi = digitalRead(PIN_I2C_SCL);
  const uint32_t vOn = readVccSwMv();
  i2cBegin();
  char found[64] = "";
  int n = 0;
  bool oled = false;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      size_t l = strlen(found);
      snprintf(found + l, sizeof found - l, "%s0x%02X", n ? " " : "", a);
      n++;
      if (a == OLED_I2C_ADDR) oled = true;
    }
  }
  con("  rail ON: VCC_SW %lu mV, idle levels SDA %s SCL %s; %d device(s): %s\n", (unsigned long)vOn,
      sdaHi ? "HIGH" : "LOW", sclHi ? "HIGH" : "LOW", n, n ? found : "none");
  // printed after the rail-on part: output in the ~0.3 s USB drop at rail on is lost
  if (offV.status != ST_INFO) con("  rail OFF verdict (v4.5): %s  %s\n", statusName(offV.status), offV.text);
  if (!sdaHi || !sclHi) {
    report(ST_FAIL, "rail on: SDA %s SCL %s idle (pull-up missing / line shorted)", sdaHi ? "hi" : "LOW",
           sclHi ? "hi" : "LOW");
  } else if (profileHasOled() && !oled) {
    report(ST_FAIL, "OLED 0x3C missing (rail on); found: %s", n ? found : "none");
  } else if (offV.status == ST_FAIL) {
    report(ST_FAIL, "%s", offV.text);
  } else {
    report(ST_PASS, "pull-ups ok (rail on); %s; off: %s/%s %lumV", n ? found : "no devices",
           off.sda ? "hi" : "lo", off.scl ? "hi" : "lo", (unsigned long)off.vccSwMv);
  }
  railOff();
}

// ── `bp`: where does VCC_SW get its rail-off voltage from? ──────────────────
// Rail off; each row sets one group of pins, waits 300 ms, then reads VCC_SW
// (R6/GPIO36), SDA/SCL (plain inputs) and whether 0x3C answers. The first
// row is the pins as the previous command left them (GPIO registers read
// without touching the pins).
static const uint8_t kBpPins[] = {PIN_I2C_SDA, PIN_I2C_SCL, PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK, PIN_I2S_BCLK,
                                  PIN_I2S_LRCK, PIN_I2S_DOUT, PIN_ENC_A, PIN_ENC_B, PIN_LED, PIN_POWER_CTRL};
static void bpPinDump() {
  con("  pins as left:");
  for (uint8_t p : kBpPins) {
    const bool oe = (GPIO.enable >> p) & 1, hi = (GPIO.out >> p) & 1, in = (GPIO.in >> p) & 1;
    const uint32_t mux = REG_READ(GPIO_PIN_MUX_REG[p]);
    const unsigned sel = GPIO.func_out_sel_cfg[p].func_sel;
    con(" %u:%s%s%s%s", p, oe ? (sel == 256 ? (hi ? "OUT1" : "OUT0") : "PERI") : "in", (mux & FUN_PU) ? "+pu" : "",
        (mux & FUN_PD) ? "+pd" : "", in ? "/H" : "/L");
  }
  con("\n");
}
static void bpReleaseAll() {
  i2cRelease();
  for (uint8_t p : {PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK, PIN_I2S_BCLK, PIN_I2S_LRCK, PIN_I2S_DOUT, PIN_ENC_A, PIN_ENC_B})
    pinMode(p, INPUT);
}
static void bpRow(const char *what, bool touch = true) {
  if (touch) delay(300);
  const uint32_t v = readVccSwMv();
  bool sda, scl;
  if (touch) {
    pinMode(PIN_I2C_SDA, INPUT);
    pinMode(PIN_I2C_SCL, INPUT);
    delay(2);
    sda = digitalRead(PIN_I2C_SDA);
    scl = digitalRead(PIN_I2C_SCL);
  } else {
    sda = (GPIO.in >> PIN_I2C_SDA) & 1;
    scl = (GPIO.in >> PIN_I2C_SCL) & 1;
  }
  bool ack = false;
  int sclMv = -2;
  if (touch) {
    sclMv = readSclMv();
    ack = i2cProbe(OLED_I2C_ADDR);
    i2cRelease();
  }
  con("  %-34s VCC_SW %4lu mV  SDA %s SCL %s (%5d mV)  0x3C %s\n", what, (unsigned long)v, sda ? "H" : "L",
      scl ? "H" : "L", sclMv, touch ? (ack ? "ACK" : "-") : "(not probed)");
}
static void bpDrive(std::initializer_list<uint8_t> pins, int mode, int level) {
  for (uint8_t p : pins) {
    pinMode(p, mode);
    if (mode == OUTPUT) digitalWrite(p, level);
  }
}

void backpowerDiag() {
  bpPinDump();
  con("  rail %s\n", railIsOn() ? "ON (switching it off)" : "off");
  bpRow("as left (no pin touched)", false);
  railOff();
  bpReleaseAll();
  bpRow("all released (inputs, no pulls)");
  i2cBegin();
  delay(300);
  con("  %-34s VCC_SW %4lu mV  (bus idle, internal pull-ups on)\n", "Wire running", (unsigned long)readVccSwMv());
  i2cRelease();
  bpDrive({PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK}, OUTPUT, HIGH);
  bpRow("SD MOSI/CS/CLK 22/23/25 driven HIGH");
  bpDrive({PIN_SD_MOSI, PIN_SD_CS, PIN_SD_CLK}, OUTPUT, LOW);
  bpRow("SD MOSI/CS/CLK driven LOW");
  bpReleaseAll();
  bpDrive({PIN_I2S_BCLK, PIN_I2S_LRCK, PIN_I2S_DOUT}, OUTPUT, HIGH);
  bpRow("I2S BCK/LCK/DIN 17/4/16 HIGH");
  bpReleaseAll();
  bpDrive({PIN_ENC_A, PIN_ENC_B}, INPUT_PULLUP, 0);
  bpRow("ENC 18/19 INPUT_PULLUP");
  bpReleaseAll();
  bpRow("all released again");
  // Decay: rail on (no I2S) for 1 s, then off, VCC_SW over 3 s.
  railOn(false);
  delay(kI2cSettleMs);
  con("  rail ON (1 s): VCC_SW %lu mV, SCL %d mV\n", (unsigned long)readVccSwMv(), readSclMv());
  railOff();
  const uint32_t t0 = millis();
  const bool v45 = revPullupsOnVccSw(gSet.board);
  for (uint32_t at : {2u, 20u, 50u, 100u, 300u, 1000u, 3000u, 5000u}) {
    while (millis() - t0 < at) delay(1);
    const uint32_t v = readVccSwMv();
    const bool sda = digitalRead(PIN_I2C_SDA), scl = digitalRead(PIN_I2C_SCL);
    char lo[24] = "";
    if (v45) snprintf(lo, sizeof lo, " (0 dB: %lu mV)", (unsigned long)readVccSwLowMv());
    con("  off +%4lu ms: VCC_SW %4lu mV%s  SDA %s SCL %s (%d mV)\n", (unsigned long)at, (unsigned long)v, lo,
        sda ? "H" : "L", scl ? "H" : "L", readSclMv());
  }
  bpRow("after rail on/off, released");
  bpReleaseAll();
  if (v45)
    con("  v4.5 (R8/R12 on VCC_SW): rail off, VCC_SW should fall below 100 mV and stay there with every pin\n"
        "  released; SDA/SCL read L. A row that lifts it names the pin group feeding the rail.\n");
}

// ── 32.768 kHz crystal ──────────────────────────────────────────────────────
// TaleLight rtc_clock.cpp idea: enable the oscillator, probe with
// rtc_clk_cal() (a real frequency measurement against the 40 MHz XTAL, 0 on
// timeout) until it answers, then calibrate over 1024 cycles. The RTC slow
// clock is NOT switched to the crystal (the touch peripheral's timing is
// latched in slow-clock ticks), and the oscillator is turned off again.
void tXtal() {
  rtc_clk_32k_enable(false);
  delay(200);   // let a crystal started earlier in this boot stop
  const uint32_t budget = 3000;
  rtc_clk_32k_enable(true);
  const uint32_t t0 = millis();
  bool locked = false;
  for (;;) {
    if (rtc_clk_cal(RTC_CAL_32K_XTAL, 100) != 0) { locked = true; break; }
    if (millis() - t0 >= budget) break;
    delay(2);
  }
  int32_t lockMs = locked ? (int32_t)(millis() - t0) : -1;
  uint32_t cal = 0;
  if (locked) {
    delay(300);   // settle a little before the precise measurement
    cal = rtc_clk_cal(RTC_CAL_32K_XTAL, 1024);
  }
  rtc_clk_32k_enable(false);
  con("  lock %ld ms (budget %lu), cal %lu -> %lu Hz, %+ld ppm; RTC slow clock stays on %s\n", (long)lockMs,
      (unsigned long)budget, (unsigned long)cal, (unsigned long)slowClockHz(cal), (long)xtalPpm(cal),
      rtc_clk_slow_src_get() == SOC_RTC_SLOW_CLK_SRC_XTAL32K ? "XTAL" : "RC");
  Verdict v = evalXtal(locked, lockMs, cal, 100);
  report(v.status, "%s", v.text);
}

// ── Wi-Fi ───────────────────────────────────────────────────────────────────
static char sSsid[33] = "", sPass[65] = "";
void wifiSetCreds(const char *ssid, const char *pass) {
  snprintf(sSsid, sizeof sSsid, "%s", ssid ? ssid : "");
  snprintf(sPass, sizeof sPass, "%s", pass ? pass : "");
}
bool wifiHaveCreds() { return sSsid[0] != 0; }

static void wifiOff() {
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
}

void tWifiScan() {
  WiFi.persistent(false);   // never write credentials to NVS
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  const uint32_t t0 = millis();
  int n = WiFi.scanNetworks(false, true);
  uint32_t ms = millis() - t0;
  if (n < 0) {
    wifiOff();
    report(ST_FAIL, "scan failed (%d)", n);
    return;
  }
  int best = -1;
  for (int i = 0; i < n; i++)
    if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
  con("  %d network(s) in %lu ms\n", n, (unsigned long)ms);
  for (int i = 0; i < n && i < 8; i++)
    con("   %2d  %4d dBm  ch %2ld  %-32s %s\n", i + 1, (int)WiFi.RSSI(i), (long)WiFi.channel(i), WiFi.SSID(i).c_str(),
        WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "open" : "");
  String bestSsid = best >= 0 ? WiFi.SSID(best) : String("");
  int bestRssi = best >= 0 ? (int)WiFi.RSSI(best) : 0;
  WiFi.scanDelete();
  wifiOff();
  if (n == 0) report(ST_FAIL, "no networks seen (antenna/RF?)");
  else report(bestRssi > -80 ? ST_PASS : ST_WARN, "%d nets, best %d dBm (%.24s)", n, bestRssi, bestSsid.c_str());
}

void tWifiJoin() {
  if (!wifiHaveCreds()) {
    con("  no credentials: type  wifi <ssid> <password>  (RAM only, never stored or printed)\n");
    report(ST_SKIP, "no credentials given");
    return;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  const uint32_t t0 = millis();
  WiFi.begin(sSsid, sPass[0] ? sPass : nullptr);
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(100);
    if (skipRequested()) break;
  }
  uint32_t ms = millis() - t0;
  if (WiFi.status() != WL_CONNECTED) {
    int st = WiFi.status();
    wifiOff();
    report(ST_FAIL, "'%.20s' not joined in %lu ms (status %d)", sSsid, (unsigned long)ms, st);
    return;
  }
  IPAddress ip = WiFi.localIP();
  int rssi = WiFi.RSSI();
  long ch = (long)WiFi.channel();
  con("  joined '%s' in %lu ms: IP %s, RSSI %d dBm, ch %ld, BSSID %s\n", sSsid, (unsigned long)ms,
      ip.toString().c_str(), rssi, ch, WiFi.BSSIDstr().c_str());
  wifiOff();
  report(ST_PASS, "joined in %lu ms, %d dBm, IP %s", (unsigned long)ms, rssi, ip.toString().c_str());
}
