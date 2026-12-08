'use strict';
// FW 3.7.62: per-device charge sense (charge_sense.js), soundapp v4.5+ boards.
// The deviceState fixture checked here is the SAME file the firmware's native
// test parses (firmware/test/test_charge_state/test_main.cpp test_ds_charge_sense_parsed).
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const cs = require('../charge_sense');
const { deviceStateConfig } = require('../device_state_config');

const FIXTURE = path.join(__dirname, '../../../firmware/test/test_charge_state/fixture_deviceState_charge.json');
const DEFAULTS = { brightnessPct: 40, volumePct: 50, oledTimeoutSec: 30, sleepTimeoutSec: 3600 };

test('deviceState config: the charge fixture is exactly what the server sends', () => {
  const got = JSON.stringify({ deviceId: 'tlFixtureDevice0000000005',
    config: deviceStateConfig({ name: 'Kids room', ampGainDb: 13, chargeSense: true }, DEFAULTS), tracks: [] });
  assert.strictEqual(got, fs.readFileSync(FIXTURE, 'utf8').trim());
});

test('default OFF for every device that never had it (the existing fleet); junk -> off', () => {
  assert.strictEqual(deviceStateConfig({}, DEFAULTS).chargeSense, false);
  assert.strictEqual(deviceStateConfig(null, DEFAULTS).chargeSense, false);
  for (const junk of [1, 0, 'true', 'on', null, {}, [], undefined]) {
    assert.strictEqual(cs.storedChargeSense({ chargeSense: junk }), false, String(junk));
    assert.strictEqual(cs.chargeSenseIsStored({ chargeSense: junk }), false, String(junk));
  }
  assert.strictEqual(cs.storedChargeSense({ chargeSense: true }), true);
  assert.strictEqual(cs.chargeSenseIsStored({ chargeSense: false }), true);
  assert.strictEqual(cs.CHARGE_SENSE_DEFAULT, false);
});

test('admin body validation: booleans (or select strings), null resets, anything else 400', () => {
  assert.deepStrictEqual(cs.validateChargeSenseBody({ chargeSense: true }), { ok: true, updates: { chargeSense: true } });
  assert.deepStrictEqual(cs.validateChargeSenseBody({ chargeSense: 'on' }), { ok: true, updates: { chargeSense: true } });
  assert.deepStrictEqual(cs.validateChargeSenseBody({ chargeSense: 'false' }), { ok: true, updates: { chargeSense: false } });
  assert.deepStrictEqual(cs.validateChargeSenseBody({ chargeSense: null }), { ok: true, updates: { chargeSense: null } });
  assert.deepStrictEqual(cs.validateChargeSenseBody({}), { ok: true, updates: {} });
  for (const bad of [1, 0, 'yes', {}, [], 'v4.5']) assert.strictEqual(cs.validateChargeSenseBody({ chargeSense: bad }).ok, false);
});

test('admin only: a non-admin value is ignored, not an error', () => {
  assert.deepStrictEqual(cs.chargeSenseUpdatesFor({ chargeSense: true }, false), { ok: true, updates: {}, ignored: true });
  assert.deepStrictEqual(cs.chargeSenseUpdatesFor({ chargeSense: true }, true),
    { ok: true, updates: { chargeSense: true }, ignored: false });
  assert.deepStrictEqual(cs.chargeSenseUpdatesFor({ name: 'x' }, true), { ok: true, updates: {}, ignored: false });
  assert.strictEqual(cs.chargeSenseUpdatesFor({ chargeSense: 7 }, true).ok, false);
});

test('never charge sense together with the capacitive pad on GPIO15', () => {
  // turning it on: stored / requested input decides
  assert.ok(cs.chargeSenseConflict({ touchInput: 'capacitive' }, undefined, true));
  assert.strictEqual(cs.chargeSenseConflict({ touchInput: 'digital' }, undefined, true), null);
  assert.strictEqual(cs.chargeSenseConflict({}, undefined, true), null);                  // default input = digital
  assert.strictEqual(cs.chargeSenseConflict({ touchInput: 'capacitive' }, 'digital', true), null);   // both in one save
  assert.strictEqual(cs.chargeSenseConflict({ touchInput: 'capacitive' }, null, true), null);       // input reset -> digital
  assert.ok(cs.chargeSenseConflict({}, 'capacitive', true));
  // switching the input to capacitive while charge sense is stored on
  assert.ok(cs.chargeSenseConflict({ chargeSense: true }, 'capacitive', undefined));
  assert.strictEqual(cs.chargeSenseConflict({ chargeSense: true }, 'capacitive', false), null);
  assert.strictEqual(cs.chargeSenseConflict({ chargeSense: true }, 'capacitive', null), null);
  assert.strictEqual(cs.chargeSenseConflict({}, 'capacitive', undefined), null);         // the two field lights
  // turning it off is always fine
  assert.strictEqual(cs.chargeSenseConflict({ touchInput: 'capacitive', chargeSense: true }, undefined, false), null);
});

test('reported charge state from the deviceState query', () => {
  assert.deepStrictEqual(cs.reportedCharge({ charge: 'charging', vbat: '4123' }), { state: 'charging', vbatMv: 4123 });
  assert.deepStrictEqual(cs.reportedCharge({ charge: 'charged', vbat: '4190' }), { state: 'charged', vbatMv: 4190 });
  assert.deepStrictEqual(cs.reportedCharge({ charge: 'on_battery' }), { state: 'on_battery', vbatMv: null });
  assert.deepStrictEqual(cs.reportedCharge({ charge: 'charging', vbat: 'x' }), { state: 'charging', vbatMv: null });
  assert.deepStrictEqual(cs.reportedCharge({ charge: 'charging', vbat: '99999' }), { state: 'charging', vbatMv: null });
  assert.strictEqual(cs.reportedCharge({}), undefined);
  assert.strictEqual(cs.reportedCharge({ charge: 'full' }), undefined);
  assert.strictEqual(cs.reportedCharge(undefined), undefined);
});
