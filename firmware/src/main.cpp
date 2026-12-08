#include <Arduino.h>
#include "log_util.h"
// TaleLight-nextgen — classic ESP32 firmware (Lolin D32, unified v3 board
// shared with StoryBox/TalkieClockie). See constants.h for the full pin
// map + migration-trap documentation; this file is the rewritten main.cpp,
// ported from the old ESP32-S3 TaleLight main.cpp (~1222 lines) with the
// same product logic/UX (touch lamp cycling, encoder+OLED track browsing,
// WiFi provisioning+QR, SD-cached catalog, download progress, jog/seek
// playback, sleep/wake power management) but rewired onto:
//   - common_oled_util's generic primitives (setupOled/drawList/drawMenu/
//     drawQR/drawProgress/oledTick) instead of the old TaleLight-specific
//     oled_util functions
//   - the new task-based common_audio_util API (audio_util.cpp)
//   - the ported encoder_util (StoryBox pattern) / led_util (common_led_util
//     wrapper) / sd_util (SD.h SPI, own TrackMeta model -- see sd_util.h)
//   - baseline-relative touch detection (touch_sense.cpp / touch_logic.cpp,
//     FW 3.7.8): press = a drop of TOUCH_PRESS_DROP_PCT below a tracked
//     untouched baseline, with hysteresis and confirm-poll debounce; the
//     deep-sleep wake threshold is measured and written right before every
//     sleep, and a touch wake must show a real press before it changes the
//     lamp. Replaces the fixed TOUCH_THRESHOLD 850 of 3.7.0-3.7.7 (see
//     constants.h's "Touch detection" block for why that failed).

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include <esp_sleep.h>
#include <esp_mac.h>
#include <driver/rtc_io.h>
#include <driver/gpio.h>
#include "common_connect_util.h"
#include "common_util.h"
#include "common_oled_util.h"
#include "common_ota_util.h"
#include "constants.h"
#include "led_util.h"
#include "audio_util.h"
#include "sd_util.h"
#include "catalog_store.h" // 3.7.20: SD-backed catalog, O(1) RAM
#include "catalog_json.h"  // 3.7.20: streaming deviceState parser
#include "oled_logic.h"    // oledListWindowTop() (common_oled_util)
#include "sd_console.h"
#include "net_diag.h"
#include "encoder_util.h"
#include "touch_sense.h"
#include "touch_input.h"    // 3.7.34: capacitive (GPIO15) or digital (GPIO34) touch input
#include <common_battery_util.h>
#include "remote_log.h"   // 3.7.12: a private debug-log service remote logging
#include "rail_power.h"   // 3.7.13: soft on/off of the peripheral rail
#include "brownout_guard.h" // 3.7.22: brownout hold tied to rail switch-on
#include "crash_diag.h"   // 3.7.13: reset/panic breadcrumbs for the remote log
#include "touch_logic.h"  // 3.7.13: TouchHoldTimer
#include "lamp_color.h"   // 3.7.29: per-level lamp colour
#include "rtc_clock.h"    // 3.7.18: 32.768 kHz crystal as RTC slow clock
#include "daily_schedule.h" // 3.7.18: daily 02:00 background sync
#include "boot_seq.h"       // 3.7.39: UI-first boot order + activation screen time
#include "sd_guard.h"       // 3.7.39: SdFault
#include "device_auth.h"    // 3.7.21: Option A device key, signed requests, activation code
#include "activation_screen.h" // 3.7.43: activation text view <-> QR view
#include "wifi_setup_screen.h"  // 3.7.47: the 7-row Wi-Fi provisioning screen
#include "guide_screen.h"       // 3.7.48: the no-tales guidance screen
#include "title_text.h"         // 3.7.52: UTF-8 tale titles (common-oled-util v1.6.0)
#include <esp_timer.h>          // 3.7.48: the input pump during an activation join / poll
#include "activation_state.h"  // 3.7.45: activation state kept across resets + screen decisions
#include "activation_flow.h"   // 3.7.46: the activation session (click -> connect/provision -> code -> poll)
#include "auth_canon.h"     // 3.7.21: TL_CLOCK_VALID_AFTER
#include "tls_ca.h"         // 3.7.21: CA bundle for every TLS connection
#include "silent_sync.h"    // 3.7.31: input during the hourly silent sync
#include "sync_abort.h"     // 3.7.32: abort a background sync on user input
#include "life_sim.h"       // 3.7.37: playback-screen automata (rule + seed patterns)
#include "screen_rot.h"     // 3.7.40: per-device 180-degree screen rotation
#include "deleted_reset.h"  // 3.7.42: a deleted light resets itself to a new device
#include "sync_auth.h"      // 3.7.49: deviceState 401 -> activation screen / one retry, never raw
#include "charge_state.h"   // 3.7.62: charging / charged indication (GPIO15 USB sense, v4.5+ boards)
#include "board_rev.h"      // 3.7.63: admin "Board revision" -> amp gain + charge sense (+ digital touch on v4.5)
#include <lwip/sockets.h>   // 3.7.32: netAbortKick() (socket shutdown)
#include <esp_wifi.h>       // 3.7.32: netAbortKick() (esp_wifi_scan_stop)

SET_LOOP_TASK_STACK_SIZE(LOOP_TASK_STACK_BYTES);

// 3.7.26 (docs/touch.md F1): the OLED switching on/off moves the untouched
// touch reading; every screen on/off in this file goes through these, so
// the touch tracker re-learns its baseline after it (touch_sense.h).
static void screenOn() {
  bool was = oledIsOn();
  oledOn();
  if (!was && oledIsOn()) touchSenseNoteStateChange(TSTEP_OLED_ON);
}
static void screenOff() {
  bool was = oledIsOn();
  oledOff();
  if (was) touchSenseNoteStateChange(TSTEP_OLED_OFF);
}

// ── Device identity ────────────────────────────────────────────────────────
static char deviceId[DEVICE_ID_LEN + 1] = "";

static void computeDeviceId() {
  deviceIdFromMac(DEVICE_ID_LEN).toCharArray(deviceId, sizeof(deviceId));
}

// ── Persistent flags ───────────────────────────────────────────────────────
Preferences prefs;               // namespace "tl": unseen flag + cached config
static bool unseenMessages = false;

static uint8_t cfgBrightnessPct = DEFAULT_BRIGHTNESS_PCT;
static uint8_t cfgVolumePct     = DEFAULT_VOLUME_PCT;
// Server-configurable timeouts (seconds), replacing the old fixed
// OLED_TIMEOUT_MS/SLEEP_IDLE_MS #defines -- those constants are now only
// the compile-time DEFAULT/fallback (see constants.h), matching how
// DEFAULT_BRIGHTNESS_PCT/DEFAULT_VOLUME_PCT already worked. Stored/
// transmitted in SECONDS end-to-end (server, NVS, this variable) --
// converted to ms only at the point of use against millis(), so no unit
// mismatch can creep in between the two.
static uint32_t cfgOledTimeoutSec  = OLED_TIMEOUT_MS / 1000;
static uint32_t cfgSleepTimeoutSec = SLEEP_IDLE_MS / 1000;

static void applyDeviceConfig(uint8_t brightnessPct, uint8_t volumePct,
                               uint32_t oledTimeoutSec, uint32_t sleepTimeoutSec,
                               bool persist) {
  if (brightnessPct > 100) brightnessPct = 100;
  if (volumePct > 100)     volumePct = 100;
  // Clamp to the same [min, max] the web UI's sliders enforce -- a
  // malformed/tampered manifest response can't push the device outside
  // the ranges it was ever designed/tested against. Values arrive already
  // step-snapped from the server (see setDeviceConfig's clampStep()); this
  // is a defensive floor/ceiling only, not a step re-snap.
  if (oledTimeoutSec < OLED_TIMEOUT_MIN_SEC)   oledTimeoutSec = OLED_TIMEOUT_MIN_SEC;
  if (oledTimeoutSec > OLED_TIMEOUT_MAX_SEC)   oledTimeoutSec = OLED_TIMEOUT_MAX_SEC;
  if (sleepTimeoutSec < SLEEP_TIMEOUT_MIN_SEC) sleepTimeoutSec = SLEEP_TIMEOUT_MIN_SEC;
  if (sleepTimeoutSec > SLEEP_TIMEOUT_MAX_SEC) sleepTimeoutSec = SLEEP_TIMEOUT_MAX_SEC;

  if (persist && (brightnessPct != cfgBrightnessPct || volumePct != cfgVolumePct ||
                  oledTimeoutSec != cfgOledTimeoutSec || sleepTimeoutSec != cfgSleepTimeoutSec)) {
    prefs.begin("tl", false);
    prefs.putUChar("brt", brightnessPct);
    prefs.putUChar("vol", volumePct);
    prefs.putUInt("oledSec", oledTimeoutSec);
    prefs.putUInt("sleepSec", sleepTimeoutSec);
    prefs.end();
    LOGF("Config: brightness %u%%, volume %u%%, oledTimeout %us, sleepTimeout %us\n",
         brightnessPct, volumePct, (unsigned)oledTimeoutSec, (unsigned)sleepTimeoutSec);
  }
  // ledSetBrightnessPct() unconditionally forces a full LED mode
  // re-render (it invalidates ledSetMode's own dedupe check -- see that
  // function's comment) -- fine for an actual brightness change, but
  // calling it every time this function runs meant every VOLUME-only knob
  // tick during playback (see handleEncoder()'s volume branch, which
  // calls this with the SAME cfgBrightnessPct every tick) restarted
  // LED_MODE_RAINBOW's fade-in-from-black ramp on every single tick --
  // the visible flicker. Only touch the LED/audio outputs whose value
  // actually changed -- EXCEPT the very first call ever made (setup()'s
  // own calls, which intentionally pass the just-loaded cfgBrightnessPct/
  // cfgVolumePct straight back in -- same value by construction, but the
  // LED/audio modules' own internal state still defaults to their own
  // compiled-in values at that point and has never been synced yet).
  static bool everApplied = false;
  bool brightnessChanged = !everApplied || (brightnessPct != cfgBrightnessPct);
  bool volumeChanged     = !everApplied || (volumePct != cfgVolumePct);
  everApplied = true;
  cfgBrightnessPct  = brightnessPct;
  cfgVolumePct      = volumePct;
  cfgOledTimeoutSec = oledTimeoutSec;
  cfgSleepTimeoutSec = sleepTimeoutSec;
  if (brightnessChanged) ledSetBrightnessPct(cfgBrightnessPct);
  if (volumeChanged)     audioSetVolumePct(cfgVolumePct);
}

// ── Touch sensitivity (3.7.24; 3.7.25 physical value) ──────────────────────
// Owner's slider, stored everywhere as the PHYSICAL awake press drop
// (touchPressDropPct, % of the untouched baseline; null = calibrated default
// = the 3.7.23 thresholds), awake touches only (touch_sense.h). Source at
// startup: the SD card's /config/device.json (Zvika: the card is the source
// read at boot), so it applies before the first sync and offline. NVS
// "tl"/"tdrop" (tenths of a %) is a second copy used only when the card can't
// be read. A sync that delivers a different value rewrites both and applies
// it at once. Migration: a 3.7.24 file/NVS level ("touchSensitivity" /
// "tl"/"tsens", 1..9) is converted with the frozen 3.7.24 table and the card
// copy rewritten in the new format on this boot.
static const uint16_t kNvsDropUnset = 0xFFFF;

// ── Screen rotation (3.7.40, screen_rot.h) ─────────────────────────────────
// Admin console setting (deviceState config screenRotation 0 | 180) or the
// track menu's "Rotate screen 180". Read from NVS in setup() BEFORE the OLED
// comes up (bringUpOled() passes it in OledConfig::rotate180, so even the
// first screen -- activation / "Starting..." / update -- is rotated); the SD
// card file is the source once it is read (loadTouchSensitivity()). A change
// is applied at once (oledSetRotate180()) and loop() redraws the screen.
static ScreenRot gScrRot;
static bool gScrRotRedraw = false;   // loop(): redraw the current screen
static bool gPlayRedraw   = false;   // loop(): playback screen / overlay redraw
static void scrRotSaveNvs() {
  prefs.begin("tl", false);
  prefs.putUChar("srot", gScrRot.r180 ? 1 : 0);
  prefs.putUChar("srotRep", gScrRot.reportPending ? 1 : 0);
  prefs.end();
}
static void scrRotApply(const char *why) {
  oledSetRotate180(gScrRot.r180);
  gScrRotRedraw = true;
  LOGF("[cfg] screenRotation %d (%s)%s\n", screenRotDeg(gScrRot.r180), why,
       gScrRot.reportPending ? ", reported at the next sync" : "");
}
// 3.7.34: the input switched by the card read pressed -> setup() sets
// touchNeedRelease (declared further down) from this.
static bool gTinNeedRelease = false;

// ── Amplifier gain (3.7.55, amp_gain.h) ────────────────────────────────────
// Admin console setting (deviceState config ampGainDb 20 | 13): 13 dB =
// AudioApp 4.4 board -> digital gain ceiling x 2.321 (audioSetAmpGain13()).
// NVS "tl"/"amp13" read in setup(); the SD card file is the source once read;
// a sync's value is applied at once (also mid-tale), no restart.
static bool gAmp13 = false;
static void ampGainSaveNvs() {
  prefs.begin("tl", false);
  prefs.putUChar("amp13", gAmp13 ? 1 : 0);
  prefs.end();
}
static void ampGainApply(bool amp13, const char *why) {
  gAmp13 = amp13;
  audioSetAmpGain13(amp13);
  LOGF("[cfg] ampGainDb %u (%s)\n", (unsigned)ampGainDb(amp13), why);
}

// ── Board revision (3.7.63, board_rev.h) ───────────────────────────────────
// ONE admin setting (deviceState config boardRev le43 | v44 | v45, default
// le43) that the per-board settings are derived from: amp gain (v44/v45: 13 dB
// amp, digital ceiling x 2.321 = +7.3 dB, amp_gain.h), charge sense (v45) and,
// on v45, the digital touch input (GPIO15 = USB sense). The derived values go
// through the existing 3.7.55 / 3.7.62 / 3.7.34 paths and their NVS keys
// ("amp13", "chgs", "tinput"); NVS "brev" holds the revision itself. Missing
// (a light updated from <= 3.7.62, or a server that never sent it) -> derived
// from "amp13" / "chgs" (boardRevFromLegacy()).
static BoardRev gBoardRev = kBoardRevDefault;
static bool     gBoardRevStored = false;   // NVS "brev" present
static void boardRevLog(uint8_t src) {   // src: 0 boot, 1 sync
  int32_t v[] = {(int32_t)gBoardRev, (int32_t)ampGainDb(boardRevAmp13(gBoardRev)), boardRevChargeSense(gBoardRev) ? 1 : 0,
                 boardRevForcesDigitalTouch(gBoardRev) ? 1 : 0, gBoardRevStored ? 1 : 0};
  remoteLogAdd(RL_BREV, src, (uint8_t)gBoardRev, v, sizeof(v) / sizeof(*v));
}
// setup(), before chgBootInit() and the amp-gain read: the revision from NVS;
// makes the derived NVS copies agree with it (a reset between the writes of a
// sync can't leave them split). Logs the derived settings (Serial, every boot).
static void boardRevBootLoad() {
  prefs.begin("tl", false);
  BoardRev r;
  gBoardRevStored = prefs.isKey("brev") && boardRevFromNvs(prefs.getUChar("brev", 0xFF), &r);
  const bool amp13 = prefs.getUChar("amp13", 0) == 1, chgs = prefs.getUChar("chgs", 0) == 1;
  if (gBoardRevStored) {
    gBoardRev = r;
    if (amp13 != boardRevAmp13(r)) prefs.putUChar("amp13", boardRevAmp13(r) ? 1 : 0);
    if (chgs != boardRevChargeSense(r)) prefs.putUChar("chgs", boardRevChargeSense(r) ? 1 : 0);
  } else {
    gBoardRev = boardRevFromLegacy(amp13, chgs);
  }
  prefs.end();
  Serial.printf("[cfg] boardRev %s (%s, %s) -> ampGainDb %u (digital boost %s), chargeSense %s%s\n",
                boardRevName(gBoardRev), boardRevLabel(gBoardRev), gBoardRevStored ? "stored" : "not set: from amp13/chgs",
                (unsigned)ampGainDb(boardRevAmp13(gBoardRev)), boardRevAmp13(gBoardRev) ? "+7.3 dB" : "off",
                boardRevChargeSense(gBoardRev) ? "on" : "off",
                boardRevForcesDigitalTouch(gBoardRev) ? ", touch input forced digital (GPIO34)" : "");
}
// A sync's boardRev (the derived keys are applied by the per-key code).
static void boardRevFromSync(BoardRev r) {
  if (gBoardRevStored && r == gBoardRev) return;
  const BoardRev from = gBoardRev;
  gBoardRev = r;
  gBoardRevStored = true;
  prefs.begin("tl", false);
  prefs.putUChar("brev", (uint8_t)r);
  prefs.end();
  LOGF("[cfg] boardRev %s (%s) from sync (was %s) -> ampGainDb %u, chargeSense %s%s\n", boardRevName(r),
       boardRevLabel(r), boardRevName(from), (unsigned)ampGainDb(boardRevAmp13(r)),
       boardRevChargeSense(r) ? "on" : "off", boardRevForcesDigitalTouch(r) ? ", touch input digital" : "");
  boardRevLog(1);
}
static void loadTouchSensitivity(bool logIt) {
  uint16_t x10 = kTouchDropDefaultX10;
  TouchSensSource src = TSENS_SRC_DEFAULT;
  DevCfgRead sd = sdDeviceConfigRead();
  bool rewrite = sd.kind != DEVCFG_PHYSICAL;
  if (sd.kind == DEVCFG_PHYSICAL) {
    x10 = sd.pressDropX10; src = TSENS_SRC_SD;
  } else if (sd.kind == DEVCFG_LEGACY_LEVEL) {
    x10 = sd.pressDropX10; src = TSENS_SRC_SD_LEGACY;
    LOGF("[cfg] " DEVICE_CONFIG_PATH " holds 3.7.24 level %ld -> touchPressDropPct %u.%u (0 = default)\n",
         (long)sd.legacyLevel, x10 / 10, x10 % 10);
  } else {
    prefs.begin("tl", true);
    uint16_t v = prefs.getUShort("tdrop", kNvsDropUnset);
    uint8_t lv = v == kNvsDropUnset ? prefs.getUChar("tsens", 0) : 0;
    prefs.end();
    if (v != kNvsDropUnset) { x10 = touchDropClampX10(v); src = TSENS_SRC_NVS; }
    else if (lv)            { x10 = touchDropFromLegacyLevel(lv); src = TSENS_SRC_NVS_LEGACY; }
  }
  touchSenseSetPressDrop(x10, src, logIt);
  uint16_t applied = touchSensePressDropX10();
  if (src == TSENS_SRC_SD_LEGACY || src == TSENS_SRC_NVS_LEGACY) {
    prefs.begin("tl", false);
    prefs.putUShort("tdrop", applied);
    if (prefs.isKey("tsens")) prefs.remove("tsens");
    prefs.end();
  }
  // 3.7.34: the touch input. The card is the source at boot; setup() already
  // started in the NVS copy's mode (needed before the card was up), so a card
  // that says otherwise switches the input now (tinApplyNow(), no restart).
  // A 3.7.24-3.7.33 file has no touchInput: it is rewritten with the one in use.
  if (sd.hasInput) {
    bool needRelease = false;
    if (tinApplyNow(sd.input, 0, &needRelease) && needRelease) gTinNeedRelease = true;
    if (sd.inputImplicit) rewrite = true;   // 3.7.39: write the legacy file's implicit capacitive out explicitly
  } else {
    rewrite = true;
  }
  // 3.7.40: the screen rotation -- the card is the source once readable (NVS
  // set the panel up before the card was mounted). A file without the key
  // (written by 3.7.24-3.7.39) is rewritten with the one in use.
  if (sd.hasRotation) {
    if (screenRotFromCard(gScrRot, true, sd.rot180)) { scrRotSaveNvs(); scrRotApply("SD card differs from NVS"); }
  } else {
    rewrite = true;
  }
  // 3.7.55: the amplifier gain -- same rule (card is the source once readable;
  // a file without the key is rewritten with the one in use).
  if (sd.hasAmpGain) {
    // 3.7.63: once a boardRev is stored it decides the gain; a card that
    // disagrees is rewritten below instead of applied.
    if (sd.amp13 != gAmp13 && gBoardRevStored) rewrite = true;
    else if (sd.amp13 != gAmp13) { ampGainApply(sd.amp13, "SD card differs from NVS"); ampGainSaveNvs(); }
  } else {
    rewrite = true;
  }
  // Create the card copy on the first boot of 3.7.24+ (or migrate/repair it).
  if (sdReady() && (rewrite || sd.pressDropX10 != applied)) {
    bool ok = sdDeviceConfigWrite(applied, tinTargetCfg(), gScrRot.r180, gAmp13);
    LOGF("[cfg] %s " DEVICE_CONFIG_PATH " (touchPressDropPct %u.%u, 0 = default; touchInput %s; screenRotation %d; ampGainDb %u)\n",
         ok ? "wrote" : "FAILED to write", applied / 10, applied % 10, tinModeName(tinTargetCfg().mode),
         screenRotDeg(gScrRot.r180), (unsigned)ampGainDb(gAmp13));
  }
}

// 3.7.31: guards the touch tracker while the silent-sync input monitor
// (another task, see runBackgroundSync()) drains it: taken by the monitor around
// touchSenseUpdate(), and by the loop task around the touch calls the sync
// itself makes (touchSenseSetPressDrop(), touchSenseLogStats()). Null outside
// a silent sync = no locking.
static SemaphoreHandle_t gTouchMx = nullptr;
struct TouchLock {
  TouchLock()  { if (gTouchMx) xSemaphoreTake(gTouchMx, portMAX_DELAY); }
  ~TouchLock() { if (gTouchMx) xSemaphoreGive(gTouchMx); }
};

static void applyPressDropFromSync(uint16_t x10In) {
  uint16_t x10 = touchDropClampX10(x10In);
  bool changed;
  { TouchLock lk; changed = touchSenseSetPressDrop(x10, TSENS_SRC_SYNC, false); }
  if (!changed) return;   // unchanged: nothing to write
  bool ok = sdDeviceConfigWrite(x10, tinTargetCfg(), gScrRot.r180, gAmp13);
  prefs.begin("tl", false);
  prefs.putUShort("tdrop", x10);
  if (prefs.isKey("tsens")) prefs.remove("tsens");
  prefs.end();
  LOGF("[cfg] touchPressDropPct %u.%u (0 = default) from sync -> %s " DEVICE_CONFIG_PATH "\n",
       x10 / 10, x10 % 10, ok ? "saved to" : "FAILED to save to");
}

// 3.7.34: the touch input from a sync (admin console). Stored at once (NVS +
// card); the input itself switches right after the sync (tinApplyPending():
// loop() or the sleep entry), because the silent-sync monitor task may be
// polling it right now.
static void applyInputFromSync(const DsConfig &c) {
  const TouchInputCfg want = dsConfigInputCfg(c, tinTargetCfg());
  if (tinCfgEqual(want, tinTargetCfg())) return;
  tinSetPending(want);
  bool ok = sdDeviceConfigWrite(touchSensePressDropX10(), want, gScrRot.r180, gAmp13);
  LOGF("[cfg] touchInput %s (active %s, debounce %u ms) from sync -> %s " DEVICE_CONFIG_PATH "\n",
       tinModeName(want.mode), want.activeHigh ? "high" : "low", (unsigned)want.debounceMs,
       ok ? "saved to" : "FAILED to save to");
}

// 3.7.40: the screen rotation from a sync (screen_rot.h screenRotFromSync()).
// reported = this sync's deviceState request carried the light's own change.
static void applyScreenRotFromSync(bool reported, const DsConfig &c) {
  const bool wasPending = gScrRot.reportPending;
  if (screenRotFromSync(gScrRot, reported, c.hasScreenRotation, c.screenRot180)) {
    bool ok = sdDeviceConfigWrite(touchSensePressDropX10(), tinTargetCfg(), gScrRot.r180, gAmp13);
    scrRotSaveNvs();
    scrRotApply(ok ? "from sync, saved to card" : "from sync, card write FAILED");
  } else if (wasPending != gScrRot.reportPending) {
    scrRotSaveNvs();   // the report went through: only the pending flag changed
    LOGF("[cfg] screenRotation %d reported to the server\n", screenRotDeg(gScrRot.r180));
  }
}

// 3.7.55: the amplifier gain from a sync (admin console). Missing key (a server
// before 3.7.55) keeps the current value. Applied at once (audio ceiling +
// current volume re-applied), stored to NVS + card.
static void applyAmpGainFromSync(const DsConfig &c) {
  if (!c.hasAmpGain || c.ampGain13 == gAmp13) return;
  ampGainApply(c.ampGain13, "from sync");
  bool ok = sdDeviceConfigWrite(touchSensePressDropX10(), tinTargetCfg(), gScrRot.r180, gAmp13);
  ampGainSaveNvs();
  LOGF("[cfg] ampGainDb %u %s " DEVICE_CONFIG_PATH "\n", (unsigned)ampGainDb(gAmp13),
       ok ? "saved to" : "FAILED to save to");
}

// ── App state ──────────────────────────────────────────────────────────────
enum AppState { BROWSING, PLAYING };
static AppState appState = BROWSING;

// ── Lamp (touch-driven, orthogonal to the encoder UI) ─────────────────────
static RTC_DATA_ATTR int lampIdx = -1;   // -1 = off, 0..LAMP_LEVELS-1 = level

// Perceptually-even brightness scale, NOT linear PWM -- see
// LAMP_LEVEL_PWM_1/2/3's comment in constants.h for the CIE 1931 math.
// 3.7.29: per-level colour (level 1 warmer) -- lamp_color.cpp (native-tested).
static uint32_t lampColor() { return lampLevelColor(lampIdx); }

// ── Browse view ──────────────────────────────────────────────────────────
// 3.7.20: the list is read from the SD catalog on demand. Only the rows on
// screen live in RAM (BROWSE_ROWS = OledConfig::visibleRows), rebuilt from
// ord.bin/rec.bin when the window moves; the selected tale is a cached copy
// (selMeta) written back with catPut(). Up to 3.7.19 three MAX_TRACKS-sized
// arrays (~5.4 KB) held every row. Two row buffers alternate: drawList()
// re-arms its marquee when the rows pointer or the selected index changes,
// so a reloaded window always gets the other buffer.
// 3.7.56: a window with an Arabic title is drawn in 3 tall rows by
// common-oled-util v1.8.0 (it shows the selected row's 3 of these 4).
#define BROWSE_ROWS 4
struct BrowseRows {
  OledListRow rows[BROWSE_ROWS];
  char        labels[BROWSE_ROWS][144];  // "* label - date" (UTF-8, 3.7.52: 68 -> 136; 3.7.54: 144, + LRI/PDI)
static_assert(CAT_LABEL_LEN - 1 + TITLE_ROW_EXTRA_BYTES + 1 <= 144, "row label buffer");
  int         top, count;
};
static BrowseRows   browseBuf[2];
static int          browseCur    = 0;
static bool         browseValid  = false;
static int          viewCount    = 0;
static int          selectedView = 0;
static int          viewTop      = 0;
static char         selectedId[48] = "";
static TrackMeta    selMeta;
static int          selSlot      = -1;
static uint32_t     browseMaxMs  = 0;   // slowest knob step since the last sync (ev=cat browse_max_ms)

static bool trackMenuOpen = false;
static int  trackMenuIndex = 0;
#define TRACK_MENU_ITEMS 5   // 3.7.40: + "Rotate screen 180"

// ── Input state ────────────────────────────────────────────────────────────
static unsigned long lastInputMs      = 0;
static bool          touchWasDown     = false;
// 3.7.13: hold-to-sync timer (touch_logic.h). Replaces touchDownAt /
// touchLongHandled: the hold starts at a press edge seen while awake or at the
// confirmed wake press, and restarts on any confirmed release.
static TouchHoldTimer touchHold;
static bool          touchNeedRelease = false;
static bool          touchWakeHold    = false;
// Set true right when the touch-hold-to-sync gesture completes (the strip
// is already fully blue from the hold's own progress fill at that instant)
// -- pollAndSync's WiFi-connect step checks this once to skip its own
// redundant blue fade-in (fading blue->blue is a visible no-op flicker),
// but still runs the fade to green if WiFi does connect, same as any
// other sync entry point.
static bool          ledAlreadyBlueFromHold = false;
static int           lampBeforeTouch  = -1;
// 3.7.16: setup() answers taps itself on a touch wake (setupServiceTouch()),
// before loop() runs. While true, a completed hold-to-sync is parked in
// touchHoldSyncPending and run by loop()'s first handleTouch() (setup() has
// not brought WiFi/OLED up yet).
static bool          touchInSetup     = false;
static bool          touchHoldSyncPending = false;
// 3.7.16: the next lamp step is the first press after a confirmed touch wake
// (the 1 -> 2 step Zvika reported as slow): logged separately (ev=tapl).
static bool          touchWakeFirstPending = false;
// 3.7.31: the knob button was still held when a silent sync ended in a knob
// wake: ignore that press's long-press / release (handleEncoder()).
// 3.7.45: also the press that woke the light (activation_state.h
// KnobWakeGate; it must never toggle the activation screen's view).
static KnobWakeGate  knobGate;
static uint32_t      touchWakeFirstEdgeMs  = 0;   // its edge, if setup() answered it (for old_wait)
// (Touch press/release debounce state lives in touch_sense.cpp since 3.7.8.)
// 0 = no pending volume overlay. Set to millis() on every volume-changing
// knob tick during playback; the OLED shows the volume readout (instead of
// Game of Life) until VOLUME_OVERLAY_HOLD_MS after the last one.
static unsigned long volumeChangedAtMs = 0;
// Same idea for seek/jog (touch held + knob turned during playback): set
// on every jogAudio() tick, OLED shows the seek readout until
// SEEK_OVERLAY_HOLD_MS after the last one.
static unsigned long seekChangedAtMs = 0;

// ══════════════════════════════════════════════════════════════════════════
//  3.7.62: charge sense state (charge_state.h). Logic further down
//  (chgBootInit() / chgTick() / chgDormant*() / chgArmUsbWake()).
// ══════════════════════════════════════════════════════════════════════════
static bool          gChgCfg     = false;   // admin setting chargeSense (NVS "chgs"), default OFF
static bool          gChgActive  = false;   // decided at boot: setting on + digital input + divider found
static ChargeTracker gChg;
// "Dormant" = idle on USB: where the light would deep-sleep it stays awake
// instead (lamp hidden and screen off exactly as in deep sleep, LEDs show the
// charge state, background syncs run on the sleep plan's schedule).
static bool          sChgDormant = false;
static unsigned long sChgDormantInputMs = 0;   // lastInputMs at dormant entry (any change = input -> awake)
static uint32_t      sChgDormantSinceMs = 0;
static uint32_t      sChgReapplyAtMs = 0;      // re-run applyLeds() after a lamp crossfade (charging pulse)
static bool          sChgUsbBoot = false;      // this boot is the USB plug-in wake (or USB found on a wake that would sleep at once)
static RTC_DATA_ATTR uint8_t rtcChgLayout = 0;       // ChgWakeLayout armed for the sleep that just ended
static RTC_DATA_ATTR uint8_t rtcChgFalseWakes = 0;   // USB wakes in a row that found no USB
static bool          sChgPlanValid = false;       // dormant: the background-sync schedule (chgDormantSyncTick())
static uint32_t      sChgPlanAtMs = 0, sChgPlanLenMs = 0;

static bool chgIndicating() { return gChgActive && gChg.state() != CHG_ON_BATTERY; }
static bool chgKeepAwake()  { return gChgActive && gChg.usb(); }
static void chgLog(uint8_t what, uint8_t detail);   // ev=chg (defined with the sleep-arm helpers)

// The lamp's CHARGING pulse: the level's own range from the real level table
// (LAMP_LEVEL_PWM_1..3, the drive values before the brightness %; there is no
// gamma stage, the table itself is the perceptual scale), as thousandths of
// LAMP_COLOR. Top cap = the top level at 100 % brightness (today's maximum).
static void ledLampChargePulse() {
  static const float kPwm[LAMP_LEVELS] = {LAMP_LEVEL_PWM_1, LAMP_LEVEL_PWM_2, LAMP_LEVEL_PWM_3};
  const LampPulse p = chargeLampPulse(kPwm, LAMP_LEVELS, lampIdx, chargeLampCapPwm(LAMP_LEVEL_PWM_3, cfgBrightnessPct));
  auto x1000 = [](float pwm) { return (uint16_t)(pwm * 1000.0f / 255.0f + 0.5f); };
  ledSetBreathe(LAMP_COLOR, x1000(p.low), x1000(p.high), x1000(kPwm[lampIdx]), LED_CHARGE_BREATHE_MS);
}
// ══════════════════════════════════════════════════════════════════════════
//  LED arbitration
// ══════════════════════════════════════════════════════════════════════════
static void applyLeds() {
  // Server-driven device brightness now scales every strip indication
  // uniformly -- lamp, playback rainbow, new-messages pulse, and the sync
  // flow's blue/green/purple/orange cues. The lamp's own 3 levels (see
  // lampColor()) are a separate, perceptually-even PWM scale layered
  // underneath this; cfgBrightnessPct multiplies on top of that, it
  // doesn't replace it.
  ledSetBrightnessPct(cfgBrightnessPct);
  // 3.7.62: while dormant (idle on USB = where the light would be asleep) the
  // lamp and the new-tales purple are hidden as in deep sleep; the charge
  // state shows instead. Playback always wins.
  const bool charging = chgIndicating() && gChg.state() == CHG_CHARGING;
  if (appState == PLAYING)      ledSetMode(LED_MODE_RAINBOW);
  else if (unseenMessages && !sChgDormant) ledSetMode(LED_MODE_PULSE_GAP, COLOR_NEW_MSGS);   // 3.7.37: slower + 3 s dark
  else if (lampIdx >= 0 && !sChgDormant) {
    if (charging) ledLampChargePulse();   // 3.7.62: breathing around the level
    else          ledSetMode(LED_MODE_SOLID, lampColor());
  }
  else if (charging)            ledSetBreathe(COLOR_CHARGING, CHG_AMBER_FLOOR_X1000, 1000, CHG_AMBER_FLOOR_X1000,
                                              LED_CHARGE_BREATHE_MS);   // 3.7.62: amber
  else if (chgIndicating())     ledSetMode(LED_MODE_SOLID, COLOR_CHARGED);   // 3.7.62: dim green
  else                          ledSetMode(LED_MODE_OFF);
}

static void setUnseen(bool v) {
  if (unseenMessages == v) return;
  unseenMessages = v;
  prefs.begin("tl", false);
  prefs.putBool("unseen", v);
  prefs.end();
  applyLeds();
}

// ══════════════════════════════════════════════════════════════════════════
//  Browse view
// ══════════════════════════════════════════════════════════════════════════
static void formatDate(uint64_t epochMs, char* out, size_t len) {
  time_t t = (time_t)(epochMs / 1000);
  struct tm tmv;
  localtime_r(&t, &tmv);
  strftime(out, len, "%d/%m/%y %H:%M", &tmv);
}

// 3.7.52: titles stay UTF-8 (title_text.cpp + common-oled-util v1.6.0 draw
// Latin-1/Ext-A, Greek, Cyrillic and typographic punctuation; a box for
// anything else). Up to 3.7.51 sanitizeLabel() here squeezed them into one
// Latin-1 byte per character, '?' for the rest.
static void formatRowLabel(const TrackMeta &m, char *out, size_t n) {
  char dateStr[18];
  formatDate(m.sentAt, dateStr, sizeof(dateStr));
  titleRowLabel(out, n, m.label, m.pinned, dateStr);
}

// Fill the other row buffer with the window around selectedView (SD reads:
// BROWSE_ROWS x (ord entry + record)) and make it current. Also refreshes
// selMeta/selSlot.
static void loadBrowseWindow() {
  viewTop = oledListWindowTop(viewTop, selectedView, BROWSE_ROWS, viewCount);
  BrowseRows &b = browseBuf[browseCur ^ 1];
  b.top = viewTop;
  b.count = 0;
  for (int i = 0; i < BROWSE_ROWS && viewTop + i < viewCount; i++) {
    TrackMeta m;
    int slot = catViewSlot(viewTop + i);
    if (slot >= 0 && catGet(slot, m)) {
      formatRowLabel(m, b.labels[i], sizeof(b.labels[i]));
      b.rows[i].bold = !m.fullyPlayed;
      if (viewTop + i == selectedView) { selMeta = m; selSlot = slot; }
    } else {
      strlcpy(b.labels[i], "(unreadable)", sizeof(b.labels[i]));
      b.rows[i].bold = false;
    }
    b.rows[i].label   = b.labels[i];
    b.rows[i].subtext = nullptr;   // date is folded into the label above
    b.count++;
  }
  browseCur ^= 1;
  browseValid = true;
}

// Move the selection to view row v (clamped); loads the window only when it
// scrolls, otherwise just the selected record.
static void selectView(int v) {
  if (viewCount <= 0) { selectedView = 0; selSlot = -1; selectedId[0] = '\0'; return; }
  if (v < 0) v = 0;
  if (v >= viewCount) v = viewCount - 1;
  selectedView = v;
  int newTop = oledListWindowTop(viewTop, selectedView, BROWSE_ROWS, viewCount);
  if (!browseValid || newTop != browseBuf[browseCur].top) {
    selSlot = -1;
    loadBrowseWindow();
  } else {
    selSlot = catViewSlot(selectedView);
    if (selSlot >= 0 && !catGet(selSlot, selMeta)) selSlot = -1;
  }
  if (selSlot >= 0) strlcpy(selectedId, selMeta.trackId, sizeof(selectedId));
}

// Re-read the list (after a sync or a change that can move/hide rows),
// keeping the selection on the same tale when it is still listed.
static void buildView() {
  viewCount = catViewCount();
  browseValid = false;
  int pos = 0;
  if (selectedId[0]) {
    int s = catFind(selectedId);
    int p = s >= 0 ? catViewPosOf(s) : -1;
    if (p >= 0) pos = p;
  }
  selectView(pos);
}

static TrackMeta* selectedTrack() {
  if (viewCount == 0 || selSlot < 0) return nullptr;
  return &selMeta;
}

// Write the selected tale's state back to the card (and fsync: a deep sleep
// or a crash must not lose a resume position).
static void saveSelected() {
  if (selSlot < 0) return;
  catPut(selSlot, selMeta);
  catFlush();
}

static float selectedProgress() {
  TrackMeta* m = selectedTrack();
  if (!m) return -1;

  float dur = m->durationSec;
  if (appState == PLAYING) {
    uint32_t d = audioDurationSec();
    if (d > 0) dur = d;
    if (dur <= 0) return -1;
    return audioPositionSec() / dur;
  }
  if (dur <= 0) return -1;
  return m->resumePosSec / dur;
}

// 3.7.43: SETUP_ACTIVATE = the activation TEXT view, SETUP_ACTIVATE_QR = its
// QR view (activation_screen.h); a click / tap toggled between the two.
// 3.7.50: SETUP_ACTIVATE_QR is the default; SETUP_ACTIVATE (the code view)
// shows for ACT_CODE_VIEW_MS per knob press (touch: ignored there).
// 3.7.46: SETUP_ACT_STATUS = one of the activation session's status screens
// ("Connecting...", "No internet", "No code yet", "Activated!").
enum SetupScreen { SETUP_NONE, SETUP_QR, SETUP_ACTIVATE, SETUP_ACTIVATE_QR, SETUP_ACT_STATUS, SETUP_GUIDE };
static SetupScreen setupScreen = SETUP_NONE;
// 3.7.48: SETUP_GUIDE = the no-tales guidance screen (guide_screen.h), up
// since sGuideAt for GUIDE_SCREEN_MS, then showHome() (the QR again).
static uint32_t sGuideAt = 0;
static bool onActivationScreen() {
  return setupScreen == SETUP_ACTIVATE || setupScreen == SETUP_ACTIVATE_QR;
}
// 3.7.46: any screen of the activation session (the code views + its status
// screens): knob turning does nothing there and the screen stays >= 2 min.
static bool onActSessionScreen() {
  return onActivationScreen() || setupScreen == SETUP_ACT_STATUS;
}
// 3.7.46: the activation session (activation_flow.h); defined further down.
static ActFlow gAct;
static ActStatusScreen sActStatus = ASTAT_CONNECTING;
// 3.7.46: the last interactive sync could not join Wi-Fi (its portal timed
// out): the session that follows goes straight to "No internet".
static bool sSyncNoWifi = false;
// 3.7.49 (sync_auth.h): the interactive sync's deviceState 401 ended without
// a code -> the next showHome() starts the activation session on its
// "Not activated / click to retry" screen (consumed there). sAuth401Flags:
// ev=auth bits (8 = the 401 retry ran, 16 = ended no-code, 32 = code view).
static bool sSyncAuthNoCode = false;
static uint8_t sAuth401Flags = 0;
static void actExec(uint16_t acts);
static void actSessionHome(bool preferQr);
static void actStatsEnd(uint8_t how);   // 3.7.48: ev=act
static uint16_t sActDeferred = AFA_NONE;   // RUN_CONNECT / RUN_PROVISION for loop() (see actSessionTick())

static void showDeviceQr();   // forward decl -- showBrowser() below redirects to it when empty

static void drawBrowserList() {
  if (!browseValid) loadBrowseWindow();
  const BrowseRows &b = browseBuf[browseCur];
  drawList(b.rows, b.count, selectedView - b.top, selectedProgress());
}

static void showBrowser() {
  // Empty catalog -> device QR, not the track browser. Making this the
  // single choke point (rather than auditing every call site for its own
  // viewCount==0 ? showDeviceQr() : showBrowser() ternary) means direct
  // showBrowser() calls that don't check viewCount (e.g. after a failed
  // playback attempt, or a knob turn while browsing) can't fall through to
  // common_oled_util's bare "(empty)" placeholder -- the QR (persistent,
  // scannable) is always what's on screen instead of an empty list.
  if (viewCount == 0) { showDeviceQr(); return; }
  setupScreen = SETUP_NONE;
  trackMenuOpen = false;
  screenOn();
  setUnseen(false);
  drawBrowserList();
}

static void showDeviceQr() {
  char url[80];
  snprintf(url, sizeof(url), "%s%s", WEB_APP_SHORT, deviceId);
  screenOn();
  setUnseen(false);
  setupScreen = SETUP_QR;
  drawActivationQr(url, QR_VERSION);   // (a "QR failed" text screen if it doesn't fit)
}

// 3.7.21: the light's key isn't activated yet. The owner opens the light's
// page at <project-id>.web.app ("Activate this light" box at the top) and types
// the code. Without a fresh code (codes live 30 min) it asks for a sync.
// 3.7.43: the TEXT view (activation_screen.h); a click / tap toggled to
// showActivationQr() and back.
// 3.7.50: the CODE view ("Activate this / TaleLight with / this code in /
// the app: / XXXX-XX"), shown only by a knob press, for ACT_CODE_VIEW_MS
// (press: start its timer; false = a redraw of the code view already up,
// e.g. a new code or a rotation). Every wake starts on the QR view.
// 3.7.51: a knob press on the code view goes straight back to the QR
// (actClickWhileBrowsing() -> ACLK_SHOW_ACT_QR -> showActivationQr()).
static ActCodeView sActCodeView;
static void showActivationCode(bool press) {
  screenOn();
  setUnseen(false);
  trackMenuOpen = false;
  setupScreen = SETUP_ACTIVATE;
  if (press || !sActCodeView.shown) sActCodeView.press(millis());
  // 3.7.39: a failed SD card is named on the activation screen (it stays up
  // for ACTIVATION_SCREEN_MIN_MS; activation itself needs no card).
  if (!drawActivationText(deviceAuthCode(), sdFault() != SDF_NONE)) LOGLN("[act] code view clipped");
}

// 3.7.43: the activation QR view -- the same light-page QR as showDeviceQr(),
// but it belongs to the activation screen (2 min screen time).
// 3.7.50: the activation screen's DEFAULT view (every wake / session start);
// a knob press shows the code view for 3 s, then this again.
static void showActivationQr() {
  char url[80];
  snprintf(url, sizeof(url), "%s%s", WEB_APP_SHORT, deviceId);
  screenOn();
  setUnseen(false);
  trackMenuOpen = false;
  setupScreen = SETUP_ACTIVATE_QR;
  sActCodeView.hide();
  drawActivationQr(url, QR_VERSION);
}

// 3.7.50: redraw whichever activation view is up (SD hint) -- the QR by default.
static void redrawActivationView() {
  if (setupScreen == SETUP_ACTIVATE) showActivationCode(false);
  else                               showActivationQr();
}

// 3.7.39: the SD card failed (sd_util.h sdFault()) -- say so instead of
// continuing silently. On the activation screen: its hint line (redraw). On
// a knob / cold boot: a "SD card problem" screen for SD_HINT_SCREEN_MS, cut
// short by any knob/button input (the input itself is kept for loop()). A
// touch wake on an activated light keeps its dark screen (the red LED pulses
// already ran).
static void showSdHint(bool onActivation, bool touchWake) {
  const uint8_t f = sdFault();
  LOGF("[sd] hint: SD card problem (%s)\n", sdFaultName(f));
  if (onActivation) { redrawActivationView(); return; }
  if (touchWake) return;
  screenOn();
  drawText("SD card problem", f == SDF_NO_CARD ? "No card / unreadable" : "Card failing - replace");
  const uint32_t t0 = millis();
  while (millis() - t0 < SD_HINT_SCREEN_MS) {
    updateEncoderButtons();
    if (knobHeldMs() > 0 || encoderPendingCounts() != 0 || backHeldMs() > 0) break;
    ledTick();
    delay(10);
  }
}

// 3.7.21: what the screen shows after an interactive sync or a knob wake: the
// activation screen while the key isn't activated (the knob moves on to the
// list / QR), else the QR on an empty light, else the list. preferQr: right
// after Wi-Fi setup the QR comes first (the light still has to be claimed).
// 3.7.43: on an unactivated light that QR is the activation QR view (a click
// goes to the text view with the code); otherwise the text view comes first.
// 3.7.45: the decision is activation_state.h actHomeScreen() (native-tested);
// deviceAuthNeedsActivation() now also holds after a reset (NVS "tlact").
static void showHome(bool preferQr = false) {
  // 3.7.46: an unactivated light's home is the activation SESSION
  // (activation_flow.h): the saved code at once + polling, or connecting /
  // Wi-Fi setup to get one. It draws its own first screen.
  // 3.7.49: also after a sync whose deviceState 401 brought no code at all
  // (auth state invalid/unsigned): "Not activated / click to retry".
  if (deviceAuthNeedsActivation() || sSyncAuthNoCode) { actSessionHome(preferQr); return; }
  switch (actHomeScreen(deviceAuthNeedsActivation(), viewCount, preferQr)) {
    case ASCR_ACT_QR:    showActivationQr(); break;
    case ASCR_ACT_TEXT:  showActivationCode(true); break;   // (not returned since 3.7.50)
    case ASCR_DEVICE_QR: showDeviceQr();     break;
    default:             showBrowser();      break;
  }
}

// 3.7.46: one of the activation session's status screens.
static void showActStatus(ActStatusScreen s) {
  screenOn();
  setUnseen(false);
  trackMenuOpen = false;
  setupScreen = SETUP_ACT_STATUS;
  sActStatus = s;
  if (!drawActivationStatus(s)) LOGLN("[act] status screen clipped");
}

// 3.7.48: the guidance screen of an activated light with no tales (a click /
// tap on its QR); loop() goes back to showHome() after GUIDE_SCREEN_MS.
static void showGuide() {
  screenOn();
  setUnseen(false);
  trackMenuOpen = false;
  setupScreen = SETUP_GUIDE;
  sGuideAt = millis();
  if (!drawGuideScreen()) LOGLN("[guide] screen clipped");
}

// 3.7.45: setupScreen as activation_state.h sees it.
static ActScreen currentActScreen() {
  switch (setupScreen) {
    case SETUP_QR:          return ASCR_DEVICE_QR;
    case SETUP_ACTIVATE:    return ASCR_ACT_TEXT;
    case SETUP_ACTIVATE_QR: return ASCR_ACT_QR;
    case SETUP_GUIDE:       return ASCR_GUIDE;   // 3.7.48
    default:                return ASCR_LIST;
  }
}

// ══════════════════════════════════════════════════════════════════════════
//  Networking
// ══════════════════════════════════════════════════════════════════════════
// One HTTPS attempt. body == nullptr -> GET, else POST (JSON). Returns the
// HTTPClient code (< 0 = no HTTP response: connect/TLS/timeout failure).
// 3.7.13: details of the last request, for the remote-log ev=sync record.
// 3.7.32: the abort state of the running sync (sync_abort.h). Only a
// background sync (runBackgroundSync(): hourly silent / 02:00 full) is
// abortable; pollAndSync(true) keeps it non-abortable. Polled by the sync at
// its safe points, requested by the silent-sync input monitor.
static SyncAbort gSyncAbort;
static bool syncAbortRequested() { return gSyncAbort.requested(); }
// Set around autoConnect() only: the monitor may stop a running Wi-Fi scan
// (esp_wifi_scan_stop()) while this is true -- never while the loop task
// starts or stops the Wi-Fi driver.
static volatile bool sWifiScanKickOk = false;

// 3.7.42: deleted = this answer was the server's "device deleted" 410
// (tlIsDeletedResponse(): 410 + X-TL-Auth deleted + JSON {"error":"device_deleted"},
// only ever from API_BASE over the CA-validated TLS session).
// 3.7.49: resign = sign this request again (tlResignNeeded(): the answer set
// the clock, or the signature was made with an unset clock that is valid now).
struct HttpDiag { int code; int tlsErr; uint32_t largestBefore; uint8_t attempts; bool clockMoved; bool deleted; bool resign; };
static HttpDiag lastHttp = {0, 0, 0, 0, false, false, false};

// 3.7.20: a BodySink consumes a 200 response straight from the TLS stream
// (deviceState) instead of buffering it in a String. HTTP/1.0 then, so the
// body is never chunked.
typedef void (*BodySink)(HTTPClient& http, void* ctx);

// 3.7.21: the server certificate is verified against the CA bundle (tls_ca.h)
// instead of setInsecure(), and every API request is signed with the light's
// own key (device_auth.h); the X-TL-* answer headers set the clock and carry
// the activation state/code.
static int httpsOnce(const char* what, const String& url, const String* body, String* out,
                     BodySink sink = nullptr, void* sinkCtx = nullptr) {
  WiFiClientSecure client;
  client.setCACertBundle(TLS_CA_BUNDLE, TLS_CA_BUNDLE_LEN);
  HTTPClient http;
  uint32_t largest = ESP.getMaxAllocHeap();
  lastHttp.largestBefore = largest;
  lastHttp.attempts++;
  lastHttp.clockMoved = false;
  lastHttp.deleted = false;
  lastHttp.resign = false;
  http.begin(client, url);
  http.setTimeout(15000);
  if (sink) http.useHTTP10(true);
  bool api = deviceAuthIsApiUrl(url.c_str());
  if (api) http.collectHeaders(DEVICE_AUTH_RESPONSE_HEADERS, DEVICE_AUTH_RESPONSE_HEADER_COUNT);
  const bool signedReq = deviceAuthSign(http, body ? "POST" : "GET", url.c_str(),
                                        body ? (const uint8_t*)body->c_str() : nullptr, body ? body->length() : 0);
  int code;
  if (body) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(*body);
  } else {
    code = http.GET();
  }
  if (api && code > 0) lastHttp.clockMoved = deviceAuthOnResponse(http);
  if (api && code > 0 && signedReq)
    lastHttp.resign = tlResignNeeded((int64_t)deviceAuthLastSignTs(), (int64_t)time(nullptr), lastHttp.clockMoved);
  if (code == 200) { if (sink) sink(http, sinkCtx); else if (out) *out = http.getString(); }
  else             logHttpFailure(what, code, client, largest);
  // 3.7.42: a 410 from our API: read its (small) body to see whether it is
  // the server's "device deleted" answer. Never for other hosts or codes.
  if (api && code == 410) {
    const int len = http.getSize();   // deviceState runs HTTP/1.0: Content-Length; -1 = chunked (still tiny)
    if (len == -1 || (len > 0 && len <= DELETED_BODY_MAX)) {
      String b = http.getString();
      lastHttp.deleted = tlIsDeletedResponse(code, http.header("X-TL-Auth").c_str(),
                                             http.header("Content-Type").c_str(), b.c_str(), b.length());
    }
    LOGF("%s: 410 -> %s\n", what, lastHttp.deleted ? "DEVICE DELETED by the server" : "not a device-deleted answer");
  }
  lastHttp.code = code;
  { char e[8]; lastHttp.tlsErr = code < 0 ? client.lastError(e, sizeof(e)) : 0; }
  http.end();
  return code;
}

// 3.7.9: a connection-level failure (code < 0) on a connection that re-used
// a cached DHCP lease means the network most likely stopped honouring that
// lease (connect-util's post-connect probe passed, but traffic still fails):
// renew it with DHCP once and retry. After the renew the lease is fresh, so
// this can't loop.
static int httpsWithLeaseRetry(const char* what, const String& url, const String* body, String* out,
                               BodySink sink = nullptr, void* sinkCtx = nullptr) {
  // Retries only ever follow a non-200 (no body consumed yet), so a sink
  // never sees a body twice.
  lastHttp.attempts = 0;
  int code = httpsOnce(what, url, body, out, sink, sinkCtx);
  if (gSyncAbort.requested()) return code;   // 3.7.32: aborted -- no lease renew, no retry
  if (code < 0 && wifiConnectLeaseWasCached()) {
    LOGF("%s: connection failed on a cached lease -> renewing via DHCP, retrying once\n", what);
    if (wifiConnectRenewLease()) code = httpsOnce(what, url, body, out, sink, sinkCtx);
  }
  // 3.7.13: one more try after a short pause for a transport failure (< 0:
  // no HTTP response, e.g. a TLS handshake that ran out of heap or a dropped
  // connection) or a 5xx. 4xx is final.
  if (gSyncAbort.requested()) return code;   // 3.7.32
  if ((code < 0 || code >= 500) && lastHttp.attempts < 3 && WiFi.status() == WL_CONNECTED) {
    LOGF("%s: %d -> retrying once in 500 ms\n", what, code);
    delay(500);
    code = httpsOnce(what, url, body, out, sink, sinkCtx);
  }
  // 3.7.21: a 401 whose answer just set the clock (the light had no time
  // yet, so its signature's timestamp was outside the server's window):
  // sign again with the right time, once.
  // 3.7.49: also when the clock was unset at signing time but
  // SNTP set it while the request was in flight (lastHttp.resign): on
  // 2026-12-02 11:45:41Z exactly that left the erased bench light with one
  // bare 401 "invalid" (reason bad-ts) and "Not authorised / code 401".
  if (gSyncAbort.requested()) return code;   // 3.7.32
  if (code == 401 && (lastHttp.clockMoved || lastHttp.resign) && lastHttp.attempts < 4) {
    LOGF("%s: 401 signed with a wrong/unset clock -> re-signing, retrying once\n", what);
    code = httpsOnce(what, url, body, out, sink, sinkCtx);
  }
  return code;
}

static bool httpsPost(const String& url, const String& body) {
  return httpsWithLeaseRetry("POST", url, &body, nullptr) == 200;
}

// 3.7.20: walks the SD catalog (no tale array in RAM any more) and reports
// played/pinned changes in batches of REPORT_BATCH tales per POST, so a big
// backlog never builds one huge body. A failed POST leaves the rest dirty
// for the next sync.
#define REPORT_BATCH     40
#define REPORT_MAX_POSTS 25
static void reportState() {
  static int16_t sentSlots[REPORT_BATCH];
  int from = -1;
  for (int post = 0; post < REPORT_MAX_POSTS; post++) {
    if (gSyncAbort.requested()) return;   // 3.7.32: the rest is resent by the next sync
    String played, unplayed, pinned, unpinned;
    auto append = [](String& bucket, const char* id) {
      if (bucket.length()) bucket += ',';
      bucket += '"'; bucket += id; bucket += '"';
    };
    int n = 0;
    TrackMeta m;
    int slot = from;
    while (n < REPORT_BATCH && catNextLive(slot, m)) {
      bool dirty = false;
      if (m.fullyPlayed != m.reportedPlayed) { append(m.fullyPlayed ? played : unplayed, m.trackId); dirty = true; }
      if (m.pinned != m.reportedPinned)      { append(m.pinned ? pinned : unpinned, m.trackId); dirty = true; }
      if (dirty) sentSlots[n++] = (int16_t)slot;
    }
    from = slot;
    if (n == 0) return;

    String body = String("{\"deviceId\":\"") + deviceId +
                  "\",\"played\":["   + played   + "],\"unplayed\":[" + unplayed +
                  "],\"pinned\":["    + pinned    + "],\"unpinned\":[" + unpinned + "]}";
    if (!httpsPost(String(API_BASE) + "/syncPlayed", body)) return;
    for (int i = 0; i < n; i++) {
      if (!catGet(sentSlots[i], m)) continue;
      m.reportedPlayed = m.fullyPlayed;
      m.reportedPinned = m.pinned;
      catPut(sentSlots[i], m);
    }
    if (selSlot >= 0) catGet(selSlot, selMeta);   // keep the cached copy in step
    if (n < REPORT_BATCH) return;
  }
}

static bool httpsGet(const String& url, String& out) {
  return httpsWithLeaseRetry("GET", url, nullptr, &out) == 200;
}

#if TOUCH_COLLECT_MODE
// One-off diagnostic build: field reports of CONSTANT touch false
// positives on real PCB3 units. Collects TOUCH_COLLECT_DURATION_MS of raw
// touchRead() samples at TOUCH_COLLECT_POLL_MS (10Hz) cadence -- WHILE the
// peripheral rail is powered (setup()'s TOUCH_COLLECT_MODE branch drives
// PERIPHERAL_POWER_PIN HIGH before calling this, per explicit direction
// that collection should only happen with the rail active, not an
// unpowered-rail floor) -- then connects WiFi just long enough to upload
// the trace to talelightTouchCollect, and returns. Does NOT touch
// gTouchFilter/handleTouch() at all: this build's whole point is data
// collection with zero feature logic riding on the touch reading.
static void collectAndUploadTouchDiag(esp_sleep_wakeup_cause_t wakeCause) {
  const int maxSamples = (int)(TOUCH_COLLECT_DURATION_MS / TOUCH_COLLECT_POLL_MS) + 4;
  static uint32_t sampleT[maxSamples];
  static int32_t  sampleRaw[maxSamples];
  int count = 0;

  // Visual cue so a human tester (running fully on battery, no USB/serial
  // to watch) knows exactly when the 3s collection window is open --
  // solid white while collecting, then off. Not a fade -- immediate on/off
  // is the clearest possible "window open/closed" signal for this purpose.
  ledSetSolidImmediate(COLOR_TOUCH_COLLECT_CUE);

  LOGLN("[touch-collect] starting 3s @ 10Hz raw touch collection");
  uint32_t collectStart = millis();
  while (millis() - collectStart < TOUCH_COLLECT_DURATION_MS && count < maxSamples) {
    sampleT[count]   = millis() - collectStart;
    sampleRaw[count] = touchRead(TOUCH_PIN);
    count++;
    delay(TOUCH_COLLECT_POLL_MS);
  }
  LOGF("[touch-collect] collected %d samples over %lums\n", count, millis() - collectStart);
  ledSetSolidImmediate(0);   // window closed -- strip off immediately

  bool alreadyConnected = (WiFi.status() == WL_CONNECTED);
  bool connected = alreadyConnected ||
      autoConnect(PRODUCT_NAME, WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI);
  if (!connected) {
    LOGLN("[touch-collect] WiFi unavailable -- trace NOT uploaded, discarded");
    WiFi.mode(WIFI_OFF);
    return;
  }

  String samplesJson;
  for (int i = 0; i < count; i++) {
    if (i) samplesJson += ',';
    samplesJson += '{'; samplesJson += "\"t\":"; samplesJson += sampleT[i];
    samplesJson += ",\"raw\":"; samplesJson += sampleRaw[i]; samplesJson += '}';
  }
  String body = String("{\"deviceId\":\"") + deviceId +
                "\",\"hwId\":\"" HW_ID "\",\"fwVersion\":\"" FW_VERSION "\"" +
                ",\"wakeCause\":" + String((int)wakeCause) +
                ",\"pollMs\":" + String((unsigned long)TOUCH_COLLECT_POLL_MS) +
                ",\"sampleCount\":" + String(count) +
                ",\"samples\":[" + samplesJson + "]" +
                // 3.7.8: tracker baseline/thresholds now, the registers the
                // sleeping touch FSM left, and the pre-sleep baseline +
                // threshold of the PREVIOUS sleep (see touch_sense.h).
                ",\"touchStats\":" + touchSenseStatsJson() + "}";

  bool ok = httpsPost(String(TOUCH_COLLECT_URL), body);
  LOGF("[touch-collect] upload %s\n", ok ? "OK" : "FAILED");
  WiFi.mode(WIFI_OFF);
}

// Sleeps this diagnostic build using TOUCH_COLLECT_WAKE_POLL_US as the
// ONLY wake source -- per explicit direction, touch wake is disabled
// entirely (a unit exhibiting constant false wake-ups shouldn't keep
// doing so just because it's now also instrumented), and the knob (ext1)
// wake is disabled too since this build never runs any UI that would
// respond to it. Mirrors goToSleep()'s LED-blank-and-hold + rail-drop
// sequencing exactly, minus the touchSleepWakeUpEnable()/ext1 calls.
static void goToSleepCollectMode() {
  LOGLN("[touch-collect] entering deep sleep (timer-only wake)");
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  gpio_hold_en((gpio_num_t)LED_PIN);
  gpio_deep_sleep_hold_en();

  // 3.7.15: plain switch-off (LOW, then released to INPUT); 3.7.13-3.7.14 ramped it down over 1 s.
  railOff();

  // 3.7.8: measure (not arm -- touch wake stays off in this build) the
  // pre-sleep baseline + wake threshold the normal firmware would use,
  // with the rail released the way normal deep sleep leaves it. Uploaded
  // as touchStats.sleepBase/sleepThr with the NEXT wake's trace.
  touchSenseArmSleepWake(false);

  esp_sleep_enable_timer_wakeup(TOUCH_COLLECT_WAKE_POLL_US);
  esp_deep_sleep_start();
}
#endif  // TOUCH_COLLECT_MODE

#if TOUCH_LIVE_MODE
// Interactive live touch-reading tool (see constants.h's TOUCH_LIVE_MODE
// block) -- knob-press-to-wake, live raw touchRead() printed to the OLED
// continuously, knob-press-again to sleep. Companion to TOUCH_COLLECT_MODE
// for a different question: real-time behavior under a human directly
// steering the session, not an unattended fixed-interval sample.

// Arms ONLY the knob (ext1) as a wake source -- no timer, no touch wake.
// Mirrors goToSleep()'s LED-blank-and-hold + rail-drop + ext1 arming
// exactly, minus touchSleepWakeUpEnable() and the timer.
static void goToSleepLiveMode() {
  LOGLN("[touch-live] entering deep sleep (knob-wake only)");
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  gpio_hold_en((gpio_num_t)LED_PIN);
  gpio_deep_sleep_hold_en();

  // 3.7.15: plain switch-off (LOW, then released to INPUT); 3.7.13-3.7.14 ramped it down over 1 s.
  railOff();

  // 3.7.8: measure (not arm -- this build wakes on the knob only) the
  // pre-sleep baseline + wake threshold the normal firmware would use, with
  // the rail released the way normal deep sleep leaves it. Logged as
  // "[touch] pre-sleep: ..." and shown again at the next session's boot.
  touchSenseArmSleepWake(false);

  // Same PIN_KNOB_BTN/ESP_EXT1_WAKEUP_ALL_LOW arming goToSleep() uses --
  // see that function's comment for why PIN_BACK_BTN can never join this
  // mask (GPIO5 has no RTC/wake capability on classic ESP32 at all).
  rtc_gpio_pullup_en((gpio_num_t)PIN_KNOB_BTN);
  rtc_gpio_pulldown_dis((gpio_num_t)PIN_KNOB_BTN);
  esp_err_t ext1Err = esp_sleep_enable_ext1_wakeup((1ULL << PIN_KNOB_BTN), ESP_EXT1_WAKEUP_ALL_LOW);
  if (ext1Err != ESP_OK) {
    LOGF("[touch-live] esp_sleep_enable_ext1_wakeup FAILED (err=%d) -- knob will NOT wake the device!\n", (int)ext1Err);
  }
  esp_deep_sleep_start();
}

// Runs while awake: powers the rail, brings up the OLED, then loops
// printing the live raw touchRead() value until the knob is pressed a
// second time. Never returns -- calls goToSleepLiveMode() itself and that
// call never returns either.
static void runLiveTouchSession() {
  railSoftOn();   // OLED sits on VCC_SW, same rail as SD/amp (3.7.13: soft start)

  OledConfig oledCfg;
  oledCfg.sdaPin       = I2C_SDA_PIN;
  oledCfg.sclPin       = I2C_SCL_PIN;
  oledCfg.i2cAddr      = OLED_ADDR;
  oledCfg.resetPin     = OLED_RESET_PIN;
  oledCfg.widthPx      = OLED_WIDTH;
  oledCfg.heightPx     = OLED_HEIGHT;
  oledCfg.rowCapPx     = OLED_ROW_CAP_PX;
  oledCfg.rowPadPx     = OLED_ROW_PAD_PX;
  oledCfg.smallFontHPx = OLED_SMALL_FONT_H_PX;
  oledCfg.scrollLingerMs = SCROLL_LINGER_MS;
  oledCfg.scrollStepMs   = SCROLL_STEP_MS;
  oledCfg.scrollStepPx   = SCROLL_STEP_PX;
  setupOled(oledCfg);
  screenOn();

  // Lamp lit solid at LAMP_COLOR so the encoder's brightness changes are
  // actually visible on the strip -- this build has no lampIdx/touch-cycle
  // concept of its own, just one fixed color the knob dims/brightens.
  setupLed();
  uint8_t brightnessPct = DEFAULT_BRIGHTNESS_PCT;
  ledSetBrightnessPct(brightnessPct);
  ledSetMode(LED_MODE_SOLID, LAMP_COLOR);
  ledTick();

  setupEncoder();
  // The very press that woke the device from ext1 deep sleep is still
  // physically down at this instant (that's what woke it) -- debounce
  // needs to see it released once before a SECOND real press can register
  // as the knobPressed() that ends this session, otherwise the same
  // physical press that started the session could immediately end it too.
  bool consumedWakePress = false;

  LOGLN("[touch-live] awake -- printing live touch readings until knob pressed again");
  LOGF("[touch-live] brightness %d%% -- turn the knob to adjust\n", brightnessPct);
  // 3.7.8: run the SAME detector the normal firmware uses, so the screen
  // shows what it decides (baseline, press threshold, pressed/released, a
  // press counter for the "20 taps = 20 steps" check), not just raw.
  touchSenseBegin(ESP_SLEEP_WAKEUP_EXT1);
  touchSenseArmNow();   // 3.7.28 (was touchSenseRebaseNow())
  uint32_t presses = 0;
  bool wasDown = false;
  uint32_t lastSampleMs = 0;
  uint32_t lastDrawMs = 0;
  while (true) {
    updateEncoderButtons();
    ledTick();

    uint32_t nowMs = millis();
    if (nowMs - lastSampleMs >= TOUCH_SAMPLE_MS) {
      lastSampleMs = nowMs;
      TouchEdges edges;
      bool down = touchSenseUpdate(&edges);
      presses += edges.presses;
      wasDown = down;
    }

    // Encoder turn -> live brightness control. Applies (and re-renders)
    // immediately via ledSetBrightnessPct() -- no separate "confirm" step,
    // matching the normal PLAYING-state volume-knob feel this project
    // already has elsewhere (just brightness instead of volume here).
    int delta = encoderConsumeDelta();
    if (delta != 0) {
      int pct = (int)brightnessPct + delta * BRIGHTNESS_STEP_PCT;
      if (pct < 0)   pct = 0;
      if (pct > 100) pct = 100;
      brightnessPct = (uint8_t)pct;
      ledSetBrightnessPct(brightnessPct);
      LOGF("[touch-live] brightness -> %d%%\n", brightnessPct);
    }

    if (!consumedWakePress) {
      // Wait for the physical release of the wake press before arming exit.
      if (!knobPressed()) {
        // knobPressed() only fires on a debounced press EVENT; the level
        // itself is what we actually need here, so poll digitalRead
        // directly to detect the release regardless of event edges.
        if (digitalRead(PIN_KNOB_BTN) == HIGH) consumedWakePress = true;
      }
    } else if (knobPressed()) {
      LOGLN("[touch-live] knob pressed again -- ending session");
      break;
    }

    uint32_t now = millis();
    if (now - lastDrawMs >= TOUCH_LIVE_REFRESH_MS) {
      lastDrawMs = now;
      TouchSenseStats ts = touchSenseStats();
      char rawStr[24], stateStr[24];
      snprintf(rawStr, sizeof(rawStr), "%lu / %lu", (unsigned long)ts.raw, (unsigned long)ts.baseline);
      snprintf(stateStr, sizeof(stateStr), "<%lu %s #%lu", (unsigned long)ts.pressThr,
               wasDown ? "DOWN" : "up", (unsigned long)presses);
      drawKeyValueScreen("Touch", "raw / base", rawStr, "press thr / n", stateStr);
      LOGF("[touch-live] raw=%lu base=%lu press<%lu release>=%lu down=%d presses=%lu bright=%d%%\n",
           (unsigned long)ts.raw, (unsigned long)ts.baseline, (unsigned long)ts.pressThr,
           (unsigned long)ts.releaseThr, (int)wasDown, (unsigned long)presses, brightnessPct);
    }
  }

  ledSetMode(LED_MODE_OFF);
  ledTick();
  screenOff();
  goToSleepLiveMode();  // never returns
}
#endif  // TOUCH_LIVE_MODE

static char _dlLabel[CAT_LABEL_LEN] = "";   // 3.7.52: UTF-8 title (was 64)
static bool _anyDownloadThisPoll = false;

// 3.7.23: download LED scans driven by BYTES, not the integer percent (Zvika
// 2026-11-02: the purple scan barely moved on a big tale -- it sat at
// percent*LED_COUNT/100, one pixel per 6 %). The scan now advances one pixel
// per DL_LED_STEP_BYTES received, at most once per DL_LED_MIN_INTERVAL_MS
// (20 Hz on the 13-pixel strip: a lap in 0.65 s at full speed), so every chunk
// -- sub-percent included -- can move it while a fast link can't make it
// refresh the strip more often. The OLED percent text redraws only when the
// integer percent changes (one I2C frame per percent, as before).
// Time spent in the strip refresh is measured (led_us) and logged per sync
// as ev=dl, next to the transfer time, so the download-speed cost is a
// number, not a guess.
struct DlScan {
  uint32_t color = 0;
  uint8_t  width = 1;
  uint32_t step = 0;          // next scan position (wraps in ledScanMultiStep)
  uint32_t lastBytes = 0;     // bytes at the previous step
  uint32_t lastStepMs = 0;
  int      lastPct = -2;      // OLED dedupe
  // per-sync (content) / per-OTA (firmware) totals for ev=dl
  uint32_t steps = 0, ledUs = 0, ledMaxUs = 0, oledDraws = 0;
  uint32_t files = 0, bytes = 0, ms = 0;
  // 3.7.53: Range resumes, fresh signed URLs used, trackUrl requests / failures
  uint32_t resumes = 0, refreshes = 0, urlFetches = 0, urlFails = 0;
};
static DlScan dlContent, dlFirmware;

static void dlScanStart(DlScan &s, uint32_t color, uint8_t width) {
  s.color = color; s.width = width;
  s.lastBytes = 0; s.lastPct = -2;
  s.lastStepMs = millis();
  uint32_t t0 = micros();
  ledScanMultiStep(s.color, s.step, s.width);   // first frame: the scan is visible at once
  uint32_t dt = micros() - t0;
  s.ledUs += dt; if (dt > s.ledMaxUs) s.ledMaxUs = dt;
}

// Called on every received chunk. Cheap when it doesn't step (two compares).
static void dlScanBytes(DlScan &s, uint32_t bytes) {
  if (bytes - s.lastBytes < DL_LED_STEP_BYTES) return;
  uint32_t now = millis();
  if (now - s.lastStepMs < DL_LED_MIN_INTERVAL_MS) return;
  s.lastBytes = bytes;
  s.lastStepMs = now;
  uint32_t t0 = micros();
  ledScanMultiStep(s.color, ++s.step, s.width);
  uint32_t dt = micros() - t0;
  s.ledUs += dt; if (dt > s.ledMaxUs) s.ledMaxUs = dt;
  s.steps++;
}

// ev=dl: sub 0 = this sync's tale downloads (led_steps 0 = screen off, no scan:
// the no-LED baseline), 1 = a firmware download (recorded before the reboot; the RTC ring
// survives it). led_cost_x100 = led_us per ms of transfer in 0.01 % units.
static void logDlPerf(uint8_t kind, const DlScan &s) {
  if (!s.files && !s.urlFetches && !s.resumes) return;   // 3.7.53: also a sync whose downloads only failed
  uint32_t kbps = s.ms ? (uint32_t)((uint64_t)s.bytes * 1000 / 1024 / s.ms) : 0;
  uint32_t ledPm = s.ms ? (uint32_t)((uint64_t)s.ledUs * 10 / s.ms) : 0;   // us/ms*10 = 0.01 % units
  int32_t v[] = {(int32_t)s.files, (int32_t)(s.bytes / 1024), (int32_t)s.ms, (int32_t)kbps,
                 (int32_t)s.steps, (int32_t)s.ledUs, (int32_t)s.ledMaxUs, (int32_t)s.oledDraws,
                 (int32_t)ledPm, DL_LED_STEP_BYTES, DL_LED_MIN_INTERVAL_MS,
                 (int32_t)s.resumes, (int32_t)s.refreshes, (int32_t)s.urlFails};   // 3.7.53: +3 (RL_MAX_VALUES 14)
  remoteLogAdd(RL_DL, kind, 0, v, sizeof(v) / sizeof(*v));
  LOGF("[dl] perf %s: %lu file(s) %lu KB in %lu ms (%lu KB/s), LED %lu steps %lu us (max %lu, %lu.%02lu %%), OLED %lu draws\n",
       kind ? "firmware" : "tales", (unsigned long)s.files, (unsigned long)(s.bytes / 1024),
       (unsigned long)s.ms, (unsigned long)kbps, (unsigned long)s.steps, (unsigned long)s.ledUs,
       (unsigned long)s.ledMaxUs, (unsigned long)(ledPm / 100), (unsigned long)(ledPm % 100),
       (unsigned long)s.oledDraws);
}

static void _dlProgressCb(int pct, uint32_t bytes) {
  if (pct == -1 && bytes == 0) {
    // start of one tale: OLED at 0 %, purple single-pixel scan (matches old
    // TaleLight / TalkieClockie's sync-cue colour), position carried over
    // from the previous tale so it keeps moving rather than jumping home.
    drawProgress("Downloading", _dlLabel, 0);
    dlContent.oledDraws++;
    dlScanStart(dlContent, COLOR_SYNC_PURPLE, 1);
    dlContent.lastPct = 0;
    _anyDownloadThisPoll = true;
    return;
  }
  dlScanBytes(dlContent, bytes);
  if (pct >= 0 && pct != dlContent.lastPct) {
    dlContent.lastPct = pct;
    drawProgress("Downloading", _dlLabel, pct);
    dlContent.oledDraws++;
  }
}

static bool portalUsed = false;

// ota_util's onStart callback: fires once, right before the download begins.
static void onFirmwareUpdateStart() {
  dlFirmware = DlScan();
  dlScanStart(dlFirmware, COLOR_SYNC_ORANGE, 4);
}

// 3.7.23: ota-util v1.5.0 byte callback -- after every chunk handed to
// Update (<= 2 KB): drives the orange 4-pixel scan by bytes (same pacing as
// the tale download) and times the transfer for ev=dl.
static uint32_t fwFirstByteMs = 0;
static void onFirmwareUpdateBytes(uint32_t got, uint32_t total) {
  (void)total;
  uint32_t now = millis();
  if (!fwFirstByteMs) fwFirstByteMs = now ? now : 1;
  dlFirmware.bytes = got;
  dlFirmware.ms = now - fwFirstByteMs;
  dlScanBytes(dlFirmware, got);
}

// ota_util's onProgress callback: fires once per distinct percent (0-100),
// already deduplicated by the library. 3.7.23: OLED only -- the LED scan
// moved to onFirmwareUpdateBytes (it used to step once per percent here).
//
// 3.7.17: the second line is the version line ("3.7.16 -> 3.7.17", built by
// checkFirmwareUpdate()). drawProgress() already prints the percent on its
// own line, so passing "NN%" as the title showed the percent twice.
static char firmwareUpdateLine[28] = "";
static void onFirmwareUpdateProgress(int pct) {
  drawProgress("Firmware update", firmwareUpdateLine, pct);
  dlFirmware.oledDraws++;
}

// ota_util's onDone: download + flash + verify all OK, reboot follows.
// The ev=dl firmware record goes into the RTC ring (survives the reset) and
// uploads with the new firmware's next sync.
static void onFirmwareUpdateDone() {
  dlFirmware.files = 1;
  logDlPerf(1, dlFirmware);
}

// OTA: ask the server for a newer targeted firmware and apply it. Reboots on
// success -- this function only returns when there is no (working) update.
// Runs at the end of a poll, after messages synced, so a failing update
// can't starve content. WiFi must be connected.
//
// Only ever called from an interactive (manual) sync now -- the background
// timer-wake poll (hourly until 3.7.17, daily at 02:00 since 3.7.18) never
// checks for firmware updates
// (see pollAndSync's call site). A manual sync (hold-to-sync gesture, or
// cold boot) is the only path a firmware update can arrive on.
// "Just OTA-updated" flag: set right before the flash write starts; checked
// once in setup()'s default/cold-boot case so the fresh firmware doesn't
// immediately redo the sync it had literally just finished seconds earlier
// before triggering the update.
//
// 3.7.14: kept in NVS. FW <= 3.7.13 kept it in RTC_DATA_ATTR, which the
// bootloader RE-LOADS from the image on every non-deep-sleep reset --
// including the software reset after an OTA -- so it always read false and
// every OTA was followed by a second full interactive sync (3.7.13's remote
// log: 3.7.12 synced + updated, then the 3.7.13 boot with reset_reason=3 ran
// ev=sync interactive=1 and a cal with trigger=sync instead of boot_ota).
// RTC_NOINIT would survive the reset but not a layout change between the old
// and new image; NVS survives both. Only honoured after a software reset, so
// a power cycle in between still syncs.
static const char *OTA_FLAG_NS = "tlota";
static void setJustOtaUpdated(bool on) {
  Preferences p;
  if (!p.begin(OTA_FLAG_NS, false)) return;
  if (on) p.putBool("just", true);
  else    p.remove("just");
  p.end();
}
// Reads AND clears the flag (one boot only).
static bool consumeJustOtaUpdated() {
  Preferences p;
  bool v = false;
  if (p.begin(OTA_FLAG_NS, false)) {
    v = p.getBool("just", false);
    if (v) p.remove("just");
    p.end();
  }
  return v && esp_reset_reason() == ESP_RST_SW;
}

// 3.7.19: one ev=fwchk remote-log record per firmware check outcome.
static void logFwCheck(FwCheckResult result, const char *offered, int httpCode, uint32_t checkMs,
                       bool shown, int otaStage = 0, int otaCode = 0) {
  int32_t v[] = {fwVersionCode(FW_VERSION), offered ? fwVersionCode(offered) : 0, (int32_t)httpCode,
                 (int32_t)checkMs, shown ? 1 : 0, (int32_t)otaStage, (int32_t)otaCode};
  // ota_stage/ota_code only mean something on update_failed.
  uint8_t n = result == FWCHK_UPDATE_FAILED ? 7 : 5;
  remoteLogAdd(RL_FWCHK, result, 0, v, n);
}

// 3.7.19: the end-of-check version screen ("Firmware 3.7.19" / "up to date"
// or "check failed"). Only when the screen is already on (interactive sync);
// the caller holds it for FW_VERSION_SCREEN_MS while the remote log uploads.
static uint32_t showFirmwareVersionScreen(bool checkOk) {
  if (!oledIsOn()) return 0;
  drawText("Firmware " FW_VERSION, checkOk ? "up to date" : "check failed");
  uint32_t t = millis();
  return t ? t : 1;   // 0 means "not shown"
}

// Returns millis() when the version screen went up (the caller holds it
// FW_VERSION_SCREEN_MS in total), or 0 if it wasn't shown.
static uint32_t checkFirmwareUpdate() {
  ledFadeToBlocking(COLOR_SYNC_ORANGE, 200);
  if (oledIsOn()) drawText("Checking for", "firmware update...");
  uint32_t t0 = millis();

  String body;
  if (!httpsGet(String(API_BASE) + "/checkUpdate?deviceId=" + deviceId +
                "&version=" FW_VERSION "&hwId=" HW_ID, body)) {
    LOGF("OTA: check failed (http %d) -- running %s\n", lastHttp.code, FW_VERSION);
    uint32_t shown = showFirmwareVersionScreen(false);
    logFwCheck(FWCHK_CHECK_FAILED, nullptr, lastHttp.code, millis() - t0, shown != 0);
    return shown;
  }
  int httpCode = lastHttp.code;

  DynamicJsonDocument doc(512);
  if (deserializeJson(doc, body)) {
    LOGF("OTA: check reply not JSON -- running %s\n", FW_VERSION);
    uint32_t shown = showFirmwareVersionScreen(false);
    logFwCheck(FWCHK_BAD_REPLY, nullptr, httpCode, millis() - t0, shown != 0);
    return shown;
  }
  if (!(doc["updateAvailable"] | false)) {
    LOGF("OTA: up to date (%s)\n", FW_VERSION);
    uint32_t shown = showFirmwareVersionScreen(true);
    logFwCheck(FWCHK_UP_TO_DATE, nullptr, httpCode, millis() - t0, shown != 0);
    return shown;
  }
  const char* ver = doc["version"] | "";
  String url = doc["url"] | "";
  if (!url.length()) {
    LOGF("OTA: update %s offered without a url -- running %s\n", ver, FW_VERSION);
    uint32_t shown = showFirmwareVersionScreen(false);
    logFwCheck(FWCHK_BAD_REPLY, ver, httpCode, millis() - t0, shown != 0);
    return shown;
  }

  LOGF("OTA: %s -> %s\n", FW_VERSION, ver);
  screenOn();
  snprintf(firmwareUpdateLine, sizeof(firmwareUpdateLine), "%s -> %s", FW_VERSION, ver);
  drawText("Firmware update", firmwareUpdateLine);

  // 3.7.19: record + upload "updating" before the download -- a successful
  // OTA reboots inside the library, so this is the old firmware's last word.
  logFwCheck(FWCHK_UPDATING, ver, httpCode, millis() - t0, false);
  crashStage(CS_SYNC_RLOG);
  remoteLogSync(true);
  crashStage(CS_SYNC_OTA);

  // Content was already synced by this very call's caller (pollAndSync)
  // moments ago -- set before the flash write so the post-reboot cold
  // boot can skip redoing that sync from scratch.
  setJustOtaUpdated(true);

  // 3.7.9: give the download the whole heap this board has (no PSRAM).
  // setupAudio()'s warmup keeps the I2S driver's DMA buffers
  // (I2S_DMA_BUF_COUNT * I2S_DMA_BUF_LEN * 4 = 32 KB) plus the Helix decoder
  // (~23 KB) allocated for the whole wake, competing with TLS + lwIP + WiFi
  // RX buffers during the OTA download. Release them first; playback brings
  // them back lazily if the update fails and the device keeps running.
  releaseAudio();
  LOG_HEAP("ota-start");

  fwFirstByteMs = 0;
  otaSetByteProgress(onFirmwareUpdateBytes);   // 3.7.23: ota-util v1.5.0
  otaUpdateFromUrl(url.c_str(), onFirmwareUpdateStart, onFirmwareUpdateProgress, onFirmwareUpdateDone);
  dlFirmware.files = 1;
  logDlPerf(1, dlFirmware);   // failed OTA: same record, next to ev=fwchk update_failed
  // Reached only on failure (success reboots inside the library) --
  // undo the flag since no reboot is actually coming.
  setJustOtaUpdated(false);

  // Show WHY on the OLED (and serial), so the next field failure names its
  // own cause instead of a bare "Update failed". Held 10 s so it can be read
  // or photographed. Lines are 21 chars (6x8 font).
  const OtaResult& r = otaLastResult();
  LOGF("OTA: FAILED stage=%s code=%d msg='%s' bytes=%u/%u resumes=%u md5=%d minHeap=%u in %lums\n",
       otaStageName(r.stage), r.code, r.msg, (unsigned)r.bytes, (unsigned)r.total,
       (unsigned)r.resumes, (int)r.md5Checked, (unsigned)r.minFreeHeap, (unsigned long)r.elapsedMs);
  LOG_HEAP("ota-failed");
  logFwCheck(FWCHK_UPDATE_FAILED, ver, httpCode, millis() - t0, false, (int)r.stage, r.code);
  char l1[24], l2[24], l3[24], l4[24];
  snprintf(l1, sizeof(l1), "%s %d r%u h%uk", otaStageName(r.stage), r.code,
           (unsigned)r.resumes, (unsigned)(r.minFreeHeap / 1024));
  snprintf(l2, sizeof(l2), "%.21s", r.msg);
  snprintf(l3, sizeof(l3), "%.21s", strlen(r.msg) > 21 ? r.msg + 21 : "");
  snprintf(l4, sizeof(l4), "%u/%u", (unsigned)r.bytes, (unsigned)r.total);
  screenOn();
  drawKeyValueScreen("Update failed", l1, l2, l3, l4);
  delay(10000);
  return 0;
}

// 3.7.13: one remote-log ev=sync record per sync (3.7.12 only uploaded after a
// SUCCESSFUL deviceState, so a failing sync -- the OLED's "Server error" --
// never showed up remotely). Failure exits record it and try to upload right
// away while WiFi is still up (the debug-log host is a different service);
// if that fails too, the record stays in the RTC ring for the next sync.
// 3.7.14: what started the sync, in ev=sync "trigger" (remote_log.cpp).
enum SyncTrigger : uint8_t { SYNC_TRIGGER_TIMER = 0, SYNC_TRIGGER_HOLD, SYNC_TRIGGER_COLD_BOOT,
                             SYNC_TRIGGER_SILENT,      // 3.7.31: the hourly silent content sync
                             SYNC_TRIGGER_ACTIVATED }; // 3.7.46: right after "Activated!"
static SyncTrigger syncTrigger = SYNC_TRIGGER_COLD_BOOT;   // set by the caller right before pollAndSync()
// 3.7.18: time() at the end of the last sync attempt (any trigger, OK or
// not); 0 = unknown (reloaded by every reset). 3.7.31: feeds the hourly
// spacing (HOURLY_SYNC_SPACING_S) in planSyncSleep() / classifyTimerWake().
static RTC_DATA_ATTR uint32_t rtcSyncTryTs = 0;
// 3.7.31: the same, FULL syncs only (02:00 timer, catch-up, hold-to-sync,
// cold boot, post-OTA) -- the missed-night catch-up in planSleep() is about
// the firmware-checking sync, which a silent hourly one doesn't replace.
static RTC_DATA_ATTR uint32_t rtcFullSyncTryTs = 0;
// 3.7.31: the plan of the sleep that is running: target instant + what the
// timer wake at it does (SyncKind). Read by setup() on a timer wake
// (classifyTimerWake()); 0 = unknown.
static RTC_DATA_ATTR uint32_t rtcWakeTarget = 0;
static RTC_DATA_ATTR uint8_t  rtcWakeKind = SYNC_KIND_FULL;
// 3.7.31: resting cell (mV) at the last reading (start of a wake, before the
// rail); 0 = none since reset. Below HOURLY_SYNC_MIN_MV the next plans have
// no hourly slots.
static RTC_DATA_ATTR uint16_t rtcLastBattMv = 0;
// 3.7.57: time() the armed timer wake was planned for (every sleep, set in
// planTimerWakeUs()), so a digital-input RELEASE wake sleeps out the same plan
// (releaseWakeSleep(); rtcWakeTarget / rtcWakeKind are left as they were).
static RTC_DATA_ATTR int64_t rtcSleepUntilS = 0;
// 3.7.31: this wake is an hourly silent sync (set in setup() from the timer
// wake's plan). Silent = no OLED, no strip (led_util silent mode), no audio.
static bool silentSync = false;
struct SyncDiag { uint32_t t0, heapFree, heapLargest; bool audioReleased, interactive; };
static SyncDiag syncDiag = {0, 0, 0, false, false};

enum SyncResult : uint8_t { SYNC_OK = 0, SYNC_NO_WIFI, SYNC_HTTP_FAILED, SYNC_JSON_ERROR, SYNC_NO_TRACKS,
                           SYNC_ABORTED };   // 3.7.32: background sync stopped by user input
// 3.7.32: pollAndSyncCore() return value of an aborted background sync.
#define SYNC_RC_ABORTED (-2)

static void logSync(SyncResult result, CrashStage stage, int newTracks) {
  int32_t v[] = {lastHttp.code, lastHttp.tlsErr, (int32_t)syncDiag.heapFree, (int32_t)syncDiag.heapLargest,
                 (int32_t)lastHttp.largestBefore, (int32_t)(millis() - syncDiag.t0),
                 WiFi.status() == WL_CONNECTED ? (int32_t)WiFi.RSSI() : 0,
                 wifiConnectLeaseWasCached() ? 1 : 0, syncDiag.interactive ? 1 : 0, lastHttp.attempts,
                 syncDiag.audioReleased ? 1 : 0, newTracks, (int32_t)syncTrigger};
  remoteLogAdd(RL_SYNC, result, stage, v, sizeof(v) / sizeof(*v));
}

static void syncFailed(SyncResult result, CrashStage stage, bool interactive) {
  LOGF("sync: FAILED result=%u stage=%s http=%d tls=%d attempts=%u largestBefore=%u\n", result,
       crashStageName(stage), lastHttp.code, lastHttp.tlsErr, lastHttp.attempts,
       (unsigned)lastHttp.largestBefore);
  logSync(result, stage, 0);
  if (WiFi.status() == WL_CONNECTED) {
    crashStage(CS_SYNC_RLOG);
    { TouchLock lk; touchSenseLogStats(); }   // 3.7.31: lock (silent-sync monitor)
    remoteLogSync(interactive);
  }
}

// 3.7.21: an interactive sync runs the firmware check even when deviceState
// failed (401 activation/signature required, server error, bad JSON), so a
// light that can't sync can still be cured by an update. Up to 3.7.20 every
// such failure returned before the check (a 401 would have stranded it).
// checkUpdate is never refused by the server, signed or not.
static void fwCheckAfterFailedSync(bool interactive) {
  if (!interactive || WiFi.status() != WL_CONNECTED) return;
  gSyncAbort.enter(SPH_FIRMWARE);   // 3.7.32: never aborted
  crashStage(CS_SYNC_OTA);
  uint32_t fwScreenAt = checkFirmwareUpdate();   // reboots if an update is found
  crashStage(CS_SYNC_RLOG);
  remoteLogSync(interactive);
  if (fwScreenAt) {
    while (millis() - fwScreenAt < FW_VERSION_SCREEN_MS) delay(10);
  }
}

// 3.7.21: one ev=auth record per sync (after deviceState).
static void logAuth(int dsCode) {
  const DeviceAuthDiag& d = deviceAuthDiag();
  uint8_t flags = (d.keyReady ? 1 : 0) | (d.keyNew ? 2 : 0) | (deviceAuthCode()[0] ? 4 : 0) | sAuth401Flags;
  int32_t v[] = {dsCode, d.selfTest, d.signMs, d.signMaxMs, d.clockSets, d.lastSkewS,
                 lastHttp.tlsErr, (int32_t)lastHttp.largestBefore};
  remoteLogAdd(RL_AUTH, (uint8_t)deviceAuthState(), flags, v, sizeof(v) / sizeof(*v));
  LOGF("[auth] state=%u ds=%d key=%s%s selftest=%u sign=%u/%ums clockSets=%u code=%s\n",
       (unsigned)deviceAuthState(), dsCode, d.keyReady ? deviceAuthKid() : "-", d.keyNew ? " (new)" : "",
       d.selfTest, d.signMs, d.signMaxMs, d.clockSets, deviceAuthCode()[0] ? deviceAuthCode() : "-");
  deviceAuthDiagResetSync();
}

// ── 3.7.20: streaming deviceState ──────────────────────────────────────────
// ByteSource over the HTTP body: 256 B reads from the TLS stream, bounded by
// Content-Length when the server sends one, DS_STREAM_IDLE_MS stall timeout.
// A cut-off body ends in -1 -> the parser reports DS_JSON_ERROR -> no prune.
class HttpByteSource : public ByteSource {
 public:
  HttpByteSource(HTTPClient& http) : http_(http), s_(http.getStreamPtr()), remaining_(http.getSize()) {}
  int read() override {
    if (pos_ >= len_ && !fill()) return -1;
    return buf_[pos_++];
  }
  size_t readBytes(char* b, size_t n) override {
    size_t k = 0;
    while (k < n) { int c = read(); if (c < 0) break; b[k++] = (char)c; }
    return k;
  }
  bool timedOut = false;
 private:
  bool fill() {
    if (!s_ || remaining_ == 0) return false;
    uint32_t t0 = millis();
    for (;;) {
      int a = s_->available();
      if (a > 0) {
        int want = a < (int)sizeof(buf_) ? a : (int)sizeof(buf_);
        if (remaining_ > 0 && want > remaining_) want = remaining_;
        int r = s_->read(buf_, want);
        if (r > 0) {
          len_ = (uint16_t)r; pos_ = 0;
          if (remaining_ > 0) remaining_ -= r;
          return true;
        }
      } else if (!http_.connected()) {
        return false;
      }
      if (gSyncAbort.requested()) return false;   // 3.7.32: end the body now (-> DS_JSON_ERROR, no prune)
      if (millis() - t0 > DS_STREAM_IDLE_MS) { timedOut = true; return false; }
      delay(1);
    }
  }
  HTTPClient& http_;
  WiFiClient* s_;
  int32_t remaining_;   // -1 = unknown (read until close)
  uint8_t buf_[256];
  uint16_t len_ = 0, pos_ = 0;
};

struct CatSyncDiag {
  DsConfig cfg;
  DsStats  st;
  DsResult res;
  bool     parsed;           // the sink ran (200 received)
  uint32_t parseMs;
  uint32_t largestMinParse;  // smallest largest-free-block seen during the parse
  uint32_t largestPreDs, freePostParse, largestPostParse;
  int32_t  largestPreDl;     // -1 = nothing downloaded
};
static CatSyncDiag catDiag;

static void dsTrack(const SrvTrack& t, void* vctx) {
  CatSyncDiag* d = (CatSyncDiag*)vctx;
  catSyncUpsert(t);
  if ((d->st.elements & 15) == 0) {
    uint32_t l = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (l < d->largestMinParse) d->largestMinParse = l;
  }
  if ((d->st.elements & 63) == 63) delay(1);   // let other tasks run on a long list
}

static void dsSink(HTTPClient& http, void* vctx) {
  CatSyncDiag* d = (CatSyncDiag*)vctx;
  uint32_t t0 = millis();
  HttpByteSource hsrc(http);
  // 3.7.32: an abort ends the body at once: the parser then reports
  // DS_JSON_ERROR, so nothing is pruned and no setting is applied.
  AbortableSource src(hsrc, &gSyncAbort);
  d->largestMinParse = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  d->res = dsParseStream(src, d->cfg, dsTrack, d, &d->st);
  d->parsed = true;
  d->parseMs = millis() - t0;
  LOGF("[cat] deviceState: %s, %u B, %u element(s), pool max %u B, %lu ms%s\n",
       d->res == DS_OK ? "ok" : (d->res == DS_NO_TRACKS ? "NO tracks array" : "JSON ERROR"),
       (unsigned)d->st.bytes, (unsigned)d->st.elements, (unsigned)d->st.maxDocBytes,
       (unsigned long)d->parseMs, hsrc.timedOut ? " (stream stalled)" : (src.cut() ? " (ABORTED)" : ""));
}

static void logCat(CatLogResult result, uint8_t flags) {
  int32_t v[] = {catCount(), catViewCount(), (int32_t)syncDiag.heapFree, (int32_t)syncDiag.heapLargest,
                 (int32_t)catDiag.largestPreDs, (int32_t)catDiag.largestMinParse,
                 (int32_t)catDiag.freePostParse, (int32_t)catDiag.largestPostParse, catDiag.largestPreDl,
                 (int32_t)catDiag.parseMs, catSyncStats.srvTracks, catSyncStats.pruned, catSyncStats.pending,
                 (int32_t)browseMaxMs};
  remoteLogAdd(RL_CAT, result, flags, v, sizeof(v) / sizeof(*v));
  LOGF("[cat] tales=%d view=%d heap start %u/%u, pre-ds largest %u, parse min largest %u, post-parse %u/%u, "
       "pre-dl largest %ld | srv=%u added=%u upd=%u dup=%u stub=%u full=%u pruned=%u pending=%u\n",
       catCount(), catViewCount(), (unsigned)syncDiag.heapFree, (unsigned)syncDiag.heapLargest,
       (unsigned)catDiag.largestPreDs, (unsigned)catDiag.largestMinParse, (unsigned)catDiag.freePostParse,
       (unsigned)catDiag.largestPostParse, (long)catDiag.largestPreDl, catSyncStats.srvTracks,
       catSyncStats.added, catSyncStats.updated, catSyncStats.duplicates, catSyncStats.ignored,
       catSyncStats.full, catSyncStats.pruned, catSyncStats.pending);
  browseMaxMs = 0;
}

// 3.7.32: the exit of a background sync stopped by user input at a safe
// point (sync_abort.h). The caller has already closed the catalog session as
// the phase needs (no prune, no settings unless complete). Wi-Fi is left as
// it is: runBackgroundSync() turns it off right after the wake action, so the
// user isn't kept waiting for the driver to stop. Not uploaded now (the
// ev=sync record goes up with the next sync).
static int syncAborted(CrashStage stage, int newCount) {
  gSyncAbort.stopped(millis());
  LOGF("[abort] background sync stopped at %s (input during %s), %lu ms after the input; %d new tale(s) kept\n",
       syncPhaseName(gSyncAbort.stopPhase()), syncPhaseName(gSyncAbort.requestPhase()),
       (unsigned long)gSyncAbort.latencyMs(), newCount);
  logSync(SYNC_ABORTED, stage, newCount);
  if (newCount > 0) setUnseen(true);
  buildView();
  return SYNC_RC_ABORTED;
}

// 3.7.32: one pending tale through downloadTrack() (sync_abort.cpp
// catDownloadPending() walks the list and keeps the catalog rules).
struct DlCtx { bool showUi; uint64_t *freeB; };

// 3.7.53: a FRESH signed audio URL for one of this light's tales
// (the one from deviceState expired or was refused mid-download). Signed GET
// /trackUrl (the server answers only this light's own, live tales); runs
// between two download requests, never next to a second TLS session.
static bool fetchTrackUrl(const char *trackId, char *out, size_t cap, void *ctx) {
  (void)ctx;
  dlContent.urlFetches++;
  String body;
  if (!httpsGet(String(API_BASE) + "/trackUrl?deviceId=" + deviceId + "&trackId=" + trackId, body)) {
    LOGF("[dl] trackUrl %s: http %d\n", trackId, lastHttp.code);
    dlContent.urlFails++;
    return false;
  }
  DynamicJsonDocument doc(TRACK_URL_JSON_BYTES);
  const char *url = nullptr;
  if (!deserializeJson(doc, body)) url = doc["url"] | (const char *)nullptr;
  if (!url || strncmp(url, "https://", 8) != 0 || strlen(url) + 1 > cap) {
    LOGF("[dl] trackUrl %s: bad answer (%u bytes)\n", trackId, (unsigned)body.length());
    dlContent.urlFails++;
    return false;
  }
  memcpy(out, url, strlen(url) + 1);
  return true;
}

static DlOutcome dlOne(int slot, const TrackMeta &m, const char *url, void *vctx) {
  (void)slot;
  DlCtx *c = (DlCtx *)vctx;
  titleClean(_dlLabel, sizeof(_dlLabel), m.label);   // 3.7.52: UTF-8
  bool sdFull = false;
  bool ok = downloadTrack(url, m.trackId, c->showUi ? _dlProgressCb : nullptr, c->freeB, &sdFull,
                          gSyncAbort.abortable() ? syncAbortRequested : nullptr, fetchTrackUrl, nullptr);
  dlContent.resumes += downloadLastStats().resumes;
  dlContent.refreshes += downloadLastStats().refreshes;
  if (ok) {
    // 3.7.23 ev=dl: transfer totals (also without the scan, as a baseline)
    dlContent.files++; dlContent.bytes += downloadLastBytes(); dlContent.ms += downloadLastBodyMs();
    return DLO_OK;
  }
  if (downloadLastAborted()) return DLO_ABORTED;
  if (sdFull) return DLO_SD_FULL;
  LOGF("Download failed: %s\n", m.trackId);
  return DLO_FAILED;
}

// 3.7.42: the server said twice that the admin deleted this light
// (deleted_reset.h): wipe what made it THAT device and restart as a new one.
// Erased: tales + catalog (/messages), /config/device.json, NVS "tl" (owner
// settings: brightness/volume/timeouts, touch input + sensitivity, screen
// rotation, unseen flag), "tlauth" (the device key: the next sync makes a new
// one, which the server sees as a new device -> activation code), "tlota".
// Kept: Wi-Fi credentials (so it re-registers without the portal), the touch
// calibration and crystal state (facts about this board), the debug-log state,
// every non-TaleLight file on the card. RTC state is reset by the restart.
[[noreturn]] static void resetAsNewDevice(int dsCode, uint32_t gapMs) {
  LOGF("[deleted] CONFIRMED twice (%lu ms apart): this light was deleted -- wiping and restarting as a new device\n",
       (unsigned long)gapMs);
  screenOn();
  drawText("Device removed", "resetting...");
  ledSetSolidImmediate(0);   // strip off: nothing of the old light stays on
  const int tales = catCount();
  catSyncAbort();
  catPendingClose();
  catEnd();   // close the catalog's open handles before its files go
  TlWipeStats ws = {};
  if (sdReady()) ws = tlWipeTaleLightFiles(SD_MOUNT_POINT);
  bool nvsOk = true;
  {
    prefs.end();   // the global "tl" handle, in case it is open
    Preferences p;
    for (const char *ns : {"tl", "tlauth", "tlota"}) {
      if (p.begin(ns, false)) { if (!p.clear()) nvsOk = false; p.end(); }
    }
  }
  // 3.7.45: "needs activation" is stored (NVS "tlact"), so every boot of the
  // new device -- even one without Wi-Fi -- shows the activation screen.
  deviceAuthMarkWiped();
  LOGF("[deleted] wiped: %d tale(s), %u file(s), %u dir(s), %u failed, %u refused; NVS %s\n", tales, ws.files,
       ws.dirs, ws.failed, ws.refused, nvsOk ? "cleared" : "clear FAILED");
  int32_t v[] = {dsCode, (int32_t)gapMs, tales, ws.files, ws.dirs, ws.failed, ws.refused, nvsOk ? 1 : 0};
  remoteLogAdd(RL_DELETED, DEL_LOG_WIPED, 0, v, sizeof(v) / sizeof(*v));
  remoteLogSync(true);   // Wi-Fi is still up (no-op unless _log.enabled); the ring also survives the restart
  delay(1500);
  ESP.restart();
  while (true) delay(1000);
}

// ── 3.7.62: charge sense setting from the sync, report to the server ───────
// Charge sense OFF -> at once (no more GPIO15 reads, LEDs back to normal, the
// normal sleep timing). ON -> from the next wake/boot: GPIO15 has been the
// touch driver's pad since this boot's touchSenseBegin() (charge sense was
// off then), so it is only taken over at a boot that never touches it.
static void chgDeactivate(const char *why, uint8_t detail) {
  if (!gChgActive) return;
  LOGF("[chg] charge sense OFF now: %s\n", why);
  gChgActive = false;
  sChgDormant = false;
  sChgReapplyAtMs = 0;
  chgLog(CHGL_OFF, detail);
  if (appState != PLAYING) applyLeds();
}

static void applyChargeSenseFromSync(const DsConfig &c) {
  if (!c.hasChargeSense || c.chargeSense == gChgCfg) return;
  gChgCfg = c.chargeSense;
  prefs.begin("tl", false);
  prefs.putUChar("chgs", gChgCfg ? 1 : 0);
  prefs.end();
  if (!gChgCfg) chgDeactivate("turned off in the admin console", 2);
  else LOGF("[cfg] chargeSense on (saved) -- %s\n", tinTargetCfg().mode == TIN_DIGITAL ? "active from the light's next wake"
                                                    : "but touchInput is capacitive: stays off (GPIO15 = touch pad)");
}

// deviceState query (signed like the rest): "&charge=charging&vbat=4123"
// while charge sense is active, "" otherwise (older servers ignore it).
static const char *chgReportParam() {
  static char buf[48];
  if (!gChgActive) return "";
  snprintf(buf, sizeof(buf), "&charge=%s&vbat=%u", chargeStateName(gChg.state()),
           (unsigned)(gChg.filteredMv() ? gChg.filteredMv() : rtcLastBattMv));
  return buf;
}

static int pollAndSyncCore(bool interactive) {
  LOG_HEAP("sync-start");   // one-off diagnostic, see log_util.h's LOG_HEAP comment
  sSyncNoWifi = false;      // 3.7.46
  sSyncAuthNoCode = false;  // 3.7.49
  sAuth401Flags = 0;
  lastHttp = {0, 0, 0, 0, false, false, false};
  syncDiag.t0 = millis();
  syncDiag.interactive = interactive;
  syncDiag.heapFree = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  syncDiag.heapLargest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  crashStage(CS_SYNC_WIFI);
  bool showUi = interactive && oledIsOn();
  _anyDownloadThisPoll = false;
  // Consumed once, right here, regardless of which branch below actually
  // runs -- otherwise a hold-to-sync that finds WiFi already connected
  // (skips the block that would normally consume it) leaves this true and
  // wrongly skips the blue fade-in on some later, unrelated sync.
  bool skipBlueFadeIn = ledAlreadyBlueFromHold;
  ledAlreadyBlueFromHold = false;
  // 3.7.32: input that came before the sync started (the touch ring holds the
  // samples from the rail-on on): stop before anything.
  if (gSyncAbort.requested()) return syncAborted(CS_SYNC_WIFI, 0);

  gSyncAbort.enter(SPH_WIFI);
  if (WiFi.status() != WL_CONNECTED) {
    if (showUi) drawText("Connecting", "to WiFi...");
    if (interactive) {
      // Fade in blue during WiFi connect attempt (matches old TaleLight/
      // TalkieClockie sync-cue pattern) -- skipped once when the strip is
      // already fully blue from the hold-to-sync gesture's own progress
      // fill (fading blue->blue is a no-op flicker, not a cue).
      // ledSetSolidImmediate (not ledSetMode) because the hold fill
      // painted pixels directly via ledScanMulti/_scanFill, bypassing
      // led_util's own _mode/_color state.
      if (skipBlueFadeIn) ledSetSolidImmediate(COLOR_SYNC_BLUE);
      else                ledFadeToBlocking(COLOR_SYNC_BLUE, 400);
    }
    WiFi.mode(WIFI_STA);
    uint8_t stages = interactive
        ? (WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI | WIFI_STAGE_PORTAL)
        : (WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI);
    // 3.7.32: a background sync gives the connect up on input (connect-util
    // v1.4.0 abort check; the monitor also stops a running scan).
    const bool abortable = gSyncAbort.abortable();
    wifiConnectSetAbortCheck(abortable ? syncAbortRequested : nullptr);
    sWifiScanKickOk = abortable;
    const bool wifiOk = autoConnect(PRODUCT_NAME, stages);
    sWifiScanKickOk = false;
    wifiConnectSetAbortCheck(nullptr);
    if (!wifiOk && gSyncAbort.requested()) return syncAborted(CS_SYNC_WIFI, 0);
    if (!wifiOk) {
      LOGLN("WiFi: no connection");
      sSyncNoWifi = interactive;   // 3.7.46: the portal was offered and timed out
      syncFailed(SYNC_NO_WIFI, CS_SYNC_WIFI, interactive);   // recorded only (no WiFi to upload with)
      if (showUi) { drawText("No internet", nullptr); delay(1200); }
      WiFi.mode(WIFI_OFF);
      applyLeds();
      return -1;
    }
    // Crossfade to green on successful connect, hold briefly to show it.
    if (interactive) {
      ledFadeToBlocking(COLOR_SYNC_GREEN, 400);
      delay(300);
    }
  }
  // 3.7.12: start SNTP (non-blocking; done by the end of the sync) so the
  // touch calibration and remote-log records carry a real date. The RTC
  // keeps it through deep sleep. configTzTime keeps TZ_INFO.
  if (gSyncAbort.requested()) return syncAborted(CS_SYNC_WIFI, 0);   // 3.7.32
  gSyncAbort.enter(SPH_CLOCK);
  configTzTime(TZ_INFO, NTP_SERVER_1, NTP_SERVER_2);
  // 3.7.21: the light's own key (made on the first sync with Wi-Fi up: the
  // radio is what makes the hardware RNG truly random). Signatures carry a
  // timestamp, so give SNTP a moment when the clock is still unset (cold
  // boot); if it doesn't answer, the server's X-TL-Time sets it instead.
  deviceAuthEnsureKey();
  if (time(nullptr) < (time_t)TL_CLOCK_VALID_AFTER) {
    uint32_t tw = millis();
    while (time(nullptr) < (time_t)TL_CLOCK_VALID_AFTER && millis() - tw < 2500 && !gSyncAbort.requested()) delay(50);
  }
  if (gSyncAbort.requested()) return syncAborted(CS_SYNC_WIFI, 0);   // 3.7.32
  if (interactive) {
    // Fade from green to magenta for content checking (smooth transition).
    ledFadeToBlocking(COLOR_CHECKING, 400);
  }
  if (showUi) drawText("Checking for", "new messages...");

  crashStage(CS_SYNC_HTTP);
  gSyncAbort.enter(SPH_REPORT);
  reportState();
  if (gSyncAbort.requested()) return syncAborted(CS_SYNC_HTTP, 0);   // 3.7.32

  // 3.7.20: deviceState is parsed while it streams in (catalog_json.h): one
  // tale at a time into a fixed 2 KB document, merged straight into the SD
  // catalog -- RAM no longer grows with the number of tales (3.7.19 held the
  // whole body in a String plus a 16 KB document, and stopped at 64 tales).
  memset(&catDiag, 0, sizeof(catDiag));
  catDiag.largestPreDl = -1;
  catDiag.largestPreDs = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  LOG_HEAP("pre-deviceState");
  gSyncAbort.enter(SPH_MANIFEST);
  catSyncBegin();
  // 3.7.40: a screen rotation changed on the light rides along (signed with
  // the rest of the query); the server stores it and echoes it in config.
  const bool rotReported = gScrRot.reportPending;
  int dsCode = httpsWithLeaseRetry("GET", String(API_BASE) + "/deviceState?deviceId=" + deviceId +
                                              screenRotReportParam(gScrRot) + chgReportParam(),   // 3.7.62: + charge report
                                   nullptr, nullptr, dsSink, &catDiag);
  // 3.7.42: the admin deleted this light (deleted_reset.h). One answer is
  // never enough: wait DELETED_CONFIRM_WAIT_MS and ask again with a fresh
  // request; only a second identical answer wipes. Anything else (200, 5xx,
  // timeout, another 4xx) carries on exactly as before. The 410 had no body
  // for the sink, so the catalog session is untouched until then.
  {
    DelConfirm dc = {};
    DelStep st = delConfirmStep(dc, dsCode == 410 && lastHttp.deleted, millis());
    if (st == DEL_CONFIRM) {
      LOGLN("[deleted] deviceState: 410 device_deleted (1/2) -- asking again in 5.5 s");
      { int32_t v[] = {dsCode, 0}; remoteLogAdd(RL_DELETED, DEL_LOG_FIRST, 0, v, 2); }
      const uint32_t tw = millis();
      while (millis() - tw < DELETED_CONFIRM_WAIT_MS && !gSyncAbort.requested()) { ledTick(); delay(20); }
      if (!gSyncAbort.requested()) {
        dsCode = httpsWithLeaseRetry("GET", String(API_BASE) + "/deviceState?deviceId=" + deviceId +
                                                screenRotReportParam(gScrRot) + chgReportParam(),   // 3.7.62: + charge report
                                     nullptr, nullptr, dsSink, &catDiag);
        st = delConfirmStep(dc, dsCode == 410 && lastHttp.deleted, millis());
        if (st == DEL_WIPE) resetAsNewDevice(dsCode, millis() - dc.firstMs);   // does not return
        LOGF("[deleted] second answer %d is not device_deleted -- nothing wiped\n", dsCode);
        int32_t v[] = {dsCode, (int32_t)(millis() - dc.firstMs)};
        remoteLogAdd(RL_DELETED, DEL_LOG_NOT_CONFIRMED, 0, v, 2);
      }
    }
  }
  // 3.7.49 (sync_auth.h): a 401 never reaches the screen raw.
  // Without a showable code: "Not activated yet - connecting..." and ONE more
  // request (signed with the clock the answer set); a 200 then just carries on.
  sAuth401Flags = 0;
  SyncAuthStep authStep = SAS_NONE;
  if (interactive) {
    authStep = syncAuthStep(dsCode, deviceAuthNeedsActivation(), deviceAuthCode()[0] != 0, false);
    if (authStep == SAS_RETRY && !gSyncAbort.requested()) {
      LOGF("[auth] deviceState 401 without a code (auth state %u) -> \"Not activated yet\", asking once more\n",
           (unsigned)deviceAuthState());
      sAuth401Flags |= 8;
      if (showUi) showActStatus(ASTAT_AUTH_RETRY);
      const uint32_t tw = millis();
      while (millis() - tw < SYNC_AUTH_RETRY_WAIT_MS && !gSyncAbort.requested()) { ledTick(); delay(20); }
      if (!gSyncAbort.requested()) {
        dsCode = httpsWithLeaseRetry("GET", String(API_BASE) + "/deviceState?deviceId=" + deviceId +
                                                screenRotReportParam(gScrRot) + chgReportParam(),   // 3.7.62: + charge report
                                     nullptr, nullptr, dsSink, &catDiag);
        LOGF("[auth] deviceState retry: %d, auth state %u, code %s\n", dsCode, (unsigned)deviceAuthState(),
             deviceAuthCode()[0] ? deviceAuthCode() : "-");
      }
      authStep = syncAuthStep(dsCode, deviceAuthNeedsActivation(), deviceAuthCode()[0] != 0, true);
      if (showUi && dsCode == 200) drawText("Checking for", "new messages...");
    }
    if (authStep == SAS_ACTIVATION) sAuth401Flags |= 32;
    if (authStep == SAS_NO_CODE) sAuth401Flags |= 16;
  }
  catDiag.freePostParse    = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  catDiag.largestPostParse = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  LOG_HEAP("post-deviceState");
  logAuth(dsCode);
  uint8_t catFlags = catCeilingHit() ? CAT_FLAG_CEILING : 0;
  // 3.7.32: aborted during the manifest (the body was cut at once, or the
  // request never answered): the never-prune path, no settings. Tales merged
  // so far keep their metadata; new ones stay hidden (no file) until a later
  // sync downloads them.
  if (gSyncAbort.requested()) {
    catSyncAbort();
    catPendingClose();
    catalogCommit();
    return syncAborted(CS_SYNC_HTTP, 0);
  }
  if (dsCode != 200 || !catDiag.parsed) {
    // "Server error" on the OLED = this GET did not return 200: either an
    // HTTPClient transport code < 0 (no HTTP response at all: -1 connect/TLS
    // handshake failed, -2/-3 send failed, -4 not connected, -5 connection
    // lost, -6 no stream, -7 no HTTP server, -8 too little RAM, -11 read
    // timeout) or an HTTP status != 200 from the server. The code, TLS error
    // and heap now go to the remote log (ev=sync, result=http_failed).
    // 3.7.21: 401 = this light must be activated (or its key is not the one
    // its owner activated): the cached tales stay, the activation screen
    // follows (showHome()), and the firmware check still runs.
    catSyncAbort();
    catPendingClose();
    syncFailed(SYNC_HTTP_FAILED, CS_SYNC_HTTP, interactive);
    if (showUi) {
      // 3.7.49: never the raw "Not authorised / code 401" (sync_auth.h).
      if (authStep == SAS_ACTIVATION) {
        showActivationQr();   // 3.7.50: the activation QR at once (the code: a knob press); showHome() then starts the poll
      } else if (authStep == SAS_NO_CODE) {
        showActStatus(ASTAT_NOT_ACTIVATED);   // showHome() keeps it as the session's click-to-retry screen
      } else {   // not a 401 (an interactive 401 always ends in one of the two above)
        char codeLine[24];
        snprintf(codeLine, sizeof(codeLine), "code %d", lastHttp.code);
        drawText("Server error", codeLine);
        delay(1500);
      }
    }
    if (authStep == SAS_NO_CODE) sSyncAuthNoCode = true;
    fwCheckAfterFailedSync(interactive);
    if (!WIFI_STAY_AWAKE) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
    applyLeds();
    return -1;
  }

  if (catDiag.res == DS_JSON_ERROR) {
    // Prune safety (3.7.11): a malformed or cut-off body never removes local
    // tales. Tales merged before the error keep their (valid) updates; new
    // ones stay hidden until their file is downloaded by a later sync.
    LOGLN("JSON error -- keeping cached catalog");
    catSyncAbort();
    catPendingClose();
    catalogCommit();
    logCat(CATLOG_SYNC_JSON_ERROR, catFlags);
    syncFailed(SYNC_JSON_ERROR, CS_SYNC_HTTP, interactive);
    fwCheckAfterFailedSync(interactive);
    if (!WIFI_STAY_AWAKE) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
    buildView();
    applyLeds();
    return -1;
  }

  // 3.7.32: settings only from a completely received manifest
  // (syncMayApplySettings(): DS_OK or a complete body without tracks), never
  // once an abort is pending. The apply itself is short and atomic (NVS +
  // device.json via tmp+rename): an abort during it is taken right after.
  gSyncAbort.enter(SPH_SETTINGS);
  if (catDiag.cfg.present && syncMayApplySettings(catDiag.res, catDiag.parsed, gSyncAbort.requested())) {
    const DsConfig& c = catDiag.cfg;
    applyDeviceConfig(c.hasBrightness   ? (uint8_t)c.brightnessPct    : cfgBrightnessPct,
                      c.hasVolume       ? (uint8_t)c.volumePct        : cfgVolumePct,
                      c.hasOledTimeout  ? (uint32_t)c.oledTimeoutSec  : cfgOledTimeoutSec,
                      c.hasSleepTimeout ? (uint32_t)c.sleepTimeoutSec : cfgSleepTimeoutSec,
                      true);
    // 3.7.63: boardRev (when sent) overrides the derived keys in a copy.
    DsConfig cb = c;
    if (dsConfigApplyBoardRev(cb)) boardRevFromSync((BoardRev)cb.boardRev);
    applyPressDropFromSync(dsConfigPressDropX10(cb));  // 3.7.25 (3.7.24: level); null/absent = default
    applyInputFromSync(cb);                             // 3.7.34: capacitive / digital (applied after the sync); v45 -> digital
    applyScreenRotFromSync(rotReported, cb);            // 3.7.40: 0 / 180 (applied at once, redrawn by loop())
    applyAmpGainFromSync(cb);                           // 3.7.55: 20 / 13 dB (gain ceiling applied at once)
    applyChargeSenseFromSync(cb);                       // 3.7.62: off at once; on from the next wake
  }

  // Prune safety: only a well-formed, successful response may remove local
  // tracks. A missing/non-array "tracks" (partial or malformed body) keeps the
  // cached catalog exactly as-is. An empty-but-valid array does prune.
  if (catDiag.res == DS_NO_TRACKS) {
    LOGLN("deviceState: no tracks array -- keeping cached catalog");
    catSyncAbort();
    catPendingClose();
    catalogCommit();
    logCat(CATLOG_SYNC_NO_TRACKS, catFlags);
    syncFailed(SYNC_NO_TRACKS, CS_SYNC_HTTP, interactive);
    fwCheckAfterFailedSync(interactive);
    if (!WIFI_STAY_AWAKE) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
    buildView();
    applyLeds();
    return -1;
  }

  // The device shows ONLY tracks the server currently has real content for:
  // an entry counts only with trackId + fileUrl (a bare {wasPlayed} stub that
  // syncPlayed re-creates for an erased track does not -- FW <= 3.7.10 kept
  // those). Everything else not listed is removed with its file.
  if (gSyncAbort.requested()) {   // 3.7.32: after the settings, before any prune
    catSyncAbort();
    catPendingClose();
    catalogCommit();
    return syncAborted(CS_SYNC_HTTP, 0);
  }
  gSyncAbort.enter(SPH_PRUNE);
  int pruned = syncMayPrune(catDiag.res, catDiag.parsed, gSyncAbort.requested()) ? catSyncPrune() : 0;
  if (pruned) LOGF("Removed %d deleted track(s)\n", pruned);
  if (catCeilingHit()) LOGF("[cat] CEILING: %d tales (CAT_MAX_TALES) -- newer tales skipped\n", CAT_MAX_TALES);

  // Downloads, after the deviceState connection is closed (one TLS session at
  // a time), in server order. Free space is checked once, then budgeted.
  crashStage(CS_SYNC_DOWNLOAD);
  int newCount = 0;
  bool dlAborted = false;
  if (gSyncAbort.requested()) dlAborted = true;   // 3.7.32: right after the prune
  else if (catSyncStats.pending && catPendingOpen()) {
    uint32_t tf = millis();
    uint64_t freeB = sdFreeBytes();
    LOGF("[cat] %u download(s) pending, SD free %llu MB (%lu ms)\n", catSyncStats.pending,
         (unsigned long long)(freeB / (1024 * 1024)), (unsigned long)(millis() - tf));
    catDiag.largestPreDl = (int32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    LOG_HEAP("pre-download");
    static char url[DL_URL_MAX];
    dlContent = DlScan();   // 3.7.23: per-sync ev=dl totals
    // 3.7.32: the loop is catDownloadPending() (sync_abort.cpp, native-
    // tested): abort checked between files and, inside downloadTrack(),
    // between chunks; only a complete file makes its tale visible.
    DlCtx dctx = {showUi, &freeB};
    CatDlResult dr = catDownloadPending(dlOne, &dctx, &gSyncAbort, url, sizeof(url));
    newCount = dr.ok;
    dlAborted = dr.aborted;
    if (dr.skippedUrl) { catFlags |= CAT_FLAG_URL_LONG; LOGF("[dl] %u tale(s): fileUrl too long -- skipped\n", dr.skippedUrl); }
    if (dr.sdFull) { catFlags |= CAT_FLAG_SD_FULL; LOGLN("[cat] SD card full -- remaining downloads skipped"); }
    logDlPerf(0, dlContent);
  }
  gSyncAbort.enter(SPH_COMMIT);
  catPendingClose();
  catalogCommit();
  if (dlAborted) return syncAborted(CS_SYNC_DOWNLOAD, newCount);   // 3.7.32: completed tales kept
  logCat(CATLOG_SYNC_OK, catFlags);
  gSyncAbort.markContentComplete();   // 3.7.32: an abort from here on only skips the log upload

  // 3.7.12 remote debug log: a touch-stats summary, then everything buffered
  // since the last upload (calibrations, touch wakes, sleep anomalies) in
  // ONE request. 3.7.19: the upload moved AFTER the firmware check, so the
  // check's own ev=fwchk record goes in the same request (and the upload
  // runs while the version screen is held). An update found by the check
  // uploads the ring itself before the download (checkFirmwareUpdate()),
  // since a successful OTA reboots. No-op unless _log.enabled is set for
  // this device in the debug console.
  logSync(SYNC_OK, CS_SYNC_DOWNLOAD, newCount);
  { TouchLock lk; touchSenseLogStats(); }   // 3.7.31: lock (silent-sync monitor)

  // The purple download scan only ever lights 1 pixel -- right before
  // handing off to checkFirmwareUpdate()'s orange cue, the strip would
  // otherwise be showing 1 lit pixel + the rest dark, which reads to the
  // eye as basically all-off. Land on a brief solid purple hold first
  // (ledFadeToBlocking crossfades from wherever the scan left off, since
  // _scanFill keeps the internal colour state in sync) so there's a
  // clean, fully-lit colour on the strip right up until the fade to
  // orange begins.
  if (interactive && _anyDownloadThisPoll) {
    ledFadeToBlocking(COLOR_SYNC_PURPLE, LED_FADE_MS);
    delay(150);
  }

  // Firmware update checks only happen on a manual (interactive) sync --
  // the background poll (hourly until 3.7.17, daily at 02:00 since 3.7.18)
  // never checks.
  crashStage(CS_SYNC_OTA);
  // reboots into the new firmware if one is targeted
  uint32_t fwScreenAt = 0;
  if (interactive) {
    gSyncAbort.enter(SPH_FIRMWARE);   // 3.7.32: never aborted (and never reached by a background sync)
    fwScreenAt = checkFirmwareUpdate();
  }

  crashStage(CS_SYNC_RLOG);
  gSyncAbort.enter(SPH_RLOG);
  remoteLogSync(interactive);   // 3.7.32: stops between batches on an abort (remoteLogSetAbortCheck)
  // 3.7.19: keep "Firmware 3.7.19 / up to date" up for FW_VERSION_SCREEN_MS
  // in total (the upload above already used part of it).
  if (fwScreenAt) {
    while (millis() - fwScreenAt < FW_VERSION_SCREEN_MS) delay(10);
  }

  // 3.7.32: input during the log upload: the content is complete (the sync
  // counts as done); runBackgroundSync() turns Wi-Fi off after the wake action.
  if (gSyncAbort.requested()) gSyncAbort.stopped(millis());
  if (!WIFI_STAY_AWAKE && !gSyncAbort.aborted()) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
  LOG_HEAP("sync-end-wifi-off");   // one-off diagnostic, see log_util.h's LOG_HEAP comment

  if (newCount > 0) setUnseen(true);
  buildView();
  if (interactive) {
    // End of sync: fade the last sync colour out to black, hold briefly,
    // THEN fade in whatever the lamp should show now -- a clean,
    // deliberate hand-off rather than snapping straight from the sync
    // colour into the lamp.
    ledFadeToBlocking(0, LED_FADE_MS);
    delay(500);
    applyLeds();
  } else {
    applyLeds();
  }
  return newCount;
}

// 3.7.12: every sync cycle ends with a touch calibration (touch_sense.cpp
// touchSenseCalibrate()). WiFi is already off on every return path above, so
// the pad is measured in its normal awake conditions. A FAILED sync is
// calibrated too: the measurement doesn't depend on the network, and the
// touched/unsteady/out-of-range checks protect it either way. (A successful
// OTA never returns here -- it reboots, and that boot calibrates instead.)
static uint32_t readBatteryMv();
//
// 3.7.13: the sync runs with the I2S DMA buffers + MP3 decoder (~55 KB, kept
// allocated for the whole wake by setupAudio()'s warmup) RELEASED. This board
// has no PSRAM; with them held, a TLS session (two ~16 KB record buffers plus
// handshake state) competes with WiFi for what is left. Touch-wake and
// knob-wake syncs (hold-to-sync) and timer polls all ran with audio warmed up;
// only the cold-boot sync ran before setupAudio() -- and the cold-boot syncs
// are the only ones that reached the server in the 3.7.12 logs. Playback is
// never running during a sync (hold-to-sync is refused while playing). After
// an interactive sync (WiFi off again, heap clean) audio is warmed up again;
// a timer poll goes straight back to sleep.
static int pollAndSync(bool interactive) {
  // 3.7.46: a running activation session (its polling) ends first -- one
  // network user at a time; Wi-Fi stays up for this sync.
  if (gAct.active()) {
    actStatsEnd(ACTLE_SYNC);
    actExec(gAct.stop() & ~AFA_WIFI_OFF);
  }
  sActDeferred = AFA_NONE;
  const bool neededActivation = deviceAuthNeedsActivation();   // 3.7.48
  // 3.7.32: runBackgroundSync() has already armed the abort (begin(true));
  // every other sync is not abortable.
  if (interactive || gSyncAbort.phase() == SPH_IDLE) gSyncAbort.begin(false);
  syncDiag.audioReleased = appState != PLAYING;
  if (syncDiag.audioReleased) releaseAudio();
  int r = pollAndSyncCore(interactive);
  gSyncAbort.enter(SPH_END);
  crashStage(CS_SYNC_CAL);
  // 3.7.26 (F1): calibrate in the state the light runs in -- audio warmed up
  // again FIRST (3.7.12-3.7.25 calibrated with it released and re-warmed
  // after, then pushed that level into the awake tracker). A timer poll goes
  // back to sleep without audio, and a cold boot hasn't started it yet: those
  // measure and log only (ev=cal result "measured"); the cold boot calibrates
  // for real at the end of setup(), the timer wake doesn't need to.
  if (interactive && syncDiag.audioReleased) rewarmAudio();
  // 3.7.31: the hourly silent sync skips this measure-only calibration (the
  // timer wakes' result is "measured", nothing applied): 0.8 s of rail-on
  // time an hour for a log line.
  // 3.7.32: nor after an aborted one (the user is touching the light); the
  // lock: the 02:00 sync's input monitor drains the same tracker.
  // 3.7.34: no calibration at all while the input is digital (GPIO34).
  if (!silentSync && !gSyncAbort.aborted() && !tinDigital()) {
    TouchLock lk;
    touchSenseCalibrate(r >= 0 ? TOUCH_CAL_AFTER_SYNC : TOUCH_CAL_AFTER_FAILED_SYNC, readBatteryMv(), audioWarm());
  }
  // 3.7.32: an aborted sync counts as NOT done (unless its content had
  // completed): no stamp, so the next plan retries it -- the next hourly slot
  // for a silent sync, the missed-night catch-up (DAILY_SYNC_CATCH_UP_S after
  // the light next sleeps) for the 02:00 one.
  if (gSyncAbort.countsAsDone()) {
    rtcSyncTryTs = (uint32_t)time(nullptr);   // 3.7.18: after the sync (SNTP has had its window)
    if (!silentSync) rtcFullSyncTryTs = rtcSyncTryTs;   // 3.7.31: full syncs only (catch-up)
  } else {
    LOGLN("[abort] sync not counted as done -- the next sleep plan retries it");
  }
  crashStage(CS_LOOP);
  if (interactive) gSyncAbort.reset();
  // 3.7.48: a sync (any trigger) that found the light activated leaves
  // nothing of the unactivated UI behind: the session ended above, no
  // deferred session work is left, the view was rebuilt (pollAndSyncCore()),
  // and the caller's showHome() goes to the list / the empty-light QR.
  if (neededActivation && !deviceAuthNeedsActivation()) {
    LOGF("[act] this sync found the light activated (%d new tale(s))\n", r);
    sActDeferred = AFA_NONE;
    trackMenuOpen = false;
  }
  return r;
}

// ══════════════════════════════════════════════════════════════════════════
//  Playback screen: life-like cellular automata (3.7.37)
// ══════════════════════════════════════════════════════════════════════════
// common_oled_util is screen-agnostic (drawPixelGrid just renders a binary
// grid); the simulation lives in life_sim.cpp (pure, native-tested). 4px
// cells on a 128x64 panel -> 32x16 toroidal grid. Until 3.7.36 this was
// plain Conway from a 30 % soup, reseeded on stagnation; 3.7.37 cycles a
// shuffled table of rule + seed patterns (kLifePatterns), each with its own
// generation interval and run time, ending early on stagnation (period <= 8)
// or die-out, with a 4-frame left-to-right wipe between patterns.
#define LIFE_CELL_PX 4
static_assert(OLED_WIDTH / LIFE_CELL_PX == LIFE_W && OLED_HEIGHT / LIFE_CELL_PX == LIFE_H,
              "life_sim grid must match the panel");

static LifeSim _life;
// Last pattern shown, so the next playback (also after deep sleep) opens
// with a different one.
static RTC_DATA_ATTR int8_t _lifePrevPattern = -1;
// Per-playback cost of the screen (serial log at playback end): the sim
// step and the OLED transfer of the frames that changed.
static uint32_t _lifeSimUsMax = 0, _lifeDrawUsMax = 0, _lifeFrames = 0;
static uint64_t _lifeDrawUsSum = 0;
// 3.7.41: the grid last drawn, so a generation that changes nothing (a still
// life, the frozen maze, LP_HOLD) is not sent over I2C again. The step rate
// is unchanged. Invalid after a reset and whenever something else was drawn
// over the grid (seek / volume overlay).
static uint8_t  _lifeShown[LIFE_CELLS];
static bool     _lifeShownValid = false;
static uint32_t _lifeSameSkipped = 0;
static void lifeDraw() {
  drawPixelGrid(_life.grid, LIFE_W, LIFE_H, LIFE_CELL_PX);
  memcpy(_lifeShown, _life.grid, LIFE_CELLS);
  _lifeShownValid = true;
}

static void lifeReset() {
  lifeSimStart(&_life, kLifePatterns, kLifePatternCount, esp_random(), _lifePrevPattern);
  _lifeSimUsMax = _lifeDrawUsMax = _lifeFrames = 0;
  _lifeDrawUsSum = 0;
  _lifeShownValid = false;
  _lifeSameSkipped = 0;
}

// Advances by the clock and redraws when the grid changed -- safe to call
// every loop iteration while playing (a tick with nothing due returns at once).
static void lifeTick() {
  uint32_t t0 = micros();
  bool changed = lifeSimTick(&_life, millis());
  if (!changed) return;
  _lifePrevPattern = (int8_t)_life.pattern;
  if (_lifeShownValid && memcmp(_lifeShown, _life.grid, LIFE_CELLS) == 0) { _lifeSameSkipped++; return; }
  uint32_t t1 = micros();
  lifeDraw();
  uint32_t t2 = micros();
  if (t1 - t0 > _lifeSimUsMax) _lifeSimUsMax = t1 - t0;
  if (t2 - t1 > _lifeDrawUsMax) _lifeDrawUsMax = t2 - t1;
  _lifeDrawUsSum += t2 - t1;
  _lifeFrames++;
}

static void lifeLogStats() {
  if (!_lifeFrames) return;
  LOGF("[life] %u frames (%u identical generations not redrawn), %u patterns, last %s; sim max %u us, draw max %u us avg %u us\n",
       (unsigned)_lifeFrames, (unsigned)_lifeSameSkipped, (unsigned)_life.patternsShown, kLifePatterns[_life.pattern].name,
       (unsigned)_lifeSimUsMax, (unsigned)_lifeDrawUsMax, (unsigned)(_lifeDrawUsSum / _lifeFrames));
}

// ══════════════════════════════════════════════════════════════════════════
//  Playback
// ══════════════════════════════════════════════════════════════════════════
static void startSelected() {
  TrackMeta* m = selectedTrack();
  if (!m) return;

  crashStage(CS_PLAY);
  const String path = trackFilePath(m->trackId);
  const uint32_t largest0 = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  const uint32_t free0 = heap_caps_get_free_size(MALLOC_CAP_8BIT);
  bool started = playAudioFromFile(path.c_str(), m->resumePosSec);
  if (!started && trackFileExists(m->trackId)) {
    // 3.7.48: a tale downloaded by a sync would not start until
    // the light had slept. The file is there, so it is the audio side (the
    // I2S driver / decoder / decode task allocation after the sync's heap
    // churn): release it all, bring it up again, try once more. ev=play.
    LOGF("Playback start failed (largest free %u) -- audio re-init, one retry\n", (unsigned)largest0);
    releaseAudio();
    const uint32_t largestRel = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    rewarmAudio();
    started = playAudioFromFile(path.c_str(), m->resumePosSec);
    int32_t v[] = {1, (int32_t)largest0, (int32_t)free0, (int32_t)largestRel, 1};
    remoteLogAdd(RL_PLAY, started ? 1 : 0, 0, v, sizeof(v) / sizeof(*v));
    LOGF("Playback retry %s (largest free after release %u)\n", started ? "OK" : "FAILED too", (unsigned)largestRel);
  } else if (!started) {
    // 3.7.49: the no-file case goes to ev=play too (file=0, retried=0), so a
    // "new tale won't play" report always leaves a record: file=0 = the
    // catalog shows a tale whose file the SD can't open (download/catalog
    // side); file=1 result=failed = the audio side failed twice.
    int32_t v[] = {0, (int32_t)largest0, (int32_t)free0, 0, 0};
    remoteLogAdd(RL_PLAY, 0, 0, v, sizeof(v) / sizeof(*v));
    LOGF("Playback start failed: no file for %s (%s)\n", m->trackId, path.c_str());
  }
  if (started) {
    appState = PLAYING;
    // Fade whatever was showing (lamp or off) out to black over
    // LED_FADE_MS first, THEN let applyLeds() -> ledSetMode(RAINBOW) fade
    // the rainbow in from black over another LED_FADE_MS (see led_util.cpp)
    // -- two distinct back-to-back crossfades, not a hard cut into rainbow.
    ledFadeOutBlocking(LED_FADE_MS);
    applyLeds();
    lifeReset();   // track list -> Game of Life for the duration of playback
  } else {
    LOGLN("Playback start failed");
    // See constants.h's DISABLE_AND_REDOWNLOAD_FAILED_TRACKS comment: a
    // playback-start failure is not necessarily a bad download (the common
    // real-world case here is transient heap pressure, not a corrupt
    // file) -- only disable+redownload when explicitly opted in.
    if (DISABLE_AND_REDOWNLOAD_FAILED_TRACKS) {
      m->failed = true;
      saveSelected();
      buildView();
    } else if (!trackFileExists(m->trackId)) {
      // 3.7.20: the file vanished (card edited elsewhere): hide the tale and
      // let the next sync fetch it again (the catalog caches "has a file").
      LOGF("Playback: %s has no file -- hidden, re-downloads on the next sync\n", m->trackId);
      m->hasFile = false;
      saveSelected();
      buildView();
    }
    showBrowser();
  }
}

static void persistVolumeIfChanged() {
  // Only the value the user actually changed via the encoder during
  // playback needs a fresh NVS write; applyDeviceConfig's own persist path
  // already covers server-driven config pushes.
  prefs.begin("tl", false);
  uint8_t stored = prefs.getUChar("vol", DEFAULT_VOLUME_PCT);
  if (stored != cfgVolumePct) {
    prefs.putUChar("vol", cfgVolumePct);
    LOGF("Volume: persisted %u%% to NVS\n", cfgVolumePct);
  }
  prefs.end();
}

// After playback ends (either the track finished or the user manually
// stopped/paused), hand off from the rainbow cue to the lamp with a clean,
// deliberate crossfade rather than a hard jump: fade rainbow to black
// (per-pixel, since rainbow has no single scalar colour to lerp from --
// see ledFadeOutBlocking), hold briefly, then fade in whatever the lamp
// should show now (its current level, or nothing if it's off).
static void fadeOutThenApplyLeds() {
  ledFadeOutBlocking(LED_FADE_MS);
  delay(500);
  applyLeds();
}

static void stopToBrowsing() {
  TrackMeta* m = selectedTrack();
  uint32_t pos = stopAudioSavePosition();
  if (m) {
    m->resumePosSec = pos;
    saveSelected();
  }
  persistVolumeIfChanged();
  lifeLogStats();
  appState = BROWSING;
  fadeOutThenApplyLeds();
  drawBrowserList();
}

static void onTrackEnd() {
  TrackMeta* m = selectedTrack();
  if (m) {
    m->fullyPlayed    = true;
    m->reportedPlayed = false;
    m->resumePosSec   = 0;
    saveSelected();
  }
  persistVolumeIfChanged();
  lifeLogStats();
  appState = BROWSING;
  fadeOutThenApplyLeds();
  buildView();
  drawBrowserList();
}

// ══════════════════════════════════════════════════════════════════════════
//  Track menu
// ══════════════════════════════════════════════════════════════════════════
static void renderTrackMenu() {
  TrackMeta* m = selectedTrack();
  if (!m) { trackMenuOpen = false; return; }
  // 3.7.40: 5 items (common_oled_util v1.3.0 drawMenu() scrolls past 4).
  const char* items[TRACK_MENU_ITEMS] = {
    m->fullyPlayed ? "Mark As Unplayed" : "Mark As Played",
    m->pinned ? "Unpin message" : "Pin message",
    "Show QR",
    "Rotate screen 180",
    "Return",
  };
  if (!browseValid) loadBrowseWindow();
  drawMenu(browseBuf[browseCur].labels[selectedView - browseBuf[browseCur].top], items, TRACK_MENU_ITEMS, trackMenuIndex);
}

static void openTrackMenu() {
  trackMenuOpen  = true;
  trackMenuIndex = 0;
  renderTrackMenu();
}

static void closeTrackMenu() {
  trackMenuOpen = false;
  buildView();
  drawBrowserList();
}

static void execTrackMenu() {
  TrackMeta* m = selectedTrack();
  if (!m) { closeTrackMenu(); return; }

  switch (trackMenuIndex) {
    case 0:
      m->fullyPlayed  = !m->fullyPlayed;
      m->resumePosSec = 0;
      saveSelected();
      break;
    case 1:
      m->pinned = !m->pinned;
      saveSelected();   // catPut() moves the row (pinned zone) in ord.bin
      break;
    case 2:
      trackMenuOpen = false;
      showDeviceQr();
      return;
    case 3: {
      // 3.7.40: local rotation -- applied and stored at once, reported to the
      // server with the next sync (screen_rot.h). closeTrackMenu() redraws.
      screenRotToggleLocal(gScrRot);
      bool ok = sdDeviceConfigWrite(touchSensePressDropX10(), tinTargetCfg(), gScrRot.r180, gAmp13);
      scrRotSaveNvs();
      scrRotApply(ok ? "track menu" : "track menu, card write FAILED");
      gScrRotRedraw = false;
      break;
    }
    default:
      break;
  }
  closeTrackMenu();
}

// ══════════════════════════════════════════════════════════════════════════
//  WiFi credential erasure
// ══════════════════════════════════════════════════════════════════════════
static void eraseWifiAndRestart() {
  LOGLN("Erasing WiFi credentials");
  autoConnectDeleteAllCredentials();
  ledPulseN(COLOR_ERASED, 3);
  ESP.restart();
}

// ══════════════════════════════════════════════════════════════════════════
//  Deep sleep
// ══════════════════════════════════════════════════════════════════════════
static void armWakeSourcesAndSleep();
// 3.7.33: which path is going to sleep (ev=sarm path); set right before the call.
static uint8_t sSleepPath = SLP_NORMAL;
// 3.7.61: console `sleep [s]` (sd_console.cpp, LOG_ENABLED builds; bench
// check of the rail-off pin park on the real sleep path): loop() calls
// goToSleep() at once; s > 0 replaces the planned timer wake. RAM only.
static volatile bool sConsoleSleep = false;
static uint32_t sConsoleSleepS = 0;
void consoleRequestSleep(uint32_t s) {
  sConsoleSleepS = s;
  sConsoleSleep = true;
}
// 3.7.18: true while setup() re-arms after an early (RC drift guard) timer
// wake -- labels that sleep "recheck" in the ev=sched record.
static bool sleepIsRecheck = false;

// 3.7.41: ev=ledtx -- LED strip frames sent per second, one value per minute
// while awake (led_tx_stats.h). loop() polls; goToSleep() flushes the partial
// record. sub 0 = LEDTX_REC_MINUTES full minutes, 1 = flushed at sleep.
static LedTxStats gLedTx(LEDTX_MINUTE_MS);

static void ledTxLog(const LedTxRecord &r, uint8_t sub) {
  int32_t v[7 + LEDTX_REC_MINUTES] = {(int32_t)r.startUptimeS, (int32_t)r.minutes, (int32_t)r.lastLenS,
                                      (int32_t)r.peakFps, (int32_t)r.frames, (int32_t)r.same,
                                      (int32_t)r.deferred};
  for (uint8_t i = 0; i < LEDTX_REC_MINUTES; i++) v[7 + i] = (int32_t)r.txX10[i];
  remoteLogAdd(RL_LEDTX, sub, 0, v, sizeof(v) / sizeof(*v));
  LOGF("[led] tx: %u min from %lu s, %lu frames (peak %lu/s), %lu unchanged, %lu deferred; tx/s x10:",
       (unsigned)r.minutes, (unsigned long)r.startUptimeS, (unsigned long)r.frames, (unsigned long)r.peakFps,
       (unsigned long)r.same, (unsigned long)r.deferred);
  for (uint8_t i = 0; i < r.minutes; i++) LOGF(" %lu", (unsigned long)r.txX10[i]);
  LOGLN("");
}

static void ledTxPoll() {
  LedTxRecord r;
  if (gLedTx.poll(millis(), ledTxCounters(), &r)) ledTxLog(r, 0);
}

static void ledTxFlush() {
  LedTxRecord r;
  if (gLedTx.flush(millis(), ledTxCounters(), &r)) ledTxLog(r, 1);
}

// allowTouchCal (3.7.18): false on the low-battery path (don't spend the cell
// on a calibration).
static void goToSleep(bool allowTouchCal = true) {
  LOGLN("Entering deep sleep");
  // 3.7.46: the activation session ends before Wi-Fi goes. The saved code
  // stays in NVS "tlact": the next click shows it at once.
  if (gAct.active()) {
    actStatsEnd(ACTLE_SLEEP);
    actExec(gAct.stop());
  }
  crashStage(CS_SLEEP);
  catalogCommit();   // 3.7.20: rollback mirror if changed + fsync
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  ledFinishFade();   // let a lamp crossfade started by the last tap finish first
  if (lampIdx >= 0) {
    ledSetBrightnessPct(cfgBrightnessPct);
    ledSetMode(LED_MODE_SOLID, lampColor());
  } else {
    ledSetMode(LED_MODE_OFF);
  }
  ledTick();
  ledTxFlush();   // 3.7.41: ev=ledtx, the minutes since the last record
  // 3.7.18: the post-sync touch calibration now runs once a day (02:00) plus
  // on hold-to-sync / cold boot. Top it up here -- rail still on, WiFi off,
  // the same conditions -- when the last attempt is older than
  // TOUCH_CAL_MAX_AGE_S (~0.8 s, at most once per that period).
  // 3.7.26 (F1): BEFORE audio and the OLED are switched off (3.7.18-3.7.25
  // measured after audioPowerDown()/oledOff(), a state the light never runs
  // in), and only when audio was up this wake (the run state; a timer wake
  // never starts it).
  if (allowTouchCal && railIsOn() && audioWarm() && !tinDigital()) {   // 3.7.34: capacitive only
    uint32_t age = touchSenseCalAttemptAgeS();
    if (age >= TOUCH_CAL_MAX_AGE_S) {
      LOGF("[touch] last calibration attempt %ld s ago (-1 = none since reset) -- recalibrating before sleep\n",
           age == UINT32_MAX ? -1L : (long)age);
      touchSenseCalibrate(TOUCH_CAL_STALE_BEFORE_SLEEP, readBatteryMv());
    }
  }
  audioPowerDown();
  screenOff();
  armWakeSourcesAndSleep();
}

// 3.7.18: the timer wake for the next daily DAILY_SYNC_HOUR:MINUTE sync
// (daily_schedule.h planSleep()), computed right before arming. Logged to
// Serial and the remote log (ev=sched) on every sleep.
static uint64_t planTimerWakeUs() {
  const time_t now = time(nullptr);
  SyncPlanCfg cfg;
  cfg.daily.hour = DAILY_SYNC_HOUR;               cfg.daily.minute = DAILY_SYNC_MINUTE;
  cfg.daily.minLeadS = DAILY_SYNC_MIN_LEAD_S;     cfg.daily.noClockS = DAILY_SYNC_NO_CLOCK_S;
  cfg.daily.catchUpS = DAILY_SYNC_CATCH_UP_S;     cfg.daily.windowS = DAILY_SYNC_RECHECK_WINDOW_S;
  cfg.daily.rcMinSleepS = DAILY_SYNC_RC_MIN_SLEEP_S; cfg.daily.rcDiv = DAILY_SYNC_RC_EARLY_DIV;
  // 3.7.31: hourly silent slots, paused while the last cell reading was low.
  const bool battOk = rtcLastBattMv == 0 || rtcLastBattMv >= HOURLY_SYNC_MIN_MV;
  cfg.hourly = HOURLY_SYNC_ENABLED && battOk;
  cfg.periodS = HOURLY_SYNC_PERIOD_S;             cfg.periodOffsetS = HOURLY_SYNC_OFFSET_S;
  cfg.hourlyMinLeadS = HOURLY_SYNC_MIN_LEAD_S;    cfg.spacingS = HOURLY_SYNC_SPACING_S;
  const bool xtal = rtcClockIsXtal();
  SyncPlan sp = planSyncSleep(now, xtal, (time_t)rtcFullSyncTryTs, (time_t)rtcSyncTryTs, cfg);
  SleepPlan &p = sp.plan;
  // A catch-up fires once: count it as the attempt (a low-battery wake never
  // reaches the sync, and must not loop every DAILY_SYNC_CATCH_UP_S).
  if (p.reason == PLAN_CATCH_UP) rtcFullSyncTryTs = (uint32_t)now;
  if (sleepIsRecheck && (p.reason == PLAN_DAILY || p.reason == PLAN_HOURLY)) p.reason = PLAN_RECHECK;
  if (p.armedS < 1) p.armedS = 1;
  // 3.7.31: what the timer wake at the target does (setup(): classifyTimerWake()).
  const bool valid = schedClockValid(now);
  rtcWakeTarget = valid ? (uint32_t)p.target : 0;
  rtcWakeKind = (uint8_t)sp.kind;

  int offMin = valid ? schedUtcOffsetMin(now) : 0;
  int32_t ageS = (rtcSyncTryTs && now >= (time_t)rtcSyncTryTs) ? (int32_t)(now - rtcSyncTryTs) : -1;
  int32_t fullAgeS = (rtcFullSyncTryTs && now >= (time_t)rtcFullSyncTryTs) ? (int32_t)(now - rtcFullSyncTryTs) : -1;
  int hhmm = valid ? schedLocalHhmm(p.target) : -1;
  static const char *const kPlan[] = {"daily", "no_clock", "recheck", "catch_up", "hourly"};
  LOGF("[sched] %s (%s sync) on %s: sleep %lu s (armed %lu s) -> target %02d:%02d local (epoch %ld), utc%+d min, "
       "last sync %ld s ago (full %ld s), hourly %s\n",
       kPlan[p.reason], sp.kind == SYNC_KIND_SILENT ? "silent" : "full", xtal ? "xtal" : "rc",
       (unsigned long)p.sleepS, (unsigned long)p.armedS, hhmm / 100, hhmm % 100, (long)p.target, offMin,
       (long)ageS, (long)fullAgeS, cfg.hourly ? "on" : "PAUSED (battery)");
  int32_t v[] = {(int32_t)p.sleepS, (int32_t)p.armedS, (int32_t)p.target, hhmm, offMin, ageS,
                 (int32_t)rtcClockInfo().slowHz, (int32_t)sp.kind, cfg.hourly ? 1 : 0, fullAgeS};
  remoteLogAdd(RL_SCHED, (uint8_t)p.reason, xtal ? 1 : 0, v, sizeof(v) / sizeof(*v));
  rtcSleepUntilS = (int64_t)now + (int64_t)p.armedS;   // 3.7.57: a release wake resumes this plan
  return (uint64_t)p.armedS * 1000000ULL;
}

// PIN_KNOB_BTN ext1 wake (split out of armWakeSourcesAndSleep() in 3.7.57 so
// the release-wake path arms exactly the same).
// PIN_KNOB_BTN (GPIO39) has NO internal pull resistor on classic ESP32 --
// rtc_gpio_pullup_en() on it is a silent no-op just like INPUT_PULLUP is
// at runtime (see constants.h). The EXT1 wake below still works because
// the (not-yet-built) v3 PCB supplies a real external pull-up.
//
// PIN_BACK_BTN (GPIO5) is deliberately NOT included in the ext1 wake
// mask below -- GPIO5 has NO RTC/wake capability on classic ESP32 at
// all (only GPIOs 0, 2, 4, 12-15, 25-27, 32-39 do; see
// esp_sleep_enable_ext1_wakeup()'s own doc comment). Previously this
// function ORed PIN_BACK_BTN's bit into the SAME esp_sleep_enable_ext1_
// wakeup() call as PIN_KNOB_BTN -- passing any invalid pin makes that
// ENTIRE call fail (ESP_ERR_INVALID_ARG), silently arming NEITHER pin,
// which is exactly why the knob (GPIO39, otherwise perfectly valid)
// never actually woke the device: it was collateral damage from
// GPIO5's invalidity, not a problem with GPIO39 itself. The return
// value was never checked, so this failed completely silently.
// PIN_BACK_BTN was never a genuine wake source on this pin to begin
// with (GPIO5 physically can't be) -- it remains awake-only (held
// during runtime via PIN_BACK_BTN's own polling in handleEncoder()),
// same as before this fix, just no longer breaking the knob's wake.
// 3.7.61: armed only if GPIO39 reads HIGH (idle) with the rail off. The
// line's idle pull-up is either JP3/R10 to the always-on VCC (v3; v4.4 0R) or
// only the J9 knob module, which sits on VCC_SW. Up to 3.7.60 the module kept
// working in deep sleep because the sleeping firmware back-powered VCC_SW to
// ~2.2 V through SD_CS/MOSI (bench v4.2, JP3 open); with those pins parked
// (bus_park.h) VCC_SW sits at ~1.05 V, BTN reads LOW and an ALL_LOW ext1 wake
// fired the instant the light slept (seen on the bench: wake cause EXT1 at
// once). A line reading LOW now is never armed (the GPIO34 rule, 3.7.35):
// such a board keeps touch + timer wake, not the knob.
static bool armKnobWake() {
  pinMode(PIN_KNOB_BTN, INPUT);
  const uint32_t t0 = millis();
  bool low = false;
  while (millis() - t0 < KNOB_ARM_CHECK_MS && !low) {
    low = digitalRead(PIN_KNOB_BTN) == LOW;
    delay(1);
  }
  if (low) {
    LOGLN("[sleep] knob wake NOT armed: GPIO39 reads LOW with the rail off (no always-on pull-up: JP3/R10 open?)");
    return false;
  }
  rtc_gpio_pullup_en((gpio_num_t)PIN_KNOB_BTN);
  rtc_gpio_pulldown_dis((gpio_num_t)PIN_KNOB_BTN);
  esp_err_t ext1Err = esp_sleep_enable_ext1_wakeup((1ULL << PIN_KNOB_BTN), ESP_EXT1_WAKEUP_ALL_LOW);
  if (ext1Err != ESP_OK) {
    LOGF("esp_sleep_enable_ext1_wakeup FAILED (err=%d) -- knob will NOT wake the device!\n", (int)ext1Err);
    return false;
  }
  return true;
}

// ── 3.7.62: charge sense helpers (GPIO15 = USB present on soundapp v4.5+) ──
static bool chgReadUsb(uint32_t ms, bool wantAll) {   // wantAll: every sample HIGH; else any sample HIGH
  const uint32_t t0 = millis();
  bool any = false, all = true;
  do {
    const bool h = digitalRead(CHARGE_SENSE_PIN) == HIGH;
    any = any || h;
    all = all && h;
    delay(1);
  } while (millis() - t0 < ms);
  return wantAll ? all : any;
}

static void chgLog(uint8_t what, uint8_t detail) {
  int32_t v[] = {(int32_t)gChg.state(), gChg.usb() ? 1 : 0, (int32_t)gChg.filteredMv(), (int32_t)rtcLastBattMv,
                 (int32_t)rtcChgLayout, (int32_t)rtcChgFalseWakes,
                 sChgDormant ? (int32_t)((millis() - sChgDormantSinceMs) / 1000) : -1};
  remoteLogAdd(RL_CHG, what, detail, v, sizeof(v) / sizeof(*v));
}

// Sleep entry (after the input + knob wakes are armed): add the USB plug-in
// wake (GPIO15 HIGH) when charge sense is active. The ESP32 has one ext0 pin
// and one ext1 mask (one mode); see chgPlanWakeLayout(). Never arms a level
// the line already reads: USB present now -> no USB wake, and *capTimer asks
// the caller to cap the timer at CHG_USB_SLEEP_TIMER_S, so a sleep entered on
// USB (only odd paths do that) re-checks within a minute. Returns a log word.
static const char *chgArmUsbWake(uint8_t dinArm, bool knobArmed, bool *capTimer) {
  rtcChgLayout = CHGW_NONE;
  *capTimer = false;
  if (!gChgActive || !tinDigital()) return "off";
  pinMode(CHARGE_SENSE_PIN, INPUT);
  const bool usbHigh = chgReadUsb(CHG_USB_SETTLE_MS, false);
  const bool cap = rtcChgFalseWakes >= CHG_FALSE_WAKE_MAX;
  const ChgWakeLayout lay = chgPlanWakeLayout(true, !usbHigh, cap, dinArm);
  if (usbHigh) { *capTimer = true; return "NOT armed (USB present now; timer capped)"; }
  if (lay == CHGW_NONE) return cap ? "NOT armed (false-wake cap)" : "NOT armed (the input's release wake owns ext0)";
  rtc_gpio_pullup_dis((gpio_num_t)CHARGE_SENSE_PIN);    // R28 150k is the only pull: an internal
  rtc_gpio_pulldown_dis((gpio_num_t)CHARGE_SENSE_PIN);  // pull-up would make 2.5 V of an absent USB
  esp_err_t e0 = ESP_OK, e1 = ESP_OK;
  if (lay == CHGW_SWAP) {
    e1 = esp_sleep_enable_ext1_wakeup((1ULL << DIGITAL_INPUT_PIN) | (1ULL << CHARGE_SENSE_PIN), ESP_EXT1_WAKEUP_ANY_HIGH);
    if (e1 == ESP_OK) {
      if (knobArmed) e0 = esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_KNOB_BTN, 0);
      else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);
    }
    if (e1 != ESP_OK || e0 != ESP_OK) {   // back to the pre-3.7.62 layout
      esp_sleep_enable_ext0_wakeup((gpio_num_t)DIGITAL_INPUT_PIN, kDinActiveHigh ? 1 : 0);
      if (knobArmed) esp_sleep_enable_ext1_wakeup((1ULL << PIN_KNOB_BTN), ESP_EXT1_WAKEUP_ALL_LOW);
      else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
      LOGF("[chg] USB wake arm FAILED (ext1 %d, ext0 %d) -- input/knob wakes restored, no USB wake\n", (int)e1, (int)e0);
      return "NOT armed (error)";
    }
  } else {
    e0 = esp_sleep_enable_ext0_wakeup((gpio_num_t)CHARGE_SENSE_PIN, 1);
    if (e0 != ESP_OK) {
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);
      LOGF("[chg] USB wake arm FAILED (ext0 %d) -- no USB wake\n", (int)e0);
      return "NOT armed (error)";
    }
  }
  rtcChgLayout = (uint8_t)lay;
  return lay == CHGW_SWAP ? "armed (ext1 GPIO34|GPIO15 HIGH, knob on ext0)" : "armed (ext0 GPIO15 HIGH)";
}

// 3.7.57 (TalkieClockie 1.9.89, ported): a RELEASE wake. The
// previous sleep read GPIO34 pressed at its entry (a finger still on the
// TTP223, or a blip at the rail cut), so it armed ext0 on the release
// (tinArmSleepWakeDigital()); the line now reads released. Nothing for the
// user: re-arm the press wake (+ knob) and sleep out the rest of the planned
// timer (rtcSleepUntilS; rtcWakeTarget / rtcWakeKind unchanged, so the timer
// wake still runs its planned sync). Reached from setup() before the rail,
// the LEDs, the SD card, audio and Wi-Fi: nothing is powered or shown, the
// lamp level is untouched. Never returns.
[[noreturn]] static void releaseWakeSleep() {
  sSleepPath = SLP_INPUT_RELEASE;
  railOff();   // the rail was never on this boot: just defines POWER_CTRL LOW, then released (as every sleep)
  // LED data line: still held LOW from the last sleep (never released on
  // this boot); asserted again exactly as armWakeSourcesAndSleep() does.
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  gpio_hold_en((gpio_num_t)LED_PIN);
  gpio_deep_sleep_hold_en();
  const uint32_t secs = dinResumeSleepSecs(rtcSleepUntilS, (int64_t)time(nullptr));
  const DinArmResult r = tinArmSleepWakeDigital(false, SLP_INPUT_RELEASE, /*afterRailCut=*/false);
  const bool knobOk = armKnobWake();
  bool capT = false;
  const char *usbDesc = chgArmUsbWake((uint8_t)r.arm, knobOk, &capT);   // 3.7.62
  esp_sleep_enable_timer_wakeup((uint64_t)(capT && secs > CHG_USB_SLEEP_TIMER_S ? CHG_USB_SLEEP_TIMER_S : secs) * 1000000ULL);
  Serial.printf("[sleep] release wake #%u: GPIO34 released -> back to sleep, timer %lus (plan kept), touch wake: %s, USB wake: %s\n",
                (unsigned)tinReleaseWakeCount(), (unsigned long)secs, tinDigitalWakeDesc(r.arm), usbDesc);
  Serial.flush();
  crashStage(CS_TOUCH_ARM);
  esp_deep_sleep_start();
  for (;;) {}
}

// The hardware half of going to sleep: LED data-line hold, touch / knob /
// timer wake sources, esp_deep_sleep_start(). Split out of goToSleep() in
// 3.7.8 so setup() can go straight back to sleep after a false touch wake
// without touching SD/WiFi/LEDs that were never brought up. Never returns.
static void armWakeSourcesAndSleep() {
  // 3.7.15: stop the background touch sampler (feeding the tracker what it
  // already buffered) before anything below touches the touch channel (the
  // release wait reads directly; arming reconfigures the channel). No-op on
  // the paths that sleep straight from setup() (sampler never started).
  // 3.7.34: a touch input change from the sync that just ended switches the
  // input now, so this sleep arms the matching wake (touch pad or GPIO34).
  tinApplyPending(nullptr);
  const bool digitalIn = tinDigital();
  tinStopSampler();
  if (!digitalIn) touchSenseLogAwakeEnvelope();   // 3.7.33: ev=tawake (this wake's pad/tracker envelope)

  // Touch wake. Wait (bounded) for a finger to leave the pad -- the wake
  // threshold must come from an UNTOUCHED reading. 3.7.33: still "held"
  // after TOUCH_ARM_RELEASE_WAIT_MS no longer means "sleep without touch
  // wake" (only the knob could wake the light then): the arming below checks
  // the sleep-state window against the previous sleep's reference instead,
  // like every sleep that never ran the awake tracker.
  // 3.7.34: digital input -- DIN_RELEASE_WAIT_MS for a release. 3.7.35: the
  // GPIO34 wake is armed only if the line reads idle after the rail is off
  // (tinArmSleepWakeDigital()); still pressed -> not armed: no wake loop.
  bool padReleased = tinWaitRelease();
  if (!padReleased && !digitalIn) {
    LOGLN("[touch] pad still reads pressed -- arming touch wake from the sleep-state window anyway");
    touchSenseLogPadHeldAtSleep();
  } else if (!padReleased) {
    LOGF("[din] input still pressed after %lu ms at sleep entry\n", (unsigned long)DIN_RELEASE_WAIT_MS);
  }

  // 3.7.15: the click at sleep. Silence + stop the I2S clock before the rail
  // (DAC + amp supply) goes away; ~90 ms, and only if I2S came up this wake.
  // 3.7.44: that quiet-down (plus a fade-out of a running tale) is now the
  // first step of railOff() itself, so no rail-off path can skip it.

  // Deep sleep leaves PERIPHERAL_POWER_PIN undriven (only LED_PIN is held,
  // below). Release it now, so the touch baseline measured next sees the
  // rail exactly the way the sleeping touch FSM will. 3.7.15: a plain
  // switch-off again (3.7.13-3.7.14 PWM-ramped it down over 1 s first); the
  // one helper for every sleep path (this function also serves the
  // low-battery and false-wake paths; the collect/live diagnostic builds call
  // it too). touchSenseArmSleepWake() still waits TOUCH_ARM_SETTLE_MS after
  // the release before it samples. 3.7.44: driven LOW for RAIL_OFF_LOW_HOLD_MS
  // first (PCB v4.3 mute network).
  railOff();

  // Blank + hold the WS2812 data line LOW through deep sleep so it can't
  // latch a random pixel from a floating pin. 3.7.61: the strip's supply is
  // VBAT_SW (switched, J5 -- the old comment here said always-on 3V3); the
  // line was already driven LOW by railOff()'s pin park (bus_park.h) before
  // the rail went off, never HIGH into the unpowered strip.
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  gpio_hold_en((gpio_num_t)LED_PIN);
  gpio_deep_sleep_hold_en();

  // Measures a fresh untouched baseline now (WiFi/OLED/audio off, rail
  // released) and writes baseline - margin into the touch hardware. NOT
  // TOUCH_THRESHOLD-style fixed numbers any more: on classic ESP32 the
  // Arduino core ignores touchSleepWakeUpEnable()'s threshold argument and
  // the wake threshold was silently the core's own 98.5 %-of-first-reading
  // auto-benchmark (see touch_sense.cpp).
  // 3.7.33: on EVERY path (padHeld included), and the sleep state is
  // asserted first: Wi-Fi off, rail released. Each entry logs what it armed
  // (ev=sarm: path, base, thr, hw readback, rail/Wi-Fi while measuring).
  const bool wifiWasOn = WiFi.getMode() != WIFI_OFF;
  if (wifiWasOn) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
  const bool railWasOn = railIsOn();
  if (railWasOn) railOff();
  const char *wakeDesc = "touch pad";
  uint8_t dinArm = DIN_ARM_NONE;   // 3.7.62: what the digital input armed (the USB wake fits around it)
  if (!tinPlanSleepWake(tinCfg(), false).touchPad) {
    // 3.7.34: digital -- ext0 on GPIO34 at the active level; touch-pad wake
    // stays off (ESP32: ext0 can't be combined with it). 3.7.35: never at the
    // level the line reads now (rail off). 3.7.57: still pressed after the
    // bounded release wait -> wake on the RELEASE (then straight back to
    // sleep, press armed) instead of no input wake at all. ev=tinput sleep.
    {
      const DinArmResult dr = tinArmSleepWakeDigital(!padReleased, sSleepPath);
      dinArm = (uint8_t)dr.arm;
      wakeDesc = tinDigitalWakeDesc(dr.arm);
    }
  } else {
  touchSenseArmSleepWake(true, !padReleased);
  {
    const TouchSleepArmInfo a = touchSenseLastSleepArm();
    int32_t v[] = {(int32_t)a.base, (int32_t)a.thr, (int32_t)a.hwThr, (int32_t)a.spread, a.margin, a.steady ? 1 : 0,
                   a.looksTouched ? 1 : 0, a.padHeld ? 1 : 0, a.tries, (int32_t)a.ms, (int32_t)a.prevBase,
                   (int32_t)a.awakeBase, railWasOn ? 1 : 0, wifiWasOn ? 1 : 0};
    remoteLogAdd(RL_SARM, sSleepPath, a.result, v, sizeof(v) / sizeof(*v));
    if (a.result != 1) wakeDesc = "touch pad NOT ARMED";
    LOGF("[sleep] path %u armed touch wake: base=%lu thr=%lu hw=%lu (%s)%s%s\n", sSleepPath, (unsigned long)a.base,
         (unsigned long)a.thr, (unsigned long)a.hwThr, a.result == 1 ? "ok" : "NOT ARMED",
         railWasOn ? " [rail was still on]" : "", wifiWasOn ? " [Wi-Fi was still on]" : "");
  }
  }   // 3.7.34: capacitive

  const bool knobArmed = armKnobWake();   // 3.7.57: split out; 3.7.61: only if GPIO39 reads idle
  bool chgCapTimer = false;
  const char *usbDesc = chgArmUsbWake(dinArm, knobArmed, &chgCapTimer);   // 3.7.62: USB plug-in wake

  // 3.7.18: once a day at DAILY_SYNC_HOUR:MINUTE local (was every hour,
  // WAKE_POLL_US) -- see planTimerWakeUs() / daily_schedule.h.
  uint64_t timerUs = sConsoleSleepS ? (uint64_t)sConsoleSleepS * 1000000ULL   // 3.7.61: console `sleep <s>`
                                    : planTimerWakeUs();
  if (chgCapTimer && timerUs > (uint64_t)CHG_USB_SLEEP_TIMER_S * 1000000ULL)   // 3.7.62: asleep ON USB: re-check soon
    timerUs = (uint64_t)CHG_USB_SLEEP_TIMER_S * 1000000ULL;
  esp_sleep_enable_timer_wakeup(timerUs);
  // 3.7.57: one line on EVERY sleep, whatever LOG_ENABLED says -- the last
  // thing a serial monitor shows before the silence of deep sleep.
  Serial.printf("[sleep] path %u: timer %llus, touch wake: %s, knob wake: %s, USB wake: %s\n", (unsigned)sSleepPath,
                (unsigned long long)(timerUs / 1000000ULL), wakeDesc, knobArmed ? "armed" : "NOT armed (GPIO39 low)",
                usbDesc);
  Serial.flush();
  crashStage(CS_TOUCH_ARM);   // last breadcrumb before sleeping (a reset after this = during sleep entry)
  esp_deep_sleep_start();
}

// ══════════════════════════════════════════════════════════════════════════
//  Touch: see touch_sense.cpp (baseline-relative, since 3.7.8)
// ══════════════════════════════════════════════════════════════════════════

// Average several ADC reads of the battery-sense pin and scale by the
// divider ratio to get resting VBAT in millivolts. Thin wrapper around the
// shared battery_util library (which does the actual legacy-ADC1 read).
static uint32_t readBatteryMv() {
  return readBatteryMv(BATTERY_ADC_CHANNEL, BATTERY_DIVIDER_RATIO, BATTERY_ADC_SAMPLES);
}

// If resting VBAT is below BATTERY_LOW_MV: quick red flash(es) then
// deep-sleep. If it's below the lower BATTERY_CRITICAL_MV: skip the flash
// entirely and sleep immediately. Either way, running WiFi/audio/SD on a
// depleted cell would deep-discharge it further. Called at the top of
// setup(), before WiFi/SD/audio spin up. Mirrors TalkieClockie's
// abortIfBatteryLow() exactly (same shared battery_util call, same
// LOW/CRITICAL two-tier behaviour) -- see that project's main.cpp for the
// original.
static void abortIfBatteryLow() {
  uint32_t mv = readBatteryMv();
  rtcLastBattMv = (uint16_t)(mv > 0xFFFF ? 0xFFFF : mv);   // 3.7.31: hourly syncs pause below HOURLY_SYNC_MIN_MV
  LOGF("[batt] VBAT=%lu mV (low=%d critical=%d)\n",
       (unsigned long)mv, BATTERY_LOW_MV, BATTERY_CRITICAL_MV);
  if (mv >= BATTERY_LOW_MV) return;  // healthy -- proceed with normal boot/wake
  if (chgKeepAwake()) {   // 3.7.62: on USB the light runs from the charger; a low cell is just charging
    LOGLN("[batt] low, but USB is present (charging) -- no low-battery sleep");
    return;
  }

  if (mv >= BATTERY_CRITICAL_MV) {
    LOGLN("[batt] LOW -- red flash, back to sleep");
    railSoftOn();  // power the LED rail for the flash (3.7.13: soft start)
    setupLed();
    ledSetSolidImmediate(0x000000);  // first frame the newly-powered strip sees must be black, not whatever garbage the data line floated at during power-up
    ledPulseN(COLOR_SD_ERROR, 1);    // one quick red pulse -- COLOR_SD_ERROR is already this project's red constant, reused rather than defining a second identical red
  } else {
    LOGLN("[batt] CRITICAL -- skipping flash, straight to sleep");
  }

  // No release-wait here any more: goToSleep() -> armWakeSourcesAndSleep()
  // waits (bounded) for the pad to be released before it measures the
  // wake baseline, for every path into sleep. (The old wait here was
  // unbounded against the fixed threshold.)
  sSleepPath = SLP_LOW_BATTERY;
  goToSleep(false);  // re-arms touch + timer wake, sleeps (3.7.18: no stale-calibration top-up on a low cell)
}

// ══════════════════════════════════════════════════════════════════════════
//  Input handling
// ══════════════════════════════════════════════════════════════════════════
static void cycleLamp() {
  if (sChgDormant) {   // 3.7.62: a tap while dormant = the touch wake's lamp step (from the hidden level)
    sChgDormant = false;
    LOGLN("[chg] touch while idle on USB -> awake (lamp step)");
  }
  lampIdx++;
  if (lampIdx >= LAMP_LEVELS) lampIdx = -1;
  // Gradual crossfade between lamp levels (including to/from off) --
  // previously this snapped instantly via applyLeds()'s plain
  // ledSetMode(LED_MODE_SOLID, ...) call, a hard jump between levels
  // rather than the smooth transition every OTHER lamp-affecting flow in
  // this file already gets (sync end, playback end -- see their own
  // ledFadeToBlocking() call sites). Skipped while PLAYING/unseenMessages
  // are active: applyLeds()'s own priority order means the lamp isn't
  // even what's actually showing in that case (rainbow/pulse takes over)
  // -- fading toward a colour the strip won't display would be a no-op
  // at best, a visible wrong-colour flash at worst.
  if (appState == PLAYING || unseenMessages) {
    applyLeds();
    return;
  }
  // Non-blocking crossfade (3.7.8). It used to be ledFadeToBlocking(), which
  // froze loop() -- and so touch sampling -- for LED_FADE_MS (250 ms) after
  // every press: with quick taps the release + next press fell inside that
  // window and merged into one press (missed brightness steps). ledFadeTo()
  // updates led_util's mode/colour bookkeeping itself. No applyLeds() after
  // it: applyLeds() re-applies brightness, which re-renders the mode
  // immediately and would cut the fade short.
  ledFadeTo(lampIdx >= 0 ? lampColor() : 0, LED_FADE_MS);
  // 3.7.62: the crossfade lands on the plain level / black; the charging
  // pulse (or amber / green) takes over from there (chgTick()).
  if (chgIndicating()) sChgReapplyAtMs = (millis() + LED_FADE_MS + 20) | 1;
}

// The completed hold-to-sync (TOUCH_SYNC_HOLD_MS of continuous touch).
static void runHoldSync(uint32_t now) {
  // Undo the lamp cycle this press already performed on its way down:
  // the user asked for a sync. The poll's own cues paint over the strip,
  // and every pollAndSync exit calls applyLeds() -- so the lamp lands
  // back on its pre-press level (or off) once the sync is done.
  lampIdx = lampBeforeTouch;
  LOGF("Touch: hold complete (%lu ms continuous) -- forcing poll\n", (unsigned long)touchHold.heldMs(now));
  touchSenseLogHold(1, touchHold.heldMs(now));
  syncTrigger = SYNC_TRIGGER_HOLD;
  screenOn();
  // Fade the lamp (or off) out to black, then fade the whole strip in
  // to solid blue -- a clean hand-off exactly at the hold mark, not a
  // fill that tracked hold progress.
  ledFadeToBlocking(0, LED_FADE_MS);
  ledFadeToBlocking(COLOR_SYNC_BLUE, LED_FADE_MS);
  ledAlreadyBlueFromHold = true;   // strip is already blue -- pollAndSync skips its own redundant blue fade-in
  pollAndSync(true);
  showHome();
}

// All touch decisions come from touchSenseUpdate() (touch_sense.cpp):
// baseline-relative press/release with hysteresis + confirm-poll debounce.
// 3.7.15: one call drains every sample the background sampler buffered since
// the last loop() pass, so it reports edge COUNTS (a whole quick tap can fall
// between two calls); the lamp cycles once per press edge.
// 3.7.16: also called from setup() on a touch wake (setupServiceTouch()).
static void handleTouch() {
  static uint32_t lastSampleMs = 0;

  if (touchHoldSyncPending && !touchInSetup) {   // a hold completed during setup()
    touchHoldSyncPending = false;
    if (appState != PLAYING) runHoldSync(millis());
  }

  uint32_t now = millis();
  if (now - lastSampleMs < TOUCH_SAMPLE_MS) return;
  lastSampleMs = now;

  TouchEdges edges;
  touchSenseSetUiState(oledIsOn(), (int8_t)lampIdx, appState == PLAYING);   // 3.7.27: ev=tpress state
  bool isDown = tinUpdate(&edges);   // 3.7.34: capacitive pad or the GPIO34 digital input

  if (touchNeedRelease) {
    // A finger already on the pad after a non-touch wake: ignored until it
    // has been released once, and it can't start a hold-to-sync either. The
    // tracker was seeded "pressed", so any press edge in this batch came
    // after that release and is a real new press.
    if (edges.releases || !isDown) { touchNeedRelease = false; touchHold.update(false, now); }
    else {
      touchHold.cancel();
      // 3.7.39: a digital input that reads pressed from boot on (no TTP223
      // module + a pull-up) must not keep the light awake: touchWasDown blocks
      // the lamp-off/screen-off sleep, which only matters for the pad (a finger
      // still on it would wake the light again at once). The GPIO34 sleep entry
      // doesn't arm the input while it reads pressed (no wake loop).
      touchWasDown = tinDigital() ? false : isDown;
      return;
    }
  }

  // The press that woke the device from deep sleep: the tracker was seeded
  // "pressed" by touchSenseBegin() and setup() already cycled the lamp for it,
  // so it is not a press edge. Its hold-to-sync timer was started by
  // touchHold.wakePress() at the confirmed wake press (3.7.13); a release
  // before or after this point ends it, like any other press.
  if (touchWakeHold) touchWakeHold = false;

  for (uint8_t i = 0; i < edges.presses; i++) {
    // The lamp answers the press itself, not the release -- waiting for the
    // finger to lift felt laggy. A press that grows into a hold-to-sync is
    // a sync request, not a lamp change, and undoes this below.
    lastInputMs     = millis();
    // 3.7.17: no visual feedback for touches while a tale plays. Up to
    // 3.7.16 every press still ran cycleLamp(): lampIdx stepped silently
    // (so the lamp came back at a different level -- or off -- when the
    // tale ended) and its applyLeds() re-applied brightness, which restarts
    // the playback rainbow's fade-in from black (a visible blink on every
    // touch, e.g. each touch-and-turn seek). The touch itself still counts:
    // touchWasDown (below) gates the knob's seek (JOG_SECONDS) in
    // handleEncoder(), and lastInputMs is still bumped.
    lampBeforeTouch = lampIdx;   // (a hold that completes after the tale stopped restores this)
    if (appState == PLAYING) continue;
    cycleLamp();
    // 3.7.43-3.7.49: a tap on the activation screen also toggled its view
    // (text <-> QR), like a knob click. 3.7.50 (Zvika): touch changes nothing
    // there -- only the knob press shows the code (activation_state.h
    // actTapIgnoredOn()). The lamp step above and the hold-to-sync below stay.
    if (!touchInSetup && oledIsOn() && !trackMenuOpen && actTapIgnoredOn(currentActScreen())) {
      LOGLN("[act] touch tap on the activation screen: ignored (knob press shows the code)");
    }
    // 3.7.48: a tap on the QR of an activated light with no tales (or on the
    // guide itself) shows the guidance screen; the hold-to-sync below is
    // unaffected (a hold that completes syncs as before).
    else if (!touchInSetup && oledIsOn() && !trackMenuOpen && appState == BROWSING &&
             actTapShowsGuide(currentActScreen(), deviceAuthNeedsActivation(), viewCount))
      showGuide();
    // 3.7.46: a tap on "No internet" / "No code yet" = a click there (Wi-Fi
    // setup again / retry); a tap on a dark unactivated light is a wake.
    else if (!touchInSetup && oledIsOn() && !trackMenuOpen && setupScreen == SETUP_ACT_STATUS && gAct.clickIsAction())
      actExec(gAct.onClick(millis(), deviceAuthCode()[0] != 0));
    else if (!touchInSetup && !oledIsOn() && deviceAuthNeedsActivation()) showHome();
    // 3.7.16: press-to-lamp latency (ev=tapl), measured on the first edge of
    // the batch: the 1 -> 2 step after a touch wake is logged apart.
    if (i == 0) {
      touchSenseNoteLampStep(edges.firstPressMs, millis(), touchWakeFirstPending, touchInSetup);
      if (touchWakeFirstPending && touchInSetup) touchWakeFirstEdgeMs = edges.firstPressMs;
      touchWakeFirstPending = false;
    }
  }

  // Sync-hold gesture: TOUCH_SYNC_HOLD_MS (5 s since 3.7.23) of CONTINUOUS touch forces a
  // poll -- TouchHoldTimer (touch_logic.cpp, native-tested) decides: it
  // starts at a press edge seen while awake (or the confirmed wake press) and
  // restarts on any confirmed release. The lamp stays whatever cycleLamp()
  // set on press for the entire hold (no fill/progress); only once the hold
  // completes does the lamp fade out and the strip fade in to solid blue.
  // 3.7.16: the hold counts presses that began with a SHARP edge (or the
  // confirmed wake press) for as long as the tracker holds them pressed
  // against the baseline frozen at that edge -- touchSenseHoldEligible().
  // 3.7.14-3.7.15 timed DEEP presses only (>= 15 %), which real light holds
  // (12-20 % on Zvika's unit) kept dropping out of. A drift of the untouched
  // level has no sharp edge, and the post-sync shift (<= 7.4 %) can't make a
  // press at all below the 10 % press line, so 3.7.14's double sync stays
  // fixed. Every press still cycles the lamp above.
  // 3.7.15: a release inside this batch ends any running hold first (even if
  // the batch ends pressed again), so a release + re-press can't extend it.
  // 3.7.16: the gap rule only applies when samples were lost (edges.continuous).
  if (edges.releases && isDown) touchHold.update(false, now);
  bool wasLong = touchHold.fired();
  if (touchHold.update(isDown && tinHoldEligible(), now, edges.continuous)) {
    lastInputMs = millis();
    // A long touch never interrupts a story: syncing would have to stop
    // playback to do its blocking work. While playing, the press does
    // nothing visible at all (3.7.17; it used to cycle the lamp).
    if (appState == PLAYING) {
      LOGLN("Touch: hold during playback -- ignored, no poll");
    } else if (touchInSetup) {
      touchHoldSyncPending = true;   // loop()'s first handleTouch() runs it
    } else {
      runHoldSync(now);
    }
  }

  if (!isDown && touchWasDown) {
    if (!wasLong) lastInputMs = millis();   // short touch: lamp already cycled on press
  } else if (edges.releases && !wasLong) {
    lastInputMs = millis();                 // a whole tap inside one batch
  }

  touchWasDown = isDown;
}

static void handleEncoder() {
  int delta = encoderConsumeDelta();
  // 3.7.43: turning the knob on the activation screen (either view) does
  // nothing -- no view change and no restart of its 2 min screen time.
  if (delta != 0 && oledIsOn() && !trackMenuOpen && appState != PLAYING && onActSessionScreen()) delta = 0;   // 3.7.46: + status screens
  if (delta != 0) {
    lastInputMs = millis();

    if (trackMenuOpen) {
      trackMenuIndex += delta;
      if (trackMenuIndex < 0) trackMenuIndex = 0;
      if (trackMenuIndex > TRACK_MENU_ITEMS - 1) trackMenuIndex = TRACK_MENU_ITEMS - 1;
      renderTrackMenu();
    } else if (appState == PLAYING) {
      if (touchWasDown) {
        // Touch pad held while turning the knob -- fast-forward/rewind
        // (existing jog behaviour, now gated behind the touch hold).
        jogAudio(delta * JOG_SECONDS);
        seekChangedAtMs = millis();   // shows the seek overlay until SEEK_OVERLAY_HOLD_MS after this
      } else {
        // Knob alone during playback -- volume. Local-only override,
        // persisted to NVS only at stop/end (persistVolumeIfChanged), not
        // synced to the server -- a future sync overwrites it with the
        // server's defaultVolumePct, known accepted limitation.
        int pct = (int)cfgVolumePct + delta * VOLUME_STEP_PCT;
        if (pct < 0)   pct = 0;
        if (pct > 100) pct = 100;
        applyDeviceConfig(cfgBrightnessPct, (uint8_t)pct, cfgOledTimeoutSec, cfgSleepTimeoutSec, false);
        volumeChangedAtMs = millis();   // shows the volume overlay until VOLUME_OVERLAY_HOLD_MS after this
      }
    } else {
      if (!oledIsOn()) showHome();   // 3.7.43: was showBrowser() -- an unactivated light wakes its screen on the text view
      else {
        // 3.7.20: rows come from the SD catalog; timed for ev=cat browse_max_ms
        uint32_t t0 = millis();
        selectView(selectedView + delta);
        showBrowser();
        uint32_t dt = millis() - t0;
        if (dt > browseMaxMs) browseMaxMs = dt;
      }
    }
  }

  static bool knobLongHandled = false;
  knobPressed();
  // 3.7.31: a knob press made during a silent sync that is still held when
  // the light wakes from it was the wake action: its long-press / release
  // must not open the menu or start a tale.
  if (knobGate.swallow) {
    knobGate.click(knobReleased(), knobHeldMs() > 0);
    if (!knobGate.swallow) { knobLongHandled = false; lastInputMs = millis(); }
  } else {
  if (!knobLongHandled && knobHeldMs() >= LONG_PRESS_MS) {
    knobLongHandled = true;
    lastInputMs = millis();
    if (appState == BROWSING && oledIsOn() && !trackMenuOpen &&
        setupScreen == SETUP_NONE && viewCount > 0) {
      openTrackMenu();
    }
  }

  if (knobReleased()) {
    bool wasLong = knobLongHandled;
    knobLongHandled = false;
    lastInputMs = millis();

    if (!wasLong) {
      if (trackMenuOpen) {
        execTrackMenu();
      } else if (!oledIsOn()) {
        showHome();
      } else if (appState == BROWSING && setupScreen == SETUP_ACT_STATUS) {
        // 3.7.46: the activation session's status screens: a click on
        // "No internet" opens Wi-Fi setup again, on "No code yet" retries;
        // nothing on "Connecting..." / "Activated!".
        if (gAct.clickIsAction()) actExec(gAct.onClick(millis(), deviceAuthCode()[0] != 0));
      } else if (appState == BROWSING) {
        // 3.7.21: QR -> activation screen (while the key isn't activated) ->
        // list (or back to the QR on an empty light).
        // 3.7.43: the activation screen's two views toggle (text <-> QR);
        // it is left only by activating (the next sync's showHome()).
        // 3.7.45: activation_state.h actClickWhileBrowsing() (native-tested).
        // 3.7.50: on the QR a press shows the code view for 3 s.
        // 3.7.51: on the code view a press goes straight back to the QR.
        switch (actClickWhileBrowsing(currentActScreen(), deviceAuthNeedsActivation(), viewCount)) {
          case ACLK_SHOW_ACT_QR:    showActivationQr(); break;
          case ACLK_SHOW_ACT_TEXT:  showActivationCode(true); break;
          case ACLK_SHOW_LIST:      showBrowser();      break;
          case ACLK_SHOW_DEVICE_QR: showDeviceQr();     break;
          case ACLK_START_TALE:     startSelected();    break;
          case ACLK_SHOW_GUIDE:     showGuide();        break;   // 3.7.48: no tales
        }
      } else {
        stopToBrowsing();
      }
    }
  }
  }   // 3.7.31: !knobSwallow

  // PIN_CONFIRM_BTN is real-but-dead functionality on this product -- see
  // constants.h's PIN_CONFIRM_BTN comment. It only ever bumped lastInputMs
  // in the original TaleLight (deferring idle/sleep timeout), and this
  // migration keeps that exact behaviour without inventing new semantics
  // for it.
  if (confirmPressed()) {
    lastInputMs = millis();
  }

  if (backPressed()) {
    lastInputMs = millis();
    if (trackMenuOpen) closeTrackMenu();
  }
  if (backHeldMs() >= BACK_ERASE_HOLD_MS) {
    eraseWifiAndRestart();
  }
}

// ══════════════════════════════════════════════════════════════════════════
//  Setup & loop
// ══════════════════════════════════════════════════════════════════════════
static void drainStartupInputs() {
  unsigned long until = millis() + 2 * DEBOUNCE_MS + 10;
  while (millis() < until) { updateEncoderButtons(); delay(5); }
  knobPressed(); knobReleased(); confirmPressed(); backPressed();
}

// 3.7.16: touch service between setup()'s init steps on a touch wake. Up to
// 3.7.15 nothing sampled the pad from the wake confirm until the very end of
// setup() (SD mount, catalog, OLED, WiFi config, I2S + decoder warm-up,
// input drain), so the first press after the wake -- the 1 -> 2 step -- was
// answered only when loop() started, or lost outright if the finger was
// already off again by then (the tracker, still holding the seeded wake
// press, saw no edge). Now the background sampler runs from the moment the
// rail is up and this drains it after each step, exactly like loop() does:
// the step's lamp change starts as soon as the current init step returns,
// and the fade is run to its end here (loop()'s ledTick() isn't running yet)
// while the sampler keeps collecting.
static void setupServiceTouch() {
  if (!touchInSetup) return;
  handleTouch();
  ledFinishFade();
}

// OLED bring-up (I2C + panel init; the panel comes up ON and blank).
// 3.7.31: its own function -- a silent sync skips it, and input during the
// sync runs it afterwards.
static bool sOledFound = false;   // 3.7.61: bring-up result ([boot] timeline line)
static void bringUpOled() {
  static bool up = false;   // 3.7.32: once per boot (the 02:00 sync's wake path may ask again)
  if (up) return;
  up = true;
  OledConfig oledCfg;
  oledCfg.sdaPin       = I2C_SDA_PIN;
  oledCfg.sclPin       = I2C_SCL_PIN;
  oledCfg.i2cAddr      = OLED_ADDR;
  oledCfg.resetPin     = OLED_RESET_PIN;
  oledCfg.widthPx      = OLED_WIDTH;
  oledCfg.heightPx     = OLED_HEIGHT;
  oledCfg.rowCapPx     = OLED_ROW_CAP_PX;
  oledCfg.rowPadPx     = OLED_ROW_PAD_PX;
  oledCfg.smallFontHPx = OLED_SMALL_FONT_H_PX;
  oledCfg.scrollLingerMs = SCROLL_LINGER_MS;
  oledCfg.scrollStepMs   = SCROLL_STEP_MS;
  oledCfg.scrollStepPx   = SCROLL_STEP_PX;
  oledCfg.rotate180      = gScrRot.r180;   // 3.7.40: NVS value, set before the first draw
  crashStage(CS_OLED);
  // 3.7.28: announced before AND after: on 11-07 (3.7.27) the bring-up moved
  // the untouched reading by ~-125 (1202 -> 1077) and, announced only after
  // setupOled() returned, the drop was taken for a finger (phantom lamp step,
  // then a hold-to-sync 5 s later with nobody touching).
  touchSenseNoteStateChange(TSTEP_OLED_ON);
  setupOled(oledCfg);
  if (oledIsOn()) touchSenseNoteStateChange(TSTEP_OLED_ON);   // 3.7.26 (F1): setupOled() turns the panel on
  // 3.7.61: one line, so a bench log shows the OLED came up after the boot
  // released the deep-sleep pin isolation (railParkReleaseHolds()).
  sOledFound = oledIsOn();
  LOGF("[oled] %s\n", sOledFound ? "ready (0x3C answered)" : "NOT FOUND at 0x3C");
}

// ══════════════════════════════════════════════════════════════════════════
//  3.7.31: hourly SILENT content sync -- 3.7.32: input ABORTS a background sync
// ══════════════════════════════════════════════════════════════════════════
// A timer wake whose plan was an hourly slot (planSyncSleep()): rail + SD +
// Wi-Fi, pollAndSync(false) (deviceState -> tales + config; never the
// firmware check), no OLED, no strip (led_util silent mode), no audio, no
// post-sync calibration; then deep sleep. 3.7.32: the 02:00 full background
// sync (also a timer wake, also no firmware check) runs through the same
// function with silent = false (its screen/lamp handling unchanged).
//
// Input during it: two tasks pinned to core 1 -- Wi-Fi and lwIP (and the
// esp_timer task feeding the touch sampler) run on core 0 in this core's
// sdkconfig; the loop task doing the sync's TLS/HTTP/SD work runs on core 1
// at priority 1, below both tasks, so they preempt it whenever they wake:
//  - input monitor (SILENT_MONITOR_TASK_PRIO, every TOUCH_SAMPLE_MS): drains
//    the touch sampler into the tracker (under gTouchMx; the sync takes it
//    only around its own short touch calls), polls the encoder/knob, and
//    feeds SilentSyncInput (silent_sync.h). 3.7.32: the first interaction
//    asks the sync to ABORT (gSyncAbort.request(), sync_abort.h) and kicks
//    the network every poll until the sync has stopped (netAbortKick():
//    shuts the open TCP sockets down so a blocked TLS handshake / response
//    wait / body read returns at once, and stops a running Wi-Fi scan).
//  - blink task (SILENT_BLINK_TASK_PRIO): after SILENT_ABORT_BLINK_GRACE_MS
//    (an abort that is over by then never blinks), pixel SILENT_BLINK_PIXEL
//    green at the owner's brightness, 500 ms on / 500 ms off, edges timed
//    from the first frame (no drift), straight to the I2S1 DMA bus, until
//    the sync has stopped. It takes no lock the sync can hold (no SD/SPI, no
//    Wi-Fi/lwIP, no Serial, no remote-log ring; the touch-tracker state-change
//    note is a short spinlock) and is the only strip user while silent. Each
//    frame is announced to the touch tracker as an LED state change.
// After the sync both tasks stop, then SilentSyncInput::finish() decides:
// no input -> goToSleep(); input -> a normal wake for it (lamp step and/or
// home screen), and setup() continues as for that wake. An aborted sync
// counts as not done (pollAndSync() doesn't stamp it): see sync_abort.h.
static SilentSyncInput   sSilentIn;
// 3.7.33: the per-sample touch qualifier (silent_sync.h) the tracker feeds
// during the sync and its quiet confirmation (touchSenseSetSilentGate()).
static SilentTouchGate   sTouchGate;
// 3.7.33: during the quiet confirmation the blink frames are not announced
// as touch state changes (a single pixel moved the level 0 counts: ev=tstep
// led_n=32 led_d=0, 11-10 12:58) -- they would blank the tracker 140 ms of
// every 500 ms just when a touch is expected.
static volatile bool     sBlinkQuiet = false;
static volatile bool     sMonStop = false, sBlinkStop = false;
static volatile uint32_t sBlinkFrames = 0;
static volatile uint8_t  sAbortReq = 0xFF;   // 3.7.32: AbortReq of the latch (0xFF = no input)
static TaskHandle_t      sMonTask = nullptr, sBlinkTask = nullptr;
static SemaphoreHandle_t sMonDone = nullptr, sBlinkDone = nullptr;
static uint32_t          sSilentT0 = 0;

// 3.7.32: make the blocked network call of an aborting sync return now.
// Every TCP socket open during a background sync belongs to it (API, tale
// downloads, debug log; SNTP and DNS use raw lwIP, not sockets): shutdown()
// marks a socket's receive box invalid (LWIP_NETCONN_FULLDUPLEX), so a read
// blocked or polling in another task fails with ENOTCONN instead of waiting
// for its timeout; the owner still closes it as usual. A socket still in TCP
// connect can't be shut down -- the next poll (10 ms) gets it once it has
// connected. A Wi-Fi scan is stopped only inside autoConnect() (never while
// the loop task starts/stops the driver).
static void netAbortKick() {
  for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; fd++) {
    int type = 0;
    socklen_t len = sizeof(type);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0 && type == SOCK_STREAM) {
      lwip_shutdown(fd, SHUT_RDWR);
    }
  }
  if (sWifiScanKickOk) esp_wifi_scan_stop();
}

// 3.7.33: every phase step of a background sync (Wi-Fi connect, clock, each
// HTTPS request, download start/end, commit, log upload) changes what the
// radio, the TLS stack and the SD card are doing -- the sync's activity is
// what dipped the pad in the 11-10 phantoms -- so each one is a firmware
// state change for the touch tracker (re-baseline, never a press), and the
// download phases (SD write bursts) are announced as TSTEP_SD.
static void syncPhaseStep(uint8_t phase) {
  touchSenseNoteStateChange((phase == SPH_DOWNLOAD || phase == SPH_BETWEEN) ? TSTEP_SD : TSTEP_NET);
}

static void silentBlinkTask(void *) {
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);   // the monitor's latch (or the end of the sync)
  // 3.7.32: an abort that is over within the grace shows no blink at all.
  if (!sBlinkStop) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SILENT_ABORT_BLINK_GRACE_MS));
  if (!sBlinkStop) {
    const TickType_t start = xTaskGetTickCount();
    while (!sBlinkStop) {
      const uint32_t elapsed = (uint32_t)(xTaskGetTickCount() - start) * portTICK_PERIOD_MS;
      const bool on = silentBlinkOn(elapsed);
      ledSilentSinglePixel(SILENT_BLINK_PIXEL, on ? silentBlinkGreen(cfgBrightnessPct) : 0);
      sBlinkFrames = sBlinkFrames + 1;
      if (!sBlinkQuiet) touchSenseNoteStateChange(TSTEP_LED);
      const uint32_t inPeriod = elapsed % SILENT_BLINK_PERIOD_MS;
      const uint32_t waitMs = on ? SILENT_BLINK_ON_MS - inPeriod : SILENT_BLINK_PERIOD_MS - inPeriod;
      ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs ? waitMs : 1));   // the stop notification ends it at once
    }
    ledSilentSinglePixel(SILENT_BLINK_PIXEL, 0);   // dark again
    touchSenseNoteStateChange(TSTEP_LED);
  }
  xSemaphoreGive(sBlinkDone);
  vTaskDelete(nullptr);
}

static void silentMonitorTask(void *) {
  TickType_t last = xTaskGetTickCount();
  while (!sMonStop) {
    SilentPoll p;
    {
      TouchLock lk;
      TouchEdges e;
      p.touchDown = tinUpdate(&e);
      p.touchQualified = tinTakeQualified();   // 3.7.33: SilentTouchGate, not the press edge (3.7.34 digital: press edges)
      p.touchArmed = tinArmed();
    }
    updateEncoderButtons();
    p.encDetents = encoderConsumeDelta();
    p.knobPressed = knobPressed();
    if (sSilentIn.onPoll(p, millis())) {
      // 3.7.32: stop the sync at its next safe point instead of waiting for it.
      const AbortReq ar = gSyncAbort.request(millis());
      sAbortReq = (uint8_t)ar;
      // The 02:00 sync isn't silent: from here on the blink owns the strip
      // (the loop task makes no LED call during a background sync's content
      // phase, so nothing else is on the bus).
      if (!ledSilent()) ledSetSilent(true);
      if (ar == ABORT_ACCEPTED) netAbortKick();
      LOGF("[ssync] %s during the background sync (%lu ms in, phase %s) -> %s\n",
           sSilentIn.first() == SILENT_FIRST_TOUCH ? "touch" : "knob", (unsigned long)(millis() - sSilentT0),
           syncPhaseName(gSyncAbort.requestPhase() ? gSyncAbort.requestPhase() : gSyncAbort.phase()),
           ar == ABORT_ACCEPTED ? "ABORT" : ar == ABORT_NOT_NEEDED ? "nothing left to abort" : "not abortable");
      if (sBlinkTask) xTaskNotifyGive(sBlinkTask);
    } else if (gSyncAbort.requested() && !gSyncAbort.aborted()) {
      netAbortKick();   // until the sync has stopped (a socket opened meanwhile, a TCP connect that completed)
    }
    vTaskDelayUntil(&last, pdMS_TO_TICKS(TOUCH_SAMPLE_MS));
  }
  xSemaphoreGive(sMonDone);
  vTaskDelete(nullptr);
}

// ══════════════════════════════════════════════════════════════════════════
//  3.7.46: the activation session of an unactivated light (activation_flow.h)
// ══════════════════════════════════════════════════════════════════════════
// 3.7.48: everything here runs in the loop task. The join and
// each poll go through the same request code as every sync -- the 3.7.46
// worker task's requests never reached the server from a real light. A join
// or poll blocks loop() while it runs (a poll: one TLS handshake, ~1-2 s);
// meanwhile touch edges collect in the touch sampler, knob turns in the
// encoder ISR, and the knob BUTTON is sampled by the input pump below, so a
// click made during it still arrives afterwards. The blocking parts of path
// b/c (the connect with the portal) show a status / "WiFi Setup" screen.
// pollAndSync() and goToSleep() end the session first.

// ev=act: one record per session (remote_log.cpp kAct).
struct ActStats {
  bool     open = false;
  uint8_t  path = ACTLP_SAVED_CODE;
  uint32_t t0 = 0, firstAnsMs = 0;
  uint16_t polls = 0, fails = 0, joins = 0, joinFails = 0;
  int32_t  lastHttp = 0, tlsErr = 0;
  uint32_t largestMin = 0;
};
static ActStats sActStats;
static ActPollTimer sActPoll;
// sActDeferred (declared at the top): RUN_CONNECT / RUN_PROVISION asked for
// by a showHome() (which can run inside setup()); actSessionTick() runs them.
static const uint16_t ACT_DEFER_MASK = AFA_RUN_CONNECT | AFA_RUN_PROVISION;

static void actStatsNoteHeap() {
  const uint32_t l = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  if (l < sActStats.largestMin) sActStats.largestMin = l;
}

static void actStatsBegin(uint8_t path) {
  sActStats = ActStats();
  sActStats.open = true;
  sActStats.path = path;
  sActStats.t0 = millis();
  sActStats.largestMin = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}

static void actStatsEnd(uint8_t how) {
  ActStats &s = sActStats;
  if (!s.open) return;
  s.open = false;
  const uint32_t ms = millis() - s.t0;
  int32_t v[] = {s.polls, s.fails, s.joins, s.joinFails, s.lastHttp, s.tlsErr,
                 (int32_t)s.firstAnsMs, (int32_t)ms, (int32_t)s.largestMin};
  remoteLogAdd(RL_ACT, how, s.path, v, sizeof(v) / sizeof(*v));
  LOGF("[act] session over (%s) after %lu ms: %u poll(s), %u without answer, %u join(s), %u failed, last http %ld\n",
       how == ACTLE_ACTIVATED ? "activated" : how == ACTLE_TIMEOUT ? "timeout" : how == ACTLE_SYNC ? "sync" : "sleep",
       (unsigned long)ms, (unsigned)s.polls, (unsigned)s.fails, (unsigned)s.joins, (unsigned)s.joinFails, (long)s.lastHttp);
}

// The input pump: an esp_timer that runs updateEncoderButtons() while the
// loop task is inside a blocking join / poll (and only then -- loop() calls
// it itself otherwise, so the two never run at the same time).
static esp_timer_handle_t sPumpTimer = nullptr;
static portMUX_TYPE sPumpMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool sPumpOn = false;
static volatile bool sPumpBusy = false;

static void inputPumpCb(void *) {
  portENTER_CRITICAL(&sPumpMux);
  const bool on = sPumpOn;
  if (on) sPumpBusy = true;
  portEXIT_CRITICAL(&sPumpMux);
  if (!on) return;
  updateEncoderButtons();
  sPumpBusy = false;
}

static void inputPumpStart() {
  if (!sPumpTimer) {
    esp_timer_create_args_t a = {};
    a.callback = inputPumpCb;
    a.dispatch_method = ESP_TIMER_TASK;
    a.name = "inpump";
    if (esp_timer_create(&a, &sPumpTimer) != ESP_OK) { sPumpTimer = nullptr; return; }
  }
  portENTER_CRITICAL(&sPumpMux);
  sPumpOn = true;
  portEXIT_CRITICAL(&sPumpMux);
  esp_timer_start_periodic(sPumpTimer, ACT_INPUT_PUMP_US);
}

static void inputPumpStop() {
  if (!sPumpTimer) return;
  portENTER_CRITICAL(&sPumpMux);
  sPumpOn = false;
  portEXIT_CRITICAL(&sPumpMux);
  esp_timer_stop(sPumpTimer);
  while (sPumpBusy) delay(1);   // a callback that saw sPumpOn just before
}

static AfVerdict actVerdictNow() {
  switch (deviceAuthState()) {
    case DA_OK:       return AFV_ACTIVATED;
    case DA_ACTIVATE: return AFV_NEEDS;
    case DA_DELETED:  return AFV_DELETED;
    default:          return AFV_OTHER;
  }
}

// One signed GET activationState. Collects the X-TL-* answer headers into
// `a` (the caller applies them); returns the HTTPClient code (< 0 = no answer).
static int actPollOnce(DevAuthAnswer &a, int32_t &tlsErr) {
  const String url = String(API_BASE) + ACT_POLL_PATH + deviceId;
  WiFiClientSecure client;
  client.setCACertBundle(TLS_CA_BUNDLE, TLS_CA_BUNDLE_LEN);
  client.setHandshakeTimeout(ACT_HTTP_TIMEOUT_MS / 1000);
  HTTPClient http;
  http.begin(client, url);
  http.setConnectTimeout(ACT_HTTP_TIMEOUT_MS);
  http.setTimeout(ACT_HTTP_TIMEOUT_MS);
  http.collectHeaders(DEVICE_AUTH_RESPONSE_HEADERS, DEVICE_AUTH_RESPONSE_HEADER_COUNT);
  deviceAuthSign(http, "GET", url.c_str(), nullptr, 0);
  const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  const int code = http.GET();
  if (code > 0) {
    deviceAuthCollect(http, a);
  } else {
    char e[8];
    tlsErr = client.lastError(e, sizeof(e));
    LOGF("[act] poll: no answer (http %d, tls %ld, largest free %u before)\n", code, (long)tlsErr, (unsigned)largest);
  }
  http.end();
  return code;
}

// ALO_POLL: one poll (+ the lease-renew retry every sync request has), then
// the answer applied by the rules of 3.7.46.
static void actPollRun() {
  ActStats &s = sActStats;
  DevAuthAnswer a;
  int32_t tls = 0;
  const uint32_t t0 = millis();
  crashStage(CS_SYNC_HTTP);
  inputPumpStart();
  int code = actPollOnce(a, tls);
  if (code < 0 && wifiConnectLeaseWasCached()) {
    LOGLN("[act] poll failed on a cached lease -> renewing via DHCP, retrying once");
    if (wifiConnectRenewLease()) code = actPollOnce(a, tls);
  }
  inputPumpStop();
  crashStage(CS_LOOP);
  sActPoll.mark(millis());   // the next one ACT_POLL_MS after this one ENDED
  s.polls++;
  s.lastHttp = code;
  actStatsNoteHeap();
  if (code <= 0) {
    s.fails++;
    s.tlsErr = tls;
    return;   // keep polling
  }
  if (!s.firstAnsMs) s.firstAnsMs = millis() - s.t0;
  // Only the verdicts that matter here change the state; an "invalid" (e.g.
  // the first poll with a wrong clock) only sets the clock from X-TL-Time, so
  // the code stays on the screen until the next poll.
  const bool keep = strcmp(a.auth, "ok") == 0 || strcmp(a.auth, "activate") == 0 || strcmp(a.auth, "deleted") == 0;
  LOGF("[act] poll %u: http %d, auth %s (%lu ms)\n", (unsigned)s.polls, code, a.auth[0] ? a.auth : "-",
       (unsigned long)(millis() - t0));
  if (!keep) a.auth[0] = 0;
  char before[ACT_CODE_BUF];
  snprintf(before, sizeof(before), "%s", deviceAuthCode());
  deviceAuthApply(a);
  const char *now = deviceAuthCode();
  const bool changed = strcmp(before, now) != 0;
  if (changed) LOGF("[act] code on screen: %s -> %s\n", before[0] ? before : "-", now[0] ? now : "-");
  actExec(gAct.onPollAnswer(millis(), keep ? actVerdictNow() : AFV_OTHER, changed, now[0] != 0));
}

// ALO_JOIN: path a's join -- the saved networks only, never the portal here
// (a failure goes to Wi-Fi setup, c).
static void actJoinRun() {
  ActStats &s = sActStats;
  const uint32_t t0 = millis();
  s.joins++;
  crashStage(CS_SYNC_WIFI);
  inputPumpStart();
  WiFi.mode(WIFI_STA);
  const bool ok = autoConnect(PRODUCT_NAME, WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI);
  inputPumpStop();
  crashStage(CS_LOOP);
  actStatsNoteHeap();
  LOGF("[act] join (saved networks, no portal): %s after %lu ms\n", ok ? "joined" : "FAILED",
       (unsigned long)(millis() - t0));
  if (!ok) {
    s.joinFails++;
    actExec(gAct.onJoinFailed(millis()));
    return;
  }
  configTzTime(TZ_INFO, NTP_SERVER_1, NTP_SERVER_2);
  deviceAuthEnsureKey();   // loads the stored key (path a always has one)
}

// b / c: join in the loop task (every stage incl. the portal, or the portal
// only), then ONE signed activationState request for the code. Blocking:
// "Connecting..." (or the portal's "WiFi Setup") is on the screen meanwhile.
static uint16_t actRunConnect(bool provisionOnly) {
  const uint32_t t0 = millis();
  bool joined = WiFi.status() == WL_CONNECTED;
  if (!joined) {
    crashStage(CS_SYNC_WIFI);
    WiFi.mode(WIFI_STA);
    portalUsed = false;   // the portal callback draws "WiFi Setup" once per portal run
    const uint8_t stages = provisionOnly
        ? WIFI_STAGE_PORTAL
        : (WIFI_STAGE_BSSID | WIFI_STAGE_SSID | WIFI_STAGE_MULTI | WIFI_STAGE_PORTAL);
    sActStats.joins++;
    joined = autoConnect(PRODUCT_NAME, stages);
    if (!joined) sActStats.joinFails++;
    if (portalUsed) applyLeds();   // the portal pulsed the strip
    LOGF("[act] %s: %s after %lu ms%s\n", provisionOnly ? "Wi-Fi setup" : "connect", joined ? "joined" : "NOT joined",
         (unsigned long)(millis() - t0), portalUsed ? " (portal)" : "");
  }
  AfVerdict v = AFV_NONE;
  if (joined) {
    crashStage(CS_SYNC_HTTP);
    configTzTime(TZ_INFO, NTP_SERVER_1, NTP_SERVER_2);
    deviceAuthEnsureKey();   // a wiped / new light makes its key now (Wi-Fi up: true RNG)
    if (time(nullptr) < (time_t)TL_CLOCK_VALID_AFTER) {
      const uint32_t tw = millis();
      while (time(nullptr) < (time_t)TL_CLOCK_VALID_AFTER && millis() - tw < 2500) delay(50);
    }
    const String url = String(API_BASE) + ACT_POLL_PATH + deviceId;
    String out;
    int code = httpsWithLeaseRetry("activationState", url, nullptr, &out);
    // activationState never answers 401: a signature made with a wrong clock
    // comes back 200 "invalid" + X-TL-Time -- sign again with the right time.
    // 3.7.49: or one signed before SNTP set the clock (lastHttp.resign).
    if (code > 0 && (lastHttp.clockMoved || lastHttp.resign)) code = httpsWithLeaseRetry("activationState", url, nullptr, &out);
    if (code > 0) v = actVerdictNow();
    sActStats.lastHttp = code;
    if (code > 0 && !sActStats.firstAnsMs) sActStats.firstAnsMs = millis() - sActStats.t0;
    LOGF("[act] code request: http %d, auth state %u, code %s\n", code, (unsigned)deviceAuthState(),
         deviceAuthCode()[0] ? deviceAuthCode() : "-");
  }
  crashStage(CS_LOOP);
  actStatsNoteHeap();
  lastInputMs = millis();   // the activation-screen time starts with the screen that follows
  return gAct.onConnectDone(millis(), joined, v, deviceAuthCode()[0] != 0);
}

// d: "Activated!" was on screen for ACT_ACTIVATED_SCREEN_MS -> the full
// interactive sync (tales; the firmware check) -> the normal UI.
static void actFullSync() {
  LOGLN("[act] activated -> full sync");
  syncTrigger = SYNC_TRIGGER_ACTIVATED;
  pollAndSync(true);
  lastInputMs = millis();
  showHome();
}

static void actExec(uint16_t acts) {
  if (!acts) return;
  if ((acts & AFA_WIFI_OFF) && WiFi.getMode() != WIFI_OFF) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
  if (!gAct.active()) sActDeferred = AFA_NONE;
  if (acts & (AFA_DRAW_TEXT | AFA_DRAW_QR)) showActivationQr();   // 3.7.50: the QR view (the code: knob press)
  else if (acts & AFA_DRAW_CONNECTING)  showActStatus(ASTAT_CONNECTING);
  else if (acts & AFA_DRAW_NO_INTERNET) showActStatus(ASTAT_NO_INTERNET);
  else if (acts & AFA_DRAW_NO_CODE)     showActStatus(ASTAT_NO_CODE);
  else if (acts & AFA_DRAW_NOT_ACTIVATED) showActStatus(ASTAT_NOT_ACTIVATED);   // 3.7.49
  else if (acts & AFA_DRAW_ACTIVATED) {
    LOGLN("[act] ACTIVATED by the owner -- \"Activated!\", then the full sync");
    actStatsEnd(ACTLE_ACTIVATED);
    showActStatus(ASTAT_ACTIVATED);
    lastInputMs = millis();   // the 2.5 s screen + the sync never time out under it
  }
  if ((acts & AFA_REDRAW_CODE) && oledIsOn() && setupScreen == SETUP_ACTIVATE) showActivationCode(false);
  if (acts & AFA_RUN_PROVISION)    actExec(actRunConnect(true));
  else if (acts & AFA_RUN_CONNECT) actExec(actRunConnect(false));
  if (acts & AFA_START_POLL) {
    // The first poll right away -- unless the loop's own code request just
    // ran on a link that is still up (path b): then ACT_POLL_MS after it.
    sActPoll = ActPollTimer();
    if (WiFi.status() == WL_CONNECTED) sActPoll.mark(millis());
    LOGF("[act] polling every %u ms while the code is on screen (%s)\n", (unsigned)ACT_POLL_MS,
         WiFi.status() == WL_CONNECTED ? "Wi-Fi up" : "joining Wi-Fi first");
  }
  if (acts & AFA_FULL_SYNC) actFullSync();
}

// Starts a session (it draws its own first screen unless keepView).
static void actSessionBegin(bool preferQr, bool keepView) {
  const bool code = deviceAuthCode()[0] != 0;
  const bool offline = sSyncNoWifi;
  sSyncNoWifi = false;
  const bool authNoCode = sSyncAuthNoCode;   // 3.7.49
  sSyncAuthNoCode = false;
  if (!gAct.active()) {
    LOGF("[act] session: %s\n", keepView ? "activation view up without a session -> polling"
                                : actPathA(code) ? "saved code shown, then Wi-Fi + polling"
                                : authNoCode ? "no code, the sync's deviceState 401 brought none -> \"click to retry\""
                                : offline ? "no code, the sync's Wi-Fi setup failed -> \"No internet\""
                                          : "no showable code -> connecting");
    // The TLS session needs the heap the I2S buffers + decoder hold (like
    // every sync); playback brings them back lazily.
    if (audioWarm()) releaseAudio();
    actStatsBegin(keepView ? ACTLP_ADOPTED : code ? ACTLP_SAVED_CODE : ACTLP_CONNECT);
  }
  uint16_t acts = gAct.start(millis(), code, preferQr, offline, authNoCode);
  if (keepView && (acts & (AFA_DRAW_TEXT | AFA_DRAW_QR))) acts &= ~(AFA_DRAW_TEXT | AFA_DRAW_QR);
  sActDeferred |= acts & ACT_DEFER_MASK;
  actExec(acts & ~ACT_DEFER_MASK);
}

// showHome() on an unactivated light: a (the saved code at once) or b
// ("Connecting..."). The network part runs from loop() (actSessionTick()).
static void actSessionHome(bool preferQr) { actSessionBegin(preferQr, false); }

// Every loop() pass.
static void actSessionTick() {
  if (sActDeferred) {
    uint16_t d = sActDeferred;
    sActDeferred = AFA_NONE;
    // only what still fits the session's state
    if (gAct.state() != AF_CONNECTING) d &= ~AFA_RUN_CONNECT;
    if (gAct.state() != AF_PROVISION)  d &= ~AFA_RUN_PROVISION;
    actExec(d);
  }
  // 3.7.48: level-triggered (activation_flow.h actLoopStep()).
  ActLoopIn in;
  in.needsActivation = deviceAuthNeedsActivation();
  in.screenOn = oledIsOn();
  in.onCodeScreen = onActivationScreen();
  in.busy = appState == PLAYING || trackMenuOpen || touchInSetup;
  in.wifiUp = WiFi.status() == WL_CONNECTED;
  switch (actLoopStep(gAct, sActPoll, in, millis())) {
    case ALO_START_SESSION: actSessionBegin(setupScreen == SETUP_ACTIVATE_QR, true); break;
    case ALO_JOIN:          actJoinRun(); break;
    case ALO_POLL:          actPollRun(); break;
    default: break;
  }
  actExec(gAct.tick(millis()));
}

static bool runBackgroundSync(bool silent) {   // 3.7.62: true = woke by input, false = no input, stayed awake on USB
  sSilentT0 = millis();
  sSilentIn.begin();
  gSyncAbort.begin(true);   // 3.7.32: this sync may be aborted by input
  remoteLogSetAbortCheck(syncAbortRequested);
  sMonStop = false;
  sBlinkStop = false;
  sBlinkFrames = 0;
  sAbortReq = 0xFF;
  touchSenseSetUiState(false, (int8_t)lampIdx, false);
  // 3.7.33: touch during the sync goes through SilentTouchGate (calibrated
  // line, minimum time below it, step guard), every sync phase step and
  // download start/end is a touch state change, and this sync's own sleep
  // keeps the stored awake baseline (its tracker ran in the sync state).
  {
    const TouchSenseStats ts = touchSenseStats();
    SilentTouchGateCfg gc;
    gc.dropPct = ts.calPressPct ? ts.calPressPct : TOUCH_CAL_PRESS_PCT;
    gc.minDropCounts = ts.calPressCounts ? ts.calPressCounts : TOUCH_MIN_DROP_COUNTS;
    gc.minMs = SSYNC_TOUCH_MIN_MS;
    gc.stepGuardMs = SSYNC_TOUCH_STEP_GUARD_MS;
    gc.maxCrossings = SSYNC_TOUCH_MAX_CROSSINGS;
    sTouchGate.begin(gc);
    touchSenseSetSilentGate(&sTouchGate);
    uint16_t nn = 0, ns = 0;
    touchSenseNoteCounts(nn, ns, true);
  }
  // 3.7.34: digital input -- only presses from here on count (like the gate
  // the capacitive pad gets just above).
  if (tinDigital()) (void)tinTakeQualified();
  sBlinkQuiet = false;
  touchSenseKeepAwakeBase(true);
  gSyncAbort.setPhaseHook(syncPhaseStep);
  gTouchMx = xSemaphoreCreateMutex();
  sMonDone = xSemaphoreCreateBinary();
  sBlinkDone = xSemaphoreCreateBinary();
  bool ok = gTouchMx && sMonDone && sBlinkDone;
  if (ok) ok = xTaskCreatePinnedToCore(silentBlinkTask, "sblink", SILENT_BLINK_TASK_STACK, nullptr,
                                       SILENT_BLINK_TASK_PRIO, &sBlinkTask, SILENT_TASK_CORE) == pdPASS;
  if (ok) ok = xTaskCreatePinnedToCore(silentMonitorTask, "smon", SILENT_MONITOR_TASK_STACK, nullptr,
                                       SILENT_MONITOR_TASK_PRIO, &sMonTask, SILENT_TASK_CORE) == pdPASS;
  if (!ok) {
    // No input monitoring this time (the sync itself still runs).
    LOGLN("[ssync] task/semaphore create FAILED -- syncing without input monitoring");
    if (sMonTask) { sMonStop = true; if (sMonDone) xSemaphoreTake(sMonDone, pdMS_TO_TICKS(500)); sMonTask = nullptr; }
    if (sBlinkTask) { sBlinkStop = true; xTaskNotifyGive(sBlinkTask); if (sBlinkDone) xSemaphoreTake(sBlinkDone, pdMS_TO_TICKS(1000)); sBlinkTask = nullptr; }
  }

  syncTrigger = silent ? SYNC_TRIGGER_SILENT : SYNC_TRIGGER_TIMER;
  const int r = pollAndSync(false);
  const uint32_t syncMs = millis() - sSilentT0;

  // Monitor first (no latch after this); the blink keeps going through the
  // quiet confirmation (3.7.33) and ends dark.
  bool monStopped = true;
  if (sMonTask) {
    sMonStop = true;
    monStopped = xSemaphoreTake(sMonDone, pdMS_TO_TICKS(500)) == pdTRUE;
    sMonTask = nullptr;
  }
  remoteLogSetAbortCheck(nullptr);
  gSyncAbort.setPhaseHook(nullptr);
  if (monStopped && gTouchMx) { vSemaphoreDelete(gTouchMx); gTouchMx = nullptr; }
  // The loop task owns the tracker and the encoder again: a last poll for
  // anything since the monitor's final pass.
  SilentPoll p;
  {
    TouchLock lk;
    TouchEdges e;
    p.touchDown = tinUpdate(&e);
    p.touchQualified = tinTakeQualified();
    p.touchArmed = tinArmed();
  }
  updateEncoderButtons();
  p.encDetents = encoderConsumeDelta();
  p.knobPressed = knobPressed();
  sSilentIn.onPoll(p, millis());

  // 3.7.33: a touch latched during the sync only counts once it is confirmed
  // in the QUIET state -- network stopped, Wi-Fi off; all three 11-10
  // phantoms (12:58, 21:58, 22:58) came inside a sync: the press still held, or a new one,
  // qualified by the same gate within SSYNC_TOUCH_CONFIRM_MS (the blink goes
  // on meanwhile). Otherwise it was a phantom: no lamp, back to sleep.
  uint8_t confirmLog = SCONF_LOG_NONE;
  uint32_t confirmMs = 0;
  uint16_t quietQual = 0;
  bool touchConfirmed = false;
  if (sSilentIn.needsTouchConfirm() && tinDigital()) {
    // 3.7.34: a debounced digital press can't be a radio/SD phantom: no quiet
    // confirmation (that exists for the capacitive pad's 11-10 phantoms).
    touchConfirmed = true;
    confirmLog = SCONF_LOG_TOUCH;
    confirmMs = millis() - sSilentIn.latchMs();
    LOGLN("[ssync] digital input pressed during the sync -> wake (no quiet confirmation in digital mode)");
  } else if (sSilentIn.needsTouchConfirm()) {
    if (WiFi.getMode() != WIFI_OFF) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
    sBlinkQuiet = true;
    const uint32_t q0 = millis();
    while (millis() - q0 < SSYNC_QUIET_SETTLE_MS) { touchSenseUpdate(); delay(TOUCH_SAMPLE_MS); }
    const uint32_t qStart = millis();
    sTouchGate.beginQuiet(qStart, qStart);
    (void)touchSenseTakeQualified();   // nothing from the settle counts
    SilentTouchConfirm cf;
    cf.begin(qStart, SSYNC_TOUCH_CONFIRM_MS);
    while (cf.state() == SCONF_PENDING) {
      touchSenseUpdate();
      const uint8_t q = touchSenseTakeQualified();
      quietQual = (uint16_t)(quietQual + q);
      updateEncoderButtons();
      SilentPoll kp;
      kp.touchArmed = touchSenseArmed();
      kp.encDetents = encoderConsumeDelta();
      kp.knobPressed = knobPressed();
      const bool knob = kp.encDetents != 0 || kp.knobPressed;
      if (knob) sSilentIn.onPoll(kp, millis());   // the knob wake handles it
      cf.poll(millis(), q, knob);
      if (cf.state() == SCONF_PENDING) delay(TOUCH_SAMPLE_MS);
    }
    touchConfirmed = cf.state() == SCONF_TOUCH;
    confirmLog = touchConfirmed ? SCONF_LOG_TOUCH : cf.state() == SCONF_KNOB ? SCONF_LOG_KNOB : SCONF_LOG_PHANTOM;
    confirmMs = millis() - sSilentIn.latchMs();
    LOGF("[ssync] touch during the sync %s (%lu ms after the latch, %u quiet presses qualified)\n",
         touchConfirmed ? "CONFIRMED in the quiet state" :
         confirmLog == SCONF_LOG_KNOB ? "not confirmed, knob used" : "NOT confirmed -> phantom, no lamp",
         (unsigned long)confirmMs, quietQual);
  }
  touchSenseSetSilentGate(nullptr);
  if (sBlinkTask) {
    sBlinkStop = true;
    xTaskNotifyGive(sBlinkTask);
    xSemaphoreTake(sBlinkDone, pdMS_TO_TICKS(1000));
    sBlinkTask = nullptr;
  }
  sBlinkQuiet = false;
  const uint32_t blinkOffMs = millis();   // 3.7.32: the user's wait ends here (wake action next)
  const bool padDownNow = tinUpdate();
  const SilentOutcome o = sSilentIn.finish(padDownNow, knobHeldMs() > 0, touchConfirmed);
  // 3.7.33: ev=stouch (touch during the sync, every background sync) and
  // ev=strace (the first tracker press: its raw samples), for the hardware check.
  {
    uint16_t notesNet = 0, notesSd = 0;
    touchSenseNoteCounts(notesNet, notesSd, true);
    const TouchSenseStats ts = touchSenseStats();
    int32_t sv[] = {sTouchGate.pressesSeen(), sTouchGate.qualified(), sTouchGate.rejected(STR_UNARMED),
                    sTouchGate.rejected(STR_STEP), sTouchGate.rejected(STR_SHALLOW), sTouchGate.rejected(STR_SHORT),
                    sTouchGate.rejected(STR_BOUNCY), (int32_t)sTouchGate.deepestRejected(), (int32_t)sTouchGate.minRaw(),
                    sSilentIn.needsTouchConfirm() ? (int32_t)confirmMs : -1, quietQual, notesNet, notesSd,
                    (int32_t)ts.baseline};
    remoteLogAdd(RL_STOUCH, confirmLog, silent ? 0 : 1, sv, sizeof(sv) / sizeof(*sv));
    if (sTouchGate.traceN()) {
      int32_t tv[14] = {0};
      tv[0] = (int32_t)(sTouchGate.traceT() - sSilentT0);
      tv[1] = (int32_t)sTouchGate.traceBase();
      tv[2] = (int32_t)sTouchGate.traceLine();
      for (uint8_t i = 0; i < 11 && i < sTouchGate.traceN(); i++) tv[3 + i] = sTouchGate.trace()[i];
      remoteLogAdd(RL_STRACE, sTouchGate.traceResult(), 0, tv, (uint8_t)(3 + (sTouchGate.traceN() < 11 ? sTouchGate.traceN() : 11)));
    }
  }

  const bool aborted = gSyncAbort.aborted();
  const bool asked = gSyncAbort.requested();
  int32_t v[] = {sSilentIn.latched() ? (int32_t)(sSilentIn.latchMs() - sSilentT0) : -1,
                 (int32_t)sSilentIn.touchCount(), (int32_t)sSilentIn.knobCount(), (int32_t)sBlinkFrames,
                 (int32_t)syncMs, o.lampStep ? 1 : 0, o.homeScreen ? 1 : 0, (int32_t)rtcLastBattMv, (int32_t)r,
                 asked ? (int32_t)gSyncAbort.requestPhase() : -1,
                 aborted ? (int32_t)gSyncAbort.stopPhase() : -1,
                 aborted ? (int32_t)gSyncAbort.latencyMs() : -1,
                 asked ? (int32_t)(blinkOffMs - gSyncAbort.requestMs()) : -1,
                 silent ? 0 : 1};
  remoteLogAdd(RL_SSYNC, aborted ? SSYNC_ABORTED : (o.wake ? SSYNC_WOKE : SSYNC_SLEPT), (uint8_t)sSilentIn.first(), v,
               sizeof(v) / sizeof(*v));
  LOGF("[ssync] %s sync done in %lu ms (result %d), input: touch %u knob %u, blink frames %lu -> %s\n",
       silent ? "silent" : "02:00", (unsigned long)syncMs, r, sSilentIn.touchCount(), sSilentIn.knobCount(),
       (unsigned long)sBlinkFrames, o.wake ? "WAKE" : "back to sleep");
  if (asked) {
    LOGF("[abort] asked during %s, stopped at %s after %lu ms, input -> wake action %lu ms%s\n",
         syncPhaseName(gSyncAbort.requestPhase()), aborted ? syncPhaseName(gSyncAbort.stopPhase()) : "(ran to the end)",
         (unsigned long)gSyncAbort.latencyMs(), (unsigned long)(blinkOffMs - gSyncAbort.requestMs()),
         gSyncAbort.countsAsDone() ? "" : " -- not counted as done");
  }
  gSyncAbort.reset();

  if (!o.wake) {
    // 3.7.33: also a latched touch that wasn't confirmed (phantom): the lamp
    // stays as it was -- a background sync never lights it by itself.
    sSleepPath = o.touchPhantom ? SLP_PHANTOM : silent ? SLP_SILENT_SYNC : SLP_FULL_SYNC;
    if (!chgKeepAwake()) goToSleep();   // never returns; strip, OLED and lamp untouched (silent)
    // 3.7.62: USB present (charge sense): no deep sleep -- back to the idle-on-USB
    // state ("dormant": lamp hidden, screen off, charge LEDs), like the wake
    // path below minus the lamp step and the home screen.
    LOGF("[chg] %s sync done, no input -- USB present: staying awake (charging indication)\n", silent ? "silent" : "02:00");
    touchSenseKeepAwakeBase(false);
    silentSync = false;
    ledSetSilent(false);
    if (WiFi.getMode() != WIFI_OFF) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
    bringUpOled();   // no-op if it is up
    screenOff();
    crashStage(CS_AUDIO);
    setupAudio();
    if (!sChgDormant) { sChgDormant = true; sChgDormantSinceMs = millis(); chgLog(CHGL_AWAKE, 2); }
    sChgPlanValid = false;
    sChgDormantInputMs = lastInputMs;
    applyLeds();
    ledTick();
    return false;
  }
  touchSenseKeepAwakeBase(false);   // a normal wake from here on
  sChgDormant = false;   // 3.7.62: input -> a normal wake (lamp shown again)

  // ── A normal wake caused by the input ──────────────────────────────────
  // Touch -> the touch-wake action (one lamp step, screen off); knob -> the
  // knob-wake action (audio, home screen); both -> both.
  silentSync = false;
  ledSetSilent(false);
  if (o.lampStep) {
    lampBeforeTouch = lampIdx;
    lampIdx = (lampIdx + 1 >= LAMP_LEVELS) ? -1 : lampIdx + 1;
    applyLeds();
    ledTick();   // instant, like a touch wake's lamp (which lights with the rail)
  } else if (lampIdx >= 0) {
    // Knob only: the lamp comes back at its level, faded in like a knob wake.
    ledFadeToBlocking(lampColor(), LED_FADE_MS);
    applyLeds();
    ledTick();
  } else {
    applyLeds();
    ledTick();
  }
  touchSenseNoteStateChange(TSTEP_LED);
  // 3.7.32: an aborted sync left Wi-Fi up (so the wake action above came
  // first); off now, before the OLED/audio bring-up needs the heap.
  if (WiFi.getMode() != WIFI_OFF) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
  bringUpOled();   // no-op if the 02:00 sync already brought it up
  crashStage(CS_AUDIO);
  if (o.homeScreen || deviceAuthNeedsActivation()) {
    // 3.7.46: + a touch on an unactivated light: its activation session
    // (as a touch wake from deep sleep does), not just a lamp step.
    setupAudio();
    showHome();
  } else {
    screenOff();
    setupAudio();
  }
  // A finger still on the pad: it was the wake press -- it must lift before
  // it counts again, and it can't grow into a hold-to-sync.
  if (o.needRelease) { touchNeedRelease = true; touchHold.cancel(); }
  if (o.swallowKnob) knobGate.arm();
  LOGF("Wake: input during the %s sync -> lamp step %d (level %d), home screen %d\n", silent ? "silent" : "02:00",
       o.lampStep ? 1 : 0, lampIdx, o.homeScreen ? 1 : 0);
  return true;
}

// What a timer wake at `now` should do with the plan the last sleep armed
// (rtcWakeTarget / rtcWakeKind). Used by setup()'s timer wake and, 3.7.62, by
// the awake-on-USB schedule in loop().
static TimerWakeAct timerWakeActNow(time_t now, uint32_t *remainS) {
  SyncPlanCfg scfg = {};
  scfg.daily.hour = DAILY_SYNC_HOUR;           scfg.daily.minute = DAILY_SYNC_MINUTE;
  scfg.daily.minLeadS = DAILY_SYNC_MIN_LEAD_S; scfg.daily.windowS = DAILY_SYNC_RECHECK_WINDOW_S;
  scfg.spacingS = HOURLY_SYNC_SPACING_S;
  return classifyTimerWake(now, (time_t)rtcWakeTarget, (SyncKind)rtcWakeKind, (time_t)rtcSyncTryTs, scfg, remainS);
}

// ══════════════════════════════════════════════════════════════════════════
//  3.7.62: charge sense -- boot, per-loop tick, awake-on-USB ("dormant")
// ══════════════════════════════════════════════════════════════════════════
// Boot (right after tinLoadBootCfg(), before tinBegin()): the admin setting
// (NVS "chgs"), the input mode (never while GPIO15 is the capacitive pad), the
// divider self-test (a v3 board's open touch wire follows the internal pulls;
// the v4.5 divider + 100 nF does not), then the USB level now.
static void chgBootInit(bool usbWake) {
  prefs.begin("tl", true);
  gChgCfg = prefs.getUChar("chgs", 0) == 1;
  prefs.end();
  gChgActive = false;
  if (!gChgCfg) return;
  if (!tinDigital()) {
    LOGLN("[chg] chargeSense is on, but touchInput is capacitive: GPIO15 is the touch pad -> charge sense OFF");
    chgLog(CHGL_OFF, 0);
    return;
  }
  gpio_hold_dis((gpio_num_t)CHARGE_SENSE_PIN);
  rtc_gpio_deinit((gpio_num_t)CHARGE_SENSE_PIN);   // the USB wake left it on the RTC mux
  pinMode(CHARGE_SENSE_PIN, INPUT_PULLDOWN);
  delayMicroseconds(500);
  const bool pd = digitalRead(CHARGE_SENSE_PIN) == HIGH;
  pinMode(CHARGE_SENSE_PIN, INPUT_PULLUP);
  delayMicroseconds(500);
  const bool pu = digitalRead(CHARGE_SENSE_PIN) == HIGH;
  pinMode(CHARGE_SENSE_PIN, INPUT);   // no pull from here on: R28 150k is the only one
  if (!chgDividerPresent(pd, pu)) {
    LOGF("[chg] chargeSense is on, but GPIO15 follows the internal pulls (%d/%d): no USB divider (not a v4.5+ board?) "
         "-> charge sense OFF\n", pd ? 1 : 0, pu ? 1 : 0);
    chgLog(CHGL_OFF, 1);
    return;
  }
  gChgActive = true;
  // every sample HIGH = present; 30 ms after a plug-in wake, 5 ms otherwise
  // (a touch wake's lamp latency; loop() debounces from here on anyway)
  const bool usb = chgReadUsb(usbWake ? CHG_USB_SETTLE_MS : 5, true);
  gChg.begin(ChargeCfg(), usb, millis());
  LOGF("[chg] charge sense ON (GPIO15): USB %s%s\n", usb ? "present" : "absent", usbWake ? " (woke on the plug-in)" : "");
  chgLog(CHGL_BOOT, usbWake ? 1 : 0);
}

static void chgDormantEnter(const char *why, uint8_t detail) {
  LOGF("[chg] %s, USB present (%s): staying awake for the charging indication, no deep sleep\n", why,
       chargeStateName(gChg.state()));
  if (gAct.active()) {   // as goToSleep()
    actStatsEnd(ACTLE_SLEEP);
    actExec(gAct.stop());
  }
  catalogCommit();
  if (WiFi.getMode() != WIFI_OFF) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }
  ledFinishFade();
  screenOff();
  sChgDormant = true;
  sChgDormantSinceMs = millis();
  sChgDormantInputMs = lastInputMs;
  sChgPlanValid = false;   // re-planned from now, like a fresh sleep entry
  chgLog(CHGL_AWAKE, detail);
  applyLeds();
}

// Background syncs while dormant: the plan a deep sleep would have armed
// (planTimerWakeUs(): hourly silent + 02:00, logged as ev=sched), its target
// checked with the timer wake's own rule, then the same runBackgroundSync().
static void chgDormantSyncTick() {
  const uint32_t now = millis();
  if (!sChgPlanValid) {
    const uint64_t us = planTimerWakeUs();
    sleepIsRecheck = false;
    sChgPlanLenMs = (uint32_t)(us / 1000ULL);
    sChgPlanAtMs = now;
    sChgPlanValid = true;
    LOGF("[chg] awake on USB: next background-sync check in %lu s\n", (unsigned long)(sChgPlanLenMs / 1000));
    return;
  }
  if ((uint32_t)(now - sChgPlanAtMs) < sChgPlanLenMs) return;
  sChgPlanValid = false;
  const time_t t = time(nullptr);
  uint32_t remainS = 0;
  const TimerWakeAct act = timerWakeActNow(t, &remainS);
  if (act == TWAKE_RECHECK) {
    LOGF("[chg] sync check %lu s before the planned %s sync -- re-planning\n", (unsigned long)remainS,
         rtcWakeKind == SYNC_KIND_SILENT ? "hourly" : "daily");
    sleepIsRecheck = true;   // as setup()'s early timer wake
    const uint64_t us = planTimerWakeUs();
    sleepIsRecheck = false;
    sChgPlanLenMs = (uint32_t)(us / 1000ULL);
    sChgPlanAtMs = millis();
    sChgPlanValid = true;
    return;
  }
  if (act == TWAKE_SKIP) {
    LOGF("[chg] hourly slot, but the last sync ended %ld s ago -- skipped\n", (long)(t - (time_t)rtcSyncTryTs));
    int32_t v[] = {-1, 0, 0, 0, 0, 0, 0, 0, 0};
    remoteLogAdd(RL_SSYNC, SSYNC_SKIP_SPACING, 0, v, sizeof(v) / sizeof(*v));
    return;   // re-planned on the next tick
  }
  bool woke;
  if (act == TWAKE_SILENT_SYNC) {
    const uint32_t mv = readBatteryMv();
    rtcLastBattMv = (uint16_t)(mv > 0xFFFF ? 0xFFFF : mv);
    LOGF("[chg] hourly silent content sync (awake on USB), battery %lu mV\n", (unsigned long)mv);
    silentSync = true;
    ledSetSilent(true);
    woke = runBackgroundSync(true);
  } else {
    LOGLN("[chg] daily sync (awake on USB)");
    screenOff();
    woke = runBackgroundSync(false);
  }
  if (woke) lastInputMs = millis();   // input during the sync: a normal wake (sChgDormant already cleared)
  else sChgDormantInputMs = lastInputMs;
}

// Every loop(): GPIO15 (debounced) + VBAT every CHG_VBAT_SAMPLE_MS while USB is in.
static void chgTick() {
  if (!gChgActive) return;
  if (!tinDigital()) { chgDeactivate("touchInput is capacitive now (GPIO15 = touch pad)", 0); return; }
  const uint32_t now = millis();
  static uint32_t lastVbatMs = 0;
  bool changed = false;
  if (gChg.feedUsb(digitalRead(CHARGE_SENSE_PIN) == HIGH, now)) {
    changed = true;
    lastVbatMs = 0;
    LOGF("[chg] USB %s\n", gChg.usb() ? "plugged in -- charging" : "unplugged -- on battery");
    chgLog(CHGL_USB, gChg.usb() ? 1 : 0);
  }
  if (gChg.usb() && (lastVbatMs == 0 || now - lastVbatMs >= CHG_VBAT_SAMPLE_MS)) {
    lastVbatMs = now | 1;
    const uint32_t mv = readBatteryMv();
    rtcLastBattMv = (uint16_t)(mv > 0xFFFF ? 0xFFFF : mv);
    if (gChg.feedVbat((uint16_t)(mv > 0xFFFF ? 0xFFFF : mv), now)) {
      changed = true;
      LOGF("[chg] %s (VBAT %u mV filtered)\n", gChg.state() == CHG_CHARGED ? "CHARGED" : "charging again",
           (unsigned)gChg.filteredMv());
      chgLog(CHGL_STATE, (uint8_t)gChg.state());
    }
  }
  if (sChgReapplyAtMs && (int32_t)(now - sChgReapplyAtMs) >= 0) { sChgReapplyAtMs = 0; changed = true; }
  if (changed && appState != PLAYING) applyLeds();   // playback: its own effect wins; applied when it stops
}

void setup() {
  // 3.7.15: wake-to-light timing (millis() counts from app start; the ROM +
  // second-stage bootloader time before that is not included). Logged on
  // confirmed touch wakes into the ev=wake record (setup_ms/rail_ms/lit_ms/
  // ready_ms).
  const uint32_t setupMs = millis();
  uint32_t wakeRailMs = 0, wakeLitMs = 0;
  // ABSOLUTE FIRST line of setup() -- must run BEFORE
  // PERIPHERAL_POWER_PIN's rail power-up (amp + LED strip) or the
  // inrush-current sag it causes will already have tripped the hardware
  // brownout detector by the time this executes. Fixes the same
  // boot-loop symptom observed on TalkieClockie on this shared PCB v3
  // board: repeated resets right at boot, I2S amp audibly blinking, loop
  // stops the instant the amp is unplugged (which is what pins this down
  // as brownout-on-inrush, not a software crash). See common_util's
  // disableBrownoutTemporarily() header comment for the full mechanism.
  // 3.7.22: same 3 s boot grace, but through brownout_guard (see its header):
  // common-util's own fixed timer re-armed the detector at 3 s even when the
  // rail ramp was running right then (lab light: 3 s crystal probe -> ramp at
  // 3.1 s -> brownout reset loop). railSoftOn() now holds the detector off for
  // its own ramp + settle, whenever it runs.
  brownoutHoldFor(BROWNOUT_BOOT_GRACE_MS);
  // 3.7.61: the previous sleep isolated + held the RTC-capable switched-rail
  // pins (SCL, SD_CLK, LCK; bus_park.h) -- release them before anything uses
  // them (the hold also survives esp_restart()).
  railParkReleaseHolds();
  esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
  // 3.7.62: the sleep may have armed the charge-sense layout (knob on ext0,
  // GPIO34 + GPIO15 on ext1, or GPIO15 on ext0; chgArmUsbWake()). Map the raw
  // cause back to what the rest of setup() knows: ext0 = digital input, ext1 =
  // knob; a USB plug-in wake continues as a timer-like boot (sChgUsbBoot).
  const uint8_t chgLayoutArmed = rtcChgLayout;
  bool chgUsbWake = false;
  rtcChgLayout = CHGW_NONE;
  if (chgLayoutArmed != CHGW_NONE) {
    const ChgWakeKind k = chgClassifyWake(chgLayoutArmed, (int)wakeCause,
                                          wakeCause == ESP_SLEEP_WAKEUP_EXT1 ? esp_sleep_get_ext1_wakeup_status() : 0,
                                          DIGITAL_INPUT_PIN, CHARGE_SENSE_PIN);
    if (k == CHGWK_KNOB) wakeCause = ESP_SLEEP_WAKEUP_EXT1;
    else if (k == CHGWK_DIN) wakeCause = ESP_SLEEP_WAKEUP_EXT0;
    else if (k == CHGWK_USB) { wakeCause = ESP_SLEEP_WAKEUP_TIMER; chgUsbWake = true; }
  }
  // Touch registers as the sleeping touch FSM left them (last measurement,
  // armed threshold) -- must be read before the first touchRead() of the
  // boot re-initialises the peripheral. Logged by touchSenseBegin().
  touchSenseCaptureHwSnapshot();
  // 3.7.18: the 32.768 kHz crystal as RTC slow clock -- BEFORE the first
  // touchRead() of the boot (touchSenseBegin() below; the snapshot above only
  // reads registers): the touch driver programs its timing in slow-clock
  // ticks when it initialises. See rtc_clock.h.
  rtcClockSelect(wakeCause);
  LOG_INIT();
  LOGLN("\n== TaleLightNextgen " FW_VERSION " ==");
  // 3.7.44: every esp_restart() from here on first quiets the audio and
  // drives POWER_CTRL LOW (PCB v4.3 mute network; rail_power.h).
  railRegisterRestartHook();

  computeDeviceId();
  LOGF("Device ID : %s\n", deviceId);
  LOGF("Upload URL: %s/?deviceId=%s\n", WEB_APP_URL, deviceId);
  // 3.7.21: signed API requests carry this deviceId; OTA downloads verify the
  // server certificate against the same CA bundle as every other connection.
  deviceAuthSetDeviceId(deviceId);
  otaSetCaBundle(TLS_CA_BUNDLE, TLS_CA_BUNDLE_LEN);

#if TOUCH_COLLECT_MODE
  // Diagnostic build (see constants.h's TOUCH_COLLECT_MODE block): does
  // nothing functional with the touch reading other than collect it.
  // Skips prefs/lamp/LED/SD/OLED/WiFi-provisioning-portal/audio entirely
  // -- the ONLY things this build does are (1) power the peripheral rail
  // so the collection reflects real in-use noise, not an unpowered floor,
  // (2) collect 3s @ 10Hz raw touchRead(), (3) upload, (4) sleep on a
  // timer-only wake. Never returns.
  railSoftOn();   // 3.7.13: soft start
  // Release the deep-sleep hold goToSleepCollectMode() placed on LED_PIN --
  // WITHOUT this the pin stays latched LOW forever and the strip can never
  // light again after the very first sleep cycle. LED_PIN is on the
  // always-on 3V3 rail (see goToSleep()'s comment), not PERIPHERAL_POWER_PIN,
  // so it lights regardless of the rail sequencing above.
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)LED_PIN);
  setupLed();
  touchSenseBegin(wakeCause);   // 3.7.8: logs boot touch state + hw snapshot (no lamp/false-wake logic here)
  wifiConnectSetup("talelight", WIFI_AP_TEMPLATE, WIFI_AP_PASS,
                   WIFI_PORTAL_TIMEOUT_S,
                   WIFI_S1_TIMEOUT_MS, WIFI_S2_TIMEOUT_MS, WIFI_S3_TIMEOUT_MS,
                   WIFI_SCAN_FIRST);
  wifiConnectSetLeasePolicy(WIFI_LEASE_MAX_REUSES, WIFI_LEASE_MAX_AGE_S,
                            API_HOST, 443, WIFI_LEASE_PROBE_MS);
  collectAndUploadTouchDiag(wakeCause);
  goToSleepCollectMode();
#endif

#if TOUCH_LIVE_MODE
  // Diagnostic build (see constants.h's TOUCH_LIVE_MODE block): knob-press-
  // to-wake, live raw touch reading on the OLED, knob-press-again to sleep.
  // Skips prefs/lamp/SD/WiFi-provisioning-portal/audio entirely -- same
  // minimal-surface philosophy as TOUCH_COLLECT_MODE, just driven by the
  // knob instead of a timer. Release the LED_PIN deep-sleep hold up front
  // (same reasoning as TOUCH_COLLECT_MODE's setup() branch) even though
  // this build never lights the strip -- gpio_hold_en() from a PRIOR sleep
  // cycle would otherwise still be latched from this same build's own last
  // goToSleepLiveMode() call.
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)LED_PIN);

  if (wakeCause == ESP_SLEEP_WAKEUP_EXT1) {
    // Knob press woke us -- run the live session (never returns; it calls
    // goToSleepLiveMode() itself when the knob is pressed again).
    runLiveTouchSession();
  }
  // Cold boot / any other wake cause: go straight to knob-wake-armed sleep
  // without ever powering the rail or touching the OLED -- the device sits
  // idle, waiting for the first knob press, exactly like it will after
  // every subsequent session ends.
  LOGLN("[touch-live] cold boot -- sleeping, armed for knob-press-to-wake");
  goToSleepLiveMode();  // never returns
#endif

  setenv("TZ", TZ_INFO, 1);
  tzset();

  // 3.7.12: remote debug log session (new id per reset, kept across deep
  // sleep) -- before touchSenseBegin(), which records touch wakes.
  remoteLogBegin(deviceId);
  // 3.7.18: which slow clock times this wake's sleep (ev=rtcclk on a new
  // session or when it changes; Serial every boot).
  rtcClockLog(remoteLogNewSession(), (int)wakeCause);
  // 3.7.13: what ended the previous run (panic PC/backtrace, last stage) ->
  // one ev=crash record; plus the boot counter for the ev=boot record.
  uint32_t bootCount = crashDiagBoot((int)esp_reset_reason());
  touchHold.begin(TOUCH_SYNC_HOLD_MS, TOUCH_SYNC_HOLD_MAX_GAP_MS);
  // 3.7.14: read + clear the NVS post-OTA flag on EVERY boot, so a flag left
  // behind (e.g. the low-battery path slept before the cold-boot branch)
  // can't skip a later, unrelated sync.
  const bool postOtaBoot = consumeJustOtaUpdated();

  // Earliest touch reading of the boot (also initialises the core's touch
  // driver) + the false-wake guard -- before prefs/SD/LED init, so a quick
  // tap that woke the device is still on the pad when it's checked. A touch
  // wake counts only if the reading really dropped below the press
  // threshold of the baseline measured right before this sleep; otherwise
  // it was a false wake: straight back to sleep, lamp untouched (FW <= 3.7.7
  // cycled the lamp off -> level 1 on every touch wake, real or not).
  // 3.7.34: through touch_input (capacitive pad or the GPIO34 digital input;
  // the mode comes from NVS here, the SD card confirms it further down).
  tinLoadBootCfg(wakeCause);   // 3.7.39: no stored mode -> factory default (digital), see tinBootCfg()
  boardRevBootLoad();          // 3.7.63: before chgBootInit() / the amp-gain read (NVS "chgs" / "amp13" follow it)
  // 3.7.62: charge sense (setting + digital input + divider self-test), USB now.
  chgBootInit(chgUsbWake);
  tinSetPadReserved(gChgActive);   // never touchRead() GPIO15 while it is the charge sense
  // 3.7.62: with USB present nothing goes straight back to sleep: a wake that
  // would (input release, unconfirmed touch, early / skipped timer slot)
  // becomes the USB boot instead (awake on USB, charge LEDs, nothing else).
  sChgUsbBoot = chgUsbWake && chgKeepAwake();
  // 3.7.57 (TalkieClockie 1.9.89): the RELEASE wake. The previous
  // sleep read GPIO34 pressed at its entry, so it armed ext0 on the release; if
  // the line now reads released, re-arm the press wake and sleep out the
  // planned timer -- before the rail, LEDs, SD, audio, Wi-Fi and the lamp
  // logic. If it reads pressed again, this is a real press: tinBegin() below
  // classifies it wake_held and the normal wake path runs.
  // Logged as ev=tinput what=sleep detail=input_release, din_rel_wake = n.
  if (tinReleaseWakeCheck(wakeCause)) {
    if (!chgKeepAwake()) releaseWakeSleep();   // never returns
    LOGLN("[chg] input release wake with USB present -- staying awake (USB boot)");
    sChgUsbBoot = true;
    wakeCause = ESP_SLEEP_WAKEUP_TIMER;   // no lamp step: the USB boot below
  }
  TouchBegin touchStart = tinBegin(wakeCause);
  if (chgUsbWake && !chgKeepAwake()) {   // 3.7.62
    // Woke on GPIO15 HIGH but no USB now (a glitch / a bounce on unplugging):
    // straight back to sleep; after CHG_FALSE_WAKE_MAX in a row the USB wake
    // is no longer armed (chgArmUsbWake()) until any other wake -- no loop.
    if (rtcChgFalseWakes < 255) rtcChgFalseWakes++;
    LOGF("[chg] USB wake, but no USB now (#%u in a row) -- back to sleep\n", (unsigned)rtcChgFalseWakes);
    chgLog(CHGL_FALSE_WAKE, rtcChgFalseWakes);
    sSleepPath = SLP_FALSE_WAKE;
    armWakeSourcesAndSleep();   // never returns
  }
  rtcChgFalseWakes = 0;
  if (touchStart == TOUCH_BEGIN_FALSE_WAKE && chgKeepAwake()) {   // 3.7.62
    LOGLN("[chg] false input wake with USB present -- staying awake (USB boot)");
    sChgUsbBoot = true;
    wakeCause = ESP_SLEEP_WAKEUP_TIMER;
    touchStart = TOUCH_BEGIN_IDLE;
  }
  if (touchStart == TOUCH_BEGIN_FALSE_WAKE) {
    if (tinDigital()) {
      LOGLN("Wake: the held digital input was released -- back to sleep (wake re-armed for the next press), lamp unchanged");
      sSleepPath = SLP_INPUT_RELEASE;
    } else {
      LOGLN("Wake: touch NOT confirmed (false wake) -- back to sleep, lamp unchanged");
      sSleepPath = SLP_FALSE_WAKE;
    }
    armWakeSourcesAndSleep();   // never returns
  }
  // 3.7.29: a short tap that had already lifted (TOUCH_BEGIN_WAKE_TAP) wakes
  // the light too -- same lamp step and setup; only the hold-to-sync timer
  // isn't started (no finger is on the pad).
  bool wokeByTouch = (touchStart == TOUCH_BEGIN_WAKE_CONFIRMED || touchStart == TOUCH_BEGIN_WAKE_TAP);
  const bool wakePressHeld = (touchStart == TOUCH_BEGIN_WAKE_CONFIRMED);

  // 3.7.18: an EARLY timer wake -- the RC drift guard's (only when the 32 kHz
  // crystal isn't running, see constants.h DAILY_SYNC_RC_*), or any timer
  // wake that came too soon -- re-arms for the rest straight away: no rail,
  // SD, WiFi or sync. Same exit as a false touch wake (armWakeSourcesAndSleep()
  // logs the ev=sched "recheck" record).
  // 3.7.31: the sleep's own plan (target + kind, RTC memory) says what this
  // wake is for (classifyTimerWake()): the full background sync (02:00,
  // catch-up, no clock), an hourly SILENT content sync, or a re-check. An
  // hourly slot is skipped when a sync ended < HOURLY_SYNC_SPACING_S ago,
  // or postponed while the cell is below HOURLY_SYNC_MIN_MV (read here,
  // before the rail; no red flash -- nobody asked the light for anything).
  if (wakeCause == ESP_SLEEP_WAKEUP_TIMER && !sChgUsbBoot) {
    time_t now = time(nullptr);
    uint32_t remainS = 0;
    TimerWakeAct act = timerWakeActNow(now, &remainS);   // 3.7.62: shared with the awake-on-USB schedule
    // 3.7.62: USB present -> the slots that would sleep at once become the USB boot.
    if ((act == TWAKE_RECHECK || act == TWAKE_SKIP) && chgKeepAwake()) {
      LOGF("[chg] timer wake (%s, no sync now) with USB present -- staying awake (USB boot)\n",
           act == TWAKE_RECHECK ? "early" : "skipped slot");
      sChgUsbBoot = true;
    }
    if (act == TWAKE_RECHECK && !sChgUsbBoot) {
      LOGF("Wake: timer %lu s before the planned %s sync -- re-arming, no sync\n", (unsigned long)remainS,
           rtcWakeKind == SYNC_KIND_SILENT ? "hourly" : "daily");
      sleepIsRecheck = true;
      sSleepPath = SLP_RECHECK;
      armWakeSourcesAndSleep();   // never returns
    }
    if (act == TWAKE_SKIP && !sChgUsbBoot) {
      LOGF("Wake: hourly slot, but the last sync ended %ld s ago -- skipped\n", (long)(now - (time_t)rtcSyncTryTs));
      int32_t v[] = {-1, 0, 0, 0, 0, 0, 0, 0, 0};
      remoteLogAdd(RL_SSYNC, SSYNC_SKIP_SPACING, 0, v, sizeof(v) / sizeof(*v));
      sSleepPath = SLP_SKIP_SPACING;
      armWakeSourcesAndSleep();   // never returns
    }
    if (act == TWAKE_SILENT_SYNC) {
      uint32_t mv = readBatteryMv();
      rtcLastBattMv = (uint16_t)(mv > 0xFFFF ? 0xFFFF : mv);
      if (mv < HOURLY_SYNC_MIN_MV && !chgKeepAwake()) {   // 3.7.62: on USB the sync runs anyway
        LOGF("Wake: hourly silent sync postponed -- battery %lu mV < %d (hourly syncs paused)\n",
             (unsigned long)mv, HOURLY_SYNC_MIN_MV);
        int32_t v[] = {-1, 0, 0, 0, 0, 0, 0, (int32_t)mv, 0};
        remoteLogAdd(RL_SSYNC, SSYNC_SKIP_BATTERY, 0, v, sizeof(v) / sizeof(*v));
        sSleepPath = SLP_SKIP_BATTERY;
        armWakeSourcesAndSleep();   // never returns (the next plan has no hourly slots)
      }
      silentSync = true;
      // From here on nothing reaches the strip (led_util silent mode) until
      // input during the sync turns this into a normal wake.
      ledSetSilent(true);
      LOGF("Wake: timer (hourly silent content sync), battery %lu mV\n", (unsigned long)mv);
    }
  }
  // touchWakeHold itself is set a few lines below, in the existing
  // wakeCause==ESP_SLEEP_WAKEUP_TOUCHPAD branch alongside the lamp-cycle-on-
  // wake logic -- not duplicated here.

  // A finger really on the pad after a NON-touch wake (power-on, knob,
  // timer): consume it, so it can't become a phantom press.
  if (touchStart == TOUCH_BEGIN_HELD) touchNeedRelease = true;

  prefs.begin("tl", true);
  unseenMessages   = prefs.getBool("unseen", false);
  cfgBrightnessPct  = prefs.getUChar("brt", DEFAULT_BRIGHTNESS_PCT);
  cfgVolumePct      = prefs.getUChar("vol", DEFAULT_VOLUME_PCT);
  cfgOledTimeoutSec  = prefs.getUInt("oledSec",  OLED_TIMEOUT_MS / 1000);
  cfgSleepTimeoutSec = prefs.getUInt("sleepSec", SLEEP_IDLE_MS / 1000);
  // 3.7.40: before the OLED comes up (BS_OLED below); the card confirms it.
  gScrRot = screenRotBoot(prefs.getUChar("srot", 0), prefs.getUChar("srotRep", 0));
  // 3.7.55: amp gain before any audio config (the rail-on silence configures
  // the audio task); the card confirms it (loadTouchSensitivity()).
  gAmp13 = ampGainFromNvs(prefs.getUChar("amp13", 0));
  prefs.end();
  audioSetAmpGain13(gAmp13);

  // Refuse to run on a depleted cell -- flash red and sleep before spinning
  // up WiFi/SD/audio. Never returns when the battery is low (calls
  // goToSleep() internally). Mirrors TalkieClockie's abortIfBatteryLow()
  // placement: as early as possible, right after the touch state needed
  // for its own release-wait is seeded, before any other init.
  abortIfBatteryLow();
  if (remoteLogNewSession()) touchSenseLogBoot((int)esp_reset_reason(), (int)wakeCause, readBatteryMv(), bootCount);
  if (remoteLogNewSession()) boardRevLog(0);   // 3.7.63: ev=brev

  gpio_deep_sleep_hold_dis();
  gpio_hold_dis((gpio_num_t)LED_PIN);

  // ── PERIPHERAL_POWER_PIN sequencing (constants.h's #1 hardware hazard) ──
  // Mirrors StoryBox's main.cpp setup() ordering EXACTLY: pinMode(OUTPUT)
  // unconditionally first, then setupLed() (the LED driver itself doesn't
  // need VCC_SW to construct, only to actually light), THEN drive the pin
  // HIGH -- and only after that does ANY SD/audio init run. StoryBox's SD
  // card sat completely unpowered for a long time on this exact board
  // because this ordering was gotten wrong once; getting it right here
  // from the start is the entire reason this comment exists.
  pinMode(PERIPHERAL_POWER_PIN, OUTPUT);
  setupLed();

  // Lamp handling, before SD/OLED/WiFi init -- must never be blocked by a
  // slow or wedged peripheral. lampIdx survives deep sleep (RTC memory).
  // Only a CONFIRMED (or 3.7.29: TAP) touch wake gets here (a false one went back to sleep).
  if (wokeByTouch) {
    lampBeforeTouch = lampIdx;
    lampIdx = (lampIdx + 1 >= LAMP_LEVELS) ? -1 : lampIdx + 1;
    touchWakeHold = wakePressHeld;
    // Hold-to-sync timing for the wake press starts at its confirmation.
    if (wakePressHeld) touchHold.wakePress(tinWakeConfirmMs());
  }
  if (wokeByTouch) {
    // 3.7.15: the lamp lights WITH the rail. Up to 3.7.14 this path ran a
    // 250 ms fade into the still-unpowered strip (the LEDs are on VCC_SW),
    // then the 150 ms rail soft start, and the strip then stayed dark until
    // loop()'s first ledTick() -- after SD, OLED, WiFi and audio init. Now
    // the new lamp level (or whatever applyLeds() picks, e.g. the unseen-
    // messages pulse) is set first and sent by railSoftOn()'s hook. 3.7.22:
    // once, RAIL_LED_SETTLE_MS after the rail is fully on (3.7.15-3.7.21 re-
    // sent it every 8 ms DURING the ramp, adding the LEDs' current to the
    // switch-on inrush); no fade-in (the rising rail itself brings it up).
    applyDeviceConfig(cfgBrightnessPct, cfgVolumePct, cfgOledTimeoutSec, cfgSleepTimeoutSec, false);
    applyLeds();
    wakeRailMs = millis();
    railSoftOn([]() { ledTick(); });
    touchSenseNoteStateChange(TSTEP_RAIL_ON);   // 3.7.26 (F1): the wake press is held across it
    wakeLitMs = millis();
    // 3.7.16: sample the pad from here on (rail on, the same state the seeded
    // awake baseline was measured in) and answer taps between the init steps
    // below (setupServiceTouch()), instead of only once loop() starts.
    tinStartSampler();
    touchInSetup = true;
    touchWakeFirstPending = true;
  } else {
    // VCC_SW HIGH now that the LED driver is constructed -- SD card and amp
    // are unpowered on this board until this runs. 3.7.13: soft start (PWM
    // ramp 0 -> 100 % over RAIL_ON_RAMP_MS, then plain HIGH) instead of
    // snapping the rail's bulk capacitance onto the cell -- see constants.h.
    // The brownout detector is held off for the ramp + RAIL_BROWNOUT_SETTLE_MS
    // by railSoftOn() itself (3.7.22; up to 3.7.21 only the 3 s boot window
    // covered it, which a slow boot outran).
    // 3.7.61: BEFORE the lamp fade-in below (up to 3.7.60 the fade ran first,
    // clocking WS2812 data -- HIGH pulses -- into the strip while VBAT_SW was
    // still off: back-powering it through its DIN, bus_park.h).
    applyDeviceConfig(cfgBrightnessPct, cfgVolumePct, cfgOledTimeoutSec, cfgSleepTimeoutSec, false);
    railSoftOn();
    if (lampIdx >= 0 && !silentSync && !sChgUsbBoot) {   // 3.7.62: a USB boot keeps the lamp hidden (dormant)
      // Gradual fade-in from black, matching the original TaleLight's own
      // wake-time lamp handling (applyLeds() + a blocking fade flush) --
      // ledFadeToBlocking() rather than the instant ledSetMode() applyLeds()
      // itself would use, since loop()/ledTick() aren't running yet to
      // animate anything started here. Brightness was already applied by
      // applyDeviceConfig() above (its own first-ever-call force, see that
      // function's everApplied flag). (Non-touch wakes only since 3.7.15;
      // unchanged otherwise.)
      ledFadeToBlocking(lampColor(), LED_FADE_MS);
      applyLeds();   // sync _mode/_color bookkeeping -- see cycleLamp()'s comment on the same pattern
      ledTick();
    }
    touchSenseNoteStateChange(TSTEP_RAIL_ON);   // 3.7.26 (F1); 3.7.61: after the lamp fade-in too
    // 3.7.31: silent sync -- sample the pad from the rail-on on (the ring
    // holds 1.28 s until the input monitor starts draining it) and arm from
    // a steady window in the background, like a touch wake: the boot-phase
    // rules (rail-on / Wi-Fi on-off blank the tracker, no edge before arming
    // counts) are what keep the sync's own state changes from reading as a
    // touch. The lamp stays dark (no fade-in above, strip silent).
    // 3.7.32: the 02:00 full sync too -- input during it now aborts it.
    if (wakeCause == ESP_SLEEP_WAKEUP_TIMER) {
      tinStartSampler();
      tinArmRequest();
    }
  }

  // ── 3.7.39: the init steps in bootPlan() order (boot_seq.h) ──────────────
  // Interactive wakes: encoder + OLED + the "what to do" screen FIRST, then
  // the SD card (fail-fast, sd_guard.h), then Wi-Fi config and the list.
  // Timer wakes: the 3.7.38 order. Each step's end time goes into the
  // [boot] timeline line logged before "Ready.".
  BootPlanIn bpIn;
  bpIn.wake = wakeCause == ESP_SLEEP_WAKEUP_TIMER ? BW_TIMER
            : wakeCause == ESP_SLEEP_WAKEUP_EXT1  ? BW_KNOB
            : (wakeCause == ESP_SLEEP_WAKEUP_EXT0 || wakeCause == ESP_SLEEP_WAKEUP_TOUCHPAD) ? BW_TOUCH
            : BW_COLD;
  bpIn.silentSync = silentSync;
  // 3.7.45: after any reset the RTC copy is empty -- bring the activation
  // state (and its code) back from NVS before anything asks for it.
  deviceAuthRestore();
  bpIn.needsActivation = deviceAuthNeedsActivation();
  bpIn.postOta = postOtaBoot;
  const BootPlan bootSeq = bootPlan(bpIn);
  uint32_t bootStepEndMs[BS_COUNT] = {0};
  bool inputsDrainedEarly = false;
  for (uint8_t si = 0; si < bootSeq.n; si++) {
    const BootStep st = bootSeq.steps[si];
    switch (st) {
      case BS_ENCODER:
        setupEncoder();
        // 3.7.39: on a knob / touch wake drain the start-up button events now
        // (was: at the end of setup()), so a press made once the screen is up
        // is handled by loop() instead of being thrown away; a wake press
        // still held is swallowed like after a silent sync.
        if (bootSeq.uiFirst && bpIn.wake != BW_COLD) {
          drainStartupInputs();
          // 3.7.45: held-now first, THEN drop any release that slipped in
          // between the drain and this check -- either way the wake press
          // can't reach loop() as a click (it would toggle the activation view).
          const bool held = knobHeldMs() > 0;
          knobReleased();
          knobGate.onInputUp(held);
          inputsDrainedEarly = true;
        }
        break;
      case BS_OLED:
        // 3.7.31: a silent sync never brings the OLED up (bootPlan() leaves the
        // step out); input during the sync brings it up afterwards.
        bringUpOled();
        break;
      case BS_EARLY_UI:
        if (bootSeq.early == BES_ACTIVATION) showActivationQr();   // 3.7.50: the QR first
        else if (bootSeq.early == BES_STARTING) drawText("Starting...", nullptr);
        break;
      case BS_SD_MOUNT:
        crashStage(CS_SD);
        if (!setupSD()) ledPulseN(COLOR_SD_ERROR, SD_ERROR_PULSES);
        break;
      case BS_SD_CONFIG:
        loadTouchSensitivity(remoteLogNewSession());   // 3.7.24/25: SD /config/device.json -> awake touch thresholds
        if (gTinNeedRelease) { touchNeedRelease = true; touchHold.cancel(); gTinNeedRelease = false; }   // 3.7.34
        break;
      case BS_CATALOG:
        catalogLoad();
        break;
      case BS_CONSOLE:
        sdConsoleInit();
        break;
      case BS_SD_HINT:
        if (sdFault() != SDF_NONE) showSdHint(bootSeq.early == BES_ACTIVATION, bpIn.wake == BW_TOUCH);
        break;
      case BS_NET_CFG:
        wifiConnectSetup("talelight", WIFI_AP_TEMPLATE, WIFI_AP_PASS,
                         WIFI_PORTAL_TIMEOUT_S,
                         WIFI_S1_TIMEOUT_MS, WIFI_S2_TIMEOUT_MS, WIFI_S3_TIMEOUT_MS,
                         WIFI_SCAN_FIRST);
        wifiConnectSetLeasePolicy(WIFI_LEASE_MAX_REUSES, WIFI_LEASE_MAX_AGE_S,
                                  API_HOST, 443, WIFI_LEASE_PROBE_MS);
        wifiConnectSetCallbacks(
          []() {
            if (!portalUsed) {
              portalUsed = true;
              drawWifiSetupScreen(wifiConnectApName(PRODUCT_NAME).c_str(), wifiConnectApPass().c_str());   // 3.7.47
              ledSetMode(LED_MODE_PULSE, COLOR_PROVISION);
            }
            ledTick();
          },
          nullptr
        );
        // 3.7.26 (F1): Wi-Fi coming up / going down moves the untouched touch
        // reading; the event task tells the touch tracker (thread-safe).
        WiFi.onEvent([](arduino_event_id_t e, arduino_event_info_t) {
          if (e == ARDUINO_EVENT_WIFI_STA_START || e == ARDUINO_EVENT_WIFI_AP_START) touchSenseNoteStateChange(TSTEP_WIFI_ON);
          else if (e == ARDUINO_EVENT_WIFI_STA_STOP || e == ARDUINO_EVENT_WIFI_AP_STOP) touchSenseNoteStateChange(TSTEP_WIFI_OFF);
          // 3.7.33: association, address and link loss change the radio's duty too.
          else if (e == ARDUINO_EVENT_WIFI_STA_CONNECTED || e == ARDUINO_EVENT_WIFI_STA_GOT_IP ||
                   e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || e == ARDUINO_EVENT_WIFI_STA_LOST_IP)
            touchSenseNoteStateChange(TSTEP_NET);
        });
        break;
      case BS_VIEW:
        buildView();
        break;
      default:
        break;
    }
    bootStepEndMs[st] = millis();
    setupServiceTouch();
  }

  switch (wakeCause) {
    case ESP_SLEEP_WAKEUP_TIMER: {
      // 3.7.62: the USB plug-in wake (or a timer / input wake that found USB
      // and would have slept at once): no sync, no screen, no lamp -- awake on
      // USB ("dormant"), the LEDs show the charge state; loop() runs the
      // background syncs on the sleep plan's schedule, input wakes it fully.
      if (sChgUsbBoot) {
        LOGLN("Wake: USB power (charge sense) -- awake while plugged in, charging indication");
        screenOff();
        crashStage(CS_AUDIO);
        setupAudio();
        sChgDormant = true;
        sChgDormantSinceMs = millis();
        chgLog(CHGL_AWAKE, 0);
        break;
      }
      // 3.7.31: the hourly silent content sync. Returns only when input
      // during it turned this into a normal wake (the rest of setup() then
      // runs as for that wake); otherwise it went back to sleep.
      if (silentSync) {
        runBackgroundSync(true);
        break;
      }
      // 3.7.18: the daily 02:00 background sync (hourly poll until 3.7.17),
      // a no-clock fallback wake or a missed-night catch-up -- an early
      // drift-guard wake never gets here (re-armed above).
      LOGLN("Wake: timer (daily sync)");
      screenOff();
      // 3.7.13: no setupAudio() here any more -- this wake only polls and goes
      // straight back to sleep, so the I2S/decoder bring-up (~55 KB) only took
      // heap away from the poll's TLS sessions.
      // 3.7.32: through runBackgroundSync() like the silent sync: input during
      // it aborts it and wakes the light; otherwise it sleeps as before.
      runBackgroundSync(false);
      break;
    }

    case ESP_SLEEP_WAKEUP_EXT0:       // 3.7.34: the GPIO34 digital input (same wake action as touch)
    case ESP_SLEEP_WAKEUP_TOUCHPAD: {
      LOGLN(wakeCause == ESP_SLEEP_WAKEUP_EXT0 ? "Wake: digital input (GPIO34)" : "Wake: touch");
      // 3.7.39: an unactivated light keeps the activation screen up (bootPlan()
      // drew it right after the rail); otherwise the lamp only, as before.
      if (bootSeq.early != BES_ACTIVATION) screenOff();
      // Was missing until 3.7.7: without it audioTaskSetup() never ran on a
      // touch wake, so a later knob-started track played into an I2S driver
      // with no pins configured (silence until the next reset). Same call,
      // same place as the knob-wake branch below: no portal is running here,
      // and warming up now keeps the I2S/decoder allocation ahead of any
      // heap churn from a touch-hold forced sync later this wake.
      // playAudioFromFile() also guards this (see audio_util.cpp).
      crashStage(CS_AUDIO);
      setupAudio();
      setupServiceTouch();
      // 3.7.46: an unactivated light: the activation session (the tap is the
      // "click" of activation_flow.h; the early screen above was its text view).
      if (bootSeq.early == BES_ACTIVATION) showHome();
      break;
    }

    case ESP_SLEEP_WAKEUP_EXT1: {
      // Only PIN_KNOB_BTN is armed as an ext1 wake source (see goToSleep()'s
      // comment on why PIN_BACK_BTN never was and can't be -- GPIO5 has no
      // RTC/wake capability on classic ESP32) -- this case is unconditionally
      // a knob wake, no status-bit branch needed.
      LOGLN("Wake: knob");
      setupAudio();
      showHome();   // 3.7.21: activation screen first while the key isn't activated
      break;
    }

    default: {
      // Cold boot / reset -- UNLESS this reboot was triggered by a
      // just-applied OTA update, in which case pollAndSync(true) already
      // ran seconds ago (checkFirmwareUpdate only runs at the end of a
      // successful poll) and redoing it here would just be a needless
      // duplicate sync with nothing new to fetch. The flag survives the
      // reboot in NVS (3.7.14) -- see setJustOtaUpdated() next to
      // checkFirmwareUpdate().
      // 3.7.21: except the first boot after an update that brought device
      // auth (no key in NVS yet): that one syncs right away, so the light
      // makes its key and shows its activation code without a second
      // hold-to-sync.
      // 3.7.45: likewise when the light doesn't know whether it is activated
      // (nothing in NVS "tlact" yet: the first 3.7.45 boot of every light,
      // once). Up to 3.7.44 the activation state lived in RTC memory only, so
      // an unactivated light that rebooted into an update forgot it and
      // showed the plain QR until some later sync.
      bool firstKeyBoot = postOtaBoot && actPostOtaBootSyncs(deviceAuthKeyStored(), deviceAuthPersisted());
      if (postOtaBoot && !firstKeyBoot) {
        LOGLN("Cold boot: post-OTA, skipping redundant sync");
        // 3.7.19: say once which firmware just arrived (the remote-log
        // record goes up with the next sync).
        screenOn();
        drawText("Updated to", FW_VERSION);
        uint32_t shownAt = millis();
        logFwCheck(FWCHK_UPDATED, nullptr, 0, 0, true);
        // ...but not the touch calibration a sync would have ended with
        // (3.7.12): the new firmware starts from measured thresholds -- 3.7.26:
        // after setupAudio() below, in the run state.
        // 3.7.18: the sync that found the update ran seconds ago (RTC_DATA
        // was reloaded by the OTA reset): no missed-night catch-up for it.
        rtcSyncTryTs = (uint32_t)time(nullptr);
        rtcFullSyncTryTs = rtcSyncTryTs;   // 3.7.31
        // Hold "Updated to" for FW_VERSION_SCREEN_MS.
        while (millis() - shownAt < FW_VERSION_SCREEN_MS) delay(10);
      } else {
        if (firstKeyBoot) {
          LOGLN(deviceAuthKeyStored() ? "Cold boot: post-OTA, activation state unknown -- syncing to learn it"
                                      : "Cold boot: post-OTA, no device key yet -- syncing to make one");
          screenOn();
          drawText("Updated to", FW_VERSION);
          logFwCheck(FWCHK_UPDATED, nullptr, 0, 0, true);
          delay(FW_VERSION_SCREEN_MS);
        } else {
          LOGLN("Cold boot");
          drawText("Starting...", nullptr);
        }
        syncTrigger = SYNC_TRIGGER_COLD_BOOT;
        pollAndSync(true);
      }
      setupAudio();   // portal (if any) is done; safe to start the I2S clock now
      showHome(portalUsed);   // 3.7.21: QR after Wi-Fi setup, else activation screen / QR / list
      // 3.7.26 (F1): the boot's calibration in the state the light runs in
      // (audio up, Wi-Fi off, screen on) -- the post-OTA one used to run on
      // the "Updated to" screen before audio, the cold-boot one after the sync
      // with audio never started (that one is now measure-only).
      if (!tinDigital())   // 3.7.34: capacitive only
        touchSenseCalibrate(postOtaBoot && !firstKeyBoot ? TOUCH_CAL_BOOT_OTA : TOUCH_CAL_COLD_BOOT, readBatteryMv());
      break;
    }
  }

  if (!inputsDrainedEarly) drainStartupInputs();   // 3.7.39: knob/touch wakes drained right after setupEncoder()
  setupServiceTouch();
  applyLeds();
  // Awake-state touch baseline: the rail, OLED and (maybe) WiFi are up now,
  // which can shift the untouched reading. 3.7.28: ARM touch here -- until
  // now the boot phase was on (touchSenseBegin()): every state change of the
  // boot sequence blanked TOUCH_BOOT_STEP_HOLDOFF_MS and no press edge could
  // start a hold-to-sync. Non-touch wakes (power-on, reset, OTA, knob): the
  // tracker wasn't fed during setup(); arm now from a steady window (was
  // touchSenseRebaseNow(), 8 readings, no steadiness test). Touch wake (the
  // sampler is running) or a finger held at boot: arm in the background.
  if (!wokeByTouch && !touchNeedRelease) tinArmNow();
  else tinArmRequest();
  // 3.7.15: from here on touch is sampled in the background (see
  // touch_sense.h); loop()'s handleTouch() drains it. (3.7.16: already
  // running since the rail came up on a touch wake; this is then a no-op.)
  tinStartSampler();
  touchInSetup = false;
  lastInputMs = millis();
  sChgDormantInputMs = lastInputMs;   // 3.7.62: setup itself is not input
  crashStage(CS_LOOP);
  if (wokeByTouch) {
    uint32_t readyMs = millis();
    touchSenseLogWakeTiming(setupMs, wakeRailMs, wakeLitMs, readyMs);
    // ev=tapl old_wait: a 1 -> 2 press that setup() answered would have
    // waited for this moment on 3.7.15 (or been lost, if already lifted).
    if (touchWakeFirstEdgeMs) touchSenseNoteWakeOldWait(readyMs > touchWakeFirstEdgeMs ? readyMs - touchWakeFirstEdgeMs : 0);
    LOGF("[wake] touch wake timing (ms since app start): setup=%lu confirm=%lu rail=%lu lit<=%lu ready=%lu\n",
         (unsigned long)setupMs, (unsigned long)tinWakeConfirmMs(), (unsigned long)wakeRailMs,
         (unsigned long)wakeLitMs, (unsigned long)readyMs);
  }
  {
    // 3.7.39: boot timeline (ms since app start at the end of each step).
    char tl[200];
    int n = snprintf(tl, sizeof(tl), "[boot] %s order, ms:", bootSeq.uiFirst ? "ui-first" : "timer");
    for (uint8_t si = 0; si < bootSeq.n && n > 0 && n < (int)sizeof(tl); si++)
      n += snprintf(tl + n, sizeof(tl) - n, " %s=%lu", bootStepName(bootSeq.steps[si]),
                    (unsigned long)bootStepEndMs[bootSeq.steps[si]]);
    LOGF("%s ready=%lu | SD %s (mount %lu ms, %u failed op(s) / %lu ms) | OLED %s\n", tl, (unsigned long)millis(),
         sdFaultName(sdFault()), (unsigned long)sdMountMs(), (unsigned)sdGuardFailures(), (unsigned long)sdGuardFailMs(),
         sOledFound ? "found" : "NOT FOUND");   // 3.7.61
  }
  LOGLN("Ready.");
}

void loop() {
  // 3.7.40: a rotation change (sync / SD card at boot) -> redraw what is on
  // the screen now, rotated. A dark screen needs nothing (the next one is
  // drawn rotated); playback redraws below (gPlayRedraw).
  if (gScrRotRedraw) {
    gScrRotRedraw = false;
    if (oledIsOn()) {
      if (appState == PLAYING)            gPlayRedraw = true;
      else if (trackMenuOpen)             renderTrackMenu();
      else if (setupScreen == SETUP_QR)   showDeviceQr();
      else if (setupScreen == SETUP_ACTIVATE) showActivationCode(false);   // (its 3 s keep running)
      else if (setupScreen == SETUP_ACTIVATE_QR) showActivationQr();   // 3.7.43
      else if (setupScreen == SETUP_ACT_STATUS) showActStatus(sActStatus);   // 3.7.46
      else if (setupScreen == SETUP_GUIDE) drawGuideScreen();   // 3.7.48 (its timer keeps running)
      else if (viewCount > 0)             drawBrowserList();
    }
  }
  // 3.7.34: a touch input change from a sync switches the input here (after
  // the sync, outside the silent-sync monitor).
  {
    bool needRelease = false;
    if (tinApplyPending(&needRelease) && needRelease) { touchNeedRelease = true; touchHold.cancel(); }
  }
  if (sdConsolePoll()) lastInputMs = millis();
  if (sConsoleSleep) goToSleep();   // 3.7.61: console `sleep [s]`; never returns
  updateEncoderButtons();
  chgTick();     // 3.7.62: GPIO15 USB sense + VBAT -> charge state (LEDs)
  ledTick();
  ledTxPoll();   // 3.7.41: ev=ledtx

  handleTouch();
  handleEncoder();
  actSessionTick();   // 3.7.46: the activation session (poll answers, "Activated!" -> sync)
  // 3.7.48: the guidance screen had its GUIDE_SCREEN_MS -> the home screen
  // (the QR; the list if a sync brought tales meanwhile).
  if (setupScreen == SETUP_GUIDE && oledIsOn() && appState == BROWSING && guideExpired(sGuideAt, millis())) showHome();
  // 3.7.50: the code view had its ACT_CODE_VIEW_MS -> the activation QR again.
  if (setupScreen == SETUP_ACTIVATE && oledIsOn() && appState == BROWSING && !trackMenuOpen &&
      sActCodeView.expired(millis()))
    showActivationQr();

  if (appState == PLAYING) {
    if (!loopAudio()) onTrackEnd();
  }

  if (appState == PLAYING) {
    // Seek overlay (touch+knob jog) takes priority over the volume overlay
    // -- takes over for SEEK_OVERLAY_HOLD_MS after the last jog tick.
    // Volume overlay takes over for VOLUME_OVERLAY_HOLD_MS after the last
    // volume-changing knob tick. Otherwise the screen is Game of Life.
    // Redraw only when the shown value actually changes (or the overlay
    // just started) -- avoids hammering the I2C bus with an identical
    // full-screen redraw on every single loop() iteration.
    static uint32_t lastShownSeekPos   = (uint32_t)-1;
    static int      lastShownVolumePct = -1;
    const bool forceRedraw = gPlayRedraw;   // 3.7.40: rotation changed mid-playback
    gPlayRedraw = false;
    if (forceRedraw) { lastShownSeekPos = (uint32_t)-1; lastShownVolumePct = -1; }
    if (seekChangedAtMs != 0 && millis() - seekChangedAtMs < SEEK_OVERLAY_HOLD_MS) {
      uint32_t pos = audioPositionSec();
      if (lastShownSeekPos != pos) {
        lastShownSeekPos = pos;
        drawTimeMeter("Seek", pos, audioDurationSec());
      }
      _lifeShownValid = false;   // 3.7.41: the grid is covered; redraw it after
    } else if (volumeChangedAtMs != 0 && millis() - volumeChangedAtMs < VOLUME_OVERLAY_HOLD_MS) {
      seekChangedAtMs  = 0;
      lastShownSeekPos = (uint32_t)-1;
      if (lastShownVolumePct != (int)cfgVolumePct) {
        lastShownVolumePct = cfgVolumePct;
        drawLevelMeter("Volume", cfgVolumePct);
      }
      _lifeShownValid = false;   // 3.7.41
    } else {
      seekChangedAtMs    = 0;
      volumeChangedAtMs  = 0;
      lastShownSeekPos   = (uint32_t)-1;
      lastShownVolumePct = -1;
      if (forceRedraw) lifeDraw();
      lifeTick();
    }
  } else {
    oledTick(selectedProgress());
  }

  unsigned long idle = millis() - lastInputMs;

  // 3.7.39: the activation screen (QR / code / instructions) stays at least
  // ACTIVATION_SCREEN_MIN_MS (2 min) after the last input, whatever the
  // owner's shorter "screen off after" (boot_seq.h screenOffAfterMs()).
  // 3.7.43: both views (text and QR); a click / tap restarts it, turning doesn't.
  // 3.7.46: the session's status screens too; when it runs out the session
  // ends (polling stopped, Wi-Fi off, code kept) and the light sleeps as below.
  if (oledIsOn() && appState != PLAYING &&
      idle > (unsigned long)screenOffAfterMs(cfgOledTimeoutSec, onActSessionScreen() || gAct.active())) {
    if (gAct.active()) {
      LOGLN("[act] activation screen timed out -- session over (code kept), screen off");
      actStatsEnd(ACTLE_TIMEOUT);
      actExec(gAct.stop());
    }
    screenOff();
  }

  // Battery-saving shortcut, PCB3/nextgen only: once the lamp is off AND
  // the OLED is off (nothing left showing anywhere), sleep immediately --
  // no need to wait out the rest of cfgSleepTimeoutSec (that timer exists
  // so a LIT lamp keeps glowing after the OLED goes dark; with the lamp
  // already off there's nothing left to time out FOR). Same visible user
  // experience either way -- a dark device looks identical whether it's
  // awake-idle or asleep -- only the power draw changes. Gated on
  // !touchWasDown so a wake/lamp-cycle that just turned the lamp off with
  // the finger still physically on the pad doesn't sleep out from under
  // that same touch and immediately wake back up on it.
  // 3.7.62: dormant (idle on USB). Unplugged -> the deep sleep it skipped;
  // any input / playback / screen -> a normal awake light again; otherwise
  // only the background-sync schedule runs (the sleep checks below would
  // re-enter dormant anyway).
  if (sChgDormant) {
    if (!chgKeepAwake()) {
      LOGLN("[chg] USB gone while idle -- deep sleep (the normal timing)");
      sChgDormant = false;
      sSleepPath = SLP_NORMAL;
      goToSleep();   // never returns
    }
    if (lastInputMs != sChgDormantInputMs || appState == PLAYING || oledIsOn() || touchWasDown) {
      LOGF("[chg] input while idle on USB -> awake (after %lu s)\n", (unsigned long)((millis() - sChgDormantSinceMs) / 1000));
      sChgDormant = false;
      if (appState != PLAYING) applyLeds();   // the lamp as a knob wake restores it
    } else {
      chgDormantSyncTick();
      return;
    }
  }

  if (lampIdx < 0 && !oledIsOn() && !touchWasDown && appState != PLAYING) {
    if (chgKeepAwake()) { chgDormantEnter("lamp and screen off", 0); return; }   // 3.7.62
    goToSleep();
    return;   // unreachable -- goToSleep() never returns -- but keeps the
              // lampIdx>=0 branch below honest about only running when awake
  }

  // Lit lamp: unchanged, full cfgSleepTimeoutSec of glow time after the
  // OLED goes dark.
  if (appState != PLAYING && idle > (unsigned long)cfgSleepTimeoutSec * 1000UL) {
    if (chgKeepAwake()) { chgDormantEnter("sleep timeout", 1); return; }   // 3.7.62: lamp hidden as in deep sleep
    goToSleep();
  }
}
