'use strict';
// FW 3.7.40: per-device screen rotation (screen_rotation.js).
// The deviceState fixture checked here is the SAME file the firmware's native
// test parses (firmware/test/test_screen_rot/test_main.cpp
// test_round_trip_server_sd_boot_nvs): server output -> light -> SD -> boot.
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const sr = require('../screen_rotation');
const { deviceStateConfig } = require('../device_state_config');

const FIXTURE = path.join(__dirname, '../../../firmware/test/test_screen_rot/fixture_deviceState_rot180.json');
const DEFAULTS = { brightnessPct: 40, volumePct: 50, oledTimeoutSec: 30, sleepTimeoutSec: 3600 };

test('deviceState config: the rot180 fixture is exactly what the server sends', () => {
  const got = JSON.stringify({ deviceId: 'tlFixtureDevice0000000003',
    config: deviceStateConfig({ name: 'Studio', screenRotation: 180, screenRotationBy: 'admin' }, DEFAULTS), tracks: [] });
  assert.strictEqual(got, fs.readFileSync(FIXTURE, 'utf8').trim());
});

test('default is 0 (normal) for a device that never had the setting; junk -> 0', () => {
  assert.strictEqual(deviceStateConfig({}, DEFAULTS).screenRotation, 0);
  assert.strictEqual(sr.storedScreenRotation(null), 0);
  for (const junk of [90, '180', true, -180, 360, null]) assert.strictEqual(sr.storedScreenRotation({ screenRotation: junk }), 0);
  assert.strictEqual(sr.storedScreenRotation({ screenRotation: 180 }), 180);
});

test('admin body validation: 0 | 180 (numbers or select strings), null resets, anything else 400', () => {
  assert.deepStrictEqual(sr.validateScreenRotationBody({ screenRotation: 180 }),
    { ok: true, updates: { screenRotation: 180, screenRotationBy: 'admin' } });
  assert.deepStrictEqual(sr.validateScreenRotationBody({ screenRotation: '0' }),
    { ok: true, updates: { screenRotation: 0, screenRotationBy: 'admin' } });
  assert.deepStrictEqual(sr.validateScreenRotationBody({ screenRotation: null }),
    { ok: true, updates: { screenRotation: null, screenRotationBy: null } });
  for (const bad of [90, 'upside', true, 270, {}, '180 ']) {
    assert.strictEqual(sr.validateScreenRotationBody({ screenRotation: bad }).ok, false, String(bad));
  }
  assert.deepStrictEqual(sr.validateScreenRotationBody({ name: 'x' }), { ok: true, updates: {} });
  assert.strictEqual(sr.screenRotationFieldPresent({ name: 'x' }), false);
  assert.strictEqual(sr.screenRotationFieldPresent({ screenRotation: 0 }), true);
});

test('device report (?screenRotation=) is read only as exactly 0 / 180', () => {
  assert.strictEqual(sr.reportedScreenRotation({ screenRotation: '180' }), 180);
  assert.strictEqual(sr.reportedScreenRotation({ screenRotation: '0' }), 0);
  for (const bad of [undefined, '', '90', '180.0', ['180'], 'x']) {
    assert.strictEqual(sr.reportedScreenRotation({ screenRotation: bad }), undefined, String(bad));
  }
  assert.strictEqual(sr.reportedScreenRotation(undefined), undefined);
});
