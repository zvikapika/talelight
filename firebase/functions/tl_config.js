'use strict';
// Project-specific names for the TaleLight backend, in ONE place.
//
// Firebase loads functions/.env (and .env.<project-id>) into process.env at
// deploy time and in the emulator; copy .env.example to .env and edit it.
// Anything left unset falls back to a name derived from the project id,
// which is what tools/setup_firebase.sh creates.

function projectId() {
  if (process.env.GCLOUD_PROJECT) return process.env.GCLOUD_PROJECT;
  try {
    const c = JSON.parse(process.env.FIREBASE_CONFIG || '{}');
    if (c.projectId) return c.projectId;
  } catch (e) { /* not JSON */ }
  return 'demo-project';   // unit tests (node --test) only
}

function firebaseConfig() {
  try { return JSON.parse(process.env.FIREBASE_CONFIG || '{}'); } catch (e) { return {}; }
}

const list = (v) => String(v || '').split(',').map((s) => s.trim()).filter(Boolean);

const PROJECT = projectId();
const FB = firebaseConfig();

module.exports = {
  PROJECT,
  // Realtime Database: the project's default instance unless TL_DATABASE_URL
  // names another one (e.g. https://<name>.europe-west1.firebasedatabase.app).
  DATABASE_URL: process.env.TL_DATABASE_URL || FB.databaseURL || `https://${PROJECT}-default-rtdb.firebaseio.com`,
  // PRIVATE bucket for the tales (MP3); served only through V4 signed URLs.
  AUDIO_BUCKET: process.env.TL_AUDIO_BUCKET || `${PROJECT}-talelight-audio`,
  // PUBLIC-read bucket (get by exact URL, no listing) for OTA firmware images.
  FW_BUCKET: process.env.TL_FW_BUCKET || `${PROJECT}-talelight-fw`,
  // Origins allowed to call the direct (non-Hosting) upload function.
  WEB_ORIGINS: list(process.env.TL_WEB_ORIGINS).length
    ? list(process.env.TL_WEB_ORIGINS)
    : [`https://${PROJECT}.web.app`, `https://${PROJECT}.firebaseapp.com`],
  // Admin console users (Google account emails), in addition to the
  // comma-separated list at RTDB tale-light/config/admins.
  ADMIN_EMAILS: list(process.env.TL_ADMIN_EMAILS),
};
