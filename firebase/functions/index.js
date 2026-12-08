const { onRequest } = require('firebase-functions/v2/https');
const admin = require('firebase-admin');

// Every project-specific name (RTDB URL, buckets, web origins, admin emails)
// comes from tl_config.js, which reads functions/.env (see .env.example) and
// falls back to names derived from the project id. databaseURL is passed
// explicitly: initializeApp() with an options object does NOT read the
// project's default RTDB URL from FIREBASE_CONFIG.
const TL = require('./tl_config');
admin.initializeApp({
  databaseURL: TL.DATABASE_URL,
  storageBucket: TL.AUDIO_BUCKET
});

const Busboy = require('busboy');
const { spawn } = require('child_process');
const os = require('os');
const path = require('path');
const fsp = require('fs/promises');
const ffmpegStatic = require('ffmpeg-static');
const ffprobeStatic = require('ffprobe-static');
const crypto = require('crypto');
// Option A device keys + activation codes: see device_auth.js.
const deviceAuth = require('./device_auth');
const { audioContentDisposition } = require('./content_disposition');
const { validateTouchPressDropPct, storedTouchPressDropPct, legacyLevelToDropPct, dropPctToLegacyLevel } = require('./touch_sensitivity');
const { validateTouchInputBody, touchInputFieldsPresent, storedTouchInput, touchInputIsStored } = require('./touch_input');   // FW 3.7.34 / 3.7.39
const { validateScreenRotationBody, screenRotationFieldPresent, storedScreenRotation, reportedScreenRotation } = require('./screen_rotation');   // FW 3.7.40
const { storedAmpGainDb, ampGainIsStored, ampGainUpdatesFor } = require('./amp_gain');   // FW 3.7.55
const { storedChargeSense, chargeSenseIsStored, chargeSenseUpdatesFor, chargeSenseConflict, reportedCharge } = require('./charge_sense');   // FW 3.7.62
const { storedBoardRev, boardRevIsStored, boardRevDerived, boardRevUpdatesFor, touchInputConflict } = require('./board_rev');   // FW 3.7.63
const { deviceStateConfig } = require('./device_state_config');
const { hasTrackContent, validTrackId, guardedTrackUpdate, guardStatus } = require('./track_guard');
const { HW_ID, resolveHwId } = require('./hw_id');   // PCBV3 only
// private audio (signed URLs only) + firmware in its own public bucket.
const audioAccess = require('./audio_access');
const { FW_BUCKET, DEVICE_URL_TTL_MS, WEB_URL_TTL_MS, AUDIO_CACHE_CONTROL,
  internalFileUrl, trackObjectPath, clientTrack, deviceTrack, signedAudioUrl,
  firmwarePublicUrl, firmwareRefFromUrl } = audioAccess;
const deviceFw = (req) => {
  const v = String(req.query.fw || req.query.version || req.headers['x-tl-fw'] || '');
  return /^\d+\.\d+\.\d+$/.test(v) ? v : null;
};

// Device id = base64url(SHA-256(MAC)) truncated by the firmware: 24 chars
// today (it has to share the QR payload with an "https://" prefix), 32 on
// devices still running the older firmware.
const DEVICE_ID_REGEX = /^[A-Za-z0-9\-_.~]{24,32}$/;
const STORAGE_BUCKET = TL.AUDIO_BUCKET;

// the audio bucket (<project-id>-talelight-audio) is PRIVATE. No
// client ever gets a plain storage URL for a tale: the light gets V4 signed
// URLs from deviceState / trackUrl (signed request by its bound key only),
// members and admins get them from audioUrl. Stored track.fileUrl is the
// internal gs://<bucket>/<path> reference (audio_access.js). Firmware lives
// in its own public bucket (FW_BUCKET). The bucket is not registered with
// Firebase Storage proper, hence plain storage.googleapis.com URLs for the
// firmware objects (firmwarePublicUrl()).

// Emergency rollback switch (docs/ops-runbook.md): with
// tale-light/config/audioAccess/legacyPublicUrls = true, deviceState serves
// the old PLAIN public URLs again to any request the device-auth gate lets
// through (earlier behaviour). Only useful together with re-granting
// allUsers roles/storage.legacyObjectReader on the audio bucket.
async function legacyPublicUrlsOn() {
  try {
    return (await admin.database().ref('tale-light/config/audioAccess/legacyPublicUrls').once('value')).val() === true;
  } catch (e) { return false; }
}
function legacyPublicAudioUrl(objectPath) {
  return `https://storage.googleapis.com/${STORAGE_BUCKET}/${objectPath.split('/').map(encodeURIComponent).join('/')}`;
}

// Hard delete of a tale's MP3. Missing object = already gone.
// Returns true when the object no longer exists.
async function eraseTrackAudio(deviceId, trackId, val) {
  const objectPath = trackObjectPath(deviceId, trackId, val);
  try {
    await getBucket().file(objectPath).delete();
    console.log(JSON.stringify({ tlAudioErased: `${deviceId}/${trackId}`, object: objectPath }));
    return true;
  } catch (e) {
    if (e && e.code === 404) return true;
    console.error(`eraseTrackAudio ${objectPath} failed:`, e.message);
    return false;
  }
}

// Soft-delete flag + hard delete of the audio, used by the owner's Delete and
// the admin console's Delete. Returns { status, body }.
async function deleteTaleAndAudio(deviceId, trackId) {
  const ref = admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`);
  const now = Date.now();
  const r = await guardedTrackUpdate(ref, { deleted: true, deletedAt: now });
  if (r !== 'ok') return { status: guardStatus(r)[0], body: guardStatus(r)[1] };
  const val = (await ref.once('value')).val() || {};
  const erased = await eraseTrackAudio(deviceId, trackId, val);
  if (erased) await guardedTrackUpdate(ref, { audioErasedAt: now });
  return { status: 200, body: { ok: true, audioErased: erased } };
}

// Device ownership model: one PRIMARY owner (full control: config, delete,
// rename, reorder) + any number of SECONDARY members (record + send only).
// device-owners/<deviceId> holds the primary uid; <deviceId>/members holds
// every member with their role.
const NAME_MAX_LEN            = 60;
const DEFAULT_BRIGHTNESS_PCT  = 40;   // same defaults as StoryBox
const DEFAULT_VOLUME_PCT      = 50;
// OLED screen-off timeout: 30s .. 30min, 30s increments. Mirrors the
// device's own OLED_TIMEOUT_MS constant (firmware/include/constants.h) --
// that #define is now this field's DEFAULT/fallback value only; the actual
// runtime value is server-configurable per-device.
const DEFAULT_OLED_TIMEOUT_SEC = 30;
const OLED_TIMEOUT_MIN_SEC     = 30;      // 30 seconds
const OLED_TIMEOUT_MAX_SEC     = 30 * 60; // 30 minutes
const OLED_TIMEOUT_STEP_SEC    = 30;
// Sleep (master power rail off) timeout: 10..60min, 1min increments,
// default 60min. Mirrors the device's own SLEEP_IDLE_MS constant -- same
// relationship to the hardware #define as OLED_TIMEOUT above.
const DEFAULT_SLEEP_TIMEOUT_SEC = 60 * 60;
const SLEEP_TIMEOUT_MIN_SEC      = 10 * 60; // 10 minutes
const SLEEP_TIMEOUT_MAX_SEC      = 60 * 60; // 60 minutes
const SLEEP_TIMEOUT_STEP_SEC     = 60;
const INVITE_TTL_MS           = 7 * 24 * 60 * 60 * 1000;   // share links live 7 days

// ── Local ffmpeg conversion (same pattern as StoryBox) ──────────────────────
// CBR — the device seeks by byte rate. 256kbps was needlessly high for
// spoken-word content (sibling StoryBox/TalkieClockie use 64kbps for the
// exact same use case) and, combined with a 20+ minute story, produced a
// 44MB file that blew past the firmware's DL_MAX_BYTES cap outright (see
// TaleLight-nextgen's constants.h). Later dropped 256->192 as a deliberate
// middle ground (this product supports user-uploaded music/songs, not
// just narrated speech, and 64k mono is noticeably worse for real musical
// content) with DL_MAX_BYTES bumped to 64MB alongside it. Further dropped
// 192->128 purely to cut upload/download wall-clock time (a real user
// complaint) -- the two-pass loudnorm's ffmpeg cost is bitrate-independent
// (it's decode+analysis time on the SOURCE, not encode time), but encode
// time, file size, Storage transfer, and on-device SD-download time are
// all directly proportional to this constant. 128k mono is still clearly
// better than the siblings' 64k for music while giving back a meaningful
// chunk of the encode+transfer time 192k cost. This project's playback
// path (common_audio_util's background-task Helix decoder) reads the
// real bitrate straight from each MP3's own frame header at play time
// (MP3GetNextFrameInfo) rather than assuming a hardcoded value the way
// StoryBox's byte-offset sentence-seek math does -- so, unlike StoryBox,
// changing this constant here needs no firmware-side compatibility work
// at all; every already-downloaded file keeps playing/seeking correctly
// regardless of what bitrate it was encoded at.
const AUDIO_BITRATE_KBPS   = 128;
// -16 LUFS is a streaming/broadcast target — too hot for the board's small
// speaker + fixed-gain class-D amp, which distorted ("over-amplified"). -20 is
// 4 dB quieter; because pass 2 is linear, lowering the integrated target lowers
// the peaks by the same amount, so it eases loudness and peak distortion at
// once. The per-device volume slider trims from here. Make it quieter still
// (e.g. -23, EBU R128) if it clips on a fresh recording.
const AUDIO_LOUDNESS_LUFS  = -20;    // loudness-normalize across senders
const AUDIO_LOUDNESS_LRA   = 11;     // target loudness range
const AUDIO_LOUDNESS_TP    = -1.5;   // true-peak ceiling (dBTP)
const AUDIO_SAMPLE_RATE_HZ = 48000;  // pin output rate (loudnorm runs at 192k)

function tmpPath(suffix) {
  const name = `tl_${Date.now()}_${Math.random().toString(36).slice(2, 8)}${suffix || ''}`;
  return path.join(os.tmpdir(), name);
}

// Run ffmpeg/ffprobe by spawning the static binary directly. Returns stderr
// text on success (most filters log to stderr); rejects on non-zero exit.
function runFfmpeg(args) {
  return new Promise((resolve, reject) => {
    const proc = spawn(ffmpegStatic, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    let stderr = '';
    proc.stderr.on('data', d => { stderr += d.toString(); });
    proc.on('error', reject);
    proc.on('close', code => {
      if (code === 0) resolve(stderr);
      else reject(new Error(`ffmpeg exited ${code}\n${stderr}`));
    });
  });
}

function runFfprobe(args) {
  return new Promise((resolve, reject) => {
    const proc = spawn(ffprobeStatic.path, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    let stdout = '', stderr = '';
    proc.stdout.on('data', d => { stdout += d.toString(); });
    proc.stderr.on('data', d => { stderr += d.toString(); });
    proc.on('error', reject);
    proc.on('close', code => {
      if (code === 0) resolve(stdout);
      else reject(new Error(`ffprobe exited ${code}\n${stderr}`));
    });
  });
}

// Measure a file's loudness so the second pass can normalize with a single
// linear gain instead of dynamic (per-frame) compression. Returns the
// measured_* values loudnorm needs, or null if the JSON couldn't be read.
//
// Dynamic loudnorm (one pass, no measured values) pumps and squashes voice
// dynamics — the source of the "sounds worse than the raw take". The two-pass
// linear path is transparent.
async function measureLoudness(inPath) {
  const stderr = await runFfmpeg([
    '-i', inPath,
    '-vn',
    '-af', `loudnorm=I=${AUDIO_LOUDNESS_LUFS}:LRA=${AUDIO_LOUDNESS_LRA}:TP=${AUDIO_LOUDNESS_TP}:print_format=json`,
    '-f', 'null', '-',
  ]);
  // loudnorm prints the JSON block last on stderr; take the final {...}
  const start = stderr.lastIndexOf('{');
  const end   = stderr.lastIndexOf('}');
  if (start < 0 || end <= start) return null;
  try {
    const m = JSON.parse(stderr.slice(start, end + 1));
    for (const k of ['input_i', 'input_tp', 'input_lra', 'input_thresh', 'target_offset']) {
      if (m[k] == null || m[k] === '-inf' || m[k] === 'inf') return null;   // silent/degenerate input
    }
    return m;
  } catch { return null; }
}

// webm/opus (browser recording) → loudness-normalized mono CBR MP3.
// Returns { mp3Buffer, durationSeconds }.
async function convertToMp3(inputBuffer) {
  const inPath  = tmpPath('.webm');
  const mp3Path = tmpPath('.mp3');
  try {
    await fsp.writeFile(inPath, inputBuffer);

    // Pass 1 measures; pass 2 applies a single linear gain from the measurement.
    // If the measurement is unreadable (too short/silent), fall back to the
    // one-pass dynamic filter so a message still converts rather than failing.
    const m = await measureLoudness(inPath);
    const loudnorm = m
      ? `loudnorm=I=${AUDIO_LOUDNESS_LUFS}:LRA=${AUDIO_LOUDNESS_LRA}:TP=${AUDIO_LOUDNESS_TP}:` +
        `measured_I=${m.input_i}:measured_TP=${m.input_tp}:measured_LRA=${m.input_lra}:` +
        `measured_thresh=${m.input_thresh}:offset=${m.target_offset}:linear=true:print_format=summary`
      : `loudnorm=I=${AUDIO_LOUDNESS_LUFS}:LRA=${AUDIO_LOUDNESS_LRA}:TP=${AUDIO_LOUDNESS_TP}`;

    await runFfmpeg([
      '-y',
      '-i', inPath,
      '-vn',
      '-af', loudnorm,
      '-ar', String(AUDIO_SAMPLE_RATE_HZ),   // pin: loudnorm runs internally at 192k
      '-ac', '1',
      '-c:a', 'libmp3lame',
      '-b:a', `${AUDIO_BITRATE_KBPS}k`,
      mp3Path,
    ]);
    const probeOut = await runFfprobe([
      '-v', 'error',
      '-show_entries', 'format=duration',
      '-of', 'default=noprint_wrappers=1:nokey=1',
      mp3Path,
    ]);
    const durationSeconds = parseFloat(probeOut.trim()) || 0;
    const mp3Buffer = await fsp.readFile(mp3Path);
    return { mp3Buffer, durationSeconds };
  } finally {
    fsp.unlink(inPath).catch(() => {});
    fsp.unlink(mp3Path).catch(() => {});
  }
}

function getBucket() {
  return admin.storage().bucket();
}

// Helper: verify Firebase ID token from Authorization header
async function verifyAuth(req, res) {
  const idToken = req.headers.authorization?.split('Bearer ')[1];
  if (!idToken) {
    res.status(401).send('Unauthorized');
    return null;
  }
  try {
    return await admin.auth().verifyIdToken(idToken);
  } catch (e) {
    console.error('verifyIdToken failed:', e);
    res.status(401).send('Invalid token');
    return null;
  }
}

// ── Membership helpers ───────────────────────────────────────────────────────
async function getMemberRole(deviceId, uid) {
  const snap = await admin.database()
    .ref(`tale-light/${deviceId}/members/${uid}/role`).once('value');
  return snap.val();   // 'primary' | 'secondary' | null
}

// Enroll a user as a member (never downgrades an existing role). Returns role.
async function ensureMember(deviceId, decoded, role = 'secondary') {
  const existing = await getMemberRole(deviceId, decoded.uid);
  const finalRole = existing || role;
  const updates = {};
  updates[`tale-light/${deviceId}/members/${decoded.uid}`] = {
    role: finalRole,
    name: decoded.name || decoded.email || 'Unknown',
    addedAt: Date.now(),
  };
  updates[`tale-light/users/${decoded.uid}/devices/${deviceId}/role`] = finalRole;
  await admin.database().ref().update(updates);
  return finalRole;
}

// verifyAuth + primary-role gate. Sends the error response itself on failure.
async function requirePrimary(req, res, deviceId) {
  const decoded = await verifyAuth(req, res);
  if (!decoded) return null;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    res.status(400).send('Invalid or missing deviceId');
    return null;
  }
  const role = await getMemberRole(deviceId, decoded.uid);
  if (role !== 'primary') {
    res.status(403).send('Only the primary owner can do this');
    return null;
  }
  return decoded;
}

// Like requirePrimary, but also lets an admin act on ANY device (the admin
// console exposes the same per-device actions). uploadMessage's enroll-skip
// checks admin status independently, so no flag is threaded through here.
async function requirePrimaryOrAdmin(req, res, deviceId) {
  const decoded = await verifyAuth(req, res);
  if (!decoded) return null;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    res.status(400).send('Invalid or missing deviceId');
    return null;
  }
  const role = await getMemberRole(deviceId, decoded.uid);
  if (role === 'primary') return decoded;
  if (await checkIsAdmin(decoded.email)) return decoded;
  res.status(403).send('Only the primary owner or an admin can do this');
  return null;
}

// (P0c): verifyAuth + "member of this light (any role) or admin".
// Signed-in alone is not enough: deviceIds are public (QR, setup AP name).
// Sends the error response itself on failure; returns { decoded, role, isAdmin }.
async function requireMemberOrAdmin(req, res, deviceId) {
  const decoded = await verifyAuth(req, res);
  if (!decoded) return null;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    res.status(400).send('Invalid or missing deviceId');
    return null;
  }
  const role = await getMemberRole(deviceId, decoded.uid);
  if (role) return { decoded, role, isAdmin: false };
  if (await checkIsAdmin(decoded.email)) return { decoded, role: null, isAdmin: true };
  res.status(403).send('Only members of this light can see its tales');
  return null;
}

// True iff `token` is a live (unexpired) invite for the device.
async function inviteIsValid(deviceId, token) {
  if (!token || typeof token !== 'string' || /[.#$/\[\]]/.test(token)) return false;
  const snap = await admin.database().ref(`tale-light/${deviceId}/invites/${token}`).once('value');
  const inv = snap.val();
  return !!inv && (!inv.expiresAt || inv.expiresAt > Date.now());
}

// POST /api/talelight/registerDevice
// Auth required. Body: { deviceId, invite? }. First registrant on an unclaimed
// device becomes primary (config seeded); afterwards a NON-member may join as
// secondary only with a valid invite token (see createInvite). Idempotent for
// existing members.
const talelightRegisterDevice = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const decoded = await verifyAuth(req, res);
  if (!decoded) return;

  const { deviceId, invite } = req.body || {};
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }

  try {
    // MEMBERSHIP-FIRST: if this account is already a member, forward it straight
    // in and never look at the invite token. A grandparent who joined once must
    // keep getting the device screen on every future click of the same link —
    // even after that token has expired or been revoked. Ease of access for
    // people who already belong beats strictness; the token only gates NEW joins.
    const existing = await getMemberRole(deviceId, decoded.uid);
    if (existing) {
      const [cfgSnap, fwSnap] = await Promise.all([
        admin.database().ref(`tale-light/${deviceId}/config`).once('value'),
        admin.database().ref(`tale-light/${deviceId}/fwVersion`).once('value'),
      ]);
      return res.status(200).json({ ok: true, role: existing, config: cfgSnap.val(), fwVersion: fwSnap.val() || null });
    }

    // Atomically claim the primary slot iff vacant (two family members
    // scanning the QR at the same moment race safely here)
    const ownerRef = admin.database().ref(`tale-light/device-owners/${deviceId}`);
    const tx = await ownerRef.transaction(cur => (cur === null ? decoded.uid : undefined));
    const owner = tx.snapshot.val();
    const role = (owner === decoded.uid) ? 'primary' : 'secondary';

    // A non-member joining a CLAIMED device needs a live invite token. Without
    // one, a leaked bare deviceId link can't add a stranger to a child's device.
    if (role === 'secondary' && !(await inviteIsValid(deviceId, invite))) {
      return res.status(403).json({ error: 'invite-required' });
    }

    if (role === 'primary') {
      // Create config with defaults iff absent (an unclaimed device that was
      // forgotten by a previous primary keeps its old settings)
      const cfgRef = admin.database().ref(`tale-light/${deviceId}/config`);
      const cfgSnap = await cfgRef.once('value');
      if (!cfgSnap.exists()) {
        await cfgRef.set({
          name: 'TaleLight',
          brightnessPct: DEFAULT_BRIGHTNESS_PCT,
          volumePct: DEFAULT_VOLUME_PCT,
          oledTimeoutSec: DEFAULT_OLED_TIMEOUT_SEC,
          sleepTimeoutSec: DEFAULT_SLEEP_TIMEOUT_SEC,
          // FW 3.7.25: no touchPressDropPct = the light's calibrated default.
          createdAt: Date.now(),
        });
      }
    }

    await ensureMember(deviceId, decoded, role);
    const [cfgSnap, fwSnap] = await Promise.all([
      admin.database().ref(`tale-light/${deviceId}/config`).once('value'),
      admin.database().ref(`tale-light/${deviceId}/fwVersion`).once('value'),
    ]);
    return res.status(200).json({ ok: true, role, config: cfgSnap.val(), fwVersion: fwSnap.val() || null });
  } catch (err) {
    console.error('Error in talelightRegisterDevice:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/createInvite — Body: { deviceId }
// Primary-only. Returns a shareable secondary-invite token (reusing a live one
// if present, so the link stays stable across re-shares). The web wraps it as
// WEB_APP/?deviceId=…&invite=TOKEN and hands it to the native share sheet.
const talelightCreateInvite = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  const { deviceId } = req.body || {};
  const decoded = await requirePrimary(req, res, deviceId);
  if (!decoded) return;

  try {
    const now = Date.now();
    const invRef = admin.database().ref(`tale-light/${deviceId}/invites`);
    // Reuse an unexpired token so repeated "Share" clicks yield one stable link
    const snap = await invRef.once('value');
    let token = null;
    snap.forEach(child => {
      const v = child.val();
      if (!token && v && (!v.expiresAt || v.expiresAt > now)) token = child.key;
    });
    if (!token) {
      token = crypto.randomBytes(18).toString('base64url');   // 24 chars, url-safe
      await invRef.child(token).set({ createdBy: decoded.uid, createdAt: now, expiresAt: now + INVITE_TTL_MS });
    }
    return res.status(200).json({ ok: true, token, expiresAt: (snap.child(token).val()?.expiresAt) || now + INVITE_TTL_MS });
  } catch (err) {
    console.error('Error in talelightCreateInvite:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/revokeInvites — Body: { deviceId }
// Primary-only. Kills every outstanding invite link (one-click "stop sharing").
// Existing members are unaffected — this only stops NEW joins.
const talelightRevokeInvites = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  const { deviceId } = req.body || {};
  const decoded = await requirePrimary(req, res, deviceId);
  if (!decoded) return;

  try {
    await admin.database().ref(`tale-light/${deviceId}/invites`).remove();
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightRevokeInvites:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/removeMember — Body: { deviceId, uid }
// Primary-only. Revokes a secondary's access (the "un-share with this person"
// complement to invites). The primary can't remove themselves here — that's
// forgetDevice — and there is only ever one primary, so the target is always a
// secondary and no ownership succession is needed.
const talelightRemoveMember = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  const { deviceId, uid } = req.body || {};
  const decoded = await requirePrimary(req, res, deviceId);
  if (!decoded) return;

  if (!uid) return res.status(400).send('Missing uid');
  if (uid === decoded.uid) return res.status(400).send('Use forget-device to remove yourself');

  try {
    const role = await getMemberRole(deviceId, uid);
    if (!role) return res.status(404).send('Not a member of this device');
    if (role === 'primary') return res.status(400).send('Cannot remove the primary owner');
    const updates = {};
    updates[`tale-light/${deviceId}/members/${uid}`] = null;
    updates[`tale-light/users/${uid}/devices/${deviceId}`] = null;
    await admin.database().ref().update(updates);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightRemoveMember:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/deviceConfig?deviceId=XXXX
// Auth required. For members: config + own role (+ members list for the
// primary). For non-members: just { initialized, role: null } so the web app
// can drive the "New Device detected" flow.
const talelightGetDeviceConfig = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');

  const decoded = await verifyAuth(req, res);
  if (!decoded) return;

  const { deviceId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }

  try {
    const [ownerSnap, roleSnap] = await Promise.all([
      admin.database().ref(`tale-light/device-owners/${deviceId}`).once('value'),
      admin.database().ref(`tale-light/${deviceId}/members/${decoded.uid}/role`).once('value'),
    ]);
    const role = roleSnap.val();
    const initialized = ownerSnap.exists();

    if (!role) return res.status(200).json({ initialized, role: null });

    const [cfgSnap, fwSnap] = await Promise.all([
      admin.database().ref(`tale-light/${deviceId}/config`).once('value'),
      admin.database().ref(`tale-light/${deviceId}/fwVersion`).once('value'),
    ]);
    const config = cfgSnap.val();
    // fwVersion: what the light last reported to checkUpdate (null if never).
    // The touch-sensitivity slider needs it: what a null touchPressDropPct
    // means changed with FW 3.7.27 (public/touch_sensitivity_ui.js).
    const out = { initialized, role, config, fwVersion: fwSnap.val() || null };

    if (role === 'primary') {
      const memSnap = await admin.database().ref(`tale-light/${deviceId}/members`).once('value');
      out.members = [];
      memSnap.forEach(child => {
        out.members.push({ uid: child.key, ...child.val() });
      });
    }
    return res.status(200).json(out);
  } catch (err) {
    console.error('Error in talelightGetDeviceConfig:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/setDeviceConfig
// Primary or admin. Body: { deviceId, name?, brightnessPct?, volumePct?,
//                        oledTimeoutSec?, sleepTimeoutSec?,
//                        touchPressDropPct?, touchInput? }  (3.7.39: digitalActiveLevel /
//                        digitalDebounceMs are fixed -- ignored if sent)
// touchPressDropPct: number 4..25 (0.1 % steps) or null (= default); a legacy
// touchSensitivity level (1..9, from a cached pre-3.7.25 page) is converted.
// 3.7.34: the touch settings (sensitivity + touch input) are ADMIN-ONLY (the
// slider left the owner's web app): from a primary who isn't an admin they
// are ignored (a cached old page still posts touchPressDropPct when its
// slider moved -- the rest of its save goes through, the stored value stays).
const talelightSetDeviceConfig = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, name, brightnessPct, volumePct, oledTimeoutSec, sleepTimeoutSec } = req.body || {};
  const decoded = await requirePrimaryOrAdmin(req, res, deviceId);
  if (!decoded) return;
  const isAdmin = await checkIsAdmin(decoded.email);
  const touchSensitivity = isAdmin ? (req.body || {}).touchSensitivity : undefined;
  const hasPressDrop = isAdmin && Object.prototype.hasOwnProperty.call(req.body || {}, 'touchPressDropPct');
  const hasTouchInput = isAdmin && touchInputFieldsPresent(req.body);
  const hasScreenRotation = isAdmin && screenRotationFieldPresent(req.body);   // FW 3.7.40: admin only
  if (!isAdmin && screenRotationFieldPresent(req.body)) {
    console.log(`setDeviceConfig ${deviceId}: screenRotation from a non-admin ignored (admin console only)`);
  }
  if (!isAdmin && (Object.prototype.hasOwnProperty.call(req.body || {}, 'touchPressDropPct') ||
                   (req.body || {}).touchSensitivity !== undefined || touchInputFieldsPresent(req.body))) {
    console.log(`setDeviceConfig ${deviceId}: touch settings from a non-admin ignored (admin console only)`);
  }

  try {
    const updates = {};
    if (name !== undefined) {
      const clean = String(name).trim().slice(0, NAME_MAX_LEN);
      if (!clean) return res.status(400).send('Name cannot be empty');
      updates[`tale-light/${deviceId}/config/name`] = clean;
    }
    const clampPct = v => Math.max(0, Math.min(100, Math.round(Number(v))));
    if (brightnessPct !== undefined) {
      if (isNaN(Number(brightnessPct))) return res.status(400).send('Invalid brightnessPct');
      updates[`tale-light/${deviceId}/config/brightnessPct`] = clampPct(brightnessPct);
    }
    if (volumePct !== undefined) {
      if (isNaN(Number(volumePct))) return res.status(400).send('Invalid volumePct');
      updates[`tale-light/${deviceId}/config/volumePct`] = clampPct(volumePct);
    }
    // Clamp to the same [min, max] the web UI's slider enforces, then snap
    // to the nearest step -- a client bypassing the slider (raw API call)
    // can't smuggle in an off-grid or out-of-range value the device was
    // never designed/tested against.
    const clampStep = (v, min, max, step) => {
      const n = Math.max(min, Math.min(max, Math.round(Number(v))));
      return min + Math.round((n - min) / step) * step;
    };
    if (oledTimeoutSec !== undefined) {
      if (isNaN(Number(oledTimeoutSec))) return res.status(400).send('Invalid oledTimeoutSec');
      updates[`tale-light/${deviceId}/config/oledTimeoutSec`] =
        clampStep(oledTimeoutSec, OLED_TIMEOUT_MIN_SEC, OLED_TIMEOUT_MAX_SEC, OLED_TIMEOUT_STEP_SEC);
    }
    if (sleepTimeoutSec !== undefined) {
      if (isNaN(Number(sleepTimeoutSec))) return res.status(400).send('Invalid sleepTimeoutSec');
      updates[`tale-light/${deviceId}/config/sleepTimeoutSec`] =
        clampStep(sleepTimeoutSec, SLEEP_TIMEOUT_MIN_SEC, SLEEP_TIMEOUT_MAX_SEC, SLEEP_TIMEOUT_STEP_SEC);
    }
    // FW 3.7.25: the PHYSICAL awake press drop (% of the light's untouched
    // baseline), validated against the firmware's range; null = default
    // (removes the key). Awake taps only. See touch_sensitivity.js.
    if (hasPressDrop) {
      const v = validateTouchPressDropPct(req.body.touchPressDropPct);
      if (!v.ok) return res.status(400).send('Invalid touchPressDropPct (4..25 or null)');
      updates[`tale-light/${deviceId}/config/touchPressDropPct`] = v.value;
      updates[`tale-light/${deviceId}/config/touchSensitivity`] = null;   // retire the 3.7.24 level
    } else if (touchSensitivity !== undefined) {
      // A page cached from 3.7.24 still posts the 1..9 level: store its physical value.
      const pct = legacyLevelToDropPct(touchSensitivity);
      if (pct === undefined) return res.status(400).send('Invalid touchSensitivity');
      updates[`tale-light/${deviceId}/config/touchPressDropPct`] = pct;
      updates[`tale-light/${deviceId}/config/touchSensitivity`] = null;
    }
    // FW 3.7.34: touch input (admin only, see above). null = default (removed).
    if (hasTouchInput) {
      const ti = validateTouchInputBody(req.body);
      if (!ti.ok) return res.status(400).send(ti.error);
      for (const [k, v] of Object.entries(ti.updates)) updates[`tale-light/${deviceId}/config/${k}`] = v;
    }
    // FW 3.7.40: screen rotation 0 | 180 (admin only). null = default (removed).
    if (hasScreenRotation) {
      const sr = validateScreenRotationBody(req.body);
      if (!sr.ok) return res.status(400).send(sr.error);
      for (const [k, v] of Object.entries(sr.updates)) updates[`tale-light/${deviceId}/config/${k}`] = v;
    }
    // FW 3.7.55: amplifier gain 20 | 13 dB (admin only). null = default (removed).
    const ag = ampGainUpdatesFor(req.body, isAdmin);
    if (ag.ignored) console.log(`setDeviceConfig ${deviceId}: ampGainDb from a non-admin ignored (admin console only)`);
    if (!ag.ok) return res.status(400).send(ag.error);
    for (const [k, v] of Object.entries(ag.updates)) updates[`tale-light/${deviceId}/config/${k}`] = v;
    // FW 3.7.62: charge sense true | false (admin only, soundapp v4.5+ boards).
    // null = default (removed). Never on together with touchInput capacitive.
    const cs = chargeSenseUpdatesFor(req.body, isAdmin);
    if (cs.ignored) console.log(`setDeviceConfig ${deviceId}: chargeSense from a non-admin ignored (admin console only)`);
    if (!cs.ok) return res.status(400).send(cs.error);
    const touchUpdate = hasTouchInput ? (req.body || {}).touchInput : undefined;
    if ('chargeSense' in cs.updates || touchUpdate === 'capacitive') {
      const cur = (await admin.database().ref(`tale-light/${deviceId}/config`).once('value')).val() || {};
      const conflict = chargeSenseConflict(cur, touchUpdate, cs.updates.chargeSense);
      if (conflict) return res.status(400).send(conflict);
    }
    for (const [k, v] of Object.entries(cs.updates)) updates[`tale-light/${deviceId}/config/${k}`] = v;
    // FW 3.7.63: board revision le43 | v44 | v45 (admin only; the admin
    // console's one hardware setting). Replaces the stored ampGainDb /
    // chargeSense; v45 resets touchInput to digital. Capacitive touch is only
    // kept on a light that already has it, never on v45 (touchInputConflict()).
    const br = boardRevUpdatesFor(req.body, isAdmin);
    if (br.ignored) console.log(`setDeviceConfig ${deviceId}: boardRev from a non-admin ignored (admin console only)`);
    if (!br.ok) return res.status(400).send(br.error);
    if (touchUpdate === 'capacitive' || 'boardRev' in br.updates) {
      const cur = (await admin.database().ref(`tale-light/${deviceId}/config`).once('value')).val() || {};
      const conflict = touchInputConflict(cur, touchUpdate, br.updates.boardRev);
      if (conflict) return res.status(400).send(conflict);
    }
    for (const [k, v] of Object.entries(br.updates)) updates[`tale-light/${deviceId}/config/${k}`] = v;
    if (Object.keys(updates).length === 0) return res.status(400).send('Nothing to update');

    updates[`tale-light/${deviceId}/config/updatedAt`] = Date.now();
    await admin.database().ref().update(updates);   // atomic multi-path write
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightSetDeviceConfig:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/forgetDevice
// Any member. Body: { deviceId, successorUid? }
// Secondary: just leaves. Primary: 0 secondaries → device left unclaimed;
// 1 secondary → auto-promoted; >1 → 409 with the list, caller retries with
// successorUid to appoint.
const talelightForgetDevice = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const decoded = await verifyAuth(req, res);
  if (!decoded) return;

  const { deviceId, successorUid } = req.body || {};
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }

  try {
    const role = await getMemberRole(deviceId, decoded.uid);
    if (!role) return res.status(404).send('Not a member of this device');

    const updates = {};
    updates[`tale-light/${deviceId}/members/${decoded.uid}`] = null;
    updates[`tale-light/users/${decoded.uid}/devices/${deviceId}`] = null;

    if (role === 'primary') {
      const memSnap = await admin.database().ref(`tale-light/${deviceId}/members`).once('value');
      const secondaries = [];
      memSnap.forEach(child => {
        if (child.key !== decoded.uid) secondaries.push({ uid: child.key, ...child.val() });
      });

      if (secondaries.length === 0) {
        updates[`tale-light/device-owners/${deviceId}`] = null;   // unclaimed
      } else {
        let successor = null;
        if (secondaries.length === 1) successor = secondaries[0].uid;
        else if (successorUid && secondaries.some(s => s.uid === successorUid)) successor = successorUid;
        else {
          return res.status(409).json({ needSuccessor: true, secondaries });
        }
        updates[`tale-light/device-owners/${deviceId}`] = successor;
        updates[`tale-light/${deviceId}/members/${successor}/role`] = 'primary';
        updates[`tale-light/users/${successor}/devices/${deviceId}/role`] = 'primary';
      }
    }

    await admin.database().ref().update(updates);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightForgetDevice:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/uploadMessage
// Auth required. Multipart: file (webm), deviceId, label, durationSeconds
//
// Called via the DIRECT Cloud Functions URL
// (https://us-central1-<project-id>.cloudfunctions.net/talelightUpload),
// NOT the /api/talelight/uploadMessage Hosting rewrite every other endpoint
// in this file uses -- Firebase Hosting enforces a hard 60-second request
// timeout on rewritten requests regardless of the function's own
// timeoutSeconds (undocumented as a 502 in practice; Firebase's own docs
// promise a 504 -- same underlying cause, a long story's ffmpeg convert
// routinely took 80-150s in the real failure this fixes). The function
// itself completed successfully every time (verified via Cloud Run's own
// request logs showing 200s) -- only the BROWSER never saw the response,
// so calling the function directly (bypassing Hosting's proxy entirely)
// is the fix, not a performance optimization to fit under 60s. This is
// the ONLY endpoint in this codebase that needs this -- every other
// request here comfortably finishes in well under a second.
//
// Direct calls are cross-origin from the Hosting-served page's point of
// view, so this (uniquely among this file's endpoints) needs real CORS
// handling: a preflight OPTIONS response AND Access-Control-Allow-Origin
// on the real POST response. Restricted to this site's two Firebase
// Hosting origins (not a wildcard) since the endpoint accepts a Bearer
// token and writes on the caller's behalf.
const TALELIGHT_UPLOAD_ALLOWED_ORIGINS = new Set(TL.WEB_ORIGINS);   // tl_config.js / TL_WEB_ORIGINS

// 20+ minute m4a uploads (real-world case: 502 from Cloud Run's LB with
// "Memory limit of 256 MiB exceeded with 276 MiB used" in the function's
// own logs) blow well past Gen2's 256MiB default -- the whole flow holds
// several full-length buffers in memory at once (raw upload -> fileBuffer,
// then ffmpeg's own decode/loudnorm/encode working set, then the read-back
// mp3Buffer for the Storage upload), all scaling with input duration since
// nothing here streams to disk incrementally. Matches sbUploadStory's own
// 2GiB on the sibling StoryBox product for the same long-form-audio job;
// sbUploadGreeting/sbAdminUploadFirmware use 1GiB for shorter/one-shot
// payloads, so 2GiB (not a smaller bump) is the right tier for this path.
const talelightUpload = onRequest({ timeoutSeconds: 540, memory: '2GiB', invoker: 'public' }, async (req, res) => {
  const origin = req.headers.origin;
  if (origin && TALELIGHT_UPLOAD_ALLOWED_ORIGINS.has(origin)) {
    res.set('Access-Control-Allow-Origin', origin);
    res.set('Vary', 'Origin');
  }
  if (req.method === 'OPTIONS') {
    res.set('Access-Control-Allow-Methods', 'POST');
    res.set('Access-Control-Allow-Headers', 'Authorization, Content-Type');
    res.set('Access-Control-Max-Age', '3600');
    return res.status(204).send('');
  }
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const decodedToken = await verifyAuth(req, res);
  if (!decodedToken) return;

  const busboy = Busboy({ headers: req.headers });
  let fileBuffer = null;
  let fields = {};

  busboy.on('file', (fieldname, file) => {
    if (fieldname !== 'file') { file.resume(); return; }
    const chunks = [];
    file.on('data', chunk => chunks.push(chunk));
    file.on('end', () => { fileBuffer = Buffer.concat(chunks); });
  });

  busboy.on('field', (fieldname, value) => { fields[fieldname] = value; });

  busboy.on('finish', async () => {
    const { deviceId, label, durationSeconds } = fields;

    if (!deviceId || !label || !fileBuffer) {
      return res.status(400).send('Missing required fields: deviceId, label, file');
    }
    if (!DEVICE_ID_REGEX.test(deviceId)) {
      return res.status(400).send('Invalid deviceId format');
    }

    // Only members may send. A non-member needs a live invite (which enrolls
    // them below) or admin rights; otherwise a stolen deviceId can't push audio
    // to a child's device. Checked BEFORE the ffmpeg conversion so a rejected
    // request wastes no work and leaves no orphan file.
    const uploaderRole = await getMemberRole(deviceId, decodedToken.uid);
    if (!uploaderRole) {
      const isAdminUploader = await checkIsAdmin(decodedToken.email);
      if (!isAdminUploader && !(await inviteIsValid(deviceId, fields.invite))) {
        return res.status(403).json({ error: 'invite-required' });
      }
    }

    try {
      // Convert webm → mp3 locally with the bundled ffmpeg (like StoryBox);
      // CBR because the device seeks (resume/jog) by byte rate
      const { mp3Buffer, durationSeconds: probedDuration } = await convertToMp3(fileBuffer);

      // Generate trackId via RTDB push key
      const trackRef = admin.database().ref(`tale-light/${deviceId}/tracks`).push();
      const trackId = trackRef.key;

      // Save mp3 to Storage (PRIVATE bucket since then: no public URL,
      // clients get short-lived signed URLs). Uniform bucket-level access,
      // so no per-object ACLs. The stored contentDisposition is only the
      // upload-time name and is NOT updated on rename: every UI download is a
      // signed audioUrl whose response-content-disposition (current label)
      // overrides it. cacheControl keeps any cache from holding a copy.
      const filePath = `${deviceId}/${trackId}.mp3`;
      await getBucket().file(filePath).save(mp3Buffer, {
        metadata: { contentType: 'audio/mpeg', contentDisposition: audioContentDisposition(label),
                    cacheControl: AUDIO_CACHE_CONTROL },
      });

      const fileUrl = internalFileUrl(filePath);   // internal reference, never sent to a client

      const now = Date.now();
      await trackRef.set({
        label,
        senderName: decodedToken.name || decodedToken.email || 'Unknown',
        senderUid: decodedToken.uid,
        sentAt: now,
        fileUrl,
        // ffprobe of the converted file is authoritative; client value is fallback
        durationSeconds: probedDuration || parseFloat(durationSeconds) || 0,
        played: false,
        // Negative timestamp: a new arrival sorts ahead of every explicitly
        // ordered track (reorderTracks writes 1..N) and ahead of older
        // arrivals, so it lands first in the list and first in the queue.
        playOrder: -now,
        inQueue: true,
      });

      // Increment story/joke counter if applicable
      if (/^Story #\d+$/.test(label)) {
        await admin.database().ref(`tale-light/${deviceId}/counters/story`)
          .transaction(n => (n || 0) + 1);
      } else if (/^Joke #\d+$/.test(label)) {
        await admin.database().ref(`tale-light/${deviceId}/counters/joke`)
          .transaction(n => (n || 0) + 1);
      }

      // Sending auto-enrolls the sender as a secondary member (never
      // downgrades an existing primary). An admin acting from the console is
      // the exception: if they aren't already a member, don't silently enroll
      // them into the family — they upload on the family's behalf, not as kin.
      const senderRole = await getMemberRole(deviceId, decodedToken.uid);
      const senderIsAdmin = !senderRole && await checkIsAdmin(decodedToken.email);
      if (!senderIsAdmin) {
        await ensureMember(deviceId, decodedToken);
        await admin.database()
          .ref(`tale-light/users/${decodedToken.uid}/devices/${deviceId}/lastSentAt`)
          .set(now);
      }

      return res.status(200).json({ trackId });
    } catch (err) {
      console.error('Error in talelightUpload:', err);
      return res.status(500).send('Internal Server Error');
    }
  });

  busboy.end(req.rawBody);
});

// GET /api/talelight/deviceState?deviceId=XXXX
// No auth — called by the physical device.
// Returns all non-deleted tracks sorted by sentAt ascending. The device is
// the source of truth for played/progress state; the server only tracks
// existence (soft-delete via `deleted`).
// Shared list order across device + web: three zones — pinned (top), normal,
// hidden (bottom) — then playOrder, then sentAt. Pinned/hidden are mutually
// exclusive, so a track is in exactly one zone.
function trackZone(t) { return t.pinned ? 0 : (t.hidden ? 2 : 1); }
function sortTracksByZone(tracks) {
  tracks.sort((a, b) =>
    trackZone(a) - trackZone(b) ||
    (a.playOrder || 0) - (b.playOrder || 0) ||
    (a.sentAt || 0) - (b.sentAt || 0));
  return tracks;
}

const talelightGetDeviceState = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');

  const { deviceId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }
  // signature check / activation code / 401 when the light must
  // be activated or is enforced (log-only for every device until then).
  if (!await deviceAuth.deviceAuthGate(admin, req, res,
    { deviceId, endpoint: 'deviceState', enforceable: true, fw: deviceFw(req) })) return;
  // tales (and their audio links) only for a request signed by
  // THIS light's bound key. Anything else the gate let through (unsigned,
  // unbound key of a not-yet-enforced light, auth mode off) gets 401: the
  // light keeps its cached tales on any non-200. A gate that failed on an
  // RTDB error answers 503 instead (nothing was verified either way).
  const signedOk = res.get('X-TL-Auth') === 'ok';
  if (!signedOk && !await legacyPublicUrlsOn()) {
    res.set('Cache-Control', 'no-store');
    if (res.tlGateError) { res.set('Retry-After', '60'); return res.status(503).send('Try again later'); }
    const auth = res.get('X-TL-Auth') || 'unsigned';
    const code = res.get('X-TL-Code');
    return res.status(401).json(auth === 'activate' && code
      ? { error: 'activation-required', code }
      : { error: 'signature-required', auth });
  }

  try {
    // FW 3.7.40: the light reports a screen rotation changed on the light
    // itself (?screenRotation=0|180). Stored only from a validly SIGNED
    // request (X-TL-Auth ok = an activated light's key), before the config is
    // read, so this response already carries it.
    const reportedRot = reportedScreenRotation(req.query);
    if (reportedRot !== undefined) {
      if (res.get('X-TL-Auth') === 'ok') {
        await admin.database().ref(`tale-light/${deviceId}/config`).update({
          screenRotation: reportedRot, screenRotationBy: 'device', updatedAt: Date.now(),
        });
        console.log(`deviceState ${deviceId}: screenRotation ${reportedRot} reported by the light (stored)`);
      } else {
        console.log(`deviceState ${deviceId}: screenRotation ${reportedRot} report ignored (request not validly signed)`);
      }
    }
    // FW 3.7.62: the light's charge state (?charge=on_battery|charging|charged
    // &vbat=<mV>, sent only while charge sense is active), signed requests only.
    const rc = reportedCharge(req.query);
    if (rc !== undefined && res.get('X-TL-Auth') === 'ok') {
      await admin.database().ref(`tale-light/${deviceId}/charge`).set({ ...rc, at: Date.now() });
    }
    const [snap, cfgSnap] = await Promise.all([
      admin.database().ref(`tale-light/${deviceId}/tracks`).once('value'),
      admin.database().ref(`tale-light/${deviceId}/config`).once('value'),
    ]);
    const rows = [];
    if (snap.exists()) {
      snap.forEach(child => {
        const val = child.val();
        // Hidden tracks are never sent to the device — not even their metadata.
        // The device deletes any local copy when a track drops out of the poll.
        // Metadata-less nodes (ghosts) are never real tales.
        if (hasTrackContent(val) && !val.deleted && !val.hidden) rows.push({ trackId: child.key, ...val });
      });
      // Pinned first, then the user-defined order (reorderTracks writes 1..N),
      // then sentAt. New arrivals carry a negative playOrder so they sort first.
      sortTracksByZone(rows);
    }
    // each tale's fileUrl is a fresh V4 signed URL for the
    // light's OWN object (<deviceId>/...), DEVICE_URL_TTL_MS long. Only the
    // fields the firmware reads are sent (no senderUid etc.). A signing
    // failure is a 503, never a tale without a URL: firmware drops a tale's
    // local MP3 when its fileUrl is empty (hardware D-e), a non-200 keeps it.
    const legacy = !signedOk && await legacyPublicUrlsOn();
    let tracks;
    try {
      tracks = await Promise.all(rows.map(async (t) => {
        const objectPath = trackObjectPath(deviceId, t.trackId, t);
        const url = legacy ? legacyPublicAudioUrl(objectPath)
          : (await signedAudioUrl(getBucket(), objectPath, { ttlMs: DEVICE_URL_TTL_MS })).url;
        return deviceTrack(t.trackId, t, url);
      }));
    } catch (e) {
      console.error(`deviceState ${deviceId}: signing audio URLs failed:`, e.message);
      res.set('Retry-After', '60');
      return res.status(503).send('Audio links unavailable, retry later');
    }
    const cfg = cfgSnap.val() || {};
    const config = deviceStateConfig(cfg, {
      brightnessPct: DEFAULT_BRIGHTNESS_PCT, volumePct: DEFAULT_VOLUME_PCT,
      oledTimeoutSec: DEFAULT_OLED_TIMEOUT_SEC, sleepTimeoutSec: DEFAULT_SLEEP_TIMEOUT_SEC,
    });
    res.set('Cache-Control', 'no-store');
    return res.status(200).json({ deviceId, config, tracks });
  } catch (err) {
    console.error('Error in talelightGetDeviceState:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/trackUrl?deviceId=X&trackId=Y   (FW 3.7.53)
// The light asks for a FRESH signed URL for one of its own tales when the one
// from deviceState expired / was refused (403) mid-download, then resumes
// with a Range request. Signed request by the light's bound key only (401
// otherwise, 410 for a deleted light); 404 for a tale that is not (or no
// longer) on this light: deleted, hidden, unknown or a ghost.
// -> { url, expiresAt }
const talelightTrackUrl = onRequest({ timeoutSeconds: 30, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');
  const { deviceId, trackId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid or missing deviceId');
  if (!validTrackId(trackId)) return res.status(400).send('Invalid or missing trackId');
  if (!await deviceAuth.deviceAuthGate(admin, req, res,
    { deviceId, endpoint: 'trackUrl', enforceable: true, fw: deviceFw(req) })) return;
  res.set('Cache-Control', 'no-store');
  if (res.get('X-TL-Auth') !== 'ok') {
    if (res.tlGateError) { res.set('Retry-After', '60'); return res.status(503).send('Try again later'); }
    return res.status(401).json({ error: 'signature-required', auth: res.get('X-TL-Auth') || 'unsigned' });
  }
  try {
    const val = (await admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`).once('value')).val();
    if (!hasTrackContent(val) || val.deleted || val.hidden || val.audioErasedAt) {
      return res.status(404).json({ error: 'no-such-tale' });
    }
    const s = await signedAudioUrl(getBucket(), trackObjectPath(deviceId, trackId, val), { ttlMs: DEVICE_URL_TTL_MS });
    return res.status(200).json(s);
  } catch (err) {
    console.error('Error in talelightTrackUrl:', err);
    return res.status(503).send('Try again later');
  }
});

// GET /api/talelight/audioUrl?deviceId=X&trackId=Y[&download=1]
// Web app + admin console: a signed URL to play (inline) or download
// (Content-Disposition: attachment; filename=<tale name>.mp3) one tale.
// Members of the light (any role) and admins only; 403 for anyone else.
// A deleted tale's audio is erased: 410 (admin) / 404 (member).
// -> { url, expiresAt }
const talelightAudioUrl = onRequest({ timeoutSeconds: 30, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');
  const decoded = await verifyAuth(req, res);
  if (!decoded) return;
  const { deviceId, trackId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid or missing deviceId');
  if (!validTrackId(trackId)) return res.status(400).send('Invalid or missing trackId');
  res.set('Cache-Control', 'no-store');
  try {
    const role = await getMemberRole(deviceId, decoded.uid);
    const isAdmin = !role && await checkIsAdmin(decoded.email);
    if (!role && !isAdmin) return res.status(403).send('Only members of this light can play its tales');
    const val = (await admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`).once('value')).val();
    if (!hasTrackContent(val)) return res.status(404).send('Tale not found');
    if (val.audioErasedAt || (val.deleted && !isAdmin)) {
      return res.status(isAdmin ? 410 : 404).send(isAdmin ? 'The audio of this deleted tale was erased' : 'Tale not found');
    }
    const download = req.query.download === '1' || req.query.download === 'true';
    const s = await signedAudioUrl(getBucket(), trackObjectPath(deviceId, trackId, val), {
      ttlMs: WEB_URL_TTL_MS,
      disposition: download ? audioContentDisposition(val.label) : 'inline',
    });
    console.log(JSON.stringify({ tlAudioUrl: `${deviceId}/${trackId}`, uid: decoded.uid, role: role || 'admin', download }));
    return res.status(200).json(s);
  } catch (err) {
    console.error('Error in talelightAudioUrl:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// Rewrite playOrder for the WHOLE list in one atomic update, so concurrent
// reorders (or two tabs) resolve to one coherent order — last write wins,
// never an interleaving. Tracks missing from `order` keep their negative
// timestamp playOrder and stay ahead of the explicitly ordered ones — a
// message that arrived mid-reorder is not silently demoted to the end.
// Returns an error string, or null on success.
async function applyReorder(deviceId, order) {
  if (!Array.isArray(order) || order.length === 0 || order.length > 500) {
    return 'Missing or invalid order';
  }
  const snap = await admin.database().ref(`tale-light/${deviceId}/tracks`).once('value');
  if (!snap.exists()) return 'No tracks found';
  const existing = new Set();
  // NOTE: RTDB forEach CANCELS iteration when the callback returns truthy —
  // expression-body arrows (Set.add / Array.push return truthy) silently
  // stop after the first child. Always use a braced body here.
  snap.forEach(child => { if (hasTrackContent(child.val())) existing.add(child.key); });

  const updates = {};
  let pos = 1;
  for (const trackId of order) {
    if (typeof trackId !== 'string' || !existing.has(trackId)) continue;
    updates[`tale-light/${deviceId}/tracks/${trackId}/playOrder`] = pos++;
  }
  if (!Object.keys(updates).length) return 'No known tracks in order';

  await admin.database().ref().update(updates);
  return null;
}

// POST /api/talelight/reorderTracks
// Primary only. Body: { deviceId, order: [trackId, ...] } — full desired order.
const talelightReorderTracks = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, order } = req.body || {};
  const decoded = await requirePrimary(req, res, deviceId);
  if (!decoded) return;

  try {
    const err = await applyReorder(deviceId, order);
    if (err) return res.status(400).send(err);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightReorderTracks:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/syncPlayed
// Called by the physical device during its poll, signed by its bound key. Body:
// { deviceId, played: [trackId, ...], unplayed: [trackId, ...] }. The device is
// the source of truth for played state, so this is two-way: `played` sets
// wasPlayed=true, `unplayed` (user marked a track unplayed on the device) clears
// it back to false. The web app shows the Unplayed/Played chip from wasPlayed.
const talelightSyncPlayed = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, played, unplayed, pinned, unpinned } = req.body || {};
  // unplayed/pinned/unpinned are optional (older firmware omits them)
  const okArr = (a) => a === undefined || Array.isArray(a);
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId) || !Array.isArray(played) ||
      !okArr(unplayed) || !okArr(pinned) || !okArr(unpinned)) {
    return res.status(400).send('Missing or invalid fields');
  }
  if (!await deviceAuth.deviceAuthGate(admin, req, res,
    { deviceId, endpoint: 'syncPlayed', enforceable: true, fw: deviceFw(req) })) return;
  // (P0c): same rule as deviceState -- only a request signed by
  // THIS light's bound key may write played/pinned flags (401 otherwise,
  // 503 when the gate itself failed). The light keeps the flags dirty on any
  // non-200 and resends them at the next sync. The legacyPublicUrls rollback
  // switch reopens this together with deviceState.
  if (res.get('X-TL-Auth') !== 'ok' && !await legacyPublicUrlsOn()) {
    res.set('Cache-Control', 'no-store');
    if (res.tlGateError) { res.set('Retry-After', '60'); return res.status(503).send('Try again later'); }
    return res.status(401).json({ error: 'signature-required', auth: res.get('X-TL-Auth') || 'unsigned' });
  }

  try {
    const now = Date.now();
    // One merged patch per track, then a guarded (transactional) write per
    // track: a report for a track the server no longer has -- or has only as
    // a metadata-less ghost -- is IGNORED, never written. The old plain
    // multi-path update re-created {wasPlayed, wasPlayedAt} stub nodes for
    // erased tracks. The light treats the 200 as "reported" and
    // prunes such tales itself (they are not in deviceState).
    const patches = new Map();
    const add = (list, fields) => {
      for (const trackId of (list || []).slice(0, 200)) {
        if (!validTrackId(trackId)) continue;
        patches.set(trackId, { ...(patches.get(trackId) || {}), ...fields });
      }
    };
    add(played,   { wasPlayed: true,  wasPlayedAt: now });
    add(unplayed, { wasPlayed: false, wasPlayedAt: now });
    // Pin is a shared flag; the device can toggle it too. Pinning clears the
    // hidden flag (a message can't be both pinned-top and hidden-bottom).
    add(pinned,   { pinned: true, hidden: false });
    add(unpinned, { pinned: false });
    const base = `tale-light/${deviceId}/tracks`;
    const ids = [...patches.keys()];
    const results = await Promise.all(ids.map(id =>
      guardedTrackUpdate(admin.database().ref(`${base}/${id}`), patches.get(id))));
    const ignored = ids.filter((_, i) => results[i] !== 'ok');
    if (ignored.length) console.warn(`syncPlayed ${deviceId}: ignored ${ignored.length} unknown/ghost track(s): ${ignored.join(',')}`);
    return res.status(200).json({ ok: true, ignored: ignored.length });
  } catch (err) {
    console.error('Error in talelightSyncPlayed:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/deleteTrack
// Auth required. Body: { deviceId, trackId }
const talelightDeleteTrack = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, trackId } = req.body || {};
  const decodedToken = await requirePrimary(req, res, deviceId);
  if (!decodedToken) return;

  if (!trackId) {
    return res.status(400).send('Missing or invalid fields');
  }

  try {
    // Delete = the tale leaves the web app and (next sync) the
    // light, AND its MP3 is erased from Storage at once. The RTDB node stays
    // as a deleted record (deleted/deletedAt/audioErasedAt) so ghost logic
    // and the admin history keep working; it can no longer be revived.
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    const out = await deleteTaleAndAudio(deviceId, trackId);
    return res.status(out.status).send(out.body);
  } catch (err) {
    console.error('Error in talelightDeleteTrack:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/setPinned
// Auth required (primary). Body: { deviceId, trackId, pinned: bool }
// Unified pin: pinned tracks form the top zone on both device and web. Pinning
// floats the track to the top of that zone (playOrder = min - 1) and clears the
// hidden flag (pinned and hidden are mutually exclusive). The device picks the
// change up on its next poll; the web animates it in immediately.
const talelightSetPinned = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, trackId, pinned } = req.body || {};
  const decodedToken = await requirePrimaryOrAdmin(req, res, deviceId);
  if (!decodedToken) return;

  if (!trackId || typeof pinned !== 'boolean') {
    return res.status(400).send('Missing or invalid fields');
  }

  try {
    const snap = await admin.database().ref(`tale-light/${deviceId}/tracks`).once('value');
    if (!snap.exists()) return res.status(404).send('No tracks found');
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    if (!snap.child(trackId).exists()) return res.status(404).send('Track not found');

    const update = { pinned };
    if (pinned) {
      // Float to the top of the pinned zone, and un-hide (exclusivity)
      let minPlayOrder = Infinity;
      snap.forEach(child => {
        const val = child.val();
        if (val.playOrder < minPlayOrder) minPlayOrder = val.playOrder;
      });
      update.playOrder = minPlayOrder === Infinity ? 0 : minPlayOrder - 1;
      update.hidden = false;
    }
    const r = await guardedTrackUpdate(admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`), update);
    if (r !== 'ok') return res.status(guardStatus(r)[0]).send(guardStatus(r)[1]);
    return res.status(200).json({ ok: true, pinned });
  } catch (err) {
    console.error('Error in talelightSetPinned:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/setHidden
// Auth required (primary). Body: { deviceId, trackId, hidden: bool }
// Hidden tracks sink to the bottom zone on the web and are withheld from the
// device entirely (deviceState filters them, and the device deletes its local
// copy). Hiding floats the track to the bottom (playOrder = max + 1) and clears
// the pinned flag (mutually exclusive). Un-hiding re-admits it to the device,
// which re-downloads on the next poll.
const talelightSetHidden = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, trackId, hidden } = req.body || {};
  const decodedToken = await requirePrimaryOrAdmin(req, res, deviceId);
  if (!decodedToken) return;

  if (!trackId || typeof hidden !== 'boolean') {
    return res.status(400).send('Missing or invalid fields');
  }

  try {
    const snap = await admin.database().ref(`tale-light/${deviceId}/tracks`).once('value');
    if (!snap.exists()) return res.status(404).send('No tracks found');
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    if (!snap.child(trackId).exists()) return res.status(404).send('Track not found');

    const update = { hidden };
    if (hidden) {
      // Sink to the bottom of the list, and un-pin (exclusivity)
      let maxPlayOrder = -Infinity;
      snap.forEach(child => {
        const val = child.val();
        if ((val.playOrder || 0) > maxPlayOrder) maxPlayOrder = val.playOrder || 0;
      });
      update.playOrder = maxPlayOrder === -Infinity ? 0 : maxPlayOrder + 1;
      update.pinned = false;
    }
    const r = await guardedTrackUpdate(admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`), update);
    if (r !== 'ok') return res.status(guardStatus(r)[0]).send(guardStatus(r)[1]);
    return res.status(200).json({ ok: true, hidden });
  } catch (err) {
    console.error('Error in talelightSetHidden:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/myDevices
// Auth required. Returns the list of devices the user has sent messages to.
const talelightGetMyDevices = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');

  const decodedToken = await verifyAuth(req, res);
  if (!decodedToken) return;

  try {
    const snap = await admin.database().ref(`tale-light/users/${decodedToken.uid}/devices`).once('value');
    const devices = [];
    if (snap.exists()) {
      snap.forEach(child => {
        devices.push({ deviceId: child.key, ...child.val() });
      });
      // Attach the device name from each device's config node
      await Promise.all(devices.map(async d => {
        const nameSnap = await admin.database()
          .ref(`tale-light/${d.deviceId}/config/name`).once('value');
        d.name = nameSnap.val() || null;
      }));
      devices.sort((a, b) => (b.lastSentAt || 0) - (a.lastSentAt || 0));
    }
    return res.status(200).json({ devices });
  } catch (err) {
    console.error('Error in talelightGetMyDevices:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/allTracks?deviceId=XXXX
// Called by the web UI. Members of the light (any role) and admins only
// (P0c: 403 for any other signed-in account). Returns all
// tracks regardless of inQueue.
const talelightGetAllTracks = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');

  const { deviceId } = req.query;
  const who = await requireMemberOrAdmin(req, res, deviceId);
  if (!who) return;
  res.set('Cache-Control', 'no-store');

  try {
    const snap = await admin.database().ref(`tale-light/${deviceId}/tracks`).once('value');
    const tracks = [];
    if (snap.exists()) {
      snap.forEach(child => {
        const val = child.val();
        // Hide soft-deleted tracks from the regular web UI (a future admin
        // panel will be able to list and revive them). Hidden tracks DO show
        // on the web (sunk to the bottom with a shut-eye marker) — only the
        // device is denied them.
        // Ghosts (no metadata) are never shown as tales.
        if (hasTrackContent(val) && !val.deleted) tracks.push(clientTrack(child.key, val));   // no storage ref
      });
      sortTracksByZone(tracks);
    }
    return res.status(200).json({ deviceId, tracks });
  } catch (err) {
    console.error('Error in talelightGetAllTracks:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/renameTrack
// Auth required. Body: { deviceId, trackId, label }
const talelightRenameTrack = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');

  const { deviceId, trackId, label } = req.body || {};
  const decodedToken = await requirePrimaryOrAdmin(req, res, deviceId);
  if (!decodedToken) return;

  if (!trackId) {
    return res.status(400).send('Missing or invalid fields');
  }
  if (typeof label !== 'string' || label.trim().length === 0 || label.length > 80) {
    return res.status(400).send('Invalid label');
  }

  try {
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    const ref = admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`);
    const r = await guardedTrackUpdate(ref, { label: label.trim() });
    if (r !== 'ok') return res.status(guardStatus(r)[0]).send(guardStatus(r)[1]);
    // No Storage write: the downloaded file's name comes from the
    // signed audioUrl (response-content-disposition built from the CURRENT
    // label), so a rename needs nothing on the object and the runtime service
    // account keeps read-only access to the audio bucket (security.md §4a).
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightRenameTrack:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// ═══════════════════════════════════════════════════════════════════════════
//  Admin console — gate: comma-separated emails at tale-light/config/admins
// ═══════════════════════════════════════════════════════════════════════════
const TL_VERSION_REGEX = /^\d+\.\d+\.\d+$/;   // firmware x.y.z
// One hardware variant only: PCBV3 (hw_id.js). The firmware store keeps its
// per-hwId paths so OTA stays byte-for-byte what the fleet already uses:
//   tale-light/firmware/PCBV3/<key>        (RTDB metadata)
//   firmware/PCBV3/<key>.bin               (Storage binary)
//   tale-light/config/activeFirmware/PCBV3 (the one active key)
// The firmware publisher (firmware/scripts/publish-firmware.js) refuses any
// other hwId as well.
const FIRMWARE_DB_ROOT = `tale-light/firmware/${HW_ID}`;
const FIRMWARE_STORAGE_ROOT = `firmware/${HW_ID}`;

// Single pointer to the firmware key every device should run. One active
// version, so it cannot disagree with itself the way per-version targeting
// flags could; uploading never writes it (a new build is not auto-deployed).
const ACTIVE_FIRMWARE_REF = `tale-light/config/activeFirmware/${HW_ID}`;

// 400 + clear message for a non-PCBV3 hwId; returns false when it answered.
function requirePcbv3(value, res) {
  const r = resolveHwId(value);
  if (!r.ok) { res.status(r.status).send(r.error); return false; }
  return true;
}

async function checkIsAdmin(email) {
  if (!email) return false;
  const snap = await admin.database().ref('tale-light/config/admins').once('value');
  // Admins = the comma-separated list at tale-light/config/admins PLUS
  // TL_ADMIN_EMAILS from functions/.env (public repo: set it there).
  const list = `${snap.val() || ''},${TL.ADMIN_EMAILS.join(',')}`.toLowerCase();
  return list.split(',').map(s => s.trim()).filter(Boolean).includes(email.toLowerCase());
}

async function requireAdmin(req, res) {
  const decoded = await verifyAuth(req, res);
  if (!decoded) return null;
  if (!await checkIsAdmin(decoded.email)) {
    res.status(403).send('Not admin');
    return null;
  }
  return decoded;
}

function parseMultipart(req) {
  return new Promise((resolve, reject) => {
    const fields = {};
    let fileBuffer = Buffer.alloc(0);
    const bb = Busboy({ headers: req.headers });
    bb.on('field', (k, v) => { fields[k] = v; });
    bb.on('file', (_name, stream) => {
      const chunks = [];
      stream.on('data', d => chunks.push(d));
      stream.on('end', () => { fileBuffer = Buffer.concat(chunks); });
    });
    bb.on('finish', () => resolve({ fields, fileBuffer }));
    bb.on('error', reject);
    bb.end(req.rawBody);
  });
}

// GET /api/talelight/checkUpdate?deviceId=X&version=a.b.c&hwId=PCBV3
// No auth — called by the physical device during its poll. Records the
// device's running version, then answers with the ACTIVE firmware whenever the
// device is not already running it.
//
// The whole decision lives here: the device applies whatever this returns and
// runs no version logic of its own. "Active" means the version every device
// should run, so the comparison is inequality, not newer-than — activating an
// older build rolls the fleet back, which is the only remote cure for a bad
// release.
const talelightCheckUpdate = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  const { deviceId, version, hwId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid deviceId');
  if (!version || !TL_VERSION_REGEX.test(version))  return res.status(400).send('Invalid version');
  // PCBV3 only. Every firmware since 3.0.0 sends hwId=PCBV3; an absent hwId
  // is treated as PCBV3, anything else gets a 400 (hw_id.js).
  if (!requirePcbv3(hwId, res)) return;
  // logged and answered with X-TL-* headers, but NEVER refused:
  // the OTA check is how a light that can't sync gets fixed.
  await deviceAuth.deviceAuthGate(admin, req, res,
    { deviceId, endpoint: 'checkUpdate', enforceable: false, fw: deviceFw(req) });

  try {
    // FW 3.7.42: a DELETED light (signed by a tombstoned key) is still served
    // the firmware -- that is how a pre-3.7.42 unit gets the version that
    // knows how to reset itself -- but its device node is not re-created.
    if (res.get('X-TL-Auth') !== 'deleted') {
      await admin.database().ref(`tale-light/${deviceId}`).update({
        fwVersion: version, hwId: HW_ID, lastSeenAt: Date.now(),
      });
    }

    const activeKey = (await admin.database().ref(ACTIVE_FIRMWARE_REF).once('value')).val();
    if (!activeKey) return res.status(200).json({ updateAvailable: false });

    const fw = (await admin.database().ref(`${FIRMWARE_DB_ROOT}/${activeKey}`).once('value')).val();
    if (!fw || !fw.version || !fw.url) return res.status(200).json({ updateAvailable: false });
    if (fw.version === version)        return res.status(200).json({ updateAvailable: false });

    // only ever a URL in the public firmware bucket.
    const url = await publicFirmwareUrl(activeKey, fw);
    if (!url) {
      console.error(`checkUpdate: active firmware ${activeKey} has no binary in either bucket`);
      return res.status(200).json({ updateAvailable: false });
    }
    return res.status(200).json({ updateAvailable: true, version: fw.version, url });
  } catch (err) {
    console.error('Error in talelightCheckUpdate:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/activationState?deviceId=X  (FW 3.7.46)
// The unactivated light's poll: every ~5 s while its activation screen is on
// it asks "am I activated yet?" with a SIGNED request. Only the device-auth
// gate runs (the same X-TL-Auth / X-TL-Code / X-TL-Code-Left headers as
// deviceState: 'ok' once the owner typed the code, else 'activate' + the
// same live code). Never refused (enforceable=false): the answer is only the
// light's own auth state, never tales or settings. Writes nothing outside
// tale-light-auth/<id> (the gate's seen counters + the pending lastSeenAt).
const talelightActivationState = onRequest({ timeoutSeconds: 30, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'GET') return res.status(405).send('Method Not Allowed');
  const { deviceId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid or missing deviceId');
  await deviceAuth.deviceAuthGate(admin, req, res,
    { deviceId, endpoint: 'activationState', enforceable: false, fw: deviceFw(req) });
  res.set('Cache-Control', 'no-store');
  return res.status(200).json({ auth: res.get('X-TL-Auth') || null });
});

// POST /touchCollect
// Body (JSON): { deviceId, hwId, fwVersion, wakeCause, pollMs, sampleCount,
//   samples: [{t, raw}, ...] }
//
// One-off diagnostic endpoint for the field report of CONSTANT touch false
// positives on real PCB3 units -- pairs with the TOUCH_COLLECT_MODE
// firmware build (see firmware/include/constants.h). That build collects
// 3s of raw touchRead() at 10Hz on every timer wake (touch wake itself is
// disabled in that build) and does nothing else with the reading -- no
// lamp cycling, no OLED, no OTA check -- specifically so this data isn't
// contaminated by any of the normal app's own touch-driven behavior.
//
// Mirrors exmachina-talkieclockie's tcTouchDiag pattern (device-facing, no
// user session) but, since then, only from a request signed by the
// light's bound key (401 otherwise); with a much simpler
// payload: raw samples only, plain JSON (not the packed binary wire
// format TalkieClockie's endpoint uses) -- this collection has no
// fast/slow/flags filter state to log at all, since TOUCH_COLLECT_MODE
// firmware runs no filter, just the raw touchRead() calls themselves.
// Stores each run under a per-device timestamped key rather than
// overwriting, so consecutive wakes each land as their own separate
// trace to compare (temperature drift, EMI, time-of-day) instead of the
// last one silently clobbering the rest. Not wired into any admin UI --
// pulled directly via `firebase database:get` for this diagnostic.
const talelightTouchCollect = onRequest({ invoker: 'public', timeoutSeconds: 30 }, async (req, res) => {
  try {
    if (req.method !== 'POST') return res.status(405).send('Method not allowed');
    const { deviceId, hwId, fwVersion, wakeCause, pollMs, sampleCount, samples } = req.body || {};
    if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid deviceId');
    // (P0c): only from a request signed by the light's bound key
    // (the TOUCH_COLLECT_MODE build signs every request like the normal app).
    if (!await deviceAuth.deviceAuthGate(admin, req, res,
      { deviceId, endpoint: 'touchCollect', enforceable: true, fw: deviceFw(req) })) return;
    if (res.get('X-TL-Auth') !== 'ok') {
      if (res.tlGateError) { res.set('Retry-After', '60'); return res.status(503).send('Try again later'); }
      return res.status(401).json({ error: 'signature-required', auth: res.get('X-TL-Auth') || 'unsigned' });
    }
    if (!requirePcbv3(hwId, res)) return;
    if (!Array.isArray(samples) || samples.length === 0 || samples.length > 1000) {
      return res.status(400).send('Invalid samples');
    }
    const cleanSamples = samples.map((s) => ({
      t: Number(s && s.t) || 0,
      raw: Number(s && s.raw) || 0,
    }));
    // FW 3.7.8+: optional touch-detector numbers (baseline, thresholds,
    // pre-sleep measurement, wake counters). Numeric fields only.
    const TOUCH_STAT_KEYS = ['raw', 'baseline', 'pressThr', 'releaseThr', 'firstRaw',
      'hwSnapRaw', 'hwSnapThr', 'hwSnapActive', 'sleepBase', 'sleepThr', 'awakeBase',
      'marginPct', 'lastArmed', 'falseWakes', 'confirmedWakes', 'falseWakeRun', 'wakeConfirmMs'];
    const ts = (req.body && req.body.touchStats) || null;
    const touchStats = ts && typeof ts === 'object'
      ? Object.fromEntries(TOUCH_STAT_KEYS.filter((k) => Number.isFinite(Number(ts[k])))
                                         .map((k) => [k, Number(ts[k])]))
      : null;

    const key = admin.database().ref().push().key;
    await admin.database().ref(`tale-light-touch-collect/${deviceId}/${key}`).set({
      receivedAt: Date.now(),
      hwId: HW_ID,
      fwVersion: fwVersion || null,
      wakeCause: wakeCause !== undefined ? Number(wakeCause) : null,
      pollMs: pollMs !== undefined ? Number(pollMs) : null,
      sampleCount: Number(sampleCount) || cleanSamples.length,
      samples: cleanSamples,
      touchStats,
    });
    return res.status(200).json({ ok: true, key });
  } catch (err) {
    console.error('talelightTouchCollect error:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/adminCheck
const talelightAdminCheck = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  const decoded = await verifyAuth(req, res);
  if (!decoded) return;
  try {
    return res.status(200).json({ isAdmin: await checkIsAdmin(decoded.email) });
  } catch (err) {
    console.error('Error in talelightAdminCheck:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/adminDevices — every device with config, owner, counts
const talelightAdminDevices = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (!await requireAdmin(req, res)) return;
  try {
    const rootSnap = await admin.database().ref('tale-light').once('value');
    const devices = [];
    rootSnap.forEach(child => {
      const deviceId = child.key;
      if (!DEVICE_ID_REGEX.test(deviceId)) return;   // skip users/, config/, …

      const cfg     = child.child('config').val() || {};
      const members = child.child('members').val() || {};
      let owner = null, memberCount = 0;
      for (const [uid, m] of Object.entries(members)) {
        memberCount++;
        if (m.role === 'primary') owner = { uid, name: m.name || '' };
      }

      let trackCount = 0, deletedCount = 0, ghostCount = 0, lastSentAt = 0;
      child.child('tracks').forEach(t => {
        const v = t.val();
        if (!hasTrackContent(v)) ghostCount++;   // not a tale
        else if (v.deleted) deletedCount++;
        else trackCount++;
        if ((v.sentAt || 0) > lastSentAt) lastSentAt = v.sentAt;
      });

      devices.push({
        deviceId,
        name: cfg.name || null,
        brightnessPct: cfg.brightnessPct,
        volumePct: cfg.volumePct,
        oledTimeoutSec: cfg.oledTimeoutSec,
        sleepTimeoutSec: cfg.sleepTimeoutSec,
        touchPressDropPct: storedTouchPressDropPct(cfg),
        ...storedTouchInput(cfg),   // FW 3.7.34: touchInput, digitalActiveLevel, digitalDebounceMs (3.7.39: fixed low / 30)
        touchInputStored: touchInputIsStored(cfg),   // 3.7.39: false = the default (digital) applies
        screenRotation: storedScreenRotation(cfg),   // FW 3.7.40: 0 | 180
        screenRotationBy: cfg.screenRotationBy || null,   // 'admin' | 'device' (changed on the light) | null = default
        ampGainDb: boardRevDerived(storedBoardRev(cfg)).ampGainDb,   // FW 3.7.55: 20 | 13 (3.7.63: from boardRev)
        ampGainStored: ampGainIsStored(cfg),   // false = the default (20 dB) applies
        chargeSense: boardRevDerived(storedBoardRev(cfg)).chargeSense,   // FW 3.7.62 (3.7.63: from boardRev)
        chargeSenseStored: chargeSenseIsStored(cfg),
        boardRev: storedBoardRev(cfg),   // FW 3.7.63: 'le43' (default) | 'v44' | 'v45'
        boardRevStored: boardRevIsStored(cfg),   // false = derived (default le43)
        ...(boardRevDerived(storedBoardRev(cfg)).forcesDigitalTouch ? { touchInput: 'digital' } : {}),
        charge: child.child('charge').val() || null,   // FW 3.7.62: { state, vbatMv, at } last reported by the light
        fwVersion: child.child('fwVersion').val() || null,
        lastSeenAt: child.child('lastSeenAt').val() || 0,
        owner, memberCount, trackCount, deletedCount, ghostCount, lastSentAt,
      });
    });
    devices.sort((a, b) => (b.lastSentAt || 0) - (a.lastSentAt || 0));
    return res.status(200).json({ devices });
  } catch (err) {
    console.error('Error in talelightAdminDevices:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/adminTracks?deviceId=X — all tracks INCLUDING deleted
const talelightAdminTracks = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (!await requireAdmin(req, res)) return;
  const { deviceId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }
  try {
    const snap = await admin.database().ref(`tale-light/${deviceId}/tracks`).once('value');
    const tracks = [];
    snap.forEach(child => {   // braced: truthy return cancels forEach
      const v = child.val();
      // ghost = node without metadata: the console offers only Purge
      tracks.push(clientTrack(child.key, v, { ghost: !hasTrackContent(v) }));   // no storage ref
    });
    tracks.sort((a, b) => (a.playOrder || 0) - (b.playOrder || 0) || (a.sentAt || 0) - (b.sentAt || 0));
    return res.status(200).json({ deviceId, tracks });
  } catch (err) {
    console.error('Error in talelightAdminTracks:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminSetTrackDeleted — soft delete / un-delete
// Body: { deviceId, trackId, deleted }
const talelightAdminSetTrackDeleted = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, trackId, deleted } = req.body || {};
  if (!deviceId || !trackId || !DEVICE_ID_REGEX.test(deviceId) || typeof deleted !== 'boolean') {
    return res.status(400).send('Missing or invalid fields');
  }
  try {
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    // Delete erases the audio too (same as the owner's Delete);
    // Undelete only works for a tale whose MP3 still exists.
    if (deleted) {
      const out = await deleteTaleAndAudio(deviceId, trackId);
      return res.status(out.status).send(out.body);
    }
    const ref = admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`);
    const cur = (await ref.once('value')).val();
    if (cur && cur.audioErasedAt) return res.status(409).send('The audio of this tale was erased -- it cannot be restored');
    const r = await guardedTrackUpdate(ref, { deleted: null, deletedAt: null });
    if (r !== 'ok') return res.status(guardStatus(r)[0]).send(guardStatus(r)[1]);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminSetTrackDeleted:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminSetPlayed — Body: { deviceId, trackId, played:bool }
// Advisory: the device is the source of truth for played state and re-asserts
// it on its next sync, so this is mainly for correcting the web display.
const talelightAdminSetPlayed = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, trackId, played } = req.body || {};
  if (!deviceId || !trackId || !DEVICE_ID_REGEX.test(deviceId) || typeof played !== 'boolean') {
    return res.status(400).send('Missing or invalid fields');
  }
  try {
    if (!validTrackId(trackId)) return res.status(400).send('Missing or invalid fields');
    const ref = admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`);
    const r = await guardedTrackUpdate(ref, { wasPlayed: played, wasPlayedAt: Date.now() });
    if (r !== 'ok') return res.status(guardStatus(r)[0]).send(guardStatus(r)[1]);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminSetPlayed:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminPurgeTrack — Body: { deviceId, trackId }
// HARD delete of a GHOST only: a track node without metadata (no fileUrl),
// see track_guard.js. A real tale (soft-deleted or not) is refused with 409 so
// it can always be undeleted. Also removes <deviceId>/<trackId>.mp3 if an
// orphaned object is left. Logs what it removed.
const talelightAdminPurgeTrack = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, trackId } = req.body || {};
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId) || !validTrackId(trackId)) {
    return res.status(400).send('Missing or invalid fields');
  }
  try {
    const ref = admin.database().ref(`tale-light/${deviceId}/tracks/${trackId}`);
    let removed = null, refused = false;
    // Transaction: delete only if the node is (still) metadata-less.
    await ref.transaction((cur) => {
      if (cur === null || cur === undefined) return null;
      if (hasTrackContent(cur)) { refused = true; return undefined; }
      refused = false; removed = cur;
      return null;
    }, undefined, false);
    if (refused) return res.status(409).send('Track has metadata -- not a ghost; use Delete/Undelete');
    let objectDeleted = false;
    try {
      const f = getBucket().file(`${deviceId}/${trackId}.mp3`);
      const [exists] = await f.exists();
      if (exists) { await f.delete(); objectDeleted = true; }
    } catch (e) {
      console.warn('adminPurgeTrack: object delete failed:', e.message);
    }
    console.log(`adminPurgeTrack ${deviceId}/${trackId}: node=${JSON.stringify(removed)} object=${objectDeleted}`);
    if (!removed && !objectDeleted) return res.status(404).send('Track not found');
    return res.status(200).json({ ok: true, removed, objectDeleted });
  } catch (err) {
    console.error('Error in talelightAdminPurgeTrack:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/adminMembers?deviceId=X → { members: [{uid,name,role,addedAt}] }
const talelightAdminMembers = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (!await requireAdmin(req, res)) return;
  const { deviceId } = req.query;
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }
  try {
    const snap = await admin.database().ref(`tale-light/${deviceId}/members`).once('value');
    const members = [];
    snap.forEach(child => { members.push({ uid: child.key, ...child.val() }); });  // braced: truthy return cancels forEach
    members.sort((a, b) => (a.role === 'primary' ? -1 : 0) - (b.role === 'primary' ? -1 : 0));
    return res.status(200).json({ deviceId, members });
  } catch (err) {
    console.error('Error in talelightAdminMembers:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminRemoveMember — Body: { deviceId, uid, successorUid? }
// Removes any member. Removing the primary reassigns ownership exactly like
// forgetDevice: sole secondary is auto-promoted; several need successorUid
// (else 409 with the list); none leaves the device unclaimed.
const talelightAdminRemoveMember = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, uid, successorUid } = req.body || {};
  if (!deviceId || !uid || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Missing or invalid fields');
  }
  try {
    const role = await getMemberRole(deviceId, uid);
    if (!role) return res.status(404).send('Not a member of this device');

    const updates = {};
    updates[`tale-light/${deviceId}/members/${uid}`] = null;
    updates[`tale-light/users/${uid}/devices/${deviceId}`] = null;

    if (role === 'primary') {
      const memSnap = await admin.database().ref(`tale-light/${deviceId}/members`).once('value');
      const secondaries = [];
      memSnap.forEach(child => {
        if (child.key !== uid) secondaries.push({ uid: child.key, ...child.val() });
      });
      if (secondaries.length === 0) {
        updates[`tale-light/device-owners/${deviceId}`] = null;   // unclaimed
      } else {
        let successor = null;
        if (secondaries.length === 1) successor = secondaries[0].uid;
        else if (successorUid && secondaries.some(s => s.uid === successorUid)) successor = successorUid;
        else return res.status(409).json({ needSuccessor: true, secondaries });
        updates[`tale-light/device-owners/${deviceId}`] = successor;
        updates[`tale-light/${deviceId}/members/${successor}/role`] = 'primary';
        updates[`tale-light/users/${successor}/devices/${deviceId}/role`] = 'primary';
      }
    }
    await admin.database().ref().update(updates);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminRemoveMember:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminSetPrimary — Body: { deviceId, uid }
// Transfers the primary role to an existing member, demoting the old primary.
const talelightAdminSetPrimary = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, uid } = req.body || {};
  if (!deviceId || !uid || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Missing or invalid fields');
  }
  try {
    if (!(await getMemberRole(deviceId, uid))) return res.status(404).send('Not a member of this device');
    const ownerSnap = await admin.database().ref(`tale-light/device-owners/${deviceId}`).once('value');
    const oldPrimary = ownerSnap.val();
    if (oldPrimary === uid) return res.status(200).json({ ok: true });   // already primary

    const updates = {};
    if (oldPrimary) {
      updates[`tale-light/${deviceId}/members/${oldPrimary}/role`] = 'secondary';
      updates[`tale-light/users/${oldPrimary}/devices/${deviceId}/role`] = 'secondary';
    }
    updates[`tale-light/${deviceId}/members/${uid}/role`] = 'primary';
    updates[`tale-light/users/${uid}/devices/${deviceId}/role`] = 'primary';
    updates[`tale-light/device-owners/${deviceId}`] = uid;
    await admin.database().ref().update(updates);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminSetPrimary:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminReorder — Body: { deviceId, order: [trackId,...] }
const talelightAdminReorder = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { deviceId, order } = req.body || {};
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }
  try {
    const err = await applyReorder(deviceId, order);
    if (err) return res.status(400).send(err);
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminReorder:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminDeleteDevice — HARD delete: RTDB node, ownership,
// every member's user index, and all Storage audio under the device prefix.
// FW 3.7.42: also the device-auth record (tale-light-auth/<id>),
// and a tombstone tale-light-deleted/<id> listing the light's keys, written in
// the SAME atomic update. The light itself (a request signed by one of those
// keys) then gets 410 {error:'device_deleted'} from deviceState/syncPlayed,
// wipes its tales/settings/key and comes back with a new key as a NEW device
// (activation code). kidCount 0 = the light never signed a request, so it
// can't be told (it just finds no tales on its next sync).
const talelightAdminDeleteDevice = onRequest({ timeoutSeconds: 120, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  const decoded = await requireAdmin(req, res);
  if (!decoded) return;
  const { deviceId } = req.body || {};
  if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) {
    return res.status(400).send('Invalid or missing deviceId');
  }
  try {
    const db = admin.database();
    const [memSnap, authSnap, tombSnap, nameSnap] = await Promise.all([
      db.ref(`tale-light/${deviceId}/members`).once('value'),
      db.ref(`${deviceAuth.AUTH_ROOT}/${deviceId}`).once('value'),
      db.ref(`${deviceAuth.DELETED_ROOT}/${deviceId}`).once('value'),
      db.ref(`tale-light/${deviceId}/config/name`).once('value'),
    ]);
    const updates = {};
    updates[`tale-light/${deviceId}`] = null;
    updates[`tale-light/device-owners/${deviceId}`] = null;
    memSnap.forEach(m => { updates[`tale-light/users/${m.key}/devices/${deviceId}`] = null; });
    updates[`${deviceAuth.AUTH_ROOT}/${deviceId}`] = null;
    const tomb = deviceAuth.tombstoneUpdates(deviceId, authSnap.val(), tombSnap.val(),
      { by: decoded.email || decoded.uid, name: nameSnap.val(), now: Date.now() });
    Object.assign(updates, tomb.updates);
    await db.ref().update(updates);
    console.log(JSON.stringify({ tlAdminDelete: deviceId, by: decoded.email || decoded.uid, kids: tomb.kidCount }));

    const [files] = await getBucket().getFiles({ prefix: `${deviceId}/` });
    // every audio object of the light; a failed delete is logged
    // (firmware/scripts/private-audio-backfill.js finds leftovers) instead of swallowed.
    const results = await Promise.all(files.map(f => f.delete().then(() => true, (e) => {
      console.error(`adminDeleteDevice ${deviceId}: delete ${f.name} failed:`, e.message); return e.code === 404;
    })));
    const audioDeleted = results.filter(Boolean).length;
    console.log(JSON.stringify({ tlAdminDeleteAudio: deviceId, objects: files.length, deleted: audioDeleted }));
    return res.status(200).json({ ok: true, tombstone: { kidCount: tomb.kidCount }, audio: { objects: files.length, deleted: audioDeleted } });
  } catch (err) {
    console.error('Error in talelightAdminDeleteDevice:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// firmware binaries live in their OWN public-read bucket
// (FW_BUCKET = <project-id>-talelight-fw, allUsers legacyObjectReader: get
// by exact URL, no listing), same object naming (firmware/PCBV3/<key>.bin) as
// the build-time publisher (firmware/scripts/publish-firmware.js), so the
// admin console can list/activate/delete what either pipeline shipped. The
// audio bucket is private, so firmware must never be served from it.
// PCBV3 only: the hwId field is optional on every admin firmware endpoint
// (absent = PCBV3) and any other value gets a 400.
function getFwBucket() {
  return admin.storage().bucket(FW_BUCKET);
}

// The URL checkUpdate may hand a light: always FW_BUCKET. A record that still
// points at the (private) audio bucket -- e.g. published by an older copy of
// the publisher -- is healed on the spot: the object is copied over (a ~2 MB
// server-side copy, once) and the record's url rewritten. null if neither
// bucket has the binary.
async function publicFirmwareUrl(key, fw) {
  const ref = firmwareRefFromUrl(fw.url);
  if (ref && ref.bucket === FW_BUCKET) return fw.url;
  const objectPath = (ref && ref.path) || `${FIRMWARE_STORAGE_ROOT}/${key}.bin`;
  const dst = getFwBucket().file(objectPath);
  const [exists] = await dst.exists();
  if (!exists) {
    const src = getBucket().file(objectPath);
    const [srcExists] = await src.exists();
    if (!srcExists) return null;
    await src.copy(dst);
    console.log(JSON.stringify({ tlFirmwareHealed: key, object: objectPath }));
  }
  const url = firmwarePublicUrl(objectPath);
  await admin.database().ref(`${FIRMWARE_DB_ROOT}/${key}/url`).set(url);
  return url;
}

// POST /api/talelight/adminUploadFirmware — multipart: version (x.y.z) + .bin
const talelightAdminUploadFirmware = onRequest({ timeoutSeconds: 540, memory: '1GiB', invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  try {
    const { fields, fileBuffer } = await parseMultipart(req);
    const version = fields.version;
    if (!TL_VERSION_REGEX.test(version || '')) return res.status(400).send('Bad version (x.y.z)');
    if (!requirePcbv3(fields.hwId, res)) return;
    if (!fileBuffer || !fileBuffer.length)     return res.status(400).send('No firmware file');

    const key = version.replace(/\./g, '_');
    const destPath = `${FIRMWARE_STORAGE_ROOT}/${key}.bin`;
    const file = getFwBucket().file(destPath);
    await file.save(fileBuffer, { contentType: 'application/octet-stream', resumable: false });
    const url = firmwarePublicUrl(destPath);
    const sha256 = crypto.createHash('sha256').update(fileBuffer).digest('hex');

    // Deliberately does NOT touch ACTIVE_FIRMWARE_REF: uploading stages a
    // build, activating deploys it. Re-uploading the active version's key
    // replaces its binary in place and stays active.
    await admin.database().ref(`${FIRMWARE_DB_ROOT}/${key}`).set({
      version, hwId: HW_ID, url, sizeBytes: fileBuffer.length, sha256, uploadedAt: Date.now(),
    });
    return res.status(200).json({ ok: true, version, hwId: HW_ID, url });
  } catch (err) {
    console.error('Error in talelightAdminUploadFirmware:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET /api/talelight/adminFirmwareVersions
// -> { hwId: 'PCBV3', versions: [{ key, version, url, sizeBytes, uploadedAt }...] (newest first), activeKey }
const talelightAdminFirmwareVersions = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (!await requireAdmin(req, res)) return;
  try {
    const [firmwareSnap, activeSnap] = await Promise.all([
      admin.database().ref(FIRMWARE_DB_ROOT).once('value'),
      admin.database().ref(ACTIVE_FIRMWARE_REF).once('value'),
    ]);
    const node = firmwareSnap.val() || {};
    const versions = Object.keys(node).map(key => ({ key, ...node[key] }));
    versions.sort((a, b) => {
      const A = a.version.split('.').map(Number), B = b.version.split('.').map(Number);
      for (let i = 0; i < 3; i++) { if ((B[i] || 0) !== (A[i] || 0)) return (B[i] || 0) - (A[i] || 0); }
      return 0;
    });
    return res.status(200).json({ hwId: HW_ID, versions, activeKey: activeSnap.val() || null });
  } catch (err) {
    console.error('Error in talelightAdminFirmwareVersions:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminSetActiveFirmware — Body: { key }
// Makes an uploaded version the one every light runs. The version may be
// older than what devices currently report: that is a rollback, and it is
// intentional (see talelightCheckUpdate).
const talelightAdminSetActiveFirmware = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { hwId, key } = req.body || {};
  if (!requirePcbv3(hwId, res)) return;
  if (!key || /[.#$/\[\]]/.test(key))      return res.status(400).send('Missing key');
  try {
    // Activating a key with no binary behind it would silently stop every
    // device's OTA, so refuse rather than write a dangling pointer
    const fw = (await admin.database().ref(`${FIRMWARE_DB_ROOT}/${key}`).once('value')).val();
    if (!fw || !fw.url) return res.status(404).send('No such firmware');

    await admin.database().ref(ACTIVE_FIRMWARE_REF).set(key);
    return res.status(200).json({ ok: true, hwId: HW_ID, activeKey: key, version: fw.version });
  } catch (err) {
    console.error('Error in talelightAdminSetActiveFirmware:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// POST /api/talelight/adminDeleteFirmware — Body: { key }
const talelightAdminDeleteFirmware = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  if (!await requireAdmin(req, res)) return;
  const { hwId, key } = req.body || {};
  if (!requirePcbv3(hwId, res)) return;
  if (!key || /[.#$/\[\]]/.test(key))      return res.status(400).send('Missing key');
  try {
    // both buckets (a pre-split copy may still sit in the audio bucket)
    for (const b of [getFwBucket(), getBucket()]) {
      try { await b.file(`${FIRMWARE_STORAGE_ROOT}/${key}.bin`).delete(); }
      catch (e) { if (e.code !== 404) throw e; }
    }
    await admin.database().ref(`${FIRMWARE_DB_ROOT}/${key}`).remove();
    // Deleting the active version must clear the pointer, not leave it aimed
    // at a gone key — checkUpdate would keep answering for a missing binary
    const activeRef = admin.database().ref(ACTIVE_FIRMWARE_REF);
    if ((await activeRef.once('value')).val() === key) await activeRef.remove();
    return res.status(200).json({ ok: true });
  } catch (err) {
    console.error('Error in talelightAdminDeleteFirmware:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// ═══════════════════════════════════════════════════════════════════════════
//  Device authentication, Option A -- see device_auth.js
// ═══════════════════════════════════════════════════════════════════════════

// GET  /api/talelight/deviceAuth?deviceId=X  -> activation status
// POST /api/talelight/deviceAuth {deviceId, code} -> bind the key whose code
//      the light shows on its screen. Primary owner or admin only: a
//      secondary member, a stranger or a wrong code changes nothing.
const talelightDeviceAuth = onRequest({ timeoutSeconds: 60, invoker: 'public' }, async (req, res) => {
  const deviceId = req.method === 'GET' ? req.query.deviceId : (req.body || {}).deviceId;
  if (req.method !== 'GET' && req.method !== 'POST') return res.status(405).send('Method Not Allowed');
  const decoded = await requirePrimaryOrAdmin(req, res, deviceId);
  if (!decoded) return;
  try {
    if (req.method === 'GET') {
      const rec = (await admin.database().ref(`${deviceAuth.AUTH_ROOT}/${deviceId}`).once('value')).val();
      const s = deviceAuth.summarize(deviceId, rec);
      return res.status(200).json({
        state: s.state, requireActivation: s.requireActivation, key: s.key, pending: s.pending,
        lastValidAt: (s.seen.valid && s.seen.valid.at) || null,
        // true once the light has ever sent a signed request (FW >= 3.7.21):
        // only then can it show a code, so only then does the web app ask for one.
        keySeen: !!(s.seen.unbound || s.seen.valid || s.key),
        lastFw: ['valid', 'unbound', 'unsigned', 'invalid']
          .map((k) => s.seen[k]).filter(Boolean).sort((a, b) => (b.at || 0) - (a.at || 0))
          .map((x) => x.fw).find(Boolean) || null,
      });
    }
    const out = await deviceAuth.activate(admin, {
      deviceId, code: (req.body || {}).code, uid: decoded.uid, name: decoded.name || decoded.email || null,
    });
    return res.status(out.status).json(out.body);
  } catch (err) {
    console.error('Error in talelightDeviceAuth:', err);
    return res.status(500).send('Internal Server Error');
  }
});

// GET  /api/talelight/adminDeviceAuth -> { config, devices: [...] }
// POST /api/talelight/adminDeviceAuth {action:'setConfig', mode?, defaultNew?}
//                                  or {deviceId, action: enforce|logonly|revoke|
//                                      requireActivation|noRequireActivation|clearPending}
const talelightAdminDeviceAuth = onRequest({ timeoutSeconds: 120, invoker: 'public' }, async (req, res) => {
  const decoded = await requireAdmin(req, res);
  if (!decoded) return;
  try {
    if (req.method === 'GET') {
      const db = admin.database();
      const [config, authSnap] = await Promise.all([
        deviceAuth.readConfig(db), db.ref(deviceAuth.AUTH_ROOT).once('value')]);
      const devices = [];
      authSnap.forEach((child) => { devices.push(deviceAuth.summarize(child.key, child.val())); });
      return res.status(200).json({ config, devices });
    }
    if (req.method !== 'POST') return res.status(405).send('Method Not Allowed');
    const { action, deviceId, mode, defaultNew } = req.body || {};
    let out;
    if (action === 'setConfig') {
      out = await deviceAuth.setConfig(admin, { mode, defaultNew }, DEVICE_ID_REGEX);
    } else {
      if (!deviceId || !DEVICE_ID_REGEX.test(deviceId)) return res.status(400).send('Invalid or missing deviceId');
      out = await deviceAuth.adminAction(admin, { deviceId, action, uid: decoded.uid, email: decoded.email });
    }
    console.log(JSON.stringify({ tlAuthAdmin: action, deviceId: deviceId || null, by: decoded.email, status: out.status }));
    return res.status(out.status).json(out.body);
  } catch (err) {
    console.error('Error in talelightAdminDeviceAuth:', err);
    return res.status(500).send('Internal Server Error');
  }
});

module.exports = {
  talelightDeviceAuth,
  talelightAdminDeviceAuth,
  talelightUpload,
  talelightGetDeviceState,
  talelightTrackUrl,
  talelightAudioUrl,
  talelightDeleteTrack,
  talelightSetPinned,
  talelightSetHidden,
  talelightRenameTrack,
  talelightGetAllTracks,
  talelightGetMyDevices,
  talelightRegisterDevice,
  talelightCreateInvite,
  talelightRevokeInvites,
  talelightRemoveMember,
  talelightGetDeviceConfig,
  talelightSetDeviceConfig,
  talelightForgetDevice,
  talelightSyncPlayed,
  talelightReorderTracks,
  talelightCheckUpdate,
  talelightActivationState,
  talelightTouchCollect,
  talelightAdminCheck,
  talelightAdminDevices,
  talelightAdminTracks,
  talelightAdminSetTrackDeleted,
  talelightAdminSetPlayed,
  talelightAdminMembers,
  talelightAdminRemoveMember,
  talelightAdminSetPrimary,
  talelightAdminReorder,
  talelightAdminDeleteDevice,
  talelightAdminPurgeTrack,
  talelightAdminUploadFirmware,
  talelightAdminFirmwareVersions,
  talelightAdminSetActiveFirmware,
  talelightAdminDeleteFirmware,
};
