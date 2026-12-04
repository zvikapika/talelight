'use strict';
const test = require('node:test');
const assert = require('node:assert');
const { HW_ID, resolveHwId } = require('../hw_id');

test('only PCBV3 is the hardware id', () => {
  assert.strictEqual(HW_ID, 'PCBV3');
});

test('PCBV3 is accepted', () => {
  assert.deepStrictEqual(resolveHwId('PCBV3'), { ok: true, hwId: 'PCBV3' });
});

test('absent hwId is treated as PCBV3', () => {
  for (const v of [undefined, null, '']) {
    assert.deepStrictEqual(resolveHwId(v), { ok: true, hwId: 'PCBV3' });
  }
});

test('non-PCBV3 hwIds are rejected with a 400', () => {
  for (const v of ['ESP32S3_AUDIOBOARD', 'PCBV1', 'PCBV2', 'PCBV4', 'pcbv3', 'PCBV3 ', ['PCBV3'], 3]) {
    const r = resolveHwId(v);
    assert.strictEqual(r.ok, false, `accepted ${JSON.stringify(v)}`);
    assert.strictEqual(r.status, 400);
    assert.match(r.error, /supports only PCBV3/);
  }
});
