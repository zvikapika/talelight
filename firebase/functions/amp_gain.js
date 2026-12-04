'use strict';
// The board's AMPLIFIER GAIN, per device (FW 3.7.55). soundapp PCB v4.4
// ("AudioApp 4.4", exmachina-pcb 874ea2e) lowered the PAM8403 gain from 20 dB
// to 13 dB (R17/R18 47K). The firmware cannot detect the board, so the admin
// sets it here; on 13 dB the light multiplies its digital gain ceiling by
// 2.321 (+7.3 dB), so a v4.4 light plays exactly as loud as a v4.3 one.
//
// Stored at tale-light/<deviceId>/config/ampGainDb and sent to the light in the
// deviceState config (always, default filled in):
//   ampGainDb  20 (DEFAULT: boards up to v4.3) | 13 (AudioApp 4.4+)
// Set in the admin console only (talelightSetDeviceConfig, admin-only like the
// touch settings / screen rotation). A device that never had it set gets 20,
// i.e. exactly what every light did before 3.7.55.
// Firmware older than 3.7.55 ignores the key (it filters unknown ones).
const AMP_GAINS_DB = [20, 13];
const AMP_GAIN_DB_DEFAULT = 20;

// Request body -> { ok, updates, error }. null = reset to the default (removes
// the key). Accepts the numbers 20 / 13 (or the strings '20' / '13' a <select>
// may post).
function validateAmpGainBody(body) {
  body = body || {};
  const updates = {};
  if (Object.prototype.hasOwnProperty.call(body, 'ampGainDb')) {
    let v = body.ampGainDb;
    if (v === '20' || v === '13') v = Number(v);
    if (v !== null && !AMP_GAINS_DB.includes(v)) return { ok: false, error: 'Invalid ampGainDb (20|13)' };
    updates.ampGainDb = v;
  }
  return { ok: true, updates };
}

function ampGainFieldPresent(body) {
  return !!body && Object.prototype.hasOwnProperty.call(body, 'ampGainDb');
}

// Stored config (maybe missing / junk) -> 20 | 13.
function storedAmpGainDb(cfg) {
  cfg = cfg || {};
  return AMP_GAINS_DB.includes(cfg.ampGainDb) ? cfg.ampGainDb : AMP_GAIN_DB_DEFAULT;
}

// true when the device has an explicit valid value (admin console label).
function ampGainIsStored(cfg) {
  return !!cfg && AMP_GAINS_DB.includes(cfg.ampGainDb);
}

// talelightSetDeviceConfig's whole amp-gain step: admins only (a non-admin's
// ampGainDb is ignored, not an error -- same as the touch settings).
// -> { ok, updates, error, ignored }
function ampGainUpdatesFor(body, isAdmin) {
  if (!ampGainFieldPresent(body)) return { ok: true, updates: {}, ignored: false };
  if (!isAdmin) return { ok: true, updates: {}, ignored: true };
  return { ...validateAmpGainBody(body), ignored: false };
}

module.exports = {
  AMP_GAINS_DB, AMP_GAIN_DB_DEFAULT,
  validateAmpGainBody, ampGainFieldPresent, storedAmpGainDb, ampGainIsStored, ampGainUpdatesFor,
};
