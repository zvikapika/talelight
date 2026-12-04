'use strict';
// node --test test/activation_v2.test.js   (from firebase/functions)
// FW 3.7.46 (t_075cab07): activation flow v2 at the endpoint level -- the
// light's activationState poll (signed, never refused, same 24 h code), the
// owner-only code entry (deviceAuth POST) and the code changes the light sees
// through its poll (attempt limit, admin clear). Runs the real index.js
// handlers against an in-memory RTDB; firebase-functions / firebase-admin /
// ffmpeg are stubbed (same harness as deleted_device.test.js).
const test = require('node:test');
const assert = require('node:assert');
const crypto = require('crypto');
const Module = require('module');

function makeDb() {
  const root = {};
  const split = (p) => String(p || '').split('/').filter(Boolean);
  const get = (p) => split(p).reduce((o, k) => (o && typeof o === 'object' ? o[k] : undefined), root);
  const clone = (v) => (v === undefined ? null : JSON.parse(JSON.stringify(v)));
  const setAt = (p, v) => {
    const ks = split(p); let o = root;
    for (let i = 0; i < ks.length - 1; i++) { if (typeof o[ks[i]] !== 'object' || o[ks[i]] === null) o[ks[i]] = {}; o = o[ks[i]]; }
    const last = ks[ks.length - 1];
    if (v && v.__inc) v = (typeof o[last] === 'number' ? o[last] : 0) + v.__inc;
    if (v === null || v === undefined) delete o[last]; else o[last] = clone(v);
  };
  let pushN = 0;
  const snap = (key, v) => ({
    key, val: () => clone(v), exists: () => v !== undefined && v !== null,
    forEach: (cb) => { for (const [k, c] of Object.entries(v || {})) { if (cb(snap(k, c))) break; } },
    child: (c) => snap(c, v && typeof v === 'object' ? v[c] : undefined),
  });
  const ref = (p = '') => ({
    once: async () => snap(split(p).pop() || null, get(p)),
    set: async (v) => setAt(p, v),
    update: async (u) => { for (const [k, v] of Object.entries(u)) setAt(p ? `${p}/${k}` : k, v); },
    remove: async () => setAt(p, null),
    child: (c) => ref(p ? `${p}/${c}` : c),
    push: () => ({ key: `k${String(++pushN).padStart(6, '0')}` }),
    transaction: async (fn) => {
      const cur = get(p);
      const next = fn(cur === undefined ? null : clone(cur));
      if (next !== undefined) setAt(p, next);
      return { committed: next !== undefined, snapshot: snap(split(p).pop(), get(p)) };
    },
  });
  return { ref, root, get };
}

const db = makeDb();
const tokens = {
  'admin-token': { uid: 'adminUid', email: 'admin@example.com' },
  'owner-token': { uid: 'owner', email: 'owner@example.com' },
  'second-token': { uid: 'second', email: 'second@example.com' },
  'stranger-token': { uid: 'stranger', email: 'stranger@example.com' },
};
const gcs = require('./storage_stub').makeStorage();
const adminStub = {
  initializeApp() {},
  database: Object.assign(() => db, { ServerValue: { increment: (n) => ({ __inc: n }) } }),
  storage: gcs.storage,   // t_f8420342: in-memory buckets (storage_stub.js)
  auth: () => ({ verifyIdToken: async (t) => { if (!tokens[t]) throw new Error('bad token'); return tokens[t]; } }),
};
const stubs = {
  'firebase-functions/v2/https': { onRequest: (opts, handler) => handler },
  'firebase-admin': adminStub,
  busboy: () => { throw new Error('not used'); },
  'ffmpeg-static': '/bin/false',
  'ffprobe-static': { path: '/bin/false' },
};
const origLoad = Module._load;
Module._load = function (request, parent, isMain) {
  if (Object.prototype.hasOwnProperty.call(stubs, request)) return stubs[request];
  return origLoad.call(this, request, parent, isMain);
};
const fns = require('../index');
const da = require('../device_auth');
Module._load = origLoad;

function makeRes() {
  return {
    statusCode: 200, headers: {}, body: undefined,
    set(k, v) { this.headers[k.toLowerCase()] = v; return this; },
    get(k) { return this.headers[k.toLowerCase()]; },
    status(c) { this.statusCode = c; return this; },
    json(b) { this.body = b; return this; },
    send(b) { this.body = b; return this; },
  };
}
function keypair(seedByte) {
  const priv = da.privateKeyFromSeed(Buffer.alloc(32, seedByte));
  const pubRaw = da.rawPublicKey(crypto.createPublicKey(priv));
  return { priv, pubRaw, pub: da.b64url(pubRaw), kid: da.kidOf(pubRaw) };
}
function deviceReq(kp, endpoint, deviceId) {
  const url = `/api/talelight/${endpoint}?deviceId=${deviceId}`;
  const req = { method: 'GET', originalUrl: url, url, query: { deviceId }, body: {}, rawBody: Buffer.alloc(0),
    headers: { 'x-tl-fw': '3.7.46' } };
  if (kp) {
    const ts = Math.floor(Date.now() / 1000);
    const msg = da.canonicalString({ deviceId, method: 'GET', endpoint: da.signedEndpoint(endpoint, url), ts,
      bodySha256Hex: da.sha256(Buffer.alloc(0)).toString('hex') });
    Object.assign(req.headers, { 'x-tl-kid': kp.kid, 'x-tl-pub': kp.pub, 'x-tl-ts': String(ts),
      'x-tl-sig': da.b64url(crypto.sign(null, Buffer.from(msg), kp.priv)) });
  }
  return req;
}
const userReq = (method, token, body, query = {}) => ({ method, headers: token ? { authorization: `Bearer ${token}` } : {},
  body: body || {}, query });
async function call(handler, req) { const res = makeRes(); await handler(req, res); return res; }
const poll = (kp, id = DEV) => call(fns.talelightActivationState, deviceReq(kp, 'activationState', id));
const enter = (code, token = 'owner-token', id = DEV) => call(fns.talelightDeviceAuth, userReq('POST', token, { deviceId: id, code }));

const DEV = 'ACTv2TestDevice000000001';
const kp = keypair(21);

function seed({ requireActivation = true } = {}) {
  for (const k of Object.keys(db.root)) delete db.root[k];
  db.root['tale-light'] = {
    config: { admins: 'admin@example.com', deviceAuth: { mode: 'on', defaultNew: requireActivation ? 'activation-required' : 'open' } },
    'device-owners': { [DEV]: 'owner' },
    [DEV]: { config: { name: 'New TaleLight' },
      members: { owner: { role: 'primary', name: 'O' }, second: { role: 'secondary', name: 'S' } } },
  };
}

test('activationState: signed poll of an unactivated light -> 200, X-TL-Auth activate + a 24 h code, never refused', async () => {
  seed();
  const r = await poll(kp);
  assert.strictEqual(r.statusCode, 200);
  assert.deepStrictEqual(r.body, { auth: 'activate' });
  assert.strictEqual(r.get('X-TL-Auth'), 'activate');
  assert.match(r.get('X-TL-Code'), /^[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{2}$/);
  assert.ok(Number(r.get('X-TL-Code-Left')) > 86400 - 5);
  assert.strictEqual(r.get('Cache-Control'), 'no-store');
  // the poll never creates or touches the device node (only tale-light-auth)
  assert.deepStrictEqual(Object.keys(db.get(`tale-light/${DEV}`)).sort(), ['config', 'members']);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/seen/unbound/ep`), 'activationState');
  // unsigned: 200 too (it is the light's own auth state only), no code
  const u = await poll(null);
  assert.strictEqual(u.statusCode, 200);
  assert.strictEqual(u.get('X-TL-Auth'), 'unsigned');
  assert.strictEqual(u.get('X-TL-Code'), undefined);
  // bad id -> 400 before anything is written
  assert.strictEqual((await poll(kp, 'bad id')).statusCode, 400);
  assert.strictEqual((await call(fns.talelightActivationState, { ...deviceReq(kp, 'activationState', DEV), method: 'POST' })).statusCode, 405);
});

test('poll every 5 s for 2 min: the SAME code each time; owner types it -> the next poll says ok', async () => {
  seed();
  const first = (await poll(kp)).get('X-TL-Code');
  for (let i = 0; i < 24; i++) assert.strictEqual((await poll(kp)).get('X-TL-Code'), first);
  // with or without the dash, any case
  const typed = first.replace('-', '').toLowerCase();
  const a = await enter(typed);
  assert.strictEqual(a.statusCode, 200, JSON.stringify(a.body));
  assert.strictEqual(a.body.state, 'enforced');
  const r = await poll(kp);
  assert.strictEqual(r.get('X-TL-Auth'), 'ok');
  assert.deepStrictEqual(r.body, { auth: 'ok' });
  assert.strictEqual(r.get('X-TL-Code'), undefined);
  // and deviceState now serves the light
  assert.strictEqual((await call(fns.talelightGetDeviceState, deviceReq(kp, 'deviceState', DEV))).statusCode, 200);
});

test('code entry is owner/admin-only: secondary 403, stranger 403, no token 401 -- nothing changes', async () => {
  seed();
  const code = (await poll(kp)).get('X-TL-Code');
  assert.strictEqual((await enter(code, 'second-token')).statusCode, 403);
  assert.strictEqual((await enter(code, 'stranger-token')).statusCode, 403);
  assert.strictEqual((await enter(code, null)).statusCode, 401);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/key`), undefined);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/attempts`), undefined, 'refused callers do not use up tries');
  assert.strictEqual((await poll(kp)).get('X-TL-Code'), code);
  // the admin may
  assert.strictEqual((await enter(code, 'admin-token')).statusCode, 200);
});

test('5 wrong codes: 4 x 404 (tries left), then 429 + codeReset; the light polls a NEW code', async () => {
  seed();
  const code = (await poll(kp)).get('X-TL-Code');
  for (let left = 4; left >= 1; left--) {
    const w = await enter('ZZZZ-ZZ');
    assert.strictEqual(w.statusCode, 404);
    assert.strictEqual(w.body.attemptsLeft, left);
  }
  const lim = await enter('ZZZZ-ZZ');
  assert.strictEqual(lim.statusCode, 429);
  assert.strictEqual(lim.body.codeReset, true);
  assert.ok(lim.body.retryAfterSec > 800 && lim.body.retryAfterSec <= 900, String(lim.body.retryAfterSec));
  const next = (await poll(kp)).get('X-TL-Code');
  assert.notStrictEqual(next, code);
  assert.strictEqual((await enter(next)).statusCode, 429, 'still locked for the window');
  db.root['tale-light-auth'][DEV].attempts.windowStart -= da.ATTEMPT_WINDOW_MS;
  assert.strictEqual((await enter(code)).statusCode, 404, 'the seen code died with the limit');
  assert.strictEqual((await enter(next)).statusCode, 200);
});

test('admin "Clear pending codes" -> the light\'s next poll shows a new code', async () => {
  seed();
  const code = (await poll(kp)).get('X-TL-Code');
  const r = await call(fns.talelightAdminDeviceAuth, userReq('POST', 'admin-token', { deviceId: DEV, action: 'clearPending' }));
  assert.strictEqual(r.statusCode, 200);
  const next = (await poll(kp)).get('X-TL-Code');
  assert.notStrictEqual(next, code);
  assert.strictEqual((await enter(code)).statusCode, 404);
  assert.strictEqual((await enter(next)).statusCode, 200);
});

test('24 h expiry -> a new code on the next poll; key change -> its own code', async () => {
  seed({ requireActivation: false });
  const code = (await poll(kp)).get('X-TL-Code');
  db.root['tale-light-auth'][DEV].pending[kp.kid].expiresAt = Date.now() - 1;
  assert.strictEqual((await enter(code)).statusCode, 410);
  const renewed = (await poll(kp)).get('X-TL-Code');
  assert.notStrictEqual(renewed, code);
  const kpWiped = keypair(22);
  const other = (await poll(kpWiped)).get('X-TL-Code');
  assert.notStrictEqual(other, renewed);
  assert.strictEqual((await enter(other)).statusCode, 200);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/key/kid`), kpWiped.kid);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/state`), 'registered');
});
