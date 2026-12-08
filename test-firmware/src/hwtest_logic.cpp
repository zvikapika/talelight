#include "hwtest_logic.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <strings.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

namespace hwt {

const char *statusName(Status s) {
  switch (s) {
    case ST_PASS: return "PASS";
    case ST_FAIL: return "FAIL";
    case ST_SKIP: return "SKIP";
    case ST_WARN: return "WARN";
    case ST_INFO: return "INFO";
    default:      return "-";
  }
}

int tokenize(const char *line, char tok[][kTokLen], int maxTok) {
  int n = 0;
  const char *p = line ? line : "";
  while (*p && n < maxTok) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!*p) break;
    int len = 0;
    bool quoted = false;
    if (*p == '"') { quoted = true; p++; }
    while (*p) {
      if (quoted) {
        if (*p == '\\' && p[1] == '"') { p++; }
        else if (*p == '"') { p++; break; }
      } else if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        break;
      }
      if (len < kTokLen - 1) tok[n][len++] = *p;
      p++;
    }
    tok[n][len] = 0;
    n++;
  }
  return n;
}

char *maskSecrets(const char *line, char *out, size_t outLen) {
  if (!out || outLen == 0) return out;
  out[0] = 0;
  const char *p = line ? line : "";
  while (*p == ' ' || *p == '\t') p++;
  // Is the command "wifi"?
  if (strncasecmp(p, "wifi", 4) != 0 || (p[4] && p[4] != ' ' && p[4] != '\t')) {
    snprintf(out, outLen, "%s", p);
    return out;
  }
  // Keep "wifi" + the SSID token exactly as typed; mask the rest.
  const char *q = p + 4;
  while (*q == ' ' || *q == '\t') q++;
  if (!*q) { snprintf(out, outLen, "%s", p); return out; }
  if (*q == '"') {
    q++;
    while (*q && !(*q == '"' && q[-1] != '\\')) q++;
    if (*q == '"') q++;
  } else {
    while (*q && *q != ' ' && *q != '\t') q++;
  }
  size_t keep = (size_t)(q - p);
  const char *rest = q;
  while (*rest == ' ' || *rest == '\t') rest++;
  if (keep >= outLen) keep = outLen - 1;
  memcpy(out, p, keep);
  out[keep] = 0;
  if (*rest) {
    size_t l = strlen(out);
    snprintf(out + l, outLen - l, " ****");
  }
  return out;
}

static void trimCopy(const char *in, char *out, size_t outLen) {
  while (*in && isspace((unsigned char)*in)) in++;
  size_t l = strlen(in);
  while (l > 0 && isspace((unsigned char)in[l - 1])) l--;
  if (l >= outLen) l = outLen - 1;
  memcpy(out, in, l);
  out[l] = 0;
  for (size_t i = 0; i < l; i++) out[i] = (char)tolower((unsigned char)out[i]);
}

Answer parseAnswer(const char *line) {
  char b[8];
  trimCopy(line ? line : "", b, sizeof b);
  if (!b[0]) return ANS_SKIP;
  if (!strcmp(b, "y") || !strcmp(b, "yes")) return ANS_YES;
  if (!strcmp(b, "n") || !strcmp(b, "no")) return ANS_NO;
  return ANS_INVALID;
}

bool parseInt(const char *s, long *out) {
  if (!s) return false;
  while (*s && isspace((unsigned char)*s)) s++;
  if (!*s) return false;
  char *end = nullptr;
  long v = strtol(s, &end, 10);
  if (end == s) return false;
  while (*end && isspace((unsigned char)*end)) end++;
  if (*end) return false;
  if (out) *out = v;
  return true;
}

static Verdict mk(Status s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static Verdict mk(Status s, const char *fmt, ...) {
  Verdict v;
  v.status = s;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(v.text, sizeof v.text, fmt, ap);
  va_end(ap);
  return v;
}

Verdict evalEncoder(long cw, long ccw, int expect, int cpd) {
  if (cpd <= 0) cpd = 4;
  if (cw == 0 && ccw == 0) return mk(ST_FAIL, "no counts either way (A/B dead?)");
  if (cw == 0 || ccw == 0)
    return mk(ST_FAIL, "cw=%ld ccw=%ld counts: one direction dead", cw, ccw);
  if ((cw > 0) == (ccw > 0))
    return mk(ST_FAIL, "cw=%ld ccw=%ld: same sign both ways (A or B stuck)", cw, ccw);
  // Round to detents.
  long dcw = (labs(cw) + cpd / 2) / cpd, dccw = (labs(ccw) + cpd / 2) / cpd;
  bool partial = (labs(cw) % cpd) != 0 || (labs(ccw) % cpd) != 0;
  bool countOk = expect <= 0 || (dcw == expect && dccw == expect);
  if (!countOk)
    return mk(ST_FAIL, "cw=%ld ccw=%ld counts = %ld/%ld detents, expected %d", cw, ccw, dcw, dccw, expect);
  if (cw < 0)
    return mk(ST_WARN, "%ld/%ld detents ok but CW counts NEGATIVE (A/B swapped vs FW)", dcw, dccw);
  return mk(partial ? ST_WARN : ST_PASS, "cw=+%ld ccw=%ld counts = %ld/%ld detents%s", cw, ccw, dcw, dccw,
            partial ? " (partial detent/bounce)" : "");
}

Verdict evalTouch(float base, float stdv, float touched, int minDropPct) {
  if (base < 1.0f) return mk(ST_FAIL, "untouched reads %.0f (pad/pin dead?)", base);
  float dropPct = (base - touched) * 100.0f / base;
  float drop = base - touched;
  if (dropPct < (float)minDropPct)
    return mk(ST_FAIL, "untouched %.0f (sd %.1f) touched %.0f: drop %.1f%% < %d%%", base, stdv, touched, dropPct,
              minDropPct);
  if (stdv * 10.0f > drop)
    return mk(ST_WARN, "untouched %.0f noisy (sd %.1f), touched %.0f, drop %.1f%%", base, stdv, touched, dropPct);
  return mk(ST_PASS, "untouched %.0f (sd %.1f) touched %.0f: drop %.1f%%", base, stdv, touched, dropPct);
}

Verdict evalBattery(uint32_t mv) {
  if (mv < 500) return mk(ST_FAIL, "%lu mV: no reading (no cell+no USB? divider?)", (unsigned long)mv);
  if (mv < 3000) return mk(ST_FAIL, "%lu mV: below 3.0 V", (unsigned long)mv);
  if (mv < 3300) return mk(ST_WARN, "%lu mV: low cell", (unsigned long)mv);
  if (mv <= 4250) return mk(ST_PASS, "%lu mV", (unsigned long)mv);
  if (!cellMissing(mv)) return mk(ST_WARN, "%lu mV: charging (cell at the charger's 4.2 V)", (unsigned long)mv);
  // 1.2.0: above kNoCellMv no cell is holding VBAT down -- it is the D32's
  // charger output alone (4.7-4.8 V measured on a v4.2 board). Not a board
  // fault: SKIP, not "over range FAIL" (1.0.0-1.1.0 failed it above 4.5 V).
  if (mv <= kVbatMaxMv) return mk(ST_SKIP, "no cell: %lu mV = USB charger output only", (unsigned long)mv);
  return mk(ST_FAIL, "%lu mV: over range (divider?)", (unsigned long)mv);
}

bool cellMissing(uint32_t mv) { return mv > kNoCellMv; }

uint32_t slowClockHz(uint32_t cal) {
  if (!cal) return 0;
  return (uint32_t)((1000000ULL << 19) / cal);
}

int32_t xtalPpm(uint32_t cal) {
  if (!cal) return 0;
  // 32768 Hz <=> cal = 2^19 * 1e6 / 32768 = 16 000 000 exactly.
  return (int32_t)(((int64_t)16000000 - (int64_t)cal) * 1000000 / (int64_t)cal);
}

Verdict evalXtal(bool locked, int32_t lockMs, uint32_t cal, int32_t maxPpm) {
  if (!locked) return mk(ST_FAIL, "did not start within the budget (10M bias? load caps? Y1?)");
  if (!cal) return mk(ST_FAIL, "started after %ld ms but calibration failed", (long)lockMs);
  int32_t ppm = xtalPpm(cal);
  if (ppm > maxPpm || ppm < -maxPpm)
    return mk(ST_WARN, "lock %ld ms, %lu Hz, %+ld ppm (off by > %ld)", (long)lockMs, (unsigned long)slowClockHz(cal),
              (long)ppm, (long)maxPpm);
  return mk(ST_PASS, "lock %ld ms, %lu Hz, %+ld ppm", (long)lockMs, (unsigned long)slowClockHz(cal), (long)ppm);
}

float sweepFreq(float f0, float f1, float t, float T) {
  if (T <= 0 || f0 <= 0 || f1 <= 0) return f0;
  if (t < 0) t = 0;
  if (t > T) t = T;
  return f0 * powf(f1 / f0, t / T);
}

void Debouncer::begin(bool ah, uint32_t db, bool raw, uint32_t now) {
  activeHigh = ah;
  debounceMs = db;
  lastRaw = raw;
  stable = (raw == activeHigh);
  lastChangeMs = now;
  presses = releases = 0;
}

int Debouncer::update(bool raw, uint32_t now) {
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChangeMs = now;
    return 0;
  }
  if (now - lastChangeMs < debounceMs) return 0;
  bool active = (raw == activeHigh);
  if (active == stable) return 0;
  stable = active;
  if (active) { presses++; return 1; }
  releases++;
  return -1;
}

int ledsDriven(int setting) { return setting >= 1 && setting <= kLedMax ? setting : kLedMax; }

uint32_t ledPatternColor(LedPattern p, int i, int n, bool countSet, uint32_t phase, uint32_t fillColor) {
  if (n > kLedMax) n = kLedMax;
  if (i < 0 || i >= n) return 0;
  switch (p) {
    case LP_FILL: return fillColor;
    case LP_DOTS: return (uint32_t)(i % 5) == phase % 5 ? kLedDot : 0;
    case LP_COUNT:
      if (countSet && i == n - 1) return kLedLast;
      return (i + 1) % 5 == 0 ? kLedMarker : kLedBase;
  }
  return 0;
}

Verdict evalLeds(Answer colours, Answer dots, bool gotCount, long counted, int expected) {
  const char *c = colours == ANS_YES ? "ok" : colours == ANS_NO ? "WRONG" : "-";
  const char *d = dots == ANS_YES ? "ok" : dots == ANS_NO ? "WRONG" : "-";
  char cnt[40];
  if (!gotCount) snprintf(cnt, sizeof cnt, "count -");
  else if (expected) snprintf(cnt, sizeof cnt, "%ld LEDs (expected %d)", counted, expected);
  else snprintf(cnt, sizeof cnt, "%ld LEDs (no leds N set)", counted);
  Status s;
  if (colours == ANS_NO || dots == ANS_NO) s = ST_FAIL;
  else if (gotCount && (counted < 1 || counted > kLedMax)) s = ST_FAIL;
  else if (gotCount && expected && counted != expected) s = ST_FAIL;
  else if (colours == ANS_YES && dots == ANS_YES && gotCount) s = ST_PASS;
  else s = ST_SKIP;
  return mk(s, "colours %s, dots %s; %s", c, d, cnt);
}

// ── Per-revision rules (1.3.0) ──────────────────────────────────────────────
bool revHasUsbSense(uint8_t rev) { return rev >= REV_V45 && rev < REV_COUNT; }
bool revHasTouchPad(uint8_t rev) { return rev < REV_V45; }
bool revPullupsOnVccSw(uint8_t rev) { return rev >= REV_V45 && rev < REV_COUNT; }

PullFit revPullFit(uint8_t rev) {
  if (rev <= REV_V41) return PULL_FIXED;
  if (rev == REV_V44) return PULL_0R_JP;
  if (rev >= REV_V45) return PULL_SOLDER_3PAD;
  return PULL_SOLDER_JP;   // v4.2, v4.3
}

const char *knobPullHint(uint8_t rev) {
  switch (revPullFit(rev)) {
    case PULL_FIXED: return "R10 10K pull-up (v3-v4.1): check R10 / J9";
    case PULL_0R_JP: return "JP3 BTN39 UP 0R (JLC-fitted on v4.4); JP4 open";
    case PULL_SOLDER_3PAD: return "bridge JP2 BTN39 centre+UP (3-pad, bottom), not DN";
    default: return "bridge JP3 BTN39 UP (bottom solder jumper), JP4 open";
  }
}

const char *dinPullHint(uint8_t rev) {
  switch (revPullFit(rev)) {
    case PULL_FIXED: return "R9 10K pull-up fitted: an unplugged module reads HIGH";
    case PULL_0R_JP: return "TTP223: JP1/JP2 0R open (or JP2 SW34 DN); JP1 only for a switch";
    case PULL_SOLDER_3PAD:
      return "TTP223: JP1 SW34 centre+DN or none; centre+UP only for a switch to GND, never all 3 pads";
    default: return "TTP223: JP2 SW34 DN or none; JP1 SW34 UP only for a switch to GND, never both";
  }
}

Verdict evalUsbPresent(int highs, int n, int mv) {
  char m[16];
  if (mv >= 0) snprintf(m, sizeof m, "%d mV", mv);
  else snprintf(m, sizeof m, "ADC2?");   // ADC2 busy (Wi-Fi)
  if (n <= 0) return mk(ST_FAIL, "no samples");
  if (highs == 0) return mk(ST_FAIL, "USB in, GPIO15 LOW %s (R27/R28/5V?)", m);
  if (highs < n) return mk(ST_FAIL, "USB in, GPIO15 unstable %d/%d hi %s", highs, n, m);
  if (mv >= 0 && mv < kUsbGoodMinMv) return mk(ST_WARN, "USB in: GPIO15 HIGH but only %s", m);
  return mk(ST_PASS, "USB in: GPIO15 HIGH, %s", m);
}

Verdict evalUsbAbsent(const UsbOffRun &r) {
  if (!r.seen) return mk(ST_WARN, "no unplug seen (stayed > %d mV)", kUsbUnplugMv);
  if (r.offMs < kUsbSettleMs + 1000)
    return mk(ST_WARN, "unplugged %lu ms only (need >= 4 s)", (unsigned long)r.offMs);
  if (r.highs > 0 || r.maxMv > kUsbVilMv)
    return mk(ST_FAIL, "cell: %d mV%s (B5819/R28?)", r.maxMv, r.highs ? " HIGH" : "");
  if (r.maxMv > kUsbAbsentMaxMv) return mk(ST_WARN, "cell: %d mV > 300 (B5819 leak?)", r.maxMv);
  if (!r.back) return mk(ST_WARN, "cell: LOW max %d mV, no replug seen", r.maxMv);
  if (r.maxMv < 0) return mk(ST_PASS, "cell: LOW %lus, HIGH again", (unsigned long)(r.offMs / 1000));
  return mk(ST_PASS, "cell: LOW max %d mV %lus, HIGH again", r.maxMv, (unsigned long)(r.offMs / 1000));
}

static int rank(Status s) {
  switch (s) {
    case ST_FAIL: return 5;
    case ST_WARN: return 4;
    case ST_PASS: return 3;
    case ST_INFO: return 2;
    case ST_SKIP: return 1;
    default: return 0;
  }
}
Status worse(Status a, Status b) { return rank(a) >= rank(b) ? a : b; }

Verdict evalRailOffIo(uint8_t rev, uint32_t vccSwMv, bool sdaHigh, bool sclHigh, bool oledAck) {
  const char *sda = sdaHigh ? "hi" : "lo", *scl = sclHigh ? "hi" : "lo";
  if (!revPullupsOnVccSw(rev))
    return mk(ST_INFO, "off: VCC_SW %lu mV, %s/%s, OLED %s (back-powered)", (unsigned long)vccSwMv, sda, scl,
              oledAck ? "ACK" : "-");
  if (vccSwMv >= kVccSwOffV45MaxMv)
    return mk(ST_FAIL, "off: VCC_SW %lu mV >= %lu (back-powered)", (unsigned long)vccSwMv,
              (unsigned long)kVccSwOffV45MaxMv);
  if (sdaHigh || sclHigh) return mk(ST_FAIL, "off: SDA %s SCL %s HIGH (pull-up on 3V3?)", sda, scl);
  return mk(ST_PASS, "off: VCC_SW %lu mV, SDA/SCL lo%s", (unsigned long)vccSwMv, oledAck ? ", OLED ACK?" : "");
}

Tally tally(const Result *r, int n) {
  Tally t = {0, 0, 0, 0, 0};
  for (int i = 0; i < n; i++) {
    switch (r[i].status) {
      case ST_PASS: t.pass++; break;
      case ST_FAIL: t.fail++; break;
      case ST_SKIP: t.skip++; break;
      case ST_WARN: t.warn++; break;
      case ST_INFO: t.info++; break;
      default: break;
    }
  }
  return t;
}

void formatSummary(const Result *r, int n, NameFn nameOf, LineFn emit, void *ctx) {
  char line[128];
  emit(ctx, "+--------------+------+----------------------------------------------------------+");
  emit(ctx, "| test         | res  | measured                                                 |");
  emit(ctx, "+--------------+------+----------------------------------------------------------+");
  for (int i = 0; i < n; i++) {
    const char *nm = nameOf ? nameOf(r[i].test) : "?";
    snprintf(line, sizeof line, "| %-12.12s | %-4s | %-56.56s |", nm ? nm : "?", statusName((Status)r[i].status),
             r[i].value);
    emit(ctx, line);
  }
  emit(ctx, "+--------------+------+----------------------------------------------------------+");
  Tally t = tally(r, n);
  snprintf(line, sizeof line, "TOTAL %d: %d PASS, %d FAIL, %d WARN, %d SKIP, %d INFO -> %s", n, t.pass, t.fail, t.warn,
           t.skip, t.info, t.fail ? "BOARD FAILED" : (n ? "NO FAILURES" : "nothing run"));
  emit(ctx, line);
}

bool putResult(Result *r, int *n, int cap, uint8_t test, Status s, const char *value) {
  int idx = -1;
  for (int i = 0; i < *n; i++)
    if (r[i].test == test) { idx = i; break; }
  if (idx < 0) {
    if (*n >= cap) return false;
    idx = (*n)++;
  }
  r[idx].test = test;
  r[idx].status = (uint8_t)s;
  snprintf(r[idx].value, sizeof r[idx].value, "%s", value ? value : "");
  return true;
}

}  // namespace hwt
