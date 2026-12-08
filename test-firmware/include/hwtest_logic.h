#pragma once
// Pure logic of the soundapp hardware test firmware: no Arduino, no ESP-IDF.
// Built for the board AND for `pio test -e native` (test/test_logic).
#include <stddef.h>
#include <stdint.h>

// Board revisions, oldest first (affects expectations only, never pins).
// 1.3.0: moved here from hwtest.h so the per-revision rules below are
// host-testable. The index is stored in NVS: only ever append.
enum BoardRev : uint8_t { REV_V3 = 0, REV_V4, REV_V41, REV_V42, REV_V43, REV_V44, REV_V45, REV_COUNT };

namespace hwt {

enum Status : uint8_t { ST_NONE = 0, ST_PASS, ST_FAIL, ST_SKIP, ST_WARN, ST_INFO };
const char *statusName(Status s);   // "PASS", "FAIL", ... ("-" for NONE)

// ── Console line parsing ─────────────────────────────────────────────────────
// Splits a command line into at most maxTok tokens of at most tokLen-1 chars
// (longer ones are cut). Spaces/tabs separate; "double quotes" group a token
// with spaces ("wifi \"My Net\" secret"); \" inside quotes is a literal quote.
// Returns the token count.
static const int kMaxTokens = 6;
static const int kTokLen = 72;
int tokenize(const char *line, char tok[][kTokLen], int maxTok);

// Copy of `line` safe to print back: for `wifi <ssid> <pass...>` everything
// after the SSID becomes "****". Other commands unchanged. Returns out.
char *maskSecrets(const char *line, char *out, size_t outLen);

// y / yes / n / no (any case) / empty = skip.
enum Answer : uint8_t { ANS_INVALID = 0, ANS_YES, ANS_NO, ANS_SKIP };
Answer parseAnswer(const char *line);

// Whole decimal integer (optional sign, surrounding spaces). false on junk.
bool parseInt(const char *s, long *out);

// ── Evaluators (status + one line of measured values) ──────────────────────
struct Verdict {
  Status status;
  char text[96];
};

// Encoder: counts seen while the operator turned `expectDetents` clicks
// clockwise, then the same counter-clockwise. Product convention: CW = +.
Verdict evalEncoder(long cwCounts, long ccwCounts, int expectDetents, int countsPerDetent);

// Capacitive touch (classic ESP32: reading DROPS on touch). PASS when the
// touched level is at least minDropPct below the untouched mean and the
// untouched noise (stddev) is below a tenth of the drop.
Verdict evalTouch(float untouchedMean, float untouchedStd, float touchedMean, int minDropPct);

// Resting cell voltage at the divider (mV, already x2).
//   < 500         FAIL  no reading (divider / ADC / no cell and no USB)
//   500..2999     FAIL  cell below 3.0 V (or a bad reading)
//   3000..3299    WARN  low cell
//   3300..4250    PASS
//   4251..4350    WARN  charging (cell at the charger's CV voltage)
//   4351..5300    SKIP  no cell: the D32's charger output alone (1.2.0;
//                       was WARN up to 4.5 V / FAIL "over range" above)
//   > 5300        FAIL  over-range (divider fault)
Verdict evalBattery(uint32_t mv);

// 1.2.0 no-cell guard: VBAT (rail off) above this = no 18650 cell, only the
// D32's USB charger output (measured 4756 mV on a v4.2 board). Switching the
// rail then drops the board's USB serial link (bench, 1.2.0), so the rail
// tests are skipped unless the operator types `force`.
static const uint32_t kNoCellMv = 4350;
static const uint32_t kVbatMaxMv = 5300;
bool cellMissing(uint32_t mv);

// RTC slow-clock calibration value (rtc_clk_cal(): microseconds per slow
// clock cycle, Q13.19) -> Hz and ppm vs 32768 Hz.
uint32_t slowClockHz(uint32_t cal);
int32_t xtalPpm(uint32_t cal);
// Crystal verdict: FAIL unless it locked (cal != 0) within the budget;
// WARN when |ppm| > maxPpm (it runs, but far off 32768 Hz).
Verdict evalXtal(bool locked, int32_t lockMs, uint32_t cal, int32_t maxPpm);

// Exponential sweep: frequency at time t of a T-long sweep f0 -> f1.
float sweepFreq(float f0, float f1, float t, float T);

// Debounced level tracker for a polled input (digital touch input, buttons).
struct Debouncer {
  bool activeHigh = true;
  uint32_t debounceMs = 30;
  bool stable = false;        // debounced "active"
  bool lastRaw = false;
  uint32_t lastChangeMs = 0;
  uint32_t presses = 0;       // inactive -> active transitions
  uint32_t releases = 0;
  void begin(bool activeHigh_, uint32_t debounceMs_, bool rawLevel, uint32_t nowMs);
  // Feed a raw pin level. Returns +1 on a debounced press, -1 on release.
  int update(bool rawLevel, uint32_t nowMs);
};

// ── LED strip patterns (1.1.0) ──────────────────────────────────────────────
// The test drives kLedMax pixels unless `leds N` sets the expected count
// (0 = not set). Every pattern must read correctly on a SHORT strip (13 on a
// TaleLight) when the test drives 64: nothing depends on pixels past the
// real strip's end being there.
static const int kLedMax = 64;
int ledsDriven(int ledCountSetting);   // setting 1..64 -> it; 0 / junk -> kLedMax

enum LedPattern : uint8_t {
  LP_FILL,    // pixels 1..n all `fillColor`
  LP_DOTS,    // one lit pixel in every block of 5, all moving toward the far
              // end (pixel i lit when i % 5 == phase % 5): every pixel blinks
              // once per 5 steps on a strip of ANY length
  LP_COUNT,   // static count pattern: dim white; every 5th LED (5, 10, 15...)
              // green; the LAST driven LED (n) red, but only when the count
              // was set (`leds N`): with the 64 default a red LED would sit
              // past the end of a shorter strip, so none is promised
};
static const uint32_t kLedBase   = 0x080808;   // dim white
static const uint32_t kLedMarker = 0x001A00;   // green: every 5th LED
static const uint32_t kLedLast   = 0x1A0000;   // red: LED n (count set)
static const uint32_t kLedDot    = 0x101010;   // running dots
// Colour (0xRRGGBB) of pixel i (0-based) for pattern p; n = pixels driven,
// countSet = the operator set n with `leds N`. Pixels >= n are off.
uint32_t ledPatternColor(LedPattern p, int i, int n, bool countSet, uint32_t phase, uint32_t fillColor);

// LED verdict. colours / dots: the operator's y/n. counted = the number of
// LEDs on the strip read off the count pattern (gotCount false = skipped).
// expected = `leds N` (0 = not set: any count 1..64 is reported, not judged).
Verdict evalLeds(Answer colours, Answer dots, bool gotCount, long counted, int expected);

// ── Per-revision rules (1.3.0) ──────────────────────────────────────────────
bool revHasUsbSense(uint8_t rev);      // v4.5+: GPIO15 = USB-present sense (R27/R28/C17)
bool revHasTouchPad(uint8_t rev);      // v3-v4.4: GPIO15 = native touch T3 (gone on v4.5)
bool revPullupsOnVccSw(uint8_t rev);   // v4.5+: I2C pull-ups R8/R12 on VCC_SW (no rail-off back-powering)
// How the GPIO34 / GPIO39 pulls are fitted.
enum PullFit : uint8_t {
  PULL_FIXED,      // v3-v4.1: R9 / R10 10K pull-ups fitted, no jumpers
  PULL_SOLDER_JP,  // v4.2, v4.3: JP1-JP4 bottom 2-pad solder jumpers (JP1 SW34 UP, JP2 SW34 DN,
                   //   JP3 BTN39 UP, JP4 BTN39 DN), all open as shipped
  PULL_0R_JP,      // v4.4: JP1-JP4 0805 0R positions, JP3 (BTN39 UP) fitted by JLC
  PULL_SOLDER_3PAD,  // v4.5: one bottom 3-pad jumper per pin, JP1 = SW34, JP2 = BTN39; centre = pin,
                     //   UP side -> 10K -> VCC, DN side -> 10K -> GND. Amendment 2 (final, ordered):
                     //   JP2 factory-bridged centre+UP by a cuttable copper neck, JP1 open
};
PullFit revPullFit(uint8_t rev);
// One-line operator hints: what gives GPIO39 (knob) / GPIO34 (TTP223) its level.
const char *knobPullHint(uint8_t rev);
const char *dinPullHint(uint8_t rev);

// ── 1.4.0: more per-revision rules ──────────────────────────────────────────
// v4.5 amendment 2: JP5 TOUCH PWR on J10 pin 2 (/TOUCH_PWR, silk "TOUCH34_PWR"),
// factory-bridged centre + VCC (pad labels VCC_SW / TOUCH34_PWR / VCC): the
// TTP223 runs from the always-on 3V3 and works with the rail off.
bool revTouchPwrJumper(uint8_t rev);   // v4.5+
// J10 pin 2 (the TTP223 supply) is on with the rail off, as shipped: v4.5+
// (JP5 = VCC). Up to v4.4 J10.2 is VCC_SW (the module must be wired to J22).
bool revTtpAlwaysOn(uint8_t rev);
const char *ttpPowerHint(uint8_t rev);  // one line: where the TTP223 gets its supply
bool revAmpOnBoard(uint8_t rev);        // v4.3+: PAM8403 U4 on the board + /MUTE_N RC
bool revHasProtection(uint8_t rev);     // v4.4+: DW01A U5 + FS8205A Q5 cell protection
// PAM8403 gain: 20 dB (v3-v4.3: R17/R18 10K) or 13 dB (v4.4+: 47K). The
// products compensate a 13 dB board with ampGainDb 13 = x 65/28 (+7.32 dB).
uint8_t revAmpGainDb(uint8_t rev);
float ampGainComp(uint8_t rev);         // 1.0 or 65/28
static const int kAmpGain13Num = 65, kAmpGain13Den = 28;

// ── 1.4.0: rail-off ("sleep") levels of GPIO39 / GPIO34 / VCC_SW (S1) ─────
// ESP32 input thresholds: VIL 0.25 x VDD, VIH 0.75 x VDD. Between them a
// pin's level is undefined (an ext0/ext1 wake source there can fire at
// once or never). VDD is the D32's 3V3, taken as nominal (not measurable).
static const int kVddNomMv = 3300;
enum LevelBand : uint8_t { LB_LOW = 0, LB_MID, LB_HIGH };
LevelBand levelBand(int mv, int vddMv);
const char *bandName(LevelBand b);   // "LO" / "MID" / "HI"
struct SleepLevels {
  int g39Mv, g34Mv;          // ADC1 (12 dB), rail off, pins parked
  int g39Highs, g34Highs;    // digital HIGH samples of n
  int n;
  int vccSwMv;               // R6 / GPIO36 (v4.5: 0 dB range)
};
// knobExpected: TaleLight profile (a knob on J9 that must wake the device).
// PASS: GPIO39 HIGH (knob idle, wake armable), GPIO34 LOW (TTP223 idle),
// v4.5: VCC_SW < 100 mV. WARN otherwise; `why` gets the first reason
// (S1 knob-wake risk, JP5/TTP223 power, ext0 instant wake, fed VCC_SW).
// Before v4.5 a GPIO34 that floats with the rail off is expected (J10.2 =
// VCC_SW) and VCC_SW is back-powered: neither is judged.
Verdict evalSleepLevels(uint8_t rev, bool knobExpected, const SleepLevels &l, char *why, size_t whyLen);

// ── 1.4.0: the `sleep` test (ext1 knob + ext0 TTP223 armed together) ──────
enum WakeCause : uint8_t { WC_UNDEF = 0, WC_TIMER, WC_EXT0, WC_EXT1, WC_OTHER };
enum WakeExpect : uint8_t { WE_QUIET = 0, WE_KNOB, WE_TOUCH };
static const int32_t kWakeLoopMs = 1000;     // an ext wake sooner than this after sleep entry = wake-loop
static const uint32_t kQuietSleepMs = 5000;  // the quiet round: timer only, nobody touches anything
Verdict evalWake(WakeExpect e, WakeCause c, int64_t sleptMs, uint32_t timerMs);

// ── 1.4.0: `mute` -- the rail-on/off sequence against the /MUTE_N RC (v4.3+) ──
// /MUTE_N (TP7) itself has no GPIO; what the MCU can time is POWER_CTRL,
// the I2S start/stop and VCC_SW (R6 -> GPIO36). The RC un-mutes SHDN 26-58
// ms after POWER_CTRL is fully on (v4.4 review N5: MUTE_N starts at
// 0.3-0.45 V after the PWM ramp) and XSMT later; it mutes ~0.35 ms after
// POWER_CTRL goes LOW (D1 + R22).
static const int32_t kShdnEarliestMs = 26;   // earliest un-mute after fully on
static const int32_t kI2sMarginMs = 6;       // I2S silence wanted >= this before it
static const uint32_t kVccSwUpMv = 2800;
struct MuteTiming {
  bool vccUp;               // VCC_SW reached kVccSwUpMv
  int32_t vccUpMs;          // when, relative to POWER_CTRL fully on (negative = during the ramp)
  int32_t i2sAfterFullMs;   // I2S silence start, relative to fully on (-1 = not started)
  int32_t stopToLowMs;      // I2S stopped -> POWER_CTRL LOW (rail-off order)
  int vccSwOff1msMv;        // VCC_SW 1 ms after POWER_CTRL LOW (-1 = not sampled)
};
Verdict evalMute(uint8_t rev, const MuteTiming &m);

// ── 1.4.0: battery protection gates (v4.4 review G1-G3, v4.5 review S5) ───
// DW01A (PUOLOP) thresholds, from the datasheet (v4.4 CHANGES section 2).
static const uint32_t kOdCutMinMv = 2400, kOdCutMaxMv = 2600;   // over-discharge cut
static const uint32_t kOdRelMinMv = 2800, kOdRelMaxMv = 3000;   // over-discharge release
static const uint32_t kOcMinMv = 130, kOcMaxMv = 170;           // over-current, across Q5
static const int kG1MinTries = 10;
// G1: cell (re)inserted with the board attached, no USB: it must boot every
// time. cellBoots = power-on boots the firmware saw without USB. When the
// board cannot sense USB (before v4.5) the count also holds the boot(s) of
// plugging USB back / opening the monitor: up to 2 extra are allowed.
Verdict evalG1(long insertions, uint32_t cellBoots, bool usbSensed);
// G2: no DW01A trip under the worst normal load (100 % volume, LEDs at the
// product maximum, Wi-Fi) at 4.2 / 3.6 / 3.3 V, and over 200 hard rail-ons.
enum G2Kind : uint8_t { G2K_LOAD = 1, G2K_RAIL = 2 };
enum G2State : uint8_t { G2_NONE = 0, G2_RUNNING, G2_DONE, G2_USB, G2_LOST, G2_ABORT };
struct G2Rec {
  uint8_t kind, state;
  uint16_t pad;
  uint32_t target, done;     // LOAD: seconds; RAIL: rail-ons
  uint32_t vStartMv, vMinMv;
};
static const int kG2Slots = 4;   // load at >= 4.0 V, 3.45-4.0 V, < 3.45 V; rail-ons
int g2Slot(uint8_t kind, uint32_t vStartMv);
const char *g2SlotName(int slot);
Verdict evalG2(const G2Rec &r);

// ── USB-present sense on GPIO15 (v4.5+) ────────────────────────────────────
// R27 100K from the D32's VBUS (/5V) over R28 150K + C17 100n: 3.00 V at
// 5.00 V USB, 2.85 V at 4.75 V, 0 V without USB. Read with NO pull (the
// ~45K internal pull-up alone would lift a no-USB pin to ~2.2 V).
static const int kUsbGoodMinMv = 2600;     // below: WARN (VBUS < ~4.3 V or a divider off-value)
static const int kUsbUnplugMv = 2400;      // below this (or digital LOW) = USB unplugged
static const int kUsbAbsentMaxMv = 300;    // v4.5 CHANGES B3: cell only < 0.3 V
static const int kUsbVilMv = 825;          // ESP32 VIL (0.25 x 3.3 V): above = FAIL
static const uint32_t kUsbSettleMs = 3000; // after the unplug: VBUS caps bleed down through the D32's R5 100K
// USB connected (the console is talking): `highs` of `n` digital samples
// HIGH, mv = ADC2_CH3 reading (-1 = ADC2 busy).
Verdict evalUsbPresent(int highs, int n, int mv);
// Cell-only phase (the operator unplugs USB; the board keeps sampling).
struct UsbOffRun {
  bool seen;        // an unplug was detected (mV < kUsbUnplugMv or digital LOW)
  uint32_t offMs;   // how long it stayed unplugged
  int maxMv;        // highest GPIO15 mV after kUsbSettleMs (-1 = never settled / no ADC)
  int highs;        // digital HIGH samples after kUsbSettleMs
  bool back;        // HIGH again (USB plugged back in) before the timeout
};
Verdict evalUsbAbsent(const UsbOffRun &r);
// The worse of two results (FAIL > WARN > PASS > INFO > SKIP > NONE).
Status worse(Status a, Status b);

// ── Rail-off VCC_SW / I2C picture (1.2.3 INFO; v4.5: pass criteria) ─────────
// v3-v4.4: R8/R12 pull-ups on the always-on 3V3 back-power VCC_SW through
// SDA/SCL and the OLED (~1.1 V): INFO only. v4.5: they sit on VCC_SW, so
// with the rail off VCC_SW must read < kVccSwOffV45MaxMv and SDA/SCL LOW.
// The rail-off OLED answer is reported, never judged (the probe's own
// internal pull-ups feed the bus while it runs).
static const uint32_t kVccSwOffV45MaxMv = 100;
Verdict evalRailOffIo(uint8_t rev, uint32_t vccSwMv, bool sdaHigh, bool sclHigh, bool oledAck);

// ── Results + summary table ────────────────────────────────────────────────
struct Result {
  uint8_t test;     // index into the test table (0xFF = unused)
  uint8_t status;   // Status
  char value[58];   // measured values, one line
};

struct Tally {
  int pass, fail, skip, warn, info;
};
Tally tally(const Result *r, int n);

// Writes the summary table through `emit` (one call per line, no '\n').
// nameOf(test) gives the test name.
typedef void (*LineFn)(void *ctx, const char *line);
typedef const char *(*NameFn)(uint8_t test);
void formatSummary(const Result *r, int n, NameFn nameOf, LineFn emit, void *ctx);

// Stores (or replaces, for a re-run of the same test) a result. Returns
// false if the table is full.
bool putResult(Result *r, int *n, int cap, uint8_t test, Status s, const char *value);

}  // namespace hwt
