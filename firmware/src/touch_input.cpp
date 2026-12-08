// touch_input.cpp -- see touch_input.h. Capacitive: forwards to touch_sense.*
// unchanged. Digital: GPIO34 sampler + DigitalDebouncer + ext0 wake.
#include "touch_input.h"
#include "constants.h"
#include "log_util.h"
#include "remote_log.h"
#include <Preferences.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_timer.h>

static TouchInputCfg sCfg;                 // in use
static TouchInputCfg sPending;
static volatile bool sHavePending = false;
static uint8_t sBootClass = 0xFF;
static bool    sSampling = false;          // the caller wants background sampling (either mode)

// 3.7.57 (TalkieClockie 1.9.89, ported): the release wake.
// sRtcDinLastArm: the GPIO34 arm of the sleep that just ended (DinArm). A wake
//   from a DIN_ARM_RELEASE sleep that finds the line released is a release
//   wake: main.cpp goes straight back to sleep (tinReleaseWakeCheck()).
// sRtcDinRelWakes: release wakes in a row; 0 after every other boot.
// (3.7.35-3.7.56 armed nothing at all for a sleep entered with the input
// reading pressed -- deaf to the input until the knob / the timer.)
static RTC_DATA_ATTR uint8_t sRtcDinLastArm = DIN_ARM_NONE;
static RTC_DATA_ATTR uint8_t sRtcDinRelWakes = 0;

// ── digital: sampler state (shared with the esp_timer task) ─────────────────
static portMUX_TYPE     sMux = portMUX_INITIALIZER_UNLOCKED;
static DigitalDebouncer sDeb;
static esp_timer_handle_t sTimer = nullptr;
static bool             sTimerOn = false;
static uint8_t          sPresses = 0, sReleases = 0, sQualified = 0;
static uint32_t         sFirstPressMs = 0;
static bool             sOverflow = false;
static uint32_t         sWakeConfirmMs = 0;

static inline bool dinRaw() { return gpio_get_level((gpio_num_t)DIGITAL_INPUT_PIN) != 0; }

// One sample into the debouncer + edge counters. Caller holds sMux.
static void dinFeedLocked(bool raw, uint32_t now) {
  const int8_t e = sDeb.update(raw, now);
  if (e > 0) {
    if (sPresses == 0) sFirstPressMs = now;
    if (sPresses < 255) sPresses++; else sOverflow = true;
    if (sQualified < 255) sQualified++;
  } else if (e < 0) {
    if (sReleases < 255) sReleases++; else sOverflow = true;
  }
}

static void dinTimerCb(void *) {
  const bool raw = dinRaw();
  const uint32_t now = millis();
  portENTER_CRITICAL(&sMux);
  dinFeedLocked(raw, now);
  portEXIT_CRITICAL(&sMux);
}

static void dinPinInit() {
  // After an ext0 wake (or an ext0-armed sleep) the pad is still routed to the
  // RTC mux: hand it back to the digital GPIO matrix. No pulls exist on 34.
  rtc_gpio_deinit((gpio_num_t)DIGITAL_INPUT_PIN);
  gpio_config_t io = {};
  io.pin_bit_mask = 1ULL << DIGITAL_INPUT_PIN;
  io.mode = GPIO_MODE_INPUT;
  io.pull_up_en = GPIO_PULLUP_DISABLE;
  io.pull_down_en = GPIO_PULLDOWN_DISABLE;
  io.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&io);
}

// Active for the whole debounce window (sampled every ms) -> true.
static bool dinStableActive(const TouchInputCfg &c, bool *rawOut) {
  const uint32_t t0 = millis();
  bool all = true;
  bool raw = dinRaw();
  for (;;) {
    raw = dinRaw();
    if (raw != c.activeHigh) { all = false; break; }
    if (millis() - t0 >= c.debounceMs) break;
    delay(1);
  }
  if (rawOut) *rawOut = raw;
  return all;
}

static void dinTimerStart() {
  if (sTimerOn) return;
  if (!sTimer) {
    esp_timer_create_args_t a = {};
    a.callback = dinTimerCb;
    a.dispatch_method = ESP_TIMER_TASK;
    a.name = "din";
    a.skip_unhandled_events = true;
    if (esp_timer_create(&a, &sTimer) != ESP_OK) { sTimer = nullptr; LOGLN("[din] sampler create failed -- polling"); return; }
  }
  if (esp_timer_start_periodic(sTimer, DIN_SAMPLE_MS * 1000ULL) == ESP_OK) sTimerOn = true;
  else LOGLN("[din] sampler start failed -- polling");
}

static void dinTimerStop() {
  if (!sTimerOn) return;
  esp_timer_stop(sTimer);
  sTimerOn = false;
}

static void logCfg(const char *what, const TouchInputCfg &c, int raw, int pressed) {
  if (c.mode == TIN_DIGITAL) {
    LOGF("[tin] %s: DIGITAL input GPIO%d, active %s, debounce %u ms, raw level %d (%s)\n", what, DIGITAL_INPUT_PIN,
         c.activeHigh ? "HIGH" : "LOW", (unsigned)c.debounceMs, raw, pressed ? "pressed" : "released");
  } else {
    LOGF("[tin] %s: CAPACITIVE touch GPIO%d (T3)\n", what, TOUCH_PIN);
  }
}

static void remoteTin(uint8_t what, uint8_t detail, const TouchInputCfg &c, int32_t raw, int32_t pressed,
                      int32_t armLevel, int32_t releaseWake, int32_t err) {
  int32_t v[] = {c.mode == TIN_DIGITAL ? 1 : 0, c.activeHigh ? 1 : 0, (int32_t)c.debounceMs, raw, pressed,
                 armLevel, releaseWake, err};
  remoteLogAdd(RL_TIN, what, detail, v, sizeof(v) / sizeof(*v));
}

// 3.7.57: the sleep / release-wake records carry three more values:
// din_arm (DinArm armed: 0 press, 1 release, 2 none), din_act_ms (how long the
// line read active at sleep entry; 0 = released at once), din_rel_wake
// (release wakes in a row, this one included).
static void remoteTinArm(uint8_t what, uint8_t detail, const TouchInputCfg &c, int32_t raw, int32_t pressed,
                         int32_t armLevel, int32_t skipped, int32_t err, const DinArmResult &a) {
  int32_t v[] = {c.mode == TIN_DIGITAL ? 1 : 0, c.activeHigh ? 1 : 0, (int32_t)c.debounceMs, raw, pressed,
                 armLevel, skipped, err, (int32_t)a.arm, (int32_t)a.activeMs, (int32_t)sRtcDinRelWakes};
  remoteLogAdd(RL_TIN, what, detail, v, sizeof(v) / sizeof(*v));
}

// ── config ─────────────────────────────────────────────────────────────────
static void storeNvs(const TouchInputCfg &c) {
  Preferences p;
  p.begin("tl", false);
  p.putULong("tinput", tinCfgPack(c));
  p.end();
}

void tinLoadBootCfg(esp_sleep_wakeup_cause_t cause) {
  Preferences p;
  p.begin("tl", true);
  const uint32_t v = p.isKey("tinput") ? p.getULong("tinput", 0) : 0;
  p.end();
  // 3.7.39: no NVS copy -> the factory default (DIGITAL GPIO34, TTP223, active
  // HIGH), except on a touch-pad wake (see tinBootCfg()).
  TouchInputCfg probe;
  const bool haveNvs = tinCfgUnpack(v, &probe);
  sCfg = tinBootCfg(v, cause == ESP_SLEEP_WAKEUP_TOUCHPAD);
  if (!haveNvs)
    LOGF("[tin] no stored input mode -> %s (%s)\n", tinModeName(sCfg.mode),
         cause == ESP_SLEEP_WAKEUP_TOUCHPAD ? "touch-pad wake: the light was capacitive" : "3.7.39 factory default");
}

const TouchInputCfg &tinCfg() { return sCfg; }
TouchInputCfg tinTargetCfg() { return sHavePending ? sPending : sCfg; }
bool tinDigital() { return sCfg.mode == TIN_DIGITAL; }
uint8_t tinBootClass() { return sBootClass; }

static bool sPadReserved = false;   // 3.7.62
void tinSetPadReserved(bool reserved) { sPadReserved = reserved; }

TouchBegin tinBegin(esp_sleep_wakeup_cause_t cause) {
  // 3.7.62: with GPIO15 as the charge sense the pad is never touched in
  // digital mode (the capacitive result is unused there anyway).
  const TouchBegin capResult = (sPadReserved && sCfg.mode == TIN_DIGITAL) ? TOUCH_BEGIN_IDLE : touchSenseBegin(cause);
  if (sCfg.mode != TIN_DIGITAL) {
    sBootClass = 0xFF;
    logCfg("boot", sCfg, -1, 0);
    if (remoteLogNewSession()) remoteTin(TIN_LOG_BOOT, 0xFF, sCfg, -1, 0, -1, 0, 0);
    return capResult;
  }
  dinPinInit();
  bool raw = false;
  const bool stable = dinStableActive(sCfg, &raw);
  const DinBoot cls = dinClassifyBoot(cause == ESP_SLEEP_WAKEUP_EXT0, stable);
  sBootClass = (uint8_t)cls;
  const bool startPressed = cls == DIN_BOOT_WAKE_HELD || cls == DIN_BOOT_HELD;
  portENTER_CRITICAL(&sMux);
  sDeb.begin(sCfg.activeHigh, sCfg.debounceMs, startPressed, millis());
  sPresses = sReleases = sQualified = 0;
  portEXIT_CRITICAL(&sMux);
  sWakeConfirmMs = cls == DIN_BOOT_WAKE_HELD ? millis() : 0;
  logCfg("boot", sCfg, raw ? 1 : 0, startPressed ? 1 : 0);
  LOGF("[tin] boot: wake cause %d, %s\n", (int)cause, dinBootName(cls));
  if (cls == DIN_BOOT_HELD)
    // 3.7.39: e.g. no TTP223 module fitted and a pull-up (v3 R9 / v4.2 SW34 UP)
    // holding the line at the active level. Graceful: no lamp step (only a
    // release followed by a press counts), no hold-to-sync (touchNeedRelease),
    // and the sleep entry arms only the release while it reads pressed
    // (tinPlanSleepWake(), 3.7.57), which a stuck line never reaches ->
    // knob / timer wake only, no wake loop.
    LOGF("[din] GPIO%d reads PRESSED (active %s) at boot -- no TTP223 module? Input ignored until it releases; "
         "knob wake only while it stays like this\n", DIGITAL_INPUT_PIN, sCfg.activeHigh ? "HIGH" : "LOW");
  if (remoteLogNewSession() || cls != DIN_BOOT_IDLE)   // not every quiet timer wake
    remoteTin(TIN_LOG_BOOT, (uint8_t)cls, sCfg, raw ? 1 : 0, startPressed ? 1 : 0, -1, 0, 0);
  switch (cls) {
    case DIN_BOOT_HELD:         return TOUCH_BEGIN_HELD;
    case DIN_BOOT_WAKE_HELD:    return TOUCH_BEGIN_WAKE_CONFIRMED;
    case DIN_BOOT_WAKE_TAP:     return TOUCH_BEGIN_WAKE_TAP;
    default:                    return TOUCH_BEGIN_IDLE;
  }
}

// ── sampling ───────────────────────────────────────────────────────────────
void tinStartSampler() {
  sSampling = true;
  if (sCfg.mode == TIN_DIGITAL) dinTimerStart();
  else touchSenseStartSampler();
}

void tinStopSampler() {
  sSampling = false;
  if (sCfg.mode == TIN_DIGITAL) dinTimerStop();
  else touchSenseStopSampler();
}

void tinArmNow() { if (sCfg.mode != TIN_DIGITAL) touchSenseArmNow(); }
void tinArmRequest() { if (sCfg.mode != TIN_DIGITAL) touchSenseArmRequest(); }
bool tinArmed() { return sCfg.mode == TIN_DIGITAL ? true : touchSenseArmed(); }

bool tinUpdate(TouchEdges *edges) {
  if (sCfg.mode != TIN_DIGITAL) return touchSenseUpdate(edges);
  const bool polling = !sTimerOn;
  const bool raw = polling ? dinRaw() : false;
  const uint32_t now = millis();
  TouchEdges e;
  bool down;
  portENTER_CRITICAL(&sMux);
  if (polling) dinFeedLocked(raw, now);
  e.presses = sPresses; e.releases = sReleases; e.firstPressMs = sFirstPressMs;
  e.continuous = sTimerOn && !sOverflow;
  sPresses = sReleases = 0; sFirstPressMs = 0; sOverflow = false;
  down = sDeb.pressed();
  portEXIT_CRITICAL(&sMux);
  if (e.presses || e.releases) {
    LOGF("[din] %u press / %u release edge(s), now %s\n", e.presses, e.releases, down ? "pressed" : "released");
  }
  if (edges) *edges = e;
  return down;
}

bool tinHoldEligible() {
  if (sCfg.mode != TIN_DIGITAL) return touchSenseHoldEligible();
  portENTER_CRITICAL(&sMux);
  const bool d = sDeb.pressed();
  portEXIT_CRITICAL(&sMux);
  return d;
}

uint8_t tinTakeQualified() {
  if (sCfg.mode != TIN_DIGITAL) return touchSenseTakeQualified();
  portENTER_CRITICAL(&sMux);
  const uint8_t q = sQualified;
  sQualified = 0;
  portEXIT_CRITICAL(&sMux);
  return q;
}

uint32_t tinWakeConfirmMs() {
  return sCfg.mode == TIN_DIGITAL ? sWakeConfirmMs : touchSenseStats().wakeConfirmMs;
}

bool tinWaitRelease() {
  if (sCfg.mode != TIN_DIGITAL) return touchSenseWaitRelease(TOUCH_ARM_RELEASE_WAIT_MS);
  const uint32_t t0 = millis();
  for (;;) {
    if (!tinUpdate(nullptr)) return true;
    if (millis() - t0 >= DIN_RELEASE_WAIT_MS) return false;
    delay(DIN_SAMPLE_MS);
  }
}

// ── sleep ──────────────────────────────────────────────────────────────────
DinArmResult tinArmSleepWakeDigital(bool pressedNow, uint8_t sleepPath, bool afterRailCut) {
  // 3.7.35: judge the line AFTER the peripheral rail went off (the caller
  // calls railOff() first), the way it will sit through deep sleep: a TTP223
  // powered from VCC_SW is unpowered now, and a pull resistor (v3 R9 / v4.2
  // SW34) holds the undriven line at its level. Settle, then sample a window.
  // A level wake armed at the level the pin is already at fires at once = a
  // wake loop, so the armed level is always the one the line is NOT at:
  //   released (an idle module)                  -> ext0 at the active level:
  //                                                 a press wakes the light;
  //   active (a finger still on, a TTP223 blip at
  //   the rail cut, a held switch, a pulled-up
  //   undriven line)                             -> 3.7.57: first wait up to
  //     DIN_ARM_RELEASE_WAIT_MS (debounced) for it to read released; still
  //     active -> ext0 at the INACTIVE level = wake on the RELEASE, which
  //     main.cpp turns straight back into a press-armed sleep. 3.7.35-3.7.56
  //     armed nothing here: deaf to the input until the knob / the timer
  //     (TalkieClockie). A line stuck active never fires it.
  //   DIN_RELEASE_WAKE_MAX release wakes in a row -> nothing (knob / timer).
  // afterRailCut = false: the release-wake path (rail never on this boot): no
  // settle, no release wait.
  DinArmResult r = {DIN_ARM_NONE, false, 0, 0, 0, 0};
  sRtcDinLastArm = DIN_ARM_NONE;
  if (afterRailCut) delay(DIN_ARM_SETTLE_MS);
  const uint32_t t0 = millis();
  bool raw = dinRaw();
  for (;;) {
    raw = dinRaw();
    r.samples++;
    if (raw == sCfg.activeHigh) r.active++;
    if (millis() - t0 >= DIN_ARM_CHECK_MS) break;
    delay(1);
  }
  bool activeSeen = r.active > 0;
  bool waited = false;
  if (activeSeen && afterRailCut) {
    // 3.7.57: bounded, debounced release wait (rail off, nothing else running).
    waited = true;
    DigitalDebouncer d;
    d.begin(sCfg.activeHigh, sCfg.debounceMs, /*startPressed=*/true, millis());
    const uint32_t w0 = millis();
    while (d.pressed() && millis() - w0 < DIN_ARM_RELEASE_WAIT_MS) {
      d.update(dinRaw(), millis());
      delay(2);
    }
    r.activeMs = millis() - t0;
    if (!d.pressed()) {
      activeSeen = false;
      r.activeMs = d.lastEdgeMs() - t0;
    }
    raw = dinRaw();
    LOGF("[din] sleep: GPIO%d read PRESSED at sleep entry (%u/%u samples) -- %s after %lu ms\n", DIGITAL_INPUT_PIN,
         (unsigned)r.active, (unsigned)r.samples, activeSeen ? "STILL pressed" : "released",
         (unsigned long)r.activeMs);
  } else if (activeSeen) {
    r.activeMs = millis() - t0;
  }
  const TinWakePlan plan = tinPlanSleepWake(sCfg, activeSeen, sRtcDinRelWakes < DIN_RELEASE_WAKE_MAX);
  r.arm = plan.arm;
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TOUCHPAD);   // never armed in this mode; defensive
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);       // nothing left over from an earlier arm
  esp_err_t err = ESP_OK;
  if (plan.ext0Skipped) {
    LOGF("[din] sleep: GPIO%d still PRESSED (raw %d) after %u release wakes in a row -- GPIO34 wake NOT armed this "
         "sleep (chattering line?); knob/timer wake only\n",
         DIGITAL_INPUT_PIN, raw ? 1 : 0, (unsigned)sRtcDinRelWakes);
  } else {
    err = esp_sleep_enable_ext0_wakeup((gpio_num_t)DIGITAL_INPUT_PIN, plan.ext0Level);
    if (err != ESP_OK) {
      r.arm = DIN_ARM_NONE;
      LOGF("[din] esp_sleep_enable_ext0_wakeup(GPIO%d, %u) FAILED (err=%d) -- the input will NOT wake the light!\n",
           DIGITAL_INPUT_PIN, plan.ext0Level, (int)err);
    } else {
      r.ok = true;
      LOGF("[din] sleep: wake armed on GPIO%d level %s (ext0, %s), touch-pad wake off, raw %d%s\n", DIGITAL_INPUT_PIN,
           plan.ext0Level ? "HIGH" : "LOW",
           plan.arm == DIN_ARM_RELEASE ? "pressed at sleep entry: wakes on the RELEASE, then re-arms" : "a press wakes it",
           raw ? 1 : 0, waited ? ", after the release wait" : "");
      if (plan.arm == DIN_ARM_RELEASE && sCfg.activeHigh)
        LOGLN("[din] (a line that stays HIGH -- no module + a pull-up, or a module on VCC_SW -- never fires this; "
              "power the TTP223 from the always-on 3.3 V)");
    }
  }
  r.err = (int)err;
  sRtcDinLastArm = r.arm;
  // slot 7 (3.7.34 "release_wake", 3.7.35 "ext0_skipped"): 1 = no GPIO34 wake armed.
  remoteTinArm(TIN_LOG_SLEEP, sleepPath, sCfg, raw ? 1 : 0, pressedNow ? 1 : 0, r.ok ? plan.ext0Level : -1,
               r.ok ? 0 : 1, (int32_t)err, r);
  return r;
}

const char *tinDigitalWakeDesc(uint8_t arm) {
  return arm == DIN_ARM_PRESS     ? "GPIO34 press"
       : arm == DIN_ARM_RELEASE   ? "GPIO34 RELEASE (pressed at sleep entry: wakes on the release, then re-arms the press)"
                                  : "NONE (knob/timer only)";
}

bool tinReleaseWakeCheck(esp_sleep_wakeup_cause_t cause) {
  const uint8_t lastArm = sRtcDinLastArm;
  sRtcDinLastArm = DIN_ARM_NONE;   // set again by the next sleep's arm
  bool rel = false;
  if (sCfg.mode == TIN_DIGITAL && esp_reset_reason() == ESP_RST_DEEPSLEEP && lastArm == DIN_ARM_RELEASE &&
      cause == ESP_SLEEP_WAKEUP_EXT0) {
    dinPinInit();
    // released = no active sample for a debounce time
    bool activeNow = false;
    const uint32_t t0 = millis();
    for (;;) {
      if (dinRaw() == sCfg.activeHigh) { activeNow = true; break; }
      if (millis() - t0 >= sCfg.debounceMs) break;
      delay(1);
    }
    rel = dinIsReleaseWake(true, lastArm, activeNow);
  }
  if (rel) {
    if (sRtcDinRelWakes < 255) sRtcDinRelWakes++;
  } else {
    sRtcDinRelWakes = 0;   // any other boot (a real wake, knob, timer, reset) ends a release-wake run
  }
  return rel;
}

uint8_t tinReleaseWakeCount() { return sRtcDinRelWakes; }

// ── live changes ───────────────────────────────────────────────────────────
bool tinApplyNow(const TouchInputCfg &cIn, uint8_t src, bool *needRelease) {
  if (needRelease) *needRelease = false;
  TouchInputCfg c = tinNormalize(cIn);   // 3.7.39: fixed active HIGH + 30 ms, unknown mode -> capacitive
  sHavePending = false;
  if (tinCfgEqual(c, sCfg)) return false;
  storeNvs(c);
  const TouchInputCfg from = sCfg;
  if (!tinCfgNeedsReinit(from, c)) {
    // Debounce only (or a level change while capacitive): in place.
    portENTER_CRITICAL(&sMux);
    sCfg = c;
    sDeb.setDebounce(c.debounceMs);
    portEXIT_CRITICAL(&sMux);
    const int raw = c.mode == TIN_DIGITAL ? (dinRaw() ? 1 : 0) : -1;
    logCfg(src ? "changed by sync" : "changed by SD card", c, raw, c.mode == TIN_DIGITAL && sDeb.pressed());
    remoteTin(TIN_LOG_CHANGE, src, c, raw, c.mode == TIN_DIGITAL && sDeb.pressed() ? 1 : 0, -1, 0, 0);
    return true;
  }
  const bool wasSampling = sSampling;
  if (wasSampling) tinStopSampler();
  sCfg = c;
  int raw = -1;
  bool pressed = false;
  if (c.mode == TIN_DIGITAL) {
    dinPinInit();
    bool r = false;
    pressed = dinStableActive(c, &r);
    raw = r ? 1 : 0;
    portENTER_CRITICAL(&sMux);
    sDeb.begin(c.activeHigh, c.debounceMs, pressed, millis());
    sPresses = sReleases = sQualified = 0;
    portEXIT_CRITICAL(&sMux);
    if (needRelease) *needRelease = pressed;
    if (wasSampling) tinStartSampler();
  } else {
    // Back to the pad: re-arm the tracker like the end of setup() on a
    // non-touch wake (steady window, rebase on timeout); one that was armed
    // earlier in this wake is re-seeded from the current reading instead.
    if (wasSampling) {
      if (touchSenseArmed()) touchSenseRebaseNow();
      else touchSenseArmNow();
      tinStartSampler();
    }
  }
  logCfg(src ? "changed by sync (input re-initialised, applies to the next sleep wake too)"
             : "changed by SD card (input re-initialised)", c, raw, pressed);
  remoteTin(TIN_LOG_CHANGE, src, c, raw, pressed ? 1 : 0, -1, 0, 0);
  return true;
}

void tinSetPending(const TouchInputCfg &c) {
  TouchInputCfg t = tinNormalize(c);     // 3.7.39
  if (tinCfgEqual(t, tinTargetCfg())) return;
  storeNvs(t);   // a reset before it is applied still boots in the new mode
  sPending = t;
  sHavePending = !tinCfgEqual(t, sCfg);
  LOGF("[tin] sync delivered touch input %s (active %s, debounce %u ms) -- applied when the sync is over\n",
       tinModeName(t.mode), t.activeHigh ? "HIGH" : "LOW", (unsigned)t.debounceMs);
}

bool tinApplyPending(bool *needRelease) {
  if (needRelease) *needRelease = false;
  if (!sHavePending) return false;
  const TouchInputCfg c = sPending;
  return tinApplyNow(c, 1, needRelease);
}
