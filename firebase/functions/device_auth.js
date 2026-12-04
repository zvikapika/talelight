'use strict';
// TaleLight device authentication, Option A (t_a2299c48, FW 3.7.21).
// Design: docs/privacy/device-auth-option-a.md.
//
// Each light makes its own Ed25519 key and signs every API request. The
// signature proves which key sent it; the light's primary owner binds that
// key to the deviceId by typing the activation code the light shows on its
// screen. Per-device state none | registered | enforced decides whether an
// unsigned / badly signed request is still served (log-only) or gets 401.
//
// Everything here except the gate/endpoint glue is pure and unit-tested
// (test/device_auth.test.js); scripts/gen_auth_vectors.js turns the same
// functions into the firmware's golden vectors.

const crypto = require('crypto');

const AUTH_ROOT = 'tale-light-auth';
// FW 3.7.42 (t_79d49777): adminDeleteDevice leaves a small tombstone here:
// tale-light-deleted/<deviceId> = { deletedAt, by, name, deletions, kids: {<kid>: 'bound'|'pending'|'revoked'} }.
// A request SIGNED by one of those keys is the deleted light itself: its
// device endpoints answer 410 {error:'device_deleted'} (X-TL-Auth: deleted)
// and the firmware wipes itself and comes back with a NEW key = a new device.
const DELETED_ROOT = 'tale-light-deleted';
const CONFIG_PATH = 'tale-light/config/deviceAuth';

const TS_WINDOW_S = 300;                    // replay window, +-5 min
// FW 3.7.46 (t_075cab07): a code lives 24 HOURS (was 30 min). While it is
// live, every signed request from that unbound key gets the SAME code (+ its
// remaining life in X-TL-Code-Left), so the code saved on the light stays
// the one the server accepts for a day: a click shows it at once.
const CODE_TTL_MS = 24 * 60 * 60 * 1000;
// FW 3.7.39 extended a nearly expired code to now + 5 min. 3.7.46 never
// extends: a request that finds its code with less than CODE_FRESH_BELOW_MS
// left gets a FRESH code (new nonce, full 24 h). The light shows a code only
// while >= 3 min are left (its 2 min screen + 1 min to type it,
// DEVICE_AUTH_CODE_MARGIN_S), and it polls every 5 s while it shows one, so
// any code on its screen always has >= 10 min - 5 s left at the server.
const CODE_FRESH_BELOW_MS = 10 * 60 * 1000;
const MAX_PENDING = 8;                      // unbound keys kept per device
const ATTEMPT_WINDOW_MS = 15 * 60 * 1000;   // wrong-code rate limit window
const MAX_ATTEMPTS = 5;                     // wrong codes per window per device

const STATES = ['none', 'registered', 'enforced'];
const MODES = ['on', 'off'];
const DEFAULT_NEW = ['open', 'activation-required'];
const DEFAULT_CONFIG = Object.freeze({ mode: 'on', defaultNew: 'open' });

const ED25519_SPKI_PREFIX = Buffer.from('302a300506032b6570032100', 'hex');
const ED25519_PKCS8_PREFIX = Buffer.from('302e020100300506032b657004220420', 'hex');
const CROCKFORD = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';   // no I L O U

// ── pure helpers ────────────────────────────────────────────────────────────
const sha256 = (buf) => crypto.createHash('sha256').update(buf).digest();
const b64url = (buf) => Buffer.from(buf).toString('base64url');

function fromB64url(s) {
  if (typeof s !== 'string' || !/^[A-Za-z0-9_-]*$/.test(s)) return null;
  return Buffer.from(s, 'base64url');
}

// Key id: first 16 chars of base64url(SHA-256(raw 32-byte public key)).
function kidOf(pubRaw) {
  return b64url(sha256(pubRaw)).slice(0, 16);
}

// endpoint = fixed function name ("deviceState") + "?" + the query parameters
// SORTED (plain string sort of the raw "k=v" pieces, encoding untouched).
// Sorted because Firebase Hosting reorders query parameters before they
// reach the function (seen live: checkUpdate?deviceId&version&hwId arrives
// as deviceId&hwId&version). The device signs the same thing for the URL it
// calls (auth_canon.cpp tlSignedEndpoint).
function signedEndpoint(name, originalUrl) {
  const u = String(originalUrl || '');
  const q = u.indexOf('?');
  if (q < 0 || q === u.length - 1) return name;
  const parts = u.slice(q + 1).split('&').filter((p) => p.length > 0).sort();
  return parts.length ? `${name}?${parts.join('&')}` : name;
}

function canonicalString({ deviceId, method, endpoint, ts, bodySha256Hex }) {
  return ['TL1', deviceId, method, endpoint, String(ts), bodySha256Hex].join('\n');
}

function publicKeyFromRaw(pubRaw) {
  return crypto.createPublicKey({ key: Buffer.concat([ED25519_SPKI_PREFIX, pubRaw]), format: 'der', type: 'spki' });
}
function privateKeyFromSeed(seed) {
  return crypto.createPrivateKey({ key: Buffer.concat([ED25519_PKCS8_PREFIX, seed]), format: 'der', type: 'pkcs8' });
}
function rawPublicKey(keyObj) {
  return keyObj.export({ format: 'der', type: 'spki' }).subarray(ED25519_SPKI_PREFIX.length);
}

// 6 Crockford base32 chars from the first 30 bits of SHA-256(pub|nonce|id).
function activationCode(pubRaw, nonce, deviceId) {
  const h = sha256(Buffer.concat([pubRaw, nonce, Buffer.from(deviceId, 'utf8')]));
  const v = h.readUInt32BE(0) >>> 2;
  let s = '';
  for (let i = 0; i < 6; i++) s += CROCKFORD[(v >>> (25 - 5 * i)) & 31];
  return s;
}
const formatCode = (c) => `${c.slice(0, 4)}-${c.slice(4)}`;

// What a person types -> canonical 6 chars, or null. Forgiving about case,
// spaces/dashes and the look-alikes Crockford folds (O->0, I/L->1).
function normalizeCode(input) {
  if (typeof input !== 'string') return null;
  const s = input.toUpperCase().replace(/[\s\-_.]/g, '').replace(/O/g, '0').replace(/[IL]/g, '1');
  if (s.length !== 6) return null;
  for (const ch of s) if (!CROCKFORD.includes(ch)) return null;
  return s;
}

function header(req, name) {
  const v = req.headers ? req.headers[name] : undefined;
  return Array.isArray(v) ? v[0] : v;
}

// Checks the signature headers. Returns
//   { verdict: 'unsigned' }
//   { verdict: 'invalid', reason }
//   { verdict: 'signed', kid, pub (b64url), pubRaw }
// 'signed' only proves possession of that key; binding is checked by the caller.
function verifyRequest(req, { deviceId, endpointName, nowS }) {
  const sig = header(req, 'x-tl-sig');
  const ts = header(req, 'x-tl-ts');
  const kid = header(req, 'x-tl-kid');
  const pub = header(req, 'x-tl-pub');
  if (!sig && !ts && !kid && !pub) return { verdict: 'unsigned' };
  if (!sig || !ts || !kid || !pub) return { verdict: 'invalid', reason: 'missing-header' };
  const pubRaw = fromB64url(pub);
  if (!pubRaw || pubRaw.length !== 32) return { verdict: 'invalid', reason: 'bad-pub' };
  if (kidOf(pubRaw) !== kid) return { verdict: 'invalid', reason: 'kid-mismatch' };
  // FW 3.7.49: a timestamp of 1-8 digits is a light whose clock is not set
  // yet (seconds since boot: the first request after a power-on / wipe, SNTP
  // still pending). Still 'bad-ts', but the signature is checked like the
  // ts-skew case below so the gate can tell "the key holder, wrong clock"
  // (clockOnly) from garbage.
  if (!/^\d{1,11}$/.test(ts)) return { verdict: 'invalid', reason: 'bad-ts' };
  let timeReason = null;
  let skew = null;
  if (!/^\d{9,11}$/.test(ts)) timeReason = 'bad-ts';
  else if (Math.abs(nowS - Number(ts)) > TS_WINDOW_S) { timeReason = 'ts-skew'; skew = Number(ts) - nowS; }
  const sigRaw = fromB64url(sig);
  if (!sigRaw || sigRaw.length !== 64) return timeReason ? { verdict: 'invalid', reason: timeReason, ...(skew !== null ? { skew } : {}) } : { verdict: 'invalid', reason: 'bad-sig-format' };
  const method = String(req.method || 'GET').toUpperCase();
  const body = method === 'GET' || !req.rawBody ? Buffer.alloc(0) : Buffer.from(req.rawBody);
  const msg = canonicalString({
    deviceId, method, endpoint: signedEndpoint(endpointName, req.originalUrl || req.url),
    ts, bodySha256Hex: sha256(body).toString('hex'),
  });
  let ok = false;
  try { ok = crypto.verify(null, Buffer.from(msg, 'utf8'), publicKeyFromRaw(pubRaw), sigRaw); } catch (_) { ok = false; }
  if (timeReason) {
    // Never 'signed' (no freshness): the verdict stays 'invalid'. clockOnly
    // = a correct signature by this key over a stale/unset timestamp.
    const r = { verdict: 'invalid', reason: timeReason };
    if (skew !== null) r.skew = skew;
    if (ok) r.clockOnly = { kid, pub, pubRaw };
    return r;
  }
  return ok ? { verdict: 'signed', kid, pub, pubRaw } : { verdict: 'invalid', reason: 'bad-sig' };
}

// FW 3.7.49 (t_fb2187b2): may a clock-only invalid request still get the
// activation code of its key? Only for a key that is neither the bound key
// (that one just re-signs with the right clock: no data is ever served on a
// stale signature) nor a tombstoned key of a deleted light (those only ever
// get 410, on a fresh signature). The code is the same pending code a fresh
// request of that key gets; it binds nothing by itself (the owner still has
// to type it in), so answering it to the key holder's stale request is safe
// and keeps "401 always comes with a code" for an unbound key.
function clockOnlyUnbound(v, rec, tomb) {
  if (!v || v.verdict !== 'invalid' || !v.clockOnly) return false;
  const kid = v.clockOnly.kid;
  if (rec && rec.key && rec.key.kid === kid) return false;
  if (tomb && tomb.kids && Object.prototype.hasOwnProperty.call(tomb.kids, kid)) return false;
  return true;
}

function normalizeConfig(raw) {
  const c = raw && typeof raw === 'object' ? raw : {};
  return {
    mode: MODES.includes(c.mode) ? c.mode : DEFAULT_CONFIG.mode,
    defaultNew: DEFAULT_NEW.includes(c.defaultNew) ? c.defaultNew : DEFAULT_CONFIG.defaultNew,
  };
}

// valid = signed by the bound key; unbound = signed by any other key.
function classify(v, rec) {
  if (v.verdict !== 'signed') return v.verdict;
  const key = rec && rec.key;
  return key && key.kid === v.kid && key.pub === v.pub ? 'valid' : 'unbound';
}

// The serving decision. enforceable=false (checkUpdate) is always served.
function decide({ cfg, rec, verdict, enforceable }) {
  if (!enforceable || cfg.mode === 'off') return { allow: true };
  if (verdict === 'valid') return { allow: true };
  const state = STATES.includes(rec && rec.state) ? rec.state : 'none';
  if (state === 'enforced') return { allow: false };
  if (state === 'none' && rec && rec.requireActivation) return { allow: false };
  return { allow: true };
}

// ── deleted devices (FW 3.7.42) ──────────────────────────────────────────────
// Every key ever seen for the device at delete time: the bound one, the
// pending ones (a never-activated light only has a pending key) and the
// revoked ones. A stranger's pending key in the list is harmless: only the
// holder of a listed PRIVATE key can ever get the 410, and the 410 goes to
// that holder, never to anybody else's light.
function tombstoneKids(authRec) {
  const kids = {};
  const r = authRec || {};
  for (const k of Object.keys(r.revoked || {})) kids[k] = 'revoked';
  for (const k of Object.keys(r.pending || {})) kids[k] = 'pending';
  if (r.key && r.key.kid) kids[r.key.kid] = 'bound';
  return kids;
}

// Multi-path updates that write/extend the tombstone (merged with an earlier
// one: a light deleted, re-activated with a new key and deleted again keeps
// every dead key listed).
function tombstoneUpdates(deviceId, authRec, prevTomb, { by, name, now }) {
  const base = `${DELETED_ROOT}/${deviceId}`;
  const kids = tombstoneKids(authRec);
  const updates = {
    [`${base}/deletedAt`]: now,
    [`${base}/by`]: by || null,
    [`${base}/name`]: name || null,
    [`${base}/deletions`]: ((prevTomb && prevTomb.deletions) || 0) + 1,
    [`${base}/retired`]: null,   // 3.7.49: deleted (again) -> no longer retired
  };
  for (const [k, v] of Object.entries(kids)) updates[`${base}/kids/${k}`] = v;
  return { updates, kidCount: Object.keys({ ...((prevTomb && prevTomb.kids) || {}), ...kids }).length };
}

// True only for a request whose signature is VALID and made by a key the
// tombstone lists. Unsigned / invalid requests never qualify (anybody can send
// those for any deviceId), and neither does any other key.
function isDeletedKey(tomb, v) {
  return !!(tomb && tomb.kids && v && v.verdict === 'signed' && typeof v.kid === 'string' &&
            Object.prototype.hasOwnProperty.call(tomb.kids, v.kid));
}

// ── RTDB-backed gate ─────────────────────────────────────────────────────────
async function readConfig(db) {
  return normalizeConfig((await db.ref(CONFIG_PATH).once('value')).val());
}

// Ensures a pending entry for an unbound key; returns its formatted code.
// A missing entry, an expired one, or (3.7.46) one with less than
// CODE_FRESH_BELOW_MS left gets a new nonce/code; beyond MAX_PENDING the
// oldest goes. A live code is returned unchanged (same code, no extension).
function pendingUpdates(deviceId, rec, v, now, fw) {
  const updates = {};
  const base = `${AUTH_ROOT}/${deviceId}/pending`;
  const pending = (rec && rec.pending) || {};
  let entry = pending[v.kid];
  if (!entry || !entry.expiresAt || entry.expiresAt - now < CODE_FRESH_BELOW_MS || !entry.code) {
    const nonce = crypto.randomBytes(16);
    entry = {
      pub: v.pub, code: activationCode(v.pubRaw, nonce, deviceId), nonce: b64url(nonce),
      createdAt: now, expiresAt: now + CODE_TTL_MS, lastSeenAt: now, fw: fw || null,
    };
    updates[`${base}/${v.kid}`] = entry;
    const others = Object.entries(pending).filter(([k]) => k !== v.kid);
    for (const [k, p] of others) if (!p || !p.expiresAt || p.expiresAt <= now) updates[`${base}/${k}`] = null;
    const live = others.filter(([, p]) => p && p.expiresAt > now).sort((a, b) => (a[1].createdAt || 0) - (b[1].createdAt || 0));
    let evicted = 0;
    while (live.length + 1 > MAX_PENDING) { updates[`${base}/${live.shift()[0]}`] = null; evicted++; }
    if (evicted) updates[`${AUTH_ROOT}/${deviceId}/stats/pendingEvicted`] = ((rec && rec.stats && rec.stats.pendingEvicted) || 0) + evicted;
  } else {
    updates[`${base}/${v.kid}/lastSeenAt`] = now;
    if (fw) updates[`${base}/${v.kid}/fw`] = fw;
  }
  return { updates, code: formatCode(entry.code), leftS: Math.max(0, Math.floor((entry.expiresAt - now) / 1000)) };
}

// Run at the top of every device endpoint. Sets X-TL-Time / X-TL-Auth /
// X-TL-Code, logs the verdict, and answers 401 itself when the request may
// not be served (returns false). Fails OPEN on internal errors: a bug or an
// RTDB hiccup here must never cut off a light (tracks still need the RTDB
// read that follows, which fails on its own during an outage).
async function deviceAuthGate(admin, req, res, { deviceId, endpoint, enforceable, fw }) {
  const nowMs = Date.now();
  const nowS = Math.floor(nowMs / 1000);
  res.set('X-TL-Time', String(nowS));
  res.set('Access-Control-Expose-Headers', 'X-TL-Time, X-TL-Auth, X-TL-Code, X-TL-Code-Left');
  let decision = { allow: true };
  let verdict = 'unsigned';
  let code = null;
  let codeLeftS = null;
  try {
    const db = admin.database();
    // 3.7.42: + the tombstone. Any read failure lands in the catch below and
    // serves normally (fail open): an RTDB hiccup can never produce a 410.
    const [cfg, recSnap, tombSnap] = await Promise.all([readConfig(db), db.ref(`${AUTH_ROOT}/${deviceId}`).once('value'),
      db.ref(`${DELETED_ROOT}/${deviceId}`).once('value')]);
    const tomb = tombSnap.val();
    if (tomb) {
      const vd = verifyRequest(req, { deviceId, endpointName: endpoint, nowS });
      if (isDeletedKey(tomb, vd)) {
        // The deleted light itself. Writes NOTHING under tale-light-auth (no
        // record is re-created for a dead key); only the tombstone's own seen
        // counter, so the admin can tell the light got the message.
        verdict = 'deleted';
        decision = { allow: !enforceable, deleted: true };
        const seen = `${DELETED_ROOT}/${deviceId}/seen`;
        try {
          await db.ref().update({ [`${seen}/at`]: nowMs, [`${seen}/ep`]: endpoint, [`${seen}/fw`]: fw || null,
            [`${seen}/kid`]: vd.kid, [`${seen}/n`]: admin.database.ServerValue.increment(1) });
        } catch (e) { console.error('deviceAuthGate: tombstone seen write failed', e); }
        console.log(JSON.stringify({ tlAuth: 'deleted', deviceId, ep: endpoint, fw: fw || null, allow: decision.allow, kid: vd.kid }));
      }
    }
    if (verdict !== 'deleted') {
      let rec = recSnap.val();
      const updates = {};
      if (!rec) {
        rec = { state: 'none', requireActivation: cfg.defaultNew === 'activation-required', createdAt: nowMs };
        updates[`${AUTH_ROOT}/${deviceId}/state`] = rec.state;
        updates[`${AUTH_ROOT}/${deviceId}/requireActivation`] = rec.requireActivation;
        updates[`${AUTH_ROOT}/${deviceId}/createdAt`] = nowMs;
      }
      const v = verifyRequest(req, { deviceId, endpointName: endpoint, nowS });
      verdict = classify(v, rec);
      // FW 3.7.49 (t_fb2187b2): the first request of a wiped / new light
      // after a power-on can carry an unset clock (bad-ts) or a wrong one
      // (ts-skew). 3.7.48 and older answered that with a bare 401 'invalid'
      // (no code) and the light showed "Not authorised / code 401". An
      // unbound, not-tombstoned key gets its activation code instead (still
      // 401 on enforceable endpoints; X-TL-Time sets the light's clock).
      const clockOnly = clockOnlyUnbound(v, rec, tomb);
      if (clockOnly) {
        updates[`${AUTH_ROOT}/${deviceId}/lastInvalid`] = { at: nowMs, reason: v.reason, ep: endpoint, fw: fw || null,
          skew: v.skew == null ? null : v.skew, codeSent: true };
        verdict = 'unbound';
      }
      if (verdict === 'unbound') {
        const p = pendingUpdates(deviceId, rec, clockOnly ? { verdict: 'signed', ...v.clockOnly } : v, nowMs, fw);
        Object.assign(updates, p.updates);
        code = p.code;
        codeLeftS = p.leftS;
      }
      decision = decide({ cfg, rec, verdict, enforceable });
      const seen = `${AUTH_ROOT}/${deviceId}/seen/${verdict}`;
      updates[`${seen}/at`] = nowMs;
      updates[`${seen}/ep`] = endpoint;
      updates[`${seen}/fw`] = fw || null;
      updates[`${seen}/n`] = admin.database.ServerValue.increment(1);
      if (verdict === 'invalid') {
        updates[`${AUTH_ROOT}/${deviceId}/lastInvalid`] = { at: nowMs, reason: v.reason, ep: endpoint, fw: fw || null, skew: v.skew == null ? null : v.skew };
      }
      if (!decision.allow) updates[`${AUTH_ROOT}/${deviceId}/seen/rejected`] = { at: nowMs, verdict, ep: endpoint, fw: fw || null };
      try { await db.ref().update(updates); } catch (e) { console.error('deviceAuthGate: log write failed', e); }
      console.log(JSON.stringify({ tlAuth: verdict, deviceId, ep: endpoint, fw: fw || null, allow: decision.allow,
        state: rec.state || 'none', reason: v.reason || null, clockOnly: clockOnly || undefined }));
    }
  } catch (err) {
    console.error('deviceAuthGate failed (serving anyway):', err);
    decision = { allow: true };
    if (verdict === 'deleted') verdict = 'unsigned';   // never 'deleted' after an error
    // t_f8420342: tells deviceState to answer 503 (the light keeps its tales)
    // instead of the 401 an unverified request gets.
    res.tlGateError = true;
  }
  res.set('X-TL-Auth', verdict === 'valid' ? 'ok' : verdict === 'unbound' ? 'activate' : verdict);
  if (code) res.set('X-TL-Code', code);
  if (code && codeLeftS !== null) res.set('X-TL-Code-Left', String(codeLeftS));   // FW 3.7.39
  if (decision.allow) return true;
  if (decision.deleted) {
    // FW 3.7.42: the ONLY place a device endpoint answers 410.
    res.set('Cache-Control', 'no-store');
    res.status(410).json({ error: 'device_deleted' });
    return false;
  }
  res.status(401).json(verdict === 'unbound'
    ? { error: 'activation-required', code }
    : { error: 'signature-required', auth: verdict });
  return false;
}

// ── activation (owner) ───────────────────────────────────────────────────────
// Returns { status, body } for the endpoint to send.
async function activate(admin, { deviceId, code, uid, name }) {
  const db = admin.database();
  const now = Date.now();
  const norm = normalizeCode(code);
  const recRef = db.ref(`${AUTH_ROOT}/${deviceId}`);
  const rec = (await recRef.once('value')).val() || {};
  const att = rec.attempts || {};
  const inWindow = att.windowStart && now - att.windowStart < ATTEMPT_WINDOW_MS;
  const count = inWindow ? (att.count || 0) : 0;
  if (count >= MAX_ATTEMPTS) {
    return { status: 429, body: { error: 'too-many-attempts', retryAfterSec: Math.ceil((att.windowStart + ATTEMPT_WINDOW_MS - now) / 1000) } };
  }
  const pending = rec.pending || {};
  let match = null;
  if (norm) {
    for (const [kid, p] of Object.entries(pending)) {
      if (p && p.code === norm) {
        match = { kid, p };
        break;
      }
    }
  }
  if (!match) {
    const windowStart = inWindow ? att.windowStart : now;
    const attempts = { windowStart, count: count + 1, lastAt: now, lastBy: uid };
    if (count + 1 >= MAX_ATTEMPTS) {
      // FW 3.7.46: the limit is reached -> every pending code dies with it,
      // so a code somebody saw (or is guessing) can't be used after the
      // lockout. The light gets a fresh code with its next request (it polls
      // every 5 s while its screen shows one).
      const base = `${AUTH_ROOT}/${deviceId}`;
      const evKey = db.ref(`${base}/events`).push().key;
      await db.ref().update({
        [`${base}/attempts`]: attempts,
        [`${base}/pending`]: null,
        [`${base}/events/${evKey}`]: { at: now, type: 'attempt-limit', by: uid, dropped: Object.keys(pending).length },
      });
      return { status: 429, body: { error: 'too-many-attempts', codeReset: true, attemptsLeft: 0,
        retryAfterSec: Math.ceil((windowStart + ATTEMPT_WINDOW_MS - now) / 1000) } };
    }
    await recRef.child('attempts').set(attempts);
    return { status: 404, body: { error: 'no-match', attemptsLeft: MAX_ATTEMPTS - count - 1 } };
  }
  if (!match.p.expiresAt || match.p.expiresAt <= now) {
    return { status: 410, body: { error: 'expired' } };
  }
  const prevState = STATES.includes(rec.state) ? rec.state : 'none';
  const newState = prevState === 'enforced' || rec.requireActivation ? 'enforced' : 'registered';
  const updates = {};
  const base = `${AUTH_ROOT}/${deviceId}`;
  if (rec.key && rec.key.kid && rec.key.kid !== match.kid) {
    updates[`${base}/revoked/${rec.key.kid}`] = { ...rec.key, revokedAt: now, reason: 'rekey', revokedBy: uid };
  }
  updates[`${base}/key`] = { pub: match.p.pub, kid: match.kid, boundAt: now, boundBy: uid, boundByName: name || null, fw: match.p.fw || null };
  updates[`${base}/state`] = newState;
  updates[`${base}/pending`] = null;
  updates[`${base}/attempts`] = null;
  const evKey = db.ref(`${base}/events`).push().key;
  updates[`${base}/events/${evKey}`] = { at: now, type: 'activated', by: uid, byName: name || null, kid: match.kid, state: newState };
  // FW 3.7.49 (t_fb2187b2): a deleted light that came back with a NEW key
  // is a new device; once that key is activated the tombstone is RETIRED
  // (marked, not removed): its listed kids keep getting 410 forever, a new
  // delete merges into it (tombstoneUpdates), and the admin can see that the
  // deleted light was re-activated and by which key.
  try {
    const tomb = (await db.ref(`${DELETED_ROOT}/${deviceId}`).once('value')).val();
    if (tomb && !(tomb.kids && Object.prototype.hasOwnProperty.call(tomb.kids, match.kid))) {
      updates[`${DELETED_ROOT}/${deviceId}/retired`] = { at: now, kid: match.kid, by: uid };
    }
  } catch (e) { console.error('activate: tombstone read failed (not retired)', e); }
  await db.ref().update(updates);
  return { status: 200, body: { ok: true, state: newState, kid: match.kid } };
}

function summarize(deviceId, rec, now = Date.now()) {
  const r = rec || {};
  const pending = Object.values(r.pending || {}).filter((p) => p && p.expiresAt > now).length;
  const events = Object.values(r.events || {}).sort((a, b) => (b.at || 0) - (a.at || 0)).slice(0, 5);
  return {
    deviceId,
    state: STATES.includes(r.state) ? r.state : 'none',
    requireActivation: !!r.requireActivation,
    key: r.key ? { kid: r.key.kid, boundAt: r.key.boundAt, boundByName: r.key.boundByName || null, fw: r.key.fw || null } : null,
    pending,
    seen: r.seen || {},
    lastInvalid: r.lastInvalid || null,
    revokedCount: Object.keys(r.revoked || {}).length,
    events,
  };
}

// Admin per-device action. Returns { status, body }.
async function adminAction(admin, { deviceId, action, uid, email }) {
  const db = admin.database();
  const base = `${AUTH_ROOT}/${deviceId}`;
  const rec = (await db.ref(base).once('value')).val() || {};
  const now = Date.now();
  const updates = {};
  switch (action) {
    case 'enforce':
      if (!rec.key || !rec.key.kid) return { status: 409, body: { error: 'no-bound-key' } };
      updates[`${base}/state`] = 'enforced';
      break;
    case 'logonly':
      updates[`${base}/state`] = rec.key && rec.key.kid ? 'registered' : 'none';
      break;
    case 'revoke':
      if (rec.key && rec.key.kid) updates[`${base}/revoked/${rec.key.kid}`] = { ...rec.key, revokedAt: now, reason: 'admin', revokedBy: uid };
      updates[`${base}/key`] = null;
      updates[`${base}/state`] = 'none';
      break;
    case 'requireActivation':
      updates[`${base}/requireActivation`] = true;
      break;
    case 'noRequireActivation':
      updates[`${base}/requireActivation`] = false;
      break;
    case 'clearPending':
      updates[`${base}/pending`] = null;
      updates[`${base}/attempts`] = null;
      break;
    default:
      return { status: 400, body: { error: 'unknown-action' } };
  }
  if (!rec.createdAt) updates[`${base}/createdAt`] = now;
  const evKey = db.ref(`${base}/events`).push().key;
  updates[`${base}/events/${evKey}`] = { at: now, type: `admin:${action}`, by: uid, byName: email || null };
  await db.ref().update(updates);
  const after = (await db.ref(base).once('value')).val();
  return { status: 200, body: { ok: true, device: summarize(deviceId, after) } };
}

// Global config. Switching defaultNew to activation-required first records
// every device that already exists as NOT requiring activation, so only
// lights first seen afterwards need the code.
async function setConfig(admin, { mode, defaultNew }, deviceIdRegex) {
  const db = admin.database();
  const cur = await readConfig(db);
  const next = { ...cur };
  if (mode !== undefined) { if (!MODES.includes(mode)) return { status: 400, body: { error: 'bad-mode' } }; next.mode = mode; }
  if (defaultNew !== undefined) { if (!DEFAULT_NEW.includes(defaultNew)) return { status: 400, body: { error: 'bad-defaultNew' } }; next.defaultNew = defaultNew; }
  let backfilled = 0;
  if (next.defaultNew === 'activation-required' && cur.defaultNew !== 'activation-required') {
    const [devSnap, authSnap] = await Promise.all([db.ref('tale-light').once('value'), db.ref(AUTH_ROOT).once('value')]);
    const have = authSnap.val() || {};
    const updates = {};
    devSnap.forEach((child) => {
      const id = child.key;
      if (!deviceIdRegex.test(id) || have[id]) return;
      updates[`${AUTH_ROOT}/${id}`] = { state: 'none', requireActivation: false, createdAt: Date.now(), backfilled: true };
      backfilled++;
    });
    if (backfilled) await db.ref().update(updates);
  }
  await db.ref(CONFIG_PATH).set(next);
  return { status: 200, body: { ok: true, config: next, backfilled } };
}

module.exports = {
  AUTH_ROOT, DELETED_ROOT, CONFIG_PATH, TS_WINDOW_S, CODE_TTL_MS, CODE_FRESH_BELOW_MS, MAX_PENDING, MAX_ATTEMPTS, ATTEMPT_WINDOW_MS,
  sha256, b64url, kidOf, signedEndpoint, canonicalString, publicKeyFromRaw, privateKeyFromSeed, rawPublicKey,
  activationCode, formatCode, normalizeCode, verifyRequest, normalizeConfig, classify, decide,
  readConfig, pendingUpdates, deviceAuthGate, tombstoneKids, tombstoneUpdates, isDeletedKey, clockOnlyUnbound, activate, summarize, adminAction, setConfig,
};
