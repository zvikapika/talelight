#pragma once

#include "led_layout.h"   // 3.7.58: SILENT_BLINK_PIXEL = ledCentreIndex(LED_COUNT)

// Your backend address lives in include/user_config.h (copy it from
// include/user_config.h.example; docs/firebase-setup.md step 9).
#if __has_include("user_config.h")
#include "user_config.h"
#elif defined(ARDUINO)
#error "include/user_config.h is missing: copy include/user_config.h.example to include/user_config.h and set TL_SITE_HOST (docs/firebase-setup.md)"
#else
// host-native unit tests only (pio test -e native): a placeholder backend
#define TL_SITE_HOST   "your-project-id.web.app"
#define TL_WEB_APP_URL "https://" TL_SITE_HOST
#define TL_API_BASE    TL_WEB_APP_URL "/api/talelight"
#define TL_REMOTE_LOG  0
#endif
#ifndef TL_REMOTE_LOG
#define TL_REMOTE_LOG  0
#endif
#if defined(ARDUINO) && defined(__cplusplus)
namespace tl_cfg_check {
constexpr bool streq(const char *a, const char *b) { return *a == *b && (*a == 0 || streq(a + 1, b + 1)); }
static_assert(!streq(TL_SITE_HOST, "your-project-id.web.app"),
              "Set TL_SITE_HOST in include/user_config.h to YOUR Firebase Hosting site (docs/firebase-setup.md)");
}
#endif

#define PRODUCT_NAME     "TaleLight"
#define FW_VERSION       "3.7.63"

// 3.7.19: how long the end-of-firmware-check screen ("Firmware 3.7.19" /
// "up to date" | "check failed") and the post-OTA "Updated to 3.7.19" stay up.
#define FW_VERSION_SCREEN_MS 1800

// Hardware identifier sent with FW_VERSION on every checkUpdate
// (&hwId=PCBV3). TaleLight has exactly one hardware variant, this board (the
// unified v3 board shared with StoryBox/TalkieClockie); the server accepts
// only PCBV3 and keys the firmware store by it. Do not change the string:
// it is part of the OTA contract with every shipped light.
#define HW_ID            "PCBV3"

// WiFi behaviour: true -> the link stays up for the whole wake (a second
// sync skips the reconnect) and is dropped only at sleep. false -> each
// sync connects then disconnects (original TaleLight behaviour, unchanged
// by this migration).
#define WIFI_STAY_AWAKE  false

// startSelected()'s failure branch (playAudioFromFile() returned false)
// historically treated ANY playback-start failure as a permanently bad
// download: mark TrackMeta::failed=true, catalogSave(), which hides the
// track from buildView()'s browser list AND (via pollAndSync()'s
// `m.failed || !trackFileExists(tid)` check) queues a full SD re-download
// on the next sync -- appropriate for a genuinely corrupt/truncated file,
// but WRONG for a heap-pressure-transient "[audio_task] task create
// failed" (confirmed via real-device heap_caps_get_largest_free_block
// logging -- see audio_util.cpp's setupAudio()/audioTaskWarmup() comment):
// the file on SD is perfectly fine, re-downloading it wastes bandwidth
// AND flash write cycles, and hiding it from the browser makes a real
// message vanish for a session or more over pure bad luck in allocator
// timing, not a real defect.
//
// true  (legacy behaviour): every playback-start failure disables the
//       track and queues a redownload, same as before this flag existed.
// false (default): a playback-start failure is logged and the track stays
//       in the browser, untouched, on the assumption it's the heap-
//       pressure case above -- worst case, the user tries to play it again
//       (the I2S/heap state has likely changed by then) instead of losing
//       the message. Only downloadTrack() itself returning false (the file
//       genuinely never arrived, or arrived corrupt) still sets `failed`,
//       via the completely separate check in pollAndSync() -- this flag
//       does not touch that path at all.
#define DISABLE_AND_REDOWNLOAD_FAILED_TRACKS false

// ── Touch false-positive data collection build (one-off diagnostic) ────────
// Field reports of CONSTANT touch false positives on real PCB3 units --
// unsurprising, since TOUCH_UNTOUCHED_GUARD/TOUCH_TOUCHED_GUARD above were
// never actually measured on this board (seeded from TalkieClockie's
// values on the same pin/core, per that comment, because "no v3 PCB exists
// yet to re-measure against" at the time). Rather than guess at a new
// threshold blind, this build collects real raw touchRead() data to see
// what an untouched pad on a real v3 unit actually reads over time.
//
// When TOUCH_COLLECT_MODE is on:
//   - touch wake is NOT armed in goToSleep() -- per explicit direction, a
//     unit exhibiting constant false wake-ups shouldn't keep doing so just
//     because it's now also instrumented. The knob (ext1) wake is disabled
//     too, so the ONLY thing that ever wakes this build is the timer.
//   - every wake collects TOUCH_COLLECT_DURATION_MS of raw touchRead() at
//     TOUCH_COLLECT_POLL_MS cadence, uploads it, and goes straight back to
//     sleep -- no lamp, no audio, no OLED browsing, no OTA check. The touch
//     reading is captured with the peripheral rail POWERED (matches the
//     TalkieClockie post-touch-diag methodology this mirrors: collection
//     only runs while VCC_SW is HIGH, since an unpowered-rail reading
//     wouldn't reflect the pad's real in-use noise floor).
//   - upload target is talelightTouchCollect (firebase/functions/index.js),
//     new dedicated endpoint mirroring TalkieClockie's tcTouchDiag pattern
//     but with the far simpler raw-samples-only payload this collection
//     needs (no filter/fast/slow/flags state to log -- there's no release
//     algorithm running at all in this build).
//
// Build/upload with:
//   TOUCH_COLLECT_MODE=1 pio run -e esp32dev -t upload
// Not set (default 0): completely normal firmware, this whole block compiles
// out. See select_touch_collect_mode.py for the env-var -> CPPDEFINES wiring
// (same mechanism as TalkieClockie's TOUCH_DIAG_MODE).
#ifndef TOUCH_COLLECT_MODE
#define TOUCH_COLLECT_MODE 0
#endif
#define TOUCH_COLLECT_DURATION_MS 3000UL
#define TOUCH_COLLECT_POLL_MS     100UL   // 10Hz, per explicit direction
// One timer wake every 7s while this diagnostic build is active -- fast
// enough to run through many touched/untouched test windows quickly during
// an active hands-on test session (life is short), without hammering the
// server so hard that a wake burns most of its own budget just uploading.
#define TOUCH_COLLECT_WAKE_POLL_US (7ULL * 1000000ULL)

// ── Interactive live touch-reading tool (one-off diagnostic) ───────────────
// Companion to TOUCH_COLLECT_MODE above, for a different question: not "what
// does an untouched pad drift to over many wakes", but "what does the raw
// reading do in real time, live, while I deliberately touch/release/hold/
// wiggle the pad" -- with a human directly steering the session via the
// knob button instead of waiting on a fixed timer.
//
// When TOUCH_LIVE_MODE is on:
//   - device boots NORMALLY asleep (deep sleep at the end of setup(), no
//     content sync, no lamp) -- the ONLY wake source armed is the knob
//     button (ext1), matching goToSleep()'s existing knob-wake arming.
//   - first knob press: wakes, powers the peripheral rail (so OLED has
//     power -- it's on VCC_SW like SD/amp, not the always-on 3V3 rail LED_PIN
//     uses), inits the OLED, and starts printing the live raw touchRead()
//     value to the OLED continuously (as fast as the display can redraw)
//     for as long as it stays awake.
//   - second knob press: stops, drops the rail, and goes back to deep
//     sleep armed the same way (knob wake only) -- ready for the next
//     press-to-wake/press-to-sleep cycle without a reflash.
//   - completely separate code path from TOUCH_COLLECT_MODE (different
//     wake source, different display, different exit condition) -- the two
//     are mutually exclusive; do not set both.
//
// Build/upload with:
//   TOUCH_LIVE_MODE=1 pio run -e esp32dev -t upload
// Not set (default 0): completely normal firmware, this whole block compiles
// out. See select_touch_collect_mode.py for the env-var -> CPPDEFINES wiring.
#ifndef TOUCH_LIVE_MODE
#define TOUCH_LIVE_MODE 0
#endif
// OLED redraw cadence while live-printing the touch reading -- fast enough
// to feel live/responsive to a finger on the pad, slow enough not to
// saturate the I2C bus or make the display flicker-redraw pointlessly.
#define TOUCH_LIVE_REFRESH_MS 100UL

// ── Debug logging ──────────────────────────────────────────────────────────
#define LOG_ENABLED       1
#define LOG_BAUD          115200
#define DEBUG_CMD_BUF_LEN 96

#define DEVICE_ID_LEN    24

// ---------------------------------------------------------------------------
// Board pins + hardware constants: the PCBV3 board (the only TaleLight
// hardware variant -- unified board shared with StoryBox/TalkieClockie,
// Lolin D32 module, same physical carrier). No board-revision selection.
// ---------------------------------------------------------------------------
// ── Unified board v3 (shared with StoryBox/TalkieClockie) ────────────────
// I2S audio -- LCK/DIN/BCK net labels, identical to StoryBox/TalkieClockie
// on this same physical board.
#define I2S_LRC          4    // LCK net
#define I2S_DOUT         16   // DIN net
#define I2S_BCLK         17   // BCK net

#define LED_PIN          13   // NEOPIXEL net

// External 32.768 kHz RTC crystal (Y1) on GPIO32/33 (XTAL_32K_P/N, the
// ESP32's only crystal pins; nothing else in this pin map uses 32/33).
// FW 3.7.18 makes it RTC_SLOW_CLK -- see rtc_clock.h. Values from
// TalkieClockie's production build (same board) except the wake budget.
#define XTAL_LOCK_MAX_MS        3000   // power-on/reset/timer wake: wait this long for it to start (TC saw 1.1-1.5 s cold)
#define XTAL_LOCK_WAKE_MAX_MS    150   // touch/knob wake (lamp latency): typical lock ~35 ms after deep sleep
#define XTAL_LOCK_POLL_MS          2   // between "is it running" probes
#define XTAL_LOCK_CAL_CYCLES     100   // rtc_clk_cal() cycles per probe (~3 ms)
#define XTAL_SLOWCLK_CAL_CYCLES 1024   // calibration of the selected slow clock (~31 ms; resolution <1 ppm)
#define XTAL_SLOWCLK_CAL_CYCLES_WAKE 256 // same on touch/knob wakes (~8 ms; ~3 ppm = 0.3 s/day)
// 3.7.22: a failed start is remembered in NVS (survives resets, unlike the
// RTC_DATA flag): the next XTAL_RETRY_AFTER_BOOTS power-ups / resets / timer
// wakes skip the probe (RC), then one tries again. Was: the full
// XTAL_LOCK_MAX_MS wait on every reset on a board whose crystal never starts.
#define XTAL_RETRY_AFTER_BOOTS   20

// Peripheral power gate -- POWER_CTRL net, drives VCC_SW, the switched
// rail that feeds the SD card holder, the LED strip, and (on this
// product, since there's no separate amp-enable pin -- see AUDIO_SW_PIN
// below) the audio amp too. GENUINELY GATED IN HARDWARE: on the shared
// v2/v3 board, StoryBox's SD card was completely unpowered until this
// pin was driven HIGH -- a real, previously-shipped bug class on this
// exact board (see StoryBox/TalkieClockie's own constants.h for the full
// history). MUST be driven HIGH in setup() before ANY SD/LED/audio
// peripheral init runs -- see main.cpp's setup() sequencing comment.
#define PERIPHERAL_POWER_PIN  27   // POWER_CTRL net

// I2C (new on this board vs. TaleLight's old ESP32-S3 hardware, added for
// exmachina-common-oled-util). Pull-ups R8/R12 (4.7K) go to the always-on
// VCC, NOT VCC_SW, on every board revision (v3..v4.4), while the OLED (J11)
// is on VCC_SW. 3.7.61: so with the rail off the pull-ups back-power the OLED
// through SDA/SCL whatever the firmware does (bench v4.2: VCC_SW ~1.1 V, the
// OLED still ACKs) -- a board-level fix (R8/R12 to VCC_SW). The firmware's
// part: Wire.end() + both pins undriven, no internal pull, before every
// rail-off (bus_park.h), and Wire only begins after the rail is up.
#define I2C_SDA_PIN      21
#define I2C_SCL_PIN      14

// Encoder -- ENC_A/ENC_B net labels, identical pins to StoryBox/
// TalkieClockie on this board. See encoder_util.cpp: INPUT_PULLUP +
// attachInterrupt(..., CHANGE), matching StoryBox's proven pattern
// (TaleLight's OLD ESP32-S3 encoder code used the same pullup+CHANGE
// shape already, so this part of the migration is low-risk).
#define ENCODER_A_PIN    18
#define ENCODER_B_PIN    19

// Knob push-button -- RTC-capable (wake-eligible), but GPIO34-39 have NO
// internal pull-up/pull-down circuitry on classic ESP32. Firmware MUST
// NOT call INPUT_PULLUP on this pin (that would be silently wrong even
// though it compiles) -- pinMode(PIN_KNOB_BTN, INPUT) and rely on the
// (not-yet-built) board's external pull-up, exactly like StoryBox's
// BUTTON_PIN=39 / TalkieClockie's touch-adjacent RTC pins on this same
// board family.
#define PIN_KNOB_BTN     39

// 3.7.34: optional DIGITAL "touch" input (admin console: Touch input =
// Digital input (GPIO34)) -- a TTP223 module's OUT or a microswitch. Free
// on PCB v3; input-only, RTC_GPIO4 (ext0 deep-sleep wake), and like 39 it
// has NO internal pull-up/pull-down: the module drives it, a switch needs
// an external resistor to the ALWAYS-ON 3.3 V (not VCC_SW, which is off in
// deep sleep). See digital_input.h / touch_input.h.
#define DIGITAL_INPUT_PIN 34
#define DIN_SAMPLE_MS         2      // background sampler period (debounce resolution)
#define DIN_RELEASE_WAIT_MS   3000UL // sleep entry: wait this long for a held input to be released
#define DIN_ARM_SETTLE_MS     120UL  // 3.7.35: after railOff(), before the arm check (= TOUCH_ARM_SETTLE_MS)
#define DIN_ARM_CHECK_MS      50UL   // 3.7.35: arm check window; ANY active sample -> not released
// 3.7.57 (TalkieClockie 1.9.89, ported): a line that reads active
// in the check window gets up to this long (rail off, debounced) to read
// released before the sleep is armed; how long it stayed active is logged
// (din_act_ms: a finger lifting takes hundreds of ms, a blip tens). Still
// active after it -> the sleep arms the RELEASE (ext0 at the inactive level)
// instead of no input wake at all (digital_input.h tinPlanSleepWake()).
#define DIN_ARM_RELEASE_WAIT_MS 1500UL
// Release wakes in a row (no other wake between them) before a sleep entry
// that reads active falls back to knob / timer only (a chattering line).
#define DIN_RELEASE_WAKE_MAX  4
// 3.7.61: sleep entry, rail off: GPIO39 sampled this long; any LOW sample ->
// the knob ext1 wake is not armed for this sleep (main.cpp armKnobWake()).
#define KNOB_ARM_CHECK_MS     30UL
// Extra buttons TaleLight has that StoryBox/TalkieClockie don't. Both are
// genuinely free, non-strapping pins per the approved v3 pin budget.
#define PIN_BACK_BTN     5
// PIN_CONFIRM_BTN: kept wired even though a source audit of the current
// TaleLight main.cpp found its only call site (confirmPressed() in
// handleEncoder()) does nothing but bump lastInputMs -- i.e. it defers
// sleep/idle timeout and otherwise has NO UI behavior at all. The
// original constants.h even says "reserved for future UI" outright. This
// migration keeps the pin allocated (cheap -- it's a free GPIO either
// way) and keeps confirmPressed() wired into encoder_util exactly as
// before, but does NOT invent new behavior for it -- a genuinely dead
// feature shouldn't gain new semantics just because the hardware is being
// rewritten. If MyFirstJukebox-style "confirm" semantics are ever wanted
// here, that's a product decision for a human, not something to guess at
// during a hardware migration.
#define PIN_CONFIRM_BTN  26

// Quadrature edges (encoder_util's Gray-code ISR counts every A/B edge)
// per UI step. 2 was inherited from the old S3 code and moved the selection
// twice per click; 4 (FW 3.7.11) halves it. All knob uses share this via
// encoderConsumeDelta(): browser/menu selection, volume (VOLUME_STEP_PCT
// per step) and seek (JOG_SECONDS per step) all became half as sensitive.
#define ENC_COUNTS_PER_DETENT 4

// ── Touch sensor ─────────────────────────────────────────────────────────
// GPIO15/T3 -- same touch pin TalkieClockie's v3 block uses (see its
// constants.h for the full pin-selection rationale: T3 is the only
// touch-capable pin not otherwise claimed on this board once GPIO32/33
// are reserved for the RTC crystal and GPIO14 is I2C SCL).
//
// *** POLARITY INVERSION -- THE #1 MIGRATION TRAP ON THIS FILE ***
// Classic ESP32's touchRead() DECREASES on touch. TaleLight's OLD
// ESP32-S3 hardware INCREASES on touch (the opposite polarity). This
// project migrated its touch handling from a raw threshold comparison to
// exmachina-common-touch-util's rate-of-change (EMA) algorithm (v1.1.0+
// touchEdge* continuous API) -- see main.cpp's gTouchCfg for the runtime
// config and that library's README for the full algorithm rationale.
// touchEdgeUpdate()'s press/release detection is direction-agnostic by
// construction (it asks "did the reading change FAST", not "which way is
// touched"), but touchedGuard/untouchedGuard below still encode classic
// ESP32's DECREASES-on-touch polarity (touchedGuard is the LOW value,
// untouchedGuard is the HIGH value) -- inverted from what an S3 port
// would need.
#define TOUCH_PIN               15   // T3
// ── Touch detection: baseline-relative (FW 3.7.8) ────────────────────────
// FW <= 3.7.7 compared touchRead() against a FIXED raw 850 while awake and
// passed 850 to touchSleepWakeUpEnable() for deep sleep. Two problems:
//  - On classic ESP32 the Arduino core 3.3.x touch driver IGNORES that
//    threshold argument (esp32-hal-touch-ng.c touchSleepWakeUpEnable(): the
//    ESP32 branch builds touch_sleep_config_t with no threshold). The real
//    wake threshold was the core's own auto-benchmark, 98.5 % of the
//    reading taken at the FIRST touchRead() of each boot (touchBenchmark-
//    Threshold(), s_thresh2bm_ratio = 1.5 %). Only 1.5 % below a boot-time
//    reading -> false wakes; and after a touch wake that first reading was
//    taken with the finger still on the pad -> the threshold sat below the
//    touched level -> touching no longer woke it.
//  - 850 was ~15 % below an untouched ~1000 measured on bare copper on
//    battery; through the printed wall a press drops less, so presses
//    hovered around 850.
// Now (see touch_logic.h / touch_sense.cpp): press = reading this many
// percent below a tracked untouched baseline, release = back above the
// smaller release drop (hysteresis). USB (touched reads ~0) is a 100 %
// drop, so it always passes.
// 3.7.15: 6/3 -> 10/5 (the defaults until the first calibration) -- see
// TOUCH_CAL_PRESS_PCT below for the remote-log numbers behind it.
#define TOUCH_PRESS_DROP_PCT     10
#define TOUCH_RELEASE_DROP_PCT    5
#define TOUCH_MIN_DROP_COUNTS    20     // floor for very low baselines
// A press "held" this long is treated as a shift of the untouched level
// and re-baselined (keeps a drifted pad from blocking sleep forever).
#define TOUCH_STUCK_MS        30000UL
// 3.7.15: a press that sits back ABOVE the press threshold (between press
// and release, no finger reads like that) for this long is re-baselined and
// released at once instead of after TOUCH_STUCK_MS (TouchLogicConfig::
// shallowStuckMs). Up to 3.7.14 every tap during those 30 s was invisible.
#define TOUCH_SHALLOW_STUCK_MS 2000UL
// 3.7.26 (docs/touch.md F1): the untouched reading steps 3-11 % when the
// light's own state changes (audio, OLED, lamp/LED, Wi-Fi, rail). Every
// such change is announced to the tracker (touchSenseNoteStateChange()):
// samples are ignored for TOUCH_STEP_HOLDOFF_MS (+ the length of a fade),
// then the median of TOUCH_STEP_LEARN_SAMPLES samples (80 ms) is the new
// baseline. 150 ms: the driver's IIR (alpha 1/2 per 10 ms) has settled to
// < 1 % of a step after ~70 ms; the OLED/I2S/LED edges are instant. A press
// in progress at the change (the lamp steps on the press edge) is released
// once the reading sits flat at/above the press line for
// TOUCH_STEP_PRESSED_FLAT_MS instead of the 2 s shallow guard.
// 3.7.27: 150 / 8 / 300 -> 80 / 6 / 150. Each re-learn was 230 ms of
// blindness, and a touch wake announces rail_on, led, oled_on, oled_off and
// audio_on within its first ~0.9 s (ev=wake ready_ms 830-1088): taps in
// that second fell into back-to-back windows. 80 ms is still > 99 % of an
// instant step through the IIR; the learnt windows of 3.7.26 were all
// steady (ev=tstepx unsteady_kept 0 of 39 re-learns, 11-07).
#define TOUCH_STEP_HOLDOFF_MS         80
#define TOUCH_STEP_LEARN_SAMPLES       6
#define TOUCH_STEP_PRESSED_FLAT_MS   150
// 3.7.27: a press that spanned a state change and whose new untouched level
// reads below the release line ends when the reading has risen by >= one
// press drop from the press minimum, is flat for TOUCH_STEP_PRESSED_FLAT_MS
// and is within this % of the pre-press level. 15 %: the largest announced
// step logged is the OLED's 11.4 % (122 of 1070); the lamp levels' own
// steps aren't logged one by one (ev=tstep led_d averages +15 / +42).
#define TOUCH_STEP_RISE_BAND_PCT      15
#define TOUCH_SEEDED_RISE_BAND_PCT    15
// 3.7.27: a state change announced while a dip that began at least this long (2 samples)
// before it is in progress is a finger already landing, not the step: its
// re-learn waits until that press (or dip) is over instead of blanking it.
#define TOUCH_STEP_EDGE_GUARD_MS      20
// 3.7.27: ev=tpress -- one entry per press attempt (3 per record), at most
// this many per upload window (the rest are counted in the last record).
#define TOUCH_ATTEMPT_LOG_MAX         24
// 3.7.26 (F2): a press flat for this long at/above the press line of the
// last GOOD calibration, with no sharp edge or a tracker baseline more than
// half a press drop above that calibration, is a locked-in baseline, not a
// finger: reclassified. Well under TOUCH_SYNC_HOLD_MS, so it can't become
// a phantom sync (11-03: three syncs fired with nobody on the pad).
#define TOUCH_UNTOUCHED_FLAT_MS     2000
// 3.7.28 (docs/touch.md §15): boot phase. From the first reading of every
// boot until the tracker is ARMED, every announced state change (rail on,
// OLED/I2C bring-up, screen off, audio setup, Wi-Fi, LED) blanks at least
// TOUCH_BOOT_STEP_HOLDOFF_MS, and only press edges seen AFTER arming (or
// the confirmed touch-wake press) can grow into a hold-to-sync. 250 ms:
// 3.7.26 learnt the OLED bring-up step (-122/-125) cleanly with 150 ms +
// 80 ms after setupOled() returned (6 re-learns in 7 wakes, 11-07); 3.7.27's 80 ms + the
// "finger landed" check took it for a finger. Arming at the end of
// setup(): TOUCH_BOOT_ARM_SETTLE_MS, then TOUCH_BOOT_ARM_SAMPLES steady
// samples (spread <= touchSteadyBand()) are the baseline; at the latest
// TOUCH_BOOT_ARM_MAX_MS after the request (then the current baseline).
#define TOUCH_BOOT_STEP_HOLDOFF_MS   250
#define TOUCH_BOOT_ARM_SETTLE_MS      80
#define TOUCH_BOOT_ARM_SAMPLES         8
#define TOUCH_BOOT_ARM_MAX_MS       2000
// 3.7.29 (docs/touch.md §16): the confirmed wake press stays ONE press
// (no lamp step, still a hold-to-sync counted from the wake) until a real
// release -- see TouchLogicConfig::wakeContinue. 0 = the 3.7.28 behaviour.
#define TOUCH_WAKE_PRESS_CONTINUES     1
// Deep-sleep wake threshold, computed right before every sleep from a
// fresh untouched baseline measured with WiFi/OLED/audio already off and
// PERIPHERAL_POWER_PIN released the way deep sleep leaves it:
// threshold = baseline - margin %. The margin starts at
// TOUCH_SLEEP_DROP_PCT, widens by TOUCH_SLEEP_DROP_STEP_PCT after each
// unconfirmed (false) touch wake, up to TOUCH_SLEEP_DROP_MAX_PCT, and
// narrows by 1 point per confirmed touch wake. Kept in RTC memory.
// 3.7.29: floor 5 -> 10 %, and a short tap that lifted before setup()
// could see it is a TAP wake (touchClassifyWake()), no longer a false one
// (which ratcheted the margin to 24 % on 11-07). First readings of the 59
// confirmed wakes on record (both units, 10-27..11-07): 53 were 17.9-97.9 %
// below sleep_base (11-07 unit A: 29-38 %); 6 were under 10 % (-0.2..8.4 %:
// unit B 11-03, unit A 11-02 on the old 5 % line), which docs/touch.md F3
// reads as a hand closing in. 10 % is above those and under a third of a
// normal tap. Short taps on 11-07 woke the hardware through lines armed at
// 5-20 % (the logged margin_pct is the one after the +4).
#define TOUCH_SLEEP_DROP_PCT      10   // 3.7.12-3.7.28: 5
#define TOUCH_SLEEP_DROP_STEP_PCT  4
#define TOUCH_SLEEP_DROP_MAX_PCT  24
// 3.7.29: an unconfirmed touch wake is a TAP (lamp steps, no hold) when
// the armed line was at least this deep, that sleep's reference was
// steady and the first reading is not more than TOUCH_WAKE_TAP_ABOVE_PCT
// above it; otherwise it is a false wake as before.
#define TOUCH_WAKE_TAP_MIN_PCT    10
#define TOUCH_WAKE_TAP_ABOVE_PCT   3
// After this many false touch wakes IN A ROW at the max margin, sleep once
// without touch wake (knob + the daily 02:00 timer still wake it; the next
// non-touch wake re-arms touch) -- stops a battery-draining wake loop.
#define TOUCH_FALSE_WAKE_DISARM_AFTER 6
// Pre-sleep baseline measurement.
#define TOUCH_ARM_RELEASE_WAIT_MS 10000UL  // wait this long for a held pad to be released
// 3.7.17: during that wait, this many consecutive samples (TOUCH_SAMPLE_MS
// apart, i.e. 250 ms) at or above the CALIBRATED press line end a "press"
// the tracker holds against a stale baseline (see touchSenseWaitRelease()).
#define TOUCH_RELEASE_UNTOUCHED_SAMPLES 25
#define TOUCH_ARM_SETTLE_MS          120UL // after releasing the rail pin, before sampling
#define TOUCH_ARM_SAMPLES             16   // 10 ms apart (the core's filter period)
#define TOUCH_ARM_MAX_SPREAD_PCT       4   // max-min above this = unstable, resample
// False-wake guard: on a touch wake the press must be seen (this many
// consecutive 10 ms samples below the wake threshold) within
// TOUCH_WAKE_CONFIRM_MS of the first touch reading of the boot, otherwise
// the device goes straight back to sleep and the lamp is left unchanged.
// 3.7.15: the wake threshold is the one written for this sleep
// (rtcSleepThr = pre-sleep baseline - sleep margin, the same line the
// sleeping hardware just crossed), kept in RTC memory, so the check needs
// no NVS read; up to 3.7.14 it was the awake press threshold of the
// pre-sleep baseline (3 % after a calibration).
#define TOUCH_WAKE_CONFIRM_SAMPLES     2
#define TOUCH_WAKE_CONFIRM_MS        300UL
// Serial status line period while awake (raw, baseline, thresholds).
#define TOUCH_LOG_PERIOD_MS        10000UL
// Simple confirm-poll debounce: a state change (touched<->untouched)
// must read consistently for this many consecutive samples before it's
// accepted -- guards against a single noisy sample flipping the decision.
// Shorter press-confirm than release-confirm: a fresh press should feel
// instant when cycling the lamp.
// 3.7.15: samples come from a background sampler every TOUCH_SAMPLE_MS
// (10 ms, the core's filter period; esp_timer, touch_sense.cpp) into a
// ring that handleTouch() drains, so a slow loop() iteration (OLED redraw,
// SD, a blocking LED fade) can no longer skip a short tap. Press 3 x 10 ms
// (was 3 x 20 ms), release 4 x 10 ms (was 5 x 20 ms): with a 10 % press
// line the debounce no longer has to fight noise (stddev 2-4 counts).
#define TOUCH_PRESS_CONFIRM_POLLS    3
#define TOUCH_RELEASE_CONFIRM_POLLS  4
#define TOUCH_SAMPLE_MS               10     // background sampler period
// 3.7.16: 64 -> 128 (1.28 s). On a touch wake the sampler now starts with
// the rail, before SD/OLED/WiFi/audio init, and setup() drains it between
// those steps; one blocking step must not overflow it.
#define TOUCH_SAMPLE_RING           128     // samples buffered for loop() (1.28 s)

// ── Dynamic touch calibration (FW 3.7.12) ─────────────────────────────────
// A longer electrode wire (new enclosure layout) raises the pad's base
// capacitance and noise, so the fixed 6 % / 8 % ratios above stopped
// fitting: weak presses fell short (under-detect) while noise spikes
// crossed (over-detect). At the end of every sync (touch_sense.cpp
// touchSenseCalibrate()) the untouched pad is sampled, outliers rejected,
// and the thresholds derived from baseline AND noise -- formulas in
// touch_logic.h. The result is stored in NVS ("tlcal") and replaces the
// TOUCH_PRESS/RELEASE_DROP_PCT / TOUCH_MIN_DROP_COUNTS defaults above,
// which stay in force only until the first accepted calibration.
#define TOUCH_CAL_SAMPLES            64     // 10 ms apart = 0.64 s
#define TOUCH_CAL_SETTLE_MS          150UL  // after WiFi off / LED change, before sampling
// 3.7.15: 3 -> 10. The 3.7.12-3.7.14 remote logs of Zvika's unit: real
// presses go 485-800 counts deep on a ~1200 baseline (40-65 %; wake
// presses read 380-924 against a ~1190 sleep baseline), while the
// UNTOUCHED pad repeatedly settled 3.7-7.4 % below the tracked baseline
// (steady, noise 0-4 counts) after syncs. The 3 % line (~35 counts) turned
// every such shift into a "press" that stayed down until the 30 s stuck
// guard (stuck=1 in 4 of the 5 stats windows on 3.7.13) -- and while the
// tracker sat "pressed", taps made no edge and the lamp ignored them. 10 %
// is clear of the worst shift seen and 4x below the shallowest real press.
// A stored calibration from an older firmware is raised to this on load
// (touchCalUpgrade()).
#define TOUCH_CAL_PRESS_PCT          10     // press drop never below 10 % of the baseline
// 3.7.27: the AWAKE press line is no longer TOUCH_CAL_PRESS_PCT. On the
// brass-pin unit (unit A, 11-07, 3.7.26) a single finger on the pin dips the
// awake reading only 55-92 counts (5-9 % of the 1070-1200 untouched level:
// ev=touchx nm_depth 55-92, 13 near misses vs 16 presses in one window),
// while presses that counted went 123-462 deep -- with the other hand
// cupping the light. The untouched pad is quiet (cal noise 1.3-1.5,
// ptp 5) and, since 3.7.26, every firmware state step (OLED 11 %, lamp,
// audio, Wi-Fi) is announced and re-learnt instead of crossing the line.
// So the default awake drop is 4.0 % (43 counts at 1070, 48 at 1200):
// 8x the untouched peak-to-peak, below the shallowest logged single-finger
// dip. Owner setting (touchPressDropPct) still overrides it. Kept at 10 %:
// the calibration's own checks ("touched", far limits, the reference press
// line of the F2 guards) -- those measure state bands, not fingers.
#define TOUCH_AWAKE_DEFAULT_DROP_X10 40
#define TOUCH_CAL_K_NOISE             6     // press drop >= 6 x noise (stddev of touchRead())
#define TOUCH_CAL_K_SLEEP_NOISE      12     // sleep wake drop >= 12 x noise (sleep FSM sees RAW, ~2.6x noisier)
#define TOUCH_CAL_BASE_MIN          150     // plausible untouched range; outside = reject
#define TOUCH_CAL_BASE_MAX         4000
#define TOUCH_CAL_MAX_OUTLIER_PCT    20     // more outliers = unstable, reject
#define TOUCH_CAL_MAX_NOISE_PCT       4     // noise above 4 % of baseline = too noisy, reject
#define TOUCH_CAL_MAX_PRESS_PCT      25     // a derived press drop above 25 % = reject
#define TOUCH_CAL_MAX_DRIFT_PCT       2     // first vs second half median = finger moving / settling
#define TOUCH_CAL_MAX_COUNTS        400     // ceiling for the noise-derived counts
// A calibration that is steady but reads "touched" (below the press
// threshold of the current untouched level) this many syncs IN A ROW is
// accepted anyway: the untouched level itself moved (e.g. wiring change).
#define TOUCH_CAL_SHIFT_AFTER         3
// 3.7.18: the background sync -- and with it the post-sync calibration --
// is daily now (was hourly). goToSleep() re-calibrates (rail still on, WiFi
// off, ~0.8 s) when the last calibration attempt is older than this, so a
// device in use keeps thresholds no older than a few hours (temperature,
// humidity, handling) without waking for it.
#define TOUCH_CAL_MAX_AGE_S       (6UL * 3600UL)

// Hold-to-sync gesture (matches old ESP32-S3 TaleLight / TalkieClockie):
// holding the touch for this long forces a poll+sync. This
// REPLACES this file's original 1s-long-press-forces-poll behaviour --
// see main.cpp's handleTouch() for the ported gesture state machine.
// There is no hold-progress visual: the lamp keeps the level the press
// cycled to for the whole hold, then (at exactly TOUCH_SYNC_HOLD_MS)
// fades out and the strip fades in to blue (runHoldSync()). The early
// 0.5 s-to-hold LED fill was removed in FW 3.2.0 (606008e).
// 3.7.13: 10 s (Zvika's requirement: a manual sync needs 10 s of CONTINUOUS
// touch, also right after a touch wake). The timer is TouchHoldTimer
// (touch_logic.h): it starts at a press edge seen while awake (or at the
// confirmed wake press) and restarts on any confirmed release.
// 3.7.23: 5 s (Zvika 2026-11-02: halve it). Every other rule is unchanged:
// continuous from the press edge (or the wake press), release resets,
// drift without a sharp edge never starts it, exactly one sync per hold.
#define TOUCH_SYNC_HOLD_MS 5000UL
// Two handleTouch() samples further apart than this while a hold is being
// timed can hide a release + re-press, so the hold restarts from the next
// sample. 3.7.16: only when samples were actually lost (sampler stopped or
// its ring overflowed); with the background sampler running every sample is
// seen however long loop()/setup() blocked. Doesn't apply to the setup() gap
// after a touch wake (the hold is measured from the wake press).
#define TOUCH_SYNC_HOLD_MAX_GAP_MS 600UL
// 3.7.16: the 3.7.14 deep-press gate (15 % below the baseline, left after
// 100 ms above that line) is gone -- it rejected real holds. Zvika's presses
// in the 3.7.14 stats windows were 149-165 counts deep on average with a
// max of 238 (12-20 % of ~1220); a finger resting for 10 s eases and
// crosses 15 % back and forth, and every crossing restarted the 10 s. The
// phantom it guarded against (an untouched pad 3.7-7.4 % low after a sync)
// can't make a press since 3.7.15's 10 % press line. A hold now counts a
// press that (1) began with a SHARP edge -- the reading fell at least half
// a press drop within the TouchTracker pre-press window (~160 ms) before
// the press was accepted, which a drift never does -- or is the confirmed
// wake press, and (2) stays pressed against the baseline frozen at that
// edge (TouchTracker::pressSharp(), touch_logic.h).

// ── SD card (SPI via SD.h, NOT SD_MMC.h) ──────────────────────────────────
// Classic ESP32 Lolin D32 has no SDIO/SD_MMC peripheral wiring on this
// board -- SD_MMC.begin()/.open() calls from the old ESP32-S3 firmware
// are replaced entirely with SD.begin(SD_CS_PIN) + SPI.begin(...), the
// exact working pattern already proven on this pin set by StoryBox's
// sd_util.cpp (see that file for the reference SPI.begin/SD.begin
// sequencing this was ported from).
#define SD_MOSI_PIN          22   // SD_MOSI net -- CMD
#define SD_CS_PIN            23   // SD_CS net -- DAT3/CD
#define SD_MISO_PIN          36   // SD_MISO net -- DAT0 (input-only GPIO is fine for MISO)
#define SD_CLK_PIN           25   // SD_CLK net -- CLK

// Battery -- Lolin D32 onboard 1:2 divider, identical circuit/pins to
// StoryBox/TalkieClockie on this same module.
#define BATTERY_ADC_PIN         35   // ADC1_CH7, input-only; onboard divider (4.2V -> 2.1V)
#define BATTERY_ADC_CHANNEL     7
#define BATTERY_DIVIDER_RATIO   2    // pin reads VBAT/2 -- matches TalkieClockie's identical divider circuit
#define BATTERY_LOW_MV          3300 // resting VBAT below this -> quick red flash(es), then sleep
#define BATTERY_CRITICAL_MV     3000 // resting VBAT below this -> skip the flash entirely, sleep immediately
#define BATTERY_ADC_SAMPLES     16   // averaged ADC reads to smooth noise
#define BATTERY_LOW_FLASH_MS    25   // red low-battery flash duration

// ── Audio (no I2C codec, no GPIO expander -- amp is powered directly via
//    PERIPHERAL_POWER_PIN like StoryBox/TalkieClockie) ──────────────────────
// AUDIO_SW_PIN=-1: no dedicated amp-enable pin. Matches TalkieClockie's/
// StoryBox's convention exactly -- the amp is simply powered whenever
// PERIPHERAL_POWER_PIN's VCC_SW rail is HIGH, no separate enable line. This
// REPLACES the old ES8311 codec + TCA9555 GPIO-expander-driven amp-enable
// entirely -- there is no I2C codec on this hardware at all; audio goes
// straight from the ESP32's I2S peripheral to a PAM8403-class amp + PCM5102-
// style I2S DAC, exactly like StoryBox/TalkieClockie's audio hardware.
#define AUDIO_SW_PIN         -1
#define AUDIO_SAMPLE_RATE    44100
// Gain at 100% volume, applied to the task-based Helix playback path via
// AudioTaskConfig::maxGainTask (common_audio_util v2.2.1+ -- see that
// library's header comment for why the task path needed its own separate
// headroom knob from AudioConfig::maxGain). Set to EXACTLY match
// TalkieClockie's own AUDIO_MAX_GAIN on the shared hardware/speaker combo:
// 100% UI volume at unity/unattenuated gain measured far louder than
// expected there too, and this project uses the same amp+speaker circuit
// (PAM8403-class amp, no dedicated amp-enable pin -- see AUDIO_SW_PIN).
#define AUDIO_MAX_GAIN       0.1066f  // 3.7.17: 80 % of the old 0.1333 (TalkieClockie's value) -- 100 % UI volume was still too loud; UI scale stays 0-100 %
// 3.7.55: AUDIO_MAX_GAIN is the ceiling for a 20 dB amp (boards up to v4.3).
// The per-device "Amplifier gain: 13 dB" setting (AudioApp 4.4, amp_gain.h)
// multiplies it by 65/28 = 2.321 (+7.32 dB): 0.2474 = -12.1 dBFS peak at 100 %
// volume. The PCM scale must stay an attenuation (<= 1.0 = digital full
// scale) for the boosted ceiling too, or 100 % volume would clip digitally
// (amp_gain.cpp also clamps at run time).
static_assert(AUDIO_MAX_GAIN * (65.0f / 28.0f) <= 1.0f,
              "AUDIO_MAX_GAIN x 2.321 (13 dB amp) must stay <= digital full scale");
#define AUDIO_FADE_FRAMES    4096   // fade-in length after start/seek (~85ms @48kHz) -- see AudioTaskConfig.fadeFrames
#define JOG_SECONDS          3      // seek per encoder click while playing, touch-held
#define VOLUME_STEP_PCT      1      // volume change per encoder click (= one detent, ENC_COUNTS_PER_DETENT) while playing; 3.7.17: was 5
#define BRIGHTNESS_STEP_PCT  5      // TOUCH_LIVE_MODE only: lamp brightness change per encoder click

// I2S DMA ring. Originally copy-pasted at 16 buffers to match TalkieClockie/
// old TaleLight's generous margin against SD-read stalls -- but those boards
// have PSRAM, so a large one-shot internal-heap allocation here costs them
// nothing. This board (classic ESP32, no PSRAM) has NO separate pool: the
// I2S DMA buffers, the Helix decoder, sync's WiFi/TLS/JSON/download churn,
// AND the audio task's own 16KB stack all compete for the same internal
// heap -- confirmed via real-device heap_caps_get_largest_free_block
// logging to be the direct cause of intermittent "[audio_task] task create
// failed" playback failures after a sync downloaded new tracks (see the
// investigation referenced in audio_util.cpp's setupAudio() comment).
// Halved 16->8: still well above the 2-3 buffers needed to ride out a
// normal SD-read stall at this bitrate/sample rate, and directly halves
// the one-shot DMA allocation (dma_buf_count * dma_buf_len * 2 bytes/frame
// * 2 channels), buying back real contiguous heap margin at the exact
// moment audioTaskWarmup()/_taskEnsureAudio() needs it.
#define I2S_DMA_BUF_COUNT    8
#define I2S_DMA_BUF_LEN      1024

// ── SD card layout ───────────────────────────────────────────────────────────
#define SD_MSG_DIR          "/messages"
// FW 3.7.20: the catalog lives on the card in /messages/cat/ (rec.bin /
// idx.bin / ord.bin, see catalog_store.h) with O(1) RAM -- no fixed tale
// limit any more (MAX_TRACKS 64 and the 16 KB CATALOG_JSON_CAPACITY document
// are gone). CAT_MAX_TALES (catalog_store.h, 5000) is only a safety ceiling,
// logged (ev=cat ceiling=1) if ever reached. catalog.json is still written,
// as a mirror of the first 64 tales in 3.7.19's exact format, so a rollback
// to 3.7.19 keeps working (see catalog_store.h catWriteMirror()).
#define CATALOG_PATH        "/messages/catalog.json"
#define CATALOG_BACKUP_PATH        "/messages/cat/catalog-pre-3.7.20.json"   // first migration, kept
#define CATALOG_REIMPORT_COPY_PATH "/messages/cat/catalog-reimported.json"   // last post-rollback import
#define SD_MOUNT_POINT      "/sd"
// Simultaneously open files: catalog rec/idx/ord (whole wake) + pending list
// + sort temp files / a download's .part / the playing file. Each slot costs
// one FatFs FIL (~0.6 KB) at mount.
#define SD_MAX_OPEN_FILES   8
// 3.7.39: SD fail-fast (sd_guard.h). A failed mount is retried once, only if
// it failed within SD_MOUNT_RETRY_IF_UNDER_MS (no card: ~0.3-1.5 s; a card
// that answers and then times out takes longer -- retrying just doubles it).
// After the mount: SD_GUARD_MAX_FAILS consecutive failed disk ops (= one
// retry) or SD_FAIL_BUDGET_MS spent in failed ops -> SD off for this wake.
#define SD_MOUNT_RETRY_IF_UNDER_MS 2000UL
#define SD_MOUNT_RETRY_GAP_MS      50
#define SD_GUARD_MAX_FAILS         2
#define SD_FAIL_BUDGET_MS          1500UL
// "SD card problem" screen on an interactive wake when the card failed
// (any knob / touch input skips it); the activation screen shows a one-line
// hint instead (it stays up, see boot_seq.h).
#define SD_HINT_SCREEN_MS          2500UL
// 3.7.24: the owner settings the light keeps on its card (touch sensitivity;
// see sd_util.h sdDeviceConfigRead/Write).
#define DEVICE_CONFIG_DIR       "/config"
#define DEVICE_CONFIG_PATH      "/config/device.json"
#define DEVICE_CONFIG_MAX_BYTES 192
// Free-space check before each download: Content-Length (or DL_ASSUMED_BYTES
// when the server sends none) plus this margin must fit, else skip + log.
#define SD_FREE_MARGIN_BYTES (4ULL * 1024 * 1024)
#define DL_ASSUMED_BYTES     (16 * 1024 * 1024)
// deviceState body stall timeout while it is parsed from the stream (3.7.20).
#define DS_STREAM_IDLE_MS   15000
// Longest fileUrl a pending download can carry (signed URLs are ~1 KB).
#define DL_URL_MAX          1536
#define DL_CHUNK_BYTES      (32 * 1024)
// 3.7.59: the chunk buffer is taken only once the TLS session is
// up (sd_util.cpp TrackDlHooks::takeBuffer()); with the session's two ~16.7 KB
// record buffers allocated, 32 KB usually doesn't fit and this one is used.
#define DL_CHUNK_MIN_BYTES  4096
#define DL_IDLE_TIMEOUT_MS  15000
// 3.7.53: the audio bucket is private; fileUrl is a V4 signed
// URL (60 min) from the light's signed deviceState. One downloadTrack() call
// resumes a stalled / dropped transfer with a Range request up to
// DL_MAX_RESUMES times, and fetches a fresh signed URL (GET /trackUrl) on a
// 400/401/403 up to DL_MAX_URL_REFRESH times. A small trackUrl answer
// ({"url":"...","expiresAt":N}) is parsed into TRACK_URL_JSON_BYTES.
#define DL_MAX_RESUMES      4
#define DL_MAX_URL_REFRESH  2
#define TRACK_URL_JSON_BYTES 2048
// 3.7.23: download LED scans (purple = tale, orange = firmware) are driven by
// bytes received, not by the integer percent: the scan advances one pixel
// each time at least DL_LED_STEP_BYTES more have arrived AND at least
// DL_LED_MIN_INTERVAL_MS passed since the previous step (coalescing on a
// fast link, so the strip refreshes at most 20x/s whatever the speed).
// 4 KB is ~0.1 % of a 4 MB tale and ~0.25 % of a 1.6 MB firmware image, so
// every visible step is a sub-percent increment. The OLED percent still
// redraws only when the integer percent changes.
#define DL_LED_STEP_BYTES       4096
#define DL_LED_MIN_INTERVAL_MS  50
// Real-world case that motivated this: a 20+ minute m4a story landed at
// 44MB when the server encoded it CBR mono at 256kbps (see AUDIO_BITRATE_KBPS
// in firebase/functions/index.js) -- rejected outright by the OLD 32MB cap
// below, with zero user-visible feedback beyond a silent "[dl] refusing
// N bytes" in the serial log (the message just never plays; see
// downloadTrack()'s own comment on why a partial/oversized download is
// refused rather than truncated). The server-side fix (AUDIO_BITRATE_KBPS
// 256->192, matching neither sibling product's 64k exactly but a
// deliberate middle ground for TaleLight-nextgen's music-box use case)
// only gets that same 20-minute story down to ~31.6MB -- comfortably
// UNDER 32MB, but with almost no margin for a slightly longer story to
// immediately hit this ceiling again. Doubled to 64MB: ~46 minutes of
// headroom at 192kbps, well past any story length actually seen in the
// field, while still bounding a single track's SD footprint sanely
// (the card, not a tale count, is the limit since 3.7.20 -- see
// SD_FREE_MARGIN_BYTES).
#define DL_MAX_BYTES        (64 * 1024 * 1024)

// ── Server-driven device config ─────────────────────────────────────────────
#define DEFAULT_BRIGHTNESS_PCT 40
#define DEFAULT_VOLUME_PCT     50

// ── Lamp (short touch cycles: off -> level 1 -> 2 -> 3 -> off) ─────────────
// LAMP_COLOR is the FULL-brightness colour; the 3 levels below are its own
// perceptually-even brightness scale (see lampColor()) -- NOT linear PWM
// steps. Ported from the original (non-nextgen) TaleLight's own fix for
// this exact symptom (that project's constants.h has the full CIE 1931
// derivation comment) -- equal PWM steps do NOT look like equal perceived
// brightness steps (human brightness perception is roughly logarithmic):
// the old linear scale (85/170/255, i.e. 33%/67%/100% PWM duty cycle) put
// a big visible jump between off and level 1 (the eye is very sensitive
// at the low end) while levels 2 and 3 looked almost identical (the eye
// is much less sensitive at the high end). This fix reached the original
// TaleLight but was never ported to this project during the nextgen
// migration -- ported now, verbatim.
//
// LAMP_LEVEL_PWM_1/2/3 were derived from the standard CIE 1931 lightness
// formula, solving PWM for 3 evenly-spaced perceptual lightness targets
// (L* = 33.33, 66.67, 100 out of a 0-100 scale):
//   Y = ((L* + 16) / 116)^3          for L* > 8
//   Y = L* / 903.3                   for L* <= 8
//   pwm = Y * 255
// giving 20, 92, 255 -- a real, computed gamma correction, not a guess.
#define LAMP_LEVELS      3
// 3.7.29: closer to white. The strip is a 3-channel WS2812B (GRB, no white
// LED: led_util.h NeoGrbFeature), so white needs some blue. Up to 3.7.28 the
// lamp was 0xFFFF00 (R+G only): on the WS2812B's own primaries (datasheet:
// R 620-625 nm 390-420 mcd, G 522-525 nm 660-720 mcd, B 465-467 nm
// 180-200 mcd) that sits ABOVE the white (Planckian) line, Duv +0.03 --
// greenish yellow, which is why it looked very yellow. PWM on this strip is
// linear and blue adds a lot of "white" per count (its Z), so a warm white
// needs only ~11 % blue and less green: scripts/lamp_color.py, docs/firmware.md
// "Lamp colour" (not the display/sRGB "warm white" values like 0xFFB46B, which on
// this linear strip land well below the white line: pinkish).
//   levels 2-3: 0xFFC81C = 255,200,28 -> ~3050 K on datasheet primaries,
//               ~2700 K with less saturated real LEDs; Duv -0.003
// 3.7.30: ALL three levels use this one colour (Zvika 11-07: level 1 was
// still too yellow). 3.7.29's separate level-1 colour 0xFFA008 x 52/255 =
// 52,32,1 (~2250 K) reached the strip at the default 40 % brightness as
// 20,12,0: no blue at all. Level 1 is now 0xFFC81C x 45/255 ROUNDED =
// 45,35,5 (truncating would give blue 4: yellower). At 40 % brightness that
// is 18,14,2 = exactly half of level 2's 36,28,4, so the same chromaticity
// (~3050 K, Duv -0.004); see lamp_color.h and test/test_lamp_color.
// Current: R+G+B at level 3 = 483 vs 510 for 0xFFFF00 (-5 %), so the strip
// never draws more than before. Status colours (COLOR_*) unchanged.
#define LAMP_COLOR       0xFFC81C     // all lamp levels (and TOUCH_LIVE_MODE); 3.7.12-3.7.28: 0xFFFF00
// 3.7.13: level 1 doubled 20 -> 40 on Zvika's request (20 was too dim on the
// real strip/diffuser); levels 2/3 unchanged, so the scale is no longer the
// exact CIE thirds above.
// 3.7.29: 40 -> 52 so level 1's warmer colour (less green, which carries
// most of the light) gives the same luminance as 3.7.28's level 1 (99 %).
// Levels 2-3 give 88 % of 3.7.28's: at R+G+B <= 510 (the current cap) a
// whiter mix has fewer lumens -- blue is light-poor.
// 3.7.30: 52 -> 45 with the level-2/3 colour: more green, so 45 gives the
// same luminance as 3.7.29's level 1 (100 % at full brightness, 106 % at the
// default 40 %: 18,14,2 vs 20,12,0) and the same R+G+B (85).
#define LAMP_LEVEL_PWM_1 45
#define LAMP_LEVEL_PWM_2 92
#define LAMP_LEVEL_PWM_3 255

// ── LED ──────────────────────────────────────────────────────────────────────
// The PHYSICAL number of pixels on the strip: NeoPixelBus is sized with it
// (led_util.cpp), every effect spreads over 0..LED_COUNT-1 and the
// silent-sync blink uses the middle pixel (SILENT_BLINK_PIXEL). The public
// build is 13 WS2812B cut from a 60 LEDs/m strip on the LED band, so the
// centre pixel is index 6. If your strip has a different number of LEDs,
// set it here: every positional pattern (centre pixel, download scans,
// percent position, rainbow hue spacing) derives from it through
// led_layout.h (3.7.58, test/test_led_layout).
#define LED_COUNT        13
#define MAX_BRIGHTNESS   150
#define LED_PULSE_STEP_MS   12
#define LED_PULSE_SPEED      3
// 3.7.37 new-tales purple (LED_MODE_PULSE_GAP, pulse_timing.h): each fade
// twice as slow as LED_MODE_PULSE's (whose period LED_PULSE_STEP_MS *
// (255 / LED_PULSE_SPEED) = 1020 ms is 510 ms in + 510 ms out), then fully
// dark for 3 s: 1020 in + 1020 out + 3000 dark = 5040 ms per cycle.
// Provisioning blue keeps the 1020 ms LED_MODE_PULSE.
#define LED_NEWMSG_RAMP_MS  (LED_PULSE_STEP_MS * (255 / LED_PULSE_SPEED))   // 1020 ms per fade
#define LED_NEWMSG_DARK_MS  3000
#define LED_RAINBOW_STEP_MS 25
#define LED_BLINK_MS       150
#define COLOR_PROVISION  0x0000FF
#define COLOR_CONNECTED  0x00FF00
#define COLOR_ERASED     0xFF0000
#define COLOR_SD_ERROR   0xFF0000
#define SD_ERROR_PULSES  2
#define COLOR_NEW_MSGS   0x8000FF
#define COLOR_CHECKING   0xFF00FF
#define COLOR_OTA        0xFF1493
// Sync LED patterns (matching TalkieClockie/old TaleLight)
#define COLOR_SYNC_BLUE    0x0000FF   // WiFi connecting (fade in)
#define COLOR_SYNC_GREEN   0x00FF00   // WiFi connected (crossfade from blue)
#define COLOR_SYNC_PURPLE  0x8000FF   // content download (scan)
#define COLOR_SYNC_ORANGE  0xFF8000   // firmware update (4-pixel scan)
// TOUCH_COLLECT_MODE only: solid-white cue lit for the exact 3s collection
// window (see collectAndUploadTouchDiag()) so a battery-only tester -- no
// USB/serial to watch -- knows precisely when to touch the pad for a
// labeled "touched" sample. White chosen for maximum contrast against
// every other color this strip ever shows (blue/green/purple/orange sync
// cues, warm lamp tones) so it can't be mistaken for anything else.
#define COLOR_TOUCH_COLLECT_CUE 0xFFFFFF
// ── 3.7.62: charging / charged indication (charge_state.h) ─────────────────
// soundapp v4.5+ only: GPIO15 = USB-present sense (R27 100k / R28 150k from
// the D32's /5V + C17 100 nF; ~3.0 V with USB, 0 V without). Read only while
// the per-device admin setting chargeSense is on AND touchInput is digital
// (on v3-v4.4 boards GPIO15 is the native touch pad TOUCH_PIN).
#define CHARGE_SENSE_PIN        15
#define CHG_VBAT_SAMPLE_MS      2000UL   // VBAT (GPIO35) sample period while charge sense is on
#define CHG_USB_SETTLE_MS       30UL     // boot / sleep-entry read: GPIO15 sampled this long, any HIGH = present
#define CHG_FALSE_WAKE_MAX      3        // USB wakes in a row that found no USB: stop arming the USB wake
#define CHG_USB_SLEEP_TIMER_S   60       // a sleep entered WITH USB present (edge paths): timer capped so it re-checks
// Lamp off, idle: CHARGING = amber breathing (floor .. peak of COLOR_CHARGING),
// CHARGED = dim green, constant. Both are scaled by the brightness % like
// every status colour. On this linear WS2812B strip green carries ~1.7x the
// light of red per count, so amber is R:G ~ 3.5:1 (0xFF4800 shape).
#define COLOR_CHARGING          0x401200 // amber at its peak (R 64, G 18): about lamp level 1
#define CHG_AMBER_FLOOR_X1000   100      // the breathing's floor: 10 % of the peak
#define COLOR_CHARGED           0x001A00 // dim green (G 26)
#define LED_CHARGE_BREATHE_MS   3500     // sine period (amber and the lamp's charging pulse)

#define LED_PULSE3_STEP     4
#define LED_PULSE3_STEP_MS  8
#define LED_FADE_MS       250

// 3.7.41: strip frame limit (exmachina-common-led-util v2.2.0 setFrameLimit):
// at most one frame per LED_MIN_FRAME_MS (30 fps) and never a frame identical
// to the one last sent (a steady lamp sends nothing). Up to 3.7.40 every
// ledTick() sent a frame: loop() and the Wi-Fi portal wait loop call it with
// no delay, so the strip got back-to-back frames (~1-2 kHz, the I2S1 DMA time
// of one 16-pixel frame), lamp on or off. Effects are time-based, so speeds
// are unchanged; only the sampling rate drops.
#define LED_MIN_FRAME_MS   33
// 3.7.41: ev=ledtx -- frames sent per second, one value per minute while
// awake, LEDTX_REC_MINUTES minutes per record (plus a partial one at sleep).
#define LEDTX_MINUTE_MS    60000UL

// ── Input timing ───────────────────────────────────────────────────────────
#define DEBOUNCE_MS          25UL
#define LONG_PRESS_MS      1000UL
#define BACK_ERASE_HOLD_MS 5000UL

// ── Arduino loop task stack ──────────────────────────────────────────────────
#define LOOP_TASK_STACK_BYTES (20 * 1024)

// ── Power management ─────────────────────────────────────────────────────────
// OLED_TIMEOUT_MS/SLEEP_IDLE_MS are now compile-time DEFAULTS only -- the
// runtime value (cfgOledTimeoutSec/cfgSleepTimeoutSec in main.cpp) is
// server-configurable, same relationship DEFAULT_BRIGHTNESS_PCT/
// DEFAULT_VOLUME_PCT already have to their own runtime variables. The
// MIN/MAX/STEP bounds below mirror the server's own clampStep() range
// exactly (firebase/functions/index.js) -- keep the two in sync if either
// ever changes; nothing enforces that automatically across the repo split.
#define OLED_TIMEOUT_MS   30000UL     // OLED off after no input (unless playing) -- DEFAULT only
#define OLED_TIMEOUT_MIN_SEC  30      // 30 seconds
#define OLED_TIMEOUT_MAX_SEC  1800    // 30 minutes
#define OLED_TIMEOUT_STEP_SEC 30
// SLEEP_IDLE_MS's default changed from 60000 (60 SECONDS -- the old fixed
// behavior) to 3600000 (60 MINUTES) to match this field's new server-
// configurable default of 60 minutes; a device that's never received a
// config update from the server (e.g. never synced) now idles for the
// same 60-MINUTE default the web UI shows, not the old 60-second value.
#define SLEEP_IDLE_MS    3600000UL    // deep sleep (master power rail off) after idle -- DEFAULT only
#define SLEEP_TIMEOUT_MIN_SEC  600    // 10 minutes
#define SLEEP_TIMEOUT_MAX_SEC  3600   // 60 minutes
#define SLEEP_TIMEOUT_STEP_SEC 60

// ── Background sync: once a day at 02:00 local (FW 3.7.18) ──────────────────
// Up to 3.7.17 a WAKE_POLL_US (3600 s) timer woke the device every hour for a
// ~20 s background poll. Now the timer is armed before every deep sleep for
// the next DAILY_SYNC_HOUR:DAILY_SYNC_MINUTE local time (TZ_INFO), computed
// by daily_schedule.cpp (DST-aware, unit-tested). Other wake sources (touch,
// knob) are unchanged; hold-to-sync (5 s since 3.7.23) and a cold boot still sync at once.
// The background sync never checks for firmware (unchanged).
#define DAILY_SYNC_HOUR              2
#define DAILY_SYNC_MINUTE            0
// A target closer than this when going to sleep is skipped for the next
// day's: a manual sync at 01:55, or the 02:00 wake itself if it fires a few
// minutes early, already covers tonight. A timer wake inside this window
// before the target syncs right away.
#define DAILY_SYNC_MIN_LEAD_S        (10UL * 60UL)
// No valid clock (never synced since power-up: the RTC starts at 0 and SNTP
// only runs inside a sync's WiFi window): sleep this long and sync, until a
// sync gets the time; then the 02:00 schedule takes over.
#define DAILY_SYNC_NO_CLOCK_S        (6UL * 3600UL)
// Timer wake more than DAILY_SYNC_MIN_LEAD_S but at most this long before the
// target = an EARLY wake (the RC drift guard below): re-arm for the rest
// straight from setup(), no rail/WiFi/sync. Also: no catch-up sync is
// scheduled when the next target is this close anyway.
#define DAILY_SYNC_RECHECK_WINDOW_S  (3UL * 3600UL)
// Missed-night catch-up: going to sleep after the most recent 02:00 without a
// sync attempt since (awake across 02:00, e.g. a lit lamp or playback): wake
// after this long and sync. Fires at most once per missed night.
#define DAILY_SYNC_CATCH_UP_S        60UL
// RC drift guard -- applies ONLY when RTC_SLOW_CLK is the internal RC (the
// 32 kHz crystal didn't start, see rtc_clock.h). The RC runs ~2 % fast in the
// 3.7.16 logs (hourly wakes 59 min apart), i.e. up to ~30-60 min over a day,
// either way with temperature. A sleep longer than DAILY_SYNC_RC_MIN_SLEEP_S
// is armed 1/DAILY_SYNC_RC_EARLY_DIV early (24 h -> 90 min early), so even a
// slow RC wakes before 02:00; that early wake (DAILY_SYNC_RECHECK_WINDOW_S)
// reads the RTC and sleeps the remaining <= ~1.5 h (RC error there: a few
// minutes). Costs one extra ~0.5 s WiFi-less wake per night, only on RC.
#define DAILY_SYNC_RC_MIN_SLEEP_S    (2UL * 3600UL)
#define DAILY_SYNC_RC_EARLY_DIV      16

// ── Hourly SILENT content sync (FW 3.7.31) ─────────────────────────────────
// Between the daily 02:00 full syncs the light wakes once an hour for a
// silent sync: manifest (deviceState) + tale downloads + device config, NO
// firmware check; no OLED, no lamp/strip, no sound; rail + SD + Wi-Fi only;
// then straight back to deep sleep (main.cpp runSilentSync()). Next wake =
// min(next hourly slot, next 02:00): daily_schedule.h planSyncSleep(). The
// 02:00 slot itself stays the full background sync (unchanged), and so do
// hold-to-sync and cold boot. Slots are the UTC hour grid = local hh:00 in
// Israel all year.
#define HOURLY_SYNC_ENABLED          1
#define HOURLY_SYNC_PERIOD_S         3600UL
#define HOURLY_SYNC_OFFSET_S         0UL           // slot = hh:00
// A slot closer than this at sleep time is skipped for the next one.
#define HOURLY_SYNC_MIN_LEAD_S       60UL
// A slot less than this after the end of ANY sync attempt (hold, cold boot,
// 02:00, catch-up or hourly) is skipped, and no silent slot is planned this
// close before the 02:00 full sync.
#define HOURLY_SYNC_SPACING_S        (50UL * 60UL)
// Hourly syncs pause while the resting cell (read at the start of a wake,
// before the rail) is below this; the 02:00 full sync, hold-to-sync and cold
// boot still run down to BATTERY_LOW_MV (3.3 V). 3.5 V resting is roughly
// the last 10-15 % of a Li-ion cell. They resume on the first wake that reads
// at or above it (the plan is made at every sleep).
#define HOURLY_SYNC_MIN_MV           3500
// The sync-in-progress blink for input during a silent sync: ONE pixel in the
// middle of the strip (13 pixels: index 6, the exact centre; an even count
// takes the first pixel past the midpoint), green (COLOR_SYNC_GREEN) at the owner's
// brightness, 1 Hz 500 ms on / 500 ms off (silent_sync.h). Runs from its own
// task on core 1 (Wi-Fi and lwIP run on core 0) at a priority above the loop
// task, which does the sync's TLS/HTTP/SD work on core 1, so a frame is never
// late behind it.
#define SILENT_BLINK_PIXEL           ledCentreIndex(LED_COUNT)   // led_layout.h
#define SILENT_TASK_CORE             1
#define SILENT_BLINK_TASK_PRIO       5             // loop task = 1, Wi-Fi 23 / lwIP 18 / esp_timer 22 on core 0
#define SILENT_MONITOR_TASK_PRIO     4
#define SILENT_BLINK_TASK_STACK      2560
#define SILENT_MONITOR_TASK_STACK    6144          // touch logging (Serial.printf) runs in it
// 3.7.32: input during a BACKGROUND sync (hourly silent, or the 02:00 full
// sync's content phase) ABORTS it at the next safe point (sync_abort.h); the
// blink only covers the time the abort takes. It starts after this grace, so
// an abort that is over within it shows no blink at all (the wake action is
// then the first thing the user sees).
#define SILENT_ABORT_BLINK_GRACE_MS  120
// 3.7.33 (docs/touch.md §18): touch during a background sync. 11-10 on
// 3.7.31 three of the ten logged hourly syncs took a phantom "press" (awake tracker,
// 4 % line: lowest readings 511-840 vs base ~1021, nobody touching) as the
// interaction and stepped the lamp on. Now:
//  - SilentTouchGate (silent_sync.h) qualifies a press only at/below the
//    CALIBRATED press line (the 10 % sleep/wake-confirm criterion) for
//    SSYNC_TOUCH_MIN_MS in a row, sharp edge after arming, no state change
//    (rail, Wi-Fi link/IP, sync phase, SD burst, LED) within
//    SSYNC_TOUCH_STEP_GUARD_MS before its edge or during it, at most
//    SSYNC_TOUCH_MAX_CROSSINGS returns over the line before it qualifies;
//  - a qualified touch aborts the sync (3.7.32) and starts the blink, but
//    the lamp steps only if a touch qualifies again in the QUIET state after
//    the sync (Wi-Fi off) within SSYNC_TOUCH_CONFIRM_MS -- the press still
//    held, or a new one. No confirmation = phantom: no lamp, back to sleep.
#define SSYNC_TOUCH_MIN_MS           80
#define SSYNC_TOUCH_STEP_GUARD_MS    250
#define SSYNC_TOUCH_MAX_CROSSINGS    2
#define SSYNC_TOUCH_CONFIRM_MS       3000
#define SSYNC_QUIET_SETTLE_MS        150   // after Wi-Fi off, before the confirmation window counts steps

// ── Network ──────────────────────────────────────────────────────────────────
#define API_BASE         TL_API_BASE
#define TOUCH_COLLECT_URL API_BASE "/touchCollect"   // TOUCH_COLLECT_MODE only -- see constants.h's block above
#define WEB_APP_URL      TL_WEB_APP_URL
#define WEB_APP_SHORT    TL_WEB_APP_URL "/d/"
#define QR_VERSION       3
// FW 3.7.21: Option A device auth (device_auth.h). The clock is set from the
// server's X-TL-Time when it is unset or more than this far off (the server
// accepts signatures within +-300 s).
#define DEVICE_AUTH_MAX_SKEW_S   30
// An activation code is shown for 25 min after it arrived when the server
// sent no X-TL-Code-Left (it always does since 3.7.39; 3.7.46: its codes
// live 24 h and the header says how long is left).
#define DEVICE_AUTH_CODE_SHOW_S  (25UL * 60UL)
// 3.7.39: the code is shown only while the server keeps it valid for at least
// this long: the 2-min activation screen (boot_seq.h ACTIVATION_SCREEN_MIN_MS)
// + 60 s to type it. 3.7.46: the server (functions/device_auth.js) gives a
// request that finds its code with < 10 min left a FRESH 24 h code (no more
// 5-min extension), and the light polls every 5 s while it shows a code.
#define DEVICE_AUTH_CODE_MARGIN_S (120UL + 60UL)
// 3.7.46 (activation_flow.h): the unactivated light's poll endpoint (signed,
// never refused; X-TL-Auth ok once the owner typed the code).
#define ACT_POLL_PATH        "/activationState?deviceId="
// 3.7.48: the worker task is gone (its requests never reached the server);
// the join + polls run in the loop task (activation_flow.h). One poll's
// connect / TLS handshake / response wait each give up after this long.
#define ACT_HTTP_TIMEOUT_MS  8000
// 3.7.48: while a session join / poll blocks loop(), an esp_timer samples
// the knob BUTTON this often (updateEncoderButtons()), so a click made during
// it still arrives. Turns live in the encoder ISR, touch in the sampler.
#define ACT_INPUT_PUMP_US    10000
// The activation screen after an interactive sync stays up until the knob is
// used or the normal OLED timeout turns the screen off.
// 3.7.47: "%s" + THREE byte conversions = the LAST 3 MAC bytes, uppercase
// (connect-util v1.5.0): TaleLightAP-A1B2C3, 18 chars, one OLED line. 24 bits
// is plenty to tell lights near each other apart. The SSID no longer spells
// out the full MAC (the deviceId's input), though the missing half is an
// Espressif OUI, so it only obscures it (the deviceId is public anyway).
#define WIFI_AP_TEMPLATE "%sAP-%02X%02X%02X"
#define WIFI_AP_PASS     "12345678"

#define WIFI_PORTAL_TIMEOUT_S 300
#define WIFI_S1_TIMEOUT_MS   4000
#define WIFI_S2_TIMEOUT_MS   6000
#define WIFI_S3_TIMEOUT_MS   6000
#define WIFI_SCAN_FIRST      true

// Cached DHCP lease ("DHCP skip", connect-util v1.3.0). 3.7.8 and older
// re-applied the last lease forever without ever running DHCP again; on a
// guest/enterprise WLAN (short leases, DHCP snooping / ARP inspection) that
// gives association but no IP traffic, so every request fails with
// HTTPClient -1. Now: at most WIFI_LEASE_MAX_REUSES reuses (~12 h of the old
// hourly timer wakes; with the daily sync since 3.7.18 the 12 h age limit
// below decides), and each cached-lease connect is probed (gateway ARP, then
// DNS + TCP connect to API_HOST:443) and redone with DHCP if it fails.
#define WIFI_LEASE_MAX_REUSES   12
#define WIFI_LEASE_MAX_AGE_S    (12UL * 3600UL)   // only applies once the RTC has a real date
#define WIFI_LEASE_PROBE_MS     2500
#define API_HOST         TL_SITE_HOST              // host part of API_BASE (lease probe)

// ── OLED browser UI ──────────────────────────────────────────────────────────
#define OLED_ADDR         0x3C
#define OLED_WIDTH        128
#define OLED_HEIGHT        64
#define OLED_RESET_PIN    -1
#define OLED_ROW_CAP_PX      10
#define OLED_ROW_PAD_PX       4
#define OLED_SMALL_FONT_H_PX  8
#define SCROLL_LINGER_MS  1000UL
#define SCROLL_STEP_MS      40UL
#define SCROLL_STEP_PX       2
// (3.7.37: the playback screen's per-pattern step / run times live in life_sim.cpp kLifePatterns;
//  LIFE_STEP_MS 180 / LIFE_STAGNANT_GENS 8 are gone.)
#define VOLUME_OVERLAY_HOLD_MS 350UL   // keep the volume readout up this long after the last knob tick
#define SEEK_OVERLAY_HOLD_MS   350UL   // keep the seek readout up this long after the last encoder tick
#ifdef TL_TZ_INFO
#define TZ_INFO   TL_TZ_INFO                      // user_config.h: your POSIX TZ (02:00 sync, DD/MM/YY HH:MM)
#else
#define TZ_INFO   "IST-2IDT,M3.4.4/26,M10.5.0"   // Israel (the original default)
#endif
// 3.7.12: SNTP is started on every sync's WiFi window (non-blocking) so the
// touch calibration and remote-log records carry a real date. The RTC keeps
// the time through deep sleep.
#define NTP_SERVER_1  "pool.ntp.org"
#define NTP_SERVER_2  "time.google.com"

// ── Remote debug log (FW 3.7.12) ─────────────────────────────────────────────
// The original product buffered touch/sync diagnostics in RTC memory and
// uploaded them to a private log service. In this public build the upload
// is compiled out (TL_REMOTE_LOG 0 in user_config.h): records are still
// counted in RTC memory and dropped at every sync, nothing leaves the light.
#define REMOTE_LOG_PROJECT         "talelight"
#define REMOTE_LOG_SUITE           "talelight"
#define REMOTE_LOG_MAX_RECORDS     48                 // RTC ring; oldest overwritten (counted as dropped). 3.7.18: 16 -> 32 (uploads are daily now); 3.7.27: 32 -> 48 (ev=tpress)
#define REMOTE_LOG_PARAMS_REFRESH_S (6UL * 3600UL)    // re-fetch _log.enabled at most this often on timer syncs
// 3.7.26: records per /api/logMany POST. Until 3.7.25 the whole ring went up
// in ONE request; the largest that ever arrived was 17 records (5.4 KB on the
// wire, 11-03). From 11-05 Zvika's unit fetched its params (304) every night
// but its logMany never reached the server: a full ring is ~10 KB of JSON,
// held twice (String + the library's std::string) next to the TLS session on
// a heap whose largest block is ~40 KB after a sync -- and records stay on a
// failed upload, so it can never shrink again. Batches of this size are below
// every size that worked; a batch is cleared as soon as it is acknowledged.
#define REMOTE_LOG_UPLOAD_BATCH    10

// ── Peripheral rail switching (FW 3.7.13; off-ramp removed in 3.7.15) ───────
// PERIPHERAL_POWER_PIN (POWER_CTRL) drives the PCB v3 soft power switch:
// GPIO27 -> R1 100R -> Q1 BC847B (NPN) collector pulls the gates of the
// AO3401A P-FETs Q2/Q3 low against R2 10K to the battery bus. So HIGH = NPN on
// = P-FETs on = VCC_SW/VBAT_SW rails ON, and PWM duty 100 % = fully on (the
// polarity the firmware has always used: digitalWrite(HIGH) = rail on).
//  - OFF before every deep sleep: a plain digital LOW, then INPUT (the state
//    deep sleep leaves it in, which the touch wake baseline is measured in).
//    3.7.13-3.7.14 ramped the PWM duty 100 % -> 0 % over 1 s first, to cure a
//    click; it didn't, and cost a second per sleep, so 3.7.15 removed it.
//    What 3.7.15 does instead: the I2S clock is stopped (driver uninstalled)
//    after a short run of silence, and the rail is cut AUDIO_RAIL_OFF_
//    QUIET_MS later (3.7.15-3.7.43 audioQuietForRailOff(); 3.7.44: the first
//    step of railOff() itself, rail_seq.cpp).
//  - ON at every power-up of the rail: 0 % -> 100 % over RAIL_ON_RAMP_MS (soft
//    start; KEPT -- it has a real reason), then a plain digital HIGH. The hard
//    switch-on charges the rail's bulk capacitance from the cell in well under
//    a millisecond; at a low cell that sags the ESP32's 3V3 while the brownout
//    detector is deliberately off (3.7.22: held off per switch-on by
//    brownout_guard.h; before, only by common-util disableBrownoutTemporarily()'s
//    fixed 3 s boot window), and the 3.7.12 remote logs show PANIC resets at 3.44 V. Many short
//    pulses spread that charge. The pin is PWMed with LEDC for this (no other
//    LEDC user in this firmware or its libs: NeoPixel = I2S1, audio = I2S0).
// Frequency: 20 kHz, above hearing (the amp/speaker and MLCCs sit on the rail)
// and far above anything visible. The gate drive allows it: turn-on is the NPN
// pulling the gates down (fast); turn-off is R2 10K charging the AO3401A gate
// (~0.7 nF + Miller, tau ~7-10 us, fully off in ~20-30 us). That is less than
// one 50 us period, so the FET does switch every cycle, but the slow turn-off
// stretches each on-pulse by up to ~20 us: the low end of the ramp is
// compressed (the rail is already partly on at ~10-30 % commanded duty).
// 10-bit resolution (1024 steps; 20 kHz x 2^10 = 20.5 MHz, fine from the
// 80 MHz APB clock).
#define RAIL_PWM_FREQ_HZ      20000
#define RAIL_PWM_RES_BITS     10
#define RAIL_ON_RAMP_MS       150UL    // soft start
#define RAIL_ON_RAMP_STEPS    75       // 2 ms per step
// 3.7.15-3.7.21: RAIL_ON_HOOK_MS (8 ms) -- the touch-wake lamp colour was re-
// sent at that interval DURING the ramp. Removed in 3.7.22: the strip stays
// dark until the rail is fully on (+ RAIL_LED_SETTLE_MS), so the LEDs' current
// never adds to the switch-on inrush.
#define RAIL_LED_SETTLE_MS    20UL
// 3.7.22: the brownout detector is held off (brownout_guard.h) from the start
// of every rail ramp until this long after the rail is fully on -- covers the
// bulk-cap charge, the strip's first frame and the SD/OLED bring-up that
// follow at boot. Tied to the switch-on itself, not to boot time (3.7.21 and
// older relied on the 3 s boot window only; a 3 s crystal probe pushed the
// ramp past it -> brownout reset loop on the lab light).
#define RAIL_BROWNOUT_SETTLE_MS 1500UL
// Boot grace from setup() start, same 3 s as common-util
// disableBrownoutTemporarily() gave (now through brownout_guard, which also
// keeps any rail hold that outlasts it).
#define BROWNOUT_BOOT_GRACE_MS  3000UL

// ── Audio quiet-down before the rail is cut (FW 3.7.15) ─────────────────────
// The click when the device goes to sleep: the PCM5102A (GY-PCM5102 module)
// and the PAM8403 module both sit on VCC_SW, the DAC's XSMT (soft-mute) pin is
// tied to VCC_SW on the shared v3 board (TalkieClockie pcb/*.kicad_sch), and
// the amp module has no SHDN pin broken out -- so the only thing firmware can
// sequence is the I2S stream. Up to 3.7.14 the I2S driver was still installed
// and clocking zeros when the rail dropped (audioPowerDown() only toggles an
// amp-enable pin, and this board has none). Now: stop playback, let the DMA
// clock out AUDIO_RAIL_OFF_SILENCE_MS of zeros, uninstall the driver (BCK/LRCK
// stop; the PCM510xA's clock-halt detection then takes it to its powerdown
// state with the line outputs at ground), then wait AUDIO_RAIL_OFF_QUIET_MS
// before the rail goes. Unverified on hardware: whether this alone removes
// the click has to be heard -- if it doesn't, the pop is the PAM8403 losing
// its supply, which needs a hardware change (see the 3.7.15 handoff).
#define AUDIO_RAIL_OFF_SILENCE_MS  50UL
#define AUDIO_RAIL_OFF_QUIET_MS    40UL

// ── Audio power sequencing for PCB soundapp v4.3 (FW 3.7.44) ────────────────
// v4.3 has the PAM8403 on the board and an RC mute network on POWER_CTRL
// (GPIO27): R19 100K / C15 1 uF / R20 1M charge /MUTE_N from VCC_SW, which
// drives the amp's SHDN (enables ~63 ms after GPIO27 is steadily high) and
// the DAC's XSMT (~135 ms); D1 + R22 100R discharge it within ~0.35 ms when
// GPIO27 is driven LOW (the soundapp v4.3 PCB change notes). During the
// 20 kHz soft-start ramp the PWM low phases keep /MUTE_N discharged, so the
// mute timers start at the END of the ramp. The firmware side (rail_seq.h):
//  - I2S silence (clocks + zeroed DMA) right after the rail is fully on, at
//    every switch-on (railSoftOn()): +0 ms (+ the ~1 ms driver install),
//    inside the 3.7.22 LED settle wait (the lamp frame stays at +20 ms) --
//    ~45-60 ms before the amp and ~120-135 ms before the DAC un-mute.
//  - railOff() (every rail-off path) first fades a running tale out over
//    AUDIO_STOP_FADE_MS and lets the faded tail play, then the 3.7.15 quiet-
//    down above, then drives GPIO27 LOW for RAIL_OFF_LOW_HOLD_MS before it is
//    released to INPUT for deep sleep.
//  - esp_restart() (OTA, deleted-device reset, Wi-Fi erase, WiFiManager):
//    the same quiet-down from a shutdown handler, GPIO27 left driven LOW into
//    the reset (railRegisterRestartHook()).
// Older boards (XSMT tied high, plug-in amp module) get the same stream; the
// only difference there is that the DAC is clocked from rail-on instead of
// from setupAudio(), and a tale cut by a rail-off fades instead of clicking.
#define AUDIO_STOP_FADE_MS     30UL   // fade-to-zero of a running tale before rail off
#define RAIL_OFF_LOW_HOLD_MS    5UL   // GPIO27 driven LOW before INPUT / reset (v4.3 needs >= 1 ms)
