// TaleLight touch pad -- see touch_sense.h for the call order and
// constants.h ("Touch detection: baseline-relative") for the numbers.
//
// Why this exists (FW 3.7.8): FW <= 3.7.7 used a fixed raw threshold (850)
// awake and handed the same 850 to touchSleepWakeUpEnable(). With the
// Arduino core this project builds against (3.3.x, IDF 5.5, the "touch-ng"
// driver), that argument is ignored on classic ESP32; the hardware wake
// threshold was whatever the core's first-touchRead() auto-benchmark set:
// 98.5 % of the reading at that moment. That one number explains the false
// wakes (1.5 % margin) and the no-wake after a touch wake (benchmarked with
// the finger still on the pad). Here the wake threshold is always written
// explicitly, right before sleeping, from a fresh untouched baseline.
#include "touch_sense.h"
#include "touch_logic.h"
#include "silent_sync.h"   // 3.7.33: SilentTouchGate fed per sample during a background sync
#include "constants.h"
#include "log_util.h"
#include "remote_log.h"
#include <Preferences.h>
#include <time.h>
#include <esp_timer.h>
#include "hal/touch_sensor_ll.h"   // register reads for the wake snapshot / threshold readback

// ── State kept across deep sleep (RTC slow memory; reset on power-on) ──────
static RTC_DATA_ATTR uint32_t rtcSleepBase   = 0;   // untouched baseline measured right before the last sleep
static RTC_DATA_ATTR uint32_t rtcSleepThr    = 0;   // wake threshold written for the last sleep
static RTC_DATA_ATTR uint32_t rtcAwakeBase   = 0;   // awake tracker's baseline at that moment (rail on)
static RTC_DATA_ATTR uint8_t  rtcMarginPct   = TOUCH_SLEEP_DROP_PCT;
static RTC_DATA_ATTR bool     rtcArmed       = false;
static RTC_DATA_ATTR uint16_t rtcFalseWakes  = 0;
static RTC_DATA_ATTR uint16_t rtcConfirmed   = 0;
static RTC_DATA_ATTR uint16_t rtcFalseRun    = 0;   // consecutive false touch wakes
// 3.7.29: unconfirmed touch wakes accepted as taps (touchClassifyWake()), and
// whether the last sleep's reference was steady (a tap needs it).
static RTC_DATA_ATTR uint16_t rtcTapWakes    = 0;
static RTC_DATA_ATTR bool     rtcArmSteady   = false;
// 3.7.12
static RTC_DATA_ATTR uint8_t  rtcCalTouchedRun = 0; // consecutive calibrations rejected as "touched"
// 3.7.18: time() of the last calibration attempt, accepted or not (0 = none
// since the last reset). Kept through deep sleep.
static RTC_DATA_ATTR uint32_t rtcCalTryTs = 0;
static RTC_DATA_ATTR TouchTrackerStats rtcAcc;      // touch stats since the last remote summary
static RTC_DATA_ATTR uint16_t rtcAccFalse0 = 0, rtcAccConf0 = 0;   // wake counters at the last summary
// 3.7.15: background-sampler counters since the last remote summary (ev=touchx)
static RTC_DATA_ATTR uint32_t rtcAccSamples = 0;
static RTC_DATA_ATTR uint16_t rtcAccGapMax = 0, rtcAccGaps100 = 0, rtcAccOverflows = 0;
// 3.7.16: press-to-lamp latency since the last remote summary (ev=tapl)
static RTC_DATA_ATTR TouchLatency rtcLatWake, rtcLatTap, rtcLatOldWait;
static RTC_DATA_ATTR uint16_t rtcLatWakeInSetup = 0;
// 3.7.26: awake-minus-rail-off offset of the last sleep whose awake baseline
// agreed with the last good calibration (touchWakeSeed()), and the previous
// calibration attempt's unconfirmed far-above result (touchCalDecide()).
static RTC_DATA_ATTR int32_t  rtcGoodOffset = 0;
static RTC_DATA_ATTR bool     rtcGoodOffsetValid = false;
static RTC_DATA_ATTR uint32_t rtcCalFarCand = 0;
// 3.7.26: re-baseline accounting since the last remote summary (ev=tstep /
// ev=tstepx), and how many single ev=rebase records went into this window.
struct TouchStepAcc {
  uint16_t n[TSTEP_SRC_COUNT];        // re-learnt windows per source
  int32_t  sum[TSTEP_SRC_COUNT];      // sum of (new - old) baseline, counts
  uint16_t reasons[REB_REASON_COUNT]; // events per TouchRebaseReason
  int16_t  maxUp, maxDown;            // largest single learnt step up / down
  uint16_t notes;                     // state changes announced
  uint8_t  logged;                    // single ev=rebase records so far
};
static RTC_DATA_ATTR TouchStepAcc rtcStep;
static const uint8_t kRebaseLogMax = 6;   // single ev=rebase records per upload window (ring is 32)

// ── Calibration in use (FW 3.7.12; loaded from NVS every boot) ──────────────
// Until the first accepted calibration these are the 3.7.8 fixed ratios.
static TouchCal sCal = touchCalDefaults(TOUCH_PRESS_DROP_PCT, TOUCH_RELEASE_DROP_PCT, TOUCH_MIN_DROP_COUNTS);
static bool     sCalStored = false;
static uint32_t sCalSeq = 0;      // accepted calibrations so far (NVS)
static uint32_t sCalTs  = 0;      // time() of the stored one (epoch once SNTP ran, else s since power-on)

static const TouchCalParams kCalParams = {
  TOUCH_CAL_SAMPLES / 2, TOUCH_CAL_BASE_MIN, TOUCH_CAL_BASE_MAX,
  TOUCH_CAL_MAX_OUTLIER_PCT, TOUCH_CAL_MAX_NOISE_PCT, TOUCH_CAL_MAX_PRESS_PCT, TOUCH_CAL_MAX_DRIFT_PCT,
  TOUCH_CAL_K_NOISE, TOUCH_CAL_K_SLEEP_NOISE, TOUCH_CAL_PRESS_PCT,
  TOUCH_MIN_DROP_COUNTS, TOUCH_CAL_MAX_COUNTS,
};

// 3.7.25: owner's awake press drop (tenths of a % of the baseline, 0 =
// calibrated default; 3.7.24 kept a 1..9 level here). The source of truth
// on the device is /config/device.json on the SD card (main.cpp reads it at
// startup, after the card mounts); a touch wake runs touchSenseBegin() before
// the card is up, so the last applied value is also kept here through deep
// sleep (0xFFFF = not known since the last reset -> default until main.cpp sets it).
static RTC_DATA_ATTR uint16_t rtcDropX10 = 0xFFFF;
static uint16_t sDropX10 = kTouchDropDefaultX10;

static TouchLogicConfig cfgFromCal(const TouchCal &c) {
  static const TouchLogicConfig kTiming = {0, 0, 0,
                          TOUCH_PRESS_CONFIRM_POLLS, TOUCH_RELEASE_CONFIRM_POLLS, TOUCH_STUCK_MS,
                          0, TOUCH_SAMPLE_MS, TOUCH_SHALLOW_STUCK_MS, 0,
                          // 3.7.26: state-change re-learn + locked-in press reclassification
                          TOUCH_STEP_HOLDOFF_MS, TOUCH_STEP_LEARN_SAMPLES, TOUCH_STEP_PRESSED_FLAT_MS,
                          TOUCH_UNTOUCHED_FLAT_MS,
                          // 3.7.27: sharp edges only, rise release, edge guard, lock-in = far only
                          1, TOUCH_STEP_RISE_BAND_PCT, TOUCH_SEEDED_RISE_BAND_PCT, TOUCH_STEP_EDGE_GUARD_MS, 1,
                          // 3.7.28: boot phase until armed
                          TOUCH_BOOT_STEP_HOLDOFF_MS, TOUCH_BOOT_ARM_SAMPLES, TOUCH_BOOT_ARM_MAX_MS,
                          // 3.7.29: the confirmed wake press continues until a real release
                          TOUCH_WAKE_PRESS_CONTINUES};
  // The ONE awake config: every awake touch (lamp off or on, OLED on/off,
  // playing, menus) goes through sTracker with this. The deep-sleep wake
  // threshold (touchSenseArmSleepWake) and the wake confirmation never use it.
  // 3.7.27: owner drop not set -> TOUCH_AWAKE_DEFAULT_DROP_X10 (4.0 %), no
  // longer the calibration's 10 %.
  return touchAwakeConfig(c, kTiming, sDropX10, TOUCH_AWAKE_DEFAULT_DROP_X10);
}
// Press threshold of a given untouched level under the calibration in use.
static uint32_t pressThrOf(uint32_t base) { return touchThresholdBelow(base, sCal.pressPct, sCal.pressCounts); }

// NVS record. Bump CAL_VER if TouchCal changes shape (old blobs are then ignored).
struct CalBlob { uint16_t magic; uint8_t ver; uint8_t pad; TouchCal cal; uint32_t seq; uint32_t ts; };
static const uint16_t CAL_MAGIC = 0x7C41;
static const uint8_t  CAL_VER = 1;
static const char    *CAL_NS = "tlcal";

static void calLoad() {
  Preferences p;
  CalBlob b{};
  size_t n = 0;
  if (p.begin(CAL_NS, true)) { n = p.getBytes("cal", &b, sizeof(b)); p.end(); }
  if (n == sizeof(b) && b.magic == CAL_MAGIC && b.ver == CAL_VER && touchCalPlausible(b.cal, kCalParams)) {
    // 3.7.15: a calibration stored by 3.7.12-3.7.14 has a 3 % press floor;
    // raise it to TOUCH_CAL_PRESS_PCT (keeps the measured baseline/noise).
    sCal = touchCalUpgrade(b.cal, TOUCH_CAL_PRESS_PCT); sCalSeq = b.seq; sCalTs = b.ts; sCalStored = true;
  } else {
    // Nothing stored, an old/corrupt record, or values out of range: the
    // TOUCH_PRESS/RELEASE_DROP_PCT defaults until a calibration is accepted.
    sCal = touchCalDefaults(TOUCH_PRESS_DROP_PCT, TOUCH_RELEASE_DROP_PCT, TOUCH_MIN_DROP_COUNTS);
    sCalStored = false;
  }
}

static void calSave() {
  CalBlob b{CAL_MAGIC, CAL_VER, 0, sCal, sCalSeq, sCalTs};
  Preferences p;
  if (p.begin(CAL_NS, false)) { p.putBytes("cal", &b, sizeof(b)); p.end(); }
}

// ── This boot ───────────────────────────────────────────────────────────────
// Awake tracker; its thresholds come from the calibration in use (sCal).
static TouchTracker sTracker;
static bool     sTrackerLive  = false;  // touchSenseUpdate() has run under awake conditions
static uint32_t sFirstRaw     = 0;
static uint32_t sHwRaw = 0, sHwThr = 0, sHwActive = 0;
static uint32_t sWakeConfirmMs = 0;
static uint32_t sWakeTapMs = 0;      // 3.7.29: millis() of a tap wake's decision (0 = not a tap wake)
// 3.7.16: hold-to-sync counts only presses with a sharp edge (or the
// confirmed wake press) -- TouchTracker::pressSharp(). 3.7.14-3.7.15 used a
// 15 % depth gate (TouchDeepGate) that real light holds failed.
static uint32_t sUnsharpSince = 0;     // millis() a press without a sharp edge began (0 = none)
static bool     sUnsharpLogged = false;
static uint32_t sSyncHoldsIgnored = 0; // such presses held TOUCH_SYNC_HOLD_MS this boot (Serial)
// 3.7.28: boot phase / arming (ev=tarm)
static uint8_t  sBootCause = 0;        // ev=tarm sub2: 0 reset/power-on, 1 touch, 2 knob, 3 timer, 4 other
static uint8_t  sArmReason = 0;        // REB_ARMED / REB_ARM_TIMEOUT once armed (0 = not yet)
static uint32_t sArmedAtMs = 0;

// ── 3.7.26: firmware state changes + re-baseline events (docs/touch.md F1/F2) ──
static portMUX_TYPE      sStepMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool     sStepPending = false;
static volatile uint32_t sStepFirstMs = 0, sStepUntilMs = 0;
static volatile uint8_t  sStepSrc = 0xFF;
static const char *const kStepSrcName[TSTEP_SRC_COUNT] = {"audio_on", "audio_off", "oled_on", "oled_off",
                                                          "led", "wifi_on", "wifi_off", "rail_on",
                                                          "net", "sd"};   // 3.7.33
// 3.7.33: newest state change announced (any source), for SilentTouchGate's
// step guard, and per-source counts since the last ev=stouch.
static volatile uint32_t sLastStepMs = 0;
static RTC_DATA_ATTR uint16_t rtcNotesNet = 0, rtcNotesSd = 0;

void touchSenseNoteStateChange(TouchStateSrc src, uint32_t extraMs) {
  uint32_t now = millis();
  sLastStepMs = now ? now : 1;
  if (src == TSTEP_NET && rtcNotesNet < 0xFFFF) rtcNotesNet++;
  if (src == TSTEP_SD && rtcNotesSd < 0xFFFF) rtcNotesSd++;
  // 3.7.28: in the boot phase every change blanks at least the boot hold-off
  // (also when it is merged with an earlier pending one below).
  uint32_t hold = TOUCH_STEP_HOLDOFF_MS;
  if (!sTracker.armed() && hold < TOUCH_BOOT_STEP_HOLDOFF_MS) hold = TOUCH_BOOT_STEP_HOLDOFF_MS;
  uint32_t until = now + hold + extraMs;
  portENTER_CRITICAL_SAFE(&sStepMux);
  if (!sStepPending) { sStepPending = true; sStepFirstMs = now; sStepUntilMs = until; sStepSrc = (uint8_t)src; }
  else if ((int32_t)(until - sStepUntilMs) > 0) sStepUntilMs = until;
  if (rtcStep.notes < 0xFFFF) rtcStep.notes++;
  portEXIT_CRITICAL_SAFE(&sStepMux);
}

// Hands a pending state change to the tracker once the sample stream has
// reached it (samples older than the change are still judged normally).
static void applyPendingStep(uint32_t sampleMs) {
  if (!sStepPending) return;
  bool go = false; uint32_t until = 0, first = 0; uint8_t src = 0xFF;
  portENTER_CRITICAL_SAFE(&sStepMux);
  if (sStepPending && (int32_t)(sampleMs - sStepFirstMs) >= 0) {
    go = true; until = sStepUntilMs; first = sStepFirstMs; src = sStepSrc; sStepPending = false;
  }
  portEXIT_CRITICAL_SAFE(&sStepMux);
  if (go) sTracker.noteStateChange(until, src, first ? first : 1);   // 3.7.27: + when (edge guard)
}

static void clearPendingStep() {
  portENTER_CRITICAL_SAFE(&sStepMux);
  sStepPending = false;
  portEXIT_CRITICAL_SAFE(&sStepMux);
}

// Reasons rare enough to get their own ev=rebase record (the rest are only
// counted in ev=tstepx): every one of them means the baseline was wrong.
static bool rebaseWorthARecord(uint8_t r) {
  switch (r) {
    case REB_UNTOUCHED: case REB_STEP_FAR_ACCEPTED: case REB_STEP_FAR_REJECTED:
    case REB_NOW_FAR_ACCEPTED: case REB_NOW_FAR_REJECTED: case REB_WAKE_SEED_FALLBACK:
    case REB_CAL_TRACKER_WRONG: case REB_STUCK:
    case REB_ARM_RECLASSIFIED:   // 3.7.28
      return true;
  }
  return false;
}

static void handleRebaseEvent(const TouchRebaseEvent &e) {
  if (e.reason < REB_REASON_COUNT && rtcStep.reasons[e.reason] < 0xFFFF) rtcStep.reasons[e.reason]++;
  // 3.7.28: the boot phase ended: one ev=tarm per boot (+ Serial).
  if (e.reason == REB_ARMED || e.reason == REB_ARM_TIMEOUT) {
    sArmReason = e.reason;
    sArmedAtMs = millis();
    LOGF("[touch] ARMED (%s) %lu ms after app start, %lu ms after the request: base %lu -> %lu raw=%lu "
         "spread=%u windows=%u pre-arm presses=%u ref=%lu\n",
         e.reason == REB_ARMED ? "steady" : "timeout", (unsigned long)sArmedAtMs, (unsigned long)e.pressedMs,
         (unsigned long)e.oldBase, (unsigned long)e.newBase, (unsigned long)e.raw, e.spread,
         sTracker.armWindows(), sTracker.preArmPresses(), (unsigned long)e.ref);
    int32_t v[] = {(int32_t)sArmedAtMs, (int32_t)e.pressedMs, (int32_t)e.newBase, (int32_t)e.oldBase, (int32_t)e.raw,
                   e.spread, sTracker.armWindows(), sTracker.preArmPresses(), (int32_t)e.ref,
                   (int32_t)rtcStep.reasons[REB_ARM_RECLASSIFIED],
                   // 3.7.29: the continuing wake press so far (patched when it ends later)
                   sTracker.wakeEndReason(), (int32_t)sTracker.wakeEndMs(), sTracker.wakeMerged()};
    remoteLogAdd(RL_TARM, e.reason == REB_ARMED ? 0 : 1, sBootCause, v, sizeof(v) / sizeof(*v));
    return;
  }
  int32_t d = (int32_t)e.newBase - (int32_t)e.oldBase;
  if ((e.reason == REB_STEP_LEARNED || e.reason == REB_STEP_FAR_ACCEPTED) && e.src < TSTEP_SRC_COUNT) {
    if (rtcStep.n[e.src] < 0xFFFF) { rtcStep.n[e.src]++; rtcStep.sum[e.src] += d; }
    if (d > rtcStep.maxUp)   rtcStep.maxUp   = (int16_t)(d > 32767 ? 32767 : d);
    if (d < rtcStep.maxDown) rtcStep.maxDown = (int16_t)(d < -32768 ? -32768 : d);
  }
  LOGF("[touch] rebase %s (%s): base %lu -> %lu raw=%lu ref=%lu spread=%u pressed=%lu ms%s\n",
       touchRebaseReasonName(e.reason), e.src < TSTEP_SRC_COUNT ? kStepSrcName[e.src] : "-",
       (unsigned long)e.oldBase, (unsigned long)e.newBase, (unsigned long)e.raw, (unsigned long)e.ref,
       e.spread, (unsigned long)e.pressedMs, e.sharp ? " sharp" : "");
  if (rebaseWorthARecord(e.reason) && rtcStep.logged < kRebaseLogMax) {
    rtcStep.logged++;
    int32_t v[] = {(int32_t)e.oldBase, (int32_t)e.newBase, (int32_t)e.raw, (int32_t)e.ref, e.spread,
                   (int32_t)e.pressedMs, e.sharp ? 1 : 0, (int32_t)(millis() / 1000)};
    remoteLogAdd(RL_REBASE, e.reason, e.src, v, sizeof(v) / sizeof(*v));
  }
}

static void drainTrackerEvents() {
  TouchRebaseEvent e;
  while (sTracker.takeEvent(e)) handleRebaseEvent(e);
}

// ── 3.7.27: one compact remote-log entry per press attempt (ev=tpress) ──────
// What the light was showing (main.cpp, every handleTouch() pass).
static volatile uint8_t sUiOled = 0, sUiPlaying = 0;
static volatile int8_t  sUiLamp = -1;
void touchSenseSetUiState(bool oledOn, int8_t lampIdx, bool playing) {
  sUiOled = oledOn ? 1 : 0; sUiLamp = lampIdx; sUiPlaying = playing ? 1 : 0;
}
// Three attempts per record: st, base, min, thr each (see remote_log.cpp kTPress).
static RTC_DATA_ATTR uint16_t rtcAttLogged = 0, rtcAttDropped = 0;   // since the last summary
static int32_t sAttBuf[12];
static uint8_t sAttN = 0;

static void flushAttempts() {
  if (!sAttN) return;
  int32_t v[14] = {0};
  for (uint8_t i = 0; i < sAttN * 4; i++) v[i] = sAttBuf[i];
  v[12] = rtcAttDropped;
  v[13] = (int32_t)(millis() / 1000);
  remoteLogAdd(RL_TPRESS, sAttN, 0, v, 14);
  sAttN = 0;
}

static void logAttempt(const TouchAttempt &a) {
  static const char *const kRes[] = {"near_miss", "PRESS", "unsharp", "glitch", "blanked"};
  const uint32_t wakeAt = sWakeConfirmMs ? sWakeConfirmMs : sWakeTapMs;   // 3.7.29: tap wakes too
  const bool afterWake = wakeAt && a.t - wakeAt < 3000;
  LOGF("[touch] attempt %s: base=%lu min=%lu (drop %ld) thr=%lu edge=%lu dur=%lu ms | oled=%u lamp=%d playing=%u%s\n",
       a.result < 5 ? kRes[a.result] : "?", (unsigned long)a.base, (unsigned long)a.minRaw,
       (long)a.base - (long)a.minRaw, (unsigned long)a.thr, (unsigned long)a.edgeDrop, (unsigned long)a.durMs,
       sUiOled, sUiLamp, sUiPlaying, afterWake ? " after-wake" : "");
  if (rtcAttLogged >= TOUCH_ATTEMPT_LOG_MAX) { if (rtcAttDropped < 0xFFFF) rtcAttDropped++; return; }
  rtcAttLogged++;
  // st = result + 10 x OLED on + 100 x (lamp level + 1) + 1000 x playing + 10000 x within 3 s of a touch wake
  int32_t st = a.result + 10 * sUiOled + 100 * (sUiLamp + 1) + 1000 * sUiPlaying + (afterWake ? 10000 : 0);
  int32_t *p = &sAttBuf[sAttN * 4];
  p[0] = st; p[1] = (int32_t)a.base; p[2] = (int32_t)a.minRaw; p[3] = (int32_t)a.thr;
  if (++sAttN == 3) flushAttempts();
}

static void drainAttempts() {
  TouchAttempt a;
  while (sTracker.takeAttempt(a)) logAttempt(a);
}

static void noteRebase(uint8_t reason, uint32_t oldB, uint32_t newB, uint32_t raw, uint32_t spread) {
  TouchRebaseEvent e;
  e.reason = reason; e.src = 0xFF; e.oldBase = oldB; e.newBase = newB; e.raw = raw;
  e.ref = sTracker.reference(); e.spread = (uint16_t)(spread > 0xFFFF ? 0xFFFF : spread);
  handleRebaseEvent(e);
}

// Every sample goes through here (sampler drain, calibration, release wait).
static bool sWcWas = false;   // 3.7.29: the wake press was continuing before this sample
static bool trackerFeed(uint32_t raw, uint32_t now) {
  applyPendingStep(now);
  bool d = sTracker.update(raw, now);
  drainTrackerEvents();
  drainAttempts();   // 3.7.27
  if (sWcWas && !sTracker.wakeContinuing()) {
    static const char *const kWcEnd[] = {"-", "lifted (rise)", "untouched level after arming", "rebase"};
    const uint8_t r = sTracker.wakeEndReason();
    LOGF("[touch] wake press ended: %s at %lu ms, %u press edge(s) merged into it\n", r < 4 ? kWcEnd[r] : "?",
         (unsigned long)sTracker.wakeEndMs(), sTracker.wakeMerged());
    int32_t v[] = {r, (int32_t)sTracker.wakeEndMs(), sTracker.wakeMerged()};
    // Armed: this boot's ev=tarm is already in the ring -- patch it. Not yet:
    // the ev=tarm logged at arming carries these values itself.
    if (sTracker.armed()) remoteLogPatchLast(RL_TARM, 10, v, 3);
  }
  sWcWas = sTracker.wakeContinuing();
  return d;
}

// The last GOOD calibration is the tracker's sanity reference (F2).
static void refreshReference() { sTracker.setReference(sCalStored ? sCal.baseline : 0); }

static int8_t touchChannel() { return digitalPinToTouchChannel(TOUCH_PIN); }

static void touchNoopCallback() {}

void touchSenseCaptureHwSnapshot() {
  int8_t ch = touchChannel();
  if (ch < 0) return;
  touch_ll_read_chan_data((uint32_t)ch, TOUCH_LL_READ_RAW, &sHwRaw);
  sHwThr = touch_ll_get_chan_active_threshold((uint32_t)ch);
  touch_ll_get_active_channel_mask(&sHwActive);
}

TouchBegin touchSenseBegin(esp_sleep_wakeup_cause_t cause) {
  calLoad();                          // 3.7.12: thresholds from the stored calibration (or defaults)
  // 3.7.25: the press drop applied before this deep sleep (the SD copy is read
  // later in setup(); touchSenseSetPressDrop() then confirms/updates it).
  if (rtcDropX10 != 0xFFFF) sDropX10 = touchDropClampX10(rtcDropX10);
  sFirstRaw = touchRead(TOUCH_PIN);   // initialises the core's touch driver
  // 3.7.26 (F2 b): seed from the rail-off base measured before this sleep plus
  // a plausible awake offset, not blindly from the last awake baseline.
  TouchWakeSeed ws = touchWakeSeed(rtcSleepBase, rtcAwakeBase, rtcGoodOffset, rtcGoodOffsetValid,
                                   sCalStored ? sCal.baseline : 0, sCal.pressPct, sCal.pressCounts, sFirstRaw);
  uint32_t seed = ws.seed;
  TouchBegin result;

  if (cause == ESP_SLEEP_WAKEUP_TOUCHPAD) {
    // False-wake guard: a real press must show up as a drop below the
    // press threshold of the baseline measured right before this sleep
    // (same rail state as now: setup() hasn't driven the rail yet).
    bool confirmed = true;   // no stored baseline (shouldn't happen) -> old behaviour
    if (rtcSleepBase) {
      // 3.7.15: the line the sleeping hardware was armed with (rtcSleepThr,
      // RTC memory) instead of the awake press threshold of rtcSleepBase.
      uint32_t thr = (rtcSleepThr && rtcSleepThr < rtcSleepBase) ? rtcSleepThr : pressThrOf(rtcSleepBase);
      TouchWakeConfirm c;
      c.begin(thr, TOUCH_WAKE_CONFIRM_SAMPLES);
      confirmed = c.feed(sFirstRaw);
      uint32_t start = millis();
      // 3.7.29: stop waiting once the pad reads back near the untouched level
      // for 5 samples in a row (a short tap has lifted; waiting the full
      // 300 ms only delays the lamp of a tap wake).
      const uint32_t backLine = rtcSleepBase - (rtcSleepBase - thr) / 2;
      uint8_t backRun = sFirstRaw >= backLine ? 1 : 0;
      while (!confirmed && millis() - start < TOUCH_WAKE_CONFIRM_MS && backRun < 5) {
        delay(10);                       // the core's filter updates every 10 ms
        const uint32_t r = touchRead(TOUCH_PIN);
        confirmed = c.feed(r);
        backRun = r >= backLine ? (uint8_t)(backRun + 1) : 0;
      }
    }
    sWakeConfirmMs = confirmed ? millis() : 0;
    // 3.7.29: a short tap that already lifted is a TAP wake, not a false one.
    const TouchWakeClass wc = rtcSleepBase
        ? touchClassifyWake(confirmed, sFirstRaw, rtcSleepBase, rtcSleepThr, rtcArmSteady,
                            TOUCH_WAKE_TAP_MIN_PCT, TOUCH_WAKE_TAP_ABOVE_PCT)
        : TWAKE_CONFIRMED;
    sWakeTapMs = wc == TWAKE_TAP ? millis() : 0;
    rtcMarginPct = touchNextSleepMargin(rtcMarginPct, wc != TWAKE_FALSE, TOUCH_SLEEP_DROP_PCT,
                                        TOUCH_SLEEP_DROP_STEP_PCT, TOUCH_SLEEP_DROP_MAX_PCT);
    if (confirmed)            { rtcConfirmed++; rtcFalseRun = 0; result = TOUCH_BEGIN_WAKE_CONFIRMED; }
    else if (wc == TWAKE_TAP) { rtcTapWakes++;  rtcFalseRun = 0; result = TOUCH_BEGIN_WAKE_TAP; }
    else                      { rtcFalseWakes++; rtcFalseRun++;  result = TOUCH_BEGIN_FALSE_WAKE; }
    // A tap's finger is gone: seeded released (it steps the lamp in setup(),
    // and can't grow into a hold-to-sync).
    sTracker.begin(cfgFromCal(sCal), seed, confirmed, millis());
    // The confirmed wake press may grow into a hold-to-sync (3.7.13; timed
    // from its confirmation, TouchHoldTimer::wakePress). 3.7.16: it counts as
    // a sharp edge -- the sleeping hardware saw the drop below the armed
    // sleep line and the guard above confirmed it -- and keeps counting for
    // as long as the tracker holds it pressed (no extra depth gate).
    if (confirmed) sTracker.seedSharp(true);
    // Remote log: every touch wake, real or false. 3.7.29: sub 2 = tap; v[8]
    // (hw_raw up to 3.7.28, unusable -- docs/touch.md F10) = tap_total.
    int32_t v[] = {(int32_t)sFirstRaw, (int32_t)rtcSleepBase, (int32_t)rtcSleepThr, rtcMarginPct,
                   rtcFalseRun, (int32_t)(sWakeConfirmMs ? sWakeConfirmMs : sWakeTapMs), rtcFalseWakes, rtcConfirmed,
                   (int32_t)rtcTapWakes, (int32_t)sHwThr};
    remoteLogAdd(RL_WAKE, (uint8_t)wc, 0, v, sizeof(v) / sizeof(*v));
  } else {
    rtcFalseRun = 0;
    // Finger on the pad after a knob/timer wake? Compare with the pre-sleep
    // baseline (same rail state). After power-on there's no reference.
    bool held = rtcSleepBase && sFirstRaw < pressThrOf(rtcSleepBase);
    result = held ? TOUCH_BEGIN_HELD : TOUCH_BEGIN_IDLE;
    sTracker.begin(cfgFromCal(sCal), seed, held, millis());
  }
  // 3.7.28: every boot starts DISARMED (boot phase): see touchSenseArmNow() /
  // touchSenseArmRequest(). The confirmed wake press stays a hold-to-sync
  // candidate (seedSharp above).
  sTracker.bootBegin();
  sBootCause = cause == ESP_SLEEP_WAKEUP_UNDEFINED ? 0 : cause == ESP_SLEEP_WAKEUP_TOUCHPAD ? 1 :
               cause == ESP_SLEEP_WAKEUP_EXT1 ? 2 : cause == ESP_SLEEP_WAKEUP_TIMER ? 3 : 4;
  sArmReason = 0; sArmedAtMs = 0;
  refreshReference();
  if (ws.fallback && rtcAwakeBase) {
    LOGF("[touch] wake seed: stored awake base %lu is implausible vs calibration %lu -> rail-off base %lu %+ld = %lu\n",
         (unsigned long)rtcAwakeBase, (unsigned long)sCal.baseline, (unsigned long)rtcSleepBase,
         (long)ws.offset, (unsigned long)seed);
    noteRebase(REB_WAKE_SEED_FALLBACK, rtcAwakeBase, seed, sFirstRaw, rtcSleepBase);   // spread field = sleep_base
  }

  LOGF("[touch] boot: cause=%d first=%lu | last sleep: base=%lu thr=%lu armed=%d margin=%u%% | "
       "hw snapshot: raw=%lu thr=%lu active=0x%lx | wakes: confirmed=%u false=%u run=%u -> %s\n",
       (int)cause, (unsigned long)sFirstRaw, (unsigned long)rtcSleepBase,
       (unsigned long)rtcSleepThr, (int)rtcArmed, rtcMarginPct,
       (unsigned long)sHwRaw, (unsigned long)sHwThr, (unsigned long)sHwActive,
       rtcConfirmed, rtcFalseWakes, rtcFalseRun,
       result == TOUCH_BEGIN_WAKE_CONFIRMED ? "touch wake CONFIRMED" :
       result == TOUCH_BEGIN_WAKE_TAP       ? "touch wake = short TAP (finger already lifted)" :
       result == TOUCH_BEGIN_FALSE_WAKE     ? "touch wake NOT confirmed (false wake)" :
       result == TOUCH_BEGIN_HELD           ? "pad held" : "idle");
  if (sWakeConfirmMs) LOGF("[touch] press confirmed %lu ms after boot\n", (unsigned long)sWakeConfirmMs);
  return result;
}

// ── Touch sensitivity (3.7.25: physical press drop) ────────────────────────
uint16_t touchSensePressDropX10() { return sDropX10; }

// Thresholds a press drop gives at a given untouched level (the awake
// tracker's own math, on a scratch tracker).
static void sensThresholds(uint16_t x10, uint32_t base, uint32_t &press, uint32_t &release) {
  uint16_t keep = sDropX10;
  sDropX10 = x10;
  TouchTracker t;
  t.begin(cfgFromCal(sCal), base, false, 0);
  sDropX10 = keep;
  press = t.pressThreshold();
  release = t.releaseThreshold();
}

bool touchSenseSetPressDrop(uint16_t x10In, TouchSensSource src, bool logIt) {
  uint16_t x10 = touchDropClampX10(x10In);
  uint16_t prev = sDropX10;
  bool changed = x10 != prev;
  sDropX10 = x10;
  rtcDropX10 = x10;
  sTracker.setConfig(cfgFromCal(sCal));   // state + baseline kept; new lines from the next sample
  if (!logIt && !changed) return false;
  // Numbers at the calibrated untouched level (stable across wakes), plus
  // where the live tracker's line sits right now.
  uint32_t base = sCal.baseline ? sCal.baseline : sTracker.baseline();
  uint32_t defP = 0, defR = 0, p = 0, r = 0;
  sensThresholds(kTouchDropDefaultX10, base, defP, defR);
  sensThresholds(x10, base, p, r);
  static const char *const kSrc[] = {"default", "SD", "NVS", "sync", "SD (3.7.24 level)", "NVS (3.7.24 level)"};
  LOGF("[touch] press drop %u.%u%% (0 = default; was %u.%u%%, from %s): base=%lu press<%lu (drop %lu; default %lu) "
       "release>=%lu noiseFloor=%u | live base=%lu press<%lu\n",
       x10 / 10, x10 % 10, prev / 10, prev % 10, src < 6 ? kSrc[src] : "?",
       (unsigned long)base, (unsigned long)p, (unsigned long)(base > p ? base - p : 0),
       (unsigned long)(base > defP ? base - defP : 0), (unsigned long)r, sCal.pressCounts,
       (unsigned long)sTracker.baseline(), (unsigned long)sTracker.pressThreshold());
  int32_t v[] = {x10, prev, (int32_t)base, (int32_t)(base > defP ? base - defP : 0), (int32_t)(base > p ? base - p : 0),
                 (int32_t)p, (int32_t)r, sCal.pressCounts, (int32_t)sTracker.baseline(),
                 (int32_t)sTracker.pressThreshold()};
  remoteLogAdd(RL_TSENS, (uint8_t)src, changed ? 1 : 0, v, sizeof(v) / sizeof(*v));
  return changed;
}


// ── Background sampler (3.7.15) ─────────────────────────────────────────────
// esp_timer (ESP_TIMER_TASK dispatch, i.e. task context) -> touchRead() every
// TOUCH_SAMPLE_MS -> ring -> touchSenseUpdate() feeds the tracker in order.
// touchRead() only reads the driver's smoothed value (the core's own
// esp_timer filter updates it every 10 ms), so calling it from the timer
// task while loop() also reads it (calibration, wait-release) is fine; the
// sampler is stopped before anything reconfigures the channel (sleep arming).
struct TouchSample { uint32_t t; uint16_t raw; };
static TouchSample  sRing[TOUCH_SAMPLE_RING];
static uint16_t     sRingHead = 0, sRingTail = 0;      // guarded by sRingMux
static uint16_t     sRingOverflows = 0;
static uint32_t     sRingSamples = 0;
static portMUX_TYPE sRingMux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t sSampler = nullptr;
static volatile bool sSamplerOn = false;
static uint32_t     sLastFedMs = 0;     // time of the newest sample the tracker has seen
static uint32_t     sLastDrainMs = 0;   // previous touchSenseUpdate() drain (gap stats)


static void samplerCb(void *) {
  uint32_t raw = touchRead(TOUCH_PIN);
  if (raw == 0) return;              // read failed (channel busy / not set up): no sample
  uint32_t t = millis();
  if (raw > 0xFFFF) raw = 0xFFFF;
  portENTER_CRITICAL(&sRingMux);
  uint16_t next = (uint16_t)((sRingHead + 1) % TOUCH_SAMPLE_RING);
  if (next == sRingTail) {           // full: drop the oldest
    sRingTail = (uint16_t)((sRingTail + 1) % TOUCH_SAMPLE_RING);
    if (sRingOverflows < 0xFFFF) sRingOverflows++;
  }
  sRing[sRingHead].t = t;
  sRing[sRingHead].raw = (uint16_t)raw;
  sRingHead = next;
  sRingSamples++;
  portEXIT_CRITICAL(&sRingMux);
}

// After a deliberate blocking stretch that fed the tracker directly (the
// calibration at the end of every sync): drop what the ring collected
// meanwhile and restart the gap/overflow bookkeeping, so the sync itself
// doesn't show up as a "loop() blocked" gap in ev=touchx.
static void samplerResync() {
  portENTER_CRITICAL(&sRingMux);
  sRingTail = sRingHead;
  sRingOverflows = 0;
  portEXIT_CRITICAL(&sRingMux);
  sLastDrainMs = millis();
}

void touchSenseStartSampler() {
  if (sSamplerOn) return;
  if (!sSampler) {
    esp_timer_create_args_t a = {};
    a.callback = samplerCb;
    a.dispatch_method = ESP_TIMER_TASK;
    a.name = "touch";
    a.skip_unhandled_events = true;
    if (esp_timer_create(&a, &sSampler) != ESP_OK) { sSampler = nullptr; LOGLN("[touch] sampler create failed -- polling"); return; }
  }
  portENTER_CRITICAL(&sRingMux);
  sRingHead = sRingTail = 0;
  portEXIT_CRITICAL(&sRingMux);
  sLastDrainMs = millis();
  if (esp_timer_start_periodic(sSampler, TOUCH_SAMPLE_MS * 1000ULL) == ESP_OK) sSamplerOn = true;
  else LOGLN("[touch] sampler start failed -- polling");
}

static bool drainRing(TouchEdges &e, bool countGap);

void touchSenseStopSampler() {
  if (!sSamplerOn) return;
  esp_timer_stop(sSampler);
  delay(2);                    // let a callback already running finish its touchRead()
  TouchEdges ignored;
  drainRing(ignored, false);   // the tracker sees everything sampled up to now
  sSamplerOn = false;
}

void touchSenseRebaseNow() {
  // 3.7.26 (F2 d): 8 readings (was 4), checked against the last good
  // calibration; a far value needs a steady longer look (touchRebaseCheck()).
  auto window = [](int n, uint32_t &mean, uint32_t &spread) {
    uint32_t sum = 0, mn = UINT32_MAX, mx = 0;
    for (int i = 0; i < n; i++) {
      uint32_t v = touchRead(TOUCH_PIN);
      sum += v; if (v < mn) mn = v; if (v > mx) mx = v;
      if (i + 1 < n) delay(10);
    }
    mean = sum / (uint32_t)n; spread = mx - mn;
  };
  uint32_t mean = 0, spread = 0, mean2 = 0, spread2 = UINT32_MAX;
  window(8, mean, spread);
  const uint32_t good = sCalStored ? sCal.baseline : 0;
  uint8_t reason = REB_NOW;
  uint32_t b = touchRebaseCheck(mean, spread, 0, UINT32_MAX, good, sCal.pressPct, sCal.pressCounts, &reason);
  if (!b) {
    window(16, mean2, spread2);
    b = touchRebaseCheck(mean, spread, mean2, spread2, good, sCal.pressPct, sCal.pressCounts, &reason);
  }
  uint32_t old = sTracker.baseline();
  clearPendingStep();          // this IS the measurement in the new state
  sTracker.rebase(b);
  sLastFedMs = millis();
  if (reason != REB_NOW) noteRebase(reason, old, b, spread2 != UINT32_MAX ? mean2 : mean,
                                    spread2 != UINT32_MAX ? spread2 : spread);
  else if (rtcStep.reasons[REB_NOW] < 0xFFFF) rtcStep.reasons[REB_NOW]++;
  touchSenseLog("rebase");
}

// ── 3.7.28: end of the boot phase ──────────────────────────────────────────
void touchSenseArmRequest() {
  const uint32_t now = millis();
  sTracker.armRequest(now + TOUCH_BOOT_ARM_SETTLE_MS, now);
}

bool touchSenseArmed() { return sTracker.armed(); }

void touchSenseArmNow() {
  if (sTracker.armed()) return;
  const uint32_t t0 = millis();
  // Same start as the 3.7.26 end-of-setup rebase: nothing touched the pad in
  // setup() on this path (the tracker wasn't fed), so start released.
  if (sTracker.down()) sTracker.rebase(sTracker.baseline());
  sTracker.armRequest(t0 + TOUCH_BOOT_ARM_SETTLE_MS, t0);
  // Pending state changes are applied by trackerFeed() in sample order (they
  // extend the settle); the tracker's own deadline (TOUCH_BOOT_ARM_MAX_MS)
  // ends the loop at the latest -- the extra margin is only a guard.
  while (!sTracker.armed() && millis() - t0 < TOUCH_BOOT_ARM_MAX_MS + 200) {
    delay(TOUCH_SAMPLE_MS);
    trackerFeed(touchRead(TOUCH_PIN), millis());
  }
  sLastFedMs = millis();
  // No steady window in time (the tracker armed on its deadline): the 3.7.26
  // calibration-checked rebase instead of whatever the boot left.
  if (sArmReason == REB_ARM_TIMEOUT) touchSenseRebaseNow();
  touchSenseLog("armed");
}

// 3.7.33: ev=tawake -- what the pad and the tracker did during this wake
// (11-10 22:58: the light stayed awake 29 min after a phantom with no touch
// attempt logged at all; this says whether the reading moved).
struct AwakeEnvelope { uint32_t samples = 0, rawMin = 0, rawMax = 0, baseMin = 0, baseMax = 0, blankedMs = 0, downMs = 0; };
static AwakeEnvelope sAw;
void touchSenseLogAwakeEnvelope() {
  if (!sAw.samples) return;
  const TouchTrackerStats &st = sTracker.stats();
  int32_t v[] = {(int32_t)sAw.samples, (int32_t)sAw.rawMin, (int32_t)sAw.rawMax, (int32_t)sAw.baseMin,
                 (int32_t)sAw.baseMax, (int32_t)sAw.blankedMs, (int32_t)sAw.downMs, st.presses, st.nearMisses,
                 (int32_t)(millis() / 1000), sTracker.armed() ? 1 : 0, sTracker.down() ? 1 : 0,
                 (int32_t)sTracker.baseline(), (int32_t)sTracker.lastRaw()};
  remoteLogAdd(RL_TAWAKE, 0, 0, v, sizeof(v) / sizeof(*v));
  LOGF("[touch] this wake: %lu samples, raw %lu..%lu, base %lu..%lu, blind %lu ms, pressed %lu ms\n",
       (unsigned long)sAw.samples, (unsigned long)sAw.rawMin, (unsigned long)sAw.rawMax, (unsigned long)sAw.baseMin,
       (unsigned long)sAw.baseMax, (unsigned long)sAw.blankedMs, (unsigned long)sAw.downMs);
}
// 3.7.33: the silent-sync touch gate (set by main.cpp around a background
// sync and its quiet confirmation; fed under the same lock as the tracker).
static SilentTouchGate *sGate = nullptr;
static uint8_t sGateQualified = 0;   // presses it qualified since the last touchSenseTakeQualified()
void touchSenseSetSilentGate(SilentTouchGate *g) { sGate = g; sGateQualified = 0; }
uint8_t touchSenseTakeQualified() { uint8_t n = sGateQualified; sGateQualified = 0; return n; }
uint32_t touchSenseLastStepMs() { return sLastStepMs; }
void touchSenseNoteCounts(uint16_t &net, uint16_t &sd, bool reset) {
  net = rtcNotesNet; sd = rtcNotesSd;
  if (reset) { rtcNotesNet = 0; rtcNotesSd = 0; }
}

// One sample into the tracker, with edge logging/counting.
static bool feedSample(uint32_t raw, uint32_t now, TouchEdges &e) {
  static uint32_t lastLogMs = 0;
  bool was = sTracker.down();
  bool down = trackerFeed(raw, now);
  sLastFedMs = now;
  sTrackerLive = true;
  bool sharp = sTracker.pressSharp();
  // 3.7.33: this wake's pad/tracker envelope for ev=tawake (sleep entry):
  // did a touch move the reading at all, and how long was the tracker blind
  // (state-change window) or holding a press.
  {
    static uint32_t prevT = 0;
    if (!sAw.samples) { sAw.rawMin = sAw.rawMax = raw; sAw.baseMin = sAw.baseMax = sTracker.baseline(); prevT = now; }
    if (raw < sAw.rawMin) sAw.rawMin = raw;
    if (raw > sAw.rawMax) sAw.rawMax = raw;
    const uint32_t b = sTracker.baseline();
    if (b < sAw.baseMin) sAw.baseMin = b;
    if (b > sAw.baseMax) sAw.baseMax = b;
    const uint32_t dt = (now - prevT) < 1000 ? now - prevT : 0;
    if (sTracker.learning()) sAw.blankedMs += dt;
    if (down) sAw.downMs += dt;
    prevT = now;
    sAw.samples++;
  }
  if (sGate) {
    SilentTouchSample s;
    s.t = now; s.raw = raw; s.armed = sTracker.armed(); s.down = down;
    s.eligible = sTracker.holdEligible(); s.blanked = sTracker.learning();
    s.base = down ? sTracker.prePress() : sTracker.baseline();
    if (down && !s.base) s.base = sTracker.baseline();
    s.lastStepMs = sLastStepMs;
    if (sGate->feed(s)) {
      if (sGateQualified < 255) sGateQualified++;
      LOGF("[touch] silent-sync gate: press QUALIFIED (base=%lu min-depth=%lu)\n", (unsigned long)s.base,
           (unsigned long)sGate->lastQualDepth());
    }
  }

  if (down && !was) {
    if (!e.firstPressMs) e.firstPressMs = now ? now : 1;
    if (e.presses < 255) e.presses++;
  }
  if (!down && was && e.releases < 255) e.releases++;
  if (sTracker.stuckRebased()) touchSenseLog("stuck press -> re-baselined");
  else if (down != was) {
    if (down) LOGF("[touch] press (%s edge: pre=%lu drop=%lu)\n", sharp ? "sharp" : "NO sharp",
                   (unsigned long)sTracker.prePress(), (unsigned long)sTracker.edgeDrop());
    touchSenseLog(down ? "press" : "release");
  }
  if (now - lastLogMs >= TOUCH_LOG_PERIOD_MS) { lastLogMs = now; touchSenseLog("status"); }

  // A press without a sharp edge as long as a whole sync hold: log it once
  // (it can't sync -- a drift, or a finger found on the pad). 3.7.28: also a
  // sharp press whose edge came in the boot phase (before arming).
  const bool eligible = sTracker.holdEligible();
  if (down && !eligible) {
    if (!sUnsharpSince) { sUnsharpSince = now ? now : 1; sUnsharpLogged = false; }
    if (!sUnsharpLogged && now - sUnsharpSince >= TOUCH_SYNC_HOLD_MS) {
      sUnsharpLogged = true;
      sSyncHoldsIgnored++;
      LOGF("[touch] press %s held %lu ms -- NOT a sync request (raw=%lu base=%lu edge drop=%lu), ignored #%lu\n",
           sharp ? "from before arming" : "without a sharp edge",
           (unsigned long)(now - sUnsharpSince), (unsigned long)sTracker.lastRaw(),
           (unsigned long)sTracker.baseline(), (unsigned long)sTracker.edgeDrop(),
           (unsigned long)sSyncHoldsIgnored);
      touchSenseLogHold(sharp ? 2 : 0, now - sUnsharpSince);
    }
  } else {
    sUnsharpSince = 0;
  }
  return down;
}

// Feeds every buffered sample to the tracker in order; returns the state
// after the last one.
static bool drainRing(TouchEdges &e, bool countGap) {
  bool down = sTracker.down();
  static TouchSample buf[TOUCH_SAMPLE_RING];   // 1 KB; loop task only -- kept off its stack (3.7.16)
  uint16_t n = 0, ov = 0;
  uint32_t taken = 0;
  portENTER_CRITICAL(&sRingMux);
  while (sRingTail != sRingHead && n < TOUCH_SAMPLE_RING) {
    buf[n++] = sRing[sRingTail];
    sRingTail = (uint16_t)((sRingTail + 1) % TOUCH_SAMPLE_RING);
  }
  ov = sRingOverflows; sRingOverflows = 0;
  taken = sRingSamples; sRingSamples = 0;
  portEXIT_CRITICAL(&sRingMux);
  e.continuous = (ov == 0);
  rtcAccSamples += taken;
  if (ov) rtcAccOverflows = (uint16_t)(rtcAccOverflows + ov < 0xFFFF ? rtcAccOverflows + ov : 0xFFFF);
  uint32_t now = millis();
  uint32_t gap = now - sLastDrainMs;
  sLastDrainMs = now;
  if (countGap) {
    if (gap > rtcAccGapMax) rtcAccGapMax = gap > 0xFFFF ? 0xFFFF : (uint16_t)gap;
    if (gap > 100 && rtcAccGaps100 < 0xFFFF) rtcAccGaps100++;
  }
  for (uint16_t i = 0; i < n; i++) {
    // Skip samples the tracker already saw directly (calibration and the
    // release wait feed it themselves while the sampler keeps running).
    if ((int32_t)(buf[i].t - sLastFedMs) < 0) continue;
    down = feedSample(buf[i].raw, buf[i].t, e);
  }
  return down;
}

bool touchSenseUpdate(TouchEdges *edges) {
  TouchEdges e;
  bool down = sSamplerOn ? drainRing(e, true) : feedSample(touchRead(TOUCH_PIN), millis(), e);
  if (edges) *edges = e;
  return down;
}

bool touchSenseHoldEligible() { return sTracker.holdEligible(); }   // 3.7.28: + edge after arming

void touchSenseLogHold(uint8_t result, uint32_t heldMs) {
  uint32_t b = sTracker.baseline(), raw = sTracker.lastRaw();
  int32_t v[] = {(int32_t)raw, (int32_t)b, (int32_t)(b > raw ? b - raw : 0),
                 (int32_t)sTracker.edgeDrop(), (int32_t)sTracker.pressThreshold(), (int32_t)heldMs,
                 (int32_t)(millis() / 1000)};
  remoteLogAdd(RL_HOLD, result, 0, v, sizeof(v) / sizeof(*v));
}

void touchSenseNoteLampStep(uint32_t edgeMs, uint32_t nowMs, bool firstAfterWake, bool inSetup) {
  uint32_t lat = (edgeMs && nowMs >= edgeMs) ? nowMs - edgeMs : 0;
  if (firstAfterWake) {
    rtcLatWake.add(lat);
    if (inSetup && rtcLatWakeInSetup < 0xFFFF) rtcLatWakeInSetup++;
  } else {
    rtcLatTap.add(lat);
  }
}

void touchSenseNoteWakeOldWait(uint32_t oldWaitMs) { rtcLatOldWait.add(oldWaitMs); }

static void logSleepEvent(uint8_t code, uint32_t base, uint32_t thr, uint32_t hwThr, uint32_t spread);

bool touchSenseWaitRelease(uint32_t timeoutMs) {
  // Only meaningful when the awake tracker has been running (loop()) under
  // the current conditions. Paths that sleep straight from setup() (false
  // wake, timer poll, low battery) have no such reference with the rail in
  // its current state; touchSenseArmSleepWake() checks those against the
  // previous pre-sleep baseline instead, after the rail is released.
  if (!sTrackerLive) return true;
  // 3.7.17: a "press" whose reading sits steadily at or above the press line
  // of the CALIBRATED untouched level (same rail-on state) is not a finger:
  // it is the tracker holding a press against a baseline frozen above
  // today's level. Seen once, right after the 3.7.16 OTA: the confirmed
  // wake press was seeded against the previous sleep's awake baseline
  // (1286) while the pad read 1126 (= the calibration) -- it could never
  // release, the 10 s wait ran out and the device slept WITHOUT touch wake
  // (ev=sleep pad_held_no_touch_wake), so touch did nothing until a knob
  // wake. Now such a press is re-baselined and touch wake is armed.
  TouchUntouchedRun untouched;
  untouched.begin(sCal.baseline ? pressThrOf(sCal.baseline) : 0, TOUCH_RELEASE_UNTOUCHED_SAMPLES);
  uint32_t start = millis();
  for (;;) {
    uint32_t now = millis();
    uint32_t raw = touchRead(TOUCH_PIN);
    bool down = trackerFeed(raw, now);
    sLastFedMs = now;
    if (!down) break;
    if (untouched.feed(raw)) {
      uint32_t staleBase = sTracker.baseline();
      // 3.7.29: the continuing wake press of a short tap (its lift was never
      // sampled) that sleeps before touch armed: just the end of that press.
      const bool wakePress = sTracker.wakeContinuing();
      sTracker.rebase(raw);
      if (wakePress) { LOGLN("[touch] pre-sleep: wake press ended (pad at the untouched level)"); break; }
      LOGF("[touch] pre-sleep: tracker held a press against base=%lu but the pad reads %lu, at/above the "
           "calibrated press line %lu -- untouched, re-baselined (touch wake stays armed)\n",
           (unsigned long)staleBase, (unsigned long)raw, (unsigned long)pressThrOf(sCal.baseline));
      logSleepEvent(5, staleBase, pressThrOf(sCal.baseline), 0, raw);
      if (rtcStep.reasons[REB_PRESLEEP_STALE] < 0xFFFF) rtcStep.reasons[REB_PRESLEEP_STALE]++;   // (own ev=sleep record)
      break;
    }
    if (millis() - start >= timeoutMs) return false;
    delay(TOUCH_SAMPLE_MS);
  }
  return true;
}

// Mean / min / max of TOUCH_ARM_SAMPLES readings 10 ms apart.
static void sampleBaseline(uint32_t &mean, uint32_t &mn, uint32_t &mx) {
  uint32_t sum = 0; mn = UINT32_MAX; mx = 0;
  for (int i = 0; i < TOUCH_ARM_SAMPLES; i++) {
    uint32_t v = touchRead(TOUCH_PIN);
    sum += v; if (v < mn) mn = v; if (v > mx) mx = v;
    delay(10);
  }
  mean = sum / TOUCH_ARM_SAMPLES;
}

// Moves the awake tracker's counters into the RTC accumulator (they would
// be lost at the next sleep/reboot otherwise).
static void foldStats() {
  const TouchTrackerStats &s = sTracker.stats();
  rtcAcc.presses += s.presses; rtcAcc.releases += s.releases;
  rtcAcc.glitches += s.glitches; rtcAcc.nearMisses += s.nearMisses; rtcAcc.stuck += s.stuck;
  rtcAcc.depthSum += s.depthSum;
  if (s.depthMin && (rtcAcc.depthMin == 0 || s.depthMin < rtcAcc.depthMin)) rtcAcc.depthMin = s.depthMin;
  if (s.depthMax > rtcAcc.depthMax) rtcAcc.depthMax = s.depthMax;
  // 3.7.15
  if (s.nearMissDepthMin && (rtcAcc.nearMissDepthMin == 0 || s.nearMissDepthMin < rtcAcc.nearMissDepthMin))
    rtcAcc.nearMissDepthMin = s.nearMissDepthMin;
  if (s.nearMissDepthMax > rtcAcc.nearMissDepthMax) rtcAcc.nearMissDepthMax = s.nearMissDepthMax;
  rtcAcc.shallowRebases += s.shallowRebases;
  rtcAcc.stepReleases += s.stepReleases;   // 3.7.26
  rtcAcc.reclassified += s.reclassified;
  rtcAcc.unsharp += s.unsharp; rtcAcc.riseReleases += s.riseReleases; rtcAcc.deferredSteps += s.deferredSteps;   // 3.7.27
  sTracker.clearStats();
}

static void logSleepEvent(uint8_t code, uint32_t base, uint32_t thr, uint32_t hwThr, uint32_t spread) {
  int32_t v[] = {(int32_t)base, (int32_t)thr, (int32_t)hwThr, (int32_t)spread};
  remoteLogAdd(RL_SLEEP, code, 0, v, sizeof(v) / sizeof(*v));
}

void touchSenseLogPadHeldAtSleep() {
  foldStats();   // touchSenseArmSleepWake() (which folds them) is skipped on this path
  drainAttempts(); flushAttempts();   // 3.7.27
  logSleepEvent(1, sTracker.baseline(), 0, 0, sTracker.lastRaw());
}

// 3.7.33: what the last sleep entry armed (ev=sarm, main.cpp logs it with
// the path and the rail/Wi-Fi state).
static TouchSleepArmInfo sLastArm;
TouchSleepArmInfo touchSenseLastSleepArm() { return sLastArm; }
static bool sKeepAwakeBase = false;
void touchSenseKeepAwakeBase(bool keep) { sKeepAwakeBase = keep; }

bool touchSenseArmSleepWake(bool enableWake, bool padHeld) {
  const uint32_t t0 = millis();
  sLastArm = TouchSleepArmInfo();
  sLastArm.padHeld = padHeld;
  sLastArm.prevBase = rtcSleepBase;
  // 3.7.33: a background sync's tracker ran in the sync's state (Wi-Fi, no
  // OLED/audio), not the run state: it doesn't replace the stored awake base.
  if (sTrackerLive && !sKeepAwakeBase) rtcAwakeBase = sTracker.baseline();
  sLastArm.awakeBase = rtcAwakeBase;
  foldStats();
  drainAttempts();    // 3.7.27: the attempt buffer is RAM -- into the RTC ring before sleeping
  flushAttempts();

  if (enableWake && rtcFalseRun >= TOUCH_FALSE_WAKE_DISARM_AFTER) {
    LOGF("[touch] %u false touch wakes in a row -- sleeping WITHOUT touch wake this time "
         "(knob / timer wake re-arms it)\n", rtcFalseRun);
    rtcArmed = false;
    logSleepEvent(2, rtcSleepBase, rtcSleepThr, 0, rtcFalseRun);
    sLastArm.result = 2;
    return false;
  }

  // Fresh untouched baseline, after the caller has put WiFi/OLED/audio and
  // the rail pin in their sleep state. 3.7.33: the same check for every
  // path into sleep (touchSleepArmCheck(), touch_logic.h): steady, and -- if
  // no awake tracker ran, or the release wait ran out with it still holding
  // a press (padHeld) -- not below the previous sleep's press line.
  delay(TOUCH_ARM_SETTLE_MS);
  uint32_t mean = 0, mn = 0, mx = 0;
  TouchSleepArmCheck chk;
  uint32_t start = millis();
  uint8_t tries = 0;
  for (;;) {
    sampleBaseline(mean, mn, mx);
    if (tries < 255) tries++;
    chk = touchSleepArmCheck(mean, mn, mx, sCal.ptp, sTrackerLive, padHeld, rtcSleepBase, sCal.pressPct,
                             sCal.pressCounts, TOUCH_ARM_MAX_SPREAD_PCT);
    if (chk.accept || millis() - start >= TOUCH_ARM_RELEASE_WAIT_MS) break;
    delay(100);
  }
  const bool steady = chk.steady, looksTouched = chk.looksTouched;
  // Timed out still unsteady / "touched": most likely the untouched level
  // itself moved since the last sleep (hours ago); use the new reading.
  // 3.7.12: the drop is at least the calibrated sleep noise floor
  // (TOUCH_CAL_K_SLEEP_NOISE x noise), on top of the adaptive margin %.
  uint32_t thr = touchSleepWakeLine(mean, rtcMarginPct, sCal.sleepCounts);
  rtcSleepBase = mean;
  rtcSleepThr  = thr;
  // 3.7.26 (F2 b): remember the awake-minus-rail-off offset while the awake
  // baseline agrees with the last good calibration; a later wake whose stored
  // awake baseline doesn't is seeded from rail-off + this offset instead.
  {
    TouchWakeSeed chk = touchWakeSeed(mean, rtcAwakeBase, 0, false, sCalStored ? sCal.baseline : 0,
                                      sCal.pressPct, sCal.pressCounts, mean);
    if (chk.awakeOk && !chk.fallback) { rtcGoodOffset = chk.offset; rtcGoodOffsetValid = true; }
  }
  if (!steady || looksTouched) logSleepEvent(4, mean, thr, 0, mx - mn);
  rtcArmSteady = steady && !looksTouched;   // 3.7.29: a tap wake needs a trustworthy reference

  uint32_t hwThr = 0;
  if (enableWake) {
    // touchAttachInterrupt() is the core's only public call that writes the
    // channel's hardware threshold on ESP32 (touch_sensor_reconfig_channel);
    // the deep-sleep FSM wakes when a measurement drops below it. The
    // callback is a no-op -- nothing uses touch interrupts while awake.
    touchAttachInterrupt(TOUCH_PIN, touchNoopCallback, thr);
    // Enables touch as a deep-sleep wake source. Its threshold argument is
    // ignored on ESP32 (see top of file) -- passed anyway for readability.
    touchSleepWakeUpEnable(TOUCH_PIN, thr);
    int8_t ch = touchChannel();
    if (ch >= 0) hwThr = touch_ll_get_chan_active_threshold((uint32_t)ch);
  }
  rtcArmed = enableWake && hwThr == thr;
  if (enableWake && !rtcArmed) logSleepEvent(3, mean, thr, hwThr, mx - mn);
  sLastArm.base = mean; sLastArm.thr = thr; sLastArm.hwThr = hwThr; sLastArm.spread = mx - mn;
  sLastArm.margin = rtcMarginPct; sLastArm.steady = steady; sLastArm.looksTouched = looksTouched;
  sLastArm.tries = tries; sLastArm.ms = millis() - t0;
  sLastArm.result = !enableWake ? 3 : rtcArmed ? 1 : 0;

  LOGF("[touch] pre-sleep: base=%lu (min=%lu max=%lu%s%s) awakeBase=%lu margin=%u%% sleepFloor=%u thr=%lu "
       "hwThr=%lu -> %s\n",
       (unsigned long)mean, (unsigned long)mn, (unsigned long)mx,
       !steady ? " UNSTEADY" : looksTouched ? " LOW-vs-last-sleep" : "", padHeld ? " pad-held" : "",
       (unsigned long)rtcAwakeBase, rtcMarginPct, sCal.sleepCounts, (unsigned long)thr, (unsigned long)hwThr,
       !enableWake ? "measured only (touch wake not used in this build)" :
       rtcArmed    ? "touch wake armed" : "ARM FAILED (hw threshold readback mismatch)");
  return rtcArmed;
}

TouchSenseStats touchSenseStats() {
  TouchSenseStats s;
  s.raw = sTracker.lastRaw();
  s.baseline = sTracker.baseline();
  s.pressThr = sTracker.pressThreshold();
  s.releaseThr = sTracker.releaseThreshold();
  s.firstRaw = sFirstRaw;
  s.hwSnapRaw = sHwRaw; s.hwSnapThr = sHwThr; s.hwSnapActive = sHwActive;
  s.sleepBase = rtcSleepBase; s.sleepThr = rtcSleepThr; s.awakeBase = rtcAwakeBase;
  s.marginPct = rtcMarginPct;
  s.lastArmed = rtcArmed;
  s.falseWakes = rtcFalseWakes; s.confirmedWakes = rtcConfirmed; s.falseWakeRun = rtcFalseRun;
  s.wakeConfirmMs = sWakeConfirmMs;
  s.calBase = sCal.baseline; s.calSeq = sCalSeq;
  s.calNoiseX10 = sCal.noiseX10; s.calPressCounts = sCal.pressCounts; s.calSleepCounts = sCal.sleepCounts;
  s.calPressPct = sCal.pressPct;
  s.pressDropX10 = sDropX10;
  return s;
}

void touchSenseLog(const char *tag) {
  LOGF("[touch] %s: raw=%lu base=%lu press<%lu release>=%lu down=%d\n", tag,
       (unsigned long)sTracker.lastRaw(), (unsigned long)sTracker.baseline(),
       (unsigned long)sTracker.pressThreshold(), (unsigned long)sTracker.releaseThreshold(),
       (int)sTracker.down());
}

String touchSenseStatsJson() {
  TouchSenseStats s = touchSenseStats();
  char buf[512];
  snprintf(buf, sizeof(buf),
           "{\"raw\":%lu,\"baseline\":%lu,\"pressThr\":%lu,\"releaseThr\":%lu,\"firstRaw\":%lu,"
           "\"hwSnapRaw\":%lu,\"hwSnapThr\":%lu,\"hwSnapActive\":%lu,"
           "\"sleepBase\":%lu,\"sleepThr\":%lu,\"awakeBase\":%lu,\"marginPct\":%u,\"lastArmed\":%d,"
           "\"falseWakes\":%u,\"confirmedWakes\":%u,\"falseWakeRun\":%u,\"wakeConfirmMs\":%lu,"
           "\"calBase\":%lu,\"calSeq\":%lu,\"calNoiseX10\":%u,\"calPressPct\":%u,\"calPressCounts\":%u,"
           "\"calSleepCounts\":%u,\"dropX10\":%u}",
           (unsigned long)s.raw, (unsigned long)s.baseline, (unsigned long)s.pressThr,
           (unsigned long)s.releaseThr, (unsigned long)s.firstRaw,
           (unsigned long)s.hwSnapRaw, (unsigned long)s.hwSnapThr, (unsigned long)s.hwSnapActive,
           (unsigned long)s.sleepBase, (unsigned long)s.sleepThr, (unsigned long)s.awakeBase,
           s.marginPct, (int)s.lastArmed, s.falseWakes, s.confirmedWakes, s.falseWakeRun,
           (unsigned long)s.wakeConfirmMs,
           (unsigned long)s.calBase, (unsigned long)s.calSeq, s.calNoiseX10, s.calPressPct,
           s.calPressCounts, s.calSleepCounts, s.pressDropX10);
  return String(buf);
}

// ── Dynamic calibration (FW 3.7.12) ─────────────────────────────────────────
// Runs at the end of every pollAndSync() (02:00 daily timer sync since
// 3.7.18 -- hourly before --, hold-to-sync, cold boot), with WiFi already off,
// once on the boot right after an OTA, and (3.7.18) in goToSleep() when the
// last attempt is older than TOUCH_CAL_MAX_AGE_S. 3.7.26: only a calibration
// taken in the state the light runs in (rail on, Wi-Fi off, audio I2S up) is
// applied; the timer and cold-boot syncs measure only (apply = false), the
// cold boot / post-OTA boot calibrate at the end of setup() after
// setupAudio(), the stale top-up runs before audio/OLED are switched off. The
// measured noise also feeds the deep-sleep threshold (sleepCounts) and the
// pre-sleep steadiness check.
bool touchSenseCalibrate(TouchCalTrigger trigger, uint32_t battMv, bool apply) {
  // (a measure-only run is not an attempt: the stale top-up must still run)
  if (apply) { uint32_t t = (uint32_t)time(nullptr); rtcCalTryTs = t ? t : 1; }
  delay(TOUCH_CAL_SETTLE_MS);
  uint32_t samples[TOUCH_CAL_SAMPLES], scratch[TOUCH_CAL_SAMPLES];   // 512 B of stack, briefly
  for (int i = 0; i < TOUCH_CAL_SAMPLES; i++) {
    samples[i] = touchRead(TOUCH_PIN);
    // Keep the awake tracker current: after a hold-to-sync it still holds
    // the "pressed" state from before the (blocking) sync; a lifted finger
    // is recognised as released here instead of failing the check below.
    if (sTrackerLive) { uint32_t now = millis(); trackerFeed(samples[i], now); sLastFedMs = now; }
    if (i + 1 < TOUCH_CAL_SAMPLES) delay(10);   // the core's filter updates every 10 ms
  }

  // 3.7.26 (F2 c): acceptance in touch_logic.cpp touchCalDecide(). The
  // reference is the awake tracker only while it agrees with the last GOOD
  // calibration; a steady untouched result overrules a tracker that holds a
  // phantom press or locked in elsewhere (11-03: rejected as "touched"
  // against 1627 while the pad read 1127); a result far ABOVE the last good
  // calibration needs a second, agreeing attempt. After
  // TOUCH_CAL_SHIFT_AFTER steady "touched" rejections in a row the reference
  // is dropped once (3.7.12): the untouched level itself has moved.
  TouchCalCtx ctx;
  ctx.goodBase = sCalStored ? sCal.baseline : 0;
  ctx.trackerBase = sTrackerLive ? sTracker.baseline() : 0;
  ctx.trackerDown = sTrackerLive && sTracker.down();
  ctx.touchedRun = rtcCalTouchedRun;
  ctx.shiftAfter = TOUCH_CAL_SHIFT_AFTER;
  ctx.farCand = rtcCalFarCand;
  TouchCalDecision d = touchCalDecide(samples, TOUCH_CAL_SAMPLES, scratch, kCalParams, sCal, ctx);
  TouchCalResult &r = d.r;
  uint32_t refBase = d.refBase;
  bool ok = touchCalAccepted(r.reason);

  if (apply) {
    // A measure-only run (not the run state) must not move the shift/far
    // bookkeeping either: it isn't evidence about the run-state level.
    rtcCalTouchedRun = d.touchedRun;
    rtcCalFarCand = d.farCand;
  }

  if (ok && apply) {
    uint32_t oldTrk = sTracker.baseline();
    bool wasDown = sTrackerLive && sTracker.down();
    sCal = r.cal;
    sCalSeq++;
    sCalTs = (uint32_t)time(nullptr);
    sCalStored = true;
    calSave();
    sTracker.setConfig(cfgFromCal(sCal));
    refreshReference();
    if (d.rebaseTracker) {
      sTracker.rebase(sCal.baseline);   // fresh, verified-untouched level
      if (r.reason == CAL_OK_TRACKER_WRONG)
        noteRebase(REB_CAL_TRACKER_WRONG, oldTrk, sCal.baseline, r.mean, wasDown ? 1 : 0);   // spread field = was pressed
    }
    rtcAwakeBase = sCal.baseline;
  }

  const bool used = ok && apply;
  uint32_t pressThr = pressThrOf(used ? sCal.baseline : (refBase ? refBase : r.mean));
  uint32_t relThr = touchThresholdBelow(used ? sCal.baseline : (refBase ? refBase : r.mean),
                                        sCal.releasePct, sCal.releaseCounts);
  static const char *const kTrig[] = {"after sync", "after failed sync", "boot after OTA", "stale, before sleep",
                                      "cold boot"};
  LOGF("[touch] calibration (%s%s): %s%s%s | n=%u outliers=%u mean=%lu median=%lu noise=%u.%u ptp=%u "
       "drift=%ld ref=%lu%s | in use: base=%lu press<%lu (max(%u%%,%u)) release>=%lu sleepFloor=%u seq=%lu batt=%lumV\n",
       trigger < 5 ? kTrig[trigger] : "?", apply ? "" : ", measure only",
       !apply ? (ok ? "would accept" : "would reject") : ok ? "ACCEPTED" : "REJECTED -- keeping previous",
       ok ? " " : ": ", touchCalReasonName(r.reason),
       r.n, r.outliers, (unsigned long)r.mean, (unsigned long)r.median, r.noiseX10 / 10, r.noiseX10 % 10,
       r.ptp, (long)r.drift, (unsigned long)refBase, d.conflict ? " (tracker disagreed with the last good cal)" : "",
       (unsigned long)sCal.baseline, (unsigned long)pressThr, sCal.pressPct, sCal.pressCounts,
       (unsigned long)relThr, sCal.sleepCounts, (unsigned long)sCalSeq, (unsigned long)battMv);

  int32_t v[] = {(int32_t)r.mean, (int32_t)r.median, r.noiseX10, r.ptp, r.outliers, r.n, r.drift,
                 (int32_t)pressThr, (int32_t)relThr, sCal.sleepCounts, (int32_t)refBase, (int32_t)battMv,
                 rtcCalTouchedRun, (int32_t)sCalSeq};
  // sub2: trigger, | 0x80 = measure only (3.7.26), | 0x40 = the tracker
  // disagreed with the last good calibration (reference switched to it).
  uint8_t sub2 = (uint8_t)((uint8_t)trigger | (apply ? 0 : 0x80) | (d.conflict ? 0x40 : 0));
  remoteLogAdd(RL_CAL, r.reason, sub2, v, sizeof(v) / sizeof(*v));
  if (sSamplerOn) samplerResync();   // 3.7.15: the sync before this was a deliberate block
  return used;
}

uint32_t touchSenseCalAttemptAgeS() {
  uint32_t now = (uint32_t)time(nullptr);
  if (rtcCalTryTs == 0 || now < rtcCalTryTs) return UINT32_MAX;
  return now - rtcCalTryTs;
}

void touchSenseLogWakeTiming(uint32_t setupMs, uint32_t railMs, uint32_t litMs, uint32_t readyMs) {
  int32_t v[] = {(int32_t)setupMs, (int32_t)railMs, (int32_t)litMs, (int32_t)readyMs};
  remoteLogPatchLast(RL_WAKE, 10, v, 4);
}

void touchSenseLogBoot(int resetReason, int wakeCause, uint32_t battMv, uint32_t boots) {
  int32_t v[] = {resetReason, wakeCause, (int32_t)sCal.baseline,
                 (int32_t)(sCal.baseline ? pressThrOf(sCal.baseline) : 0), sCalStored ? 1 : 0,
                 (int32_t)battMv, (int32_t)boots};
  remoteLogAdd(RL_BOOT, 0, 0, v, sizeof(v) / sizeof(*v));
}

void touchSenseLogStats() {
  foldStats();
  drainAttempts();    // 3.7.27: pending ev=tpress entries go first
  flushAttempts();
  rtcAttLogged = 0; rtcAttDropped = 0;
  uint32_t avg = rtcAcc.releases ? rtcAcc.depthSum / rtcAcc.releases : 0;
  int32_t v[] = {rtcAcc.presses, rtcAcc.releases, rtcAcc.glitches, rtcAcc.nearMisses, rtcAcc.stuck,
                 (int32_t)avg, rtcAcc.depthMin, rtcAcc.depthMax,
                 (int32_t)(uint16_t)(rtcFalseWakes - rtcAccFalse0), (int32_t)(uint16_t)(rtcConfirmed - rtcAccConf0),
                 (int32_t)sTracker.baseline(), (int32_t)sTracker.pressThreshold(), rtcMarginPct,
                 (int32_t)rtcSleepThr};
  remoteLogAdd(RL_STATS, 0, 0, v, sizeof(v) / sizeof(*v));
  // 3.7.15: tuning extras (see remote_log.cpp kTouchX).
  uint32_t b = sTracker.baseline();
  uint32_t pDrop = b > sTracker.pressThreshold() ? b - sTracker.pressThreshold() : 0;
  uint32_t rDrop = b > sTracker.releaseThreshold() ? b - sTracker.releaseThreshold() : 0;
  int32_t x[] = {rtcAcc.nearMisses, rtcAcc.nearMissDepthMin, rtcAcc.nearMissDepthMax, (int32_t)pDrop,
                 (int32_t)rDrop, rtcAcc.depthMin, rtcAcc.shallowRebases, (int32_t)rtcAccSamples,
                 rtcAccGapMax, rtcAccGaps100, rtcAccOverflows, (int32_t)b, sDropX10, rtcAcc.unsharp};
  remoteLogAdd(RL_TOUCHX, 0, 0, x, sizeof(x) / sizeof(*x));
  // 3.7.16: press-to-lamp latency (see remote_log.h kTapL).
  if (rtcLatWake.n || rtcLatTap.n) {
    int32_t l[] = {rtcLatWake.n, rtcLatWake.avg(), rtcLatWake.max, rtcLatWakeInSetup,
                   rtcLatOldWait.avg(), rtcLatOldWait.max, rtcLatTap.n, rtcLatTap.avg(), rtcLatTap.max};
    remoteLogAdd(RL_TAPL, 0, 0, l, sizeof(l) / sizeof(*l));
  }
  rtcLatWake = TouchLatency(); rtcLatTap = TouchLatency(); rtcLatOldWait = TouchLatency();
  rtcLatWakeInSetup = 0;
  // 3.7.26 (F1/F2): what each firmware state change did to the untouched
  // level (ev=tstep: re-learnt windows and their average step in counts, per
  // source) and how often each re-baseline rule fired (ev=tstepx).
  {
    int32_t t[2 * 7];
    for (int i = 0; i < 7; i++) {   // audio_on .. wifi_off (rail_on goes in tstepx)
      t[2 * i] = rtcStep.n[i];
      t[2 * i + 1] = rtcStep.n[i] ? rtcStep.sum[i] / (int32_t)rtcStep.n[i] : 0;
    }
    remoteLogAdd(RL_TSTEP, 0, 0, t, sizeof(t) / sizeof(*t));
    const uint16_t *R = rtcStep.reasons;
    int32_t x[] = {rtcStep.notes, R[REB_STEP_LEARNED], R[REB_STEP_UNSTEADY_KEPT], R[REB_STEP_FAR_ACCEPTED],
                   R[REB_STEP_FAR_REJECTED], R[REB_STEP_RELEASED], R[REB_UNTOUCHED], R[REB_NOW_FAR_ACCEPTED] + R[REB_NOW_FAR_REJECTED],
                   R[REB_WAKE_SEED_FALLBACK], R[REB_CAL_TRACKER_WRONG], rtcStep.n[TSTEP_RAIL_ON],
                   rtcStep.n[TSTEP_RAIL_ON] ? rtcStep.sum[TSTEP_RAIL_ON] / (int32_t)rtcStep.n[TSTEP_RAIL_ON] : 0,
                   rtcStep.maxUp, rtcStep.maxDown};
    remoteLogAdd(RL_TSTEPX, 0, 0, x, sizeof(x) / sizeof(*x));
    rtcStep = TouchStepAcc();
  }
  rtcAccSamples = 0; rtcAccGapMax = 0; rtcAccGaps100 = 0; rtcAccOverflows = 0;
  rtcAcc = TouchTrackerStats();
  rtcAccFalse0 = rtcFalseWakes;
  rtcAccConf0 = rtcConfirmed;
}
