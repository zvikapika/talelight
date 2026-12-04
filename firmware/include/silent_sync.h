#pragma once
// FW 3.7.31: input during the hourly SILENT content sync -- the pure state
// machine (no Arduino/FreeRTOS), unit-tested on the host:
// pio test -e native (test/test_silent_sync/, test/test_ssync_touch/).
//
// main.cpp's input-monitor task (core 1) builds one SilentPoll every
// TOUCH_SAMPLE_MS while the silent sync runs and feeds it here. The first
// interaction latches; the blink task then shows a single green LED in the
// strip's centre at 1 Hz (SILENT_BLINK_ON_MS on / SILENT_BLINK_PERIOD_MS)
// until the sync is over. finish() then says how the wake continues.
//
// What counts as an interaction:
//  - touch (3.7.33, docs/touch.md §18): a press that SilentTouchGate (below)
//    qualified -- sample by sample, not the awake tracker's press edge.
//    3.7.31/3.7.32 latched on any press edge the awake tracker made after
//    arming (4 % line, 3 samples, sharp edge). 11-10 on 3.7.31 (unit A): three
//    of the ten logged hourly syncs latched with nobody touching -- 12:58 five
//    "presses" (lowest readings 840/527/536/703/561 vs base 1021/1022, latch
//    9.0 s into a 32 s sync that downloaded a 2.2 MB tale), 21:58 one (lowest
//    511 vs base 1020, latch 3.35 s in, full-DHCP Wi-Fi connect) and 22:58
//    two (lowest 714/520 vs base 1021/1020, latch 14.35 s into a 19.2 s sync,
//    full DHCP again) -- and each one stepped the lamp on at the end.
//  - knob: at least one encoder detent, or a debounced knob-button press.
// Everything else is ignored, and the light goes back to sleep after the
// sync as if nothing happened.
//
// Once latched an interaction is never cancelled: the blink is the answer to
// it. After the sync (finish()):
//  - touch seen -> 3.7.33: only a touch CONFIRMED in the quiet state after
//    the sync (Wi-Fi off, network stopped; SilentTouchConfirm) gets the
//    touch-wake action (ONE lamp step, screen stays off). Unconfirmed = a
//    phantom: no lamp, back to sleep (counted in ev=stouch).
//  - knob seen -> the knob-wake action: home screen on (OLED on), audio
//    warmed. Detents/presses during the sync are not replayed (no list
//    scroll, no tale start); a knob button still held is swallowed until it
//    is released (swallowKnob), so its release can't start a tale.
//  - both -> both (lamp step only if the touch was confirmed).
//  - none -> straight back to deep sleep.
#include <stdint.h>

#define SILENT_BLINK_PERIOD_MS 1000u
#define SILENT_BLINK_ON_MS      500u

// ── 3.7.33: one touch sample as the silent-sync touch gate sees it ─────────
// Built by touch_sense.cpp right after the awake tracker took the sample.
struct SilentTouchSample {
  uint32_t t = 0;          // ms of the sample
  uint32_t raw = 0;        // reading (driver IIR value)
  bool     armed = false;  // tracker armed (boot phase over)
  bool     down = false;   // tracker pressed after this sample
  bool     eligible = false;  // tracker holdEligible(): sharp edge seen after arming
  bool     blanked = false;   // tracker in a state-change hold-off / re-learn window
  uint32_t base = 0;       // untouched reference: prePress() while down, baseline() otherwise
  uint32_t lastStepMs = 0; // newest firmware state change announced (0 = none)
};

struct SilentTouchGateCfg {
  uint8_t  dropPct = 10;        // the CALIBRATED press line (sleep / wake-confirm criterion), not the 4 % awake line
  uint16_t minDropCounts = 20;  // its floor in counts (calibrated pressCounts)
  uint16_t minMs = 80;          // continuously at/below that line this long
  uint16_t stepGuardMs = 250;   // a state change from this long before the edge up to the decision taints it
  uint8_t  maxCrossings = 2;    // phantom: the reading bounced back over the line more often than this
};

// Why a tracker press did not qualify (ev=stouch counts these).
enum SilentTouchReject : uint8_t {
  STR_NONE = 0,
  STR_UNARMED,     // edge before arming / not hold-eligible (no sharp edge after arming)
  STR_STEP,        // a firmware state change landed near or inside it
  STR_SHALLOW,     // never reached the calibrated (10 %) line
  STR_SHORT,       // reached it, but not for minMs in a row
  STR_BOUNCY,      // crossed the line back and forth (noise burst, not a finger)
  STR_COUNT
};

// Per-sample qualifier for a touch during a background sync. A press counts
// only if ALL of:
//  - the awake tracker accepted it as a press with a sharp edge after arming
//    (holdEligible) and outside a state-change window (not blanked),
//  - no firmware state change (rail, Wi-Fi link/IP, network phase, SD, LED)
//    was announced from stepGuardMs before its edge until it qualified,
//  - its reading went to/below the calibrated press line of the pre-press
//    level (the 10 % line the sleep wake confirmation uses) and stayed
//    there for minMs in a row, crossing that line no more than maxCrossings
//    times (a finger settles; a disturbance bounces).
// Quiet mode (beginQuiet()): the same rules after the sync has stopped; a
// qualified press still held then may re-qualify from the quiet start.
class SilentTouchGate {
public:
  void begin(const SilentTouchGateCfg &c) { *this = SilentTouchGate(); _cfg = c; }
  // Returns true exactly once per press: when it qualifies.
  bool feed(const SilentTouchSample &s);
  // After the sync: state changes before ignoreStepsBeforeMs (Wi-Fi off,
  // the abort) no longer count against a press; a press still down is
  // judged again from nowMs (it must stay at/below the line for minMs in
  // the quiet state). Counters keep running.
  void beginQuiet(uint32_t nowMs, uint32_t ignoreStepsBeforeMs);
  bool inPress() const { return _in; }
  uint16_t pressesSeen() const { return _seen; }      // tracker presses looked at
  uint16_t qualified() const { return _qual; }
  uint16_t rejected(uint8_t why) const { return why < STR_COUNT ? _rej[why] : 0; }
  uint32_t deepestRejected() const { return _deepRej; }   // base - lowest reading of a rejected press
  uint32_t minRaw() const { return _minRaw; }             // lowest reading seen at all (0 = no samples)
  uint32_t firstQualMs() const { return _firstQualMs; }
  uint32_t lastQualDepth() const { return _lastQualDepth; }
  // Trace of the FIRST press looked at: 4 samples before its edge (the
  // tracker's edge is the 3rd sample under its line, so the first two show
  // the level before the dip) + 8 from it, 10 ms apart; its base, line and
  // the ms of its edge (ev=strace).
  static const uint8_t kTrace = 12;
  const uint16_t *trace() const { return _trace; }
  uint8_t traceN() const { return _traceN; }
  uint32_t traceBase() const { return _traceBase; }
  uint32_t traceLine() const { return _traceLine; }
  uint32_t traceT() const { return _traceT; }
  uint8_t traceResult() const { return _traceRes; }   // 0 = still open, 1 qualified, 2 + SilentTouchReject
private:
  SilentTouchGateCfg _cfg{};
  bool     _in = false, _q = false, _tainted = false, _wasDown = false, _wasBelow = false;
  uint8_t  _taintWhy = STR_NONE, _cross = 0;
  uint32_t _start = 0, _base = 0, _line = 0, _belowSince = 0, _min = 0, _ignoreBefore = 0;
  uint16_t _seen = 0, _qual = 0, _rej[STR_COUNT] = {};
  uint32_t _deepRej = 0, _minRaw = 0, _firstQualMs = 0, _lastQualDepth = 0;
  static const uint8_t kPre = 4;
  uint16_t _pre[kPre] = {};
  uint8_t  _preN = 0;
  uint16_t _trace[kTrace] = {};
  uint8_t  _traceN = 0, _traceRes = 0;
  bool     _traceOpen = false;   // the traced (first) press is still being judged
  uint32_t _traceBase = 0, _traceLine = 0, _traceT = 0;
  void endPress();
  void taint(uint8_t why) { if (!_tainted) { _tainted = true; _taintWhy = why; } }
};

struct SilentPoll {
  bool    touchArmed = false;     // touchSenseArmed() after this batch
  uint8_t touchQualified = 0;     // 3.7.33: presses SilentTouchGate qualified in this batch
  bool    touchDown = false;      // tracker state after this batch
  int     encDetents = 0;         // encoderConsumeDelta()
  bool    knobPressed = false;    // knobPressed()
};

enum SilentFirst : uint8_t { SILENT_FIRST_NONE = 0, SILENT_FIRST_TOUCH, SILENT_FIRST_KNOB };

struct SilentOutcome {
  bool wake = false;          // false = back to sleep
  bool lampStep = false;      // touch (confirmed): one lamp step
  bool homeScreen = false;    // knob: OLED on with the home screen
  bool needRelease = false;   // touch still down at the end
  bool swallowKnob = false;   // knob button still down at the end
  bool touchPhantom = false;  // 3.7.33: a touch latched during the sync was not confirmed
};

class SilentSyncInput {
public:
  void begin() { *this = SilentSyncInput(); }
  // One poll. Returns true exactly once: when the first interaction latches
  // (start blinking now).
  bool onPoll(const SilentPoll &p, uint32_t nowMs);
  bool latched() const { return _first != SILENT_FIRST_NONE; }
  SilentFirst first() const { return _first; }
  uint32_t latchMs() const { return _latchMs; }
  bool touchSeen() const { return _touch; }
  bool knobSeen() const { return _knob; }
  uint16_t touchCount() const { return _touchCount; }   // qualified touches seen
  uint16_t knobCount() const { return _knobCount; }     // detents + presses seen
  // 3.7.33: a touch latched -> it must be confirmed in the quiet state
  // (SilentTouchConfirm) before finish() may step the lamp.
  bool needsTouchConfirm() const { return _touch; }
  // The sync is over. touchDownNow / knobDownNow = the pad / knob button at
  // that moment; touchConfirmed = SilentTouchConfirm's verdict (ignored
  // when no touch latched).
  SilentOutcome finish(bool touchDownNow, bool knobDownNow, bool touchConfirmed) const;
private:
  SilentFirst _first = SILENT_FIRST_NONE;
  uint32_t _latchMs = 0;
  bool _touch = false, _knob = false;
  uint16_t _touchCount = 0, _knobCount = 0;
};

// ── 3.7.33: confirmation of a touch latched during the sync ────────────────
// Runs after the sync has stopped and Wi-Fi is off (the light's quiet awake
// state, where the awake tracker has never produced a phantom), while the
// green blink goes on. Confirmed by a press SilentTouchGate qualifies in that
// state (a new one, or the latched one still held: re-judged from the quiet
// start) within windowMs; a knob interaction ends it too (the knob wake then
// handles it). Otherwise: timeout = the latched touch was a phantom.
enum SilentConfirmState : uint8_t { SCONF_PENDING = 0, SCONF_TOUCH, SCONF_KNOB, SCONF_TIMEOUT };
class SilentTouchConfirm {
public:
  void begin(uint32_t nowMs, uint32_t windowMs) { _t0 = nowMs; _win = windowMs; _st = SCONF_PENDING; _doneMs = 0; }
  SilentConfirmState poll(uint32_t nowMs, uint8_t touchQualified, bool knob);
  SilentConfirmState state() const { return _st; }
  uint32_t elapsedMs() const { return _doneMs ? _doneMs - _t0 : 0; }
private:
  uint32_t _t0 = 0, _win = 0, _doneMs = 0;
  SilentConfirmState _st = SCONF_PENDING;
};

// Blink level elapsedMs after the latch: on for the first SILENT_BLINK_ON_MS
// of every SILENT_BLINK_PERIOD_MS (starts ON, so the answer is immediate).
inline bool silentBlinkOn(uint32_t elapsedMs) { return (elapsedMs % SILENT_BLINK_PERIOD_MS) < SILENT_BLINK_ON_MS; }

// Green at the owner's brightness, the same scaling led_util applies to every
// colour (ledDim(c, 255 * pct / 100), truncating), floored at 1 so a
// non-zero brightness never blinks an invisible pixel. Returns the G value.
inline uint8_t silentBlinkGreen(uint8_t brightnessPct) {
  if (brightnessPct > 100) brightnessPct = 100;
  if (brightnessPct == 0) return 0;
  uint32_t scale = 255u * brightnessPct / 100u;   // led_util _toRgbDimmed()
  uint32_t g = 255u * scale / 255u;
  return (uint8_t)(g ? g : 1);
}
