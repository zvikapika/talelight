'use strict';
// FW 3.7.25: touch sensitivity is stored as the PHYSICAL awake press drop
// (touchPressDropPct, % of the untouched baseline). Server validation, the
// 3.7.24-level migration/compat, and the UI's position<->value table.
const test = require('node:test');
const assert = require('node:assert');
const path = require('path');
const ts = require('../touch_sensitivity');
require(path.join(__dirname, '../../public/touch_sensitivity_ui.js'));   // sets globalThis.TouchSensUI
const ui = globalThis.TouchSensUI;

test('range matches the firmware (touch_logic.h kTouchSensMinPct/MaxPct)', () => {
  assert.strictEqual(ts.TOUCH_DROP_MIN_PCT, 4);
  assert.strictEqual(ts.TOUCH_DROP_MAX_PCT, 25);
  assert.strictEqual(ui.MIN_PCT, ts.TOUCH_DROP_MIN_PCT);
  assert.strictEqual(ui.MAX_PCT, ts.TOUCH_DROP_MAX_PCT);
  assert.strictEqual(ui.DEFAULT_PCT, ts.TOUCH_DROP_DEFAULT_PCT);
  assert.strictEqual(ui.LEGACY_DEFAULT_PCT, ts.TOUCH_DROP_LEGACY_DEFAULT_PCT);
  assert.strictEqual(ui.DEFAULT_PCT, 4);            // constants.h TOUCH_AWAKE_DEFAULT_DROP_X10 40 (FW 3.7.27)
  assert.strictEqual(ui.LEGACY_DEFAULT_PCT, 10);    // TOUCH_CAL_PRESS_PCT, the default up to 3.7.26
  assert.strictEqual(ui.DEFAULT_PCT, ui.MIN_PCT);   // the new default is the firmware's lower clamp
});

test('UI: what null means follows the reported firmware (3.7.27 = 4.0 %)', () => {
  for (const fw of ['3.7.27', '3.7.28', '3.8.0', '4.0.0', '3.10.1', ' 3.7.27 ']) assert.strictEqual(ui.defaultPct(fw), 4, fw);
  for (const fw of ['3.7.26', '3.7.25', '3.7.24', '3.7.9', '3.6.99', '2.9.0']) assert.strictEqual(ui.defaultPct(fw), 10, fw);
  for (const fw of [null, undefined, '', 'x', '3.7', '3.7.27-rc1']) assert.strictEqual(ui.defaultPct(fw), 4, String(fw));   // unknown = current
  // Both defaults sit exactly on a step, so "(default)" always lands on one.
  assert.ok(ui.STEPS_PCT.includes(ui.DEFAULT_PCT));
  assert.ok(ui.STEPS_PCT.includes(ui.LEGACY_DEFAULT_PCT));
});

test('UI: the four acceptance cases (unset, 4.0, 10, old firmware)', () => {
  const N = ui.positions();
  const opts = fw => ({ defaultPct: ui.defaultPct(fw) });
  const show = (cfg, fw) => { const pos = ui.pctToPosition(ui.storedPct(cfg), opts(fw)); return [pos, ui.label(pos, opts(fw))]; };
  // 1. FW 3.7.27, touchPressDropPct unset / null: the 4.0 % step, labelled default.
  assert.deepStrictEqual(show({}, '3.7.27'), [N, `${N} (default)`]);
  assert.deepStrictEqual(show({ touchPressDropPct: null }, '3.7.27'), [N, `${N} (default)`]);
  assert.strictEqual(ui.positionToPct(N), 4);
  assert.strictEqual(ui.label(N, { showPct: true, defaultPct: 4 }), `${N} · 4.0 % (default)`);
  assert.strictEqual(ui.changedPct(N, N), undefined);   // untouched: null stays null
  assert.strictEqual(ui.changedPct(5, N), 4);           // moved back onto the default step: exactly 4.0
  // 2. explicit 4.0 on 3.7.27: same step (it IS the default value).
  assert.deepStrictEqual(show({ touchPressDropPct: 4 }, '3.7.27'), [N, `${N} (default)`]);
  // 3. explicit 10 on 3.7.27: position 5, NOT the default any more.
  assert.deepStrictEqual(show({ touchPressDropPct: 10 }, '3.7.27'), [5, '5']);
  assert.strictEqual(ui.label(5, { showPct: true, defaultPct: 4 }), '5 · 10.0 %');
  // 4. old firmware (3.7.26 / 3.7.25), unset: its real 10 % default at position 5.
  assert.deepStrictEqual(show({}, '3.7.26'), [5, '5 (default)']);
  assert.deepStrictEqual(show({}, '3.7.25'), [5, '5 (default)']);
  assert.deepStrictEqual(show({ touchPressDropPct: 4 }, '3.7.26'), [N, `${N}`]);
  // No step writes below the firmware clamp.
  for (let p = 0; p <= N + 2; p++) assert.ok(ui.positionToPct(p) >= 4, `pos ${p}`);
  for (let a = 1; a <= N; a++) for (let b = 1; b <= N; b++) {
    const v = ui.changedPct(a, b);
    if (v !== undefined) assert.ok(v >= 4 && ts.validateTouchPressDropPct(v).ok);
  }
});

test('validate: in range, 0.1 % rounding, null = default', () => {
  assert.deepStrictEqual(ts.validateTouchPressDropPct(10), { ok: true, value: 10 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct('14.5'), { ok: true, value: 14.5 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct(8.549), { ok: true, value: 8.5 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct(4), { ok: true, value: 4 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct(25), { ok: true, value: 25 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct(3.96), { ok: true, value: 4 });
  assert.deepStrictEqual(ts.validateTouchPressDropPct(null), { ok: true, value: null });
});

test('validate: out of range / not a number -> rejected', () => {
  for (const v of [3.9, 0, -5, 25.1, 100, 1e9, 'abc', NaN, Infinity, undefined, '', true, {}, [1, 2]]) {
    assert.strictEqual(ts.validateTouchPressDropPct(v).ok, false, String(v));
  }
});

test('stored -> sent: clamped, junk/absent = null (default)', () => {
  assert.strictEqual(ts.touchPressDropOrNull(undefined), null);
  assert.strictEqual(ts.touchPressDropOrNull(null), null);
  assert.strictEqual(ts.touchPressDropOrNull('x'), null);
  assert.strictEqual(ts.touchPressDropOrNull(0), null);
  assert.strictEqual(ts.touchPressDropOrNull(-1), null);
  assert.strictEqual(ts.touchPressDropOrNull(2), 4);
  assert.strictEqual(ts.touchPressDropOrNull(40), 25);
  assert.strictEqual(ts.touchPressDropOrNull(11.34), 11.3);
});

test('3.7.24 level -> physical (frozen table, 5 = default)', () => {
  const want = [20, 17, 14.5, 12, null, 8.5, 7, 5.5, 4];
  for (let lv = 1; lv <= 9; lv++) assert.strictEqual(ts.legacyLevelToDropPct(lv), want[lv - 1], `level ${lv}`);
  assert.strictEqual(ts.legacyLevelToDropPct('7'), 7);
  assert.strictEqual(ts.legacyLevelToDropPct(0), 20);    // 3.7.24 server clamped 0 -> 1
  assert.strictEqual(ts.legacyLevelToDropPct(12), 4);    // ... and 12 -> 9
  for (const v of [undefined, null, '', 'x', true, {}]) assert.strictEqual(ts.legacyLevelToDropPct(v), undefined);
});

test('compat level for 3.7.24 lights: nearest level, round trip exact', () => {
  for (let lv = 1; lv <= 9; lv++) {
    const pct = ts.legacyLevelToDropPct(lv);
    assert.strictEqual(ts.dropPctToLegacyLevel(pct), lv);
  }
  assert.strictEqual(ts.dropPctToLegacyLevel(null), 5);
  assert.strictEqual(ts.dropPctToLegacyLevel(11.2), 4);   // 12 is nearer than 10
  assert.strictEqual(ts.dropPctToLegacyLevel(25), 1);
});

test('stored config -> effective value (unmigrated level still honoured)', () => {
  assert.strictEqual(ts.storedTouchPressDropPct({}), null);
  assert.strictEqual(ts.storedTouchPressDropPct(null), null);
  assert.strictEqual(ts.storedTouchPressDropPct({ touchPressDropPct: 8.5 }), 8.5);
  assert.strictEqual(ts.storedTouchPressDropPct({ touchSensitivity: 3 }), 14.5);
  assert.strictEqual(ts.storedTouchPressDropPct({ touchSensitivity: 5 }), null);
  assert.strictEqual(ts.storedTouchPressDropPct({ touchPressDropPct: 7, touchSensitivity: 1 }), 7);
});

test('UI: position <-> value is one table; nearest step; changes only when moved', () => {
  assert.strictEqual(ui.positions(), ui.STEPS_PCT.length);
  for (let p = 1; p <= ui.positions(); p++) {
    assert.strictEqual(ui.pctToPosition(ui.positionToPct(p)), p);
    const v = ui.positionToPct(p);
    assert.ok(v >= ui.MIN_PCT && v <= ui.MAX_PCT);
    assert.strictEqual(ts.validateTouchPressDropPct(v).ok, true);   // every step passes the server
  }
  for (let p = 2; p <= ui.positions(); p++) assert.ok(ui.positionToPct(p) < ui.positionToPct(p - 1));   // right = more sensitive
  assert.strictEqual(ui.pctToPosition(null), ui.pctToPosition(ui.DEFAULT_PCT));
  assert.strictEqual(ui.positionToPct(ui.pctToPosition(null)), 4);                        // no fw given = current firmware
  assert.strictEqual(ui.positionToPct(ui.pctToPosition(null, { defaultPct: 10 })), 10);
  assert.strictEqual(ui.pctToPosition(11.3), 4);    // off-step stored value -> nearest step (12.0)
  assert.strictEqual(ui.pctToPosition(99), 1);
  assert.strictEqual(ui.pctToPosition(0.5), ui.positions());
  assert.strictEqual(ui.changedPct(5, 5), undefined);   // untouched: stored value kept (null / 11.3 ...)
  assert.strictEqual(ui.changedPct(5, 7), 7);
  assert.strictEqual(ui.label(9), '9 (default)');
  assert.strictEqual(ui.label(5), '5');
  assert.strictEqual(ui.label(5, { defaultPct: 10 }), '5 (default)');
  assert.strictEqual(ui.label(9, { defaultPct: 10 }), '9');
  assert.strictEqual(ui.label(7), '7');
  assert.strictEqual(ui.label(3, { showPct: true }), '3 · 14.5 %');
  // 3.7.24 slider positions are unchanged: position N == level N (level 5 =
  // null = that firmware's 10 % default)
  for (let lv = 1; lv <= 9; lv++) {
    const pct = ts.legacyLevelToDropPct(lv);
    assert.strictEqual(ui.pctToPosition(pct, { defaultPct: ui.defaultPct('3.7.24') }), lv);
    assert.strictEqual(ui.storedPct({ touchSensitivity: lv }), pct);
  }
  assert.strictEqual(ui.storedPct({ touchPressDropPct: 8.5 }), 8.5);
  assert.strictEqual(ui.storedPct({}), null);
});
