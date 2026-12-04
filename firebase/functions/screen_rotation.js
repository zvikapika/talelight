'use strict';
// The light's SCREEN ROTATION, per device (FW 3.7.40, Zvika 2026-11-30: some
// OLED modules come mounted upside down from the factory).
//
// Stored at tale-light/<deviceId>/config/screenRotation and sent to the light
// in the deviceState config (always, default filled in):
//   screenRotation  0 (DEFAULT: normal) | 180 (everything drawn upside down)
// Set in the admin console (talelightSetDeviceConfig, admin-only like the
// touch settings), OR on the light itself (track menu "Rotate screen 180"):
// the light then sends its new value with its next deviceState request
// (?screenRotation=0|180, covered by the request signature). It is stored
// only when the request carries a VALID device signature (an activated
// light); the response's config then already carries it. Last change wins,
// wherever it was made. screenRotationBy records the source ('admin' |
// 'device') for the admin console.
// Firmware older than 3.7.40 ignores the key (it filters unknown ones).
const SCREEN_ROTATIONS = [0, 180];
const SCREEN_ROTATION_DEFAULT = 0;

// Request body -> { ok, updates, error }. null = reset to the default
// (removes the key). Accepts the numbers 0 / 180 (or the strings '0' / '180'
// a <select> may post).
function validateScreenRotationBody(body) {
  body = body || {};
  const updates = {};
  if (Object.prototype.hasOwnProperty.call(body, 'screenRotation')) {
    let v = body.screenRotation;
    if (v === '0' || v === '180') v = Number(v);
    if (v !== null && !SCREEN_ROTATIONS.includes(v)) return { ok: false, error: 'Invalid screenRotation (0|180)' };
    updates.screenRotation = v;
    updates.screenRotationBy = v === null ? null : 'admin';
  }
  return { ok: true, updates };
}

function screenRotationFieldPresent(body) {
  return !!body && Object.prototype.hasOwnProperty.call(body, 'screenRotation');
}

// Stored config (maybe missing / junk) -> 0 | 180.
function storedScreenRotation(cfg) {
  cfg = cfg || {};
  return SCREEN_ROTATIONS.includes(cfg.screenRotation) ? cfg.screenRotation : SCREEN_ROTATION_DEFAULT;
}

// The light's own report in a deviceState query (?screenRotation=0|180):
// the number, or undefined when absent / not exactly '0' or '180'.
function reportedScreenRotation(query) {
  const v = query && query.screenRotation;
  if (v === '0') return 0;
  if (v === '180') return 180;
  return undefined;
}

module.exports = {
  SCREEN_ROTATIONS, SCREEN_ROTATION_DEFAULT,
  validateScreenRotationBody, screenRotationFieldPresent, storedScreenRotation, reportedScreenRotation,
};
