'use strict';
// node --test test/private_audio.test.js   (from firebase/functions)
// the audio bucket is private. Audio links are V4 signed URLs:
//  - deviceState / trackUrl: only for a request signed by THIS light's bound
//    key, only for its own tales (object path <deviceId>/...);
//  - audioUrl: members of the light (any role) and admins only;
//  - Delete erases the MP3; firmware is served only from the public fw bucket.
// Real index.js handlers on an in-memory RTDB + in-memory Storage.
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
  const failPaths = new Set();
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
    remove: async () => setAt(p, null),
    update: async (u) => { for (const [k, v] of Object.entries(u)) setAt(p ? `${p}/${k}` : k, v); },
    child: (c) => ref(p ? `${p}/${c}` : c),
    transaction: async (fn) => {
      const cur = get(p);
      const next = fn(cur === undefined ? null : clone(cur));
      if (next !== undefined) setAt(p, next);
      return { committed: next !== undefined, snapshot: snap(split(p).pop(), get(p)) };
    },
  });
  return { ref, root, get, failPaths };
}

const db = makeDb();
const gcs = require('./storage_stub').makeStorage();
const tokens = {
  'admin-token': { uid: 'adminUid', email: 'admin@example.com' },
  'owner-token': { uid: 'u1', email: 'owner@example.com' },
  'kin-token': { uid: 'u2', email: 'kin@example.com' },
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
function deviceReq(kp, endpoint, { deviceId, query = {}, tamper } = {}) {
  const q = { deviceId, ...query };
  const url = `/api/talelight/${endpoint}?${Object.entries(q).map(([k, v]) => `${k}=${v}`).join('&')}`;
  const req = { method: 'GET', originalUrl: url, url, query: q, body: {}, rawBody: Buffer.alloc(0), headers: {} };
  if (kp) {
    const ts = Math.floor(Date.now() / 1000);
    const msg = da.canonicalString({ deviceId, method: 'GET', endpoint: da.signedEndpoint(endpoint, url), ts,
      bodySha256Hex: da.sha256(Buffer.alloc(0)).toString('hex') });
    req.headers = { 'x-tl-kid': kp.kid, 'x-tl-pub': kp.pub, 'x-tl-ts': String(ts),
      'x-tl-sig': da.b64url(crypto.sign(null, Buffer.from(msg), kp.priv)) };
    if (tamper) req.originalUrl += '&x=1';
  }
  return req;
}
async function call(handler, req) { const res = makeRes(); await handler(req, res); return res; }
const userGet = (token, query) => ({ method: 'GET', headers: token ? { authorization: `Bearer ${token}` } : {}, query, body: {} });
const userPost = (token, body) => ({ method: 'POST', headers: { authorization: `Bearer ${token}` }, body, query: {} });
const deviceState = (kp, deviceId, o) => call(fns.talelightGetDeviceState, deviceReq(kp, 'deviceState', { deviceId, ...o }));
const trackUrl = (kp, deviceId, trackId, o) => call(fns.talelightTrackUrl, deviceReq(kp, 'trackUrl', { deviceId, query: { trackId }, ...o }));
const audioUrl = (token, deviceId, trackId, download) =>
  call(fns.talelightAudioUrl, userGet(token, { deviceId, trackId, ...(download ? { download: '1' } : {}) }));

const AUDIO = aa.AUDIO_BUCKET, FW = aa.FW_BUCKET;
const DEV = 'PAtestPrivateAudio000001';
const OTHER = 'PAtestOtherLight00000001';
const REG = 'PAtestRegisteredLight001';   // bound key, state 'registered' (gate lets unsigned through)
const kpDev = keypair(21), kpOther = keypair(22), kpReg = keypair(23), kpStranger = keypair(24);

function seed() {
  for (const k of Object.keys(db.root)) delete db.root[k];
  gcs.reset();
  const tale = (dev, id, extra) => ({ label: `Tale ${id}`, fileUrl: aa.internalFileUrl(`${dev}/${id}.mp3`), sentAt: 5,
    senderUid: 'u1', senderName: 'Z', durationSeconds: 60, playOrder: 1, ...extra });
  db.root['tale-light'] = {
    config: { admins: 'admin@example.com', deviceAuth: { mode: 'on', defaultNew: 'activation-required' },
      activeFirmware: { PCBV3: '3_7_53' } },
    firmware: { PCBV3: { '3_7_53': { version: '3.7.53', url: `https://storage.googleapis.com/${AUDIO}/firmware/PCBV3/3_7_53.bin` } } },
    [DEV]: { members: { u1: { role: 'primary' }, u2: { role: 'secondary' } }, tracks: {
      t1: tale(DEV, 't1'),
      // earlier record: plain public URL
      t2: { ...tale(DEV, 't2'), fileUrl: `https://storage.googleapis.com/${AUDIO}/${DEV}/t2.mp3` },
      tdel: tale(DEV, 'tdel', { deleted: true, deletedAt: 1 }),
      thid: tale(DEV, 'thid', { hidden: true }),
      // a record pointing at ANOTHER light's object is never signed as such
      tevil: { ...tale(DEV, 'tevil'), fileUrl: aa.internalFileUrl(`${OTHER}/o1.mp3`) },
      ghost: { wasPlayed: true },
    } },
    [OTHER]: { members: { u9: { role: 'primary' } }, tracks: { o1: tale(OTHER, 'o1') } },
    [REG]: { members: { u1: { role: 'primary' } }, tracks: { r1: tale(REG, 'r1') } },
  };
  db.root['tale-light-auth'] = {
    [DEV]: { state: 'enforced', requireActivation: true, key: { kid: kpDev.kid, pub: kpDev.pub, boundAt: 1 } },
    [OTHER]: { state: 'enforced', requireActivation: true, key: { kid: kpOther.kid, pub: kpOther.pub, boundAt: 1 } },
    [REG]: { state: 'registered', requireActivation: false, key: { kid: kpReg.kid, pub: kpReg.pub, boundAt: 1 } },
  };
  for (const id of ['t1', 't2', 'tdel', 'thid', 'tevil']) gcs.put(AUDIO, `${DEV}/${id}.mp3`, 1000);
  gcs.put(AUDIO, `${OTHER}/o1.mp3`, 1000);
  gcs.put(AUDIO, `${REG}/r1.mp3`, 1000);
  gcs.put(AUDIO, 'firmware/PCBV3/3_7_53.bin', 2000);
}
const isSignedFor = (url, objectPath) =>
  url.startsWith(`https://storage.googleapis.com/${AUDIO}/${objectPath}?`) && url.includes('X-Goog-Signature=');

// ── the light ───────────────────────────────────────────────────────────────
test('deviceState signed by the bound key: signed URL per own tale, trimmed fields, no-store', async () => {
  seed();
  const t0 = Date.now();
  const r = await deviceState(kpDev, DEV);
  assert.strictEqual(r.statusCode, 200, JSON.stringify(r.body));
  assert.strictEqual(r.get('X-TL-Auth'), 'ok');
  assert.strictEqual(r.get('Cache-Control'), 'no-store');
  const ids = r.body.tracks.map((t) => t.trackId).sort();
  assert.deepStrictEqual(ids, ['t1', 't2', 'tevil'], 'no deleted / hidden / ghost tales');
  for (const t of r.body.tracks) {
    assert.ok(isSignedFor(t.fileUrl, `${DEV}/${t.trackId}.mp3`), t.fileUrl);
    assert.deepStrictEqual(Object.keys(t).sort(), ['durationSeconds', 'fileUrl', 'label', 'playOrder', 'sentAt', 'trackId']);
  }
  assert.ok(!r.body.tracks.find((t) => t.fileUrl.includes(OTHER)), 'a record pointing at another light is signed for its own path');
  for (const s of gcs.calls.signed) {
    assert.strictEqual(s.bucket, AUDIO);
    assert.ok(s.path.startsWith(`${DEV}/`));
    assert.strictEqual(s.version, 'v4');
    assert.strictEqual(s.action, 'read');
    assert.ok(s.expires >= t0 + aa.DEVICE_URL_TTL_MS && s.expires <= Date.now() + aa.DEVICE_URL_TTL_MS);
  }
  assert.strictEqual(aa.DEVICE_URL_TTL_MS, 60 * 60 * 1000);
  // a signed URL fits the firmware's limits (DL_URL_MAX 1536, 2 KB per-element pool)
  for (const t of r.body.tracks) assert.ok(JSON.stringify(t).length < 1400, String(JSON.stringify(t).length));
});

test('deviceState: unsigned / other light\'s key / tampered -> 401, no tales, nothing signed', async () => {
  seed();
  for (const [name, r] of [
    ['unsigned', await deviceState(null, DEV)],
    ['other light key', await deviceState(kpOther, DEV)],
    ['stranger key', await deviceState(kpStranger, DEV)],
    ['tampered', await deviceState(kpDev, DEV, { tamper: true })],
  ]) {
    assert.strictEqual(r.statusCode, 401, name);
    assert.ok(!r.body || !r.body.tracks, name);
  }
  assert.strictEqual(gcs.calls.signed.length, 0);
});

test('deviceState: a registered (not enforced) light -- unsigned request is let through by the gate but gets 401, signed gets URLs', async () => {
  seed();
  const u = await deviceState(null, REG);
  assert.strictEqual(u.statusCode, 401);
  assert.deepStrictEqual(u.body, { error: 'signature-required', auth: 'unsigned' });
  const s = await deviceState(kpReg, REG);
  assert.strictEqual(s.statusCode, 200);
  assert.ok(isSignedFor(s.body.tracks[0].fileUrl, `${REG}/r1.mp3`));
});

test('deviceState: signing failure -> 503 (light keeps its cache), never a tale without a URL', async () => {
  seed();
  gcs.setFailSigning(true);
  const r = await deviceState(kpDev, DEV);
  assert.strictEqual(r.statusCode, 503);
  assert.ok(!r.body.tracks);
});

test('deviceState: device-auth gate failure (RTDB) -> 503, not 200', async () => {
  seed();
  db.failPaths.add('tale-light-auth');
  const r = await deviceState(kpDev, DEV);
  assert.strictEqual(r.statusCode, 503);
  db.failPaths.clear();
});

test('rollback flag legacyPublicUrls: unsigned requests get plain public URLs again', async () => {
  seed();
  db.root['tale-light'].config.audioAccess = { legacyPublicUrls: true };
  const r = await deviceState(null, REG);
  assert.strictEqual(r.statusCode, 200);
  assert.strictEqual(r.body.tracks[0].fileUrl, `https://storage.googleapis.com/${AUDIO}/${REG}/r1.mp3`);
  const s = await deviceState(kpReg, REG);
  assert.ok(isSignedFor(s.body.tracks[0].fileUrl, `${REG}/r1.mp3`), 'a signed request still gets a signed URL');
});

test('trackUrl: fresh signed URL for an own live tale only', async () => {
  seed();
  const ok = await trackUrl(kpDev, DEV, 't2');
  assert.strictEqual(ok.statusCode, 200, JSON.stringify(ok.body));
  assert.ok(isSignedFor(ok.body.url, `${DEV}/t2.mp3`));
  assert.ok(Math.abs(ok.body.expiresAt - (Date.now() + aa.DEVICE_URL_TTL_MS)) < 5000);
  assert.strictEqual(ok.get('Cache-Control'), 'no-store');
  for (const id of ['tdel', 'thid', 'ghost', 'o1', 'nope']) {
    assert.strictEqual((await trackUrl(kpDev, DEV, id)).statusCode, 404, id);
  }
  assert.strictEqual((await trackUrl(null, DEV, 't1')).statusCode, 401, 'unsigned');
  assert.strictEqual((await trackUrl(kpOther, DEV, 't1')).statusCode, 401, "another light's key");
  assert.strictEqual((await trackUrl(kpOther, OTHER, 't1')).statusCode, 404, "another light asking for DEV's tale id");
  assert.strictEqual((await trackUrl(null, REG, 'r1')).statusCode, 401, 'registered light, unsigned');
  assert.ok(gcs.calls.signed.every((s) => s.path === `${DEV}/t2.mp3`));
});

// ── web app / admin ─────────────────────────────────────────────────────────
test('audioUrl: members (any role) + admins get a 15 min signed URL; strangers / no token do not', async () => {
  seed();
  const p = await audioUrl('owner-token', DEV, 't1');
  assert.strictEqual(p.statusCode, 200);
  assert.ok(isSignedFor(p.body.url, `${DEV}/t1.mp3`));
  assert.ok(Math.abs(p.body.expiresAt - (Date.now() + aa.WEB_URL_TTL_MS)) < 5000);
  assert.strictEqual(aa.WEB_URL_TTL_MS, 15 * 60 * 1000);
  assert.ok(p.body.url.includes('response-content-disposition=inline'));
  const kin = await audioUrl('kin-token', DEV, 't1', true);
  assert.strictEqual(kin.statusCode, 200, 'secondary member');
  assert.ok(decodeURIComponent(kin.body.url).includes('attachment; filename="Tale t1.mp3"'), kin.body.url);
  assert.strictEqual((await audioUrl('admin-token', DEV, 't1')).statusCode, 200, 'admin (not a member)');
  assert.strictEqual((await audioUrl('stranger-token', DEV, 't1')).statusCode, 403);
  assert.strictEqual((await audioUrl(null, DEV, 't1')).statusCode, 401);
  assert.strictEqual((await audioUrl('owner-token', DEV, 'tdel')).statusCode, 404, 'member: deleted tale');
  assert.strictEqual((await audioUrl('owner-token', DEV, 'thid')).statusCode, 200, 'hidden tales still play on the web');
  assert.strictEqual((await audioUrl('owner-token', DEV, 'ghost')).statusCode, 404);
  assert.strictEqual((await audioUrl('stranger-token', OTHER, 'o1')).statusCode, 200, 'the stranger is the OTHER light\'s owner');
  assert.strictEqual((await audioUrl('stranger-token', OTHER, 't1')).statusCode, 404, "DEV's tale id under OTHER");
});

test('renameTrack: RTDB only, no Storage write; the next download is named after the NEW label', async () => {
  seed();
  const r = await call(fns.talelightRenameTrack, userPost('owner-token', { deviceId: DEV, trackId: 't1', label: '  האיש הקטן 2  ' }));
  assert.strictEqual(r.statusCode, 200, String(r.body));
  assert.strictEqual(db.get(`tale-light/${DEV}/tracks/t1/label`), 'האיש הקטן 2');
  assert.deepStrictEqual(gcs.calls.metadata, [], 'no setMetadata: the runtime SA only reads the audio bucket');
  const d = await audioUrl('kin-token', DEV, 't1', true);
  assert.strictEqual(d.statusCode, 200);
  const cd = decodeURIComponent(d.body.url.match(/response-content-disposition=([^&]*)/)[1]);
  assert.strictEqual(cd, require('../content_disposition').audioContentDisposition('האיש הקטן 2'));
  assert.ok(cd.includes(`filename*=UTF-8''${encodeURIComponent('האיש הקטן 2.mp3')}`), cd);
  assert.strictEqual((await call(fns.talelightRenameTrack, userPost('kin-token', { deviceId: DEV, trackId: 't1', label: 'x' }))).statusCode, 403,
    'secondary cannot rename');
});

test('allTracks / adminTracks never carry a storage reference', async () => {
  seed();
  const a = await call(fns.talelightGetAllTracks, userGet('owner-token', { deviceId: DEV }));
  assert.strictEqual(a.statusCode, 200);
  assert.ok(a.body.tracks.length >= 3);
  for (const t of a.body.tracks) { assert.ok(!('fileUrl' in t)); assert.strictEqual(t.hasAudio, true); }
  const ad = await call(fns.talelightAdminTracks, userGet('admin-token', { deviceId: DEV }));
  assert.strictEqual(ad.statusCode, 200);
  for (const t of ad.body.tracks) assert.ok(!('fileUrl' in t));
  assert.strictEqual(ad.body.tracks.find((t) => t.trackId === 'ghost').ghost, true);
  assert.strictEqual(ad.body.tracks.find((t) => t.trackId === 'ghost').hasAudio, false);
});

// ── hard delete ─────────────────────────────────────────────────────────────
test('deleteTrack erases the MP3; the record stays (deleted + audioErasedAt); no undelete; ghost purge unchanged', async () => {
  seed();
  const r = await call(fns.talelightDeleteTrack, userPost('owner-token', { deviceId: DEV, trackId: 't1' }));
  assert.strictEqual(r.statusCode, 200, JSON.stringify(r.body));
  assert.deepStrictEqual(r.body, { ok: true, audioErased: true });
  assert.ok(!gcs.has(AUDIO, `${DEV}/t1.mp3`), 'object gone');
  const rec = db.get(`tale-light/${DEV}/tracks/t1`);
  assert.strictEqual(rec.deleted, true);
  assert.ok(rec.audioErasedAt > 0);
  assert.ok(rec.fileUrl, 'record keeps its content marker (not a ghost)');
  assert.ok(!(await deviceState(kpDev, DEV)).body.tracks.find((t) => t.trackId === 't1'));
  assert.strictEqual((await audioUrl('admin-token', DEV, 't1')).statusCode, 410);
  const un = await call(fns.talelightAdminSetTrackDeleted, userPost('admin-token', { deviceId: DEV, trackId: 't1', deleted: false }));
  assert.strictEqual(un.statusCode, 409);
  assert.strictEqual(db.get(`tale-light/${DEV}/tracks/t1/deleted`), true);
  // the secondary member can't delete
  const kin = await call(fns.talelightDeleteTrack, userPost('kin-token', { deviceId: DEV, trackId: 't2' }));
  assert.strictEqual(kin.statusCode, 403);
  assert.ok(gcs.has(AUDIO, `${DEV}/t2.mp3`));
  // a earlier public-URL record is erased at its own path
  const old = await call(fns.talelightAdminSetTrackDeleted, userPost('admin-token', { deviceId: DEV, trackId: 't2', deleted: true }));
  assert.strictEqual(old.statusCode, 200);
  assert.ok(!gcs.has(AUDIO, `${DEV}/t2.mp3`));
  // ghost: still refused by Delete (409), still purgeable
  assert.strictEqual((await call(fns.talelightDeleteTrack, userPost('owner-token', { deviceId: DEV, trackId: 'ghost' }))).statusCode, 409);
  const pg = await call(fns.talelightAdminPurgeTrack, userPost('admin-token', { deviceId: DEV, trackId: 'ghost' }));
  assert.strictEqual(pg.statusCode, 200);
  assert.strictEqual(db.get(`tale-light/${DEV}/tracks/ghost`), undefined);
  // a record pointing at another light's object never deletes that object
  await call(fns.talelightDeleteTrack, userPost('owner-token', { deviceId: DEV, trackId: 'tevil' }));
  assert.ok(gcs.has(AUDIO, `${OTHER}/o1.mp3`), "the other light's audio is untouched");
  assert.ok(!gcs.has(AUDIO, `${DEV}/tevil.mp3`));
});

test('adminDeleteDevice deletes every audio object of that light only', async () => {
  seed();
  const r = await call(fns.talelightAdminDeleteDevice, userPost('admin-token', { deviceId: DEV }));
  assert.strictEqual(r.statusCode, 200);
  assert.deepStrictEqual(r.body.audio, { objects: 5, deleted: 5 });
  assert.ok(![...gcs.objects.keys()].some((k) => k.startsWith(`${AUDIO}/${DEV}/`)));
  assert.ok(gcs.has(AUDIO, `${OTHER}/o1.mp3`));
});

// ── firmware ────────────────────────────────────────────────────────────────
test('checkUpdate only offers the public firmware bucket; an old-bucket record is healed (copied + url rewritten)', async () => {
  seed();
  const probe = 'PAprobeFwHeal00000000001';
  const r = await call(fns.talelightCheckUpdate, { method: 'GET', headers: {}, body: {},
    query: { deviceId: probe, version: '3.7.52', hwId: 'PCBV3' }, originalUrl: '/api/talelight/checkUpdate' });
  const url = `https://storage.googleapis.com/${FW}/firmware/PCBV3/3_7_53.bin`;
  assert.deepStrictEqual(r.body, { updateAvailable: true, version: '3.7.53', url });
  assert.ok(gcs.has(FW, 'firmware/PCBV3/3_7_53.bin'));
  assert.strictEqual(db.get('tale-light/firmware/PCBV3/3_7_53/url'), url);
  const again = await call(fns.talelightCheckUpdate, { method: 'GET', headers: {}, body: {},
    query: { deviceId: probe, version: '3.7.52', hwId: 'PCBV3' }, originalUrl: '/api/talelight/checkUpdate' });
  assert.strictEqual(again.body.url, url);
  assert.strictEqual(gcs.calls.copied.length, 1, 'copied once');
  // a binary in neither bucket: no update offered (never a dangling URL)
  db.root['tale-light'].firmware.PCBV3['3_7_53'].url = `https://storage.googleapis.com/${AUDIO}/firmware/PCBV3/3_7_99.bin`;
  gcs.objects.clear();
  const none = await call(fns.talelightCheckUpdate, { method: 'GET', headers: {}, body: {},
    query: { deviceId: probe, version: '3.7.52', hwId: 'PCBV3' }, originalUrl: '/api/talelight/checkUpdate' });
  assert.deepStrictEqual(none.body, { updateAvailable: false });
});

test('audio_access helpers', () => {
  assert.strictEqual(aa.objectPathFromRef(`gs://${AUDIO}/a/b.mp3`), 'a/b.mp3');
  assert.strictEqual(aa.objectPathFromRef(`https://storage.googleapis.com/${AUDIO}/a/b%20c.mp3?n=x`), 'a/b c.mp3');
  assert.strictEqual(aa.objectPathFromRef('https://evil.example/a.mp3'), null);
  assert.strictEqual(aa.trackObjectPath('D', 't', { fileUrl: `gs://${AUDIO}/E/t.mp3` }), 'D/t.mp3');
  assert.strictEqual(aa.trackObjectPath('D', 't', { fileUrl: `gs://${AUDIO}/D/../E/t.mp3` }), 'D/t.mp3');
  assert.strictEqual(aa.trackObjectPath('D', 't', { fileUrl: `gs://${AUDIO}/D/x.mp3` }), 'D/x.mp3');
  assert.deepStrictEqual(aa.firmwareRefFromUrl(`https://storage.googleapis.com/${FW}/firmware/PCBV3/3_7_1.bin`),
    { bucket: FW, path: 'firmware/PCBV3/3_7_1.bin' });
  assert.strictEqual(aa.firmwareRefFromUrl('https://x/y.bin'), null);
  const c = aa.clientTrack('t', { fileUrl: 'gs://b/p', label: 'x', audioErasedAt: 3 });
  assert.deepStrictEqual(c, { trackId: 't', label: 'x', audioErasedAt: 3, hasAudio: false });
});
