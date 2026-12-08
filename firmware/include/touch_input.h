#pragma once
// FW 3.7.34: the light's touch INPUT, whichever hardware it is -- the one
// place main.cpp asks "is it pressed / did a press happen / arm the sleep
// wake". Admin console per device (config/touchInput):
//   capacitive (default, = every firmware before 3.7.34): GPIO15 / T3, every
//              call forwards to touch_sense.* unchanged (no algorithm change);
//   digital:   GPIO34 (DIGITAL_INPUT_PIN) driven by a TTP223 module or a
//              microswitch with an external pull resistor; software debounce
//              (digital_input.h), no baseline / calibration, deep-sleep wake
//              by ext0 at the active level (touch-pad wake not armed).
// Same gestures in both modes (main.cpp decides them from TouchEdges and
// TouchHoldTimer): a press = lamp step / wake, 5 s continuous = sync, a
// release ends a hold.
//
// The mode is needed before the SD card is up (touch vs ext0 wake decides the
// first lines of setup()), so it is kept in NVS ("tl"/"tinput") as well as in
// /config/device.json (the source at boot; main.cpp loadDeviceConfigFile()).
// A new value from a sync is stored at once (NVS + card) and APPLIED right
// after that sync, without a restart (tinSetPending() / tinApplyPending():
// loop() and the sleep entry): the input is re-initialised and the next sleep
// arms the matching wake.
#include <Arduino.h>
#include <esp_sleep.h>
#include "touch_sense.h"
#include "digital_input.h"

// Boot: the mode from NVS (call once, before tinBegin()). 3.7.39: no NVS copy
// -> tinBootCfg() (factory default DIGITAL, or capacitive on a touch-pad wake).
void tinLoadBootCfg(esp_sleep_wakeup_cause_t cause);
const TouchInputCfg &tinCfg();            // in use now
TouchInputCfg tinTargetCfg();             // pending (from a sync) if any, else in use
bool tinDigital();

// touchSenseBegin() (always: the capacitive driver stays initialised, so a
// live switch back to capacitive works) + in digital mode the GPIO34 boot
// classification (dinClassifyBoot()) mapped onto TouchBegin:
//   idle -> IDLE, held -> HELD, wake_held -> WAKE_CONFIRMED,
//   wake_tap -> WAKE_TAP.
// Logs mode / level / raw state (Serial + ev=tinput what=boot).
TouchBegin tinBegin(esp_sleep_wakeup_cause_t cause);
// 3.7.62: GPIO15 is the charge sense (soundapp v4.5+, charge_state.h): in
// digital mode tinBegin() then skips touchSenseBegin() (no touchRead() of
// GPIO15, which would hand the pad to the touch peripheral). Call before tinBegin().
void tinSetPadReserved(bool reserved);
uint8_t    tinBootClass();                // DinBoot of this boot (0xFF capacitive)

void tinStartSampler();
void tinStopSampler();
void tinArmNow();                         // capacitive: touchSenseArmNow(); digital: nothing to arm
void tinArmRequest();
bool tinArmed();                          // digital: always
bool tinUpdate(TouchEdges *edges = nullptr);
bool tinHoldEligible();                   // digital: pressed (debounced)
uint8_t tinTakeQualified();               // presses for the silent-sync gate (digital: press edges)
// Sleep entry: wait (bounded) for a held input to be released. true = released.
bool tinWaitRelease();
uint32_t tinWakeConfirmMs();              // millis() of the confirmed wake press (hold-to-sync start)

// Digital sleep arming (call where touchSenseArmSleepWake() is called in
// capacitive mode, after railOff(): afterRailCut = true): settles
// DIN_ARM_SETTLE_MS, samples the line for DIN_ARM_CHECK_MS; a line read active
// gets up to DIN_ARM_RELEASE_WAIT_MS to read released (3.7.57). Then ext0 per
// tinPlanSleepWake(): the active level if released (a press wakes it), else
// the inactive level (wake on the RELEASE, 3.7.57; 3.7.35-3.7.56 armed
// nothing), or nothing after DIN_RELEASE_WAKE_MAX release wakes in a row.
// The release-wake path calls it with afterRailCut = false (rail never on: no
// settle, no wait). Logs ev=tinput what=sleep (+ din_arm / din_act_ms /
// din_rel_wake) and remembers the arm in RTC memory for the next boot.
struct DinArmResult {
  uint8_t  arm;               // DinArm actually armed (DIN_ARM_NONE also on an arm error)
  bool     ok;                // ext0 armed
  uint16_t samples, active;   // the DIN_ARM_CHECK_MS window
  uint32_t activeMs;          // how long the line read active from the window start (0 = released at once)
  int      err;               // esp_sleep_enable_ext0_wakeup() result
};
DinArmResult tinArmSleepWakeDigital(bool pressedNow, uint8_t sleepPath, bool afterRailCut = true);
// "[sleep] ... touch wake: <this>" text for a DinArm.
const char *tinDigitalWakeDesc(uint8_t arm);

// 3.7.57: setup(), right after tinLoadBootCfg() and before tinBegin(): true =
// this boot is a RELEASE wake (digital mode, ext0 wake, the previous sleep
// armed the release, the line reads released for a debounce time) -- the
// caller goes straight back to sleep with the press wake armed (no rail, no
// LEDs, no sound). Any other boot resets the release-wake run counter.
bool tinReleaseWakeCheck(esp_sleep_wakeup_cause_t cause);
uint8_t tinReleaseWakeCount();            // release wakes in a row (this one included)

// Config changes. src: 0 = SD card at boot, 1 = sync.
// tinApplyNow(): switch now (stop / start the right sampler, store NVS, log).
//   *needRelease = the input reads pressed after the switch (main.cpp then
//   treats it like a finger held at boot). Returns true if anything changed.
// tinSetPending(): from inside a sync (the silent-sync monitor task may be
//   polling the input): stored to NVS now, applied by tinApplyPending().
bool tinApplyNow(const TouchInputCfg &c, uint8_t src, bool *needRelease);
void tinSetPending(const TouchInputCfg &c);
bool tinApplyPending(bool *needRelease);
