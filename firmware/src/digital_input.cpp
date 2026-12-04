// digital_input.cpp -- see digital_input.h (pure, native-tested).
#include "digital_input.h"

bool tinCfgEqual(const TouchInputCfg &a, const TouchInputCfg &b) {
  return a.mode == b.mode && a.activeHigh == b.activeHigh && a.debounceMs == b.debounceMs;
}

bool tinCfgNeedsReinit(const TouchInputCfg &from, const TouchInputCfg &to) {
  if (from.mode != to.mode) return true;
  return to.mode == TIN_DIGITAL && from.activeHigh != to.activeHigh;
}

uint16_t dinClampDebounce(int32_t ms) {
  if (ms <= 0) return kDinDebounceDefaultMs;
  if (ms < kDinDebounceMinMs) return kDinDebounceMinMs;
  if (ms > kDinDebounceMaxMs) return kDinDebounceMaxMs;
  return (uint16_t)ms;
}

static const uint32_t kPackMarker = 0x80u;   // bit 7 of the mode byte

uint32_t tinCfgPack(const TouchInputCfg &c) {
  return (uint32_t)(c.mode & 0x7F) | kPackMarker | ((uint32_t)(c.activeHigh ? 1 : 0) << 8) |
         ((uint32_t)dinClampDebounce(c.debounceMs) << 16);
}

bool tinCfgUnpack(uint32_t v, TouchInputCfg *out) {
  if (!(v & kPackMarker)) return false;
  const uint8_t mode = (uint8_t)(v & 0x7F);
  if (mode != TIN_CAPACITIVE && mode != TIN_DIGITAL) return false;
  TouchInputCfg c;
  c.mode = mode;
  c.activeHigh = ((v >> 8) & 1) != 0;
  c.debounceMs = dinClampDebounce((int32_t)(v >> 16));
  if (out) *out = c;
  return true;
}

const char *tinModeName(uint8_t mode) { return mode == TIN_DIGITAL ? "digital" : "capacitive"; }

TouchInputCfg tinNormalize(const TouchInputCfg &in) {
  TouchInputCfg c;
  c.mode = in.mode == TIN_DIGITAL ? TIN_DIGITAL : TIN_CAPACITIVE;
  c.activeHigh = kDinActiveHigh;
  c.debounceMs = kDinDebounceDefaultMs;
  return c;
}

TouchInputCfg tinFactoryDefault() {
  TouchInputCfg c;
  c.mode = TIN_DIGITAL;
  return tinNormalize(c);
}

TouchInputCfg tinBootCfg(uint32_t nvsPacked, bool touchpadWake) {
  TouchInputCfg c;
  if (tinCfgUnpack(nvsPacked, &c)) return tinNormalize(c);   // a stored LOW copy (3.7.35, or an admin LOW) -> HIGH
  c = tinFactoryDefault();
  if (touchpadWake) c.mode = TIN_CAPACITIVE;
  return c;
}

void DigitalDebouncer::begin(bool activeHigh, uint16_t debounceMs, bool startPressed, uint32_t nowMs) {
  _activeHigh = activeHigh;
  _db = debounceMs;
  _pressed = startPressed;
  _pending = false;
  _since = nowMs;
  _edgeMs = nowMs;
}

int8_t DigitalDebouncer::update(bool rawLevel, uint32_t nowMs) {
  const bool act = rawLevel == _activeHigh;
  if (act == _pressed) { _pending = false; return 0; }
  if (!_pending) { _pending = true; _since = nowMs; }
  if ((uint32_t)(nowMs - _since) < _db) return 0;
  _pending = false;
  _pressed = act;
  _edgeMs = nowMs;
  return act ? 1 : -1;
}

DinBoot dinClassifyBoot(bool ext0Wake, bool stableActive) {
  if (ext0Wake) return stableActive ? DIN_BOOT_WAKE_HELD : DIN_BOOT_WAKE_TAP;
  return stableActive ? DIN_BOOT_HELD : DIN_BOOT_IDLE;
}

const char *dinBootName(uint8_t b) {
  switch (b) {
    case DIN_BOOT_IDLE: return "idle";
    case DIN_BOOT_HELD: return "held";
    case DIN_BOOT_WAKE_HELD: return "wake_held";
    case DIN_BOOT_WAKE_TAP: return "wake_tap";
    default: return "?";
  }
}

TinWakePlan tinPlanSleepWake(const TouchInputCfg &c, bool activeSeen, bool releaseAllowed) {
  TinWakePlan p{false, false, 0, false, DIN_ARM_NONE};
  if (c.mode != TIN_DIGITAL) { p.touchPad = true; return p; }
  if (!activeSeen) {
    p.ext0 = true;
    p.ext0Level = c.activeHigh ? 1 : 0;   // the active level: a press wakes it
    p.arm = DIN_ARM_PRESS;
  } else if (releaseAllowed) {
    p.ext0 = true;
    p.ext0Level = c.activeHigh ? 0 : 1;   // 3.7.57: the level the line is NOT at = wake on the release
    p.arm = DIN_ARM_RELEASE;
  } else {
    p.ext0Skipped = true;                 // chatter cap: knob / timer only
    p.ext0Level = c.activeHigh ? 1 : 0;
  }
  return p;
}

const char *dinArmName(uint8_t arm) {
  return arm == DIN_ARM_PRESS ? "press" : arm == DIN_ARM_RELEASE ? "release" : "none";
}

bool dinIsReleaseWake(bool ext0Wake, uint8_t lastArm, bool activeNow) {
  return ext0Wake && lastArm == DIN_ARM_RELEASE && !activeNow;
}

uint32_t dinResumeSleepSecs(int64_t plannedWakeS, int64_t nowS) {
  int64_t d = plannedWakeS - nowS;
  if (d < 1) d = 1;
  if (d > 86400) d = 86400;
  return (uint32_t)d;
}
