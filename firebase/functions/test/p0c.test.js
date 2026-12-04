'use strict';
// node --test test/p0c.test.js   (from firebase/functions)
// t_f75ac6e8 (security P0c):
//  - allTracks: members of the light (any role) and admins only; any other
//    signed-in account 403 (deviceIds are public);
//  - syncPlayed: only a request signed by the light's bound key (as
//    deviceState), and only for tales that exist under that light (no stubs);
//  - touchCollect: only a request signed by the light's bound key;
//  - markPlayed, bumpTrack, counters: removed (no caller anywhere);
//  - revokeInvites: primary only, kills every invite, members keep access.
// Real index.js handlers on an in-memory RTDB.
const test = require('node:test');
const assert = require('node:assert');
const crypto = require('crypto');
const fs = require('fs');
const path = require('path');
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
    key: split(p).pop() || null,
    once: async () => snap(split(p).pop() || null, get(p)),
    set: async (v) => setAt(p, v),
    remove: async () => setAt(p, null),
    update: async (u) => { for (const [k, v] of Object.entries(u)) setAt(p ? `${p}/${k}` : k, v); },
    child: (c) => ref(p ? `${p}/${c}` : c),
    push: () => ref(`${p ? p + '/' : ''}push${++pushN}`),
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
const gcs = require('./storage_stub').makeStorage();
const tokens = {
  'admin-token': { uid: 'adminUid', email: 'admin@example.com' },
  'owner-token': { uid: 'u1', email: 'owner@example.com' },
  'kin-token': { uid: 'u2', email: 'kin@example.com' },
  'joiner-token': { uid: 'u3', email: 'joiner@example.com', name: 'Joiner' },
  'stranger-token': { uid: 'u9', email: 'stranger@example.com' },
};
const stubs = {
  'firebase-functions/v2/https': { onRequest: (opts, handler) => handler },
  'firebase-admin': {
    initializeApp() {},
    database: Object.assign(() => db, { ServerValue: { increment: (n) => ({ __inc: n }) } }),
    storage: gcs.storage,
    auth: () => ({ verifyIdToken: async (t) => { if (!tokens[t]) throw new Error('bad token'); return tokens[t]; } }),
  },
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
const aa = require('../audio_access');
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
// A device POST through Hosting, signed like the firmware does.
function devicePost(kp, endpoint, deviceId, body, { tamper } = {}) {
  const url = `/api/talelight/${endpoint}`;
  const raw = JSON.stringify(body);
  const req = { method: 'POST', originalUrl: url, url, query: {}, body, rawBody: Buffer.from(raw), headers: {} };
  if (kp) {
    const ts = Math.floor(Date.now() / 1000);
    const msg = da.canonicalString({ deviceId, method: 'POST', endpoint: da.signedEndpoint(endpoint, url), ts,
      bodySha256Hex: da.sha256(Buffer.from(raw)).toString('hex') });
    req.headers = { 'x-tl-kid': kp.kid, 'x-tl-pub': kp.pub, 'x-tl-ts': String(ts),
      'x-tl-sig': da.b64url(crypto.sign(null, Buffer.from(msg), kp.priv)) };
    if (tamper) req.rawBody = Buffer.from(raw + ' ');
  }
  return req;
}
async function call(handler, req) { const res = makeRes(); await handler(req, res); return res; }
const userGet = (token, query) => ({ method: 'GET', headers: token ? { authorization: `Bearer ${token}` } : {}, query, body: {} });
const userPost = (token, body) => ({ method: 'POST', headers: { authorization: `Bearer ${token}` }, body, query: {} });
const allTracks = (token, deviceId) => call(fns.talelightGetAllTracks, userGet(token, { deviceId }));
const syncPlayed = (kp, deviceId, body, o) =>
  call(fns.talelightSyncPlayed, devicePost(kp, 'syncPlayed', deviceId, { deviceId, ...body }, o));
const touchCollect = (kp, deviceId, o) => call(fns.talelightTouchCollect, devicePost(kp, 'touchCollect', deviceId,
  { deviceId, hwId: 'PCBV3', fwVersion: '3.7.53-tc', wakeCause: 4, pollMs: 100, sampleCount: 2,
    samples: [{ t: 0, raw: 41000 }, { t: 100, raw: 41020 }] }, o));

const DEV = 'P0ctestLight000000000001';
const REG = 'P0ctestRegistered0000001';   // bound key, state 'registered' (gate lets unsigned through)
const OPEN = 'P0ctestUnseenLight000001';  // no tale-light-auth record at all
const kpDev = keypair(31), kpReg = keypair(32), kpStranger = keypair(33);

function seed() {
  for (const k of Object.keys(db.root)) delete db.root[k];
  gcs.reset();
  const tale = (dev, id, extra) => ({ label: `Tale ${id}`, fileUrl: aa.internalFileUrl(`${dev}/${id}.mp3`), sentAt: 5,
    senderUid: 'u1', senderName: 'Grandma', durationSeconds: 60, playOrder: 1, ...extra });
  db.root['tale-light'] = {
    config: { admins: 'admin@example.com', deviceAuth: { mode: 'on', defaultNew: 'activation-required' } },
    'device-owners': { [DEV]: 'u1' },
    [DEV]: {
      members: { u1: { role: 'primary', name: 'Owner' }, u2: { role: 'secondary', name: 'Kin' } },
      invites: { tokA: { createdBy: 'u1', createdAt: 1, expiresAt: Date.now() + 86400000 },
        tokB: { createdBy: 'u1', createdAt: 2, expiresAt: Date.now() + 86400000 } },
      counters: { story: 3, joke: 1 },
      tracks: { t1: tale(DEV, 't1'), t2: tale(DEV, 't2'), tdel: tale(DEV, 'tdel', { deleted: true }),
        ghost: { wasPlayed: true } },
    },
    [REG]: { members: { u1: { role: 'primary' } }, tracks: { r1: tale(REG, 'r1') } },
  };
  db.root['tale-light-auth'] = {
    [DEV]: { state: 'enforced', requireActivation: true, key: { kid: kpDev.kid, pub: kpDev.pub, boundAt: 1 } },
    [REG]: { state: 'registered', requireActivation: false, key: { kid: kpReg.kid, pub: kpReg.pub, boundAt: 1 } },
  };
}

// ── allTracks ───────────────────────────────────────────────────────────────
test('allTracks: primary, secondary and admin (not a member) -> 200 with the list', async () => {
  seed();
  for (const tok of ['owner-token', 'kin-token', 'admin-token']) {
    const r = await allTracks(tok, DEV);
    assert.strictEqual(r.statusCode, 200, `${tok}: ${r.body}`);
    assert.deepStrictEqual(r.body.tracks.map((t) => t.trackId).sort(), ['t1', 't2'], tok);
    assert.strictEqual(r.get('Cache-Control'), 'no-store');
  }
});

test('allTracks: a signed-in non-member -> 403, no tale list, no labels or sender names', async () => {
  seed();
  const r = await allTracks('stranger-token', DEV);
  assert.strictEqual(r.statusCode, 403);
  assert.ok(typeof r.body === 'string' && !r.body.includes('Grandma') && !r.body.includes('Tale'));
  // a light with no members at all, too
  const o = await allTracks('stranger-token', OPEN);
  assert.strictEqual(o.statusCode, 403);
});

test('allTracks: no / bad token -> 401; bad deviceId -> 400', async () => {
  seed();
  assert.strictEqual((await allTracks(null, DEV)).statusCode, 401);
  assert.strictEqual((await allTracks('forged', DEV)).statusCode, 401);
  assert.strictEqual((await allTracks('owner-token', 'bad/id')).statusCode, 400);
});

test('allTracks: an invite-link joiner gets 403 before joining and 200 right after registerDevice', async () => {
  seed();
  assert.strictEqual((await allTracks('joiner-token', DEV)).statusCode, 403);
  const j = await call(fns.talelightRegisterDevice, userPost('joiner-token', { deviceId: DEV, invite: 'tokA' }));
  assert.strictEqual(j.statusCode, 200, JSON.stringify(j.body));
  assert.strictEqual(j.body.role, 'secondary');
  const r = await allTracks('joiner-token', DEV);
  assert.strictEqual(r.statusCode, 200);
  assert.strictEqual(r.body.tracks.length, 2);
});

test('allTracks: a removed member loses the list (403)', async () => {
  seed();
  const rm = await call(fns.talelightRemoveMember, userPost('owner-token', { deviceId: DEV, uid: 'u2' }));
  assert.strictEqual(rm.statusCode, 200);
  assert.strictEqual((await allTracks('kin-token', DEV)).statusCode, 403);
});

// ── syncPlayed ──────────────────────────────────────────────────────────────
test('syncPlayed signed by the bound key: writes flags for known tales only, never a stub', async () => {
  seed();
  const r = await syncPlayed(kpDev, DEV, { played: ['t1', 'nope', 'ghost'], unplayed: [], pinned: ['t2', 'nope2'], unpinned: [] });
  assert.strictEqual(r.statusCode, 200, JSON.stringify(r.body));
  assert.strictEqual(r.body.ignored, 3);
  const tr = db.root['tale-light'][DEV].tracks;
  assert.strictEqual(tr.t1.wasPlayed, true);
  assert.strictEqual(tr.t2.pinned, true);
  assert.ok(!('nope' in tr) && !('nope2' in tr), 'no stub records for unknown ids');
  assert.deepStrictEqual(tr.ghost, { wasPlayed: true }, 'a ghost is not extended');
});

test('syncPlayed: unsigned / stranger key / tampered body -> 401, nothing written', async () => {
  seed();
  const before = JSON.stringify(db.root['tale-light'][DEV].tracks);
  for (const [name, r] of [
    ['unsigned', await syncPlayed(null, DEV, { played: ['t1', 'x1'] })],
    ['stranger key', await syncPlayed(kpStranger, DEV, { played: ['t1', 'x1'] })],
    ['tampered', await syncPlayed(kpDev, DEV, { played: ['t1', 'x1'] }, { tamper: true })],
  ]) {
    assert.strictEqual(r.statusCode, 401, `${name}: ${JSON.stringify(r.body)}`);
  }
  assert.strictEqual(JSON.stringify(db.root['tale-light'][DEV].tracks), before);
});

test('syncPlayed: a registered (not enforced) light -- unsigned is let through by the gate but gets 401; signed 200', async () => {
  seed();
  const u = await syncPlayed(null, REG, { played: ['r1'] });
  assert.strictEqual(u.statusCode, 401);
  assert.deepStrictEqual(u.body, { error: 'signature-required', auth: 'unsigned' });
  assert.ok(!db.root['tale-light'][REG].tracks.r1.wasPlayed);
  const s = await syncPlayed(kpReg, REG, { played: ['r1'] });
  assert.strictEqual(s.statusCode, 200);
  assert.strictEqual(db.root['tale-light'][REG].tracks.r1.wasPlayed, true);
});

test('syncPlayed: auth mode off still needs the bound key (no unsigned writes)', async () => {
  seed();
  db.root['tale-light'].config.deviceAuth.mode = 'off';
  assert.strictEqual((await syncPlayed(null, DEV, { played: ['t1'] })).statusCode, 401);
  assert.strictEqual((await syncPlayed(kpDev, DEV, { played: ['t1'] })).statusCode, 200);
});

test('syncPlayed: the legacyPublicUrls rollback switch reopens it together with deviceState (still no stubs)', async () => {
  seed();
  db.root['tale-light'].config.deviceAuth.mode = 'off';
  db.root['tale-light'].config.audioAccess = { legacyPublicUrls: true };
  const r = await syncPlayed(null, DEV, { played: ['t1', 'nope'] });
  assert.strictEqual(r.statusCode, 200);
  assert.strictEqual(db.root['tale-light'][DEV].tracks.t1.wasPlayed, true);
  assert.ok(!('nope' in db.root['tale-light'][DEV].tracks));
});

// ── touchCollect ────────────────────────────────────────────────────────────
test('touchCollect: signed by the bound key -> stored; unsigned / stranger / tampered -> 401, nothing stored', async () => {
  seed();
  for (const [name, r] of [
    ['unsigned', await touchCollect(null, DEV)],
    ['stranger key', await touchCollect(kpStranger, DEV)],
    ['tampered', await touchCollect(kpDev, DEV, { tamper: true })],
    ['registered light, unsigned', await touchCollect(null, REG)],
    ['unseen light, unsigned', await touchCollect(null, OPEN)],
  ]) {
    assert.strictEqual(r.statusCode, 401, `${name}: ${r.statusCode} ${JSON.stringify(r.body)}`);
  }
  assert.ok(!db.root['tale-light-touch-collect']);
  const ok = await touchCollect(kpDev, DEV);
  assert.strictEqual(ok.statusCode, 200, JSON.stringify(ok.body));
  const runs = db.root['tale-light-touch-collect'][DEV];
  assert.strictEqual(Object.keys(runs).length, 1);
  assert.strictEqual(Object.values(runs)[0].samples.length, 2);
});

// ── removed endpoints ───────────────────────────────────────────────────────
test('markPlayed, bumpTrack and counters are gone (handlers + Hosting rewrites)', () => {
  for (const n of ['talelightMarkPlayed', 'talelightBumpTrack', 'talelightGetCounters']) {
    assert.strictEqual(fns[n], undefined, n);
  }
  const fb = JSON.parse(fs.readFileSync(path.join(__dirname, '..', '..', 'firebase.json'), 'utf8'));
  const rw = fb.hosting.rewrites;
  for (const src of ['/api/talelight/markPlayed', '/api/talelight/bumpTrack', '/api/talelight/counters']) {
    assert.ok(!rw.find((r) => r.source === src), src);
  }
  // every rewritten function exists
  for (const r of rw) if (r.function) assert.strictEqual(typeof fns[r.function], 'function', r.function);
  assert.ok(rw.find((r) => r.source === '/api/talelight/revokeInvites'));
});

// ── revokeInvites (now wired into the share panel) ─────────────────────────
test('revokeInvites: primary kills every invite link; members keep access; a new link can be made', async () => {
  seed();
  const r = await call(fns.talelightRevokeInvites, userPost('owner-token', { deviceId: DEV }));
  assert.strictEqual(r.statusCode, 200);
  assert.ok(!db.root['tale-light'][DEV].invites);
  // the old link no longer lets anyone join
  const j = await call(fns.talelightRegisterDevice, userPost('joiner-token', { deviceId: DEV, invite: 'tokA' }));
  assert.strictEqual(j.statusCode, 403);
  assert.deepStrictEqual(j.body, { error: 'invite-required' });
  assert.strictEqual((await allTracks('joiner-token', DEV)).statusCode, 403);
  // existing members are unaffected
  assert.strictEqual((await allTracks('kin-token', DEV)).statusCode, 200);
  // the share panel's next createInvite makes a fresh token
  const c = await call(fns.talelightCreateInvite, userPost('owner-token', { deviceId: DEV }));
  assert.strictEqual(c.statusCode, 200);
  assert.ok(!['tokA', 'tokB'].includes(c.body.token));
});

test('revokeInvites: secondary / stranger -> 403, invites untouched', async () => {
  seed();
  for (const tok of ['kin-token', 'stranger-token']) {
    const r = await call(fns.talelightRevokeInvites, userPost(tok, { deviceId: DEV }));
    assert.strictEqual(r.statusCode, 403, tok);
  }
  assert.deepStrictEqual(Object.keys(db.root['tale-light'][DEV].invites).sort(), ['tokA', 'tokB']);
});
