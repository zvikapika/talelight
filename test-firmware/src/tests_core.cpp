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
  con("  USB 5V: not sensed on this board (no GPIO on /5V)\n");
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

// ── rail ────────────────────────────────────────────────────────────────────
void ledsShowFirst(uint32_t rgb);   // tests_io.cpp

void tRail() {
  railOff();
  delay(300);
  uint32_t mvOff = readVbatMv();
  bool oledOff = i2cProbe(OLED_I2C_ADDR);
  railOn(false);
  delay(300);   // OLED power-on
  uint32_t mvOn = readVbatMv();
  bool oledOn = i2cProbe(OLED_I2C_ADDR);
  con("  VBAT rail off %lu mV, rail on %lu mV (sag %ld mV)\n", (unsigned long)mvOff, (unsigned long)mvOn,
      (long)mvOff - (long)mvOn);
  con("  OLED 0x3C answers: rail off %s, rail on %s\n", oledOff ? "YES" : "no", oledOn ? "YES" : "no");
  Status autoSt = ST_SKIP;
  const char *autoTxt = "no device on the rail to probe";
  if (profileHasOled()) {
    if (oledOn && !oledOff) { autoSt = ST_PASS; autoTxt = "OLED follows rail"; }
    else if (oledOn && oledOff) { autoSt = ST_WARN; autoTxt = "OLED answers with rail OFF too"; }
    else { autoSt = ST_SKIP; autoTxt = "no OLED answering"; }
  }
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
  // Idle levels before the controller drives the pins: the pull-ups are on
  // the always-on 3V3, so both lines must read HIGH even with the rail off.
  if (sWire) {   // release the pins from the I2C peripheral first
    Wire.end();
    sWire = false;
  }
  pinMode(PIN_I2C_SDA, INPUT);
  pinMode(PIN_I2C_SCL, INPUT);
  delay(2);
  bool sdaHi = digitalRead(PIN_I2C_SDA), sclHi = digitalRead(PIN_I2C_SCL);
  railOn(false);
  delay(300);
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
  con("  idle levels SDA %s SCL %s; %d device(s): %s\n", sdaHi ? "HIGH" : "LOW", sclHi ? "HIGH" : "LOW", n,
      n ? found : "none");
  if (!sdaHi || !sclHi) {
    report(ST_FAIL, "SDA %s SCL %s idle (pull-up missing / line shorted)", sdaHi ? "hi" : "LOW", sclHi ? "hi" : "LOW");
  } else if (profileHasOled() && !oled) {
    report(ST_FAIL, "OLED 0x3C missing; found: %s", n ? found : "none");
  } else {
    report(ST_PASS, "pull-ups ok; %s", n ? found : "no devices (none expected)");
  }
  railOff();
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
