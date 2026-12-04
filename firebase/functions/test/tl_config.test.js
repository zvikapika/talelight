'use strict';
const test = require('node:test');
const assert = require('node:assert');

function load(env) {
  const saved = { ...process.env };
  for (const k of Object.keys(process.env)) if (k.startsWith('TL_') || k === 'GCLOUD_PROJECT' || k === 'FIREBASE_CONFIG') delete process.env[k];
  Object.assign(process.env, env);
  delete require.cache[require.resolve('../tl_config')];
  const c = require('../tl_config');
  process.env = saved;
  delete require.cache[require.resolve('../tl_config')];
  return c;
}

test('names derive from the project id', () => {
  const c = load({ GCLOUD_PROJECT: 'my-light' });
  assert.strictEqual(c.AUDIO_BUCKET, 'my-light-talelight-audio');
  assert.strictEqual(c.FW_BUCKET, 'my-light-talelight-fw');
  assert.strictEqual(c.DATABASE_URL, 'https://my-light-default-rtdb.firebaseio.com');
  assert.deepStrictEqual(c.WEB_ORIGINS, ['https://my-light.web.app', 'https://my-light.firebaseapp.com']);
  assert.deepStrictEqual(c.ADMIN_EMAILS, []);
});

test('FIREBASE_CONFIG databaseURL wins over the derived default', () => {
  const c = load({ FIREBASE_CONFIG: JSON.stringify({ projectId: 'p2', databaseURL: 'https://p2-default-rtdb.europe-west1.firebasedatabase.app' }) });
  assert.strictEqual(c.PROJECT, 'p2');
  assert.strictEqual(c.DATABASE_URL, 'https://p2-default-rtdb.europe-west1.firebasedatabase.app');
});

test('.env values override everything', () => {
  const c = load({ GCLOUD_PROJECT: 'p3', TL_AUDIO_BUCKET: 'a', TL_FW_BUCKET: 'f', TL_DATABASE_URL: 'https://d',
    TL_WEB_ORIGINS: 'https://x, https://y', TL_ADMIN_EMAILS: 'A@example.com, b@example.com' });
  assert.strictEqual(c.AUDIO_BUCKET, 'a');
  assert.strictEqual(c.FW_BUCKET, 'f');
  assert.strictEqual(c.DATABASE_URL, 'https://d');
  assert.deepStrictEqual(c.WEB_ORIGINS, ['https://x', 'https://y']);
  assert.deepStrictEqual(c.ADMIN_EMAILS, ['A@example.com', 'b@example.com']);
});
