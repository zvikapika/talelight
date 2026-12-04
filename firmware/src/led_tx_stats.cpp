#include "led_tx_stats.h"

void LedTxStats::begin(uint32_t nowMs, const LedTxCounters &c) {
  _started = true;
  _recStartMs = nowMs;
  _recStart = c;
  _minStartMs = _secStartMs = nowMs;
  _minStartSent = _secStartSent = c.sent;
  _peak = 0;
  _n = 0;
  _lastLenS = 0;
}

void LedTxStats::closeMinute(uint32_t nowMs, const LedTxCounters &c) {
  uint32_t len = nowMs - _minStartMs;
  uint32_t frames = c.sent - _minStartSent;
  if (_n < LEDTX_REC_MINUTES) {
    _txX10[_n++] = len ? (uint32_t)((uint64_t)frames * 10000u / len) : 0;
    _lastLenS = (uint16_t)((len + 500) / 1000);
  }
  _minStartMs = nowMs;
  _minStartSent = c.sent;
}

void LedTxStats::emit(LedTxRecord *out, uint32_t nowMs, const LedTxCounters &c) {
  out->startUptimeS = _recStartMs / 1000;
  out->minutes = _n;
  out->lastLenS = _lastLenS;
  out->peakFps = _peak;
  out->frames = c.sent - _recStart.sent;
  out->same = c.same - _recStart.same;
  out->deferred = c.deferred - _recStart.deferred;
  for (uint8_t i = 0; i < LEDTX_REC_MINUTES; i++) out->txX10[i] = i < _n ? _txX10[i] : 0;
  begin(nowMs, c);
}

bool LedTxStats::poll(uint32_t nowMs, const LedTxCounters &c, LedTxRecord *out) {
  if (!_started) { begin(nowMs, c); return false; }
  uint32_t secLen = nowMs - _secStartMs;
  if (secLen >= 1000) {
    uint32_t fps = (uint32_t)((uint64_t)(c.sent - _secStartSent) * 1000u / secLen);
    if (fps > _peak) _peak = fps;
    _secStartMs = nowMs;
    _secStartSent = c.sent;
  }
  if (nowMs - _minStartMs >= _minuteMs) {
    closeMinute(nowMs, c);
    if (_n >= LEDTX_REC_MINUTES) { emit(out, nowMs, c); return true; }
  }
  return false;
}

bool LedTxStats::flush(uint32_t nowMs, const LedTxCounters &c, LedTxRecord *out) {
  if (!_started) return false;
  // Close the running second (a short tail is still a real rate).
  uint32_t secLen = nowMs - _secStartMs;
  if (secLen >= 200) {
    uint32_t fps = (uint32_t)((uint64_t)(c.sent - _secStartSent) * 1000u / secLen);
    if (fps > _peak) _peak = fps;
  }
  if (nowMs - _minStartMs >= 1000) closeMinute(nowMs, c);
  if (_n == 0) { begin(nowMs, c); return false; }
  emit(out, nowMs, c);
  return true;
}
