#!/usr/bin/env node
// TaleLight -- publish a firmware build to YOUR lights (OTA), opt-in, two steps.
//
// Building the firmware never publishes anything by itself. UPLOAD adds a build
// to your firmware store; ACTIVATE makes a stored version THE version every
// light installs on its next interactive sync. Run it by hand after a build
// (cd firmware && pio run -e esp32dev), or let the build do it for you with
// TL_PUBLISH=1 / TL_ACTIVATE=1 (firmware/publish_hook.py):
//
//   node tools/publish_firmware.js status   --project <id> [--version x.y.z]
//        prints the active version and the store record of <x.y.z>
//   node tools/publish_firmware.js upload   --project <id> [--bin f] [--version x.y.z] [--dry-run]
//        uploads the build, checks the public read-back, writes the store
//        record. Does NOT activate. Refuses (exit 3) when <x.y.z> is already
//        stored with a DIFFERENT sha256 (bump FW_VERSION: the store never
//        overwrites a version); an identical stored copy is left alone.
//   node tools/publish_firmware.js activate --project <id> [--version x.y.z]
//                                           [--expect-sha256 <hex>] [--allow-rollback] [--dry-run]
//        points every light at <x.y.z>. Refuses (exit 3) when <x.y.z> is not in
//        the store, when its public object does not match the stored sha256,
//        when --expect-sha256 differs from the stored one, or when <x.y.z> is
//        OLDER than the active version (a rollback) without --allow-rollback.
//
// The older flag form still works:
//   --project <id>                          = upload
//   --project <id> --activate               = upload, then activate this build
//   --project <id> --activate --no-upload   = activate a stored version (add
//                                             --version x.y.z; --allow-rollback to go back)
//   --project <id> --no-upload              = status
//
// Options:
//   --bin <path>        default firmware/.pio/build/esp32dev/firmware.bin
//   --version <x.y.z>   default FW_VERSION from firmware/include/constants.h
//   --fw-bucket <name>  default <project-id>-talelight-fw
//   --db-url <url>      default https://<project-id>-default-rtdb.firebaseio.com
//   --dry-run           every read and check runs, nothing is written
// Exit codes: 0 done / nothing to do, 1 error, 2 usage, 3 refused by a check.
//
// A light asks for the active version on every interactive sync (hold the top
// 5 s, or a power-on) and installs it when it differs from its own version.
// The admin console (admin.html, Firmware tab) shows, activates and deletes
// the same store.
//
// Auth: your gcloud login (gcloud auth login -- the account that owns the
// project, as for tools/setup_firebase.sh), or an OAuth access token in
// TL_ACCESS_TOKEN. Needs Node.js 18+ (fetch); no npm packages.
'use strict';
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { execFileSync } = require('child_process');

const ROOT = path.join(__dirname, '..');
const HW_ID = 'PCBV3';   // the firmware store key the lights send (constants.h HW_ID)
const TAG = '[publish_firmware]';
const VERSION_RE = /^\d+\.\d+\.\d+$/;
const USAGE = 'usage: publish_firmware.js status|upload|activate --project <project-id> [--version x.y.z] ' +
  '[--bin f] [--expect-sha256 hex] [--allow-rollback] [--dry-run]\n' +
  '   or: publish_firmware.js --project <project-id> [--activate] [--no-upload] [--version x.y.z]';

// ---------- pure logic (tested by tools/test/publish_firmware.test.js) ------

const VALUE_OPTS = ['--project', '--version', '--bin', '--fw-bucket', '--db-url', '--expect-sha256'];
const BOOL_OPTS = ['--activate', '--no-upload', '--allow-rollback', '--dry-run'];

// argv (without node + script) -> { steps: ['upload'] | ['activate'] | ['upload','activate'] | ['status'],
//                                   opts: {...} } or { error }
function parseArgs(argv) {
  const opts = {};
  const pos = [];
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (VALUE_OPTS.includes(a)) {
      const v = argv[i + 1];
      if (v === undefined || v.startsWith('--')) return { error: `${a} needs a value` };
      opts[a.slice(2)] = v;
      i++;
    } else if (BOOL_OPTS.includes(a)) {
      opts[a.slice(2)] = true;
    } else if (a.startsWith('--')) {
      return { error: `unknown option ${a}` };
    } else {
      pos.push(a);
    }
  }
  if (pos.length > 1) return { error: `unexpected argument ${pos[1]}` };
  const cmd = pos[0];
  let steps;
  if (cmd) {
    if (!['status', 'upload', 'activate'].includes(cmd)) return { error: `unknown command ${cmd}` };
    if (opts.activate || opts['no-upload']) return { error: '--activate / --no-upload belong to the old flag form, not to a command' };
    steps = [cmd];
  } else if (opts.activate) {
    steps = opts['no-upload'] ? ['activate'] : ['upload', 'activate'];   // old form
  } else {
    steps = opts['no-upload'] ? ['status'] : ['upload'];
  }
  if (!opts.project) return { error: '--project <project-id> is required' };
  if (opts['expect-sha256'] !== undefined) {
    opts['expect-sha256'] = opts['expect-sha256'].toLowerCase();
    if (!/^[0-9a-f]{64}$/.test(opts['expect-sha256'])) return { error: '--expect-sha256 needs 64 hex chars' };
  }
  return { steps, opts };
}

function parseVersion(v) {
  const m = VERSION_RE.exec(String(v || '').trim());
  return m ? m[0].split('.').map(Number) : null;
}
const versionKey = (v) => v.replace(/\./g, '_');
const keyToVersion = (k) => (k ? String(k).replace(/_/g, '.') : null);
function cmpVersion(a, b) {
  const pa = parseVersion(a), pb = parseVersion(b);
  for (let i = 0; i < 3; i++) if (pa[i] !== pb[i]) return pa[i] < pb[i] ? -1 : 1;
  return 0;
}
// true when activating `version` moves the lights BACK from the active key ("3_7_63")
function isRollback(version, activeKey) {
  const cur = keyToVersion(activeKey);
  return !!(parseVersion(version) && parseVersion(cur) && cmpVersion(version, cur) < 0);
}

// Upload decision from this build's sha256 and the store record of its version.
//   { action: 'upload' }       not in the store yet
//   { action: 'skip' }         the store already holds this exact build
//   { action: 'refuse', why }  the store holds a DIFFERENT binary under this version
function uploadDecision(localSha, entry) {
  if (!entry) return { action: 'upload' };
  const stored = String(entry.sha256 || '').toLowerCase();
  if (stored && stored === localSha) return { action: 'skip' };
  if (!stored) return { action: 'refuse', why: 'in the store without a sha256 (check it in the admin console, or bump FW_VERSION)' };
  return { action: 'refuse', why: `already in the store with a DIFFERENT binary (stored sha256 ${stored}, this build ${localSha}). ` +
    'Bump FW_VERSION: the store never overwrites a version.' };
}

// Activation decision. publicSha / publicStatus = the object a light downloads
// (sha null / status 0 when it could not be read), expectSha = this build (optional).
//   { action: 'activate' } | { action: 'skip' } (already active) | { action: 'refuse', why }
function activateDecision({ version, entry, activeKey, publicSha, publicStatus, expectSha, allowRollback }) {
  if (!entry || !entry.url) return { action: 'refuse', why: `${version} is not in the firmware store -- upload it first` };
  const stored = String(entry.sha256 || '').toLowerCase();
  if (!stored) return { action: 'refuse', why: `the store record of ${version} has no sha256 -- check it before activating` };
  if (expectSha && expectSha !== stored) {
    return { action: 'refuse', why: `the store's ${version} (sha256 ${stored}) is not this build (sha256 ${expectSha})` };
  }
  if (activeKey === versionKey(version)) return { action: 'skip' };
  if (publicStatus !== 200 || publicSha !== stored) {
    return { action: 'refuse', why: `the public object ${entry.url} does not match the store record ` +
      `(HTTP ${publicStatus}, sha256 ${publicSha} != ${stored})` };
  }
  if (isRollback(version, activeKey) && !allowRollback) {
    return { action: 'refuse', why: `${version} is OLDER than the active ${keyToVersion(activeKey)}: that is a rollback. ` +
      'Pass --allow-rollback (build: TL_ALLOW_ROLLBACK=1).' };
  }
  return { action: 'activate' };
}

module.exports = { parseArgs, parseVersion, cmpVersion, isRollback, uploadDecision, activateDecision, versionKey, keyToVersion, HW_ID };

// ---------- CLI --------------------------------------------------------------

function fail(msg, code = 1) { console.error(`${TAG} ${msg}`); process.exit(code); }
function refuse(msg) { fail(`REFUSED: ${msg}`, 3); }
const sha256 = (buf) => crypto.createHash('sha256').update(buf).digest('hex');

async function main() {
  const p = parseArgs(process.argv.slice(2));
  if (p.error) fail(`${p.error}\n${USAGE}`, 2);
  const { steps, opts } = p;
  const project = opts.project;
  const dryRun = !!opts['dry-run'];
  const consts = fs.readFileSync(path.join(ROOT, 'firmware', 'include', 'constants.h'), 'utf8');
  const version = opts.version || (consts.match(/#define\s+FW_VERSION\s+"(\d+\.\d+\.\d+)"/) || [])[1];
  if (!parseVersion(version)) fail(`bad version "${version}" (need x.y.z)`, 2);
  const hw = (consts.match(/#define\s+HW_ID\s+"([A-Z0-9_]+)"/) || [])[1];
  if (hw !== HW_ID) fail(`constants.h HW_ID is "${hw}", the store only knows ${HW_ID}`);
  const binPath = opts.bin || path.join(ROOT, 'firmware', '.pio', 'build', 'esp32dev', 'firmware.bin');
  const bucket = opts['fw-bucket'] || `${project}-talelight-fw`;
  const dbUrl = (opts['db-url'] || `https://${project}-default-rtdb.firebaseio.com`).replace(/\/$/, '');

  let token = process.env.TL_ACCESS_TOKEN;
  if (!token) {
    try { token = execFileSync('gcloud', ['auth', 'print-access-token'], { encoding: 'utf8' }).trim(); }
    catch (e) { fail('no token: run "gcloud auth login" (or set TL_ACCESS_TOKEN)'); }
  }
  const H = { Authorization: 'Bearer ' + token, 'x-goog-user-project': project };
  const key = versionKey(version);
  const dest = `firmware/${HW_ID}/${key}.bin`;
  const url = `https://storage.googleapis.com/${bucket}/${dest}`;
  const db = (q) => `${dbUrl}/${q}.json`;
  const entryPath = `tale-light/firmware/${HW_ID}/${key}`;
  const activePath = `tale-light/config/activeFirmware/${HW_ID}`;

  async function dbGet(q) {
    const r = await fetch(db(q), { headers: H });
    if (!r.ok) fail(`RTDB read ${q}: HTTP ${r.status} ${(await r.text()).slice(0, 200)}`);
    return r.json();
  }
  async function dbPut(q, v) {
    const r = await fetch(db(q), { method: 'PUT', headers: { ...H, 'Content-Type': 'application/json' }, body: JSON.stringify(v) });
    if (!r.ok) fail(`RTDB write ${q}: HTTP ${r.status} ${(await r.text()).slice(0, 200)}`);
  }
  async function publicRead(u) {   // what a light downloads (anonymous, exact URL)
    try {
      const got = await fetch(`${u}${u.includes('?') ? '&' : '?'}n=${Date.now()}`, { cache: 'no-store' });
      return { status: got.status, sha: sha256(Buffer.from(await got.arrayBuffer())) };
    } catch (e) { return { status: 0, sha: null }; }
  }

  let localSha = opts['expect-sha256'] || null;
  for (const step of steps) {
    if (step === 'status') {
      const [active, entry] = await Promise.all([dbGet(activePath), dbGet(entryPath)]);
      console.log(`${TAG} active version for your lights: ${keyToVersion(active) || '(none)'}`);
      console.log(`${TAG} store record ${version}: ${entry ? JSON.stringify(entry) : '(none)'}`);
    } else if (step === 'upload') {
      if (!fs.existsSync(binPath)) fail(`bin not found: ${binPath} (build first: cd firmware && pio run -e esp32dev)`);
      const buf = fs.readFileSync(binPath);
      localSha = sha256(buf);
      const d = uploadDecision(localSha, await dbGet(entryPath));
      if (d.action === 'refuse') refuse(`${HW_ID} ${version} is ${d.why}`);
      if (d.action === 'skip') {
        console.log(`${TAG} ${version} is already in the store with the same sha256 -- not re-uploaded`);
        continue;
      }
      if (dryRun) {
        console.log(`${TAG} DRY RUN: would upload ${binPath} as ${version} (${buf.length} bytes, sha256 ${localSha}) to ${url}`);
        continue;
      }
      let r = await fetch(`https://storage.googleapis.com/upload/storage/v1/b/${bucket}/o?uploadType=media&name=${encodeURIComponent(dest)}`,
        { method: 'POST', headers: { ...H, 'Content-Type': 'application/octet-stream' }, body: buf });
      if (!r.ok) fail(`upload to gs://${bucket}/${dest}: HTTP ${r.status} ${(await r.text()).slice(0, 300)}`);
      r = await fetch(`https://storage.googleapis.com/storage/v1/b/${bucket}/o/${encodeURIComponent(dest)}`,
        { method: 'PATCH', headers: { ...H, 'Content-Type': 'application/json' }, body: JSON.stringify({ cacheControl: 'public, max-age=60' }) });
      if (!r.ok) fail(`set cacheControl: HTTP ${r.status}`);
      const rb = await publicRead(url);
      if (rb.status !== 200 || rb.sha !== localSha) {
        fail(`public read-back failed: HTTP ${rb.status} (is allUsers roles/storage.legacyObjectReader set on gs://${bucket}?) -- store record NOT written`);
      }
      await dbPut(entryPath, { version, hwId: HW_ID, url, sizeBytes: buf.length, sha256: localSha, uploadedAt: Date.now() });
      console.log(`${TAG} uploaded ${version} (${buf.length} bytes, sha256 ${localSha.slice(0, 12)}...) -> ${url} -- NOT activated`);
    } else if (step === 'activate') {
      const [active, entry] = await Promise.all([dbGet(activePath), dbGet(entryPath)]);
      let rb = { status: 0, sha: null };
      if (entry && entry.url && entry.sha256 && active !== key) rb = await publicRead(entry.url);
      const d = activateDecision({ version, entry, activeKey: active, publicSha: rb.sha, publicStatus: rb.status,
        expectSha: localSha, allowRollback: !!opts['allow-rollback'] });
      if (d.action === 'refuse') refuse(d.why);
      if (d.action === 'skip') {
        console.log(`${TAG} ${version} is already the active version -- nothing to do`);
        continue;
      }
      if (dryRun) {
        console.log(`${TAG} DRY RUN: would set activeFirmware/${HW_ID} ${active || '(none)'} -> ${key}`);
        continue;
      }
      await dbPut(activePath, key);
      const after = await dbGet(activePath);
      if (after !== key) fail(`activeFirmware/${HW_ID} reads ${after} after writing ${key}`);
      console.log(`${TAG} ACTIVATED ${version} (was ${keyToVersion(active) || 'none'}) -- lights update on their next interactive sync`);
    }
  }
  if (steps.length === 1 && steps[0] === 'upload') {
    console.log(`${TAG} ${version} not activated (node tools/publish_firmware.js activate --project ${project} --version ${version})`);
  }
}

if (require.main === module) main().catch((e) => fail(e.message));
