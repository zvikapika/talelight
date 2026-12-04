'use strict';
// node --test test/deleted_device.test.js   (from firebase/functions)
// FW 3.7.42 (t_79d49777): an admin-deleted light gets 410 {error:'device_deleted'}
// -- only for requests signed by one of ITS keys -- and comes back as a new
// device with a new key. Runs the real index.js handlers against an in-memory
// RTDB; firebase-functions / firebase-admin / ffmpeg are stubbed.
const test = require('node:test');
const assert = require('node:assert');
const crypto = require('crypto');
const Module = require('module');

// ── in-memory RTDB (enough for the handlers used here) ──────────────────────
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
  const failPaths = new Set();   // reads of these paths throw (RTDB hiccup)
  const snap = (key, v) => ({
    key, val: () => clone(v), exists: () => v !== undefined && v !== null,
    forEach: (cb) => { for (const [k, c] of Object.entries(v || {})) { if (cb(snap(k, c))) break; } },
    child: (c) => snap(c, v && typeof v === 'object' ? v[c] : undefined),
  });
  const ref = (p = '') => ({
    once: async () => {
      for (const f of failPaths) if (String(p).startsWith(f)) throw new Error(`rtdb unavailable: ${p}`);
      return snap(split(p).pop() || null, get(p));
    },
    set: async (v) => setAt(p, v),
    update: async (u) => { for (const [k, v] of Object.entries(u)) setAt(p ? `${p}/${k}` : k, v); },
    child: (c) => ref(p ? `${p}/${c}` : c),
    push: () => ({ key: `k${String(++pushN).padStart(6, '0')}` }),
    transaction: async (fn) => {
      const cur = get(p);
      const next = fn(cur === undefined ? null : clone(cur));
      if (next !== undefined) setAt(p, next);
      return { committed: next !== undefined, snapshot: snap(split(p).pop(), get(p)) };
    },
  });
  return { ref, root, get, failPaths };
}

// ── stubs for the modules index.js loads ───────────────────────────────────
const db = makeDb();
const tokens = { 'admin-token': { uid: 'adminUid', email: 'admin@example.com' }, 'user-token': { uid: 'u1', email: 'user@example.com' } };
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

// ── request / response helpers ──────────────────────────────────────────────
function makeRes() {
  return {
    statusCode: 200, headers: {}, body: undefined, ended: false,
    set(k, v) { this.headers[k.toLowerCase()] = v; return this; },
    get(k) { return this.headers[k.toLowerCase()]; },
    status(c) { this.statusCode = c; return this; },
    json(b) { this.body = b; this.headers['content-type'] = 'application/json; charset=utf-8'; this.ended = true; return this; },
    send(b) { this.body = b; this.ended = true; return this; },
  };
}
function keypair(seedByte) {
  const priv = da.privateKeyFromSeed(Buffer.alloc(32, seedByte));
  const pubRaw = da.rawPublicKey(crypto.createPublicKey(priv));
  return { priv, pubRaw, pub: da.b64url(pubRaw), kid: da.kidOf(pubRaw) };
}
// A device request through Hosting: /api/talelight/<endpoint>?<query>
function deviceReq(kp, endpoint, { deviceId, query = {}, method = 'GET', body, tsSkew = 0, tsAbs, tamper } = {}) {
  const qs = Object.entries({ deviceId, ...query }).map(([k, v]) => `${k}=${v}`).join('&');
  const url = method === 'GET' ? `/api/talelight/${endpoint}?${qs}` : `/api/talelight/${endpoint}`;
  const raw = body === undefined ? '' : JSON.stringify(body);
  const req = { method, originalUrl: url, url, query: method === 'GET' ? { deviceId, ...query } : {}, body: body || {},
    rawBody: Buffer.from(raw), headers: {} };
  if (kp) {
    // tsAbs (3.7.49): an absolute timestamp, e.g. 37 = a light whose clock is
    // still seconds-since-boot
    const ts = tsAbs !== undefined ? tsAbs : Math.floor(Date.now() / 1000) + tsSkew;
    const ep = da.signedEndpoint(endpoint, url);
    const msg = da.canonicalString({ deviceId, method, endpoint: ep, ts, bodySha256Hex: da.sha256(Buffer.from(raw)).toString('hex') });
    const sig = crypto.sign(null, Buffer.from(msg), kp.priv);
    req.headers = { 'x-tl-kid': kp.kid, 'x-tl-pub': kp.pub, 'x-tl-ts': String(ts), 'x-tl-sig': da.b64url(sig) };
    if (tamper) req.originalUrl += '&x=1';
  }
  return req;
}
const adminReq = (body, token = 'admin-token') => ({ method: 'POST', headers: { authorization: `Bearer ${token}` }, body, query: {} });
async function call(handler, req) { const res = makeRes(); await handler(req, res); return res; }
const deviceState = (kp, deviceId, o) => call(fns.talelightGetDeviceState, deviceReq(kp, 'deviceState', { deviceId, ...o }));
const checkUpdate = (kp, deviceId) => call(fns.talelightCheckUpdate, deviceReq(kp, 'checkUpdate', { deviceId, query: { version: '3.7.41', hwId: 'PCBV3' } }));
const syncPlayed = (kp, deviceId) => call(fns.talelightSyncPlayed, deviceReq(kp, 'syncPlayed', { deviceId, method: 'POST', body: { deviceId, played: [] } }));
const isDeletedAnswer = (r) => r.statusCode === 410 && r.body && r.body.error === 'device_deleted' && r.get('X-TL-Auth') === 'deleted';

const DEV = 'LMtestDeletedDevice00001';
const OTHER = 'OTtestOtherDevice0000001';
const kpOld = keypair(11);       // the light's key before the delete
const kpPending = keypair(12);   // a second key that was pending at delete time
const kpNew = keypair(13);       // the key the light makes after the wipe
const kpOther = keypair(14);     // another, unrelated light

function seed() {
  for (const k of Object.keys(db.root)) delete db.root[k];
  db.root['tale-light'] = {
    config: { admins: 'admin@example.com', deviceAuth: { mode: 'on', defaultNew: 'activation-required' },
      activeFirmware: { PCBV3: '3_7_42' } },
    firmware: { PCBV3: { '3_7_42': { version: '3.7.42', url: 'https://storage.googleapis.com/demo-project-talelight-fw/firmware/PCBV3/3_7_42.bin' } } },
    'device-owners': { [DEV]: 'u1', [OTHER]: 'u1' },
    users: { u1: { devices: { [DEV]: { role: 'primary' }, [OTHER]: { role: 'primary' } } } },
    [DEV]: { config: { name: 'Rainbow TaleLight' }, members: { u1: { role: 'primary', name: 'Z' } },
      tracks: { t1: { fileUrl: 'https://x/t1.mp3', label: 'one', sentAt: 1 } }, fwVersion: '3.7.41' },
    [OTHER]: { config: { name: 'Other' }, members: { u1: { role: 'primary', name: 'Z' } },
      tracks: { t2: { fileUrl: 'https://x/t2.mp3', label: 'two', sentAt: 1 } } },
  };
  const now = Date.now();
  db.root['tale-light-auth'] = {
    [DEV]: { state: 'enforced', requireActivation: true, key: { kid: kpOld.kid, pub: kpOld.pub, boundAt: 1 },
      pending: { [kpPending.kid]: { pub: kpPending.pub, code: 'ABCDEF', expiresAt: now + 60000, createdAt: now } } },
    [OTHER]: { state: 'enforced', requireActivation: true, key: { kid: kpOther.kid, pub: kpOther.pub, boundAt: 1 } },
  };
  db.failPaths.clear();
}
async function deleteDev(id = DEV) {
  const r = await call(fns.talelightAdminDeleteDevice, adminReq({ deviceId: id }));
  assert.strictEqual(r.statusCode, 200, JSON.stringify(r.body));
  return r;
}

// ── today's behaviour, before any delete (baseline) ─────────────────────────
test('baseline: an existing light is served, never 410', async () => {
  seed();
  const r = await deviceState(kpOld, DEV);
  assert.strictEqual(r.statusCode, 200);
  assert.strictEqual(r.get('X-TL-Auth'), 'ok');
  assert.strictEqual(r.body.tracks.length, 1);
});

test('adminDeleteDevice: admin only; writes the tombstone, removes device + auth record atomically', async () => {
  seed();
  const denied = await call(fns.talelightAdminDeleteDevice, adminReq({ deviceId: DEV }, 'user-token'));
  assert.strictEqual(denied.statusCode, 403);
  assert.strictEqual(db.get(`tale-light-deleted/${DEV}`), undefined, 'non-admin writes nothing');
  assert.ok(db.get(`tale-light/${DEV}`));

  const r = await deleteDev();
  assert.deepStrictEqual(r.body, { ok: true, tombstone: { kidCount: 2 }, audio: { objects: 0, deleted: 0 } });
  const t = db.get(`tale-light-deleted/${DEV}`);
  assert.strictEqual(t.kids[kpOld.kid], 'bound');
  assert.strictEqual(t.kids[kpPending.kid], 'pending');
  assert.strictEqual(t.by, 'admin@example.com');
  assert.strictEqual(t.name, 'Rainbow TaleLight');
  assert.strictEqual(t.deletions, 1);
  assert.ok(t.deletedAt > 0);
  assert.strictEqual(db.get(`tale-light/${DEV}`), undefined);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}`), undefined);
  assert.strictEqual(db.get(`tale-light/device-owners/${DEV}`), undefined);
  assert.strictEqual(db.get(`tale-light/users/u1/devices/${DEV}`), undefined);
  assert.ok(db.get(`tale-light/${OTHER}`), 'other devices untouched');
  assert.ok(db.get(`tale-light-auth/${OTHER}/key`));
});

test('deleted light (its own signed requests): deviceState + syncPlayed 410 device_deleted, nothing re-created', async () => {
  seed();
  await deleteDev();
  for (const kp of [kpOld, kpPending]) {
    const r = await deviceState(kp, DEV);
    assert.ok(isDeletedAnswer(r), JSON.stringify({ s: r.statusCode, b: r.body, h: r.headers }));
    assert.deepStrictEqual(r.body, { error: 'device_deleted' });
    assert.match(r.get('Content-Type'), /^application\/json/);
    assert.strictEqual(r.get('Cache-Control'), 'no-store');
  }
  const sp = await syncPlayed(kpOld, DEV);
  assert.ok(isDeletedAnswer(sp));
  // screenRotation report from the deleted light is not stored either
  const rot = await deviceState(kpOld, DEV, { query: { screenRotation: '180' } });
  assert.ok(isDeletedAnswer(rot));
  assert.strictEqual(db.get(`tale-light/${DEV}`), undefined, 'no device node re-created');
  assert.strictEqual(db.get(`tale-light-auth/${DEV}`), undefined, 'no auth record re-created');
  assert.strictEqual(db.get(`tale-light-deleted/${DEV}/seen/n`), 4);
  assert.strictEqual(db.get(`tale-light-deleted/${DEV}/seen/ep`), 'deviceState');
});

test('deleted light: checkUpdate still serves the firmware (old units can update) but does not re-create the node', async () => {
  seed();
  await deleteDev();
  const r = await checkUpdate(kpOld, DEV);
  assert.strictEqual(r.statusCode, 200);
  assert.deepStrictEqual(r.body, { updateAvailable: true, version: '3.7.42', url: 'https://storage.googleapis.com/demo-project-talelight-fw/firmware/PCBV3/3_7_42.bin' });
  assert.strictEqual(r.get('X-TL-Auth'), 'deleted');
  assert.strictEqual(db.get(`tale-light/${DEV}`), undefined);
});

test('nobody else can trigger it: unsigned, wrong-key, tampered and stale requests never get 410', async () => {
  seed();
  await deleteDev();
  const cases = {
    unsigned: await deviceState(null, DEV),
    otherKey: await deviceState(kpOther, DEV),
    tampered: await call(fns.talelightGetDeviceState, deviceReq(kpOld, 'deviceState', { deviceId: DEV, tamper: true })),
    staleTs: await deviceState(kpOld, DEV, { tsSkew: -3600 }),
  };
  for (const [name, r] of Object.entries(cases)) {
    assert.notStrictEqual(r.statusCode, 410, name);
    assert.notStrictEqual(r.get('X-TL-Auth'), 'deleted', name);
  }
  // the deleted key used for ANOTHER deviceId: that device is not affected
  const o = await deviceState(kpOld, OTHER);
  assert.notStrictEqual(o.statusCode, 410);
  const oo = await deviceState(kpOther, OTHER);
  assert.strictEqual(oo.statusCode, 200, 'the other light keeps working');
  assert.strictEqual(oo.body.tracks.length, 1);
});

test('never-existed / dissociated devices never get 410', async () => {
  seed();
  const never = await deviceState(keypair(40), 'NEVERexistedDevice000001');
  assert.strictEqual(never.statusCode, 401, 'new device -> activation (defaultNew activation-required)');
  assert.strictEqual(never.body.error, 'activation-required');
  // dissociated = forgetDevice by the sole owner: unclaimed, tales + key binding kept
  const f = await call(fns.talelightForgetDevice, adminReq({ deviceId: DEV }, 'user-token'));
  assert.strictEqual(f.statusCode, 200);
  assert.strictEqual(db.get(`tale-light/device-owners/${DEV}`), undefined);
  const r = await deviceState(kpOld, DEV);
  assert.strictEqual(r.statusCode, 200, 'dissociated light keeps being served');
  assert.strictEqual(r.body.tracks.length, 1);
});

test('internal errors stay 5xx / served, never 410', async () => {
  seed();
  await deleteDev();
  // tombstone read fails -> the gate fails open; no 410
  db.failPaths.add('tale-light-deleted');
  const r1 = await deviceState(kpOld, DEV);
  assert.notStrictEqual(r1.statusCode, 410);
  assert.notStrictEqual(r1.get('X-TL-Auth'), 'deleted');
  // tombstone ok but the tracks read fails afterwards -> 500 (old key: 410 comes first, so use a non-deleted light)
  db.failPaths.clear();
  db.failPaths.add(`tale-light/${OTHER}/tracks`);
  const r2 = await deviceState(kpOther, OTHER);
  assert.strictEqual(r2.statusCode, 500);
  // everything down: the gate fails open with nothing verified -> 503
  // (t_f8420342: tales only for a verified signature; the light keeps its cache)
  db.failPaths.add('tale-light');
  const r3 = await deviceState(kpOld, DEV);
  assert.strictEqual(r3.statusCode, 503);
  assert.notStrictEqual(r3.get('X-TL-Auth'), 'deleted');
});

test('the wiped light comes back as a NEW device: new key -> activation code -> activated -> served', async () => {
  seed();
  await deleteDev();
  const c = await checkUpdate(kpNew, DEV);
  assert.strictEqual(c.statusCode, 200);
  assert.strictEqual(db.get(`tale-light/${DEV}/fwVersion`), '3.7.41', 'new key re-creates the node (admin list shows a new light)');
  const r = await deviceState(kpNew, DEV);
  assert.strictEqual(r.statusCode, 401);
  assert.strictEqual(r.body.error, 'activation-required');
  assert.match(r.get('X-TL-Code'), /^[0-9A-Z]{4}-[0-9A-Z]{2}$/);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/requireActivation`), true, 'fresh record from defaultNew');
  // the owner claims it again and types the code
  const reg = await call(fns.talelightRegisterDevice, adminReq({ deviceId: DEV }, 'user-token'));
  assert.strictEqual(reg.body.role, 'primary');
  const act = await da.activate(adminStub, { deviceId: DEV, code: r.body.code, uid: 'u1' });
  assert.strictEqual(act.status, 200);
  const ok = await deviceState(kpNew, DEV);
  assert.strictEqual(ok.statusCode, 200);
  assert.strictEqual(ok.get('X-TL-Auth'), 'ok');
  assert.deepStrictEqual(ok.body.tracks, [], 'nothing of the old light comes back');
  // the old key stays dead
  assert.ok(isDeletedAnswer(await deviceState(kpOld, DEV)));
});

test('deleted twice: the tombstone keeps every dead key', async () => {
  seed();
  await deleteDev();
  const r = await deviceState(kpNew, DEV);
  await da.activate(adminStub, { deviceId: DEV, code: r.body.code, uid: 'u1' });
  const second = await deleteDev();
  assert.strictEqual(second.body.tombstone.kidCount, 3);
  const t = db.get(`tale-light-deleted/${DEV}`);
  assert.strictEqual(t.deletions, 2);
  assert.deepStrictEqual(Object.keys(t.kids).sort(), [kpOld.kid, kpPending.kid, kpNew.kid].sort());
  assert.ok(isDeletedAnswer(await deviceState(kpNew, DEV)));
});

test('tombstone helpers', () => {
  assert.deepStrictEqual(da.tombstoneKids(null), {});
  assert.deepStrictEqual(da.tombstoneKids({ key: { kid: 'a' }, pending: { b: {} }, revoked: { c: {}, a: {} } }), { a: 'bound', b: 'pending', c: 'revoked' });
  const u = da.tombstoneUpdates('D', { key: { kid: 'a' } }, { deletions: 1, kids: { z: 'bound' } }, { by: 'x', now: 5 });
  assert.strictEqual(u.updates['tale-light-deleted/D/deletions'], 2);
  assert.strictEqual(u.updates['tale-light-deleted/D/kids/a'], 'bound');
  assert.strictEqual(u.kidCount, 2);
  assert.strictEqual(da.isDeletedKey({ kids: { a: 'bound' } }, { verdict: 'signed', kid: 'a' }), true);
  assert.strictEqual(da.isDeletedKey({ kids: { a: 'bound' } }, { verdict: 'invalid', kid: 'a' }), false);
  assert.strictEqual(da.isDeletedKey({ kids: { a: 'bound' } }, { verdict: 'unsigned' }), false);
  assert.strictEqual(da.isDeletedKey({ kids: { a: 'bound' } }, { verdict: 'signed', kid: 'b' }), false);
  assert.strictEqual(da.isDeletedKey({ kids: { a: 'bound' } }, { verdict: 'signed', kid: 'constructor' }), false);
  assert.strictEqual(da.isDeletedKey(null, { verdict: 'signed', kid: 'a' }), false);
});

// ── FW 3.7.49 (t_fb2187b2): delete -> wipe/erase -> provision -> first sync ──
// Live 2026-12-02 11:45:41Z (unit C...): the erased light's first deviceState
// carried X-TL-Ts = seconds since boot (SNTP not done yet) -> 'invalid'
// bad-ts -> a bare 401 without a code -> "Not authorised / code 401".
const activationState = (kp, deviceId, o) => call(fns.talelightActivationState, deviceReq(kp, 'activationState', { deviceId, ...o }));
const CODE_RE = /^[0-9A-Z]{4}-[0-9A-Z]{2}$/;

test('3.7.49 e2e: deleted -> new key with an UNSET clock -> 401 + activate + code -> activate -> served; old key 410', async () => {
  seed();
  await deleteDev();
  // 1) first signed request after the erase: clock = 37 s since boot
  const first = await deviceState(kpNew, DEV, { tsAbs: 37 });
  assert.strictEqual(first.statusCode, 401);
  assert.strictEqual(first.get('X-TL-Auth'), 'activate', 'never a bare invalid for an unbound key');
  assert.match(first.get('X-TL-Code'), CODE_RE);
  assert.ok(Number(first.get('X-TL-Time')) > 1700000000, 'X-TL-Time sets the clock');
  assert.strictEqual(first.body.error, 'activation-required');
  assert.strictEqual(first.body.code, first.get('X-TL-Code'));
  const li = db.get(`tale-light-auth/${DEV}/lastInvalid`);
  assert.strictEqual(li.reason, 'bad-ts');
  assert.strictEqual(li.codeSent, true);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/requireActivation`), true);
  // 2) re-signed with the right clock: the SAME code
  const again = await deviceState(kpNew, DEV);
  assert.strictEqual(again.statusCode, 401);
  assert.strictEqual(again.get('X-TL-Code'), first.get('X-TL-Code'));
  // 3) the activation poll (same code), then the owner types it
  const poll = await activationState(kpNew, DEV);
  assert.strictEqual(poll.statusCode, 200);
  assert.strictEqual(poll.get('X-TL-Auth'), 'activate');
  assert.strictEqual(poll.get('X-TL-Code'), first.get('X-TL-Code'));
  await call(fns.talelightRegisterDevice, adminReq({ deviceId: DEV }, 'user-token'));
  const act = await da.activate(adminStub, { deviceId: DEV, code: first.get('X-TL-Code'), uid: 'u1' });
  assert.strictEqual(act.status, 200);
  // tombstone retired, kids kept
  const t = db.get(`tale-light-deleted/${DEV}`);
  assert.strictEqual(t.retired.kid, kpNew.kid);
  assert.strictEqual(t.retired.by, 'u1');
  assert.deepStrictEqual(Object.keys(t.kids).sort(), [kpOld.kid, kpPending.kid].sort());
  // 4) poll says ok, the sync is served (a new tale plays from here)
  const pollOk = await activationState(kpNew, DEV);
  assert.strictEqual(pollOk.get('X-TL-Auth'), 'ok');
  const ok = await deviceState(kpNew, DEV);
  assert.strictEqual(ok.statusCode, 200);
  assert.strictEqual(ok.get('X-TL-Auth'), 'ok');
  // 5) the old keys stay dead after the retire
  assert.ok(isDeletedAnswer(await deviceState(kpOld, DEV)));
  assert.ok(isDeletedAnswer(await deviceState(kpPending, DEV)));
});

test('3.7.49: a wrong (skewed) clock on a new key also gets the code; checkUpdate / activationState too', async () => {
  seed();
  await deleteDev();
  const c = await checkUpdate(kpNew, DEV);
  assert.strictEqual(c.statusCode, 200);
  const sk = await deviceState(kpNew, DEV, { tsSkew: -7200 });
  assert.strictEqual(sk.statusCode, 401);
  assert.strictEqual(sk.get('X-TL-Auth'), 'activate');
  assert.match(sk.get('X-TL-Code'), CODE_RE);
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/lastInvalid/reason`), 'ts-skew');
  const as = await activationState(kpNew, DEV, { tsAbs: 5 });
  assert.strictEqual(as.statusCode, 200);
  assert.strictEqual(as.get('X-TL-Auth'), 'activate');
  assert.strictEqual(as.get('X-TL-Code'), sk.get('X-TL-Code'));
});

test('3.7.49: never a code (and never 410) for stale-clock requests by a tombstoned key, the bound key, or a bad signature', async () => {
  seed();
  await deleteDev();
  // tombstoned key, unset clock: neither 410 (not fresh) nor a code
  for (const kp of [kpOld, kpPending]) {
    const r = await deviceState(kp, DEV, { tsAbs: 37 });
    assert.strictEqual(r.statusCode, 401);
    assert.strictEqual(r.get('X-TL-Auth'), 'invalid');
    assert.strictEqual(r.get('X-TL-Code'), undefined);
  }
  assert.strictEqual(db.get(`tale-light-auth/${DEV}/pending`), undefined, 'no pending code for a dead key');
  // the bound key of another (enforced) light with a stale clock: 401 invalid, no code, no data
  const b = await deviceState(kpOther, OTHER, { tsAbs: 37 });
  assert.strictEqual(b.statusCode, 401);
  assert.strictEqual(b.get('X-TL-Auth'), 'invalid');
  assert.strictEqual(b.get('X-TL-Code'), undefined);
  assert.strictEqual(b.body.tracks, undefined);
  // a tampered (bad-signature) stale request: no code
  const tq = await call(fns.talelightGetDeviceState, deviceReq(kpNew, 'deviceState', { deviceId: DEV, tsAbs: 37, tamper: true }));
  assert.strictEqual(tq.statusCode, 401);
  assert.strictEqual(tq.get('X-TL-Code'), undefined);
  // garbage timestamp: no signature check, no code
  const g = deviceReq(kpNew, 'deviceState', { deviceId: DEV });
  g.headers['x-tl-ts'] = '17x';
  const gr = await call(fns.talelightGetDeviceState, g);
  assert.strictEqual(gr.get('X-TL-Auth'), 'invalid');
  assert.strictEqual(gr.get('X-TL-Code'), undefined);
});

test('3.7.49: re-deleting a retired tombstone un-retires it and keeps every key', async () => {
  seed();
  await deleteDev();
  const r = await deviceState(kpNew, DEV, { tsAbs: 12 });
  await da.activate(adminStub, { deviceId: DEV, code: r.get('X-TL-Code'), uid: 'u1' });
  assert.ok(db.get(`tale-light-deleted/${DEV}/retired`));
  await deleteDev();
  const t = db.get(`tale-light-deleted/${DEV}`);
  assert.strictEqual(t.retired, undefined);
  assert.strictEqual(t.deletions, 2);
  assert.ok(isDeletedAnswer(await deviceState(kpNew, DEV)));
});

test('3.7.49 verifyRequest: clockOnly only for a correct signature over an unset / skewed timestamp', () => {
  const nowS = Math.floor(Date.now() / 1000);
  const mk = (o) => deviceReq(kpNew, 'deviceState', { deviceId: DEV, ...o });
  const unset = da.verifyRequest(mk({ tsAbs: 37 }), { deviceId: DEV, endpointName: 'deviceState', nowS });
  assert.strictEqual(unset.verdict, 'invalid');
  assert.strictEqual(unset.reason, 'bad-ts');
  assert.strictEqual(unset.clockOnly.kid, kpNew.kid);
  const skew = da.verifyRequest(mk({ tsSkew: 900 }), { deviceId: DEV, endpointName: 'deviceState', nowS });
  assert.strictEqual(skew.reason, 'ts-skew');
  assert.strictEqual(skew.skew, 900);
  assert.ok(skew.clockOnly);
  const bad = da.verifyRequest(mk({ tsAbs: 37, tamper: true }), { deviceId: DEV, endpointName: 'deviceState', nowS });
  assert.strictEqual(bad.reason, 'bad-ts');
  assert.strictEqual(bad.clockOnly, undefined);
  const fresh = da.verifyRequest(mk({}), { deviceId: DEV, endpointName: 'deviceState', nowS });
  assert.strictEqual(fresh.verdict, 'signed');
  assert.strictEqual(da.clockOnlyUnbound(unset, { key: { kid: kpNew.kid } }, null), false, 'bound key');
  assert.strictEqual(da.clockOnlyUnbound(unset, null, { kids: { [kpNew.kid]: 'bound' } }), false, 'tombstoned key');
  assert.strictEqual(da.clockOnlyUnbound(unset, null, null), true);
  assert.strictEqual(da.clockOnlyUnbound(fresh, null, null), false, 'only for invalid');
});
