#include "led_frame_gate.h"
#include <stdlib.h>
#include <string.h>

LedFrameGate::~LedFrameGate() { free(_last); }

bool LedFrameGate::configure(size_t frameBytes, uint16_t minIntervalMs, bool skipUnchanged) {
  if (frameBytes != _bytes) {
    free(_last);
    _last = nullptr;
    _bytes = 0;
    if (frameBytes) {
      _last = (uint8_t *)malloc(frameBytes);
      if (!_last) return false;
      _bytes = frameBytes;
    }
  }
  _minIntervalMs = minIntervalMs;
  _skipUnchanged = skipUnchanged;
  _haveLast = false;
  _haveSentTime = false;
  _pending = false;
  _sent = _same = _deferred = 0;
  return true;
}

LedFrameVerdict LedFrameGate::check(const uint8_t *frame, uint32_t nowMs) const {
  if (!enabled()) return LED_FRAME_SEND;
  if (_skipUnchanged && _haveLast && memcmp(frame, _last, _bytes) == 0) return LED_FRAME_SAME;
  // Unsigned subtraction: correct across the 49-day millis() wrap.
  if (_minIntervalMs && _haveSentTime && (uint32_t)(nowMs - _lastSentMs) < _minIntervalMs)
    return LED_FRAME_DEFER;
  return LED_FRAME_SEND;
}

LedFrameVerdict LedFrameGate::offer(const uint8_t *frame, uint32_t nowMs) {
  LedFrameVerdict v = check(frame, nowMs);
  switch (v) {
    case LED_FRAME_SEND:
      if (_bytes) { memcpy(_last, frame, _bytes); _haveLast = true; }
      _lastSentMs = nowMs;
      _haveSentTime = true;
      _pending = false;
      _sent++;
      break;
    case LED_FRAME_SAME:
      _pending = false;   // the strip already shows this frame
      _same++;
      break;
    case LED_FRAME_DEFER:
      _pending = true;
      _deferred++;
      break;
  }
  return v;
}

uint32_t LedFrameGate::waitMs(uint32_t nowMs) const {
  if (!_pending || !_minIntervalMs || !_haveSentTime) return 0;
  uint32_t since = (uint32_t)(nowMs - _lastSentMs);
  return since >= _minIntervalMs ? 0 : _minIntervalMs - since;
}
