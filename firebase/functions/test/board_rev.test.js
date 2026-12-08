'use strict';
// FW 3.7.63: the per-device "Board revision" (board_rev.js) -- the one admin
// hardware setting that amp gain, charge sense and (on v4.5) the digital touch
// input are derived from. Fixtures shared with the firmware's native tests:
// test_amp_gain (v44), test_charge_state (v45), test_digital_input /
// test_screen_rot (le43).
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const br = require('../board_rev');
const { deviceStateConfig } = require('../device_state_config');

const DEFAULTS = { brightnessPct: 40, volumePct: 50, oledTimeoutSec: 30, sleepTimeoutSec: 3600 };
const ds = cfg => deviceStateConfig(cfg, DEFAULTS);

test('mapping: le43 = 20 dB / no charge sense, v44 = 13 dB, v45 = 13 dB + charge sense + digital touch', () => {
  assert.deepStrictEqual(br.boardRevDerived('le43'), { ampGainDb: 20, chargeSense: false, forcesDigitalTouch: false });
  assert.deepStrictEqual(br.boardRevDerived('v44'), { ampGainDb: 13, chargeSense: false, forcesDigitalTouch: false });
  assert.deepStrictEqual(br.boardRevDerived('v45'), { ampGainDb: 13, chargeSense: true, forcesDigitalTouch: true });
  for (const rev of br.BOARD_REVS) {
    const c = ds({ boardRev: rev, touchInput: 'capacitive' });
    assert.strictEqual(c.boardRev, rev);
    assert.strictEqual(c.ampGainDb, br.boardRevDerived(rev).ampGainDb);
    assert.strictEqual(c.chargeSense, br.boardRevDerived(rev).chargeSense);
    assert.strictEqual(c.touchInput, rev === 'v45' ? 'digital' : 'capacitive');
  }
});

test('default le43 for the existing fleet (nothing stored) and junk; legacy keys map to their revision', () => {
  for (const cfg of [{}, null, { boardRev: 'v4.5' }, { boardRev: 45 }, { touchInput: 'capacitive' }]) {
    const c = ds(cfg);
    assert.strictEqual(c.boardRev, 'le43', JSON.stringify(cfg));
    assert.strictEqual(c.ampGainDb, 20);
    assert.strictEqual(c.chargeSense, false);
  }
  assert.strictEqual(ds({ touchInput: 'capacitive' }).touchInput, 'capacitive');   // the two field lights keep their pad
  assert.strictEqual(br.storedBoardRev({ ampGainDb: 13 }), 'v44');
  assert.strictEqual(br.storedBoardRev({ ampGainDb: 13, chargeSense: true }), 'v45');
  assert.strictEqual(br.storedBoardRev({ boardRev: 'le43', ampGainDb: 13 }), 'le43');   // a stored boardRev wins
  assert.strictEqual(br.boardRevIsStored({ ampGainDb: 13 }), false);
  assert.strictEqual(br.boardRevIsStored({ boardRev: 'v44' }), true);
});

test('admin step: admins only, validated; replaces ampGainDb / chargeSense; v45 resets touchInput', () => {
  assert.deepStrictEqual(br.boardRevUpdatesFor({ boardRev: 'v44' }, false), { ok: true, updates: {}, ignored: true });
  assert.deepStrictEqual(br.boardRevUpdatesFor({ volumePct: 3 }, true), { ok: true, updates: {}, ignored: false });
  assert.deepStrictEqual(br.boardRevUpdatesFor({ boardRev: 'v44' }, true),
    { ok: true, updates: { boardRev: 'v44', ampGainDb: null, chargeSense: null }, ignored: false });
  assert.deepStrictEqual(br.boardRevUpdatesFor({ boardRev: 'v45' }, true).updates,
    { boardRev: 'v45', ampGainDb: null, chargeSense: null, touchInput: null, digitalActiveLevel: null, digitalDebounceMs: null });
  assert.strictEqual(br.boardRevUpdatesFor({ boardRev: null }, true).updates.boardRev, null);
  for (const bad of ['v4.5', 'V45', 45, true, {}, '']) assert.strictEqual(br.boardRevUpdatesFor({ boardRev: bad }, true).ok, false);
});

test('touch input: capacitive only kept on a light that already has it, never on v4.5', () => {
  assert.strictEqual(br.touchInputConflict({}, undefined, 'v45'), null);
  assert.strictEqual(br.touchInputConflict({}, 'digital', undefined), null);
  assert.ok(br.touchInputConflict({}, 'capacitive', undefined));                        // a digital/new light
  assert.ok(br.touchInputConflict({ touchInput: 'digital' }, 'capacitive', undefined));
  assert.strictEqual(br.touchInputConflict({ touchInput: 'capacitive' }, 'capacitive', undefined), null);
  assert.ok(br.touchInputConflict({ touchInput: 'capacitive' }, 'capacitive', 'v45'));
  assert.ok(br.touchInputConflict({ touchInput: 'capacitive', boardRev: 'v45' }, 'capacitive', undefined));
  assert.strictEqual(br.touchInputConflict({ touchInput: 'capacitive', boardRev: 'v45' }, 'capacitive', 'le43'), null);
});

test('fixtures: the deviceState the firmware tests parse carries boardRev', () => {
  const hw = path.join(__dirname, '../../../firmware/test');
  const want = { 'test_amp_gain/fixture_deviceState_amp13.json': 'v44', 'test_charge_state/fixture_deviceState_charge.json': 'v45',
    'test_digital_input/fixture_deviceState_digital.json': 'le43', 'test_screen_rot/fixture_deviceState_rot180.json': 'le43' };
  for (const [f, rev] of Object.entries(want)) assert.strictEqual(JSON.parse(fs.readFileSync(path.join(hw, f), 'utf8')).config.boardRev, rev, f);
});

test('index.js + admin.html wiring', () => {
  const src = fs.readFileSync(path.join(__dirname, '../index.js'), 'utf8');
  assert.match(src, /boardRevUpdatesFor\(req\.body, isAdmin\)/);
  assert.match(src, /touchInputConflict\(cur, touchUpdate, br\.updates\.boardRev\)/);
  assert.match(src, /boardRev: storedBoardRev\(cfg\)/);
  const adminHtml = fs.readFileSync(path.join(__dirname, '../../public/admin.html'), 'utf8');
  for (const s of ['<b>Board revision</b>', "['le43', 'up to v4.3'], ['v44', 'v4.4'], ['v45', 'v4.5']",
    'Printed on the board: AudioApp 4.x.', "const showTouch = d.touchInput === 'capacitive';"]) assert.ok(adminHtml.includes(s), s);
  for (const gone of ['<b>Amplifier gain</b>', '<b>Charge sense</b>', 'm-amp', 'm-chg']) assert.ok(!adminHtml.includes(gone), gone);
});
