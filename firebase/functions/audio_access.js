'use strict';
// Private audio + public firmware (t_f8420342).
//
// gs://<project-id>-talelight-audio      AUDIO, private: no allUsers grant. Objects
//                                     <deviceId>/<trackId>.mp3. Reachable only
//                                     through short-lived V4 signed GET URLs
//                                     minted by the functions below.
// gs://<project-id>-talelight-fw   FIRMWARE, public read (allUsers
//                                     legacyObjectReader = get, no listing).
//                                     Objects firmware/PCBV3/<x_y_z>.bin.
//
// Who gets an audio URL:
//  - the light itself: deviceState / trackUrl, ONLY for a request validly
//    signed by the light's bound Ed25519 key (X-TL-Auth ok), and only for its
//    own tracks (the object path is always <deviceId>/...).
//  - a member of the light (any role) or an admin: audioUrl (Firebase Auth).
// Every URL is a fresh V4 signature with a short life (constants below).
//
// Stored track.fileUrl is an INTERNAL reference (gs://<bucket>/<path>), never
// sent to a client. track_guard.js still treats a non-empty fileUrl as "this
// node is a real tale" (ghost detection), so the field stays.

const { AUDIO_BUCKET, FW_BUCKET } = require('./tl_config');   // functions/.env TL_AUDIO_BUCKET / TL_FW_BUCKET

// The light downloads right after its sync; a 44 MB tale on a slow network
// takes minutes, and a light with several new tales downloads them one by
// one. 60 min covers that; FW 3.7.53+ also fetches a fresh URL (trackUrl) on
// a 403 and resumes with a Range request, older firmware retries the tale at
// its next sync with the next deviceState's fresh URL.
const DEVICE_URL_TTL_MS = 60 * 60 * 1000;
// The web app asks right before it plays / downloads; the player asks again
// if the URL expired while paused.
const WEB_URL_TTL_MS = 15 * 60 * 1000;

const AUDIO_CACHE_CONTROL = 'private, max-age=0, no-store';

function encPath(p) {
  return String(p).split('/').map(encodeURIComponent).join('/');
}

function internalFileUrl(objectPath) {
  return `gs://${AUDIO_BUCKET}/${objectPath}`;
}

// Object path of a stored track reference: gs://<audio bucket>/<p> (current)
// or https://storage.googleapis.com/<audio bucket>/<p> (pre-t_f8420342).
// null for anything else.
function objectPathFromRef(ref) {
  if (typeof ref !== 'string' || !ref) return null;
  const gs = `gs://${AUDIO_BUCKET}/`;
  if (ref.startsWith(gs)) return ref.slice(gs.length);
  const pub = `https://storage.googleapis.com/${AUDIO_BUCKET}/`;
  if (ref.startsWith(pub)) {
    try { return ref.slice(pub.length).split('?')[0].split('/').map(decodeURIComponent).join('/'); }
    catch (e) { return null; }
  }
  return null;
}

// The object a track's audio lives in. Never outside the device's own
// prefix: a stored reference to another device's object is ignored and the
// canonical <deviceId>/<trackId>.mp3 is used instead.
function trackObjectPath(deviceId, trackId, val) {
  const p = objectPathFromRef(val && val.fileUrl);
  if (p && p.startsWith(`${deviceId}/`) && !p.includes('..')) return p;
  return `${deviceId}/${trackId}.mp3`;
}

// A track as sent to a web/admin client: no storage reference at all.
function clientTrack(trackId, val, extra) {
  const out = { trackId, ...val, ...(extra || {}) };
  out.hasAudio = typeof val.fileUrl === 'string' && val.fileUrl.length > 0 && !val.audioErasedAt;
  delete out.fileUrl;
  return out;
}

// A track as sent to the light: only the fields the firmware reads
// (catalog_json.cpp gTrkFilter) plus the signed URL.
function deviceTrack(trackId, val, url) {
  const t = { trackId, label: val.label, fileUrl: url, sentAt: val.sentAt || 0 };
  if (val.playOrder !== undefined) t.playOrder = val.playOrder;
  if (val.durationSeconds !== undefined) t.durationSeconds = val.durationSeconds;
  if (val.pinned) t.pinned = true;
  return t;
}

// V4 signed GET URL. bucket = a @google-cloud/storage Bucket. On Cloud
// Functions (no key file) the library signs through the IAM signBlob API as
// the runtime service account, which needs roles/iam.serviceAccountTokenCreator
// on itself.
async function signedAudioUrl(bucket, objectPath, { ttlMs, disposition, now } = {}) {
  const t = now || Date.now();
  const expires = t + (ttlMs || DEVICE_URL_TTL_MS);
  const opts = { version: 'v4', action: 'read', expires };
  if (disposition) opts.responseDisposition = disposition;
  const [url] = await bucket.file(objectPath).getSignedUrl(opts);
  return { url, expiresAt: expires };
}

function firmwarePublicUrl(objectPath) {
  return `https://storage.googleapis.com/${FW_BUCKET}/${encPath(objectPath)}`;
}

// Object path of a firmware URL in EITHER bucket ({bucket, path}), else null.
function firmwareRefFromUrl(url) {
  if (typeof url !== 'string') return null;
  for (const b of [FW_BUCKET, AUDIO_BUCKET]) {
    const pre = `https://storage.googleapis.com/${b}/`;
    if (url.startsWith(pre)) {
      try { return { bucket: b, path: url.slice(pre.length).split('?')[0].split('/').map(decodeURIComponent).join('/') }; }
      catch (e) { return null; }
    }
  }
  return null;
}

module.exports = {
  AUDIO_BUCKET, FW_BUCKET, DEVICE_URL_TTL_MS, WEB_URL_TTL_MS, AUDIO_CACHE_CONTROL,
  internalFileUrl, objectPathFromRef, trackObjectPath, clientTrack, deviceTrack,
  signedAudioUrl, firmwarePublicUrl, firmwareRefFromUrl,
};
