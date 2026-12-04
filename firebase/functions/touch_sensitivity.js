'use strict';
// Touch sensitivity (FW 3.7.24 slider; FW 3.7.25 stores the PHYSICAL value).
//
// Stored at tale-light/<deviceId>/config/touchPressDropPct and sent to the
// light in the deviceState config under the same name:
//   unit    = % of the light's untouched (calibrated/tracked) touch baseline
//             that a reading must drop by before an AWAKE tap counts
//             (relative, NOT raw touchRead counts: the untouched level
//             differs per unit/enclosure and moves with the rail state)
//   range   = 4.0 .. 25.0, 0.1 % steps (firmware/include/touch_logic.h
//             kTouchSensMinPct / kTouchSensMaxPct: below 4 % post-sync level
//             shifts become taps; above 25 % the calibration itself calls a
//             pad unusable). The light also never goes below its own
//             calibrated noise floor (6 x noise), and clamps the range again.
//   default = absent/null = the light's own default, which depends on its
//             firmware: 4.0 % from FW 3.7.27 (TOUCH_AWAKE_DEFAULT_DROP_X10),
//             10 % of the baseline (or the noise floor) up to 3.7.26 (the
//             3.7.23 behaviour). The web UI picks the right one from the
//             light's reported fwVersion (public/touch_sensitivity_ui.js
//             defaultPct()); null is sent to the light unchanged.
// Awake taps only (any lamp state); the deep-sleep wake threshold is not
// affected. The SLIDER positions live only in the UI
// (public/touch_sensitivity_ui.js), so they can change without touching
// stored values.
//
// FW 3.7.24 stored/received a 1..9 LEVEL in config/touchSensitivity. Its
// firmware turned level L into a drop of d0 x scale[L-1] / 100, i.e. (with
// the calibrated 10 % floor) exactly LEGACY_DROP_PCT[L-1] %. That table is
// frozen here for three jobs only: migrating stored levels, accepting a level
// from a still-cached old web page, and the compat copy `touchSensitivity`
// (nearest level) that deviceState keeps sending so a light still on 3.7.24
// follows the owner's choice (3.7.24 filters unknown keys and keeps its last
// level when touchSensitivity is missing, so it would otherwise silently
// ignore new settings). 3.7.25 uses touchPressDropPct whenever it is a
// number and ignores the level then. Drop the compat copy once no light
// runs 3.7.24.
const TOUCH_DROP_MIN_PCT = 4.0;
const TOUCH_DROP_MAX_PCT = 25.0;
const TOUCH_DROP_DEFAULT_PCT = 4.0;          // what null means on FW >= 3.7.27
const TOUCH_DROP_LEGACY_DEFAULT_PCT = 10.0;  // ... and on FW <= 3.7.26 (typical, non-noisy light)

const LEGACY_LEVEL_DEFAULT = 5;
const LEGACY_DROP_PCT = [20.0, 17.0, 14.5, 12.0, 10.0, 8.5, 7.0, 5.5, 4.0];   // level 1..9 (frozen, FW 3.7.24)

// Request value -> { ok, value }: value is the number to store (0.1 %
// steps) or null (= reset to default). ok=false: reject with 400.
function validateTouchPressDropPct(v) {
  if (v === null) return { ok: true, value: null };
  if (v === undefined || v === '' || typeof v === 'boolean' || typeof v === 'object') return { ok: false };
  const n = Number(v);
  if (!Number.isFinite(n)) return { ok: false };
  const r = Math.round(n * 10) / 10;
  if (r < TOUCH_DROP_MIN_PCT || r > TOUCH_DROP_MAX_PCT) return { ok: false };
  return { ok: true, value: r };
}

// Stored value (maybe missing / junk / out of range from an older write) ->
// what the light gets: a number in range, or null (default).
function touchPressDropOrNull(v) {
  if (v === null || v === undefined || typeof v === 'boolean' || v === '' || typeof v === 'object') return null;
  const n = Number(v);
  if (!Number.isFinite(n) || n <= 0) return null;
  const r = Math.round(n * 10) / 10;
  return Math.max(TOUCH_DROP_MIN_PCT, Math.min(TOUCH_DROP_MAX_PCT, r));
}

// 3.7.24 level -> physical value to store (null = default). Junk -> undefined.
function legacyLevelToDropPct(level) {
  if (level === null || level === undefined || typeof level === 'boolean' || level === '' ||
      typeof level === 'object') return undefined;
  const n = Number(level);
  if (!Number.isFinite(n)) return undefined;
  const lv = Math.max(1, Math.min(9, Math.round(n)));     // 3.7.24 server clamp
  if (lv === LEGACY_LEVEL_DEFAULT) return null;
  return LEGACY_DROP_PCT[lv - 1];
}

// Physical value -> the nearest 3.7.24 level (compat copy for 3.7.24 lights).
function dropPctToLegacyLevel(pct) {
  const p = touchPressDropOrNull(pct);
  if (p === null) return LEGACY_LEVEL_DEFAULT;
  let best = LEGACY_LEVEL_DEFAULT, bestD = Infinity;
  LEGACY_DROP_PCT.forEach((d, i) => {
    const dist = Math.abs(d - p);
    if (dist < bestD - 1e-9) { bestD = dist; best = i + 1; }
  });
  return best;
}

// The value a stored config means: touchPressDropPct, else (a config not yet
// migrated) its 3.7.24 level converted, else null (default).
function storedTouchPressDropPct(cfg) {
  cfg = cfg || {};
  if (cfg.touchPressDropPct !== undefined && cfg.touchPressDropPct !== null) return touchPressDropOrNull(cfg.touchPressDropPct);
  const legacy = legacyLevelToDropPct(cfg.touchSensitivity);
  return legacy === undefined ? null : legacy;
}

module.exports = {
  TOUCH_DROP_MIN_PCT, TOUCH_DROP_MAX_PCT, TOUCH_DROP_DEFAULT_PCT, TOUCH_DROP_LEGACY_DEFAULT_PCT,
  LEGACY_LEVEL_DEFAULT, LEGACY_DROP_PCT,
  validateTouchPressDropPct, touchPressDropOrNull, legacyLevelToDropPct, dropPctToLegacyLevel,
  storedTouchPressDropPct,
};
