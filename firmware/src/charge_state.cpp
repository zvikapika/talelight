// charge_state.cpp -- FW 3.7.62, see charge_state.h. Pure: no Arduino.
#include "charge_state.h"
#include <math.h>

const char *chargeStateName(uint8_t s) {
  switch (s) {
    case CHG_CHARGING: return "charging";
    case CHG_CHARGED:  return "charged";
    default:           return "on_battery";
  }
}

void ChargeTracker::begin(const ChargeCfg &cfg, bool usbRaw, uint32_t nowMs) {
  _cfg = cfg;
  _usb = usbRaw;
  _rawLast = usbRaw;
  _rawSince = nowMs;
  _filt = 0;
  _fullRun = _lowRun = false;
  _state = usbRaw ? CHG_CHARGING : CHG_ON_BATTERY;
}

void ChargeTracker::toCharging() {
  _state = CHG_CHARGING;
  _fullRun = false;
  _lowRun = false;
}

bool ChargeTracker::feedUsb(bool usbRaw, uint32_t nowMs) {
  if (usbRaw != _rawLast) { _rawLast = usbRaw; _rawSince = nowMs; }
  if (usbRaw == _usb || (uint32_t)(nowMs - _rawSince) < _cfg.usbDebounceMs) return false;
  _usb = usbRaw;
  if (_usb) toCharging();
  else { _state = CHG_ON_BATTERY; _fullRun = _lowRun = false; }
  return true;
}

bool ChargeTracker::feedVbat(uint16_t mv, uint32_t nowMs) {
  if (mv == 0) return false;   // no reading
  // EMA, 1/4 per sample (one sample every few seconds): smooths ADC noise and
  // the step a charge-current change makes, without hiding a real trend.
  _filt = _filt == 0 ? mv : (uint16_t)(((uint32_t)_filt * 3 + mv + 2) / 4);
  if (!_usb) return false;
  const uint16_t f = _filt;
  if (_state == CHG_CHARGING) {
    if (f < _cfg.fullMv) { _fullRun = false; return false; }
    if (!_fullRun || f > (uint16_t)(_fullRef + _cfg.riseMv)) {   // first time at the line, or still rising
      _fullRun = true; _fullSince = nowMs; _fullRef = f;
      return false;
    }
    if ((uint32_t)(nowMs - _fullSince) >= _cfg.fullHoldMs) {
      _state = CHG_CHARGED;
      _lowRun = false;
      return true;
    }
    return false;
  }
  if (_state == CHG_CHARGED) {
    if (f >= _cfg.rechargeMv) { _lowRun = false; return false; }
    if (!_lowRun) { _lowRun = true; _lowSince = nowMs; return false; }
    if ((uint32_t)(nowMs - _lowSince) >= _cfg.rechargeHoldMs) { toCharging(); return true; }
  }
  return false;
}

LampPulse chargeLampPulse(const float *L, int n, int i, float capPwm) {
  LampPulse p = {0, 0};
  if (!L || n <= 0 || i < 0 || i >= n) return p;
  const float li = L[i];
  if (n == 1) {
    p.low = li * 0.8f;
    p.high = li * 1.2f;
  } else if (i == 0) {
    p.low = li * 0.8f;
    p.high = li + (L[1] - li) * 0.2f;
  } else if (i == n - 1) {
    p.low = li - (li - L[i - 1]) * 0.2f;
    p.high = li * 1.2f;
  } else {
    p.low = li - (li - L[i - 1]) * 0.2f;
    p.high = li + (L[i + 1] - li) * 0.2f;
  }
  if (capPwm > 0 && p.high > capPwm) p.high = capPwm;
  if (p.high < li) p.high = li;   // a cap below the level itself: never above it, never below
  return p;
}

float chargeLampCapPwm(float topPwm, uint8_t brightnessPct) {
  if (brightnessPct == 0) return topPwm;
  return topPwm * 100.0f / (float)brightnessPct;
}

float breatheValue(float lo, float hi, float start, uint32_t periodMs, uint32_t elapsedMs) {
  if (periodMs == 0 || hi <= lo) return lo;
  float s0 = (start - lo) / (hi - lo);
  if (s0 < 0) s0 = 0;
  if (s0 > 1) s0 = 1;
  // v(theta) = lo + (hi - lo) * (1 - cos theta) / 2, rising on 0..pi.
  const float twoPi = 6.28318530718f;
  const float theta0 = acosf(1.0f - 2.0f * s0);
  const float theta = theta0 + twoPi * (float)(elapsedMs % periodMs) / (float)periodMs;
  return lo + (hi - lo) * 0.5f * (1.0f - cosf(theta));
}

ChgWakeLayout chgPlanWakeLayout(bool chargeActive, bool usbLowNow, bool falseWakeCap, uint8_t dinArm) {
  if (!chargeActive || !usbLowNow || falseWakeCap) return CHGW_NONE;
  if (dinArm == 0) return CHGW_SWAP;       // DIN_ARM_PRESS
  if (dinArm == 2) return CHGW_USB_EXT0;   // DIN_ARM_NONE: ext0 is free
  return CHGW_NONE;                        // DIN_ARM_RELEASE owns ext0
}

ChgWakeKind chgClassifyWake(uint8_t layout, int rawCause, uint64_t ext1Status, int dinPin, int usbPin) {
  const int kExt0 = 2, kExt1 = 3;
  if (layout == CHGW_SWAP) {
    if (rawCause == kExt0) return CHGWK_KNOB;
    if (rawCause == kExt1) {
      if (ext1Status & (1ULL << dinPin)) return CHGWK_DIN;   // a press wins over a plug-in at the same instant
      if (ext1Status & (1ULL << usbPin)) return CHGWK_USB;
      return CHGWK_DIN;   // no status bit (should not happen): the input path re-checks the pin itself
    }
    return CHGWK_OTHER;
  }
  if (layout == CHGW_USB_EXT0) {
    if (rawCause == kExt0) return CHGWK_USB;
    if (rawCause == kExt1) return CHGWK_KNOB;
    return CHGWK_OTHER;
  }
  if (rawCause == kExt0) return CHGWK_DIN;
  if (rawCause == kExt1) return CHGWK_KNOB;
  return CHGWK_OTHER;
}

bool chgDividerPresent(bool readWithPullDown, bool readWithPullUp) {
  return readWithPullDown == readWithPullUp;
}
