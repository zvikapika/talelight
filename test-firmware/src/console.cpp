// Serial console helpers: line input, y/n and number prompts.
#include "hwtest.h"
#include <stdarg.h>

using namespace hwt;

bool gAbort = false;

void con(const char *fmt, ...) {
  char buf[512];   // 1.3.0: 256 cut multi-line operator texts
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  Serial.print(buf);
}

static char sLine[160];
static size_t sLen = 0;
static bool sLastWasCr = false;

bool lineReady(char *buf, size_t len) {
  while (Serial.available()) {
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' && sLastWasCr) { sLastWasCr = false; continue; }   // CRLF = one Enter
    sLastWasCr = (c == '\r');
    if (c == '\r' || c == '\n') {
      sLine[sLen] = 0;
      snprintf(buf, len, "%s", sLine);
      memset(sLine, 0, sizeof sLine);   // no stale copy (e.g. a Wi-Fi password)
      sLen = 0;
      return true;
    }
    if (c == 8 || c == 127) {   // backspace
      if (sLen) sLen--;
      continue;
    }
    if (c < 32) continue;
    if (sLen < sizeof sLine - 1) sLine[sLen++] = (char)c;
  }
  return false;
}

bool waitLine(char *buf, size_t len, uint32_t timeoutMs, void (*poll)()) {
  const uint32_t t0 = millis();
  for (;;) {
    if (lineReady(buf, len)) return true;
    if (timeoutMs && millis() - t0 >= timeoutMs) return false;
    if (poll) poll();
    else delay(5);
  }
}

static bool isQuit(const char *l) {
  return (l[0] == 'q' || l[0] == 'Q') && (l[1] == 0 || l[1] == ' ' || l[1] == '\r');
}

Answer askYN(const char *q, void (*poll)(), uint32_t timeoutMs) {
  char l[40];
  for (;;) {
    con("  ? %s [y/n, Enter=skip] ", q);
    if (!waitLine(l, sizeof l, timeoutMs, poll)) {
      con("(timeout -> skip)\n");
      return ANS_SKIP;
    }
    con("%s\n", l);
    if (isQuit(l)) {
      gAbort = true;
      return ANS_SKIP;
    }
    Answer a = parseAnswer(l);
    if (a != ANS_INVALID) return a;
    con("    please answer y or n (Enter = skip, q = abort)\n");
  }
}

bool askNumber(const char *q, long *out, void (*poll)(), uint32_t timeoutMs) {
  char l[40];
  for (;;) {
    con("  ? %s [number, Enter=skip] ", q);
    if (!waitLine(l, sizeof l, timeoutMs, poll)) {
      con("(timeout -> skip)\n");
      return false;
    }
    con("%s\n", l);
    if (isQuit(l)) { gAbort = true; return false; }
    if (parseAnswer(l) == ANS_SKIP) return false;
    if (parseInt(l, out)) return true;
    con("    not a number\n");
  }
}

bool skipRequested() {
  char l[40];
  if (!lineReady(l, sizeof l)) return false;
  if (isQuit(l)) gAbort = true;
  return true;
}
