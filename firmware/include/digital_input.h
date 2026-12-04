#pragma once
// FW 3.7.34: the light's "touch" input can be the built-in capacitive pad
// (GPIO15 / T3, everything in touch_sense.* / touch_logic.*, unchanged) or a
// DIGITAL input on GPIO34 -- a TTP223 touch module's OUT or a microswitch with
// an external pull resistor. Chosen per device in the admin console
// (config/touchInput), delivered in the deviceState config, kept on the SD
// card (/config/device.json) and in NVS (read before the SD card is up).
//
// Pure logic only (no Arduino / ESP-IDF): the config, the software debounce,
// the boot classification and the deep-sleep wake plan are unit-tested on the
// host (pio test -e native -f test_digital_input). touch_input.cpp does the
// hardware side (GPIO34 sampling, ext0 wake).
//
// GPIO34 is input-only and has NO internal pull-up / pull-down. PCB soundapp
// v3 has R9 = 10 kOhm pull-up to the always-on 3.3 V on it (net /SW, header
// J10 = [1 GND, 2 VCC_SW, 3 /SW]); v4.2 has jumpers instead (SW34 UP = pull-up,
// SW34 DN = pull-down, both open = nothing).
// "Active" = the level that means pressed. 3.7.39: FIXED active HIGH, fixed
// 30 ms debounce (Zvika 2026-11-30, checked on his module: TTP223 datasheet
// default, pad A open = active-high push-pull output, pad B open = momentary;
// TalkieClockie uses active LOW -- deliberately NOT mirrored here). No config
// key any more: whatever a server, the SD card or NVS says about
// digitalActiveLevel / digitalDebounceMs is ignored (tinNormalize()).
// History: 3.7.34 HIGH, 3.7.35 LOW, 3.7.36-3.7.38 HIGH by default with an
// admin selector. Wiring: TTP223 as-is, OUT -> GPIO34 (J10 pin 3), GND, VCC
// from the ALWAYS-ON 3.3 V (J22 on v4.1/v4.2, the D32's 3V pin on v3). NO
// pull-up on GPIO34 (v4.2: SW34 open or SW34 DN; v3: remove R9 -- with R9 the
// module's idle LOW sinks 3.3 V / 10 kOhm = 0.33 mA continuously). A line that
// reads HIGH (pressed) at sleep entry -- a finger, or R9 with no module -- is
// caught by tinPlanSleepWake(): never armed at the level it is at (no wake
// loop); 3.7.57: armed on the RELEASE instead (3.7.35-3.7.56: not armed at
// all -> deaf to the input until the knob / the timer).
#include <stdint.h>

enum TouchInputMode : uint8_t { TIN_CAPACITIVE = 0, TIN_DIGITAL = 1 };

static const uint16_t kDinDebounceDefaultMs = 30;   // 3.7.39: the fixed debounce
static const uint16_t kDinDebounceMinMs = 5;
static const uint16_t kDinDebounceMaxMs = 200;
// 3.7.39: the fixed active level of the digital input (true = active HIGH).
static const bool kDinActiveHigh = true;

// The struct keeps the 3.7.34 shape (NVS pack, device.json keys) so older
// firmware can still read what 3.7.39 writes; activeHigh / debounceMs are
// always kDinActiveHigh / kDinDebounceDefaultMs after tinNormalize().
struct TouchInputCfg {
  uint8_t  mode = TIN_CAPACITIVE;
  bool     activeHigh = kDinActiveHigh;        // 3.7.39: fixed HIGH (3.7.36-3.7.38: default HIGH, selectable)
  uint16_t debounceMs = kDinDebounceDefaultMs; // 3.7.39: fixed 30 ms
};

// 3.7.39: forces the fixed level + debounce (any mode; a valid mode is kept,
// anything else -> capacitive).
TouchInputCfg tinNormalize(const TouchInputCfg &c);

bool tinCfgEqual(const TouchInputCfg &a, const TouchInputCfg &b);
// A change that needs the input re-initialised and the sleep wake re-armed
// (mode, or the active level while digital). A debounce change alone is
// applied in place.
bool tinCfgNeedsReinit(const TouchInputCfg &from, const TouchInputCfg &to);
// <= 0 -> default; else clamped to kDinDebounceMinMs..kDinDebounceMaxMs.
uint16_t dinClampDebounce(int32_t ms);
// NVS copy ("tl"/"tinput"): mode | activeHigh << 8 | debounce << 16, plus a
// marker bit so 0 (key missing) is never a valid packed value.
uint32_t tinCfgPack(const TouchInputCfg &c);
bool     tinCfgUnpack(uint32_t v, TouchInputCfg *out);   // false = not a packed value (keep defaults)
const char *tinModeName(uint8_t mode);                    // "capacitive" / "digital"

// FW 3.7.39: the FACTORY default -- what a new light uses before any config
// reached it (no NVS copy, no /config/device.json, no sync yet; an
// unactivated light gets no deviceState config at all): DIGITAL on GPIO34
// (the external TTP223 module), active HIGH, 30 ms debounce. (TouchInputCfg's
// member defaults stay capacitive/HIGH/30: they are the "nothing set" base for
// the field-by-field merges below, not a policy.) Server side:
// firebase/functions/touch_input.js TOUCH_INPUT_DEFAULT = 'digital'.
TouchInputCfg tinFactoryDefault();
// setup()'s input before the SD card is up: the NVS copy when there is a
// valid one; else the factory default -- except on a touch-pad wake: the
// firmware that went to sleep armed the capacitive pad, so the light IS
// capacitive (a unit updated from <= 3.7.38 that never stored a mode).
TouchInputCfg tinBootCfg(uint32_t nvsPacked, bool touchpadWake);

// Software debounce for the digital input. Feed every raw sample (the level
// read from the pin) with its time; the stable state changes once the raw
// level has differed from it for debounceMs CONTINUOUSLY (any sample back at
// the stable level restarts the wait). update() returns +1 on a press edge,
// -1 on a release edge, 0 otherwise. No baseline, no calibration.
class DigitalDebouncer {
public:
  // startPressed: the stable state to start in (a wake press / a held input
  // at boot is seeded pressed, so it is not a new press edge).
  void begin(bool activeHigh, uint16_t debounceMs, bool startPressed, uint32_t nowMs);
  void setDebounce(uint16_t debounceMs) { _db = debounceMs; }
  int8_t update(bool rawLevel, uint32_t nowMs);
  bool pressed() const { return _pressed; }
  bool active(bool rawLevel) const { return rawLevel == _activeHigh; }
  uint32_t lastEdgeMs() const { return _edgeMs; }
private:
  bool _activeHigh = true, _pressed = false, _pending = false;
  uint16_t _db = kDinDebounceDefaultMs;
  uint32_t _since = 0, _edgeMs = 0;
};

// What the input looked like at boot (setup(), before anything else reads it).
//  ext0Wake      = this wake was GPIO34's ext0;
//  stableActive  = the input read active for the whole debounce window now.
// (3.7.57's release wake -- a sleep armed on the release of a held input --
// never gets here: setup() sends it back to sleep before tinBegin(), see
// tinReleaseWakeCheck().)
enum DinBoot : uint8_t {
  DIN_BOOT_IDLE = 0,       // non-input wake, input released
  DIN_BOOT_HELD,           // non-input wake, input pressed -> must be released before it counts
  DIN_BOOT_WAKE_HELD,      // input wake, still pressed -> lamp step + hold-to-sync timer from now
  DIN_BOOT_WAKE_TAP,       // input wake, already released -> lamp step, nothing held
};
DinBoot dinClassifyBoot(bool ext0Wake, bool stableActive);
const char *dinBootName(uint8_t b);

// The deep-sleep wake sources for the input, both modes (main.cpp
// armWakeSourcesAndSleep() follows this; the knob's ext1 and the timer are
// armed in either mode):
//   capacitive: touch-pad wake (touchSenseArmSleepWake()), no ext0;
//   digital:    touch-pad wake OFF (on the ESP32 ext0 can't be combined with
//               touch wake anyway) and ext0 (level-triggered) on GPIO34 at
//               the ACTIVE level -- but ONLY if the line read inactive for
//               the whole check window taken AFTER the peripheral rail went
//               off (activeSeen = false). arm = DIN_ARM_PRESS.
//               If it read active (a finger still on the module, a TTP223
//               blip at the rail cut, a held switch, or an undriven line held
//               at the active level by a pull resistor), arming the active
//               level would wake the light at once, every time = a wake loop
//               (3.7.35). 3.7.35-3.7.56 then armed NO GPIO34 wake for that
//               sleep: the light stayed deaf to the input until the knob or
//               the next timer wake (TalkieClockie t_5ee41c9f, same rule).
//               3.7.57: it arms ext0 at the INACTIVE level instead = wake on
//               the RELEASE (arm = DIN_ARM_RELEASE). That wake goes straight
//               back to sleep with the press wake armed (dinIsReleaseWake(),
//               main.cpp releaseWakeSleep(): no rail, no LEDs, no sound).
//               Never a loop: the armed level is always the one the line is
//               NOT at, and a line stuck active never fires it.
//               releaseAllowed = false (DIN_RELEASE_WAKE_MAX release wakes in
//               a row -- a chattering line): no ext0 (ext0Skipped,
//               DIN_ARM_NONE); knob and timer still wake it.
enum DinArm : uint8_t { DIN_ARM_PRESS = 0, DIN_ARM_RELEASE = 1, DIN_ARM_NONE = 2 };
struct TinWakePlan { bool touchPad; bool ext0; uint8_t ext0Level; bool ext0Skipped; uint8_t arm; };
TinWakePlan tinPlanSleepWake(const TouchInputCfg &c, bool activeSeen, bool releaseAllowed = true);
const char *dinArmName(uint8_t arm);   // "press" / "release" / "none"

// 3.7.57: boot side of the release wake. This boot is a release wake -- re-arm
// and go straight back to sleep -- only if it was an ext0 wake, the previous
// sleep armed DIN_ARM_RELEASE, and the line now reads released for a debounce
// time. An ext0 wake from a release arm that finds the line active again is a
// new press: the normal wake path runs (dinClassifyBoot() -> wake_held).
bool dinIsReleaseWake(bool ext0Wake, uint8_t lastArm, bool activeNow);

// 3.7.57: seconds left of the sleep the release wake interrupted: planned
// wake time minus now, clamped to [1, 86400] (an unknown / past plan wakes in
// 1 s and the timer path re-plans; nothing sleeps past the 24 h daily bound).
uint32_t dinResumeSleepSecs(int64_t plannedWakeS, int64_t nowS);
