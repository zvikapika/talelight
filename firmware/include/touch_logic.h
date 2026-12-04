#pragma once
// Pure touch-detection logic for the T3 pad: no Arduino, no ESP-IDF, so it
// can be unit-tested on the host (pio test -e native). touch_sense.cpp feeds
// it touchRead() values; it never reads hardware itself.
//
// Classic ESP32 touch readings DROP when touched. Everything here is relative
// to a tracked "untouched" baseline instead of a fixed raw number, because
// the untouched level moves with the rail state, USB vs battery, temperature
// and the enclosure wall (FW <= 3.7.7 used a fixed 850; see constants.h).
#include <stdint.h>

struct TouchLogicConfig {
  uint8_t  pressDropPct;    // press   = reading below baseline - pressDropPct %
  uint8_t  releaseDropPct;  // release = reading above baseline - releaseDropPct % (hysteresis)
  uint16_t minDropCounts;   // press threshold is never closer than this to the baseline
  uint8_t  pressPolls;      // consecutive samples needed to accept a press
  uint8_t  releasePolls;    // consecutive samples needed to accept a release
  uint32_t stuckMs;         // a "press" held this long is treated as a baseline shift
  // 3.7.12: release threshold floor in counts (0 = minDropCounts / 2, the
  // 3.7.8 behaviour). Set from the calibration.
  uint16_t releaseMinCounts;
  // 3.7.15: sample period in ms (0 = 20, the handleTouch() cadence up to
  // 3.7.14). Scales the baseline-tracking rates so their time constants stay
  // the same at any sampling rate (the poll counts above are in samples).
  uint8_t  sampleMs;
  // 3.7.15: a press whose reading has been back ABOVE the press threshold
  // (but not above the release threshold) for this long is re-baselined at
  // that level and released (0 = off). A finger on the pad reads far below
  // the press threshold; a pad sitting a few % low with no finger (a level
  // shift that happened during a press) used to hold the tracker "pressed"
  // until stuckMs (30 s), and every tap in that time was invisible.
  uint32_t shallowStuckMs;
  // 3.7.25: owner's "Touch sensitivity" as the PHYSICAL awake press drop,
  // in tenths of a percent of the untouched baseline (100 = 10.0 %), 0 =
  // not set = the calibrated default (exactly the 3.7.23 thresholds). See
  // touchSensPressDrop() below. Only the AWAKE tracker uses it; the
  // deep-sleep wake line never does. (3.7.24 carried a 1..9 level here.)
  uint16_t pressDropX10;
  // ── 3.7.26 (docs/touch.md F1 + F2). Every field 0 = feature off (the
  // 3.7.25 behaviour), so a config built field-by-field elsewhere keeps it.
  // F1: after a FIRMWARE state change (noteStateChange(): audio on/off, OLED
  // on/off, lamp/LED, Wi-Fi, rail) the untouched reading steps by 3-11 %
  // (about the 10 % press line). Released: samples are ignored until the
  // hold-off ends (>= stepHoldOffMs after the change), then the median of
  // stepLearnSamples samples becomes the baseline (no press decision across
  // the step). Pressed at the change (the lamp steps ON the press edge): the
  // press ends on its normal release, or -- if the reading is back at or
  // above the press line and flat for stepPressedFlatMs -- it is released
  // there; either way the baseline is re-learnt from the next samples.
  uint16_t stepHoldOffMs;
  uint8_t  stepLearnSamples;
  uint16_t stepPressedFlatMs;
  // F2: pressed, the reading flat for untouchedFlatMs at or above the press
  // line of the last GOOD calibration (setReference()), and either the press
  // had no sharp edge or the tracker's baseline sits more than half a press
  // drop above that calibration: not a finger -- a baseline that locked in
  // too high. The press is reclassified (released, re-baselined at the flat
  // level). 11-03: base 1620-1642 vs untouched 1127 held for minutes.
  uint16_t untouchedFlatMs;
  // ── 3.7.27 (docs/touch.md §14). Every field 0 = off (the 3.7.26 tracker).
  // The awake press line moved from 10 % to ~4 % of the baseline (a single
  // finger on the brass pin dips only 5-9 %; 10 % needed a second hand
  // cupping the light). These keep the 3.7.26 false-positive fixes at that
  // shallower line:
  // sharpOnly: a press counts only if it has a SHARP edge (pressSharp()); a
  // crossing without one (a drift, a hand closing in slowly) is absorbed into
  // the baseline instead of stepping the lamp. Seeded presses are unaffected.
  uint8_t  sharpOnly;
  // A press that spanned a state change (the lamp steps ON the press edge)
  // whose untouched level then moved DOWN past the release line used to stay
  // "pressed" (taps invisible) until the 2 s / 30 s guards. Released when the
  // reading has come back UP by at least a press drop from the press minimum,
  // is flat for stepPressedFlatMs and sits within stepRiseBandPct % of the
  // pre-press level (seededRiseBandPct for a seeded press, e.g. the touch-wake
  // press, or one a deferred state change fell into: its reference is a
  // guess); the baseline is then that flat level. With this on, 3.7.26's
  // "flat at/above the press line" release is off (a light finger rests there).
  uint8_t  stepRiseBandPct;
  uint8_t  seededRiseBandPct;
  // A state change that arrives while an excursion (a dip that began at
  // least edgeGuardMs BEFORE the change was announced -- a finger, not the
  // step itself) is in progress no longer blanks it: the re-learn is
  // deferred until that press ends (or the dip ends without one). Non-zero
  // also turns on the "finger landed inside the re-learn window" check: once
  // the hold-off is over, a sample a full press drop below what the window
  // has seen ends the window at that level and is judged as a press.
  uint16_t edgeGuardMs;
  // The untouched reclassification (F2 a) of a SHARP press only when the
  // tracker's baseline is more than touchFarLimit() above the last good
  // calibration (a lock-in, 11-03: +44 %). 3.7.26 used half a press drop,
  // but the OLED alone moves the level by 11 % (ev=tstep oled_on_d -122 at
  // ~1070), so a real single-finger hold with the screen off was "flat above
  // the calibrated press line" and got cut at 2 s.
  uint8_t  reclassFarOnly;
  // ── 3.7.28 (docs/touch.md §15). Every field 0 = off (the 3.7.27 tracker).
  // Boot phase: from bootBegin() (every reset / wake that runs setup()) until
  // the tracker is ARMED. 11-07 on 3.7.27: right after a touch wake the pad
  // read ~1202 between the rail coming on and the OLED/I2C bring-up, which
  // then dropped it ~125 counts to ~1077 (ev=tstep oled_on_d -122/-125 on
  // 3.7.26; on 3.7.27 the drop was taken as a sharp finger edge: a phantom
  // lamp step and, untouched, a hold-to-sync 5 s later). In the boot phase:
  //  - every state change blanks at least bootHoldOffMs (not stepHoldOffMs),
  //  - the "finger landed inside the re-learn window" check is off (a level
  //    still settling can't be called a finger),
  //  - an unsteady re-learn window is retried (up to 4) instead of keeping
  //    the old (boot transient) baseline,
  //  - presses still step the lamp (taps answered during a touch wake's
  //    setup), but only a press edge seen AFTER arming -- or the confirmed
  //    touch-wake press -- may grow into a hold-to-sync (holdEligible()).
  // armRequest() ends it: after the settle time, armLearnSamples steady
  // samples become the baseline (a hard window), at the latest armMaxMs
  // after the request (then the current baseline is kept, REB_ARM_TIMEOUT).
  // A press still held at the request that began before arming, flat at
  // the calibrated untouched level while the tracker's baseline sits more
  // than a press drop above it, is a boot step, not a finger: released
  // (REB_ARM_RECLASSIFIED) and the window taken.
  uint16_t bootHoldOffMs;
  uint8_t  armLearnSamples;
  uint16_t armMaxMs;
  // ── 3.7.29 (docs/touch.md §16). 0 = off (the 3.7.28 tracker).
  // The wake press continues (WPC). Zvika, 11-07, on 3.7.28: a longer touch
  // that woke the light stepped the lamp 1 -> 2 (no 3.7.28 log uploaded yet;
  // reproduced in the native model, test_3729_*). The confirmed wake press is
  // seeded at the awake level (~1080) while the pad reads ~1202 minus the
  // finger once the rail is on, so the seeded press "released" with the
  // finger still on; the tracker then re-learnt the level WITH the finger,
  // and the finger pressing a little harder was a new sharp press. With
  // wakeContinue, the confirmed wake press stays ONE press (down(),
  // holdEligible()) until a real release:
  //  R1 the reading rises by a press drop from its lowest point since the
  //     last state-change window (the finger lifting), or
  //  R2 armed, and the reading is at/above the press line of the
  //     untouched reference (min of the last good calibration and the wake
  //     seed): no finger can read that high, or
  //  R3 any rebase (stuck/reclassified/calibration/sleep).
  // Press edges the tracker sees inside it are merged (no lamp step).
  uint8_t  wakeContinue;
};

// ── 3.7.27: one press attempt (ev=tpress) ────────────────────────────────
// Every dip past the near-miss line while released, and every press, ends
// in one of these; touch_sense.cpp logs them (with the screen/lamp state).
enum TouchAttemptResult : uint8_t {
  ATT_NEAR_MISS = 0,   // dipped past half the press drop, never reached the press line
  ATT_PRESS     = 1,   // accepted (lamp step); logged when it ends
  ATT_UNSHARP   = 2,   // crossed the press line without a sharp edge: absorbed (sharpOnly)
  ATT_GLITCH    = 3,   // crossed the press line too briefly (debounce)
  ATT_BLANKED   = 4,   // a state-change re-learn window saw a dip (unsteady): possibly a lost tap
};
struct TouchAttempt {
  uint8_t  result = 0;
  uint32_t t = 0;            // ms of the sample that ended it
  uint32_t base = 0;         // baseline it was judged against
  uint32_t minRaw = 0;       // lowest reading
  uint32_t thr = 0;          // press line at the time
  uint32_t edgeDrop = 0;     // presses / unsharp: the edge drop (sharp = >= half the press drop)
  uint32_t durMs = 0;        // presses: how long it was held
};

// ── 3.7.26: why the tracker's baseline was re-set (ev=rebase / ev=tstepx) ──
enum TouchRebaseReason : uint8_t {
  REB_NONE = 0,
  REB_STEP_LEARNED,        // re-learnt after a firmware state change (released)
  REB_STEP_UNSTEADY_KEPT,  // the re-learn window was not steady twice: old baseline kept
  REB_STEP_FAR_ACCEPTED,   // far (> 2 press drops) from the last good calibration, two windows agreed
  REB_STEP_FAR_REJECTED,   // far from the last good calibration and not confirmed: old baseline kept
  REB_STEP_RELEASED,       // pressed across a state change, flat at/above the press line: released + re-learnt
  REB_UNTOUCHED,           // pressed but flat at the calibrated untouched level: reclassified as a baseline shift
  REB_STUCK,               // the 30 s stuck guard
  REB_SHALLOW,             // the 2 s shallow guard (3.7.15)
  // touch_sense.cpp (not the tracker):
  REB_NOW,                 // touchSenseRebaseNow() (end of setup on non-touch wakes)
  REB_NOW_FAR_ACCEPTED,    // ... far from the last good calibration, steady on a longer look
  REB_NOW_FAR_REJECTED,    // ... far and unsteady: the last good calibration used instead
  REB_WAKE_SEED_FALLBACK,  // touch wake: the stored awake baseline was implausible; seeded from the rail-off base
  REB_CAL_TRACKER_WRONG,   // a calibration was accepted although the tracker disagreed (tracker re-set)
  REB_PRESLEEP_STALE,      // 3.7.17 pre-sleep untouched run
  // 3.7.28: the boot phase ended (ev=tarm; pressedMs = ms from the request)
  REB_ARMED,               // a steady arming window became the baseline
  REB_ARM_TIMEOUT,         // no steady window by armMaxMs: armed on the current baseline
  REB_ARM_RECLASSIFIED,    // a pre-arm press flat at the calibrated level was a boot step: released
  REB_REASON_COUNT
};
const char *touchRebaseReasonName(uint8_t r);

struct TouchRebaseEvent {
  uint8_t  reason = REB_NONE;
  uint8_t  src = 0;          // state-change source (caller's code), 0xFF = none
  uint32_t oldBase = 0, newBase = 0, raw = 0, ref = 0;
  uint16_t spread = 0;       // max - min of the window that decided it
  uint32_t pressedMs = 0;    // how long the tracker had held the press (0 = released)
  bool     sharp = false;    // the press had a sharp edge
};

// 3.7.26: the "far" limit for any baseline change, relative to the last
// good calibration `ref`: twice the calibrated press drop (~20 %). The
// largest state step measured so far is 10.6 %; 11-03's lock-in was +44 %.
uint32_t touchFarLimit(uint32_t ref, uint8_t pressPct, uint16_t minDropCounts);
// 3.7.26: "flat"/"steady" band for re-learn windows: max(1.5 % of b,
// minDropCounts / 2, 4) counts. The untouched pad's peak-to-peak on Zvika's
// unit is 0-15 counts in 32 of 33 logged calibrations (ev=cal ptp).
uint32_t touchSteadyBand(uint32_t b, uint16_t minDropCounts);

// ── Touch sensitivity (FW 3.7.25: physical value) ───────────────────────────
// The owner's slider (web app) stores the PHYSICAL awake press threshold:
// config/touchPressDropPct = how far (in % of the untouched baseline) a
// reading must drop below the tracked baseline before the awake tracker calls
// a press. Float with 0.1 % resolution, 4.0 .. 25.0; absent/null = the
// calibrated default. The slider's positions are a UI-only table
// (firebase/public/touch_sensitivity_ui.js), so the range/granularity of the
// slider can change without touching stored values or this firmware.
// Relative to the baseline (not absolute touchRead counts) because the
// untouched level differs per unit/enclosure and moves with the rail state.
//
//   d0   = default press drop = max(pressPct % of baseline, noiseFloor)   (3.7.23)
//          (noiseFloor = the calibrated pressCounts = max(6 x noise, ptp, 20))
//   x10 == 0:  d = d0                                                     (default)
//   else:      d = floor(baseline x x10 / 1000)
//              d = min(d, kTouchSensMaxPct % of baseline)                 (cap)
//              d = max(d, noiseFloor, kTouchSensMinPct % of baseline)     (never into the noise)
//   release drop = round(default release drop x d / d0)                   (hysteresis kept)
//
// With the calibrated pressPct of 10, x10 = 100 (10.0 %) gives d0 exactly.
// "Awake" = not in deep sleep, whatever the lamp/OLED/playback state: there
// is ONE awake tracker and one config (touchAwakeConfig()); nothing in the
// awake path picks a threshold from the lamp state.
static const uint8_t  kTouchSensMinPct = 4;    // a press is never < 4 % of the baseline (post-sync level shifts)
static const uint8_t  kTouchSensMaxPct = 25;   // ... and never > 25 % (= TOUCH_CAL_MAX_PRESS_PCT)
static const uint16_t kTouchDropDefaultX10 = 0;                       // "not set" -> calibrated default
static const uint16_t kTouchDropMinX10 = kTouchSensMinPct * 10;       // 4.0 %
static const uint16_t kTouchDropMaxX10 = kTouchSensMaxPct * 10;       // 25.0 %

// 3.7.24 stored a slider LEVEL (1..9, 5 = default) on the SD card / NVS /
// server. Its firmware scaled d0 by this table; at the calibrated 10 % floor
// that is exactly these drops in tenths of a percent. Frozen: used only to
// migrate a 3.7.24 level (level 5 / 0 = default -> 0 = not set).
static const uint8_t  kTouchSensLegacyMin = 1, kTouchSensLegacyMax = 9, kTouchSensLegacyDefault = 5;
static const uint16_t kTouchSensLegacyX10[9] = {200, 170, 145, 120, 100, 85, 70, 55, 40};
uint16_t touchDropFromLegacyLevel(int32_t level);

// x10 (tenths of a %) -> in range: <= 0 -> 0 (default), else clamped to 40..250.
uint16_t touchDropClampX10(int32_t x10);
// Percent (float, as stored/transmitted) -> x10: NaN/inf/<= 0 -> 0 (default),
// else rounded to 0.1 % and clamped to 4.0 .. 25.0 %.
uint16_t touchDropPctToX10(double pct);
// d0 -> d for a physical drop (see above). x10 == 0 returns d0 unchanged.
uint32_t touchSensPressDrop(uint32_t defaultDrop, uint32_t baseline, uint16_t noiseFloor, uint16_t x10);
// Release drop scaled by the same ratio as the press drop (pressDrop / defaultDrop).
uint32_t touchSensReleaseDrop(uint32_t defaultReleaseDrop, uint32_t defaultDrop, uint32_t pressDrop);

// Counters for the remote touch-stats summary (3.7.12). "Excursion" = the
// reading went below the near-miss line (half-way from the baseline to the
// press threshold, 3.7.15: its own line, no longer the release threshold)
// while released. One that never became a press is a glitch if it crossed
// the press threshold (rejected by the debounce) or a near miss if it didn't
// (a weak touch that the threshold missed, or a level wobble).
struct TouchTrackerStats {
  uint16_t presses = 0, releases = 0, glitches = 0, nearMisses = 0, stuck = 0;
  uint32_t depthSum = 0;            // sum of press depths (baseline - lowest reading), counts
  uint16_t depthMin = 0, depthMax = 0;
  // 3.7.15: how deep the near misses went (baseline - lowest reading), so the
  // press threshold can be tuned from the remote logs, and how often the
  // shallow-press guard (shallowStuckMs) fired.
  uint16_t nearMissDepthMin = 0, nearMissDepthMax = 0;
  uint16_t shallowRebases = 0;
  // 3.7.26: presses ended by the state-change rule / reclassified as a
  // locked-in baseline (TouchLogicConfig stepPressedFlatMs / untouchedFlatMs).
  uint16_t stepReleases = 0, reclassified = 0;
  // 3.7.27: crossings absorbed for lack of a sharp edge, presses released by
  // the rise rule, state changes deferred because a finger was already dipping.
  uint16_t unsharp = 0, riseReleases = 0, deferredSteps = 0;
};

// baseline minus dropPct percent, but at least minDropCounts below baseline
// (clamped at 0). Used for the press, release, wake-confirm and deep-sleep
// wake thresholds alike.
uint32_t touchThresholdBelow(uint32_t baseline, uint8_t dropPct, uint16_t minDropCounts);

// Debounced press/release detector with a slowly tracking baseline.
// Call update() once per sample (handleTouch() samples every TOUCH_SAMPLE_MS).
class TouchTracker {
public:
  void begin(const TouchLogicConfig &cfg, uint32_t baseline, bool down, uint32_t nowMs);
  bool update(uint32_t raw, uint32_t nowMs);   // returns the debounced state (3.7.29: down())
  void rebase(uint32_t baseline);              // force baseline, state = released
  void setConfig(const TouchLogicConfig &cfg) { _cfg = cfg; }   // new thresholds, state kept
  const TouchTrackerStats &stats() const { return _st; }
  void clearStats() { _st = TouchTrackerStats(); }
  bool     down() const { return _down || _wcont; }   // 3.7.29: the continuing wake press reads down
  uint32_t baseline() const { return (uint32_t)(_base + 0.5f); }
  uint32_t pressThreshold() const;
  uint32_t releaseThreshold() const;
  // 3.7.15: half-way between the baseline and the press threshold (stats only).
  uint32_t nearMissThreshold() const;
  uint32_t lastRaw() const { return _lastRaw; }
  // True if the most recent update() ended a stuck press by re-baselining
  // (the 30 s guard or, 3.7.15, the shallow-press guard).
  bool     stuckRebased() const { return _stuckRebased; }
  // 3.7.16: the current press began with a SHARP edge: within the last
  // kPreHist released samples before it was accepted (~160 ms at 10 ms) the
  // reading stood at least half a press drop above the sample that completed
  // the press. A finger does that in tens of ms; a drift of the untouched
  // level never does. Only sharp presses (and the confirmed wake press, see
  // seedSharp()) may grow into a hold-to-sync.
  bool     pressSharp() const { return _wcont || (_down && _sharp); }
  // For a press seeded by begin(down = true): was it a real edge (the
  // confirmed touch-wake press) or not (a finger found on the pad).
  void     seedSharp(bool sharp) { _sharp = sharp; _pressArmed = sharp; }
  // Untouched level just before the current press (max of the pre-press
  // window; 3.7.16) and how far the reading fell from it to the accepting
  // sample. Both frozen at the press edge.
  uint32_t prePress() const { return _prePress; }
  uint32_t edgeDrop() const { return _edgeDrop; }

  // ── 3.7.26 ──
  // A firmware state change happened (src = caller's code, for the event
  // log). Samples are ignored until holdUntilMs, then the baseline is
  // re-learnt (see TouchLogicConfig::stepHoldOffMs). Pressed: remembered,
  // re-learnt after the press ends. No-op when stepHoldOffMs == 0.
  // 3.7.27: noteMs = when the change was announced (0 = unknown: no edge
  // guard, the 3.7.26 behaviour).
  void noteStateChange(uint32_t holdUntilMs, uint8_t src, uint32_t noteMs = 0);
  // Oldest queued press attempt (FIFO of kAttq); false = none.
  bool takeAttempt(TouchAttempt &a);
  static const uint8_t kAttq = 8;
  // The last GOOD calibration's untouched level (0 = none): reference for
  // the far check and the untouched reclassification.
  void setReference(uint32_t refBase) { _ref = refBase; }
  uint32_t reference() const { return _ref; }
  // Press line of the reference (the calibrated default line), 0 = none.
  uint32_t referencePressLine() const;
  // In the hold-off / re-learn window after a state change (no press
  // decisions are made in it).
  bool learning() const { return _learnPhase != 0; }
  bool stepPending() const { return _stepWhilePressed; }
  // Oldest queued rebase event (FIFO of kEvq); false = none.
  bool takeEvent(TouchRebaseEvent &e);

  // ── 3.7.28: boot phase / arming (see TouchLogicConfig::bootHoldOffMs) ──
  // Call right after begin() (and seedSharp()) on every boot; no-op when
  // armLearnSamples == 0 (the tracker is then always armed).
  void bootBegin();
  // End of the boot sequence: arm once the level is steady (after
  // settleUntilMs, at the latest armMaxMs after nowMs).
  void armRequest(uint32_t settleUntilMs, uint32_t nowMs);
  bool armed() const { return _armed; }
  bool armPending() const { return _armReq && !_armed; }
  // A sharp press whose edge came after arming, or the confirmed wake
  // press: the only presses that may grow into a hold-to-sync.
  bool holdEligible() const { return _wcont || (pressSharp() && _pressArmed); }
  // Presses accepted in the boot phase (lamp steps, never a sync).
  uint16_t preArmPresses() const { return _preArmPresses; }
  uint8_t  armWindows() const { return _armWindows; }

  // ── 3.7.29: the wake press continues (TouchLogicConfig::wakeContinue) ──
  bool     wakeContinuing() const { return _wcont; }
  // Press edges merged into the wake press (would have been lamp steps).
  uint16_t wakeMerged() const { return _wcMerged; }
  // How it ended: 0 still running / never ran, 1 rise (R1), 2 at the
  // untouched reference (R2), 3 rebase (R3); and when (ms of the sample).
  uint8_t  wakeEndReason() const { return _wcEnd; }
  uint32_t wakeEndMs() const { return _wcEndMs; }
  // The reference R2 compares with (0 = none).
  uint32_t wakeRefLine() const;

  static const uint8_t kPreHist = 16;
  static const uint8_t kLearnMax = 16;
  static const uint8_t kEvq = 8;

private:
  TouchLogicConfig _cfg{};
  float    _base = 0;
  bool     _down = false;
  uint8_t  _agree = 0;       // consecutive samples disagreeing with _down
  uint32_t _downSinceMs = 0;
  uint32_t _shallowSinceMs = 0;   // pressed, reading above the press threshold since (0 = not)
  bool     _shallow = false;
  // 3.7.15: release reference = the untouched level right before the press.
  // 3.7.16: the MAX of the last kPreHist released samples, taken at the press
  // edge. 3.7.15 used the last released sample above the press line, which
  // with 10 ms sampling of the driver's IIR is a sample half-way down the
  // finger's edge -- just above the press line -- so the release line sat at
  // the press line (zero hysteresis): a resting finger hovering near 10 %
  // released and re-pressed (lamp step, hold restart) every few samples.
  uint32_t _prePress = 0;
  uint16_t _hist[kPreHist] = {};
  uint8_t  _histN = 0, _histI = 0;
  bool     _seedInHist = false;   // 3.7.26: _hist[0] is the seeded baseline, not a reading
  bool     _sharp = false;
  uint32_t _edgeDrop = 0;
  uint32_t _lastRaw = 0;
  bool     _stuckRebased = false;
  // stats
  TouchTrackerStats _st;
  bool     _inExcursion = false;
  uint32_t _excursionMin = 0;
  uint32_t _pressMin = 0;
  // 3.7.26
  uint32_t _ref = 0;
  uint8_t  _learnPhase = 0;        // 0 none, 1 hold-off, 2 collecting, 3 soft (after a press)
  uint32_t _holdUntil = 0;
  uint16_t _lrn[kLearnMax] = {};
  uint8_t  _lrnN = 0, _learnTry = 0, _learnSrc = 0xFF;
  uint32_t _learnOld = 0, _farCand = 0;
  bool     _stepWhilePressed = false;
  uint8_t  _stepSrc = 0xFF;
  uint32_t _stepUntil = 0;
  uint32_t _flatMin = 0, _flatMax = 0, _flatSince = 0;
  TouchRebaseEvent _evq[kEvq];
  uint8_t  _evHead = 0, _evN = 0;
  // 3.7.27
  bool     _seeded = false;          // the current press was seeded by begin(down = true)
  uint32_t _excStartMs = 0;          // first sample of the current excursion
  bool     _deferStep = false;       // a state change waits for the current excursion/press
  uint8_t  _deferSrc = 0xFF;
  uint32_t _deferUntil = 0;
  uint32_t _attThr = 0;              // press line at the current press's edge
  uint32_t _lrnMin = 0;              // lowest sample of the current re-learn window
  uint32_t _lastMs = 0;              // time of the last update()
  TouchAttempt _attq[kAttq];
  uint8_t  _attHead = 0, _attN = 0;
  // 3.7.28
  bool     _boot = false;            // boot phase (not armed yet)
  bool     _armed = true;
  bool     _armReq = false;          // armRequest() called
  bool     _armLearn = false;        // the current re-learn window is the arming one
  bool     _pressArmed = true;       // the current press may sync (edge after arming / wake press)
  uint32_t _armReqMs = 0, _armSettle = 0, _armDeadline = 0;
  uint16_t _preArmPresses = 0;
  uint8_t  _armWindows = 0;
  // 3.7.29
  bool     _wcont = false;
  uint32_t _wcSeed = 0, _wcMin = UINT32_MAX, _wcStart = 0, _wcEndMs = 0;
  uint8_t  _wcRise = 0, _wcAbs = 0, _wcEnd = 0;
  uint16_t _wcMerged = 0;
  uint32_t _wcHoldUntil = 0;          // end of the latest state-change hold-off (R1 waits for it)
  bool     _wcSawArmed = false;
  bool updateInner(uint32_t raw, uint32_t nowMs);
  void wakeContinueStep(uint32_t raw, uint32_t nowMs, bool innerWasDown);
  void endWakeContinue(uint8_t reason, uint32_t raw, uint32_t nowMs);
  uint32_t pressLineAt(uint32_t b) const;
  void armStep(uint32_t raw, uint32_t nowMs);
  void finishArm(uint8_t reason, uint32_t oldB, uint32_t raw, uint16_t spread, uint32_t nowMs);
  void pushAttempt(uint8_t result, uint32_t t, uint32_t base, uint32_t minRaw, uint32_t thr,
                   uint32_t edgeDrop, uint32_t durMs);
  void resolveDeferred(uint32_t nowMs, bool pressed);
  void pushEvent(uint8_t reason, uint8_t src, uint32_t oldB, uint32_t newB, uint32_t raw,
                 uint16_t spread, uint32_t pressedMs, bool sharp);
  void startLearn(uint32_t holdUntilMs, uint8_t src, uint8_t phase);   // phase 1 = hard, 3 = soft
  void finishLearn();
  void setBaseFromWindow(uint32_t b);
};

// Wake-from-deep-sleep confirmation: confirmed once `needed` consecutive
// samples are below `threshold`.
class TouchWakeConfirm {
public:
  void begin(uint32_t threshold, uint8_t needed);
  bool feed(uint32_t raw);   // returns confirmed()
  bool confirmed() const { return _run >= _needed; }
private:
  uint32_t _thr = 0;
  uint8_t  _needed = 1;
  uint8_t  _run = 0;
};

// 3.7.17: "the pad is really untouched" -- `needed` consecutive samples at or
// above `line` (the press line of the CALIBRATED untouched level). Used by
// the pre-sleep release wait: the tracker can hold a stale press against a
// baseline frozen above today's untouched level (seen right after the 3.7.16
// OTA: tracker base 1286, pad steady at 1126 = the calibrated level), and
// the sleep then went without touch wake.
class TouchUntouchedRun {
public:
  void begin(uint32_t line, uint8_t needed);
  bool feed(uint32_t raw);   // returns done()
  bool done() const { return _line && _run >= _needed; }
private:
  uint32_t _line = 0;        // 0 = no reference: never done
  uint8_t  _needed = 1;
  uint8_t  _run = 0;
};

// Deep-sleep wake margin adaptation: an unconfirmed (false) touch wake widens
// the margin by stepPct (up to maxPct); a confirmed one narrows it by 1 point
// (down to defPct).
uint8_t touchNextSleepMargin(uint8_t curPct, bool wakeConfirmed,
                             uint8_t defPct, uint8_t stepPct, uint8_t maxPct);

// ── 3.7.29: touch-wake classification (docs/touch.md §16) ───────────────────
// Up to 3.7.28 a touch wake counted only if the finger was still on the pad
// when setup() first read it (2 samples below the armed line, from ~48 ms
// after app start): a quick tap had already lifted, was called a FALSE wake
// (lamp unchanged, margin +4 points up to 24 %). 11-07 (3.7.26/27, unit A): 10
// of 23 touch wakes were "false", every one with first_raw back at the
// untouched level (-1.3 .. +7.5 % of sleep_base) and every one followed by a
// confirmed wake 0-2 s later -- the user tapping again, harder.
// Now an unconfirmed wake is a TAP (the lamp steps, like a confirmed one,
// but nothing is held: no hold-to-sync) when the evidence says the hardware
// really saw a finger:
//   - the line it was armed with is deep: sleep_base - sleep_thr >=
//     tapMinPct % of sleep_base (hover/approach dips were 5.3-8.2 %);
//   - that sleep's reference was steady (armSteady: not baseline_unsteady);
//   - the first reading is not ABOVE the reference by more than
//     aboveBasePct % (a level that jumped up is a supply/state change).
// Anything else is FALSE as before (back to sleep, margin widened).
enum TouchWakeClass : uint8_t { TWAKE_FALSE = 0, TWAKE_CONFIRMED = 1, TWAKE_TAP = 2 };
TouchWakeClass touchClassifyWake(bool confirmed, uint32_t firstRaw, uint32_t sleepBase, uint32_t sleepThr,
                                 bool armSteady, uint8_t tapMinPct, uint8_t aboveBasePct);

// ── Dynamic calibration (FW 3.7.12) ─────────────────────────────────────────
// Run at the end of every sync: measure the untouched pad, reject outliers,
// measure its noise, and derive the thresholds from baseline AND noise, so a
// longer/noisier electrode wire gets wider thresholds and a quiet one gets
// tighter (more sensitive) ones:
//
//   press drop   = max(pressPct % of baseline, pressCounts)
//   pressCounts  = max(kNoise * noise, peak-to-peak of the inliers, minCounts)
//   release drop = max(pressPct/2 %, pressCounts / 2)            (hysteresis)
//   sleep  drop  = max(sleep margin % (adaptive), sleepCounts)
//   sleepCounts  = max(kSleepNoise * noise, minCounts)
//
// noise = standard deviation of the inlier samples. kSleepNoise > kNoise
// because touchRead() returns the core's IIR-smoothed value while the
// deep-sleep FSM compares RAW measurements (~2.6x the smoothed noise).

// What the thresholds are built from. Persisted in NVS by touch_sense.cpp.
struct TouchCal {
  uint32_t baseline;       // untouched level (mean of inliers); 0 = defaults, never measured
  uint16_t noiseX10;       // stddev of inliers x10
  uint16_t ptp;            // max - min of inliers
  uint8_t  pressPct;       // percent floor of the press drop
  uint8_t  releasePct;     // percent floor of the release drop
  uint16_t pressCounts;    // counts floor of the press drop (noise-derived)
  uint16_t releaseCounts;  // counts floor of the release drop
  uint16_t sleepCounts;    // counts floor of the deep-sleep wake drop
};

struct TouchCalParams {
  uint16_t minSamples;     // fewer -> CAL_TOO_FEW
  uint16_t baseMin, baseMax;   // plausible untouched range
  uint8_t  maxOutlierPct;  // more outliers than this -> unstable
  uint8_t  maxNoisePct;    // noise above this % of baseline -> too noisy
  uint8_t  maxPressPct;    // derived press drop above this % of baseline -> too noisy
  uint8_t  maxDriftPct;    // first-half vs second-half median shift -> drifting
  uint8_t  kNoise, kSleepNoise;
  uint8_t  pressPct;       // percent floor for the press drop
  uint16_t minCounts;      // absolute floor for every drop
  uint16_t maxCounts;      // absolute ceiling for pressCounts / sleepCounts
};

enum TouchCalReason : uint8_t {
  CAL_OK = 0,
  CAL_OK_SHIFT,        // accepted although lower than the reference (repeatedly, steadily): the level moved
  CAL_TOO_FEW,
  CAL_OUT_OF_RANGE,
  CAL_UNSTABLE,        // too many outliers
  CAL_NOISY,
  CAL_DRIFTING,        // finger approaching/leaving, or still settling
  CAL_TOUCHED,         // steady but below the reference press threshold: a finger is on the pad
  CAL_PRESSED,         // the awake tracker says pressed (set by the caller)
  // 3.7.26 (appended: the numbers are the ev=cal sub codes)
  CAL_OK_TRACKER_WRONG,// accepted although the awake tracker disagreed with the last good calibration
                       // (its baseline > one press drop away, or it held a press over a steady untouched pad)
  CAL_FAR,             // > 2 press drops ABOVE the last good calibration, not yet confirmed by a second attempt
};
const char *touchCalReasonName(TouchCalReason r);
inline bool touchCalAccepted(TouchCalReason r) { return r == 0 /*CAL_OK*/ || r == 1 /*CAL_OK_SHIFT*/ || r == 9 /*CAL_OK_TRACKER_WRONG*/; }

struct TouchCalResult {
  TouchCalReason reason;
  TouchCal cal;            // valid when reason is CAL_OK / CAL_OK_SHIFT
  uint32_t median;
  uint16_t n, outliers;
  int32_t  drift;          // median(second half) - median(first half)
  uint32_t mean;           // inlier mean (also filled when rejected, for the log)
  uint16_t noiseX10, ptp;
};

// The 3.7.8 fixed-ratio behaviour, used until the first calibration lands.
TouchCal touchCalDefaults(uint8_t pressPct, uint8_t releasePct, uint16_t minCounts);

// 3.7.24: THE awake tracker config (touch_sense.cpp uses nothing else while
// awake): thresholds from the calibration in use, debounce/timing fields from
// `timing` (its threshold fields are ignored), plus the owner's sensitivity
// (3.7.25: physical press drop x10, clamped with touchDropClampX10()).
TouchLogicConfig touchAwakeConfig(const TouchCal &c, const TouchLogicConfig &timing, uint16_t pressDropX10,
                                  uint16_t defaultX10 = 0);
// 3.7.27: the awake press drop when the owner hasn't set one, in tenths of a
// percent (touch_sense.cpp passes TOUCH_AWAKE_DEFAULT_DROP_X10 as defaultX10
// above; 0 there = the calibrated pressPct, i.e. 3.7.23-3.7.26's 10 %).

// True if a stored calibration is internally consistent and in range.
bool touchCalPlausible(const TouchCal &c, const TouchCalParams &p);

// 3.7.15: a calibration stored by an older firmware carries its press % floor
// (3 % up to 3.7.14). Raise the press floor to at least minPressPct (release
// = half of it); the measured baseline / noise / count floors are kept.
TouchCal touchCalUpgrade(const TouchCal &c, uint8_t minPressPct);

// samples: n raw readings in time order (not modified). scratch: n entries of
// work space. ref: the calibration in use (its baseline 0 = no reference, so
// no "touched" check). refBaseline: the current untouched level to compare
// with (awake tracker baseline or ref.baseline; 0 = no check).
TouchCalResult touchCalibrate(const uint32_t *samples, uint16_t n, uint32_t *scratch,
                              const TouchCalParams &p, const TouchCal &ref, uint32_t refBaseline);

// ── 3.7.26 (F2 c): calibration acceptance around touchCalibrate() ──────────
// Up to 3.7.25 the "touched" check compared with the awake tracker's
// baseline and a pressed tracker rejected the calibration outright, so a
// tracker that had locked in too high (11-03: 1620-1642 vs untouched 1127)
// made every repairing calibration fail. Now:
//  - reference = the tracker's baseline only while it agrees with the last
//    GOOD calibration (within one calibrated press drop); otherwise the last
//    good calibration (conflict). No good calibration yet -> the tracker.
//  - a steady, quiet result that is not below the reference's press line is
//    accepted even when the tracker holds a press or disagrees
//    (CAL_OK_TRACKER_WRONG; the caller re-sets the tracker). Without a good
//    calibration a pressed tracker still rejects (CAL_PRESSED).
//  - a result more than touchFarLimit() ABOVE the last good calibration
//    needs a second attempt that agrees (within touchSteadyBand) before it is
//    accepted (CAL_OK_SHIFT); the first is rejected as CAL_FAR. (Far BELOW
//    is "touched", with the 3.7.12 shift rule.)
struct TouchCalCtx {
  uint32_t goodBase = 0;      // last accepted (stored) calibration baseline, 0 = none
  uint32_t trackerBase = 0;   // awake tracker's baseline, 0 = the tracker hasn't run this boot
  bool     trackerDown = false;
  uint8_t  touchedRun = 0;    // consecutive CAL_TOUCHED so far
  uint8_t  shiftAfter = 3;    // TOUCH_CAL_SHIFT_AFTER
  uint32_t farCand = 0;       // the previous attempt's unconfirmed CAL_FAR mean (0 = none)
};
struct TouchCalDecision {
  TouchCalResult r;
  uint32_t refBase = 0;       // what the "touched" check compared with (logged as ref_base)
  bool     conflict = false;  // tracker vs last good calibration
  bool     rebaseTracker = false;
  uint32_t farCand = 0;       // store for the next attempt
  uint8_t  touchedRun = 0;    // updated run
};
TouchCalDecision touchCalDecide(const uint32_t *samples, uint16_t n, uint32_t *scratch,
                                const TouchCalParams &p, const TouchCal &ref, const TouchCalCtx &ctx);

// ── 3.7.26 (F2 b): awake baseline seed after a deep-sleep wake ─────────────
// The touch-wake press is held against this seed until it releases. Up to
// 3.7.25 it was the awake tracker's baseline from right before the sleep
// (rtcAwakeBase), whatever it was -- 11-03 it carried 1627 across three
// sleeps. Now it is the RAIL-OFF baseline measured right before that sleep
// (sleepBase: 16 steady samples, the most trustworthy number we have) plus
// the awake offset:
//   awake offset = awakeBase - sleepBase, when awakeBase is within
//                  touchFarLimit() of the last good calibration (calBase)
//   otherwise      the last offset that passed that test (goodOffset)
//   otherwise      calBase - sleepBase (if |.| <= far limit), else 0
// fallback = the stored awakeBase was not used. No sleepBase (first boot):
// awakeBase, calBase or firstRaw, in that order.
struct TouchWakeSeed { uint32_t seed = 0; int32_t offset = 0; bool fallback = false; bool awakeOk = false; };
TouchWakeSeed touchWakeSeed(uint32_t sleepBase, uint32_t awakeBase, int32_t goodOffset, bool goodOffsetValid,
                            uint32_t calBase, uint8_t pressPct, uint16_t minDropCounts, uint32_t firstRaw);

// ── 3.7.26 (F2 d): plausibility of a direct rebase (touchSenseRebaseNow) ───
// mean/spread of a short window; if it is further than touchFarLimit() from
// the last good calibration, the caller takes a longer window (mean2 /
// spread2): accepted when that is steady and agrees with the first,
// otherwise the last good calibration is used. Returns the baseline to use
// and sets *reason (REB_NOW / REB_NOW_FAR_ACCEPTED / REB_NOW_FAR_REJECTED).
// needLonger: call once with spread2 = UINT32_MAX to ask whether the longer
// window is needed (returns 0 then).
uint32_t touchRebaseCheck(uint32_t mean, uint32_t spread, uint32_t mean2, uint32_t spread2,
                          uint32_t calBase, uint8_t pressPct, uint16_t minDropCounts, uint8_t *reason);

// ── Hold-to-sync timer (FW 3.7.13) ──────────────────────────────────────────
// A manual sync needs holdMs of CONTINUOUS touch (TOUCH_SYNC_HOLD_MS, 5 s since 3.7.23),
// also right after a touch wake. Fed the tracker's debounced state on every
// handleTouch() sample. Rules:
//  - The hold starts only at a press EDGE seen while awake (an up sample
//    followed by a down sample), or at the confirmed wake press
//    (wakePress()). A pad that already reads "down" on the first samples with
//    no wake press behind it never starts a hold until it has been released.
//  - Any released sample ends the hold (and a pending wake press).
//  - Two samples more than maxGapMs apart while a hold runs (loop() was
//    blocked and could have missed a release + re-press) restart it from the
//    later sample -- unless the caller says the samples in between were all
//    seen (continuous = true, 3.7.16: the background sampler ran and its ring
//    didn't overflow). The gap between the wake press and the first sample
//    (setup() running) is not checked: that hold is measured from the wake
//    press itself.
//  - update() returns true once per hold, the moment it reaches holdMs.
// FW <= 3.7.12 used a bare touchDownAt, set to 0 (= boot) on a touch wake.
class TouchHoldTimer {
public:
  void begin(uint32_t holdMs, uint32_t maxGapMs);
  void wakePress(uint32_t pressMs);        // touch wake confirmed at pressMs
  void cancel();                           // forget everything (pad needs a release first)
  bool update(bool down, uint32_t nowMs, bool continuous = false);  // true exactly when the hold completes
  bool holding() const { return _armed; }
  bool fired() const { return _fired; }
  uint32_t heldMs(uint32_t nowMs) const { return _armed ? nowMs - _start : 0; }
private:
  uint32_t _hold = 5000, _maxGap = 0;
  uint32_t _start = 0, _last = 0, _wakeAt = 0;
  bool _armed = false, _fired = false, _wakePending = false, _seenUp = false, _haveLast = false;
};

// (3.7.14's TouchDeepGate -- hold-to-sync only on presses >= 15 % deep -- was
// removed in 3.7.16: see TOUCH_SYNC_HOLD_MAX_GAP_MS in constants.h and
// TouchTracker::pressSharp() above.)

// ── Press-to-lamp latency summary (FW 3.7.16) ──────────────────────────────
// ms from the sample that completed a press (the edge) to the lamp change
// for it. Accumulated in RTC memory, reported once per sync (ev=tapl).
struct TouchLatency {
  uint16_t n = 0;
  uint32_t sum = 0;
  uint16_t max = 0;
  void add(uint32_t ms) {
    if (ms > 0xFFFF) ms = 0xFFFF;
    if (n < 0xFFFF) { n++; sum += ms; }
    if (ms > max) max = (uint16_t)ms;
  }
  uint16_t avg() const { return n ? (uint16_t)(sum / n) : 0; }
};

// ── 3.7.33: deep-sleep touch-wake arming, one rule for EVERY sleep entry ────
// (docs/touch.md §18). touch_sense.cpp touchSenseArmSleepWake() measures the
// pad after the caller put it in its sleep state (rail released, Wi-Fi off,
// LED line held low) -- TOUCH_ARM_SAMPLES readings -- and asks this whether
// that window can be the wake reference:
//  - steady: max - min within max(maxSpreadPct % of the mean, 1.5 x the
//    calibrated peak-to-peak);
//  - looks touched: lower than the press line (calibrated press %) of the
//    previous sleep's reference, which was measured in this same state.
//    Checked whenever the awake tracker can't vouch for "untouched": no
//    tracker ran this wake (sleeping straight from setup()), OR -- new in
//    3.7.33 -- the pre-sleep release wait ran out with the tracker still
//    holding a press (padHeld). Up to 3.7.32 that second case slept WITHOUT
//    touch wake (ev=sleep pad_held_no_touch_wake: only the knob could wake
//    the light); now it is armed like every other sleep.
// Window accepted -> base = mean; the caller re-samples otherwise and, out of
// time, arms on the last window anyway (the level itself moved). The line is
// always base - max(marginPct %, sleepCounts): the normal sleep criterion.
struct TouchSleepArmCheck {
  bool steady = false, looksTouched = false, accept = false;
  uint32_t spreadLimit = 0, prevLine = 0;
};
TouchSleepArmCheck touchSleepArmCheck(uint32_t mean, uint32_t mn, uint32_t mx, uint16_t calPtp, bool trackerLive,
                                      bool padHeld, uint32_t prevSleepBase, uint8_t pressPct, uint16_t pressCounts,
                                      uint8_t maxSpreadPct);
inline uint32_t touchSleepWakeLine(uint32_t base, uint8_t marginPct, uint16_t sleepCounts) {
  return touchThresholdBelow(base, marginPct, sleepCounts);
}
