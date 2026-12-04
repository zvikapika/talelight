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
//   4251..4500    WARN  charging, or USB with no cell (charger output)
//   > 4500        FAIL  over-range
Verdict evalBattery(uint32_t mv);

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
