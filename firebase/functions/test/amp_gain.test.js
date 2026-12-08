'use strict';
// FW 3.7.55: per-device amplifier gain 20 / 13 dB (amp_gain.js).
// The deviceState fixture checked here is the SAME file the firmware's native
// test parses (firmware/test/test_amp_gain/test_main.cpp
// test_round_trip_server_sd_boot_nvs): server output -> light -> SD -> boot.
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const ag = require('../amp_gain');
const { deviceStateConfig } = require('../device_state_config');

const FIXTURE = path.join(__dirname, '../../../firmware/test/test_amp_gain/fixture_deviceState_amp13.json');
const DEFAULTS = { brightnessPct: 40, volumePct: 50, oledTimeoutSec: 30, sleepTimeoutSec: 3600 };

test('deviceState config: the amp13 fixture is exactly what the server sends', () => {
  const got = JSON.stringify({ deviceId: 'tlFixtureDevice0000000004',
    config: deviceStateConfig({ name: 'Studio', ampGainDb: 13 }, DEFAULTS), tracks: [] });
  assert.strictEqual(got, fs.readFileSync(FIXTURE, 'utf8').trim());
});

test('default is 20 dB for a device that never had the setting (existing lights unchanged); junk -> 20', () => {
  assert.strictEqual(deviceStateConfig({}, DEFAULTS).ampGainDb, 20);
  assert.strictEqual(deviceStateConfig(null, DEFAULTS).ampGainDb, 20);
  assert.strictEqual(ag.storedAmpGainDb(undefined), 20);
  for (const junk of [0, 12, 14, '13', '20', true, null, 13.5, -13, {}]) {
    assert.strictEqual(ag.storedAmpGainDb({ ampGainDb: junk }), 20, String(junk));
    assert.strictEqual(ag.ampGainIsStored({ ampGainDb: junk }), false, String(junk));
  }
  assert.strictEqual(ag.storedAmpGainDb({ ampGainDb: 13 }), 13);
  assert.strictEqual(ag.storedAmpGainDb({ ampGainDb: 20 }), 20);
  assert.strictEqual(ag.ampGainIsStored({ ampGainDb: 20 }), true);
  assert.strictEqual(ag.ampGainIsStored({}), false);
  assert.strictEqual(ag.ampGainIsStored(null), false);
});

test('admin body validation: 20 | 13 (numbers or select strings), null resets, anything else 400', () => {
  assert.deepStrictEqual(ag.validateAmpGainBody({ ampGainDb: 13 }), { ok: true, updates: { ampGainDb: 13 } });
  assert.deepStrictEqual(ag.validateAmpGainBody({ ampGainDb: '13' }), { ok: true, updates: { ampGainDb: 13 } });
  assert.deepStrictEqual(ag.validateAmpGainBody({ ampGainDb: 20 }), { ok: true, updates: { ampGainDb: 20 } });
  assert.deepStrictEqual(ag.validateAmpGainBody({ ampGainDb: '20' }), { ok: true, updates: { ampGainDb: 20 } });
  assert.deepStrictEqual(ag.validateAmpGainBody({ ampGainDb: null }), { ok: true, updates: { ampGainDb: null } });
  for (const bad of [0, 12, 14, 19, 21, 13.0001, -13, '13 ', '13dB', 'high', true, false, [], {}, [13], undefined]) {
    const r = ag.validateAmpGainBody({ ampGainDb: bad });
    assert.strictEqual(r.ok, false, JSON.stringify(bad));
    assert.match(r.error, /Invalid ampGainDb/);
  }
  assert.deepStrictEqual(ag.validateAmpGainBody({ name: 'x' }), { ok: true, updates: {} });
  assert.deepStrictEqual(ag.validateAmpGainBody(undefined), { ok: true, updates: {} });
  assert.strictEqual(ag.ampGainFieldPresent({ name: 'x' }), false);
  assert.strictEqual(ag.ampGainFieldPresent({ ampGainDb: 13 }), true);
  assert.strictEqual(ag.ampGainFieldPresent(null), false);
});

test('setDeviceConfig step: admins only; a non-admin value is ignored, never stored or rejected', () => {
  assert.deepStrictEqual(ag.ampGainUpdatesFor({ ampGainDb: 13 }, true),
    { ok: true, updates: { ampGainDb: 13 }, ignored: false });
  assert.deepStrictEqual(ag.ampGainUpdatesFor({ ampGainDb: 13 }, false), { ok: true, updates: {}, ignored: true });
  assert.deepStrictEqual(ag.ampGainUpdatesFor({ ampGainDb: 99 }, false), { ok: true, updates: {}, ignored: true });
  const bad = ag.ampGainUpdatesFor({ ampGainDb: 99 }, true);
  assert.strictEqual(bad.ok, false);
  assert.match(bad.error, /Invalid ampGainDb/);
  assert.deepStrictEqual(ag.ampGainUpdatesFor({ volumePct: 30 }, true), { ok: true, updates: {}, ignored: false });
  assert.deepStrictEqual(ag.ampGainUpdatesFor({ ampGainDb: null }, true),
    { ok: true, updates: { ampGainDb: null }, ignored: false });
});

test('index.js wires the step into setDeviceConfig and adminDevices', () => {
  const src = fs.readFileSync(path.join(__dirname, '../index.js'), 'utf8');
  assert.match(src, /ampGainUpdatesFor\(req\.body, isAdmin\)/);
  assert.match(src, /ampGainDb: boardRevDerived\(storedBoardRev\(cfg\)\)\.ampGainDb/);   // 3.7.63: derived from boardRev
  assert.match(src, /ampGainStored: ampGainIsStored\(cfg\)/);
});
