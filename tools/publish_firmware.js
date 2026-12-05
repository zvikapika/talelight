#!/usr/bin/env node
// TaleLight -- publish a firmware build to YOUR lights (OTA), opt-in.
//
// Building the firmware never publishes anything. When you want your lights to
// update over the air, build first (cd firmware && pio run -e esp32dev), then:
//
//   node tools/publish_firmware.js --project <project-id>             # upload only
//   node tools/publish_firmware.js --project <project-id> --activate  # upload + make it THE version
//   node tools/publish_firmware.js --project <project-id> --version 3.7.58 --activate --no-upload
//                                                                     # roll back / forward to an uploaded build
// Options:
//   --bin <path>        default firmware/.pio/build/esp32dev/firmware.bin
//   --version <x.y.z>   default FW_VERSION from firmware/include/constants.h
//   --fw-bucket <name>  default <project-id>-talelight-fw
//   --db-url <url>      default https://<project-id>-default-rtdb.firebaseio.com
//
// A light asks for the active version on every interactive sync (hold the top
// 5 s, or a power-on) and installs it when it differs from its own version.
// Bump FW_VERSION for every build you publish: the version is the store key,
// and publishing the same version twice overwrites that binary.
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

function fail(msg) { console.error('[publish_firmware] ' + msg); process.exit(1); }
function arg(name, def) {
  const i = process.argv.indexOf(name);
  return i > 0 && process.argv[i + 1] && !process.argv[i + 1].startsWith('--') ? process.argv[i + 1] : def;
}
const has = (name) => process.argv.includes(name);

const project = arg('--project');
if (!project) fail('usage: publish_firmware.js --project <project-id> [--activate] [--no-upload] [--bin f] [--version x.y.z]');
const consts = fs.readFileSync(path.join(ROOT, 'firmware', 'include', 'constants.h'), 'utf8');
const version = arg('--version', (consts.match(/#define\s+FW_VERSION\s+"(\d+\.\d+\.\d+)"/) || [])[1]);
if (!/^\d+\.\d+\.\d+$/.test(version || '')) fail(`bad version "${version}" (need x.y.z)`);
const hw = (consts.match(/#define\s+HW_ID\s+"([A-Z0-9_]+)"/) || [])[1];
if (hw !== HW_ID) fail(`constants.h HW_ID is "${hw}", the store only knows ${HW_ID}`);
const binPath = arg('--bin', path.join(ROOT, 'firmware', '.pio', 'build', 'esp32dev', 'firmware.bin'));
const bucket = arg('--fw-bucket', `${project}-talelight-fw`);
const dbUrl = arg('--db-url', `https://${project}-default-rtdb.firebaseio.com`).replace(/\/$/, '');
const activate = has('--activate');
const upload = !has('--no-upload');

let token = process.env.TL_ACCESS_TOKEN;
if (!token) {
  try { token = execFileSync('gcloud', ['auth', 'print-access-token'], { encoding: 'utf8' }).trim(); }
  catch (e) { fail('no token: run "gcloud auth login" (or set TL_ACCESS_TOKEN)'); }
}
const H = { Authorization: `Bearer ${token}`, 'x-goog-user-project': project };

const key = version.replace(/\./g, '_');
const dest = `firmware/${HW_ID}/${key}.bin`;
const url = `https://storage.googleapis.com/${bucket}/${dest}`;
const db = (p) => `${dbUrl}/${p}.json`;

async function dbGet(p) {
  const r = await fetch(db(p), { headers: H });
  if (!r.ok) fail(`RTDB read ${p}: HTTP ${r.status} ${(await r.text()).slice(0, 200)}`);
  return r.json();
}
async function dbPut(p, v) {
  const r = await fetch(db(p), { method: 'PUT', headers: { ...H, 'Content-Type': 'application/json' }, body: JSON.stringify(v) });
  if (!r.ok) fail(`RTDB write ${p}: HTTP ${r.status} ${(await r.text()).slice(0, 200)}`);
}

(async () => {
  const existing = await dbGet(`tale-light/firmware/${HW_ID}/${key}`);
  if (upload) {
    if (!fs.existsSync(binPath)) fail(`bin not found: ${binPath} (build first: cd firmware && pio run -e esp32dev)`);
    const buf = fs.readFileSync(binPath);
    const sha256 = crypto.createHash('sha256').update(buf).digest('hex');
    if (existing && existing.sha256 && existing.sha256 !== sha256) console.log(`[publish_firmware] NOTE: ${version} was already uploaded with another binary; overwriting it`);
    let r = await fetch(`https://storage.googleapis.com/upload/storage/v1/b/${bucket}/o?uploadType=media&name=${encodeURIComponent(dest)}`,
      { method: 'POST', headers: { ...H, 'Content-Type': 'application/octet-stream' }, body: buf });
    if (!r.ok) fail(`upload to gs://${bucket}/${dest}: HTTP ${r.status} ${(await r.text()).slice(0, 300)}`);
    r = await fetch(`https://storage.googleapis.com/storage/v1/b/${bucket}/o/${encodeURIComponent(dest)}`,
      { method: 'PATCH', headers: { ...H, 'Content-Type': 'application/json' }, body: JSON.stringify({ cacheControl: 'public, max-age=60' }) });
    if (!r.ok) fail(`set cacheControl: HTTP ${r.status}`);
    // read back what a light will download (anonymous, exact URL)
    const got = await fetch(`${url}?n=${Date.now()}`, { cache: 'no-store' });
    const gotSha = crypto.createHash('sha256').update(Buffer.from(await got.arrayBuffer())).digest('hex');
    if (got.status !== 200 || gotSha !== sha256) fail(`public read-back failed: HTTP ${got.status} (is allUsers roles/storage.legacyObjectReader set on gs://${bucket}?)`);
    await dbPut(`tale-light/firmware/${HW_ID}/${key}`, { version, hwId: HW_ID, url, sizeBytes: buf.length, sha256, uploadedAt: Date.now() });
    console.log(`[publish_firmware] uploaded ${version} (${buf.length} bytes, sha256 ${sha256.slice(0, 12)}...) -> ${url}`);
  } else if (!existing) {
    fail(`${version} is not in the store yet (upload it first)`);
  }
  if (activate) await dbPut(`tale-light/config/activeFirmware/${HW_ID}`, key);
  const active = await dbGet(`tale-light/config/activeFirmware/${HW_ID}`);
  console.log(`[publish_firmware] active version for your lights: ${active || '(none)'}${activate ? '' : '  (unchanged; add --activate)'}`);
})().catch((e) => fail(e.message));
