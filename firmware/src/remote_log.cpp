// TaleLight remote debug log -- see remote_log.h.
#include "remote_log.h"
#include "constants.h"
#include "log_util.h"
#include "touch_logic.h"   // touchCalReasonName()
#include "digital_input.h" // 3.7.34: dinBootName()
#include "board_rev.h"     // 3.7.63: boardRevName()
#include "crash_diag.h"    // crashStageName()
#include "tls_ca.h"        // 3.7.21
#if TL_REMOTE_LOG
#include <debuglog_util.h>   // not part of the public repo
#include <WiFi.h>          // 3.7.60: the upload fallback checks the link
#include <esp_heap_caps.h> // 3.7.60: heap before the upload (serial)
#endif
#include <esp_system.h>
#include <time.h>

#ifndef DEBUGLOG_DEVICE_KEY
#define DEBUGLOG_DEVICE_KEY ""   // injected by select_debuglog_key.py; "" = logging inert
#endif

// ── RTC state (survives deep sleep; re-initialised on power-on) ──────────────
struct RlRec {
  uint32_t t;                 // time(nullptr) when recorded (epoch once SNTP ran, else s since power-on)
  uint8_t  type, sub, sub2, n;
  int32_t  v[RL_MAX_VALUES];
};
// 3.7.13: the ring is RTC_NOINIT (kept through panic/watchdog/brownout/
// software resets; RTC_DATA_ATTR is reloaded by the bootloader on all of
// those). New magic: the layout differs from 3.7.12's RTC_DATA ring.
// 3.7.18: ring grew 16 -> 32 records (REMOTE_LOG_MAX_RECORDS): new magic, so
// the first boot after the OTA starts a clean ring instead of reading the old
// layout (the sync before the OTA uploaded it).
// 3.7.27: 32 -> 48 records (a 1-minute tap test is ~8 ev=tpress records on
// top of a sync's ~11): new magic again.
static const uint32_t RL_MAGIC = 0x7A1E10C8u;
static RTC_NOINIT_ATTR uint32_t rtcMagic;
static RTC_NOINIT_ATTR uint16_t rtcHead, rtcCount;
static RTC_NOINIT_ATTR uint32_t rtcDropped;
static RTC_NOINIT_ATTR RlRec    rtcRing[REMOTE_LOG_MAX_RECORDS];
static RTC_DATA_ATTR uint32_t rtcSession;      // new per reset (RTC_DATA: reloaded = 0 on any reset)
static RTC_DATA_ATTR uint32_t rtcParamsAt;     // time() of the last successful params fetch

static bool sNewSession = false;
static char sSession[12] = "";
static char sDevice[40] = "";

static const uint32_t EPOCH_MIN = 1600000000u;   // time() above this = real date (SNTP ran)

// 3.7.31: during the hourly silent sync the input-monitor task (core 1) adds
// touch records (ev=tarm/rebase/tpress) while the loop task adds sync records
// and uploads: every ring access is a short critical section. Never held
// across anything that can block (time(), String building, HTTP).
static portMUX_TYPE sRlMux = portMUX_INITIALIZER_UNLOCKED;

void remoteLogBegin(const char *deviceId) {
  // A new session per reset/power-on; deep-sleep wakes continue it. RTC
  // memory also survives a software reset (OTA reboot), so the ring is kept
  // then -- only the magic check (power-on garbage) clears it.
  if (rtcMagic != RL_MAGIC || rtcHead >= REMOTE_LOG_MAX_RECORDS || rtcCount > REMOTE_LOG_MAX_RECORDS) {
    rtcMagic = RL_MAGIC; rtcHead = 0; rtcCount = 0; rtcDropped = 0; rtcParamsAt = 0;
    rtcSession = 0;
  }
  // Records kept from a session that ended in a reset carry that session's
  // clock (time() restarts unless SNTP ran): age_s is only printed when both
  // stamps are real dates, so a stale since-boot stamp can't mislead.
  if (rtcSession == 0 || esp_reset_reason() != ESP_RST_DEEPSLEEP) {
    rtcSession = esp_random() | 1u;
    sNewSession = true;
  }
  snprintf(sSession, sizeof(sSession), "%08lx", (unsigned long)rtcSession);
  strlcpy(sDevice, deviceId ? deviceId : "", sizeof(sDevice));

#if TL_REMOTE_LOG
  DebugLogConfig cfg;
  cfg.project   = REMOTE_LOG_PROJECT;
  cfg.deviceKey = DEBUGLOG_DEVICE_KEY;
  cfg.deviceId  = sDevice;
  cfg.fw        = FW_VERSION;
  cfg.hw        = HW_ID;
  cfg.session   = sSession;
  cfg.caBundle    = TLS_CA_BUNDLE;       // 3.7.21: debuglog-util v1.2.0, CA-validated TLS
  cfg.caBundleLen = TLS_CA_BUNDLE_LEN;
  debugLogSetup(cfg);   // loads cached params from NVS; no network
  // 3.7.49: say it on serial -- the bench unit's 3.7.47/3.7.48 images made no
  // debug-log request at all on 2026-12-02 (a USB build without the key?).
  if (!DEBUGLOG_DEVICE_KEY[0]) LOGLN("[rlog] no debug-log device key in this build -- remote logging inert");
#endif
}

bool remoteLogNewSession() { return sNewSession; }
const char *remoteLogSession() { return sSession; }
uint16_t remoteLogPending() { return rtcMagic == RL_MAGIC ? rtcCount : 0; }

void remoteLogAdd(RlType type, uint8_t sub, uint8_t sub2, const int32_t *v, uint8_t n) {
  if (rtcMagic != RL_MAGIC) return;   // remoteLogBegin() not called this boot
  if (n > RL_MAX_VALUES) n = RL_MAX_VALUES;
  const uint32_t t = (uint32_t)time(nullptr);   // outside the critical section (time() may take a lock)
  portENTER_CRITICAL(&sRlMux);
  RlRec &r = rtcRing[rtcHead];
  r.t = t;
  r.type = type; r.sub = sub; r.sub2 = sub2; r.n = n;
  for (uint8_t i = 0; i < n; i++) r.v[i] = v[i];
  rtcHead = (uint16_t)((rtcHead + 1) % REMOTE_LOG_MAX_RECORDS);
  if (rtcCount < REMOTE_LOG_MAX_RECORDS) rtcCount++;
  else rtcDropped++;                   // oldest overwritten
  portEXIT_CRITICAL(&sRlMux);
}

bool remoteLogPatchLast(RlType type, uint8_t from, const int32_t *v, uint8_t n) {
  if (rtcMagic != RL_MAGIC || from >= RL_MAX_VALUES) return false;
  if (from + n > RL_MAX_VALUES) n = (uint8_t)(RL_MAX_VALUES - from);
  bool found = false;
  portENTER_CRITICAL(&sRlMux);
  for (uint16_t back = 1; back <= rtcCount && back <= 4; back++) {
    RlRec &r = rtcRing[(rtcHead + REMOTE_LOG_MAX_RECORDS - back) % REMOTE_LOG_MAX_RECORDS];
    if (r.type != type) continue;
    for (uint8_t i = r.n; i < from; i++) r.v[i] = 0;   // keep the layout positional
    for (uint8_t i = 0; i < n; i++) r.v[from + i] = v[i];
    if (r.n < from + n) r.n = (uint8_t)(from + n);
    found = true;
    break;
  }
  portEXIT_CRITICAL(&sRlMux);
  return found;
}

// ── Serialisation: field names per record type (order = the v[] order the
//    producers in touch_sense.cpp / main.cpp use) ─────────────────────────────
static const char *const kBoot[]  = {"reset_reason", "wake_cause", "cal_base", "cal_press_thr",
                                     "cal_stored", "batt_mv", "boots"};
static const char *const kWake[]  = {"first_raw", "sleep_base", "sleep_thr", "margin_pct", "false_run",
                                     "confirm_ms", "false_total", "confirmed_total",
                                     // 3.7.29: was hw_raw (unusable: read mid-count, docs/touch.md F10)
                                     "tap_total", "hw_thr",
                                     // 3.7.15 (confirmed touch wakes; main.cpp setup()): millis() since
                                     // app start (bootloader time not included) at setup() entry, rail
                                     // ramp start, lamp lit (rail fully on; the strip lights during the
                                     // ramp), setup() end (loop() starts).
                                     "setup_ms", "rail_ms", "lit_ms", "ready_ms"};
static const char *const kCal[]   = {"base", "median", "noise_x10", "ptp", "outliers", "n", "drift",
                                     "press_thr", "release_thr", "sleep_drop", "ref_base", "batt_mv",
                                     "touched_run", "cal_seq"};
static const char *const kStats[] = {"presses", "releases", "glitches", "near_miss", "stuck",
                                     "depth_avg", "depth_min", "depth_max", "false_wakes",
                                     "confirmed_wakes", "base_now", "press_thr", "margin_pct",
                                     "last_sleep_thr"};
static const char *const kSleep[] = {"base", "thr", "hw_thr", "spread"};
// 3.7.13 (crash_diag.cpp / main.cpp pollAndSync). "pc" and "bt0".."bt4" are
// printed as hex strings (code addresses).
static const char *const kCrash[] = {"reset_reason", "stage_ms", "panic_uptime_ms", "boots", "pc",
                                     "core", "bt_corrupt", "bt0", "bt1", "bt2", "bt3", "bt4"};
static const char *const kSync[]  = {"http_code", "tls_err", "heap_free", "heap_largest",
                                     "largest_before_req", "ms", "rssi", "lease_cached", "interactive",
                                     "attempts", "audio_released", "new_tracks", "trigger"};
// 3.7.14 (touch_sense.cpp touchSenseLogHold): raw/base/depth at the moment,
// the normal press threshold, how long it was held, uptime. 3.7.16:
// "edge_drop" (how far the reading fell inside the pre-press window when the
// press was accepted; sharp = at least half the press drop) replaces
// "deep_thr", and result 0 = a press without a sharp edge held TOUCH_SYNC_HOLD_MS (10 s until 3.7.22, 5 s from 3.7.23).
static const char *const kHold[]  = {"raw", "base", "depth", "edge_drop", "press_thr", "held_ms", "uptime_s"};
// 3.7.15 (touch_sense.cpp touchSenseLogStats, right after ev=stats): near
// misses = dips past half the press drop that never reached the press line;
// their depth range vs press_drop is what to tune from. shallow_rebases = the
// shallow-press guard fired. Sampler: samples taken by the background
// sampler, largest gap between two loop() drains, drains more than 100 ms
// apart, ring overflows (samples lost while loop() was blocked > 640 ms).
static const char *const kTouchX[] = {"near_miss", "nm_depth_min", "nm_depth_max", "press_drop", "release_drop",
                                      "press_depth_min", "shallow_rebases", "samples", "drain_gap_max_ms",
                                      "drain_gaps_100", "ring_overflows", "base_now",
                                      "drop_x10",    // 3.7.25: awake press drop in use, tenths of % (0 = default); 3.7.24: "sens" level
                                      "unsharp"};    // 3.7.27: press-line crossings without a sharp edge, absorbed
// 3.7.16 (touch_sense.cpp touchSenseLogStats): ms from the sample that
// completed a press to the lamp step for it. wake_* = the first press after a
// confirmed touch wake (the 1 -> 2 step), in_setup = how many of those were
// answered by setup()'s touch service (before loop()), old_wait = how long
// 3.7.15 would have left them waiting (setup() end minus the edge; 3.7.15
// only started sampling there, so a tap lifted before it was lost outright).
// tap_* = every other press.
static const char *const kTapL[] = {"wake_n", "wake_lat_avg", "wake_lat_max", "wake_in_setup",
                                    "old_wait_avg", "old_wait_max", "tap_n", "tap_lat_avg", "tap_lat_max"};
// 3.7.18 (rtc_clock.cpp): which clock times deep sleep. xtal 1 = RTC_SLOW_CLK
// is the 32.768 kHz crystal (read back), lock_ms = until it measured running
// (-1 = didn't), cal = slow-clock period in use (Q13.19 us), slow_hz from it,
// ppm = crystal error vs the 40 MHz XTAL. "clock" = the outcome name.
static const char *const kRtcClk[] = {"xtal", "lock_ms", "budget_ms", "cal", "slow_hz", "ppm", "wake_cause"};
// 3.7.18 (main.cpp armWakeSourcesAndSleep): sleep_s = seconds to the target,
// armed_s = timer actually armed (RC drift guard arms early), target = epoch
// of the target, target_hhmm = its local time (200 = 02:00), utc_off_min =
// local offset now (120 IST / 180 IDT), last_sync_age_s = since the end of the
// last sync attempt (-1 unknown). "plan" = daily / no_clock / recheck /
// catch_up, "clock" = xtal / rc.
static const char *const kSched[] = {"sleep_s", "armed_s", "target", "target_hhmm", "utc_off_min",
                                     "last_sync_age_s", "slow_hz",
                                     // 3.7.31: kind = what the wake at the target does (0 full sync,
                                     // 1 silent content sync); hourly_on = 0 while hourly syncs are
                                     // paused (cell below HOURLY_SYNC_MIN_MV at the last reading);
                                     // last_full_age_s = since the last FULL sync attempt (catch-up).
                                     "kind", "hourly_on", "last_full_age_s"};

// 3.7.19 (main.cpp checkFirmwareUpdate / post-OTA boot): ver = running
// firmware, offered = version the server offered (0 none), both as
// fwVersionCode() ints and as "version"/"offered_version" strings;
// http_code = checkUpdate's HTTP/transport code (0 = not requested, e.g. the
// post-OTA boot), check_ms = the check's duration, shown = the version screen
// was on the OLED, ota_stage/ota_code = otaLastResult() on update_failed.
static const char *const kFwChk[] = {"ver", "offered", "http_code", "check_ms", "shown", "ota_stage", "ota_code"};

// 3.7.20 (main.cpp pollAndSyncCore / setup catalog migration). Sync record:
// tales = live tales in the SD catalog, view = rows on the browse screen,
// free/largest_start = heap at sync start (before WiFi), largest_pre_ds = right
// before the deviceState request (WiFi up), largest_min_parse = smallest
// largest-free-block seen WHILE the deviceState TLS stream was being parsed,
// free/largest_post_parse = after it closed, largest_pre_dl = right before
// the first download's TLS session (-1 = nothing to download), parse_ms,
// srv_tracks = elements in the server list, pruned, pending = downloads
// queued, browse_max_ms = slowest browse-screen knob step (catalog reads +
// draw) since the previous sync. Migration records: tales = imported,
// parse_ms = how long the import took.
static const char *const kCat[] = {"tales", "view", "free_start", "largest_start", "largest_pre_ds",
                                   "largest_min_parse", "free_post_parse", "largest_post_parse",
                                   "largest_pre_dl", "parse_ms", "srv_tracks", "pruned", "pending",
                                   "browse_max_ms"};
static const char *catResult(uint8_t c) {
  switch (c) {
    case CATLOG_SYNC_OK: return "ok"; case CATLOG_SYNC_JSON_ERROR: return "json_error";
    case CATLOG_SYNC_NO_TRACKS: return "no_tracks_array"; case CATLOG_MIGRATED: return "migrated";
    case CATLOG_REIMPORTED: return "reimported"; case CATLOG_REPAIRED: return "repaired";
  }
  return "other";
}

static const char *fwChkResult(uint8_t c) {
  switch (c) {
    case FWCHK_UP_TO_DATE: return "up_to_date"; case FWCHK_CHECK_FAILED: return "check_failed";
    case FWCHK_BAD_REPLY: return "bad_reply";   case FWCHK_UPDATING: return "updating";
    case FWCHK_UPDATE_FAILED: return "update_failed"; case FWCHK_UPDATED: return "updated";
  }
  return "other";
}

// 3.7.21 (main.cpp logAuth): one per sync, after deviceState. "auth" = the
// server's X-TL-Auth verdict (ok = signed by the activated key, activate =
// key not activated yet, unsigned, invalid, unknown = no answer); ds_code =
// deviceState HTTP code; selftest 1 = ok, 2 = sign/verify failed, 3 = server
// golden vector mismatch; sign_ms = last/max signature time; clock_sets =
// times the clock was set from X-TL-Time (skew_s = how far off it was);
// tls_err/largest_before = the deviceState TLS session (CA-validated now).
static const char *const kAuth[] = {"ds_code", "selftest", "sign_ms", "sign_max_ms", "clock_sets",
                                    "skew_s", "tls_err", "largest_before"};
static const char *authState(uint8_t c) {
  switch (c) { case 1: return "ok"; case 2: return "activate"; case 3: return "unsigned"; case 4: return "invalid";
               case 5: return "deleted"; }   // 3.7.42
  return "unknown";
}

// 3.7.42 (main.cpp deleted-device reset, deleted_reset.h): what = first /
// not_confirmed / wiped; ds_code = the deviceState HTTP code of that answer;
// gap_ms = time since the first 410 device_deleted; tales = tales in the
// catalog before the wipe; files/dirs/failed/refused = the SD wipe
// (TlWipeStats); nvs_ok = 1 if the "tl" + "tlauth" namespaces were cleared.
static const char *const kDeleted[] = {"ds_code", "gap_ms", "tales", "files", "dirs", "failed", "refused", "nvs_ok"};

// 3.7.48 (main.cpp actStatsEnd(), activation_flow.h): one activation session.
// end = activated / timeout / sync (a sync took over) / sleep; path = how it
// began (saved_code = code shown at once, connect = "Connecting...",
// adopted = the view was up without a session). polls / poll_fails = signed
// activationState requests (fail = no HTTP answer), joins / join_fails =
// Wi-Fi joins of the session, last_http = the last poll's HTTPClient code,
// tls_err = the last failed poll's TLS error, first_answer_ms = session start
// -> first answer, session_ms, largest_min = smallest largest-free-block seen.
static const char *const kAct[] = {"polls", "poll_fails", "joins", "join_fails", "last_http", "tls_err",
                                   "first_answer_ms", "session_ms", "largest_min"};
// 3.7.48 (main.cpp startSelected()): a tale whose playback did not start.
// file = its file exists; largest/free = heap before the first try;
// largest_released = after the audio was released for the retry; retried =
// the retry ran; result: recovered (the retry played it) / failed.
static const char *const kPlay[] = {"file", "largest", "free", "largest_released", "retried"};
static const char *const kChg[] = {"state", "usb", "filt_mv", "raw_mv", "layout", "false_wakes", "awake_s"};   // 3.7.62
// 3.7.63 (main.cpp boardRevLog): rev 0 le43 / 1 v44 / 2 v45 (also as the
// "board_rev" string), amp_gain_db + charge_sense + digital_touch derived from
// it, stored 0 = no NVS "brev" yet (derived from the 3.7.55 / 3.7.62 keys).
static const char *const kBrev[] = {"rev", "amp_gain_db", "charge_sense", "digital_touch", "stored"};
// 3.7.60 (remoteLogSync): a logMany POST that failed (the records stayed in
// the ring). code = HTTP status or HTTPClient error (-1 = connect / TLS
// handshake failed, -1000 = Wi-Fi down); tls_err = mbedTLS error of the
// connection (-32512 = MBEDTLS_ERR_SSL_ALLOC_FAILED: no heap for the
// handshake); free/largest_before = heap before connecting, *_conn = with the
// TLS session up (0 = never got there); bytes / sent_bytes = body declared /
// handed over; entries = in that POST; pending = records in the ring;
// streak = this record and the failed uploads still waiting in the ring;
// posts_ok = batches this sync sent before it; fallback_ok = the same batch
// then went up the 3.7.59 way (body on the heap). sub2 bit 0 = background sync.
static const char *const kRlog[] = {"code", "tls_err", "free_before", "largest_before", "free_conn", "largest_conn",
                                    "bytes", "sent_bytes", "entries", "ms", "pending", "streak", "posts_ok",
                                    "fallback_ok"};

// 3.7.23 (main.cpp logDlPerf): kind "tales" = this sync's tale downloads,
// "firmware" = one OTA image. files, kb, ms = body transfer time, kbps;
// led_steps / led_us / led_max_us = the purple/orange scan's strip refreshes
// and the time spent in them (0 steps = no scan, screen off); oled_draws =
// percent redraws; led_cost_x100 = led_us per transfer ms in 0.01 % units
// (the upper bound of what the scan costs the download); step_bytes /
// min_step_ms = DL_LED_STEP_BYTES / DL_LED_MIN_INTERVAL_MS.
static const char *const kDl[] = {"files", "kb", "ms", "kbps", "led_steps", "led_us", "led_max_us",
                                  "oled_draws", "led_cost_x100", "step_bytes", "min_step_ms"};

// 3.7.25 (touch_sense.cpp touchSenseSetPressDrop): drop_x10 = awake press
// drop in use in tenths of % of the baseline (0 = calibrated default; 3.7.24
// sent a 1..9 "level" here), prev_x10 = before this record; base = calibrated
// untouched level the numbers are computed at; default_drop / press_drop =
// counts below base for the default / this value; press_thr / release_thr at
// base; noise_floor = the calibrated pressCounts (the drop never goes below
// it); live_base / live_press_thr = the awake tracker right now. "source" =
// sd / nvs / default (boot), sd_legacy / nvs_legacy (a 3.7.24 level converted
// at boot) or sync (a new value from deviceState); changed 0/1.
static const char *const kTSens[] = {"drop_x10", "prev_x10", "base", "default_drop", "press_drop", "press_thr",
                                     "release_thr", "noise_floor", "live_base", "live_press_thr"};
// 3.7.26 (touch_sense.cpp handleRebaseEvent): a touch baseline found wrong.
// "reason" (touch_logic.cpp touchRebaseReasonName): press_reclassified = the
// tracker held a press while the pad sat flat at the calibrated untouched
// level (pressed_ms = how long, sharp = it had begun with an edge);
// step_far_* = a re-learn after a state change landed > 2 press drops from
// the last good calibration; rebase_now_far_* = the end-of-setup rebase did;
// wake_seed_fallback = the stored awake baseline was implausible, the wake
// was seeded from the rail-off base (spread = that sleep_base, raw = first
// reading); cal_tracker_wrong = a calibration overruled the tracker (spread
// 1 = the tracker was holding a press); stuck = the 30 s guard. "src" =
// the state change involved (- = none). ref = last good calibration.
static const char *const kRebase[] = {"old_base", "new_base", "raw", "ref", "spread", "pressed_ms", "sharp",
                                      "uptime_s"};
// 3.7.26 (touch_sense.cpp touchSenseLogStats): per firmware state change,
// how many times the baseline was re-learnt after it (_n) and the average
// change of the untouched level in counts (_d, new - old; negative = the
// reading dropped, the direction a finger moves it).
static const char *const kTStep[] = {"audio_on_n", "audio_on_d", "audio_off_n", "audio_off_d", "oled_on_n",
                                     "oled_on_d", "oled_off_n", "oled_off_d", "led_n", "led_d", "wifi_on_n",
                                     "wifi_on_d", "wifi_off_n", "wifi_off_d"};
// notes = state changes announced; the rest count each re-baseline rule
// (see kRebase), plus rail_on_n/_d and the largest single learnt step up/down.
static const char *const kTStepX[] = {"notes", "learned", "unsteady_kept", "far_accepted", "far_rejected",
                                      "step_released", "reclassified", "rebase_now_far", "wake_seed_fallback",
                                      "cal_tracker_wrong", "rail_on_n", "rail_on_d", "max_up", "max_down"};
// 3.7.27 (touch_sense.cpp logAttempt): up to 3 press attempts per record, in
// order (n = how many are filled). aK_st = result + 10 x OLED on + 100 x
// (lamp level + 1, 0 = off) + 1000 x a tale playing + 10000 x within 3 s of a
// touch wake; result 0 = near miss (dipped past half the press drop), 1 =
// PRESS (lamp step; logged when it ends, so the lamp digit is the level it
// stepped TO), 2 = crossed without a sharp edge (absorbed), 3 = glitch (too
// brief), 4 = a dip inside a state-change re-learn window. base = baseline
// it was judged against, min = lowest reading, thr = press line. more =
// attempts not logged this window (cap TOUCH_ATTEMPT_LOG_MAX).
static const char *const kTPress[] = {"a1_st", "a1_base", "a1_min", "a1_thr", "a2_st", "a2_base", "a2_min",
                                      "a2_thr", "a3_st", "a3_base", "a3_min", "a3_thr", "more", "uptime_s"};
// 3.7.28 (touch_sense.cpp handleRebaseEvent): the boot phase ended. arm_ms =
// millis() since app start, wait_ms = since setup() asked for it, base = the
// armed baseline, old_base = the boot's baseline before it, raw = last
// reading, spread = the window's max - min, windows = arming windows taken,
// pre_arm_presses = presses accepted in the boot phase (lamp steps, never a
// sync), ref = last good calibration, reclassified = boot-phase presses
// released as a boot step at arming. result steady / timeout; boot = what
// started this boot (reset = power-on / reset / OTA, touch, knob, timer).
static const char *const kTArm[] = {"arm_ms", "wait_ms", "base", "old_base", "raw", "spread", "windows",
                                    "pre_arm_presses", "ref", "reclassified",
                                    // 3.7.29: the continuing wake press (touch wakes): how it ended
                                    // (0 still on at arming / not a confirmed wake, 1 lifted, 2 untouched
                                    // level after arming, 3 rebase), when (ms since app start), and
                                    // how many press edges were merged into it (no lamp step)
                                    "wake_end", "wake_end_ms", "wake_merged"};
// 3.7.31 (main.cpp runSilentSync): latch_ms = first input, ms after the
// silent sync started (-1 none); touch_n / knob_n = touch presses / detents +
// knob presses counted; blink_frames = blink frames sent; sync_ms = the
// sync's duration; lamp_step / home = what the wake did; batt_mv = cell at
// the wake; new_tracks = tales downloaded (-1 = the sync failed).
// 3.7.32: + abort_phase (-1 = no abort; else sync_abort.h SyncPhase: 1 start,
// 2 wifi, 3 clock, 4 report, 5 manifest, 6 settings, 7 prune, 8 download,
// 9 between, 10 commit, 11 rlog, 13 end), stop_phase, stop_ms (request ->
// sync stopped at its safe point), abort_ms (request -> blink off / wake
// action), kind (0 hourly silent, 1 02:00 full).
static const char *const kSSync[] = {"latch_ms", "touch_n", "knob_n", "blink_frames", "sync_ms", "lamp_step",
                                     "home", "batt_mv", "new_tracks", "abort_phase", "stop_phase", "stop_ms",
                                     "abort_ms", "kind"};
static const char *ssyncResult(uint8_t c) {
  switch (c) { case 0: return "slept"; case 1: return "woke"; case 2: return "skip_battery"; case 3: return "skip_spacing"; case 4: return "aborted"; }
  return "other";
}
// 3.7.33: ev=stouch -- touch during a background sync (silent_sync.h
// SilentTouchGate). seen = tracker presses looked at; qual = qualified (the
// latch needs one); rej_* = why the others didn't (unarmed: no sharp edge
// after arming, step: a state change near/inside it, shallow: never reached
// the calibrated line, short: not SSYNC_TOUCH_MIN_MS below it, bouncy:
// crossed back and forth); rej_depth = deepest rejected press (base - lowest
// reading); min_raw = lowest reading during the sync; confirm_ms = latch ->
// verdict; quiet_qual = presses qualified in the quiet window; notes_net /
// notes_sd = TSTEP_NET / TSTEP_SD state changes announced this sync; arm_base
// = the tracker's baseline at the end of the sync.
static const char *const kSTouch[] = {"seen", "qual", "rej_unarmed", "rej_step", "rej_shallow", "rej_short",
                                      "rej_bouncy", "rej_depth", "min_raw", "confirm_ms", "quiet_qual",
                                      "notes_net", "notes_sd", "arm_base"};
static const char *stouchConfirm(uint8_t c) {
  switch (c) { case 0: return "none"; case 1: return "touch"; case 2: return "knob"; case 3: return "phantom"; }
  return "other";
}
// 3.7.33: ev=strace -- t_ms = ms from the sync start to the press edge,
// base / line = untouched reference and the calibrated line it was judged
// against, s0..s10 = readings 10 ms apart from 4 samples before the edge
// (s4 = the sample that completed the tracker's press). result: qualified,
// open, or the rejection reason. (11 of the 12 samples fit the record.)
static const char *const kSTrace[] = {"t_ms", "base", "line", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
                                      "s8", "s9", "s10"};
static const char *straceResult(uint8_t c) {
  switch (c) { case 0: return "open"; case 1: return "qualified"; case 2: return "rej_none"; case 3: return "rej_unarmed";
               case 4: return "rej_step"; case 5: return "rej_shallow"; case 6: return "rej_short"; case 7: return "rej_bouncy"; }
  return "other";
}
// 3.7.33: ev=sarm -- every sleep entry: base/thr/hw_thr = the touch-wake
// reference and line written to the hardware (hw_thr = readback), spread =
// max - min of the accepted window, margin = %, steady / low = the window
// check (low = below the previous sleep's press line), pad_held = the release
// wait ran out (armed anyway since 3.7.33), tries = windows sampled, ms =
// time spent, prev_base = the previous sleep's reference, awake_base = the
// stored awake baseline, rail / wifi = their state while measuring (both
// must be 0: the sleep state).
static const char *const kSArm[] = {"base", "thr", "hw_thr", "spread", "margin", "steady", "low", "pad_held",
                                    "tries", "ms", "prev_base", "awake_base", "rail", "wifi"};
// 3.7.33: ev=tawake -- per wake that ran the awake tracker, at its sleep
// entry: samples, raw_min/raw_max (the pad reading's range), base_min/base_max
// (the tracker baseline's range), blind_ms (in state-change windows: no press
// decisions), down_ms (holding a press), presses / near_miss (since the last
// summary), uptime_s, armed, down (at sleep entry), base / raw (now).
static const char *const kTAwake[] = {"samples", "raw_min", "raw_max", "base_min", "base_max", "blind_ms", "down_ms",
                                      "presses", "near_miss", "uptime_s", "armed", "down", "base", "raw"};
// 3.7.34: ev=tinput -- the touch input (touch_input.cpp). digital 0/1,
// active_high, debounce_ms, raw = GPIO34 level now (-1 capacitive), pressed =
// debounced state, arm_level = the ext0 level armed (sleep; -1 = not armed),
// ext0_skipped 1 = the input read pressed at sleep entry so GPIO34 wake was
// NOT armed (3.7.35; that slot was "release_wake" in 3.7.34),
// err = esp_err_t of the arming (0 ok). 3.7.57, sleep only: ext0_skipped 1 =
// no GPIO34 wake armed at all (chatter cap or an arm error); din_arm = the arm
// (0 press, 1 release = the line read pressed at sleep entry, so the light
// wakes on its release and goes straight back to sleep; 2 none), din_act_ms =
// how long the line read pressed at sleep entry (0 = released at once),
// din_rel_wake = release wakes in a row (detail input_release = a release
// wake's own re-arm). "what" = boot / change / sleep;
// "detail" = the boot class, the change source (sd / sync) or the sleep path.
// 3.7.41: ev=ledtx -- led_tx_stats.h. start_s = uptime at the first minute,
// last_len_s = length of the last window, peak_fps = most frames/s in a >= 1 s
// window, unchanged = ticks whose frame equalled the last one sent (not sent),
// deferred = changed frames held back by the 30 fps cap; tx_s_x10_mN = frames
// per second x10 in minute N. Also "led_tx_s" as a readable string.
static const char *const kLedTx[] = {"start_s", "minutes", "last_len_s", "peak_fps", "frames", "unchanged",
                                     "deferred", "tx_s_x10_m0", "tx_s_x10_m1", "tx_s_x10_m2", "tx_s_x10_m3",
                                     "tx_s_x10_m4", "tx_s_x10_m5", "tx_s_x10_m6"};
static const char *const kTin[] = {"digital", "active_high", "debounce_ms", "raw", "pressed", "arm_level",
                                   "ext0_skipped", "err", "din_arm", "din_act_ms", "din_rel_wake"};
static const char *sleepPathName(uint8_t c) {
  switch (c) {
    case 0: return "normal"; case 1: return "silent_sync"; case 2: return "full_sync"; case 3: return "false_wake";
    case 4: return "recheck"; case 5: return "skip_spacing"; case 6: return "skip_battery"; case 7: return "low_battery";
    case 8: return "phantom"; case 9: return "input_release";
  }
  return "other";
}
static const char *sarmResult(uint8_t c) {
  switch (c) { case 0: return "arm_failed"; case 1: return "armed"; case 2: return "disarmed_false_wakes"; case 3: return "measured_only"; }
  return "other";
}
static const char *bootCauseName(uint8_t c) {
  switch (c) { case 0: return "reset"; case 1: return "touch"; case 2: return "knob"; case 3: return "timer"; }
  return "other";
}
static const char *stepSrcName(uint8_t c) {
  static const char *const k[] = {"audio_on", "audio_off", "oled_on", "oled_off", "led", "wifi_on", "wifi_off", "rail_on"};
  return c < sizeof(k) / sizeof(*k) ? k[c] : "-";
}

static const char *tsensSource(uint8_t c) {
  switch (c) { case 0: return "default"; case 1: return "sd"; case 2: return "nvs"; case 3: return "sync";
               case 4: return "sd_legacy"; case 5: return "nvs_legacy"; }
  return "other";
}

int32_t fwVersionCode(const char *ver) {
  int a = 0, b = 0, c = 0;
  if (!ver || sscanf(ver, "%d.%d.%d", &a, &b, &c) != 3) return 0;
  return (int32_t)a * 10000 + b * 100 + c;
}

static void fwCodeStr(char *out, size_t n, int32_t code) {
  snprintf(out, n, "%ld.%ld.%ld", (long)(code / 10000), (long)(code / 100 % 100), (long)(code % 100));
}

static const char *rtcClkName(uint8_t c) {
  switch (c) { case 0: return "xtal"; case 1: return "rc_timeout"; case 2: return "rc_skipped"; case 3: return "rc_badcal"; }
  return "other";
}
static const char *planName(uint8_t c) {
  switch (c) { case 0: return "daily"; case 1: return "no_clock"; case 2: return "recheck"; case 3: return "catch_up";
               case 4: return "hourly"; }   // 3.7.31
  return "other";
}

static const char *calTrigger(uint8_t c) {
  switch (c & 0x3F) { case 0: return "sync"; case 1: return "sync_failed"; case 2: return "boot_ota"; case 3: return "stale_before_sleep";
                      case 4: return "cold_boot"; }
  return "other";
}
static const char *syncResult(uint8_t c) {
  switch (c) {
    case 0: return "ok"; case 1: return "no_wifi"; case 2: return "http_failed";
    case 3: return "json_error"; case 4: return "no_tracks_array";
    case 5: return "aborted";   // 3.7.32: background sync stopped by user input
  }
  return "other";
}
// ev=sync "trigger" (main.cpp SyncTrigger), numeric: 0 timer poll,
// 1 hold-to-sync, 2 cold boot, 3 hourly silent sync (3.7.31), 4 the sync
// right after an activation session saw "Activated!" (3.7.46).
static const char *sleepEvent(uint8_t c) {
  switch (c) {
    case 1: return "pad_held";   // 3.7.33: touch wake is armed anyway (ev=sarm); up to 3.7.32 "pad_held_no_touch_wake"
    case 2: return "disarmed_after_false_wakes";
    case 3: return "arm_readback_failed";
    case 4: return "baseline_unsteady";
    case 5: return "stale_press_rebased";   // 3.7.17: base = stale tracker base, thr = calibrated press line, spread = raw
  }
  return "other";
}

// 3.7.60: records render into a fixed buffer (the streamed upload's scratch)
// instead of a String: no heap per record. Overflow marks the record as too
// long (the library then skips it; ~600 B is the longest record).
struct RlSink {
  char *p;
  size_t cap, n;
  bool over;
  RlSink &operator+=(const char *s) {
    const size_t l = strlen(s);
    if (over || n + l >= cap) { over = true; return *this; }
    memcpy(p + n, s, l);
    n += l;
    p[n] = 0;
    return *this;
  }
};

static void appendRecord(RlSink &out, const RlRec &r, uint32_t now) {
  const char *ev = "?";
  const char *const *names = nullptr;
  uint8_t nNames = 0;
  char extra[160] = "";
  switch (r.type) {
    case RL_BOOT:  ev = "boot";  names = kBoot;  nNames = sizeof(kBoot) / sizeof(*kBoot); break;
    case RL_WAKE:  ev = "wake";  names = kWake;  nNames = sizeof(kWake) / sizeof(*kWake);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\"",
               r.sub == 2 ? "tap" : r.sub ? "confirmed" : "false_wake");   // 3.7.29: + tap
      break;
    case RL_CAL: {
      ev = "cal"; names = kCal; nNames = sizeof(kCal) / sizeof(*kCal);
      TouchCalReason why = (TouchCalReason)r.sub;
      bool ok = touchCalAccepted(why);
      // 3.7.26: sub2 bit 7 = measure only (not the run state, nothing
      // applied), bit 6 = the tracker disagreed with the last good calibration.
      bool measured = (r.sub2 & 0x80) != 0;
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"reason\":\"%s\",\"trigger\":\"%s\",\"applied\":%d,\"ref_conflict\":%d",
               measured ? "measured" : ok ? "accepted" : "rejected", touchCalReasonName(why), calTrigger(r.sub2),
               measured ? 0 : 1, (r.sub2 & 0x40) ? 1 : 0);
      break;
    }
    case RL_STATS: ev = "stats"; names = kStats; nNames = sizeof(kStats) / sizeof(*kStats); break;
    case RL_SLEEP: ev = "sleep"; names = kSleep; nNames = sizeof(kSleep) / sizeof(*kSleep);
      snprintf(extra, sizeof(extra), ",\"event\":\"%s\"", sleepEvent(r.sub));
      break;
    case RL_CRASH: ev = "crash"; names = kCrash; nNames = sizeof(kCrash) / sizeof(*kCrash);
      snprintf(extra, sizeof(extra), ",\"stage\":\"%s\",\"panic\":\"%s\",\"reset\":\"%s\"", crashStageName(r.sub),
               panicKindName(r.sub2), r.n > 0 ? resetReasonName(r.v[0]) : "?");   // 3.7.22: reset name
      break;
    case RL_SYNC: ev = "sync"; names = kSync; nNames = sizeof(kSync) / sizeof(*kSync);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"stage\":\"%s\"", syncResult(r.sub),
               crashStageName(r.sub2));
      break;
    case RL_HOLD: ev = "hold"; names = kHold; nNames = sizeof(kHold) / sizeof(*kHold);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\"",
               r.sub == 1 ? "sync_fired" : r.sub == 2 ? "pre_arm_ignored" : "no_sharp_edge_ignored");
      break;
    case RL_TOUCHX: ev = "touchx"; names = kTouchX; nNames = sizeof(kTouchX) / sizeof(*kTouchX); break;
    case RL_TAPL:   ev = "tapl";   names = kTapL;   nNames = sizeof(kTapL) / sizeof(*kTapL);     break;
    case RL_RTCCLK: ev = "rtcclk"; names = kRtcClk; nNames = sizeof(kRtcClk) / sizeof(*kRtcClk);
      snprintf(extra, sizeof(extra), ",\"clock\":\"%s\"", rtcClkName(r.sub));
      break;
    case RL_SCHED:  ev = "sched";  names = kSched;  nNames = sizeof(kSched) / sizeof(*kSched);
      snprintf(extra, sizeof(extra), ",\"plan\":\"%s\",\"clock\":\"%s\"", planName(r.sub), r.sub2 ? "xtal" : "rc");
      break;
    case RL_CAT: ev = "cat"; names = kCat; nNames = sizeof(kCat) / sizeof(*kCat);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"ceiling\":%d,\"sd_full\":%d,\"url_too_long\":%d", catResult(r.sub),
               (r.sub2 & CAT_FLAG_CEILING) ? 1 : 0, (r.sub2 & CAT_FLAG_SD_FULL) ? 1 : 0, (r.sub2 & CAT_FLAG_URL_LONG) ? 1 : 0);
      break;
    case RL_AUTH: ev = "auth"; names = kAuth; nNames = sizeof(kAuth) / sizeof(*kAuth);
      // 3.7.49 (sync_auth.h): retry_401 = the 401 retry ran; ui_401 = what the
      // user got after deviceState 401: activation (code view) / no_code
      // ("click to retry") / none (no 401, or a background sync).
      snprintf(extra, sizeof(extra), ",\"auth\":\"%s\",\"key\":%d,\"key_new\":%d,\"code_shown\":%d,\"retry_401\":%d,\"ui_401\":\"%s\"",
               authState(r.sub), (r.sub2 & 1) ? 1 : 0, (r.sub2 & 2) ? 1 : 0, (r.sub2 & 4) ? 1 : 0, (r.sub2 & 8) ? 1 : 0,
               (r.sub2 & 16) ? "no_code" : (r.sub2 & 32) ? "activation" : "none");
      break;
    case RL_DL: ev = "dl"; names = kDl; nNames = sizeof(kDl) / sizeof(*kDl);
      snprintf(extra, sizeof(extra), ",\"kind\":\"%s\"", r.sub ? "firmware" : "tales");
      break;
    case RL_TSENS: ev = "tsens"; names = kTSens; nNames = sizeof(kTSens) / sizeof(*kTSens);
      snprintf(extra, sizeof(extra), ",\"source\":\"%s\",\"changed\":%d", tsensSource(r.sub), r.sub2 ? 1 : 0);
      break;
    case RL_REBASE: ev = "rebase"; names = kRebase; nNames = sizeof(kRebase) / sizeof(*kRebase);
      snprintf(extra, sizeof(extra), ",\"reason\":\"%s\",\"src\":\"%s\"", touchRebaseReasonName(r.sub), stepSrcName(r.sub2));
      break;
    case RL_TSTEP:  ev = "tstep";  names = kTStep;  nNames = sizeof(kTStep) / sizeof(*kTStep);   break;
    case RL_TSTEPX: ev = "tstepx"; names = kTStepX; nNames = sizeof(kTStepX) / sizeof(*kTStepX); break;
    case RL_TPRESS: ev = "tpress"; names = kTPress; nNames = sizeof(kTPress) / sizeof(*kTPress);
      snprintf(extra, sizeof(extra), ",\"n\":%u", r.sub);
      break;
    case RL_TARM: ev = "tarm"; names = kTArm; nNames = sizeof(kTArm) / sizeof(*kTArm);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"boot\":\"%s\"", r.sub ? "timeout" : "steady",
               bootCauseName(r.sub2));
      break;
    case RL_SSYNC: ev = "ssync"; names = kSSync; nNames = sizeof(kSSync) / sizeof(*kSSync);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"first\":\"%s\"", ssyncResult(r.sub),
               r.sub2 == 1 ? "touch" : r.sub2 == 2 ? "knob" : "none");
      break;
    case RL_STOUCH: ev = "stouch"; names = kSTouch; nNames = sizeof(kSTouch) / sizeof(*kSTouch);
      snprintf(extra, sizeof(extra), ",\"confirm\":\"%s\",\"kind\":%u", stouchConfirm(r.sub), r.sub2);
      break;
    case RL_STRACE: ev = "strace"; names = kSTrace; nNames = sizeof(kSTrace) / sizeof(*kSTrace);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\"", straceResult(r.sub));
      break;
    case RL_TIN: ev = "tinput"; names = kTin; nNames = sizeof(kTin) / sizeof(*kTin);
      snprintf(extra, sizeof(extra), ",\"what\":\"%s\",\"detail\":\"%s\"",
               r.sub == TIN_LOG_BOOT ? "boot" : r.sub == TIN_LOG_CHANGE ? "change" : "sleep",
               r.sub == TIN_LOG_BOOT ? (r.sub2 == 0xFF ? "capacitive" : dinBootName(r.sub2))
               : r.sub == TIN_LOG_CHANGE ? (r.sub2 ? "sync" : "sd") : sleepPathName(r.sub2));
      break;
    case RL_DELETED: ev = "deleted"; names = kDeleted; nNames = sizeof(kDeleted) / sizeof(*kDeleted);
      snprintf(extra, sizeof(extra), ",\"what\":\"%s\"",
               r.sub == DEL_LOG_FIRST ? "first" : r.sub == DEL_LOG_NOT_CONFIRMED ? "not_confirmed" : "wiped");
      break;
    case RL_ACT: ev = "act"; names = kAct; nNames = sizeof(kAct) / sizeof(*kAct);
      snprintf(extra, sizeof(extra), ",\"end\":\"%s\",\"path\":\"%s\"",
               r.sub == ACTLE_ACTIVATED ? "activated" : r.sub == ACTLE_TIMEOUT ? "timeout"
               : r.sub == ACTLE_SYNC ? "sync" : "sleep",
               r.sub2 == ACTLP_SAVED_CODE ? "saved_code" : r.sub2 == ACTLP_CONNECT ? "connect" : "adopted");
      break;
    case RL_PLAY: ev = "play"; names = kPlay; nNames = sizeof(kPlay) / sizeof(*kPlay);
      snprintf(extra, sizeof(extra), ",\"result\":\"%s\"", r.sub ? "recovered" : "failed");
      break;
    case RL_RLOG: ev = "rlog"; names = kRlog; nNames = sizeof(kRlog) / sizeof(*kRlog);   // 3.7.60
      snprintf(extra, sizeof(extra), ",\"result\":\"upload_failed\",\"background\":%d", (r.sub2 & 1) ? 1 : 0);
      break;
    case RL_CHG: {   // 3.7.62
      ev = "chg"; names = kChg; nNames = sizeof(kChg) / sizeof(*kChg);
      static const char *const kWhat[] = {"boot", "usb", "state", "awake_on_usb", "off", "false_wake"};
      const char *st = r.n > 0 ? (r.v[0] == 1 ? "charging" : r.v[0] == 2 ? "charged" : "on_battery") : "?";
      snprintf(extra, sizeof(extra), ",\"what\":\"%s\",\"charge\":\"%s\",\"detail\":%u",
               r.sub < sizeof(kWhat) / sizeof(*kWhat) ? kWhat[r.sub] : "other", st, (unsigned)r.sub2);
      break;
    }
    case RL_BREV:   // 3.7.63
      ev = "brev"; names = kBrev; nNames = sizeof(kBrev) / sizeof(*kBrev);
      snprintf(extra, sizeof(extra), ",\"board_rev\":\"%s\",\"src\":\"%s\"", boardRevName(r.sub2), r.sub ? "sync" : "boot");
      break;
    case RL_LEDTX: {
      ev = "ledtx"; names = kLedTx; nNames = sizeof(kLedTx) / sizeof(*kLedTx);
      int k = snprintf(extra, sizeof(extra), ",\"at\":\"%s\",\"led_tx_s\":\"", r.sub ? "sleep" : "minutes");
      const int mins = r.n > 1 ? r.v[1] : 0;
      for (int i = 0; i < mins && 7 + i < r.n && k > 0 && k < (int)sizeof(extra) - 12; i++)
        k += snprintf(extra + k, sizeof(extra) - k, "%s%ld.%ld", i ? "," : "", (long)(r.v[7 + i] / 10),
                      (long)(r.v[7 + i] % 10));
      if (k > 0 && k < (int)sizeof(extra) - 2) snprintf(extra + k, sizeof(extra) - k, "\"");
      break;
    }
    case RL_TAWAKE: ev = "tawake"; names = kTAwake; nNames = sizeof(kTAwake) / sizeof(*kTAwake); break;
    case RL_SARM: ev = "sarm"; names = kSArm; nNames = sizeof(kSArm) / sizeof(*kSArm);
      snprintf(extra, sizeof(extra), ",\"path\":\"%s\",\"result\":\"%s\"", sleepPathName(r.sub), sarmResult(r.sub2));
      break;
    case RL_FWCHK: {
      ev = "fwchk"; names = kFwChk; nNames = sizeof(kFwChk) / sizeof(*kFwChk);
      char ver[16] = "?", off[16] = "";
      if (r.n > 0 && r.v[0] > 0) fwCodeStr(ver, sizeof(ver), r.v[0]);
      if (r.n > 1 && r.v[1] > 0) fwCodeStr(off, sizeof(off), r.v[1]);
      int k = snprintf(extra, sizeof(extra), ",\"result\":\"%s\",\"version\":\"%s\"", fwChkResult(r.sub), ver);
      if (off[0] && k > 0 && k < (int)sizeof(extra))
        snprintf(extra + k, sizeof(extra) - k, ",\"offered_version\":\"%s\"", off);
      break;
    }
  }
  char buf[64];
  snprintf(buf, sizeof(buf), "{\"dt\":%lu,\"metrics\":{\"ev\":\"%s\"", (unsigned long)r.t, ev);
  out += buf;
  out += extra;
  for (uint8_t i = 0; i < r.n && i < nNames; i++) {
    const char *nm = names[i];
    bool addr = !strcmp(nm, "pc") || (nm[0] == 'b' && nm[1] == 't' && nm[2] >= '0' && nm[2] <= '9');
    if (addr && r.v[i] == 0) continue;   // no address captured
    if (addr) snprintf(buf, sizeof(buf), ",\"%s\":\"0x%08lx\"", nm, (unsigned long)(uint32_t)r.v[i]);
    else      snprintf(buf, sizeof(buf), ",\"%s\":%ld", nm, (long)r.v[i]);
    out += buf;
  }
  // battery-powered vs USB: no VBUS sense on this board; a Lolin D32 on USB
  // charges the cell / feeds VBAT at ~4.2 V, so >= 4150 mV is a hint only.
  int bi = r.type == RL_CAL ? 11 : r.type == RL_BOOT ? 5 : -1;
  if (bi >= 0 && bi < r.n && r.v[bi] > 0) out += r.v[bi] >= 4150 ? ",\"usb_likely\":true" : ",\"usb_likely\":false";
  // How long ago (only when both stamps are on the same clock).
  if ((r.t >= EPOCH_MIN) == (now >= EPOCH_MIN) && now >= r.t) {
    snprintf(buf, sizeof(buf), ",\"age_s\":%lu", (unsigned long)(now - r.t));
    out += buf;
  }
  out += "}}";
}

static bool (*sAbortFn)() = nullptr;   // 3.7.32
void remoteLogSetAbortCheck(bool (*fn)()) { sAbortFn = fn; }

#if TL_REMOTE_LOG   // the streamed upload needs the (non-public) debug-log library
// 3.7.60: one upload batch as the streamed body's entries (debugLogEntriesStream
// renders each twice: to count, then to send -- appendRecord is deterministic
// for a fixed `now`). Entry k is the ev=dropped note, when there is one.
struct RlBatch {
  const RlRec *recs;
  uint16_t k;
  uint32_t now;
  uint32_t dropped;
};
static size_t renderBatchEntry(uint16_t i, char *out, size_t cap, void *ctx) {
  const RlBatch *b = (const RlBatch *)ctx;
  if (i < b->k) {
    RlSink s = {out, cap, 0, false};
    appendRecord(s, b->recs[i], b->now);
    return s.over ? cap : s.n;   // too long -> the library skips it
  }
  int n = snprintf(out, cap, "{\"dt\":%lu,\"metrics\":{\"ev\":\"dropped\",\"records\":%lu}}", (unsigned long)b->now,
                   (unsigned long)b->dropped);
  return n > 0 ? (size_t)n : 0;
}

// 3.7.60: a failed streamed logMany -> an ev=rlog record (goes up with the
// next upload that works; with fallback_ok right away) and a GET event
// (params/get, a GET, kept working on the lights whose POSTs never arrived).
static void logUploadFailure(const DebugLogPostInfo &pi, uint16_t postsOk, bool fallbackOk) {
  uint16_t pending, streak = 1;
  portENTER_CRITICAL(&sRlMux);
  pending = rtcCount;
  for (uint16_t back = 1; back <= rtcCount; back++)
    if (rtcRing[(rtcHead + REMOTE_LOG_MAX_RECORDS - back) % REMOTE_LOG_MAX_RECORDS].type == RL_RLOG) streak++;
  portEXIT_CRITICAL(&sRlMux);
  const int32_t v[] = {pi.code, pi.tlsErr, (int32_t)pi.freeBefore, (int32_t)pi.largestBefore,
                       (int32_t)pi.freeConnected, (int32_t)pi.largestConnected, (int32_t)pi.bytes,
                       (int32_t)pi.sentBytes, pi.entries, (int32_t)pi.ms, pending, streak, postsOk,
                       fallbackOk ? 1 : 0};
  remoteLogAdd(RL_RLOG, 0, sAbortFn ? 1 : 0, v, sizeof(v) / sizeof(*v));
  char msg[220];
  snprintf(msg, sizeof(msg),
           "rlog upload failed: http %d tls %d heap %u/%u before, %u/%u tls up, %u/%u B, %u entries, %u ms, "
           "%u pending, streak %u, fallback %s, %s",
           pi.code, pi.tlsErr, (unsigned)pi.freeBefore, (unsigned)pi.largestBefore, (unsigned)pi.freeConnected,
           (unsigned)pi.largestConnected, (unsigned)pi.sentBytes, (unsigned)pi.bytes, (unsigned)pi.entries,
           (unsigned)pi.ms, (unsigned)pending, (unsigned)streak, fallbackOk ? "ok" : "failed",
           sAbortFn ? "background" : "interactive");
  const bool sentEv = debugEvent(REMOTE_LOG_SUITE, msg, "warn");
  LOGF("[rlog] %s -> event %s\n", msg, sentEv ? "sent" : "FAILED too");
}

#endif

bool remoteLogSync(bool interactive) {
  if (rtcMagic != RL_MAGIC) return false;
  if (sAbortFn && sAbortFn()) return false;   // 3.7.32: aborted sync -- records stay for the next one
  uint32_t now = (uint32_t)time(nullptr);
  uint32_t t0 = millis();

  bool fetch = interactive || rtcParamsAt == 0 || now < rtcParamsAt ||
               now - rtcParamsAt >= REMOTE_LOG_PARAMS_REFRESH_S;
#if TL_REMOTE_LOG
  if (fetch && debugParamsFetch(REMOTE_LOG_SUITE)) rtcParamsAt = now;
  if (!debugLogEnabled()) {
#else
  (void)fetch;
  {
#endif
    // Not enabled for this device (or no key in this build): drop the
    // records so they can't pile up / leak into a later enabled period.
    if (rtcCount) LOGF("[rlog] logging disabled -- %u records discarded\n", rtcCount);
    portENTER_CRITICAL(&sRlMux);
    rtcCount = 0; rtcDropped = 0;
    portEXIT_CRITICAL(&sRlMux);
    return false;
  }
#if TL_REMOTE_LOG
  if (rtcCount == 0) return true;

  // 3.7.26: in batches of REMOTE_LOG_UPLOAD_BATCH, oldest first; each batch
  // is cleared once acknowledged (see constants.h -- a full ring in one POST
  // stopped arriving at all, and a failed upload kept it full for good).
  // 3.7.31: each batch is copied out under the ring lock, then serialised and
  // posted without it (records added meanwhile are newer: they stay).
  // 3.7.60: streamed (debuglog-util v1.4.0 debugLogEntriesStream): the TLS
  // connection is opened first and every record is rendered into a static
  // scratch while it is sent, so no body sits on the heap during the
  // handshake. Up to 3.7.59 the batch was built as a String plus the
  // library's std::string copy (~4-8 KB each) BEFORE the connect. On 3.7.54+
  // two lights' uploads stopped arriving a few syncs after the update while
  // their params/get (a GET, no body, same TLS) kept working (one
  // pre-OTA sync got one batch of 10 through, then no second one); a
  // body-sized heap squeeze in the handshake fits that (as with 3.7.25's
  // full ring), but was not seen on a device. A
  // failed POST is therefore recorded (ev=rlog: HTTP / TLS error, heap before
  // the connect and with the session up) and reported at once with a GET event.
  uint16_t sent = 0, posts = 0;
  bool ok = true;
  static RlRec batch[REMOTE_LOG_UPLOAD_BATCH];   // loop task only
  while (rtcCount > 0) {
    if (sAbortFn && sAbortFn()) { ok = false; LOGLN("[rlog] upload aborted -- remaining records kept"); break; }   // 3.7.32
    uint16_t k, left;
    uint32_t dropped;
    portENTER_CRITICAL(&sRlMux);
    left = rtcCount;
    k = left < REMOTE_LOG_UPLOAD_BATCH ? left : REMOTE_LOG_UPLOAD_BATCH;
    dropped = rtcDropped;
    uint16_t start = (uint16_t)((rtcHead + REMOTE_LOG_MAX_RECORDS - left) % REMOTE_LOG_MAX_RECORDS);
    for (uint16_t i = 0; i < k; i++) batch[i] = rtcRing[(start + i) % REMOTE_LOG_MAX_RECORDS];
    portEXIT_CRITICAL(&sRlMux);
    const bool last = k == left;
    RlBatch b = {batch, k, now, last ? dropped : 0};
    const uint16_t n = (uint16_t)(k + (b.dropped ? 1 : 0));   // + ev=dropped if the ring overflowed since the last upload
    LOGF("[rlog] upload %u of %u records: heap free %u, largest %u before the connect\n", k, left,
         (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    ok = debugLogEntriesStream(REMOTE_LOG_SUITE, n, renderBatchEntry, &b);
    posts++;
    const DebugLogPostInfo pi = debugLogLastPost();   // a copy: the fallback below overwrites it
    LOGF("[rlog] -> %s: http %d, tls %d, %u/%u B, %u entries, %u ms, heap %u/%u with TLS up, session=%s\n",
         ok ? "OK" : "FAILED", pi.code, pi.tlsErr, (unsigned)pi.sentBytes, (unsigned)pi.bytes,
         (unsigned)pi.entries, (unsigned)pi.ms, (unsigned)pi.freeConnected, (unsigned)pi.largestConnected, sSession);
    if (!ok) {
      // Fallback: the same batch the 3.7.59 way (whole body on the heap,
      // debugLogEntriesJson). If only this works, the streamed path is what
      // broke; if both fail, the ev=rlog numbers say why.
      bool fb = false;
      char *one = (char *)malloc(DEBUGLOG_ENTRY_MAX);   // freed before the POST
      if (one && WiFi.status() == WL_CONNECTED && !(sAbortFn && sAbortFn())) {
        String body;
        body.reserve(k * 360 + 96);
        body += "[";
        for (uint16_t i = 0, kept = 0; i < n; i++) {
          const size_t len = renderBatchEntry(i, one, DEBUGLOG_ENTRY_MAX, &b);
          if (!len || len >= DEBUGLOG_ENTRY_MAX) continue;
          if (kept++) body += ",";
          body += one;
        }
        body += "]";
        free(one);
        one = nullptr;
        fb = debugLogEntriesJson(REMOTE_LOG_SUITE, body.c_str());
        LOGF("[rlog] fallback (body on the heap, %u B) -> %s, http %d, tls %d\n", body.length(), fb ? "OK" : "FAILED (kept)",
             debugLogLastPost().code, debugLogLastPost().tlsErr);
      }
      free(one);   // nullptr after a fallback POST; set when it never ran
      ok = fb;
      if (!ok) { logUploadFailure(pi, (uint16_t)(posts - 1), false); break; }
    }
    portENTER_CRITICAL(&sRlMux);
    rtcCount = rtcCount >= k ? (uint16_t)(rtcCount - k) : 0;   // the oldest k are acknowledged
    if (last && rtcDropped == dropped) rtcDropped = 0;
    portEXIT_CRITICAL(&sRlMux);
    if (pi.code != 200) logUploadFailure(pi, (uint16_t)(posts - 1), true);   // after the ack: can't push out a sent record's slot
    sent = (uint16_t)(sent + k);
  }
  LOGF("[rlog] %u records in %u POSTs, %u left, %lu ms\n", sent, posts, rtcCount, (unsigned long)(millis() - t0));
  return ok;
#else
  (void)t0;
  return false;   // unreachable: the compiled-out client discards the records above
#endif
}
