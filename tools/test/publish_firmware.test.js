// Tests for the decision logic of tools/publish_firmware.js (no network):
//   node --test tools/test/publish_firmware.test.js
'use strict';
const test = require('node:test');
const assert = require('node:assert');
const P = require('../publish_firmware.js');

const SHA = 'a'.repeat(64);
const OTHER = 'b'.repeat(64);
const entry = (sha = SHA, v = '3.7.63') => ({ version: v, url: `https://storage.googleapis.com/b/firmware/PCBV3/${v.replace(/\./g, '_')}.bin`, sha256: sha });

test('subcommands', () => {
  assert.deepStrictEqual(P.parseArgs(['status', '--project', 'p1']).steps, ['status']);
  assert.deepStrictEqual(P.parseArgs(['upload', '--project', 'p1', '--dry-run']).steps, ['upload']);
  const a = P.parseArgs(['activate', '--project', 'p1', '--version', '3.7.62', '--allow-rollback']);
  assert.deepStrictEqual(a.steps, ['activate']);
  assert.strictEqual(a.opts.version, '3.7.62');
  assert.strictEqual(a.opts['allow-rollback'], true);
});

test('old flag form is an alias', () => {
  assert.deepStrictEqual(P.parseArgs(['--project', 'p1']).steps, ['upload']);
  assert.deepStrictEqual(P.parseArgs(['--project', 'p1', '--activate']).steps, ['upload', 'activate']);
  assert.deepStrictEqual(P.parseArgs(['--project', 'p1', '--activate', '--no-upload', '--version', '3.7.58']).steps, ['activate']);
  assert.deepStrictEqual(P.parseArgs(['--project', 'p1', '--no-upload']).steps, ['status']);
});

test('usage errors', () => {
  assert.ok(P.parseArgs(['upload']).error);                                   // no project
  assert.ok(P.parseArgs(['publish', '--project', 'p']).error);                // unknown command
  assert.ok(P.parseArgs(['upload', '--project', 'p', '--activate']).error);   // mixed forms
  assert.ok(P.parseArgs(['upload', '--project']).error);
  assert.ok(P.parseArgs(['upload', '--project', 'p', '--force']).error);
  assert.ok(P.parseArgs(['activate', '--project', 'p', '--expect-sha256', 'xyz']).error);
  assert.strictEqual(P.parseArgs(['activate', '--project', 'p', '--expect-sha256', SHA.toUpperCase()]).opts['expect-sha256'], SHA);
});

test('versions', () => {
  assert.strictEqual(P.cmpVersion('3.7.63', '3.7.9'), 1);
  assert.strictEqual(P.cmpVersion('3.7.9', '3.7.63'), -1);
  assert.strictEqual(P.cmpVersion('3.7.63', '3.7.63'), 0);
  assert.strictEqual(P.isRollback('3.7.62', '3_7_63'), true);
  assert.strictEqual(P.isRollback('3.7.64', '3_7_63'), false);
  assert.strictEqual(P.isRollback('3.7.63', null), false);
  assert.strictEqual(P.parseVersion('3.7'), null);
});

test('upload: refuses the same version with another binary', () => {
  assert.strictEqual(P.uploadDecision(SHA, null).action, 'upload');
  assert.strictEqual(P.uploadDecision(SHA, entry(SHA)).action, 'skip');
  assert.strictEqual(P.uploadDecision(SHA, entry(SHA.toUpperCase())).action, 'skip');
  assert.strictEqual(P.uploadDecision(SHA, entry(OTHER)).action, 'refuse');
  assert.strictEqual(P.uploadDecision(SHA, { url: 'u' }).action, 'refuse');   // record without sha256
});

test('activate: store, public object, expected build, rollback', () => {
  const ok = { version: '3.7.63', entry: entry(), activeKey: '3_7_62', publicSha: SHA, publicStatus: 200 };
  assert.strictEqual(P.activateDecision(ok).action, 'activate');
  assert.strictEqual(P.activateDecision({ ...ok, entry: null }).action, 'refuse');               // not in the store
  assert.strictEqual(P.activateDecision({ ...ok, entry: { url: 'u' } }).action, 'refuse');       // no sha256
  assert.strictEqual(P.activateDecision({ ...ok, publicSha: OTHER }).action, 'refuse');          // object != store
  assert.strictEqual(P.activateDecision({ ...ok, publicStatus: 403, publicSha: null }).action, 'refuse');
  assert.strictEqual(P.activateDecision({ ...ok, expectSha: OTHER }).action, 'refuse');          // not this build
  assert.strictEqual(P.activateDecision({ ...ok, expectSha: SHA }).action, 'activate');
  assert.strictEqual(P.activateDecision({ ...ok, activeKey: '3_7_63', publicSha: null, publicStatus: 0 }).action, 'skip');
  assert.strictEqual(P.activateDecision({ ...ok, activeKey: null }).action, 'activate');         // first activation
  const back = { ...ok, version: '3.7.58', entry: entry(SHA, '3.7.58'), activeKey: '3_7_63' };
  assert.strictEqual(P.activateDecision(back).action, 'refuse');
  assert.match(P.activateDecision(back).why, /--allow-rollback/);
  assert.strictEqual(P.activateDecision({ ...back, allowRollback: true }).action, 'activate');
});
