#pragma once
// TaleLight touch pad (GPIO15 / T3) -- hardware side of the baseline-
// relative touch detection. Pure logic lives in touch_logic.h (unit-tested);
// this file reads touchRead(), keeps state across deep sleep in RTC memory,
// and programs the deep-sleep wake threshold.
//
// Call order:
//   setup():  touchSenseCaptureHwSnapshot();          // before ANY touchRead()
//             TouchBegin r = touchSenseBegin(cause);  // false-wake guard
//             touchSenseStartSampler();                // 3.7.16: touch wake, right after the rail is on
//             ... peripherals up (setup() drains the sampler between steps on a touch wake) ...
//             touchSenseArmNow();                      // 3.7.28: non-touch wakes (was touchSenseRebaseNow())
//             touchSenseArmRequest();                  // 3.7.28: touch wake / finger held: arms in the background
//             touchSenseStartSampler();                // 3.7.15: background sampling (no-op if running)
//   loop():   bool down = touchSenseUpdate(&edges);    // drains the sampler
//   sleep:    touchSenseStopSampler(); touchSenseWaitRelease(ms); <release rail pin>;
//             touchSenseArmSleepWake(true);            // just before esp_deep_sleep_start()
#include <Arduino.h>
#include <esp_sleep.h>

enum TouchBegin {
  TOUCH_BEGIN_IDLE,            // non-touch wake, pad untouched
  TOUCH_BEGIN_HELD,            // non-touch wake, but a finger is on the pad
  TOUCH_BEGIN_WAKE_CONFIRMED,  // touch wake, real press seen
  TOUCH_BEGIN_FALSE_WAKE,      // touch wake, no press seen -> go back to sleep
  // 3.7.29: touch wake, the finger already gone when setup() looked, but the
  // evidence says it was a tap (touchClassifyWake()): the lamp steps like a
  // confirmed wake; nothing is held (no hold-to-sync, tracker released).
  TOUCH_BEGIN_WAKE_TAP,
};

// Reads the touch registers the sleeping touch FSM left behind (last
// measurement + armed threshold). Diagnostic only; must run before the
// first touchRead() of the boot, which re-initialises the peripheral.
void touchSenseCaptureHwSnapshot();

// First touchRead() of the boot (initialises the core driver), the
// false-wake guard for touch wakes, and tracker seeding.
TouchBegin touchSenseBegin(esp_sleep_wakeup_cause_t cause);

// Re-seed the awake baseline from the current reading. Call once the rail,
// OLED and WiFi are in their awake state (end of setup()) on non-touch wakes.
void touchSenseRebaseNow();

// 3.7.28: the boot phase. touchSenseBegin() starts every boot DISARMED: in
// it, state changes blank TOUCH_BOOT_STEP_HOLDOFF_MS and no press edge can
// start a hold-to-sync (only the confirmed touch-wake press can). Arming =
// a steady window of TOUCH_BOOT_ARM_SAMPLES samples after the boot sequence
// (at most TOUCH_BOOT_ARM_MAX_MS), logged as ev=tarm.
//  touchSenseArmNow():     blocking, end of setup() on non-touch wakes (cold
//                          boot, reset, OTA, knob): replaces touchSenseRebaseNow();
//                          a timeout falls back to it.
//  touchSenseArmRequest(): non-blocking (touch wake, or a finger held at
//                          boot): the sampler's samples arm it.
void touchSenseArmNow();
void touchSenseArmRequest();
bool touchSenseArmed();

// 3.7.15: background sampler. An esp_timer reads touchRead() every
// TOUCH_SAMPLE_MS into a ring (TOUCH_SAMPLE_RING samples); touchSenseUpdate()
// feeds every buffered sample to the tracker in order, so a loop() iteration
// that takes 100+ ms (OLED redraw, SD, blocking fades) can't skip a tap. Stop
// it before anything reconfigures the touch channel (sleep arming).
void touchSenseStartSampler();
void touchSenseStopSampler();

// Edges seen by one touchSenseUpdate() call (3.7.15: one call can cover
// several samples, so a whole tap -- press AND release -- can fall into it).
// 3.7.16: firstPressMs = millis() of the sample that completed the first
// press in this batch (0 = none) -- for the press-to-lamp latency log;
// continuous = every sample since the previous call was seen (sampler on, no
// ring overflow), so a long gap between two calls hid nothing.
struct TouchEdges { uint8_t presses = 0, releases = 0; uint32_t firstPressMs = 0; bool continuous = false; };

// Debounced press/release with hysteresis, baseline tracking, edge +
// periodic Serial logging, for every sample since the last call (sampler
// running) or one fresh sample (sampler stopped). Returns true while the pad
// is pressed after the last sample; edges (optional) gets the counts.
bool touchSenseUpdate(TouchEdges *edges = nullptr);

// 3.7.16: true while the current press may count toward hold-to-sync: it
// began with a sharp edge (TouchTracker::pressSharp(), touch_logic.h) or is
// the confirmed touch-wake press. Replaces 3.7.14's touchSenseSyncDeep() (a
// 15 % depth gate that real light holds failed).
bool touchSenseHoldEligible();
// Remote-log ev=hold: result 1 = hold-to-sync fired, 0 = a press WITHOUT a
// sharp edge lasted TOUCH_SYNC_HOLD_MS and was ignored (logged by
// touchSenseUpdate() itself, once per press), 2 (3.7.28) = a sharp press
// whose edge came before arming lasted that long (ignored).
void touchSenseLogHold(uint8_t result, uint32_t heldMs);

// 3.7.16: one lamp step answered a press edge seen at edgeMs (millis()).
// firstAfterWake = the first press after a confirmed touch wake (the 1 -> 2
// step); inSetup = handled by setup()'s touch service, before loop();
// oldWaitMs = how long 3.7.15 would have left it waiting (setup() end minus
// edgeMs; 0 if it came after setup()). Summarised per sync as ev=tapl.
void touchSenseNoteLampStep(uint32_t edgeMs, uint32_t nowMs, bool firstAfterWake, bool inSetup);
void touchSenseNoteWakeOldWait(uint32_t oldWaitMs);

// Waits (bounded) until the pad reads released. false = still pressed.
bool touchSenseWaitRelease(uint32_t timeoutMs);

// Measures a fresh untouched baseline under the current (sleep-like)
// conditions, derives the wake threshold and -- if enableWake -- writes it to
// the touch hardware and enables touch as a deep-sleep wake source.
// enableWake=false only measures/logs/stores (diagnostic builds).
// Returns true if touch wake was armed.
// 3.7.33: called on EVERY path into deep sleep, also when the release wait
// ran out (padHeld = true: up to 3.7.32 that sleep had no touch wake at all);
// the window is then checked against the previous sleep's reference like a
// sleep straight from setup() (touchSleepArmCheck(), touch_logic.h).
bool touchSenseArmSleepWake(bool enableWake, bool padHeld = false);
// 3.7.33: what that call armed, for the per-sleep remote record (ev=sarm).
struct TouchSleepArmInfo {
  uint32_t base = 0, thr = 0, hwThr = 0, spread = 0, prevBase = 0, awakeBase = 0, ms = 0;
  uint8_t  margin = 0, tries = 0;
  bool     steady = false, looksTouched = false, padHeld = false;
  uint8_t  result = 0;   // 0 arm FAILED (hw readback), 1 armed, 2 disarmed after false wakes, 3 measured only
};
TouchSleepArmInfo touchSenseLastSleepArm();
// 3.7.33: true around a background sync's own sleep: its tracker ran in the
// sync's state, so it doesn't overwrite the stored awake baseline.
void touchSenseKeepAwakeBase(bool keep);

// ── 3.7.33: the silent-sync touch gate (silent_sync.h SilentTouchGate) ─────
// While set, every sample the tracker takes is also fed to the gate (same
// lock as touchSenseUpdate()). touchSenseTakeQualified() = presses it
// qualified since the last call. nullptr = off.
class SilentTouchGate;
void     touchSenseSetSilentGate(SilentTouchGate *g);
uint8_t  touchSenseTakeQualified();
uint32_t touchSenseLastStepMs();
// State changes announced as TSTEP_NET / TSTEP_SD since the last call (reset = true clears).
void     touchSenseNoteCounts(uint16_t &net, uint16_t &sd, bool reset);
// 3.7.33: one ev=tawake record for this wake (samples, raw/baseline min-max,
// ms blind in state-change windows, ms pressed); call at sleep entry before arming.
void     touchSenseLogAwakeEnvelope();

// For logs and the TOUCH_COLLECT_MODE upload.
struct TouchSenseStats {
  uint32_t raw, baseline, pressThr, releaseThr;   // awake tracker, now
  uint32_t firstRaw;                              // first touchRead() of this boot
  uint32_t hwSnapRaw, hwSnapThr, hwSnapActive;    // registers at boot (from the sleeping FSM)
  uint32_t sleepBase, sleepThr, awakeBase;        // measured before the LAST sleep
  uint8_t  marginPct;                             // current deep-sleep margin
  bool     lastArmed;                             // was touch wake armed for the last sleep
  uint16_t falseWakes, confirmedWakes, falseWakeRun;
  uint32_t wakeConfirmMs;                         // ms into setup() the press was confirmed (0 = n/a)
  // 3.7.12 calibration in use (calBase 0 = defaults, never calibrated)
  uint32_t calBase, calSeq;
  uint16_t calNoiseX10, calPressCounts, calSleepCounts;
  uint8_t  calPressPct;
  uint16_t pressDropX10;   // 3.7.25: awake press drop in use, tenths of % (0 = calibrated default)
};

// ── Touch sensitivity (FW 3.7.25: physical value) ──────────────────────────
// Owner's slider (web app -> config/touchPressDropPct -> deviceState config ->
// SD /config/device.json). Sets the AWAKE press drop only (every touch while
// not in deep sleep, lamp on or off); the deep-sleep wake threshold and the
// wake confirmation are untouched. Formula: touch_logic.h.
enum TouchSensSource : uint8_t { TSENS_SRC_DEFAULT = 0, TSENS_SRC_SD, TSENS_SRC_NVS, TSENS_SRC_SYNC,
                                 TSENS_SRC_SD_LEGACY, TSENS_SRC_NVS_LEGACY };
// Applies `x10` (tenths of a %; clamped to 40..250, 0 = default) to the
// awake tracker at once. Logs (Serial + remote ev=tsens) when it changed, or
// always when logIt (boot). Returns true if it changed.
bool     touchSenseSetPressDrop(uint16_t x10, TouchSensSource src, bool logIt);
uint16_t touchSensePressDropX10();
TouchSenseStats touchSenseStats();
void   touchSenseLog(const char *tag);
String touchSenseStatsJson();

// ── Dynamic calibration + remote log (FW 3.7.12) ───────────────────────────
enum TouchCalTrigger : uint8_t {
  TOUCH_CAL_AFTER_SYNC = 0,         // pollAndSync() finished OK
  TOUCH_CAL_AFTER_FAILED_SYNC = 1,  // pollAndSync() returned an error (WiFi is off either way)
  TOUCH_CAL_BOOT_OTA = 2,           // first boot after an OTA (that boot skips its sync)
  TOUCH_CAL_STALE_BEFORE_SLEEP = 3, // 3.7.18: going to sleep, last attempt older than TOUCH_CAL_MAX_AGE_S
  TOUCH_CAL_COLD_BOOT = 4,          // 3.7.26: end of a cold-boot setup(), audio up (run state)
};
// Measures the untouched pad (TOUCH_CAL_SAMPLES readings), and if the
// measurement is plausible, steady and untouched, makes it the calibration
// in use (awake thresholds now, deep-sleep threshold at the next sleep) and
// stores it in NVS. Otherwise keeps the previous one. Logs both outcomes
// (Serial + remote log). Blocks ~0.8 s. Call with WiFi already off.
// Returns true if accepted.
// 3.7.26: apply = false measures and logs only (ev=cal result "measured"):
// for a pad NOT in the state the light runs in. Run state = rail on, Wi-Fi
// off, audio I2S up (setupAudio()/rewarmAudio()); the 02:00 timer sync and
// the cold-boot sync end with the I2S released or never started. Which
// peripheral moves the level is not known yet (F1) -- ev=tstep measures it.
// Acceptance (touch_logic.h touchCalDecide()) is checked against the last
// GOOD calibration when the awake tracker disagrees with it (F2).
bool touchSenseCalibrate(TouchCalTrigger trigger, uint32_t battMv, bool apply = true);
// 3.7.18: seconds since the last touchSenseCalibrate() attempt (accepted or
// not), on the time() clock; UINT32_MAX if none since the last reset. With
// the background sync daily instead of hourly, goToSleep() tops the
// calibration up (rail on, WiFi off) once it is older than TOUCH_CAL_MAX_AGE_S.
uint32_t touchSenseCalAttemptAgeS();

// Remote-log records (buffered in RTC memory; uploaded by remoteLogSync()).
void touchSenseLogBoot(int resetReason, int wakeCause, uint32_t battMv, uint32_t boots);
void touchSenseLogStats();            // once per sync, just before the upload
void touchSenseLogPadHeldAtSleep();   // sleeping without touch wake because the pad read pressed
// 3.7.15: adds the wake-to-light timings (millis()) to this wake's ev=wake record.
void touchSenseLogWakeTiming(uint32_t setupMs, uint32_t railMs, uint32_t litMs, uint32_t readyMs);

// ── 3.7.26: firmware state changes (docs/touch.md F1) ──────────────────────
// The untouched reading moves 3-11 % with the light's own state. Every code
// path that changes one of these calls touchSenseNoteStateChange() right
// when it does (extraMs = how long the change itself takes, e.g. a fade):
// the tracker ignores the pad until TOUCH_STEP_HOLDOFF_MS + extraMs later and
// then re-learns its baseline (or, mid-press, once the press is over). Safe
// from any task (Wi-Fi event callbacks); applied to the sample stream in
// time order. The per-source effect is summarised once per sync (ev=tstep).
enum TouchStateSrc : uint8_t {
  TSTEP_AUDIO_ON = 0, TSTEP_AUDIO_OFF, TSTEP_OLED_ON, TSTEP_OLED_OFF, TSTEP_LED,
  TSTEP_WIFI_ON, TSTEP_WIFI_OFF, TSTEP_RAIL_ON,
  // 3.7.33: during a sync -- Wi-Fi link/IP events and every sync phase step
  // (connect, TLS request, download start/end, commit), and SD write bursts.
  TSTEP_NET, TSTEP_SD,
  TSTEP_SRC_COUNT
};
void touchSenseNoteStateChange(TouchStateSrc src, uint32_t extraMs = 0);

// 3.7.27: what the light is showing, for the per-attempt remote log
// (ev=tpress): main.cpp calls it on every handleTouch() pass.
void touchSenseSetUiState(bool oledOn, int8_t lampIdx, bool playing);
