#include "touch_logic.h"
#include <math.h>
#include <cmath>
#include <stdlib.h>

uint32_t touchThresholdBelow(uint32_t baseline, uint8_t dropPct, uint16_t minDropCounts) {
  uint32_t drop = baseline * dropPct / 100;
  if (drop < minDropCounts) drop = minDropCounts;
  return baseline > drop ? baseline - drop : 0;
}

// ── Touch sensitivity (3.7.25: physical drop) -- formulas in touch_logic.h ──
uint16_t touchDropClampX10(int32_t x10) {
  if (x10 <= 0) return kTouchDropDefaultX10;
  if (x10 < kTouchDropMinX10) return kTouchDropMinX10;
  if (x10 > kTouchDropMaxX10) return kTouchDropMaxX10;
  return (uint16_t)x10;
}

uint16_t touchDropPctToX10(double pct) {
  if (!std::isfinite(pct) || pct <= 0) return kTouchDropDefaultX10;
  if (pct > 1000) pct = 1000;   // keep the int conversion defined; clamped below anyway
  return touchDropClampX10((int32_t)lround(pct * 10.0));
}

uint16_t touchDropFromLegacyLevel(int32_t level) {
  if (level == 0 || level == kTouchSensLegacyDefault) return kTouchDropDefaultX10;
  if (level < kTouchSensLegacyMin) level = kTouchSensLegacyMin;   // 3.7.24 touchSensClamp()
  if (level > kTouchSensLegacyMax) level = kTouchSensLegacyMax;
  return kTouchSensLegacyX10[level - 1];
}

uint32_t touchSensPressDrop(uint32_t defaultDrop, uint32_t baseline, uint16_t noiseFloor, uint16_t x10) {
  x10 = touchDropClampX10(x10);
  if (x10 == kTouchDropDefaultX10) return defaultDrop;
  // Same integer rounding as touchThresholdBelow() (floor), so 10.0 % on a
  // 10 % calibration is the default drop bit for bit.
  uint32_t d = (uint32_t)((uint64_t)baseline * x10 / 1000);
  uint32_t hi = baseline * kTouchSensMaxPct / 100;
  if (d > hi) d = hi;
  uint32_t lo = baseline * kTouchSensMinPct / 100;
  if (lo < noiseFloor) lo = noiseFloor;
  if (d < lo) d = lo;
  return d;
}

uint32_t touchSensReleaseDrop(uint32_t defaultReleaseDrop, uint32_t defaultDrop, uint32_t pressDrop) {
  if (pressDrop == defaultDrop || defaultDrop == 0) return defaultReleaseDrop;
  uint32_t r = (uint32_t)(((uint64_t)defaultReleaseDrop * pressDrop + defaultDrop / 2) / defaultDrop);
  return r ? r : 1;
}

TouchLogicConfig touchAwakeConfig(const TouchCal &c, const TouchLogicConfig &timing, uint16_t pressDropX10,
                                  uint16_t defaultX10) {
  TouchLogicConfig k = timing;
  k.pressDropPct = c.pressPct;
  k.releaseDropPct = c.releasePct;
  k.minDropCounts = c.pressCounts;
  k.releaseMinCounts = c.releaseCounts;
  k.pressDropX10 = touchDropClampX10(pressDropX10 ? pressDropX10 : defaultX10);
  return k;
}

void TouchTracker::begin(const TouchLogicConfig &cfg, uint32_t baseline, bool down, uint32_t nowMs) {
  _cfg = cfg;
  _base = (float)baseline;
  _down = down;
  _agree = 0;
  _downSinceMs = nowMs;
  _lastRaw = baseline;
  _stuckRebased = false;
  _inExcursion = false;
  _shallow = false;
  _pressMin = baseline;
  _prePress = baseline;
  // 3.7.26: the pre-press window still starts at the seeded level (it is the
  // release reference, _prePress), but that seed is NOT an observed reading
  // and no longer counts for sharpness: a press right after a seed/rebase
  // measured its "edge" against a number the pad may never have read -- a
  // baseline wrong by 30 % turned the first untouched sample into a "sharp"
  // phantom press that could grow into a sync (F2).
  _hist[0] = (uint16_t)(baseline > 0xFFFF ? 0xFFFF : baseline);
  _histN = 1; _histI = 1; _seedInHist = true;
  _sharp = false;     // a seeded press is not an edge unless seedSharp(true)
  _edgeDrop = 0;
  _learnPhase = 0; _lrnN = 0; _learnTry = 0; _farCand = 0;
  _stepWhilePressed = false; _stepSrc = 0xFF;
  _flatMin = _flatMax = 0; _flatSince = nowMs;
  // 3.7.27
  _seeded = down;
  _excStartMs = 0; _deferStep = false;
  _attThr = pressThreshold();
  _lastMs = nowMs;
  // 3.7.28: armed unless bootBegin() says otherwise
  _boot = false; _armed = true; _armReq = false; _armLearn = false; _pressArmed = true;
  _preArmPresses = 0; _armWindows = 0;
  // 3.7.29: no continuing wake press unless bootBegin() starts one
  _wcont = false; _wcMerged = 0; _wcEnd = 0; _wcEndMs = 0; _wcHoldUntil = 0;
}

// ── 3.7.29: the wake press continues (TouchLogicConfig::wakeContinue) ──────
uint32_t TouchTracker::wakeRefLine() const {
  uint32_t r = _ref;
  if (_wcSeed && (!r || _wcSeed < r)) r = _wcSeed;
  return r ? pressLineAt(r) : 0;
}

void TouchTracker::endWakeContinue(uint8_t reason, uint32_t raw, uint32_t nowMs) {
  _wcont = false;
  _wcEnd = reason;
  _wcEndMs = nowMs;
  // The finger is gone (R1/R2). A press the tracker still holds at this
  // point is against a level from before a state change (e.g. the rail-on
  // level, ~1202): end it here, at the current reading.
  if (_down) rebase(raw);
  // The baseline may still be the level WITH the finger (learnt while the
  // wake press continued): the pad reads untouched now -- take it, and let
  // a soft window refine it (a new press cancels that window).
  if ((float)raw > _base) { _base = (float)raw; _prePress = raw; }
  if (_learnPhase == 0) startLearn(nowMs, 0xFD, 3);
}

void TouchTracker::wakeContinueStep(uint32_t raw, uint32_t nowMs, bool innerWasDown) {
  if (_down && !innerWasDown && _wcMerged < 0xFFFF) _wcMerged++;   // would have been a lamp step
  const uint8_t polls = _cfg.releasePolls ? _cfg.releasePolls : 1;
  // R2 at the moment of arming: the arming window itself (steady samples)
  // is the evidence -- no extra samples needed.
  if (_armed && !_wcSawArmed) {
    _wcSawArmed = true;
    const uint32_t line = wakeRefLine();
    if (line && baseline() >= line && raw >= line && !_down) { endWakeContinue(2, raw, nowMs); return; }
  }
  const bool window = _learnPhase == 1 || _learnPhase == 2 || (int32_t)(nowMs - _wcHoldUntil) < 0;
  if (window) {
    // The level itself is moving (an announced state change): a rise in
    // here is not the finger. Start the rise reference after it.
    _wcMin = UINT32_MAX; _wcRise = 0; _wcAbs = 0;
  } else {
    if (raw < _wcMin) _wcMin = raw;
    // R1: the finger lifting -- back up by a press drop from the lowest point.
    const uint32_t b = baseline(), p = pressThreshold();
    const uint32_t d = b > p ? b - p : 0;
    if (d && raw >= _wcMin + d) {
      if (++_wcRise >= polls) { endWakeContinue(1, raw, nowMs); return; }
    } else {
      _wcRise = 0;
    }
    // R2: armed, and the reading sits where no finger can read: at/above the
    // press line of the untouched reference.
    const uint32_t line = wakeRefLine();
    if (_armed && line && raw >= line) {
      if (++_wcAbs >= polls) { endWakeContinue(2, raw, nowMs); return; }
    } else {
      _wcAbs = 0;
    }
  }
  if (_cfg.stuckMs && nowMs - _wcStart >= _cfg.stuckMs) endWakeContinue(3, raw, nowMs);   // guard
}

// ── 3.7.28: boot phase / arming ─────────────────────────────────────────────
void TouchTracker::bootBegin() {
  if (!_cfg.armLearnSamples) return;
  _boot = true; _armed = false; _armReq = false; _armLearn = false;
  _pressArmed = _down && _sharp;     // only the confirmed wake press (seedSharp(true))
  _preArmPresses = 0; _armWindows = 0;
  // 3.7.29: the confirmed wake press stays one press until a real release.
  _wcont = _cfg.wakeContinue && _down && _sharp;
  _wcEnd = 0; _wcEndMs = 0; _wcMerged = 0;
  if (_wcont) { _wcSeed = baseline(); _wcMin = UINT32_MAX; _wcRise = 0; _wcAbs = 0; _wcStart = _downSinceMs; _wcSawArmed = false; }
}

void TouchTracker::armRequest(uint32_t settleUntilMs, uint32_t nowMs) {
  if (!_boot || _armed || _armReq) return;
  _armReq = true;
  _armReqMs = nowMs;
  _armSettle = settleUntilMs;
  _armDeadline = nowMs + (_cfg.armMaxMs ? _cfg.armMaxMs : 2000);
}

void TouchTracker::finishArm(uint8_t reason, uint32_t oldB, uint32_t raw, uint16_t spread, uint32_t nowMs) {
  _armed = true; _boot = false; _armReq = false; _armLearn = false;
  pushEvent(reason, 0xFF, oldB, baseline(), raw, spread, nowMs - _armReqMs, false);
}

void TouchTracker::armStep(uint32_t raw, uint32_t nowMs) {
  if ((int32_t)(nowMs - _armDeadline) >= 0) {
    if (_armLearn) { _learnPhase = 0; _lrnN = 0; _learnTry = 0; }
    finishArm(REB_ARM_TIMEOUT, baseline(), raw, 0, nowMs);   // the current baseline stays
    return;
  }
  if (_armLearn) return;                       // the arming window is running
  if (_down) {
    if (_pressArmed) return;                   // the confirmed wake press: arm after its release
    // A press from the boot phase still held. Flat at the calibrated
    // untouched level while the baseline sits more than a press drop above
    // that calibration: a boot step taken for a finger (11-07: base 1202,
    // flat at 1075-1077, calibration 1075-1080). A finger reads below the
    // calibration's press line, so it is kept (it just can't sync).
    const uint32_t refLine = _ref ? pressLineAt(_ref) : 0;
    const uint32_t dRef = _ref > refLine ? _ref - refLine : 0;
    const uint32_t flatNeed = _cfg.stepPressedFlatMs ? _cfg.stepPressedFlatMs : 150;
    if (_ref && dRef && _flatMin && _flatMin >= refLine && baseline() > _ref + dRef &&
        nowMs - _flatSince >= flatNeed) {
      const uint32_t oldB = baseline(), held = nowMs - _downSinceMs, newB = (_flatMin + _flatMax) / 2;
      const uint16_t spread = (uint16_t)(_flatMax - _flatMin);
      const bool sh = _sharp;
      rebase(newB);                            // released; ends its ev=tpress attempt
      _stuckRebased = true;
      _st.reclassified++;
      pushEvent(REB_ARM_RECLASSIFIED, 0xFF, oldB, newB, raw, spread, held, sh);
    } else {
      return;                                  // a finger: arm once it is released
    }
  }
  if (_learnPhase == 1 || _learnPhase == 2) return;   // a boot step's window still runs: after it
  startLearn((int32_t)(_armSettle - nowMs) > 0 ? _armSettle : nowMs, 0xFE, 1);
  _armLearn = true;
}

void TouchTracker::pushAttempt(uint8_t result, uint32_t t, uint32_t base, uint32_t minRaw, uint32_t thr,
                               uint32_t edgeDrop, uint32_t durMs) {
  TouchAttempt &a = _attq[(_attHead + _attN) % kAttq];
  if (_attN == kAttq) _attHead = (uint8_t)((_attHead + 1) % kAttq);   // full: drop the oldest
  else _attN++;
  a.result = result; a.t = t; a.base = base; a.minRaw = minRaw; a.thr = thr; a.edgeDrop = edgeDrop; a.durMs = durMs;
}

bool TouchTracker::takeAttempt(TouchAttempt &a) {
  if (!_attN) return false;
  a = _attq[_attHead];
  _attHead = (uint8_t)((_attHead + 1) % kAttq);
  _attN--;
  return true;
}

// 3.7.27: a state change that came while a finger was already dipping was
// deferred (noteStateChange()); the dip has now become a press (re-learn
// after it, like a lamp step on a press edge) or ended without one (re-learn
// now, hard: nothing is touching).
void TouchTracker::resolveDeferred(uint32_t nowMs, bool pressed) {
  if (!_deferStep) return;
  _deferStep = false;
  if (pressed) {
    if (!_stepWhilePressed) { _stepSrc = _deferSrc; _stepUntil = _deferUntil; }
    else if ((int32_t)(_deferUntil - _stepUntil) > 0) _stepUntil = _deferUntil;
    _stepWhilePressed = true;
    // The step happened inside this press's own pre-press window (the OLED
    // alone is 11 %): its pre-press level is as uncertain as a seeded one's.
    _seeded = true;
  } else {
    startLearn((int32_t)(_deferUntil - nowMs) > 0 ? _deferUntil : nowMs, _deferSrc, 1);
  }
}

uint32_t touchFarLimit(uint32_t ref, uint8_t pressPct, uint16_t minDropCounts) {
  uint32_t line = touchThresholdBelow(ref, pressPct, minDropCounts);
  return 2 * (ref > line ? ref - line : 0);
}

uint32_t touchSteadyBand(uint32_t b, uint16_t minDropCounts) {
  uint32_t band = b * 15 / 1000;
  if (band < (uint32_t)minDropCounts / 2) band = minDropCounts / 2;
  if (band < 4) band = 4;
  return band;
}

static uint32_t absDiffU(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

const char *touchRebaseReasonName(uint8_t r) {
  switch (r) {
    case REB_STEP_LEARNED:       return "step_learned";
    case REB_STEP_UNSTEADY_KEPT: return "step_unsteady_kept";
    case REB_STEP_FAR_ACCEPTED:  return "step_far_accepted";
    case REB_STEP_FAR_REJECTED:  return "step_far_rejected";
    case REB_STEP_RELEASED:      return "step_released";
    case REB_UNTOUCHED:          return "press_reclassified";
    case REB_STUCK:              return "stuck";
    case REB_SHALLOW:            return "shallow";
    case REB_NOW:                return "rebase_now";
    case REB_NOW_FAR_ACCEPTED:   return "rebase_now_far_accepted";
    case REB_NOW_FAR_REJECTED:   return "rebase_now_far_rejected";
    case REB_WAKE_SEED_FALLBACK: return "wake_seed_fallback";
    case REB_CAL_TRACKER_WRONG:  return "cal_tracker_wrong";
    case REB_PRESLEEP_STALE:     return "presleep_stale";
    case REB_ARMED:              return "armed";
    case REB_ARM_TIMEOUT:        return "arm_timeout";
    case REB_ARM_RECLASSIFIED:   return "arm_reclassified";
  }
  return "other";
}

uint32_t TouchTracker::referencePressLine() const {
  return _ref ? touchThresholdBelow(_ref, _cfg.pressDropPct, _cfg.minDropCounts) : 0;
}

void TouchTracker::pushEvent(uint8_t reason, uint8_t src, uint32_t oldB, uint32_t newB, uint32_t raw,
                             uint16_t spread, uint32_t pressedMs, bool sharp) {
  TouchRebaseEvent &e = _evq[(_evHead + _evN) % kEvq];
  if (_evN == kEvq) _evHead = (uint8_t)((_evHead + 1) % kEvq);   // full: drop the oldest
  else _evN++;
  e.reason = reason; e.src = src; e.oldBase = oldB; e.newBase = newB; e.raw = raw; e.ref = _ref;
  e.spread = spread; e.pressedMs = pressedMs; e.sharp = sharp;
}

bool TouchTracker::takeEvent(TouchRebaseEvent &e) {
  if (!_evN) return false;
  e = _evq[_evHead];
  _evHead = (uint8_t)((_evHead + 1) % kEvq);
  _evN--;
  return true;
}

void TouchTracker::noteStateChange(uint32_t holdUntilMs, uint8_t src, uint32_t noteMs) {
  if (!_cfg.stepHoldOffMs) return;
  // 3.7.28: boot phase: every change blanks at least bootHoldOffMs.
  if (_boot && _cfg.bootHoldOffMs) {
    const uint32_t u = (noteMs ? noteMs : _lastMs) + _cfg.bootHoldOffMs;
    if ((int32_t)(u - holdUntilMs) > 0) holdUntilMs = u;
  }
  // 3.7.29: the continuing wake press ignores rises until this hold-off ends.
  if ((int32_t)(holdUntilMs - _wcHoldUntil) > 0 || !_wcHoldUntil) _wcHoldUntil = holdUntilMs;
  if (_down) {                       // re-learn once this press is over
    if (!_stepWhilePressed) { _stepSrc = src; _stepUntil = holdUntilMs; }
    else if ((int32_t)(holdUntilMs - _stepUntil) > 0) _stepUntil = holdUntilMs;
    _stepWhilePressed = true;
    return;
  }
  // 3.7.27: a finger was already dipping before this change was announced
  // (the excursion began >= edgeGuardMs earlier -- a step caused by the
  // change itself starts at most a few ms before the announcement): don't
  // blank the press in progress; re-learn once it is over.
  if (_cfg.edgeGuardMs && noteMs && _learnPhase != 1 && _learnPhase != 2 &&
      (_deferStep || (_inExcursion && (int32_t)(noteMs - _excStartMs) >= (int32_t)_cfg.edgeGuardMs))) {
    if (!_deferStep) { _deferSrc = src; _deferUntil = holdUntilMs; if (_st.deferredSteps < 0xFFFF) _st.deferredSteps++; }
    else if ((int32_t)(holdUntilMs - _deferUntil) > 0) _deferUntil = holdUntilMs;
    _deferStep = true;
    return;
  }
  if (_learnPhase == 1 || _learnPhase == 2) {   // a second change inside the window: extend it
    if ((int32_t)(holdUntilMs - _holdUntil) > 0) _holdUntil = holdUntilMs;
    _learnPhase = 1; _lrnN = 0; _learnTry = 0;
    return;
  }
  startLearn(holdUntilMs, src, 1);   // (a soft re-learn in progress becomes a hard one)
}

void TouchTracker::startLearn(uint32_t holdUntilMs, uint8_t src, uint8_t phase) {
  _learnPhase = phase;
  _holdUntil = holdUntilMs;
  _lrnN = 0; _learnTry = 0;
  _learnSrc = src;
  _learnOld = baseline();
  _lrnMin = UINT32_MAX;
  if (phase == 1) {
    _agree = 0;                      // no press decision across the step
    _inExcursion = false;
  }
}

// New baseline from a re-learn window; its samples are real untouched
// readings, so they also start the next pre-press window.
void TouchTracker::setBaseFromWindow(uint32_t b) {
  _base = (float)b;
  _prePress = b;
  _histN = 0; _histI = 0; _seedInHist = false;
  for (uint8_t i = 0; i < _lrnN && i < kPreHist; i++) {
    _hist[_histI] = _lrn[_lrnN - 1 - i];
    _histI = (uint8_t)((_histI + 1) % kPreHist);
    _histN++;
  }
}

void TouchTracker::finishLearn() {
  uint16_t s[kLearnMax];
  uint8_t n = _lrnN;
  uint16_t mn = 0xFFFF, mx = 0;
  for (uint8_t i = 0; i < n; i++) {
    s[i] = _lrn[i];
    if (_lrn[i] < mn) mn = _lrn[i];
    if (_lrn[i] > mx) mx = _lrn[i];
  }
  for (uint8_t i = 1; i < n; i++) {   // insertion sort, n <= 16
    uint16_t v = s[i]; int j = i - 1;
    while (j >= 0 && s[j] > v) { s[j + 1] = s[j]; j--; }
    s[j + 1] = v;
  }
  uint32_t med = n ? s[n / 2] : baseline();
  uint16_t spread = (uint16_t)(mx - mn);
  const uint32_t band = touchSteadyBand(_learnOld ? _learnOld : med, _cfg.minDropCounts);
  const bool steady = spread <= band;
  const uint32_t far = _ref ? touchFarLimit(_ref, _cfg.pressDropPct, _cfg.minDropCounts) : 0;
  const bool isFar = _ref && absDiffU(med, _ref) > far;

  // 3.7.28: the arming window (end of the boot phase). Steady (and, far from
  // the calibration, confirmed by a second window) -> the baseline, armed.
  // Otherwise the next window, until armStep()'s deadline.
  if (_armLearn) {
    if (_armWindows < 0xFF) _armWindows++;
    if (steady && (!isFar || (_farCand && absDiffU(med, _farCand) <= band))) {
      const uint32_t old = _learnOld;
      setBaseFromWindow(med);
      _learnPhase = 0; _farCand = 0; _lrnN = 0;
      finishArm(REB_ARMED, old, med, spread, _lastMs);
      return;
    }
    if (steady) _farCand = med;
    _lrnN = 0; _lrnMin = UINT32_MAX;            // stay collecting (phase 2)
    return;
  }

  if (!steady) {
    // 3.7.27: something dipped inside the re-learn window (ev=tpress: a tap
    // the hold-off may have swallowed, or a level still settling).
    if (_learnTry == 0 && _learnPhase != 3 && mn < _learnOld)
      pushAttempt(ATT_BLANKED, _lastMs, _learnOld, mn, 0, spread, 0);
    // 3.7.28: in the boot phase the old baseline is a boot transient: keep
    // trying (4 windows) before falling back to it.
    if (_learnTry < (_boot ? 4 : 1)) { _learnTry++; _lrnN = 0; return; }   // one more window
    pushEvent(REB_STEP_UNSTEADY_KEPT, _learnSrc, _learnOld, _learnOld, med, spread, 0, false);
    _learnPhase = 0; _farCand = 0;
    return;
  }
  if (isFar) {
    if (_farCand && absDiffU(med, _farCand) <= band) {
      setBaseFromWindow(med);
      pushEvent(REB_STEP_FAR_ACCEPTED, _learnSrc, _learnOld, med, med, spread, 0, false);
      _learnPhase = 0; _farCand = 0;
      return;
    }
    if (_learnTry == 0) { _farCand = med; _learnTry = 1; _lrnN = 0; return; }   // confirm it
    pushEvent(REB_STEP_FAR_REJECTED, _learnSrc, _learnOld, _learnOld, med, spread, 0, false);
    _learnPhase = 0; _farCand = 0;
    return;
  }
  setBaseFromWindow(med);
  pushEvent(REB_STEP_LEARNED, _learnSrc, _learnOld, med, med, spread, 0, false);
  _learnPhase = 0; _farCand = 0;
}

uint32_t TouchTracker::pressThreshold() const { return pressLineAt(baseline()); }

uint32_t TouchTracker::pressLineAt(uint32_t b) const {
  if (_cfg.pressDropX10 == kTouchDropDefaultX10)
    return touchThresholdBelow(b, _cfg.pressDropPct, _cfg.minDropCounts);   // 3.7.23, bit for bit
  uint32_t t0 = touchThresholdBelow(b, _cfg.pressDropPct, _cfg.minDropCounts);
  uint32_t d = touchSensPressDrop(b - t0, b, _cfg.minDropCounts, _cfg.pressDropX10);
  return b > d ? b - d : 0;
}

uint32_t TouchTracker::releaseThreshold() const {
  // Hysteresis: the release threshold sits between the press threshold and
  // the baseline, so a press that sags a little doesn't flicker.
  uint16_t relMin = _cfg.releaseMinCounts ? _cfg.releaseMinCounts : (uint16_t)(_cfg.minDropCounts / 2);
  uint32_t rel = touchThresholdBelow(baseline(), _cfg.releaseDropPct, relMin);
  uint32_t prs = pressThreshold();
  if (_cfg.pressDropX10 != kTouchDropDefaultX10) {
    const uint32_t b = baseline();
    uint32_t d0 = b - touchThresholdBelow(b, _cfg.pressDropPct, _cfg.minDropCounts);
    uint32_t r = touchSensReleaseDrop(b - rel, d0, b > prs ? b - prs : b);
    rel = b > r ? b - r : 0;
  }
  return rel > prs ? rel : prs + 1;
}

uint32_t TouchTracker::nearMissThreshold() const {
  uint32_t b = baseline(), p = pressThreshold();
  return b > p ? b - (b - p) / 2 : b;
}

bool TouchTracker::update(uint32_t raw, uint32_t nowMs) {
  const bool innerWas = _down;
  updateInner(raw, nowMs);
  if (_wcont) wakeContinueStep(raw, nowMs, innerWas);   // 3.7.29
  return down();
}

bool TouchTracker::updateInner(uint32_t raw, uint32_t nowMs) {
  _lastRaw = raw;
  _lastMs = nowMs;
  _stuckRebased = false;
  // 3.7.28: end of the boot phase (arming window / deadline / boot-step press).
  if (_armReq && !_armed) armStep(raw, nowMs);
  // 3.7.26 (F1): hold-off / re-learn window after a firmware state change.
  // Hard (phase 1-2, the change came while released): the untouched level is
  // moving -- no press decision, no baseline tracking, no stats until the new
  // level is known. Soft (phase 3, right after a press that spanned the
  // change): the reading is already back above the release line, so presses
  // are still detected (a quick second tap must count); the window only
  // replaces the slow downward tracking with a direct measurement, and a new
  // press cancels it.
  uint8_t need = _cfg.stepLearnSamples ? _cfg.stepLearnSamples : 8;
  if (_armLearn && _cfg.armLearnSamples) need = _cfg.armLearnSamples;   // 3.7.28
  if (need > kLearnMax) need = kLearnMax;
  if (_learnPhase && !_down) {
    if (_learnPhase == 3) {
      if ((int32_t)(nowMs - _holdUntil) >= 0) {
        _lrn[_lrnN++] = (uint16_t)(raw > 0xFFFF ? 0xFFFF : raw);
        if (_lrnN >= need) finishLearn();
      }
    } else {
      if (_learnPhase == 1) {
        if ((int32_t)(nowMs - _holdUntil) < 0) return _down;
        _learnPhase = 2; _lrnN = 0;
      }
      _lrn[_lrnN++] = (uint16_t)(raw > 0xFFFF ? 0xFFFF : raw);
      // 3.7.27: the hold-off is over, so the step has settled: a reading that
      // now falls a full press drop below what this window has already seen
      // is a finger landing on the NEW level, not the step. End the window at
      // the level seen so far and judge this sample (and the press) normally,
      // instead of ignoring it and then rejecting the window as unsteady.
      bool landed = false;
      if (_cfg.edgeGuardMs && _lrnN >= 2 && !_boot) {   // 3.7.28: not in the boot phase
        uint16_t mx = 0;
        for (uint8_t i = 0; i + 1 < _lrnN; i++) if (_lrn[i] > mx) mx = _lrn[i];
        const float keep = _base;
        _base = (float)mx;
        const uint32_t p = pressThreshold();
        const uint32_t d = mx > p ? mx - p : 0;
        if (d && raw + d <= mx) {
          _lrnN--;                           // the finger sample isn't part of the level
          const uint32_t old = _learnOld;
          setBaseFromWindow(mx);
          pushEvent(REB_STEP_LEARNED, _learnSrc, old, mx, raw, 0, 0, false);
          _learnPhase = 0; _farCand = 0;
          landed = true;
        } else {
          _base = keep;
        }
      }
      if (!landed) {
        if (_lrnN >= need) finishLearn();
        return _down;
      }
    }
  }
  const bool wasDown = _down;
  const uint32_t prsThr = pressThreshold();
  const uint32_t relThr = releaseThreshold();
  const uint32_t nmThr  = nearMissThreshold();
  // 3.7.15: while pressed, also release once the reading is back within half
  // a press drop of where it was right BEFORE the press (_prePress; 3.7.16:
  // the max of the pre-press window, frozen at the edge). The
  // baseline is frozen during a press and tracks downward shifts only slowly
  // (~10 s) while released, so right after the untouched level dropped a
  // few % (seen after syncs), a tap's release would otherwise never cross the
  // baseline-relative release line and every following tap was invisible.
  uint32_t relLine = relThr;
  if (_down) {
    uint32_t half = (baseline() > prsThr ? baseline() - prsThr : 0) / 2;
    uint32_t alt = _prePress > half ? _prePress - half : 0;
    if (alt < prsThr + 1) alt = prsThr + 1;
    if (alt < relLine) relLine = alt;
  }

  // What this single sample says, with hysteresis against the current state.
  bool rawDown = _down ? (raw < relLine) : (raw < prsThr);
  // 3.7.16: pre-press window = the last kPreHist samples seen while released.
  if (!_down) {
    if (_histI == 0) _seedInHist = false;   // the seeded slot is being overwritten
    _hist[_histI] = (uint16_t)(raw > 0xFFFF ? 0xFFFF : raw);
    _histI = (uint8_t)((_histI + 1) % kPreHist);
    if (_histN < kPreHist) _histN++;
  }

  // Debounce: a state change needs pressPolls / releasePolls agreeing samples.
  if (rawDown == _down) {
    _agree = 0;
  } else if (++_agree >= (rawDown ? _cfg.pressPolls : _cfg.releasePolls)) {
    _down = rawDown;
    _agree = 0;
    if (_down) {
      _downSinceMs = nowMs; _shallow = false;
      _flatMin = _flatMax = 0; _flatSince = nowMs;
      // The press edge: freeze the untouched level it started from and
      // decide whether it was sharp (see pressSharp() in touch_logic.h).
      // 3.7.26: sharpness counts OBSERVED samples only (never the seeded
      // slot 0 after a begin()/rebase()); the release reference keeps it.
      uint32_t mx = 0, mxSeen = 0;
      for (uint8_t i = 0; i < _histN; i++) {
        if (_hist[i] > mx) mx = _hist[i];
        if (!(i == 0 && _seedInHist) && _hist[i] > mxSeen) mxSeen = _hist[i];
      }
      if (_histN == 0) mx = baseline();
      _prePress = mx;
      _edgeDrop = mxSeen > raw ? mxSeen - raw : 0;
      uint32_t halfDrop = (baseline() > prsThr ? baseline() - prsThr : 0) / 2;
      _sharp = halfDrop > 0 && _edgeDrop >= halfDrop;
      if (_cfg.sharpOnly && !_sharp) {
        // 3.7.27: no sharp edge = no finger landing (a drift, a state step
        // nobody announced that crept in, a hand closing in slowly): at the
        // ~4 % line these would step the lamp. Absorb the level into the
        // baseline instead; a finger that then lands on top is a new, sharp
        // edge against it.
        uint32_t oldB = baseline();
        uint32_t mnx = (_inExcursion && _excursionMin < raw) ? _excursionMin : raw;
        _down = false; _agree = 0;
        _base = (float)raw;
        _prePress = raw;
        _inExcursion = false;
        if (_learnPhase == 3) { _learnPhase = 0; _lrnN = 0; }
        if (_st.unsharp < 0xFFFF) _st.unsharp++;
        pushAttempt(ATT_UNSHARP, nowMs, oldB, mnx, prsThr, _edgeDrop, 0);
        resolveDeferred(nowMs, false);
        return _down;
      }
      _seeded = false;
      _attThr = prsThr;
      // 3.7.28: an edge in the boot phase steps the lamp but never syncs.
      _pressArmed = _armed;
      if (!_armed && !_wcont && _preArmPresses < 0xFFFF) _preArmPresses++;   // 3.7.29: merged ones aren't lamp steps
      resolveDeferred(nowMs, true);
    } else {
      // 3.7.27: ev=tpress for the press that just ended.
      pushAttempt(ATT_PRESS, nowMs, baseline(), _pressMin, _attThr, _edgeDrop, nowMs - _downSinceMs);
      _seeded = false;
      // A fresh window for the next press, starting with the sample that
      // completed the release (it is back up near the untouched level).
      _hist[0] = (uint16_t)(raw > 0xFFFF ? 0xFFFF : raw);
      _histN = 1; _histI = 1; _seedInHist = false;
      _sharp = false;
      // 3.7.26: the state changed during this press (the lamp steps on the
      // press edge): the untouched level now is the new state's -- re-learn
      // it from the next samples instead of tracking toward it slowly.
      if (_stepWhilePressed) {
        _stepWhilePressed = false;
        startLearn((int32_t)(_stepUntil - nowMs) > 0 ? _stepUntil : nowMs, _stepSrc, 3);
      }
    }
  }
  // 3.7.26: a press starting (being confirmed) ends a soft re-learn: those
  // samples are a finger, not the new untouched level.
  if (_learnPhase == 3 && (_agree || _down)) { _learnPhase = 0; _lrnN = 0; }

  // Stats only (3.7.12) -- no effect on the decision above.
  if (_down) {
    if (!wasDown) {                       // press accepted
      _st.presses++;
      _pressMin = (_inExcursion && _excursionMin < raw) ? _excursionMin : raw;
      _inExcursion = false;
    } else if (raw < _pressMin) {
      _pressMin = raw;
    }
  } else {
    if (wasDown) {                        // released: how deep did that press go?
      uint32_t b = baseline();
      uint32_t d = b > _pressMin ? b - _pressMin : 0;
      if (d > 0xFFFF) d = 0xFFFF;
      _st.releases++;
      _st.depthSum += d;
      if (_st.depthMin == 0 || d < _st.depthMin) _st.depthMin = (uint16_t)d;
      if (d > _st.depthMax) _st.depthMax = (uint16_t)d;
    }
    if (raw < nmThr) {                    // dipping toward a press (half-way or more)
      if (!_inExcursion) { _inExcursion = true; _excursionMin = raw; _excStartMs = nowMs; }
      else if (raw < _excursionMin) _excursionMin = raw;
    } else if (_inExcursion) {            // back up without a press
      _inExcursion = false;
      pushAttempt(_excursionMin < prsThr ? ATT_GLITCH : ATT_NEAR_MISS, nowMs, baseline(), _excursionMin, prsThr, 0,
                  nowMs - _excStartMs);
      resolveDeferred(nowMs, false);      // 3.7.27: a deferred state change re-learns now
      if (_excursionMin < prsThr) {
        _st.glitches++;                   // crossed, but too briefly (debounce)
      } else {                            // never reached the press threshold
        _st.nearMisses++;
        uint32_t b = baseline();
        uint32_t d = b > _excursionMin ? b - _excursionMin : 0;
        if (d > 0xFFFF) d = 0xFFFF;
        if (_st.nearMissDepthMin == 0 || d < _st.nearMissDepthMin) _st.nearMissDepthMin = (uint16_t)d;
        if (d > _st.nearMissDepthMax) _st.nearMissDepthMax = (uint16_t)d;
      }
    }
  }

  if (_down) {
    // 3.7.26: how long the reading has stayed inside one steady band.
    {
      uint32_t lo = (_flatMin && _flatMin < raw) ? _flatMin : raw;
      uint32_t hi = _flatMax > raw ? _flatMax : raw;
      if (_flatMin == 0 || hi - lo > touchSteadyBand(raw, _cfg.minDropCounts)) {
        _flatMin = _flatMax = raw; _flatSince = nowMs;
      } else {
        _flatMin = lo; _flatMax = hi;
      }
    }
    const uint32_t flatMs = nowMs - _flatSince;
    const uint32_t refLine = referencePressLine();
    const uint32_t dRef = _ref > refLine ? _ref - refLine : 0;
    // 3.7.26: the untouched reclassification applies to a SHARP press only
    // when the baseline sits above the calibration -- 3.7.27: by more than the
    // far limit (a lock-in), not half a press drop (the OLED alone is 11 %).
    const bool lockedHigh = _cfg.reclassFarOnly
        ? (_ref && baseline() > _ref + touchFarLimit(_ref, _cfg.pressDropPct, _cfg.minDropCounts))
        : (baseline() >= _ref + dRef / 2);
    // 3.7.26: the state changed during this press and the reading sits flat
    // at/above the press line. 3.7.27, also: it came back UP by a press drop
    // from the press minimum, is flat, and sits
    // within the rise band of the pre-press level -- the new state reads
    // lower than the release line (a lamp step or the rail coming up under
    // the touch-wake press), the finger is gone.
    // 3.7.27 (rise rule on): only the rise rule ends such a press -- "flat at/
    // above the press line" is where a light finger rests at the ~4 % line
    // (a 60-count finger after a +15 lamp step read 1147 vs the line 1145).
    const bool stepFlat = !_cfg.stepRiseBandPct && _stepWhilePressed && _cfg.stepPressedFlatMs &&
                          _flatMin >= prsThr && flatMs >= _cfg.stepPressedFlatMs;
    bool riseOff = false;
    if ((_stepWhilePressed || _seeded) && _cfg.stepPressedFlatMs && flatMs >= _cfg.stepPressedFlatMs) {
      const uint8_t pct = _seeded ? _cfg.seededRiseBandPct : _cfg.stepRiseBandPct;
      if (pct) {
        const uint32_t dNow = baseline() > prsThr ? baseline() - prsThr : 0;
        const uint32_t need = dNow;   // (not half the press depth: that depth includes the step itself)
        const uint32_t band = _prePress * pct / 100;
        riseOff = need > 0 && raw >= _pressMin + need && raw + band >= _prePress;
      }
    }
    // Baseline frozen while pressed. A "press" that never ends is really a
    // downward shift of the untouched level (rail/USB change): re-baseline
    // so the device can't sit "touched" forever (that also blocks sleep).
    if (_cfg.untouchedFlatMs && _ref && _flatMin >= refLine && flatMs >= _cfg.untouchedFlatMs &&
        (!_sharp || lockedHigh)) {
      // 3.7.26 (F2 a): flat at the calibrated untouched level -- not a
      // finger, a baseline that locked in above it. Was checked only right
      // before sleep (3.7.17); now all the time, well before a 5 s hold.
      uint32_t oldB = baseline(), newB = (_flatMin + _flatMax) / 2;
      uint32_t held = nowMs - _downSinceMs;
      bool sh = _sharp;
      uint16_t spread = (uint16_t)(_flatMax - _flatMin);
      rebase(newB);
      _stuckRebased = true;
      _st.reclassified++;
      pushEvent(REB_UNTOUCHED, 0xFF, oldB, newB, raw, spread, held, sh);
    } else if (stepFlat || riseOff) {
      // 3.7.26 (F1): the state changed during this press and the reading
      // now sits flat at/above the press line: the press is over, the
      // release line just moved with the new state. Release, re-learn.
      // 3.7.27: or the rise rule above.
      uint32_t oldB = baseline(), held = nowMs - _downSinceMs;
      bool sh = _sharp;
      uint16_t spread = (uint16_t)(_flatMax - _flatMin);
      uint8_t src = _stepWhilePressed ? _stepSrc : 0xFF;
      uint32_t until = _stepWhilePressed && (int32_t)(_stepUntil - nowMs) > 0 ? _stepUntil : nowMs;
      pushAttempt(ATT_PRESS, nowMs, oldB, _pressMin, _attThr, _edgeDrop, held);
      _down = false; _agree = 0; _shallow = false; _sharp = false; _seeded = false;
      _stepWhilePressed = false;
      _hist[0] = (uint16_t)(raw > 0xFFFF ? 0xFFFF : raw);
      _histN = 1; _histI = 1; _seedInHist = false;
      _stuckRebased = true;
      if (stepFlat) _st.stepReleases++;
      else if (_st.riseReleases < 0xFFFF) _st.riseReleases++;
      pushEvent(REB_STEP_RELEASED, src, oldB, oldB, raw, spread, held, sh);
      if (!stepFlat) {
        // 3.7.27: the rise rule saw the pad flat at its new untouched level
        // for stepPressedFlatMs: that IS the baseline now (a soft re-learn
        // from the old one would be cancelled by the next sample, which reads
        // "pressed" against it). Still refined after a fade by the soft window.
        _base = (float)raw; _prePress = raw;
      }
      startLearn(until, src, 3);
    } else if (nowMs - _downSinceMs >= _cfg.stuckMs) {
      uint32_t oldB = baseline(), held = nowMs - _downSinceMs;
      bool sh = _sharp;
      rebase(raw);
      _stuckRebased = true;
      _st.stuck++;
      pushEvent(REB_STUCK, 0xFF, oldB, raw, raw, 0, held, sh);
    } else if (_cfg.shallowStuckMs) {
      // 3.7.15: pressed, but the reading sits back above the press threshold
      // (between press and release): no finger reads like that for long.
      if (raw >= prsThr) {
        if (!_shallow) { _shallow = true; _shallowSinceMs = nowMs; }
        else if (nowMs - _shallowSinceMs >= _cfg.shallowStuckMs) {
          uint32_t oldB = baseline(), held = nowMs - _downSinceMs;
          bool sh = _sharp;
          rebase(raw);
          _stuckRebased = true;
          _st.shallowRebases++;
          pushEvent(REB_SHALLOW, 0xFF, oldB, raw, raw, 0, held, sh);
        }
      } else {
        _shallow = false;
      }
    }
  } else if (_agree == 0) {
    // Released and not in the middle of confirming a press: track the
    // untouched level. Touch only ever LOWERS the reading, so follow rises
    // fast; follow small falls (near the baseline) moderately, and falls
    // that reach toward the press threshold only very slowly, so a slowly
    // approaching finger can't drag the baseline down with it.
    // Rates are per 20 ms sample; 3.7.15 scales them for other sample periods.
    const float k = (_cfg.sampleMs ? (float)_cfg.sampleMs : 20.0f) / 20.0f;
    float r = (float)raw;
    if (r > _base)                       _base += (r - _base) * k / 8.0f;    // ~0.2 s
    else if (raw >= relThr)              _base += (r - _base) * k / 64.0f;   // ~1.3 s
    else                                 _base += (r - _base) * k / 512.0f;  // ~10 s
  }
  return _down;
}

void TouchTracker::rebase(uint32_t baseline) {
  // 3.7.27: a press ended by a rebase (stuck/shallow/reclassified, a
  // calibration, the pre-sleep check) still ends its ev=tpress attempt.
  if (_down) pushAttempt(ATT_PRESS, _lastMs, this->baseline(), _pressMin, _attThr, _edgeDrop, _lastMs - _downSinceMs);
  if (_wcont) { _wcont = false; _wcEnd = 3; _wcEndMs = _lastMs; }   // 3.7.29 (R3)
  _seeded = false; _deferStep = false;
  _base = (float)baseline;
  _down = false;
  _agree = 0;
  _inExcursion = false;
  _shallow = false;
  _prePress = baseline;
  // 3.7.26: seeded (not observed) slot -- see begin(); cancels a pending re-learn.
  _hist[0] = (uint16_t)(baseline > 0xFFFF ? 0xFFFF : baseline);
  _histN = 1; _histI = 1; _seedInHist = true;
  _learnPhase = 0; _lrnN = 0; _learnTry = 0;
  _armLearn = false;   // 3.7.28: armStep() starts a new arming window
  _stepWhilePressed = false;
  _flatMin = _flatMax = 0;
  _sharp = false;
}

void TouchWakeConfirm::begin(uint32_t threshold, uint8_t needed) {
  _thr = threshold;
  _needed = needed ? needed : 1;
  _run = 0;
}

bool TouchWakeConfirm::feed(uint32_t raw) {
  if (raw < _thr) { if (_run < 255) _run++; }
  else            _run = 0;
  return confirmed();
}

void TouchUntouchedRun::begin(uint32_t line, uint8_t needed) {
  _line = line;
  _needed = needed ? needed : 1;
  _run = 0;
}

bool TouchUntouchedRun::feed(uint32_t raw) {
  if (_line && raw >= _line) { if (_run < 255) _run++; }
  else                       _run = 0;
  return done();
}

uint8_t touchNextSleepMargin(uint8_t curPct, bool wakeConfirmed,
                             uint8_t defPct, uint8_t stepPct, uint8_t maxPct) {
  if (curPct < defPct) curPct = defPct;
  if (curPct > maxPct) curPct = maxPct;
  if (wakeConfirmed) return curPct > defPct ? (uint8_t)(curPct - 1) : defPct;
  return (uint8_t)(curPct + stepPct > maxPct ? maxPct : curPct + stepPct);
}

TouchWakeClass touchClassifyWake(bool confirmed, uint32_t firstRaw, uint32_t sleepBase, uint32_t sleepThr,
                                 bool armSteady, uint8_t tapMinPct, uint8_t aboveBasePct) {
  if (confirmed) return TWAKE_CONFIRMED;
  if (!tapMinPct || !sleepBase || !sleepThr || sleepThr >= sleepBase || !armSteady) return TWAKE_FALSE;
  const uint32_t need = (uint32_t)((uint64_t)sleepBase * tapMinPct / 100);   // the same floor as touchThresholdBelow()
  if (sleepBase - sleepThr < need) return TWAKE_FALSE;                                                   // shallow line
  if ((uint64_t)firstRaw * 100 > (uint64_t)sleepBase * (100 + aboveBasePct)) return TWAKE_FALSE;      // level jumped up
  return TWAKE_TAP;
}

// ── Dynamic calibration (3.7.12) ────────────────────────────────────────────

const char *touchCalReasonName(TouchCalReason r) {
  switch (r) {
    case CAL_OK:           return "ok";
    case CAL_OK_SHIFT:     return "ok_level_shift";
    case CAL_TOO_FEW:      return "too_few_samples";
    case CAL_OUT_OF_RANGE: return "out_of_range";
    case CAL_UNSTABLE:     return "unstable";
    case CAL_NOISY:        return "too_noisy";
    case CAL_DRIFTING:     return "drifting";
    case CAL_TOUCHED:      return "touched";
    case CAL_PRESSED:      return "pressed";
    case CAL_OK_TRACKER_WRONG: return "ok_tracker_wrong";
    case CAL_FAR:          return "far_unconfirmed";
  }
  return "?";
}

TouchCal touchCalDefaults(uint8_t pressPct, uint8_t releasePct, uint16_t minCounts) {
  TouchCal c{};
  c.baseline = 0;                      // "never calibrated"
  c.pressPct = pressPct;
  c.releasePct = releasePct;
  c.pressCounts = minCounts;
  c.releaseCounts = (uint16_t)(minCounts / 2);
  c.sleepCounts = minCounts;
  return c;
}

bool touchCalPlausible(const TouchCal &c, const TouchCalParams &p) {
  if (c.baseline < p.baseMin || c.baseline > p.baseMax) return false;
  if (c.pressPct == 0 || c.pressPct > p.maxPressPct) return false;
  if (c.releasePct > c.pressPct) return false;
  if (c.pressCounts < p.minCounts || c.pressCounts > p.maxCounts) return false;
  if (c.releaseCounts == 0 || c.releaseCounts >= c.pressCounts) return false;
  if (c.sleepCounts < p.minCounts || c.sleepCounts > p.maxCounts) return false;
  // the press drop must stay a sane fraction of the baseline
  if ((uint32_t)c.pressCounts * 100 > c.baseline * p.maxPressPct) return false;
  return true;
}

TouchCal touchCalUpgrade(const TouchCal &c, uint8_t minPressPct) {
  TouchCal u = c;
  if (u.pressPct < minPressPct) {
    u.pressPct = minPressPct;
    u.releasePct = (uint8_t)(minPressPct / 2);
  }
  return u;
}

// Insertion sort: n is small (~64) and this keeps the code dependency-free.
static void sortU32(uint32_t *a, uint16_t n) {
  for (uint16_t i = 1; i < n; i++) {
    uint32_t v = a[i];
    int j = i - 1;
    while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; }
    a[j + 1] = v;
  }
}

static uint32_t medianOf(const uint32_t *src, uint16_t n, uint32_t *scratch) {
  for (uint16_t i = 0; i < n; i++) scratch[i] = src[i];
  sortU32(scratch, n);
  return (n & 1) ? scratch[n / 2] : (scratch[n / 2 - 1] + scratch[n / 2] + 1) / 2;
}

static uint32_t absDiff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

TouchCalResult touchCalibrate(const uint32_t *samples, uint16_t n, uint32_t *scratch,
                              const TouchCalParams &p, const TouchCal &ref, uint32_t refBaseline) {
  TouchCalResult r{};
  r.n = n;
  r.reason = CAL_OK;
  if (n < p.minSamples || n < 4) { r.reason = CAL_TOO_FEW; return r; }

  // 1. Robust centre and spread: median and MAD (median absolute deviation).
  r.median = medianOf(samples, n, scratch);
  for (uint16_t i = 0; i < n; i++) scratch[i] = absDiff(samples[i], r.median);
  sortU32(scratch, n);
  uint32_t mad = scratch[n / 2];

  // 2. Outliers: further than ~4 sigma (MAD * 1.48 * 4 ~= 6 * MAD) from the
  //    median. Floors keep a perfectly quiet (quantised, MAD = 0) pad from
  //    calling its normal +-1..2 count jitter "outliers".
  uint32_t band = mad * 6;
  uint32_t minBand = r.median / 200;   // 0.5 %
  if (minBand < 3) minBand = 3;
  if (band < minBand) band = minBand;

  // 3. Mean / stddev / peak-to-peak of the inliers.
  double sum = 0, sum2 = 0;
  uint32_t mn = UINT32_MAX, mx = 0;
  uint16_t in = 0;
  for (uint16_t i = 0; i < n; i++) {
    uint32_t v = samples[i];
    if (absDiff(v, r.median) > band) { r.outliers++; continue; }
    sum += v; sum2 += (double)v * v; in++;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  if (in < 2) { r.reason = CAL_UNSTABLE; return r; }
  double mean = sum / in;
  double var = sum2 / in - mean * mean;
  double noise = var > 0 ? sqrt(var) : 0;
  r.mean = (uint32_t)(mean + 0.5);
  r.noiseX10 = (uint16_t)(noise * 10 + 0.5 > 65535 ? 65535 : noise * 10 + 0.5);
  r.ptp = (uint16_t)(mx - mn > 65535 ? 65535 : mx - mn);

  // 4. Drift: the pad must read the same in the first and second half (a
  //    finger approaching / leaving, or a rail still settling, shows up here).
  uint16_t h = n / 2;
  uint32_t m1 = medianOf(samples, h, scratch);
  uint32_t m2 = medianOf(samples + h, (uint16_t)(n - h), scratch);
  r.drift = (int32_t)m2 - (int32_t)m1;

  // 5. Accept / reject, cheapest explanation first.
  if (r.outliers * 100u > (uint32_t)n * p.maxOutlierPct) { r.reason = CAL_UNSTABLE; return r; }
  if (r.mean < p.baseMin || r.mean > p.baseMax)         { r.reason = CAL_OUT_OF_RANGE; return r; }
  if (noise * 100.0 > (double)r.mean * p.maxNoisePct)   { r.reason = CAL_NOISY; return r; }
  // Limit: maxDriftPct of the baseline, or one stddev for a noisy pad (the
  // half-medians of a random untouched signal differ by only ~0.3 sigma; a
  // steady ramp differs by ~1.7 sigma of its own spread, so a sigma-based
  // limit must stay well below that).
  uint32_t driftLimit = r.mean * p.maxDriftPct / 100;
  uint32_t driftNoise = (uint32_t)(noise + 0.5);
  if (driftLimit < driftNoise) driftLimit = driftNoise;
  if (driftLimit < 2) driftLimit = 2;
  if ((uint32_t)(r.drift < 0 ? -r.drift : r.drift) > driftLimit) { r.reason = CAL_DRIFTING; return r; }
  // A finger only ever LOWERS the reading: steady but below the press
  // threshold of the current untouched level = someone is touching it.
  if (refBaseline && r.mean < touchThresholdBelow(refBaseline, ref.pressPct, ref.pressCounts)) {
    r.reason = CAL_TOUCHED; return r;
  }

  // 6. Derive the thresholds (see touch_logic.h for the formulas).
  uint32_t press = (uint32_t)(p.kNoise * noise + 0.999);
  if (press < r.ptp)       press = r.ptp;
  if (press < p.minCounts) press = p.minCounts;
  uint32_t sleep = (uint32_t)(p.kSleepNoise * noise + 0.999);
  if (sleep < p.minCounts) sleep = p.minCounts;
  if (press > p.maxCounts || press * 100 > r.mean * p.maxPressPct) { r.reason = CAL_NOISY; return r; }
  if (sleep > p.maxCounts) sleep = p.maxCounts;

  TouchCal &c = r.cal;
  c.baseline = r.mean;
  c.noiseX10 = r.noiseX10;
  c.ptp = r.ptp;
  c.pressPct = p.pressPct;
  c.releasePct = (uint8_t)(p.pressPct / 2);
  c.pressCounts = (uint16_t)press;
  c.releaseCounts = (uint16_t)(press / 2 ? press / 2 : 1);
  c.sleepCounts = (uint16_t)sleep;
  return r;
}

// ── 3.7.26: calibration acceptance (F2 c) -- see touch_logic.h ──────────────
TouchCalDecision touchCalDecide(const uint32_t *samples, uint16_t n, uint32_t *scratch,
                                const TouchCalParams &p, const TouchCal &ref, const TouchCalCtx &ctx) {
  TouchCalDecision d;
  const uint32_t good = ctx.goodBase;
  const uint32_t goodLine = good ? touchThresholdBelow(good, ref.pressPct, ref.pressCounts) : 0;
  const uint32_t goodDrop = good > goodLine ? good - goodLine : 0;
  d.conflict = good && ctx.trackerBase && absDiff(ctx.trackerBase, good) > goodDrop;
  d.refBase = (ctx.trackerBase && !d.conflict) ? ctx.trackerBase : (good ? good : ctx.trackerBase);
  const bool shiftRule = ctx.touchedRun >= ctx.shiftAfter;
  d.r = touchCalibrate(samples, n, scratch, p, ref, shiftRule ? 0 : d.refBase);
  d.touchedRun = ctx.touchedRun;
  d.farCand = 0;
  bool ok = d.r.reason == CAL_OK;
  if (ok && shiftRule && d.refBase && d.r.mean < touchThresholdBelow(d.refBase, ref.pressPct, ref.pressCounts))
    d.r.reason = CAL_OK_SHIFT;
  // Far ABOVE the last good calibration: only on a second, agreeing attempt.
  if (ok && good && d.r.mean > good + touchFarLimit(good, ref.pressPct, ref.pressCounts)) {
    if (ctx.farCand && absDiff(d.r.mean, ctx.farCand) <= touchSteadyBand(ctx.farCand, ref.pressCounts)) {
      d.r.reason = CAL_OK_SHIFT;
    } else {
      d.r.reason = CAL_FAR; ok = false;
      d.farCand = d.r.mean;
    }
  }
  if (ok && ctx.trackerBase) {
    if (!good) {
      if (ctx.trackerDown) { d.r.reason = CAL_PRESSED; ok = false; }   // 3.7.12 rule, no reference to overrule it
    } else if (ctx.trackerDown || d.conflict) {
      // The pad is steady, quiet and not below the press line of the
      // trustworthy reference: the tracker is wrong, not the pad.
      if (d.r.reason == CAL_OK) d.r.reason = CAL_OK_TRACKER_WRONG;
      d.rebaseTracker = true;
    }
  }
  if (ok && !ctx.trackerDown) d.rebaseTracker = true;   // fresh, verified-untouched level (3.7.12)
  if (d.r.reason == CAL_TOUCHED) { if (d.touchedRun < 255) d.touchedRun++; }
  else if (ok) d.touchedRun = 0;
  return d;
}

// ── 3.7.26: wake seed (F2 b) -- see touch_logic.h ───────────────────────────
TouchWakeSeed touchWakeSeed(uint32_t sleepBase, uint32_t awakeBase, int32_t goodOffset, bool goodOffsetValid,
                            uint32_t calBase, uint8_t pressPct, uint16_t minDropCounts, uint32_t firstRaw) {
  TouchWakeSeed s;
  const uint32_t refFar = calBase ? touchFarLimit(calBase, pressPct, minDropCounts) : 0;
  s.awakeOk = awakeBase && (!calBase || absDiff(awakeBase, calBase) <= refFar);
  if (!sleepBase) {   // never slept since the reset: nothing rail-off to build on
    if (s.awakeOk)    s.seed = awakeBase;
    else if (calBase) { s.seed = calBase; s.fallback = awakeBase != 0; }
    else              s.seed = awakeBase ? awakeBase : firstRaw;
    return s;
  }
  const uint32_t offFar = touchFarLimit(sleepBase, pressPct, minDropCounts);
  int32_t off = 0;
  if (s.awakeOk && (uint32_t)abs((int32_t)awakeBase - (int32_t)sleepBase) <= offFar) {
    off = (int32_t)awakeBase - (int32_t)sleepBase;
  } else {
    s.fallback = true;
    if (goodOffsetValid && (uint32_t)abs(goodOffset) <= offFar) off = goodOffset;
    else if (calBase && (uint32_t)abs((int32_t)calBase - (int32_t)sleepBase) <= offFar) off = (int32_t)calBase - (int32_t)sleepBase;
    else off = 0;
  }
  s.offset = off;
  int32_t seed = (int32_t)sleepBase + off;
  s.seed = seed > 0 ? (uint32_t)seed : sleepBase;
  return s;
}

// ── 3.7.26: rebase plausibility (F2 d) -- see touch_logic.h ─────────────────
uint32_t touchRebaseCheck(uint32_t mean, uint32_t spread, uint32_t mean2, uint32_t spread2,
                          uint32_t calBase, uint8_t pressPct, uint16_t minDropCounts, uint8_t *reason) {
  if (reason) *reason = REB_NOW;
  if (!calBase || absDiff(mean, calBase) <= touchFarLimit(calBase, pressPct, minDropCounts)) return mean;
  if (spread2 == UINT32_MAX) return 0;   // the caller must take the longer window
  const uint32_t band = touchSteadyBand(mean2, minDropCounts);
  if (spread <= band && spread2 <= band && absDiff(mean, mean2) <= band) {
    if (reason) *reason = REB_NOW_FAR_ACCEPTED;
    return mean2;
  }
  if (reason) *reason = REB_NOW_FAR_REJECTED;
  return calBase;
}

// ── Hold-to-sync timer (3.7.13) -- see touch_logic.h ────────────────────────
void TouchHoldTimer::begin(uint32_t holdMs, uint32_t maxGapMs) {
  _hold = holdMs; _maxGap = maxGapMs;
  cancel();
}

void TouchHoldTimer::wakePress(uint32_t pressMs) {
  cancel();
  _wakePending = true;
  _wakeAt = pressMs;
}

void TouchHoldTimer::cancel() {
  _armed = _fired = _wakePending = _seenUp = _haveLast = false;
  _start = _last = _wakeAt = 0;
}

bool TouchHoldTimer::update(bool down, uint32_t nowMs, bool continuous) {
  bool gap = !continuous && _haveLast && _maxGap && (nowMs - _last) > _maxGap;
  _last = nowMs; _haveLast = true;

  if (!down) {                 // any confirmed release ends the hold
    _armed = _fired = _wakePending = false;
    _seenUp = true;
    return false;
  }
  if (!_armed) {
    if (_wakePending)  { _start = _wakeAt; _armed = true; _wakePending = false; }
    else if (_seenUp)  { _start = nowMs;   _armed = true; }   // press edge seen while awake
    else               return false;                         // down without an observed edge
  } else if (gap && !_fired) {
    _start = nowMs;            // couldn't watch the pad: restart conservatively
  }
  if (!_fired && nowMs - _start >= _hold) { _fired = true; return true; }
  return false;
}

// ── 3.7.33: deep-sleep arming check (touch_logic.h) ─────────────────────────
TouchSleepArmCheck touchSleepArmCheck(uint32_t mean, uint32_t mn, uint32_t mx, uint16_t calPtp, bool trackerLive,
                                      bool padHeld, uint32_t prevSleepBase, uint8_t pressPct, uint16_t pressCounts,
                                      uint8_t maxSpreadPct) {
  TouchSleepArmCheck c;
  c.spreadLimit = mean * maxSpreadPct / 100;
  const uint32_t noiseLimit = (uint32_t)calPtp * 3 / 2;
  if (c.spreadLimit < noiseLimit) c.spreadLimit = noiseLimit;
  c.steady = mx >= mn && (mx - mn) <= c.spreadLimit;
  if ((!trackerLive || padHeld) && prevSleepBase) {
    c.prevLine = touchThresholdBelow(prevSleepBase, pressPct, pressCounts);
    c.looksTouched = mean < c.prevLine;
  }
  c.accept = c.steady && !c.looksTouched;
  return c;
}
