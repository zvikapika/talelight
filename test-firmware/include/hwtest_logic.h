#pragma once
// Pure logic of the soundapp hardware test firmware: no Arduino, no ESP-IDF.
// Built for the board AND for `pio test -e native` (test/test_logic).
#include <stddef.h>
#include <stdint.h>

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
