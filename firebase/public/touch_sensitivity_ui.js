// TaleLight "Touch sensitivity" slider <-> stored physical value (FW 3.7.25).
//
// THE ONLY place that defines the slider's positions. The server and the
// light store/use the PHYSICAL value only:
//   config/touchPressDropPct = % of the light's untouched touch baseline a
//   reading must drop by before an awake tap counts (float, 0.1 % steps,
//   4.0 .. 25.0; null/absent = the light's own default). Bigger drop = LESS
//   sensitive.
// What null means depends on the firmware the light runs (defaultPct()):
//   FW >= 3.7.27: 4.0 % (TOUCH_AWAKE_DEFAULT_DROP_X10 40) = the most
//                 sensitive step, which is also the firmware's lower clamp;
//   FW <  3.7.27: 10.0 % (the calibrated default up to 3.7.26).
// The version is the one the light last reported (tale-light/<id>/fwVersion,
// written by checkUpdate before an OTA, so it lags one sync behind an
// update). An unknown version is treated as the current firmware (4.0 %).
// To change the slider's range or granularity, edit STEPS_PCT below (any
// length, ordered from least to most sensitive, values inside 4..25; keep
// both defaults on a step). Stored values are never rewritten by such a
// change: the slider shows the nearest step, and a Save only sends
// touchPressDropPct when the owner actually moved the slider (changedPct()).
// Used by index.html (owner web app) and admin.html (admin console).
(function (g) {
  'use strict';
  // Position 1 (left, "Less") .. N (right, "More"). 9 steps = the 3.7.24
  // slider's exact thresholds, so nobody's light changed with 3.7.25.
  const STEPS_PCT = [20.0, 17.0, 14.5, 12.0, 10.0, 8.5, 7.0, 5.5, 4.0];
  const DEFAULT_PCT = 4.0;          // what null means on FW >= DEFAULT_FW
  const LEGACY_DEFAULT_PCT = 10.0;  // what null meant on FW < DEFAULT_FW (calibrated default)
  const DEFAULT_FW = '3.7.27';      // first firmware with the 4.0 % default
  const MIN_PCT = 4.0, MAX_PCT = 25.0;   // server-validated range (functions/touch_sensitivity.js)
  // 3.7.24 stored a level 1..9 (5 = default); its drop in % (frozen) -- only
  // for a config the server hasn't migrated yet.
  const LEGACY_LEVEL_PCT = [20.0, 17.0, 14.5, 12.0, null, 8.5, 7.0, 5.5, 4.0];

  function clampPct(p) { return Math.max(MIN_PCT, Math.min(MAX_PCT, Math.round(p * 10) / 10)); }

  // "3.7.26" -> [3, 7, 26]; anything else -> null.
  function parseFw(v) {
    const m = /^(\d+)\.(\d+)\.(\d+)$/.exec(String(v == null ? '' : v).trim());
    return m ? [Number(m[1]), Number(m[2]), Number(m[3])] : null;
  }

  // Reported firmware version (string; may be missing) -> what null means
  // on that light, in %.
  function defaultPct(fwVersion) {
    const v = parseFw(fwVersion), d = parseFw(DEFAULT_FW);
    if (!v) return DEFAULT_PCT;   // unknown: assume the current firmware
    for (let i = 0; i < 3; i++) {
      if (v[i] !== d[i]) return v[i] > d[i] ? DEFAULT_PCT : LEGACY_DEFAULT_PCT;
    }
    return DEFAULT_PCT;
  }

  // opts.defaultPct (from defaultPct(fw)) or, if absent, the current default.
  function defOf(opts) {
    const d = opts ? opts.defaultPct : undefined;
    return (d !== undefined && d !== null && Number.isFinite(Number(d))) ? Number(d) : DEFAULT_PCT;
  }

  // Stored config -> physical value (number) or null (default).
  function storedPct(cfg) {
    if (!cfg) return null;
    const v = cfg.touchPressDropPct;
    if (v !== undefined && v !== null && v !== '' && Number.isFinite(Number(v)) && Number(v) > 0) return clampPct(Number(v));
    const lv = Number(cfg.touchSensitivity);
    if (Number.isFinite(lv) && cfg.touchSensitivity !== null && cfg.touchSensitivity !== undefined && cfg.touchSensitivity !== '') {
      return LEGACY_LEVEL_PCT[Math.max(1, Math.min(9, Math.round(lv))) - 1];
    }
    return null;
  }

  // Physical value (null = the light's default) -> nearest slider position
  // 1..N. opts.defaultPct = what null means on this light (defaultPct(fw)).
  function pctToPosition(pct, opts) {
    const p = (pct === null || pct === undefined) ? defOf(opts) : Number(pct);
    let best = 1, bestD = Infinity;
    STEPS_PCT.forEach((s, i) => { const d = Math.abs(s - p); if (d < bestD - 1e-9) { bestD = d; best = i + 1; } });
    return best;
  }

  // Slider position -> the physical value to store (a step: never < MIN_PCT).
  function positionToPct(pos) {
    const i = Math.max(1, Math.min(STEPS_PCT.length, Math.round(Number(pos)))) - 1;
    return STEPS_PCT[i];
  }

  // Slider label, e.g. "9 (default)", "7"; with showPct: "7 · 7.0 %".
  // opts.defaultPct = what null means on this light (defaultPct(fw)).
  function label(pos, opts) {
    const pct = positionToPct(pos);
    let s = String(Math.round(Number(pos)));
    if (opts && opts.showPct) s += ' · ' + pct.toFixed(1) + ' %';
    if (pct === defOf(opts)) s += ' (default)';
    return s;
  }

  // What to send on Save: undefined = leave the stored value alone (the
  // slider wasn't moved off the position it was loaded at), else the
  // physical value of the new position. The default step sends its value
  // (4.0 on 3.7.27+) like any other step, never null.
  function changedPct(loadedPos, currentPos) {
    if (Number(loadedPos) === Number(currentPos)) return undefined;
    return positionToPct(currentPos);
  }

  g.TouchSensUI = {
    STEPS_PCT, DEFAULT_PCT, LEGACY_DEFAULT_PCT, DEFAULT_FW, MIN_PCT, MAX_PCT,
    positions: () => STEPS_PCT.length,
    defaultPct, storedPct, pctToPosition, positionToPct, label, changedPct,
  };
})(typeof window !== 'undefined' ? window : globalThis);
