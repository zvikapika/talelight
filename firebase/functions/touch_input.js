'use strict';
// The light's touch INPUT, chosen per device in the admin console (FW 3.7.34;
// simplified in FW 3.7.39, Zvika 2026-11-30).
//
// Stored at tale-light/<deviceId>/config/touchInput and sent to the light in
// the deviceState config (always all three keys, so FW 3.7.34-3.7.38, which
// still read the level / debounce, behave the same as 3.7.39):
//   touchInput         'digital' (DEFAULT since 3.7.39 for a device with no
//                      stored value: the external TTP223 touch module, OUT ->
//                      GPIO34 (J10 pin 3), GND, VCC from the always-on 3V3)
//                      | 'capacitive' (the built-in touch pad on GPIO15; the
//                      only input before 3.7.34, and the default until 3.7.38).
//                      Only devices with NO stored value get the default; an
//                      explicit stored value is kept.
//   digitalActiveLevel always 'high' (3.7.39: FIXED, not settable any more --
//                      3.7.34 'high', 3.7.35 'low', 3.7.36-3.7.38 default 'high'
//                      with an admin selector). The TTP223 as-is (pads A/B
//                      open): active-high push-pull. NO pull-up on GPIO34
//                      (v4.2: SW34 open or DN; v3: remove R9, else 0.33 mA idle).
//   digitalDebounceMs  always 30 (3.7.39: fixed in firmware).
// A stored digitalActiveLevel / digitalDebounceMs (3.7.34-3.7.38 admin) is
// ignored, and removed by the next touchInput save.
// The sensitivity (touchPressDropPct) only matters when it is 'capacitive'.
// Firmware older than 3.7.34 ignores these keys (it filters unknown ones).
// Admin-only (talelightSetDeviceConfig): owners can't change it.
const TOUCH_INPUTS = ['capacitive', 'digital'];
const DEBOUNCE_DEFAULT_MS = 30;          // firmware kDinDebounceDefaultMs (fixed)
const TOUCH_INPUT_DEFAULT = 'digital';   // 3.7.39 (until 3.7.38: 'capacitive')
const ACTIVE_LEVEL = 'high';             // 3.7.39: fixed (firmware kDinActiveHigh = true)

// Request body -> { ok, updates, error }. null = reset to the default (removes
// the key). digitalActiveLevel / digitalDebounceMs in a body (a page cached
// from <= 3.7.38) are ignored; a touchInput save also removes their stored
// copies.
function validateTouchInputBody(body) {
  body = body || {};
  const updates = {};
  if (Object.prototype.hasOwnProperty.call(body, 'touchInput')) {
    const v = body.touchInput;
    if (v !== null && !TOUCH_INPUTS.includes(v)) return { ok: false, error: 'Invalid touchInput (capacitive|digital)' };
    updates.touchInput = v;
    updates.digitalActiveLevel = null;
    updates.digitalDebounceMs = null;
  }
  return { ok: true, updates };
}

function touchInputFieldsPresent(body) {
  body = body || {};
  return Object.prototype.hasOwnProperty.call(body, 'touchInput');
}

// Stored config (maybe missing / junk) -> what the light and the admin UI get.
function storedTouchInput(cfg) {
  cfg = cfg || {};
  const touchInput = TOUCH_INPUTS.includes(cfg.touchInput) ? cfg.touchInput : TOUCH_INPUT_DEFAULT;
  return { touchInput, digitalActiveLevel: ACTIVE_LEVEL, digitalDebounceMs: DEBOUNCE_DEFAULT_MS };
}

// true when the device has an explicit stored touchInput (admin label).
function touchInputIsStored(cfg) {
  return !!cfg && TOUCH_INPUTS.includes(cfg.touchInput);
}

module.exports = {
  TOUCH_INPUTS, DEBOUNCE_DEFAULT_MS, TOUCH_INPUT_DEFAULT, ACTIVE_LEVEL,
  validateTouchInputBody, touchInputFieldsPresent, storedTouchInput, touchInputIsStored,
};
