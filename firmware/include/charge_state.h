// charge_state.h -- FW 3.7.62: charging / charged indication (pure logic,
// native-tested in test/test_charge_state).
//
// Hardware: soundapp PCB v4.5 ("AudioApp 4.5", pcb/soundapp-v4.5) feeds
// GPIO15 from the LOLIN D32's /5V (micro-USB VBUS, before the B5819) through
// R27 100k / R28 150k + C17 100 nF: USB present -> ~3.0 V (HIGH), absent ->
// 0 V via R28. VBAT is on GPIO35 (onboard 1:2 divider) as on every board.
// On v3 - v4.4 boards GPIO15 is the native touch pad (T3), so the whole
// feature is behind the per-device admin setting `chargeSense` (default OFF)
// AND only while touchInput is digital (GPIO34): it never reads GPIO15 as a
// charge sense while GPIO15 is the capacitive touch pad, and with charge
// sense active the firmware never touchRead()s GPIO15.
//
// Behaviour (Zvika 2026-12-08): while on the charger the light keeps ALL its
// normal functionality; the only change is that the LEDs indicate charging /
// charged (no OLED change). LED priority (main.cpp applyLeds()):
//   1. a tale is playing: the playback rainbow wins;
//   2. the yellow lamp is on: its level stays; CHARGING adds a slow sine
//      breathing AROUND the level (chargeLampPulse()), CHARGED = constant level;
//   3. otherwise (lamp off, idle): CHARGING = amber breathing, CHARGED = dim
//      green, constant.
// An idle light normally deep-sleeps; while USB is present it stays awake
// instead ("dormant", main.cpp) so the indication can show, and the hourly /
// 02:00 syncs run from loop() at the time the sleep plan would have woken it.
#pragma once
#include <stdint.h>

enum ChargeState : uint8_t {
  CHG_ON_BATTERY = 0,   // USB absent (or charge sense off)
  CHG_CHARGING   = 1,   // USB present, VBAT below the full line or still rising
  CHG_CHARGED    = 2,   // USB present, VBAT >= full line, steady for fullHoldMs
};
const char *chargeStateName(uint8_t s);   // "on_battery" | "charging" | "charged" (also the deviceState ?charge= value)

struct ChargeCfg {
  uint32_t usbDebounceMs  = 200;      // GPIO15 must hold a new level this long
  uint16_t fullMv         = 4150;     // VBAT (filtered) at / above this ...
  uint32_t fullHoldMs     = 180000;   // ... for 3 min, without rising, = CHARGED
  uint16_t riseMv         = 15;       // a rise of more than this over the hold restarts it ("still rising")
  uint16_t rechargeMv     = 4080;     // CHARGED -> CHARGING below this (hysteresis: 70 mV under fullMv) ...
  uint32_t rechargeHoldMs = 60000;    // ... for 1 min (the TP4054 restarts at ~4.05 V)
};

// The state machine. Feed the raw GPIO15 level as often as you like (every
// loop) and a VBAT reading every few seconds. Times are millis(), wrap-safe.
class ChargeTracker {
 public:
  void begin(const ChargeCfg &cfg, bool usbRaw, uint32_t nowMs);   // usbRaw = a settled boot read (trusted at once)
  // true when the debounced USB level changed (state() changed with it).
  bool feedUsb(bool usbRaw, uint32_t nowMs);
  // true when state() changed (CHARGING <-> CHARGED). Ignored while USB is absent.
  bool feedVbat(uint16_t mv, uint32_t nowMs);
  ChargeState state() const { return _state; }
  bool usb() const { return _usb; }
  uint16_t filteredMv() const { return _filt; }   // 0 = no reading yet
 private:
  void toCharging();
  ChargeCfg _cfg;
  ChargeState _state = CHG_ON_BATTERY;
  bool     _usb = false, _rawLast = false;
  uint32_t _rawSince = 0;
  uint16_t _filt = 0;
  uint32_t _fullSince = 0, _lowSince = 0;
  bool     _fullRun = false, _lowRun = false;
  uint16_t _fullRef = 0;
};

// The lamp's CHARGING pulse range for level i of an ascending level table
// (the PWM values LAMP_LEVEL_PWM_1..N, before the brightness %): 20 % of the
// gap to the neighbouring level on each side; the lowest level goes down to
// L1 x 0.8, the top level up to min(Ltop x 1.2, capPwm). Same units as the
// table. Zvika's example 30/80/150 -> 24..40, 70..94, 136..180.
struct LampPulse { float low, high; };
LampPulse chargeLampPulse(const float *levels, int n, int i, float capPwm);
// The cap for the top level: never brighter than the top level at 100 %
// brightness (today's maximum strip current), i.e. topPwm x 100 / pct.
float chargeLampCapPwm(float topPwm, uint8_t brightnessPct);

// Sine breathing between lo and hi (any units) with period periodMs, phased
// so that elapsed 0 gives `start` (clamped into lo..hi) and the curve rises
// from there: the pulse begins exactly at the lamp's own level (no jump).
float breatheValue(float lo, float hi, float start, uint32_t periodMs, uint32_t elapsedMs);

// ── Deep-sleep wake layout (the ESP32 has ONE ext0 pin and ONE ext1 mask
// with a single mode, both already used: ext0 = GPIO34 press (HIGH), ext1 =
// knob GPIO39 ALL_LOW). For a USB plug-in wake (GPIO15 HIGH):
//   din armed on its PRESS -> CHGW_SWAP: ext1 ANY_HIGH {GPIO34, GPIO15},
//                             ext0 = knob GPIO39 LOW
//   din not armed (chatter cap) -> CHGW_USB_EXT0: ext0 = GPIO15 HIGH, ext1 knob as before
//   din armed on its RELEASE (held at sleep entry) -> CHGW_NONE: no USB wake
//                             this sleep (knob + release + timer as before)
enum ChgWakeLayout : uint8_t { CHGW_NONE = 0, CHGW_SWAP = 1, CHGW_USB_EXT0 = 2 };
// dinArm: digital_input.h DinArm (0 press / 1 release / 2 none).
ChgWakeLayout chgPlanWakeLayout(bool chargeActive, bool usbLowNow, bool falseWakeCap, uint8_t dinArm);

// Wake cause as the rest of setup() knows it (ext0 = digital input, ext1 =
// knob), from the raw cause + the layout armed for that sleep. Causes use
// the esp_sleep_wakeup_cause_t numbers (EXT0 2, EXT1 3, TIMER 4).
enum ChgWakeKind : uint8_t { CHGWK_OTHER = 0, CHGWK_DIN, CHGWK_KNOB, CHGWK_USB };
ChgWakeKind chgClassifyWake(uint8_t layout, int rawCause, uint64_t ext1Status, int dinPin, int usbPin);

// Divider self-test (boot, charge sense on): GPIO15 read with the internal
// pull-down, then the pull-up, ~0.5 ms each. The 100 nF on a v4.5 board holds
// the node (tau ~4.5 ms), so both reads agree; an open pin (v3 board touch
// wire, nothing fitted) follows the pull: LOW then HIGH -> no divider.
bool chgDividerPresent(bool readWithPullDown, bool readWithPullUp);
