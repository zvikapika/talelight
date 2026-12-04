'use strict';
const test = require('node:test');
const assert = require('node:assert');
const { hasTrackContent, validTrackId, guardedTrackUpdate, guardStatus } = require('../track_guard');

// Fake RTDB ref with Admin-SDK transaction semantics: the update function is
// first called with the (empty) local cache, and re-run with the server value
// whenever its result was computed from a stale value.
function fakeRef(serverValue) {
  const ref = {
    value: serverValue === undefined ? null : JSON.parse(JSON.stringify(serverValue)),
    async transaction(fn) {
      let cur = null;               // empty local cache
      for (let i = 0; i < 5; i++) {
        const next = fn(cur === null ? null : JSON.parse(JSON.stringify(cur)));
        if (next === undefined) return { committed: false, snapshot: { val: () => ref.value } };
        if (JSON.stringify(cur) !== JSON.stringify(ref.value)) { cur = ref.value; continue; }  // stale -> retry
        ref.value = next;
        return { committed: true, snapshot: { val: () => ref.value } };
      }
      throw new Error('too many retries');
    },
  };
  return ref;
}

const REAL = { label: 'Beautiful Boy', fileUrl: 'https://x/d/t.mp3', senderName: 'Z', durationSeconds: 120, sentAt: 1 };

test('hasTrackContent: real track vs stubs', () => {
  assert.ok(hasTrackContent(REAL));
  assert.ok(!hasTrackContent(null));
  assert.ok(!hasTrackContent({ wasPlayed: true, wasPlayedAt: 1 }));
  assert.ok(!hasTrackContent({ deleted: true, deletedAt: 1, wasPlayed: true, wasPlayedAt: 1 }));
  assert.ok(!hasTrackContent({ label: 'x', fileUrl: '' }));
});

test('validTrackId rejects RTDB-unsafe keys', () => {
  assert.ok(validTrackId('-P5QMAz18TaFkT1n2ymT'));
  for (const bad of ['', 'a/b', 'a.b', 'a#', 'a$', 'a[', 7, null]) assert.ok(!validTrackId(bad), String(bad));
});

test('a played report for an ERASED track creates nothing', async () => {
  const ref = fakeRef(null);
  assert.strictEqual(await guardedTrackUpdate(ref, { wasPlayed: true, wasPlayedAt: 5 }), 'missing');
  assert.strictEqual(ref.value, null);
});

test('a ghost node is never extended', async () => {
  const ghost = { wasPlayed: true, wasPlayedAt: 1 };
  const ref = fakeRef(ghost);
  assert.strictEqual(await guardedTrackUpdate(ref, { deleted: true, deletedAt: 9 }), 'ghost');
  assert.deepStrictEqual(ref.value, ghost);
});

test('a real track is patched and keeps its metadata; null removes a field', async () => {
  const ref = fakeRef({ ...REAL, deleted: true, deletedAt: 3 });
  assert.strictEqual(await guardedTrackUpdate(ref, { deleted: null, deletedAt: null, wasPlayed: true }), 'ok');
  assert.deepStrictEqual(ref.value, { ...REAL, wasPlayed: true });
});

test('guardStatus maps results to HTTP', () => {
  assert.strictEqual(guardStatus('missing')[0], 404);
  assert.strictEqual(guardStatus('ghost')[0], 409);
});
