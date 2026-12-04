'use strict';
// node --test test/   (from firebase/functions)
// Unit tests for device_auth.js against an in-memory RTDB fake.
const test = require('node:test');
const assert = require('node:assert');
const crypto = require('crypto');
const da = require('../device_auth');

// ── in-memory RTDB fake (only what device_auth.js uses) ──────────────────────
function makeAdmin() {
  const root = {};
  const split = (p) => p.split('/').filter(Boolean);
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
  });
  const ref = (p = '') => ({
    once: async () => snap(split(p).pop() || null, get(p)),
    set: async (v) => setAt(p, v),
    update: async (u) => { for (const [k, v] of Object.entries(u)) setAt(p ? `${p}/${k}` : k, v); },
    child: (c) => ref(p ? `${p}/${c}` : c),
    push: () => ({ key: `k${String(++pushN).padStart(6, '0')}` }),
  });
  const database = () => ({ ref });
  database.ServerValue = { increment: (n) => ({ __inc: n }) };
  return { database, root, get };
}

function makeRes() {
  return {
    statusCode: 200, headers: {}, body: undefined,
    set(k, v) { this.headers[k] = v; return this; },
    status(c) { this.statusCode = c; return this; },
    json(b) { this.body = b; return this; },
  };
}

const DEV = 'TESTdeviceIdForTests_0001';
function keypair(seedByte = 7) {
  const seed = Buffer.alloc(32, seedByte);
  const priv = da.privateKeyFromSeed(seed);
  const pubRaw = da.rawPublicKey(crypto.createPublicKey(priv));
  return { priv, pubRaw, pub: da.b64url(pubRaw), kid: da.kidOf(pubRaw) };
}
function signedReq(kp, { method = 'GET', url = `/api/talelight/deviceState?deviceId=${DEV}`, body = '', ts, endpoint = 'deviceState', deviceId = DEV, tamper } = {}) {
  ts = ts == null ? Math.floor(Date.now() / 1000) : ts;
  const q = url.indexOf('?');
  const ep = q < 0 ? endpoint : endpoint + url.slice(q);
  const msg = da.canonicalString({ deviceId, method, endpoint: ep, ts, bodySha256Hex: da.sha256(Buffer.from(body)).toString('hex') });
  const sig = crypto.sign(null, Buffer.from(msg), kp.priv);
  const req = { method, originalUrl: tamper === 'url' ? url + 'x' : url, rawBody: Buffer.from(body),
    headers: { 'x-tl-kid': kp.kid, 'x-tl-pub': kp.pub, 'x-tl-ts': String(ts), 'x-tl-sig': da.b64url(sig) }, query: {} };
  return req;
}
const unsignedReq = (url = `/api/talelight/deviceState?deviceId=${DEV}`) => ({ method: 'GET', originalUrl: url, headers: {}, query: {} });
const gate = (admin, req, enforceable = true, endpoint = 'deviceState') => {
  const res = makeRes();
  return da.deviceAuthGate(admin, req, res, { deviceId: DEV, endpoint, enforceable, fw: '3.7.21' }).then((ok) => ({ ok, res }));
};

// ── pure functions ───────────────────────────────────────────────────────────
test('canonical string and endpoint', () => {
  assert.strictEqual(da.signedEndpoint('deviceState', '/api/talelight/deviceState?deviceId=abc'), 'deviceState?deviceId=abc');
  assert.strictEqual(da.signedEndpoint('syncPlayed', '/api/talelight/syncPlayed'), 'syncPlayed');
  assert.strictEqual(da.signedEndpoint('syncPlayed', '/x?'), 'syncPlayed');
  // Hosting reorders query params: any order signs the same (sorted) string
  assert.strictEqual(da.signedEndpoint('checkUpdate', '/a/checkUpdate?deviceId=d&version=3.7.21&hwId=PCBV3'),
    'checkUpdate?deviceId=d&hwId=PCBV3&version=3.7.21');
  assert.strictEqual(da.signedEndpoint('checkUpdate', '/a/checkUpdate?version=3.7.21&hwId=PCBV3&deviceId=d'),
    'checkUpdate?deviceId=d&hwId=PCBV3&version=3.7.21');
  assert.strictEqual(da.canonicalString({ deviceId: 'd', method: 'GET', endpoint: 'e?q=1', ts: 5, bodySha256Hex: 'ab' }), 'TL1\nd\nGET\ne?q=1\n5\nab');
});

test('activation code: 6 Crockford chars, deterministic, normalisation', () => {
  const kp = keypair();
  const c = da.activationCode(kp.pubRaw, Buffer.alloc(16, 1), DEV);
  assert.match(c, /^[0-9A-HJKMNP-TV-Z]{6}$/);
  assert.strictEqual(c, da.activationCode(kp.pubRaw, Buffer.alloc(16, 1), DEV));
  assert.notStrictEqual(c, da.activationCode(kp.pubRaw, Buffer.alloc(16, 2), DEV));
  assert.strictEqual(da.formatCode('ABCDEF'), 'ABCD-EF');
  assert.strictEqual(da.normalizeCode(' abcd-ef '), 'ABCDEF');
  assert.strictEqual(da.normalizeCode('0ILO12'), '011012');
  assert.strictEqual(da.normalizeCode('ABCDE'), null);
  assert.strictEqual(da.normalizeCode('ABCDEU'), null);
  assert.strictEqual(da.normalizeCode(42), null);
});

test('verifyRequest verdicts', () => {
  const kp = keypair();
  const now = Math.floor(Date.now() / 1000);
  const v = (req) => da.verifyRequest(req, { deviceId: DEV, endpointName: 'deviceState', nowS: now });
  assert.deepStrictEqual(v(unsignedReq()), { verdict: 'unsigned' });
  assert.strictEqual(v(signedReq(kp)).verdict, 'signed');
  assert.strictEqual(v(signedReq(kp, { tamper: 'url' })).reason, 'bad-sig');
  assert.strictEqual(v(signedReq(kp, { ts: now - 301 })).reason, 'ts-skew');
  assert.strictEqual(v(signedReq(kp, { ts: now + 299 })).verdict, 'signed');
  assert.strictEqual(v(signedReq(kp, { deviceId: 'otherDeviceIdxxxxxxxxxxxx' })).reason, 'bad-sig');
  const r = signedReq(kp); r.headers['x-tl-kid'] = 'AAAAAAAAAAAAAAAA';
  assert.strictEqual(v(r).reason, 'kid-mismatch');
  const r2 = signedReq(kp); delete r2.headers['x-tl-sig'];
  assert.strictEqual(v(r2).reason, 'missing-header');
  // POST body is covered
  const post = signedReq(kp, { method: 'POST', url: '/api/talelight/syncPlayed', endpoint: 'syncPlayed', body: '{"deviceId":"x","played":[]}' });
  assert.strictEqual(da.verifyRequest(post, { deviceId: DEV, endpointName: 'syncPlayed', nowS: now }).verdict, 'signed');
  post.rawBody = Buffer.from('{"deviceId":"x","played":["t"]}');
  assert.strictEqual(da.verifyRequest(post, { deviceId: DEV, endpointName: 'syncPlayed', nowS: now }).reason, 'bad-sig');
});

test('decide table', () => {
  const on = { mode: 'on', defaultNew: 'open' };
  const D = (rec, verdict, enforceable = true, cfg = on) => da.decide({ cfg, rec, verdict, enforceable }).allow;
  for (const v of ['unsigned', 'invalid', 'unbound']) {
    assert.strictEqual(D({ state: 'none' }, v), true);
    assert.strictEqual(D({ state: 'registered' }, v), true);
    assert.strictEqual(D({ state: 'enforced' }, v), false);
    assert.strictEqual(D({ state: 'none', requireActivation: true }, v), false);
    assert.strictEqual(D({ state: 'enforced' }, v, false), true, 'checkUpdate never refused');
    assert.strictEqual(D({ state: 'enforced' }, v, true, { mode: 'off', defaultNew: 'open' }), true, 'mode off');
  }
  assert.strictEqual(D({ state: 'enforced' }, 'valid'), true);
});

// ── gate + activation against the fake RTDB ─────────────────────────────────
test('log-only: unsigned firmware keeps working, record created from defaultNew=open', async () => {
  const admin = makeAdmin();
  const { ok, res } = await gate(admin, unsignedReq());
  assert.strictEqual(ok, true);
  assert.strictEqual(res.headers['X-TL-Auth'], 'unsigned');
  assert.match(res.headers['X-TL-Time'], /^\d+$/);
  const rec = admin.get(`tale-light-auth/${DEV}`);
  assert.strictEqual(rec.state, 'none');
  assert.strictEqual(rec.requireActivation, false);
  assert.strictEqual(rec.seen.unsigned.n, 1);
});

test('full flow: code -> owner activates -> valid -> enforce -> unsigned 401, checkUpdate ok -> rekey', async () => {
  const admin = makeAdmin();
  const kp = keypair(1);
  let { ok, res } = await gate(admin, signedReq(kp));
  assert.strictEqual(ok, true);
  assert.strictEqual(res.headers['X-TL-Auth'], 'activate');
  const code = res.headers['X-TL-Code'];
  assert.match(code, /^[0-9A-Z]{4}-[0-9A-Z]{2}$/);
  // same key again: same code (stable while valid)
  ({ res } = await gate(admin, signedReq(kp)));
  assert.strictEqual(res.headers['X-TL-Code'], code);

  // wrong code counts an attempt, binds nothing
  let out = await da.activate(admin, { deviceId: DEV, code: 'ZZZZ-ZZ', uid: 'u1' });
  assert.strictEqual(out.status, 404);
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/key`), undefined);

  out = await da.activate(admin, { deviceId: DEV, code: code.toLowerCase(), uid: 'u1', name: 'Zvika' });
  assert.strictEqual(out.status, 200);
  assert.strictEqual(out.body.state, 'registered');
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/key/kid`), kp.kid);
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/pending`), undefined);

  ({ ok, res } = await gate(admin, signedReq(kp)));
  assert.strictEqual(res.headers['X-TL-Auth'], 'ok');
  ({ ok } = await gate(admin, unsignedReq()));
  assert.strictEqual(ok, true, 'registered = log-only');

  out = await da.adminAction(admin, { deviceId: DEV, action: 'enforce', uid: 'a' });
  assert.strictEqual(out.status, 200);
  ({ ok, res } = await gate(admin, unsignedReq()));
  assert.strictEqual(ok, false);
  assert.strictEqual(res.statusCode, 401);
  assert.strictEqual(res.body.error, 'signature-required');
  ({ ok } = await gate(admin, unsignedReq('/api/talelight/checkUpdate?deviceId=x'), false, 'checkUpdate'));
  assert.strictEqual(ok, true, 'checkUpdate stays reachable');
  ({ ok } = await gate(admin, signedReq(kp)));
  assert.strictEqual(ok, true);

  // flash erased: new key -> 401 + code; owner re-activates; old key revoked
  const kp2 = keypair(2);
  ({ ok, res } = await gate(admin, signedReq(kp2)));
  assert.strictEqual(ok, false);
  assert.strictEqual(res.body.error, 'activation-required');
  const code2 = res.body.code;
  assert.strictEqual(res.headers['X-TL-Code'], code2);
  out = await da.activate(admin, { deviceId: DEV, code: code2, uid: 'u1' });
  assert.strictEqual(out.body.state, 'enforced');
  assert.ok(admin.get(`tale-light-auth/${DEV}/revoked/${kp.kid}`));
  ({ ok } = await gate(admin, signedReq(kp)));
  assert.strictEqual(ok, false, 'old key no longer accepted');
  ({ ok } = await gate(admin, signedReq(kp2)));
  assert.strictEqual(ok, true);
});

test('stranger key cannot be activated without its code; flood keeps at most MAX_PENDING', async () => {
  const admin = makeAdmin();
  const real = keypair(9);
  const { res } = await gate(admin, signedReq(real));
  const realCode = res.headers['X-TL-Code'];
  for (let i = 0; i < 3; i++) await gate(admin, signedReq(keypair(100 + i)));
  assert.strictEqual(Object.keys(admin.get(`tale-light-auth/${DEV}/pending`)).length, 4);
  const out = await da.activate(admin, { deviceId: DEV, code: realCode, uid: 'owner' });
  assert.strictEqual(out.status, 200);
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/key/kid`), real.kid);
  const admin2 = makeAdmin();
  for (let i = 0; i < da.MAX_PENDING + 3; i++) await gate(admin2, signedReq(keypair(150 + i)));
  assert.strictEqual(Object.keys(admin2.get(`tale-light-auth/${DEV}/pending`)).length, da.MAX_PENDING);
});

test('rate limit: the 5th wrong code -> 429 and the pending code dies (3.7.46)', async () => {
  const admin = makeAdmin();
  const kp = keypair(3);
  const { res } = await gate(admin, signedReq(kp));
  const seen = res.headers['X-TL-Code'];
  for (let i = 0; i < da.MAX_ATTEMPTS - 1; i++) {
    const out = await da.activate(admin, { deviceId: DEV, code: 'ZZZZZZ', uid: 'x' });
    assert.strictEqual(out.status, 404);
    assert.strictEqual(out.body.attemptsLeft, da.MAX_ATTEMPTS - 1 - i);
  }
  const fifth = await da.activate(admin, { deviceId: DEV, code: 'ZZZZZZ', uid: 'x' });
  assert.strictEqual(fifth.status, 429);
  assert.strictEqual(fifth.body.codeReset, true);
  assert.ok(fifth.body.retryAfterSec > 0 && fifth.body.retryAfterSec <= da.ATTEMPT_WINDOW_MS / 1000);
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/pending`), undefined, 'pending code(s) dropped');
  // locked: even the code the light showed is refused now (it is gone anyway)
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: seen, uid: 'x' })).status, 429);
  // the light's next request gets a NEW code
  const r2 = await gate(admin, signedReq(kp));
  assert.match(r2.res.headers['X-TL-Code'], /^.{4}-.{2}$/);
  assert.notStrictEqual(r2.res.headers['X-TL-Code'], seen);
  // after the window the new code activates
  admin.root['tale-light-auth'][DEV].attempts.windowStart = Date.now() - da.ATTEMPT_WINDOW_MS - 1;
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: seen, uid: 'x' })).status, 404, 'old code stays dead');
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: r2.res.headers['X-TL-Code'], uid: 'x' })).status, 200);
});

test('expired code -> 410; next signed request issues a new one', async () => {
  const admin = makeAdmin();
  const kp = keypair(4);
  const { res } = await gate(admin, signedReq(kp));
  admin.root['tale-light-auth'][DEV].pending[kp.kid].expiresAt = Date.now() - 1;
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: res.headers['X-TL-Code'], uid: 'x' })).status, 410);
  const r2 = await gate(admin, signedReq(kp));
  assert.ok(admin.get(`tale-light-auth/${DEV}/pending/${kp.kid}/expiresAt`) > Date.now());
  assert.match(r2.res.headers['X-TL-Code'], /^.{4}-.{2}$/);
});

test('3.7.46: a code lives 24 h; every request in that time gets the SAME code + X-TL-Code-Left', async () => {
  assert.strictEqual(da.CODE_TTL_MS, 24 * 3600 * 1000);
  const admin = makeAdmin();
  const kp = keypair(5);
  let { res } = await gate(admin, signedReq(kp));
  const code = res.headers['X-TL-Code'];
  const createdAt = admin.get(`tale-light-auth/${DEV}/pending/${kp.kid}/createdAt`);
  const left0 = Number(res.headers['X-TL-Code-Left']);
  assert.ok(left0 > 86400 - 5 && left0 <= 86400, String(left0));
  // the firmware's parser accepts it (auth_canon.cpp tlParseCodeLeft: <= 172800)
  assert.ok(left0 <= 172800);
  // 23 h later (still > 10 min left): same code, same expiry, no extension
  const p = admin.root['tale-light-auth'][DEV].pending[kp.kid];
  const exp = Date.now() + 60 * 60 * 1000;
  p.expiresAt = exp;
  for (let i = 0; i < 3; i++) {
    const ep = i === 2 ? 'activationState' : 'deviceState';
    ({ res } = await gate(admin, signedReq(kp, { url: `/api/talelight/${ep}?deviceId=${DEV}`, endpoint: ep }), i !== 1, ep));
    assert.strictEqual(res.headers['X-TL-Code'], code);
    assert.strictEqual(admin.get(`tale-light-auth/${DEV}/pending/${kp.kid}/expiresAt`), exp, 'never extended');
    assert.strictEqual(admin.get(`tale-light-auth/${DEV}/pending/${kp.kid}/createdAt`), createdAt);
    const left = Number(res.headers['X-TL-Code-Left']);
    assert.ok(left >= 3600 - 2 && left <= 3600, String(left));
  }
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code, uid: 'u5' })).status, 200);
  assert.ok(String(res.headers['Access-Control-Expose-Headers']).includes('X-TL-Code-Left'));
});

test('3.7.46: < 10 min left -> a FRESH code (full 24 h) instead of an extension; the old one is dead', async () => {
  assert.strictEqual(da.CODE_FRESH_BELOW_MS, 10 * 60 * 1000);
  // a code on the light's screen has >= its 3-min show margin + the 5 s poll left
  assert.ok(da.CODE_FRESH_BELOW_MS / 1000 > 180 + 5);
  const admin = makeAdmin();
  const kp = keypair(15);
  let { res } = await gate(admin, signedReq(kp));
  const old = res.headers['X-TL-Code'];
  admin.root['tale-light-auth'][DEV].pending[kp.kid].expiresAt = Date.now() + da.CODE_FRESH_BELOW_MS - 1000;
  ({ res } = await gate(admin, signedReq(kp)));
  const fresh = res.headers['X-TL-Code'];
  assert.notStrictEqual(fresh, old);
  assert.ok(Number(res.headers['X-TL-Code-Left']) > 86400 - 5);
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: old, uid: 'u' })).status, 404);
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: fresh, uid: 'u' })).status, 200);
  // exactly 10 min + 1 s left: still the same code
  const admin2 = makeAdmin();
  ({ res } = await gate(admin2, signedReq(kp)));
  const c2 = res.headers['X-TL-Code'];
  admin2.root['tale-light-auth'][DEV].pending[kp.kid].expiresAt = Date.now() + da.CODE_FRESH_BELOW_MS + 1000;
  ({ res } = await gate(admin2, signedReq(kp)));
  assert.strictEqual(res.headers['X-TL-Code'], c2);
});

test('3.7.46: a new code after activation, a key change (wipe) and an admin "Clear pending codes"', async () => {
  const admin = makeAdmin();
  const kp = keypair(16);
  let { res } = await gate(admin, signedReq(kp));
  const c1 = res.headers['X-TL-Code'];
  // admin clear -> the next request gets a different code, the old one is dead
  assert.strictEqual((await da.adminAction(admin, { deviceId: DEV, action: 'clearPending', uid: 'a' })).status, 200);
  ({ res } = await gate(admin, signedReq(kp)));
  const c2 = res.headers['X-TL-Code'];
  assert.notStrictEqual(c2, c1);
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: c1, uid: 'o' })).status, 404);
  // key change (flash erase / 3.7.42 wipe: a new key) -> its own new code
  const kp2 = keypair(17);
  ({ res } = await gate(admin, signedReq(kp2)));
  const c3 = res.headers['X-TL-Code'];
  assert.notStrictEqual(c3, c2);
  assert.strictEqual((await da.activate(admin, { deviceId: DEV, code: c3, uid: 'o' })).status, 200);
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/key/kid`), kp2.kid);
  // activation cleared every pending code; the bound key gets no code at all
  assert.strictEqual(admin.get(`tale-light-auth/${DEV}/pending`), undefined);
  ({ res } = await gate(admin, signedReq(kp2)));
  assert.strictEqual(res.headers['X-TL-Auth'], 'ok');
  assert.strictEqual(res.headers['X-TL-Code'], undefined);
  // the old (now unbound) key asks again -> a NEW code, not c2
  ({ res } = await gate(admin, signedReq(kp)));
  assert.notStrictEqual(res.headers['X-TL-Code'], c2);
});

test('requireActivation for new devices + backfill of existing ones', async () => {
  const admin = makeAdmin();
  admin.root['tale-light'] = { existingDeviceId0000000001: { fwVersion: '3.7.20' }, config: {}, users: {} };
  const out = await da.setConfig(admin, { defaultNew: 'activation-required' }, /^[A-Za-z0-9\-_.~]{24,32}$/);
  assert.strictEqual(out.body.backfilled, 1);
  assert.strictEqual(admin.get('tale-light-auth/existingDeviceId0000000001/requireActivation'), false);
  const { ok, res } = await gate(admin, unsignedReq());
  assert.strictEqual(ok, false, 'brand-new device, unsigned -> 401');
  assert.strictEqual(res.statusCode, 401);
  const kp = keypair(5);
  const r = await gate(admin, signedReq(kp));
  assert.strictEqual(r.ok, false);
  const act = await da.activate(admin, { deviceId: DEV, code: r.res.body.code, uid: 'o' });
  assert.strictEqual(act.body.state, 'enforced');
  assert.strictEqual((await gate(admin, signedReq(kp))).ok, true);
  assert.strictEqual((await da.setConfig(admin, { mode: 'off' }, /x/)).status, 200);
  assert.strictEqual((await gate(admin, unsignedReq())).ok, true, 'global mode off serves everyone');
});

test('enforce refused without a bound key', async () => {
  const admin = makeAdmin();
  await gate(admin, unsignedReq());
  assert.strictEqual((await da.adminAction(admin, { deviceId: DEV, action: 'enforce', uid: 'a' })).status, 409);
});

test('gate fails open on internal errors', async () => {
  const broken = { database: () => ({ ref: () => ({ once: async () => { throw new Error('rtdb down'); } }) }) };
  broken.database.ServerValue = { increment: () => 0 };
  const res = makeRes();
  const ok = await da.deviceAuthGate(broken, unsignedReq(), res, { deviceId: DEV, endpoint: 'deviceState', enforceable: true });
  assert.strictEqual(ok, true);
});
