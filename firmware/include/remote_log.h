#pragma once
// TaleLight remote debug log (FW 3.7.12) on top of the shared
// a private debug-log client library (not included) client (a private debug-log service service, viewer
// a private debug-log service). No new backend.
//
//  - Records are small fixed-size structs in an RTC-memory ring
//    (REMOTE_LOG_MAX_RECORDS x 64 B), so they survive deep sleep and can be
//    added with WiFi off at any time (touch wake, calibration, sleep).
//  - remoteLogSync() runs inside the sync's existing WiFi window and uploads
//    the whole ring as ONE POST (/api/logMany entries), then clears it. On
//    failure the records stay for the next sync. It never connects WiFi
//    itself and every HTTP call has a short timeout.
//  - Viewer fields: project/suite "talelight", device = deviceId,
//    fw/hw = FW_VERSION/HW_ID, session = one id per reset (kept across deep
//    sleep wakes). Each entry's metrics carry "ev" (boot/wake/cal/stats/sleep)
//    plus named numbers/strings, and "age_s" = how long before the upload it
//    was recorded.
//  - 3.7.13: the ring lives in RTC_NOINIT memory, so it also survives panic,
//    watchdog, brownout and software resets (RTC_DATA_ATTR is reloaded by the
//    bootloader on every non-deep-sleep reset, which lost the records of every
//    session that crashed in 3.7.12). A magic catches power-up garbage.
//  - Inert unless the console param _log.enabled is true for this device
//    (or the project). With logging disabled the ring is just discarded.
#include <Arduino.h>
#include <esp_sleep.h>

enum RlType : uint8_t {
  RL_BOOT = 1,   // new session (reset / power-on)
  RL_WAKE,       // touch wake: confirmed or false
  RL_CAL,        // touch calibration: accepted or rejected (+ reason)
  RL_STATS,      // periodic touch summary (once per sync)
  RL_SLEEP,      // anomalies while arming touch wake for deep sleep
  RL_CRASH,      // 3.7.13: the previous run ended in a reset (crash_diag.cpp)
  RL_SYNC,       // 3.7.13: one per sync: result, failing stage, HTTP code, heap
  RL_HOLD,       // 3.7.14: hold-to-sync fired, or a shallow long press ignored
  RL_TOUCHX,     // 3.7.15: touch tuning extras (near-miss depth, sampler gaps), once per sync
  RL_TAPL,       // 3.7.16: press-to-lamp latency, first press after a touch wake vs the rest, once per sync
  RL_RTCCLK,     // 3.7.18: RTC slow clock (32 kHz crystal vs RC) at a new session / on change
  RL_SCHED,      // 3.7.18: every deep sleep: timer armed for the next daily 02:00 sync
  RL_FWCHK,      // 3.7.19: firmware check outcome (up to date / failed / updating / updated)
  RL_CAT,        // 3.7.20: SD catalog: heap at the sync phases, tales, parse stats; migration
  RL_AUTH,       // 3.7.21: device auth per sync: server verdict, key, self-test, clock fix-ups
  RL_DL,         // 3.7.23: download speed + LED scan cost (sub 0 = tales per sync, 1 = firmware OTA)
  RL_TSENS,      // 3.7.24: touch sensitivity at boot (new session) and on every change (sub = source)
  RL_REBASE,     // 3.7.26: a touch baseline was found wrong and re-set (sub = TouchRebaseReason, sub2 = state source)
  RL_TSTEP,      // 3.7.26: once per sync: re-learnt baseline steps per firmware state change (count + average)
  RL_TSTEPX,     // 3.7.26: once per sync: how often each re-baseline rule fired
  RL_TPRESS,     // 3.7.27: up to 3 press attempts (state, baseline, lowest reading, press line) per record
  RL_TARM,       // 3.7.28: the boot phase ended -- touch armed (sub 0 steady / 1 timeout, sub2 = boot cause)
  RL_SSYNC,      // 3.7.31: hourly silent sync outcome (sub = SsyncResult, sub2 = first input 0 none / 1 touch / 2 knob)
  RL_STOUCH,     // 3.7.33: touch during a background sync: gate verdicts + quiet confirmation (sub = SsyncConfirm)
  RL_STRACE,     // 3.7.33: the first tracker press of a background sync, 12 raw samples (sub = gate result)
  RL_SARM,       // 3.7.33: EVERY sleep entry: the touch-wake values armed (sub = SleepPath, sub2 = result)
  RL_TAWAKE,     // 3.7.33: sleep entry after a wake that ran the tracker: pad / tracker envelope of that wake
  RL_TIN,        // 3.7.34: touch input mode (capacitive / digital GPIO34): boot, change, digital sleep arm (sub = TinLogWhat)
  RL_LEDTX,      // 3.7.41: LED strip frames sent per second, per minute while awake (sub 0 full / 1 flushed at sleep)
  RL_DELETED,    // 3.7.42: the server said "device deleted" (sub = DelLogWhat); deleted_reset.h
  RL_ACT,        // 3.7.48: one activation session (sub = ActLogEnd, sub2 = ActLogPath)
  RL_PLAY,       // 3.7.48: a tale that would not start (sub 1 = the audio re-init retry played it)
  RL_RLOG,       // 3.7.60: a log upload (logMany POST) that failed: HTTP/TLS error + heap (uploaded by a later one)
  RL_CHG,        // 3.7.62: charge sense (GPIO15 USB / VBAT): boot, USB change, state change, awake-on-USB (sub = ChgLogWhat)
  RL_BREV,       // 3.7.63: board revision + derived settings (sub 0 = boot / new session, 1 = changed by a sync; sub2 = BoardRev)
};

// 3.7.62: ev=chg "what" codes (RL_CHG sub).
enum ChgLogWhat : uint8_t {
  CHGL_BOOT = 0,       // charge sense active at boot (sub2 = 1 if the wake was the USB plug-in)
  CHGL_USB,            // USB plugged in / unplugged (debounced)
  CHGL_STATE,          // charging <-> charged
  CHGL_AWAKE,          // idle on USB: stays awake instead of deep sleep (sub2: 0 idle, 1 sleep timeout, 2 after a sync)
  CHGL_OFF,            // charge sense configured but not active (sub2: 0 capacitive input, 1 no divider, 2 turned off)
  CHGL_FALSE_WAKE,     // a USB wake that found no USB -> back to sleep
};

// 3.7.48: ev=act codes. How the session ended (sub) / began (sub2).
enum ActLogEnd : uint8_t { ACTLE_ACTIVATED = 0, ACTLE_TIMEOUT, ACTLE_SYNC, ACTLE_SLEEP };
enum ActLogPath : uint8_t { ACTLP_SAVED_CODE = 0, ACTLP_CONNECT, ACTLP_ADOPTED };

// 3.7.42: ev=deleted "what" codes (RL_DELETED sub).
enum DelLogWhat : uint8_t {
  DEL_LOG_FIRST = 0,   // first 410 device_deleted: asking again in DELETED_CONFIRM_WAIT_MS
  DEL_LOG_NOT_CONFIRMED,   // the second answer was something else: nothing wiped
  DEL_LOG_WIPED,       // confirmed twice: tales/config/key wiped, restarting as a new device
};

// 3.7.34: ev=tinput "what" codes (RL_TIN sub). sub2: boot = DinBoot (digital) /
// 0xFF (capacitive), change = 0 SD card at boot / 1 sync, sleep = SleepPath.
enum TinLogWhat : uint8_t { TIN_LOG_BOOT = 0, TIN_LOG_CHANGE, TIN_LOG_SLEEP };

// 3.7.33: ev=sarm "path" codes (RL_SARM sub): which code path went to sleep.
enum SleepPath : uint8_t {
  SLP_NORMAL = 0,      // goToSleep() from loop(): lamp off + screen off, or the idle timeout
  SLP_SILENT_SYNC,     // after an hourly silent sync, no (confirmed) input
  SLP_FULL_SYNC,       // after the 02:00 / catch-up background sync, no input
  SLP_FALSE_WAKE,      // straight from setup(): touch wake not confirmed
  SLP_RECHECK,         // straight from setup(): early timer wake (RC drift guard)
  SLP_SKIP_SPACING,    // straight from setup(): hourly slot skipped (spacing)
  SLP_SKIP_BATTERY,    // straight from setup(): hourly slot postponed (battery)
  SLP_LOW_BATTERY,     // abortIfBatteryLow()
  SLP_PHANTOM,         // after a background sync whose latched touch was not confirmed
  SLP_INPUT_RELEASE,   // 3.7.34: straight from setup(): the digital input's release woke it (release-armed sleep)
};

// 3.7.33: ev=stouch "confirm" codes (RL_STOUCH sub).
enum SsyncConfirm : uint8_t {
  SCONF_LOG_NONE = 0,     // no touch latched (nothing to confirm)
  SCONF_LOG_TOUCH,        // confirmed by a touch in the quiet state -> lamp step
  SCONF_LOG_KNOB,         // ended by a knob interaction (knob wake, no lamp step)
  SCONF_LOG_PHANTOM,      // not confirmed in SSYNC_TOUCH_CONFIRM_MS -> no lamp, back to sleep
};

// 3.7.31: ev=ssync "result" codes (RL_SSYNC sub).
enum SsyncResult : uint8_t {
  SSYNC_SLEPT = 0,      // synced (any result), no input -> back to sleep
  SSYNC_WOKE,           // synced, input during it -> normal wake
  SSYNC_SKIP_BATTERY,   // not run: battery below HOURLY_SYNC_MIN_MV
  SSYNC_SKIP_SPACING,   // not run: a sync ended less than HOURLY_SYNC_SPACING_S ago
  SSYNC_ABORTED,        // 3.7.32: input during it -> sync aborted at a safe point, then a normal wake
};

// 3.7.20: ev=cat "result" codes (RL_CAT sub). sub2 = CAT_FLAG_* bits.
enum CatLogResult : uint8_t {
  CATLOG_SYNC_OK = 0,      // deviceState parsed completely, pruned, downloads done
  CATLOG_SYNC_JSON_ERROR,  // body malformed / cut off -- nothing pruned
  CATLOG_SYNC_NO_TRACKS,   // no tracks array -- nothing pruned
  CATLOG_MIGRATED,         // first boot of 3.7.20: catalog.json imported
  CATLOG_REIMPORTED,       // catalog.json rewritten by older firmware (rollback) merged back
  CATLOG_REPAIRED,         // index/order rebuilt or rec.bin recreated at boot
};
#define CAT_FLAG_CEILING   0x01   // CAT_MAX_TALES reached, tales skipped
#define CAT_FLAG_SD_FULL   0x02   // downloads skipped: not enough free space on the card
#define CAT_FLAG_URL_LONG  0x04   // a fileUrl longer than the download buffer was skipped

// 3.7.19: ev=fwchk "result" codes (RL_FWCHK sub).
enum FwCheckResult : uint8_t {
  FWCHK_UP_TO_DATE = 0,   // server answered, no update for this version
  FWCHK_CHECK_FAILED,     // checkUpdate request did not return 200
  FWCHK_BAD_REPLY,        // 200 but unparsable JSON / update offered without a url
  FWCHK_UPDATING,         // update offered, download starting (success reboots)
  FWCHK_UPDATE_FAILED,    // the OTA download/flash failed, still on the old firmware
  FWCHK_UPDATED,          // first boot of the new firmware after a successful OTA
};
// "3.7.19" -> 30719 (major*10000 + minor*100 + patch); 0 if unparsable.
int32_t fwVersionCode(const char *ver);

#define RL_MAX_VALUES 14

// Call once per boot/wake, right after the device id is known.
void remoteLogBegin(const char *deviceId);
// True on the first boot of a new session (reset/power-on, not a deep-sleep wake).
bool remoteLogNewSession();
const char *remoteLogSession();

// Buffer one record (any time; WiFi not needed). sub/sub2 are type-specific
// codes (see remote_log.cpp); v holds up to RL_MAX_VALUES numbers in the
// type's field order.
void remoteLogAdd(RlType type, uint8_t sub, uint8_t sub2, const int32_t *v, uint8_t n);

// 3.7.15: write values [from, from+n) of the most recent record of `type`
// (among the last few buffered), growing its value count if needed. Used to
// add the wake-to-light timings to the ev=wake record once setup() knows
// them. Returns false if no such record is buffered.
bool remoteLogPatchLast(RlType type, uint8_t from, const int32_t *v, uint8_t n);

// Inside a WiFi window: refresh the _log.enabled param (always on interactive
// syncs, at most every REMOTE_LOG_PARAMS_REFRESH_S otherwise) and upload the
// buffered records in one request. Returns true if the records were sent.
bool remoteLogSync(bool interactive);
// 3.7.32: optional abort check for the upload (a background sync the user
// interrupted): polled before the params fetch and before every batch; an
// aborted upload keeps the remaining records in the ring. nullptr = off.
void remoteLogSetAbortCheck(bool (*fn)());

uint16_t remoteLogPending();
