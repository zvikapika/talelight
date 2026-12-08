// Operator-assisted I/O tests (OLED, LEDs, encoder, buttons, touch, digital
// input) and the storage tests (SD, SPIFFS).
#include "hwtest.h"
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <SPIFFS.h>
#include <esp_partition.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <NeoPixelBus.h>

using namespace hwt;

void i2cBegin();
bool i2cProbe(uint8_t addr);
void i2cRelease();   // tests_core.cpp: Wire.end + SDA/SCL plain inputs

// ── LED strip ───────────────────────────────────────────────────────────────
// 1.1.0: the test drives expectedLedCount() pixels: `leds N`, or 64 (the most
// any product has) when not set. Pixels past the real strip go nowhere, so
// every pattern is chosen to read right on a SHORT strip (13 on a TaleLight)
// while 64 are driven: colour fills, running dots in every block of 5, and a
// static count pattern with a green marker on every 5th LED (pure logic:
// hwt::ledPatternColor, test/test_logic). The strip object always clocks out
// kLedMax pixels (2 ms per frame); pixels >= n are sent dark.
static NeoPixelBus<NeoGrbFeature, NeoEsp32I2s1800KbpsMethod> sStrip(kLedMax, PIN_LED);
static bool sStripBegun = false;

static void stripBegin() {
  if (sStripBegun) return;
  sStrip.Begin();
  sStripBegun = true;
}
static RgbColor rgb(uint32_t c) { return RgbColor((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
static void stripPattern(LedPattern p, uint16_t n, uint32_t phase, uint32_t fill) {
  stripBegin();
  const bool countSet = gSet.ledCount != 0;
  for (uint16_t i = 0; i < kLedMax; i++) sStrip.SetPixelColor(i, rgb(ledPatternColor(p, i, n, countSet, phase, fill)));
  sStrip.Show();
}
static void stripFill(uint32_t c, uint16_t n) { stripPattern(LP_FILL, n, 0, c); }
void ledsOff() { stripFill(0, 0); }
void ledsShowFirst(uint32_t c) { stripFill(c, 1); }
void ledsFill(uint32_t c) { stripFill(c, expectedLedCount()); }

// Low brightness on purpose: ~10 % of full per channel (white ~6 %).
static const uint32_t kColors[] = {0x1A0000, 0x001A00, 0x00001A, 0x101010};
static const char *kColorNames[] = {"red", "green", "blue", "white"};
static uint32_t sAnimT0;
static void pollColors() {
  uint32_t step = ((millis() - sAnimT0) / 1000) % 4;
  static uint32_t last = 99;
  if (step != last) {
    last = step;
    stripFill(kColors[step], expectedLedCount());
    con("[%s]", kColorNames[step]);
  }
  delay(5);
}
// Running dots: one lit LED in every block of 5, all stepping toward the far
// end every 200 ms, so the whole strip moves at once whatever its length.
static void pollDots() {
  uint32_t phase = (millis() - sAnimT0) / 200;
  static uint32_t last = 0xFFFFFFFF;
  if (phase != last) {
    last = phase;
    stripPattern(LP_DOTS, expectedLedCount(), phase, 0);
  }
  delay(2);
}
static void pollCount() {
  static uint32_t lastMs = 0;
  if (millis() - lastMs >= 500) {   // static frame, re-sent in case the strip glitched
    lastMs = millis();
    stripPattern(LP_COUNT, expectedLedCount(), 0, 0);
  }
  delay(5);
}

void tLeds() {
  railOn(false);
  const uint8_t n = expectedLedCount();
  const bool countSet = gSet.ledCount != 0;
  if (gAutoOnly) {   // nothing to measure without eyes: just exercise the bus
    stripFill(kColors[1], n);
    delay(300);
    ledsOff();
    railOff();
    report(ST_SKIP, "needs an operator (frames sent ok)");
    return;
  }
  if (countSet) con("  Driving %u LEDs (set with `leds %u`)\n", n, n);
  else con("  Driving %u LEDs (no `leds N` set; a shorter strip simply shows its own LEDs)\n", n);
  con("  1/3 Colours: red / green / blue / white on every LED (low brightness), repeating\n");
  sAnimT0 = millis();
  Answer colours = askYN("Every LED cycles red, green, blue, white in that order, same colour each?", pollColors);
  Answer dots = ANS_SKIP;
  if (!gAbort) {
    con("  2/3 Running dots: one lit LED in every 5, all stepping from LED 1 toward the far end\n");
    sAnimT0 = millis();
    dots = askYN("Dots step along the WHOLE strip, every LED lights in turn, none stuck on or dark?", pollDots);
  }
  long counted = -1;
  bool gotCount = false;
  if (!gAbort) {
    con("  3/3 Count: every LED dim white, every 5th LED (5, 10, 15 ...) GREEN");
    if (countSet) con(", LED %u (the last expected) RED\n", n);
    else con(" (no red last LED: no `leds N` set)\n");
    gotCount = askNumber("How many LEDs are lit? (count the greens x 5, plus the rest)", &counted, pollCount);
  }
  ledsOff();
  railOff();
  Verdict v = evalLeds(colours, dots, gotCount, counted, countSet ? n : 0);
  if (countSet && gotCount && counted != n) con("  The strip shows %ld but `leds %u` expects %u\n", counted, n, n);
  report(v.status, "%s", v.text);
}

// ── OLED (SH1106 128x64 @ 0x3C) ─────────────────────────────────────────────
static Adafruit_SH1106G sOled(128, 64, &Wire, -1);

static void oledFrameTest() {
  sOled.setRotation(0);
  sOled.clearDisplay();
  sOled.drawRect(0, 0, 128, 64, SH110X_WHITE);
  for (int y = 40; y < 62; y += 4)
    for (int x = 2; x < 126; x += 4)
      if (((x + y) / 4) % 2 == 0) sOled.fillRect(x, y, 2, 2, SH110X_WHITE);
  sOled.setTextColor(SH110X_WHITE);
  sOled.setTextSize(1);
  sOled.setCursor(4, 4);
  sOled.print("soundapp HW test");
  sOled.setCursor(4, 16);
  sOled.print("fw " HWTEST_VERSION);
  sOled.setCursor(4, 26);
  sOled.print("0123456789 ABCxyz");
  sOled.display();
}

void tOled() {
  railOn(false);
  // 1.2.3: 1 s (was 150 ms). The OLED sat back-powered (~1.2 V through
  // SDA/SCL) before the rail came up; give it a full POR, and fresh I2C.
  delay(1000);
  i2cRelease();
  i2cBegin();
  if (!i2cProbe(OLED_I2C_ADDR)) {
    railOff();
    report(ST_FAIL, "no ACK at 0x3C (OLED missing / not powered)");
    return;
  }
  if (!sOled.begin(OLED_I2C_ADDR, true)) {
    railOff();
    report(ST_FAIL, "SH1106 init failed");
    return;
  }
  oledFrameTest();
  if (gAutoOnly) {
    delay(500);
    sOled.clearDisplay();
    sOled.display();
    railOff();
    report(ST_INFO, "init + frame sent ok (not looked at)");
    return;
  }
  Answer a[4];
  a[0] = askYN("OLED: border, 3 text lines and a checker pattern visible?");
  sOled.fillRect(0, 0, 128, 64, SH110X_WHITE);
  sOled.display();
  a[1] = gAbort ? ANS_SKIP : askYN("OLED all WHITE (no dark pixels, lines or columns)?");
  sOled.clearDisplay();
  sOled.display();
  a[2] = gAbort ? ANS_SKIP : askYN("OLED all BLACK (no lit pixels)?");
  sOled.setRotation(2);
  sOled.clearDisplay();
  sOled.setTextColor(SH110X_WHITE);
  sOled.setTextSize(2);
  sOled.setCursor(4, 4);
  sOled.print("ROT 180");
  sOled.fillTriangle(64, 30, 54, 50, 74, 50, SH110X_WHITE);
  sOled.display();
  a[3] = gAbort ? ANS_SKIP : askYN("OLED shows 'ROT 180' + arrow UPSIDE DOWN compared to before?");
  sOled.setRotation(0);
  sOled.clearDisplay();
  sOled.display();
  sOled.oled_command(SH110X_DISPLAYOFF);
  railOff();
  int yes = 0, no = 0;
  for (Answer x : a) {
    yes += x == ANS_YES;
    no += x == ANS_NO;
  }
  static const char *kNames[] = {"pattern", "white", "black", "rot180"};
  char bad[48] = "";
  for (int i = 0; i < 4; i++)
    if (a[i] == ANS_NO) {
      size_t l = strlen(bad);
      snprintf(bad + l, sizeof bad - l, "%s%s", l ? "," : "", kNames[i]);
    }
  if (no) report(ST_FAIL, "bad: %s", bad);
  else if (yes == 4) report(ST_PASS, "pattern, white, black, rot180 ok");
  else report(yes ? ST_WARN : ST_SKIP, "%d/4 confirmed, rest skipped", yes);
}

// ── SD card (SPI) ───────────────────────────────────────────────────────────
static uint32_t xs(uint32_t &s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}

void tSd() {
  railOn(false);
  delay(100);
  SPI.begin(PIN_SD_CLK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  const uint32_t tm = millis();
  bool ok = SD.begin(PIN_SD_CS, SPI, SD_SPI_HZ, "/sd", 4);
  uint32_t mountMs = millis() - tm;
  if (!ok) {
    SPI.end();
    railOff();
    report(ST_FAIL, "no card / mount failed after %lu ms (card inserted? FAT32?)", (unsigned long)mountMs);
    return;
  }
  uint8_t type = SD.cardType();
  const char *tn = type == CARD_MMC ? "MMC" : type == CARD_SD ? "SDSC" : type == CARD_SDHC ? "SDHC/XC" : "unknown";
  uint64_t size = SD.cardSize(), total = SD.totalBytes(), used = SD.usedBytes();
  con("  %s, card %llu MB, FS %llu MB, used %llu MB, mount %lu ms @ %lu MHz\n", tn, size >> 20, total >> 20,
      used >> 20, (unsigned long)mountMs, (unsigned long)(SD_SPI_HZ / 1000000));
  const uint32_t kBytes = 1024UL * 1024UL, kBlk = 4096;
  if (total - used < kBytes + 65536) {
    SD.end();
    SPI.end();
    railOff();
    report(ST_WARN, "%s %lluMB mounted, too full for the 1 MiB test", tn, size >> 20);
    return;
  }
  static uint8_t buf[4096];
  const char *path = "/hwtest.tmp";
  File f = SD.open(path, FILE_WRITE);
  bool wOk = (bool)f;
  uint32_t seed = 0x12345678, t0 = millis();
  for (uint32_t off = 0; wOk && off < kBytes; off += kBlk) {
    for (uint32_t i = 0; i < kBlk; i += 4) {
      uint32_t v = xs(seed);
      memcpy(buf + i, &v, 4);
    }
    wOk = f.write(buf, kBlk) == kBlk;
  }
  if (f) f.close();
  uint32_t wMs = millis() - t0;
  bool rOk = false;
  uint32_t rMs = 0, badAt = 0xFFFFFFFF;
  if (wOk) {
    f = SD.open(path, FILE_READ);
    rOk = (bool)f && f.size() == kBytes;
    seed = 0x12345678;
    t0 = millis();
    for (uint32_t off = 0; rOk && off < kBytes; off += kBlk) {
      if (f.read(buf, kBlk) != (int)kBlk) { rOk = false; badAt = off; break; }
      for (uint32_t i = 0; i < kBlk; i += 4) {
        uint32_t v = xs(seed), got;
        memcpy(&got, buf + i, 4);
        if (got != v) { rOk = false; badAt = off + i; break; }
      }
    }
    rMs = millis() - t0;
    if (f) f.close();
  }
  bool delOk = SD.remove(path) && !SD.exists(path);
  SD.end();
  SPI.end();
  railOff();
  uint32_t wKBs = wMs ? kBytes / wMs : 0, rKBs = rMs ? kBytes / rMs : 0;   // bytes/ms = KB/s (1000)
  con("  write 1 MiB %lu ms (%lu KB/s), read+verify %lu ms (%lu KB/s), delete %s\n", (unsigned long)wMs,
      (unsigned long)wKBs, (unsigned long)rMs, (unsigned long)rKBs, delOk ? "ok" : "FAILED");
  if (!wOk) report(ST_FAIL, "%s %lluMB: write failed", tn, size >> 20);
  else if (!rOk) report(ST_FAIL, "%s: verify failed at byte %lu", tn, (unsigned long)badAt);
  else if (!delOk) report(ST_FAIL, "%s: delete failed", tn);
  else report(ST_PASS, "%s %lluMB, 1MiB w %luKB/s r %luKB/s verified", tn, size >> 20, (unsigned long)wKBs,
              (unsigned long)rKBs);
}

// ── SPIFFS (TalkieClockie keeps its word recordings here) ─────────────────
// Formats ONLY a partition that is completely erased (a fresh board: nothing
// to lose). One that holds data but doesn't mount is reported, never touched.
static int spiffsBlank() {   // 1 = all 0xFF, 0 = has data, -1 = no partition
  const esp_partition_t *p =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
  if (!p) return -1;
  static uint32_t chunk[1024];
  for (uint32_t off = 0; off < p->size; off += sizeof chunk) {
    if (esp_partition_read(p, off, chunk, sizeof chunk) != ESP_OK) return 0;
    for (uint32_t w : chunk)
      if (w != 0xFFFFFFFFu) return 0;
  }
  return 1;
}

void tSpiffs() {
  bool formatted = false;
  if (!SPIFFS.begin(false, "/spiffs", 4, "spiffs")) {
    int blank = spiffsBlank();
    if (blank < 0) { report(ST_FAIL, "no 'spiffs' partition in the table"); return; }
    if (blank == 0) { report(ST_FAIL, "holds data but not mountable (left untouched)"); return; }
    con("  partition is blank (fresh board): formatting it\n");
    if (!SPIFFS.begin(true, "/spiffs", 4, "spiffs")) { report(ST_FAIL, "blank and format/mount failed"); return; }
    formatted = true;
  }
  size_t total = SPIFFS.totalBytes(), used = SPIFFS.usedBytes();
  con("  SPIFFS %u KB, used %u KB\n", (unsigned)(total / 1024), (unsigned)(used / 1024));
  const uint32_t kBytes = 64 * 1024;
  if (total - used < kBytes + 16384) {
    SPIFFS.end();
    report(ST_WARN, "mounted %uKB, used %uKB: no room for 64 KB test", (unsigned)(total / 1024),
           (unsigned)(used / 1024));
    return;
  }
  static uint8_t buf[1024];
  const char *path = "/hwtest.tmp";
  File f = SPIFFS.open(path, FILE_WRITE);
  bool ok = (bool)f;
  uint32_t seed = 0xCAFEF00D;
  for (uint32_t off = 0; ok && off < kBytes; off += sizeof buf) {
    for (size_t i = 0; i < sizeof buf; i += 4) {
      uint32_t v = xs(seed);
      memcpy(buf + i, &v, 4);
    }
    ok = f.write(buf, sizeof buf) == sizeof buf;
  }
  if (f) f.close();
  bool vOk = false;
  if (ok) {
    f = SPIFFS.open(path, FILE_READ);
    vOk = (bool)f && f.size() == kBytes;
    seed = 0xCAFEF00D;
    for (uint32_t off = 0; vOk && off < kBytes; off += sizeof buf) {
      vOk = f.read(buf, sizeof buf) == (int)sizeof buf;
      for (size_t i = 0; vOk && i < sizeof buf; i += 4) {
        uint32_t v = xs(seed), got;
        memcpy(&got, buf + i, 4);
        vOk = got == v;
      }
    }
    if (f) f.close();
  }
  SPIFFS.remove(path);
  SPIFFS.end();
  report(ok && vOk ? ST_PASS : ST_FAIL, "%s%uKB (used %uKB), 64KB write %s verify %s", formatted ? "formatted blank; " : "", (unsigned)(total / 1024),
         (unsigned)(used / 1024), ok ? "ok" : "FAIL", vOk ? "ok" : "FAIL");
}

// ── Encoder ─────────────────────────────────────────────────────────────────
// TaleLight / StoryBox Gray-code transition table, both pins CHANGE.
static volatile long sEncCount = 0;
static volatile uint8_t sEncState = 0;
static const int8_t kEncTbl[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
static void IRAM_ATTR encIsr() {
  uint8_t a = digitalRead(PIN_ENC_A), b = digitalRead(PIN_ENC_B);
  uint8_t s = ((sEncState << 2) | (a << 1) | b) & 0x0F;
  sEncState = (a << 1) | b;
  int8_t st = kEncTbl[s];
  if (st) sEncCount = sEncCount + st;
}

static long encCount() {
  noInterrupts();
  long v = sEncCount;
  interrupts();
  return v;
}

// Waits for the knob to move, then for 1.5 s without movement. Returns the
// counts, or LONG_MIN if skipped / never moved within 20 s.
static long encPhase(const char *dir, int detents) {
  con("  >> Turn the knob %d click(s) %s, then let go (Enter = skip)\n", detents, dir);
  noInterrupts();
  sEncCount = 0;
  interrupts();
  uint32_t t0 = millis(), lastMove = 0;
  long last = 0;
  for (;;) {
    if (skipRequested()) return LONG_MIN;
    long c = encCount();
    if (c != last) {
      last = c;
      lastMove = millis();
      con("\r     counts %+ld (%+ld detents)   ", c, c / ENC_COUNTS_PER_DETENT);
    }
    if (lastMove && millis() - lastMove > 1500) break;
    if (!lastMove && millis() - t0 > 20000) {
      con("     no movement in 20 s\n");
      return 0;
    }
    delay(5);
  }
  con("\n");
  return last;
}

void tEncoder() {
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  delay(2);
  int a = digitalRead(PIN_ENC_A), b = digitalRead(PIN_ENC_B);
  con("  idle A=%d B=%d (detent rest is usually 1/1)\n", a, b);
  sEncState = (a << 1) | b;
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), encIsr, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), encIsr, CHANGE);
  int n = gSet.detents ? gSet.detents : 5;
  long cw = encPhase("CLOCKWISE", n);
  long ccw = (cw == LONG_MIN || gAbort) ? LONG_MIN : encPhase("COUNTER-CLOCKWISE", n);
  detachInterrupt(digitalPinToInterrupt(PIN_ENC_A));
  detachInterrupt(digitalPinToInterrupt(PIN_ENC_B));
  if (cw == LONG_MIN || ccw == LONG_MIN) {
    report(ST_SKIP, "skipped by operator");
    return;
  }
  Verdict v = evalEncoder(cw, ccw, n, ENC_COUNTS_PER_DETENT);
  report(v.status, "%s", v.text);
}

// ── Buttons (active LOW) ────────────────────────────────────────────────────
static void buttonTest(uint8_t pin, bool internalPullup, const char *what, const char *hint) {
  pinMode(pin, internalPullup ? INPUT_PULLUP : INPUT);
  delay(5);
  int lows = 0, flips = 0, prev = digitalRead(pin);
  for (int i = 0; i < 200; i++) {
    int v = digitalRead(pin);
    lows += v == LOW;
    flips += v != prev;
    prev = v;
    delayMicroseconds(500);
  }
  con("  GPIO%u idle: %s (%d/200 low, %d flips)\n", pin, lows == 0 ? "HIGH" : lows == 200 ? "LOW" : "MIXED", lows,
      flips);
  if (flips > 4) {
    report(ST_FAIL, "GPIO%u floating at idle (%d flips): %s", pin, flips, hint);
    return;
  }
  if (lows == 200) {
    report(ST_FAIL, "GPIO%u LOW at idle (stuck pressed / %s)", pin, hint);
    return;
  }
  con("  >> Press and release %s (Enter = skip)\n", what);
  Debouncer d;
  d.begin(false, 25, digitalRead(pin), millis());
  uint32_t t0 = millis(), downAt = 0, heldMs = 0;
  for (;;) {
    if (skipRequested()) {
      report(ST_SKIP, "skipped by operator");
      return;
    }
    int e = d.update(digitalRead(pin), millis());
    if (e > 0) { downAt = millis(); con("     pressed\n"); }
    if (e < 0 && downAt) { heldMs = millis() - downAt; con("     released (%lu ms)\n", (unsigned long)heldMs); break; }
    if (millis() - t0 > 20000) break;
    delay(2);
  }
  if (d.presses && d.releases) report(ST_PASS, "GPIO%u idle HIGH, press+release (%lu ms)", pin, (unsigned long)heldMs);
  else report(ST_FAIL, "GPIO%u: %s in 20 s", pin, d.presses ? "pressed, never released" : "no press seen");
}

void tKnobBtn() { buttonTest(PIN_KNOB_BTN, false, "the KNOB button", knobPullHint(gSet.board)); }

static bool backConfirmAbsent() { return gSet.board == REV_V3; }
void tBackBtn() {
  if (backConfirmAbsent()) { report(ST_SKIP, "GPIO5 not connected on v3"); return; }
  buttonTest(PIN_BACK_BTN, true, "the BACK button (GPIO5 to GND)", "button wiring");
}
void tConfirmBtn() {
  if (backConfirmAbsent()) { report(ST_SKIP, "GPIO26 not connected on v3"); return; }
  buttonTest(PIN_CONFIRM_BTN, true, "the CONFIRM button (GPIO26 to GND)", "button wiring");
}

// ── Capacitive touch (GPIO15 / T3) ──────────────────────────────────────────
static void touchStats(uint32_t ms, float *mean, float *sd, uint32_t *mn) {
  double s = 0, s2 = 0;
  uint32_t n = 0, lo = 0xFFFFFFFF;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    uint32_t v = touchRead(PIN_TOUCH);
    s += v;
    s2 += (double)v * v;
    if (v < lo) lo = v;
    n++;
    delay(10);
  }
  *mean = n ? (float)(s / n) : 0;
  *sd = n ? (float)sqrt(fmax(0.0, s2 / n - (s / n) * (s / n))) : 0;
  if (mn) *mn = lo;
}

void tTouch() {
  // 1.3.0: v4.5 has no touch pad: GPIO15 is the USB sense (R27/R28/C17).
  if (!revHasTouchPad(gSet.board)) {
    report(ST_SKIP, "board %s: GPIO15 = USB sense; touch = TTP223 (din)", boardName(gSet.board));
    return;
  }
  railOn(false);   // the product touches with the rail on: same pad loading
  con("  >> Hands OFF the touch pad: measuring in 2 s\n");
  delay(2000);
  float base, sd;
  touchStats(1000, &base, &sd, nullptr);
  con("     untouched: mean %.0f, sd %.1f\n", base, sd);
  con("  >> Now TOUCH and HOLD the pad (Enter = skip)\n");
  const float line = base * 0.90f;
  uint32_t t0 = millis(), below = 0, lowest = 0xFFFFFFFF;
  bool held = false;
  while (millis() - t0 < 15000) {
    if (skipRequested()) {
      railOff();
      report(ST_SKIP, "skipped; untouched %.0f sd %.1f", base, sd);
      return;
    }
    uint32_t v = touchRead(PIN_TOUCH);
    if (v < lowest) lowest = v;
    below = v < line ? below + 1 : 0;
    if (below >= 20) { held = true; break; }   // 200 ms under the 10 % line
    delay(10);
  }
  float tmean = (float)lowest, tsd = 0;
  if (held) touchStats(500, &tmean, &tsd, nullptr);
  con("     touched: %s %.0f (lowest %lu)\n", held ? "mean" : "never 10 % below; lowest", tmean, (unsigned long)lowest);
  con("  >> Release the pad\n");
  delay(1200);
  railOff();
  Verdict v = evalTouch(base, sd, tmean, 10);
  report(v.status, "%s", v.text);
}

// ── Digital touch input (GPIO34, TTP223 OUT, active HIGH) ──────────────────
// 1.4.0: on v4.5 the module runs from J10.2 = TOUCH34_PWR = VCC through JP5
// (as shipped), so the test runs with the rail OFF: that proves the always-on
// supply the deep-sleep wake needs (v4.5 B6). Up to v4.4 J10.2 is VCC_SW.
void tDin() {
  const bool alwaysOn = revTtpAlwaysOn(gSet.board);
  if (alwaysOn) {
    railOff();
    con("  board %s: rail OFF on purpose. %s\n", boardName(gSet.board), ttpPowerHint(gSet.board));
  } else {
    railOn(false);   // J10.2 (module supply) is VCC_SW
  }
  pinMode(PIN_DIGITAL_IN, INPUT);
  delay(300);      // TTP223 power-up calibration
  int highs = 0;
  for (int i = 0; i < 100; i++) {
    highs += digitalRead(PIN_DIGITAL_IN);
    delay(2);
  }
  con("  GPIO34 idle: %s (%d/100 high)\n", highs == 0 ? "LOW" : highs == 100 ? "HIGH" : "MIXED", highs);
  if (highs == 100) con("     HIGH at idle = 'pressed': module missing with a pull-up, or someone touching\n");
  if (highs > 0 && highs < 100) {
    con("     MIXED: floating input (no module and no pull) or noisy\n");
    if (alwaysOn) con("     rail is off: a TTP223 with no supply floats -- JP5 TOUCH34_PWR still bridged to VCC?\n");
  }
  if (highs > 0) con("     pulls on board %s: %s\n", boardName(gSet.board), dinPullHint(gSet.board));
  con("  >> Tap the sensor 3 times (Enter = skip)\n");
  Debouncer d;
  d.begin(true, 30, digitalRead(PIN_DIGITAL_IN), millis());
  uint32_t t0 = millis(), downAt = 0, lastLen = 0;
  while (millis() - t0 < 20000 && d.releases < 3) {
    if (skipRequested()) {
      railOff();
      report(ST_SKIP, "skipped; idle %s", highs == 0 ? "LOW" : "HIGH");
      return;
    }
    int e = d.update(digitalRead(PIN_DIGITAL_IN), millis());
    if (e > 0) downAt = millis();
    if (e < 0 && downAt) {
      lastLen = millis() - downAt;
      con("     tap %lu (%lu ms)\n", (unsigned long)d.releases, (unsigned long)lastLen);
    }
    delay(2);
  }
  railOff();
  Status s = (highs == 0 && d.releases >= 3) ? ST_PASS : ST_FAIL;
  report(s, "idle %s, %lu/3 taps (last %lu ms)%s", highs == 0 ? "LOW" : highs == 100 ? "HIGH" : "MIXED",
         (unsigned long)d.releases, (unsigned long)lastLen, alwaysOn ? ", rail off" : "");
}
