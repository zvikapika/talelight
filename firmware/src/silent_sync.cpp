// FW 3.7.31: input during the hourly silent sync -- see silent_sync.h.
// 3.7.33: touch only through SilentTouchGate + the quiet confirmation.
#include "silent_sync.h"
#include "touch_logic.h"   // touchThresholdBelow()

// ── SilentTouchGate ──────────────────────────────────────────────────────────
bool SilentTouchGate::feed(const SilentTouchSample &s) {
  const uint16_t raw16 = (uint16_t)(s.raw > 0xFFFF ? 0xFFFF : s.raw);
  if (s.raw && (_minRaw == 0 || s.raw < _minRaw)) _minRaw = s.raw;
  // Trace of the first press: keep filling until full, whatever happens.
  if (_traceN && _traceN < kTrace) _trace[_traceN++] = raw16;

  bool fired = false;
  if (s.down && !_wasDown) {
    // A new press of the awake tracker: judge it from here.
    _in = true; _q = false; _tainted = false; _taintWhy = STR_NONE;
    if (_seen < 0xFFFF) _seen++;
    _start = s.t; _base = s.base;
    _line = touchThresholdBelow(_base, _cfg.dropPct, _cfg.minDropCounts);
    _belowSince = 0; _min = s.raw; _cross = 0; _wasBelow = false;
    if (!s.armed || !s.eligible) taint(STR_UNARMED);
    if (s.blanked) taint(STR_STEP);
    if (!_traceN && !_traceRes) {
      for (uint8_t i = 0; i < _preN; i++) _trace[_traceN++] = _pre[i];
      _trace[_traceN++] = raw16;
      _traceOpen = true; _traceBase = _base; _traceLine = _line; _traceT = s.t;
    }
  } else if (!s.down && _wasDown && _in) {
    endPress();
  }

  if (_in && s.down) {
    if (s.blanked) taint(STR_STEP);
    if (s.lastStepMs && s.lastStepMs >= _ignoreBefore && s.lastStepMs + _cfg.stepGuardMs > _start) taint(STR_STEP);
    if (s.raw < _min) _min = s.raw;
    const bool below = s.raw <= _line;
    if (below) {
      if (!_belowSince) _belowSince = s.t ? s.t : 1;
    } else {
      if (_wasBelow && _cross < 0xFF) _cross++;
      _belowSince = 0;
    }
    _wasBelow = below;
    if (!_q && _cross > _cfg.maxCrossings) taint(STR_BOUNCY);
    if (!_q && !_tainted && below && s.t - _belowSince >= _cfg.minMs) {
      _q = true;
      if (_qual < 0xFFFF) _qual++;
      if (!_firstQualMs) _firstQualMs = s.t ? s.t : 1;
      _lastQualDepth = _base > _min ? _base - _min : 0;
      if (_traceOpen) { _traceOpen = false; _traceRes = 1; }
      fired = true;
    }
  }

  _wasDown = s.down;
  if (!_traceN) {   // pre-edge history for the trace (oldest first)
    if (_preN < kPre) _pre[_preN++] = raw16;
    else { for (uint8_t i = 1; i < kPre; i++) _pre[i - 1] = _pre[i]; _pre[kPre - 1] = raw16; }
  }
  return fired;
}

void SilentTouchGate::endPress() {
  if (!_q) {
    uint8_t why = _tainted ? _taintWhy
                : _min > _line ? STR_SHALLOW
                : _cross > _cfg.maxCrossings ? STR_BOUNCY
                : STR_SHORT;
    if (_rej[why] < 0xFFFF) _rej[why]++;
    const uint32_t depth = _base > _min ? _base - _min : 0;
    if (depth > _deepRej) _deepRej = depth;
    if (_traceOpen) { _traceOpen = false; _traceRes = (uint8_t)(2 + why); }
  }
  _in = false; _q = false;
}

void SilentTouchGate::beginQuiet(uint32_t nowMs, uint32_t ignoreStepsBeforeMs) {
  _ignoreBefore = ignoreStepsBeforeMs;
  if (_in) {
    // The press still down is judged again in the quiet state (unless its
    // edge never counted: before arming / not sharp).
    const bool unarmed = _tainted && _taintWhy == STR_UNARMED;
    _q = false; _tainted = unarmed; _taintWhy = unarmed ? STR_UNARMED : STR_NONE;
    _belowSince = 0; _cross = 0; _wasBelow = false;
    if (_start < nowMs) _start = nowMs;   // the step guard counts from the quiet start
  }
}

// ── SilentSyncInput ──────────────────────────────────────────────────────────
bool SilentSyncInput::onPoll(const SilentPoll &p, uint32_t nowMs) {
  const bool touchNow = p.touchArmed && p.touchQualified;
  if (touchNow) _touchCount = (uint16_t)(_touchCount + p.touchQualified);
  bool knobNow = p.encDetents != 0 || p.knobPressed;
  if (knobNow) {
    int d = p.encDetents < 0 ? -p.encDetents : p.encDetents;
    _knobCount = (uint16_t)(_knobCount + d + (p.knobPressed ? 1 : 0));
  }
  if (touchNow) _touch = true;
  if (knobNow) _knob = true;
  if (_first == SILENT_FIRST_NONE && (touchNow || knobNow)) {
    _first = touchNow ? SILENT_FIRST_TOUCH : SILENT_FIRST_KNOB;
    _latchMs = nowMs;
    return true;
  }
  return false;
}

SilentOutcome SilentSyncInput::finish(bool touchDownNow, bool knobDownNow, bool touchConfirmed) const {
  SilentOutcome o;
  if (!latched()) return o;   // nothing (counted) happened: back to sleep
  const bool touchOk = _touch && touchConfirmed;
  o.touchPhantom = _touch && !touchConfirmed;
  o.lampStep = touchOk;
  o.homeScreen = _knob;
  o.wake = touchOk || _knob;
  o.needRelease = o.wake && touchDownNow;
  o.swallowKnob = _knob && knobDownNow;
  return o;
}

// ── SilentTouchConfirm ───────────────────────────────────────────────────────
SilentConfirmState SilentTouchConfirm::poll(uint32_t nowMs, uint8_t touchQualified, bool knob) {
  if (_st != SCONF_PENDING) return _st;
  if (touchQualified)          _st = SCONF_TOUCH;
  else if (knob)               _st = SCONF_KNOB;
  else if (nowMs - _t0 >= _win) _st = SCONF_TIMEOUT;
  if (_st != SCONF_PENDING) _doneMs = nowMs ? nowMs : 1;
  return _st;
}
