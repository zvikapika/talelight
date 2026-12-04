'use strict';
// Touch input (native GPIO15 / digital module GPIO34), admin-only.
// FW 3.7.39: default 'digital' for devices with no stored value; the digital
// level is FIXED high and the debounce fixed 30 ms (not settable).
// The deviceState fixtures checked here are the SAME files the firmware's
// native test parses (firmware/test/test_digital_input/test_main.cpp
// test_config_round_trip_server_sd_boot): server output -> light -> SD -> boot.
const test = require('node:test');
const assert = require('node:assert');
const fs = require('fs');
const path = require('path');
const ti = require('../touch_input');
const { deviceStateConfig } = require('../device_state_config');

const FIXTURES = path.join(__dirname, '../../../firmware/test/test_digital_input');
const DEFAULTS = { brightnessPct: 40, volumePct: 50, oledTimeoutSec: 30, sleepTimeoutSec: 3600 };
const body = (deviceId, cfg) => JSON.stringify({ deviceId, config: deviceStateConfig(cfg, DEFAULTS), tracks: [] });

test('matches the firmware constants (digital_input.h)', () => {
  assert.strictEqual(ti.DEBOUNCE_DEFAULT_MS, 30);          // kDinDebounceDefaultMs (fixed)
  assert.strictEqual(ti.TOUCH_INPUT_DEFAULT, 'digital');   // 3.7.39 (tinFactoryDefault())
  assert.strictEqual(ti.ACTIVE_LEVEL, 'high');             // kDinActiveHigh = true
});

test('deviceState config: digital fixture is exactly what the server sends (level/debounce fixed)', () => {
  const got = body('tlFixtureDevice0000000001', {
    name: 'Kids room', brightnessPct: 40, volumePct: 55, oledTimeoutSec: 30, sleepTimeoutSec: 600,
    // a stored 3.7.34-3.7.38 level + debounce: ignored
    touchPressDropPct: 12.5, touchInput: 'digital', digitalActiveLevel: 'low', digitalDebounceMs: 45,
  });
  const want = fs.readFileSync(path.join(FIXTURES, 'fixture_deviceState_digital.json'), 'utf8').trim();
  assert.strictEqual(got, want);
});

test('deviceState config: capacitive fixture is exactly what the server sends', () => {
  const got = body('tlFixtureDevice0000000002', { name: 'Hall', touchInput: 'capacitive' });
  const want = fs.readFileSync(path.join(FIXTURES, 'fixture_deviceState_capacitive.json'), 'utf8').trim();
  assert.strictEqual(got, want);
});

test('3.7.39: a device that never had the setting gets the digital module, active high, 30 ms', () => {
  const c = deviceStateConfig({}, DEFAULTS);
  assert.deepStrictEqual([c.touchInput, c.digitalActiveLevel, c.digitalDebounceMs], ['digital', 'high', 30]);
  assert.strictEqual(ti.storedTouchInput(null).touchInput, 'digital');
  assert.strictEqual(ti.touchInputIsStored({}), false);
  assert.strictEqual(ti.touchInputIsStored({ touchInput: 'capacitive' }), true);
  // an explicit stored value is kept
  assert.strictEqual(ti.storedTouchInput({ touchInput: 'capacitive' }).touchInput, 'capacitive');
  // junk -> default; any stored level/debounce -> high / 30
  assert.deepStrictEqual(ti.storedTouchInput({ touchInput: 'laser', digitalActiveLevel: 'low', digitalDebounceMs: 9 }),
    { touchInput: 'digital', digitalActiveLevel: 'high', digitalDebounceMs: 30 });
});

test('request validation: only touchInput is settable; a save drops stored level/debounce', () => {
  assert.deepStrictEqual(ti.validateTouchInputBody({ touchInput: 'digital', digitalActiveLevel: 'high', digitalDebounceMs: '45' }),
    { ok: true, updates: { touchInput: 'digital', digitalActiveLevel: null, digitalDebounceMs: null } });
  assert.deepStrictEqual(ti.validateTouchInputBody({ touchInput: null }),
    { ok: true, updates: { touchInput: null, digitalActiveLevel: null, digitalDebounceMs: null } });
  assert.deepStrictEqual(ti.validateTouchInputBody({ name: 'x' }), { ok: true, updates: {} });
  assert.deepStrictEqual(ti.validateTouchInputBody({ digitalActiveLevel: 'high' }), { ok: true, updates: {} });
  for (const bad of [{ touchInput: 'Digital' }, { touchInput: 1 }, { touchInput: 'native' }]) {
    assert.strictEqual(ti.validateTouchInputBody(bad).ok, false, JSON.stringify(bad));
  }
  assert.strictEqual(ti.touchInputFieldsPresent({ touchInput: 'digital' }), true);
  assert.strictEqual(ti.touchInputFieldsPresent({ digitalDebounceMs: 30 }), false);
  assert.strictEqual(ti.touchInputFieldsPresent({ touchPressDropPct: 5 }), false);
});

test('admin console: two choices only, no level / debounce controls; owner page has no touch settings', () => {
  const pub = path.join(__dirname, '../../public');
  const user = fs.readFileSync(path.join(pub, 'index.html'), 'utf8');
  assert.ok(!/touch-sens-slider|Touch sensitivity|touchPressDropPct/.test(user), 'user page still has the slider');
  const admin = fs.readFileSync(path.join(pub, 'admin.html'), 'utf8');
  for (const s of ['Touch sensitivity', 'Touch input', "['capacitive', 'Native touch (GPIO15)']",
    "['digital', 'Digital touch module (GPIO34, active high)']", "touchInput: d.touchInput || 'digital'",
    'not set: default (digital module)', 'OUT (I/O) &rarr; GPIO34</b> (J10 pin 3)', 'always-on 3.3&nbsp;V',
    '<b>No pull-up</b> on GPIO34: v4.2 leave SW34 <b>open</b> (or SW34 <b>DN</b>); v3 boards <b>remove R9</b>', 'pads A and B <b>open</b>']) assert.ok(admin.includes(s), s);
  for (const gone of ['m-tin-level', 'm-tin-db', 'Active level', 'Debounce</b>', 'digitalActiveLevel', 'digitalDebounceMs',
    'HIGH = pressed', 'active low', 'Capacitive (GPIO15, built-in touch)']) assert.ok(!admin.includes(gone), gone);
});
