'use strict';
// CHARGE SENSE, per device (FW 3.7.62). soundapp PCB v4.5 ("AudioApp 4.5",
// pcb/soundapp-v4.5) feeds GPIO15 from the LOLIN D32's USB 5 V through a
// 100k/150k divider + 100 nF, so the light can tell "on the charger" and show
// charging / charged on its LEDs. On v3 - v4.4 boards GPIO15 is the native
// touch pad, so the firmware cannot assume the divider: the admin turns it on
// here for v4.5+ boards only.
//
// Stored at tale-light/<deviceId>/config/chargeSense and sent to the light in
// the deviceState config (always, default filled in):
//   chargeSense  false (DEFAULT: every board up to v4.4) | true (v4.5+)
// Set in the admin console only (talelightSetDeviceConfig, admin-only like the
// touch settings / amp gain). It needs touchInput digital (GPIO34): with the
// capacitive pad on GPIO15 the light ignores it, and the server refuses to
// store chargeSense true together with touchInput capacitive.
// Firmware older than 3.7.62 ignores the key (it filters unknown ones).
//
// The light reports its state back on every sync while charge sense is active
// (deviceState ?charge=on_battery|charging|charged&vbat=<mV>, part of the
// signed query); stored at tale-light/<deviceId>/charge {state, vbatMv, at}
// only from a validly signed request.
const CHARGE_SENSE_DEFAULT = false;
const CHARGE_STATES = ['on_battery', 'charging', 'charged'];

// Request body -> { ok, updates, error }. null = reset to the default (removes
// the key). Accepts true / false (or 'true' / 'false' / 'on' / 'off' a <select> may post).
function validateChargeSenseBody(body) {
  body = body || {};
  const updates = {};
  if (Object.prototype.hasOwnProperty.call(body, 'chargeSense')) {
    let v = body.chargeSense;
    if (v === 'true' || v === 'on') v = true;
    else if (v === 'false' || v === 'off') v = false;
    if (v !== null && v !== true && v !== false) return { ok: false, error: 'Invalid chargeSense (true|false)' };
    updates.chargeSense = v;
  }
  return { ok: true, updates };
}

function chargeSenseFieldPresent(body) {
  return !!body && Object.prototype.hasOwnProperty.call(body, 'chargeSense');
}

// Stored config (maybe missing / junk) -> true | false.
function storedChargeSense(cfg) {
  cfg = cfg || {};
  return cfg.chargeSense === true;
}

// true when the device has an explicit valid value (admin console label).
function chargeSenseIsStored(cfg) {
  return !!cfg && (cfg.chargeSense === true || cfg.chargeSense === false);
}

// talelightSetDeviceConfig's whole charge-sense step: admins only (a
// non-admin's chargeSense is ignored, not an error -- same as the touch
// settings). -> { ok, updates, error, ignored }
function chargeSenseUpdatesFor(body, isAdmin) {
  if (!chargeSenseFieldPresent(body)) return { ok: true, updates: {}, ignored: false };
  if (!isAdmin) return { ok: true, updates: {}, ignored: true };
  return { ...validateChargeSenseBody(body), ignored: false };
}

// The device's config AFTER a setDeviceConfig request, as far as these two
// settings go: charge sense on with the capacitive pad on GPIO15 is refused
// (either field may be the one changing). cur = stored config; touchUpdate /
// chargeUpdate = the validated new values (undefined = not in the request,
// null = reset to the default). -> error string | null
function chargeSenseConflict(cur, touchUpdate, chargeUpdate) {
  cur = cur || {};
  const touch = touchUpdate !== undefined ? (touchUpdate === null ? 'digital' : touchUpdate)
    : (cur.touchInput === 'capacitive' ? 'capacitive' : 'digital');
  const charge = chargeUpdate !== undefined ? chargeUpdate === true : storedChargeSense(cur);
  return charge && touch === 'capacitive'
    ? 'chargeSense needs touchInput digital (GPIO15 is the capacitive touch pad on boards up to v4.4)' : null;
}

// deviceState query -> { state, vbatMv } | undefined (absent / junk).
function reportedCharge(query) {
  const s = query && query.charge;
  if (!CHARGE_STATES.includes(s)) return undefined;
  const mv = Number(query.vbat);
  return { state: s, vbatMv: Number.isInteger(mv) && mv >= 0 && mv <= 6000 ? mv : null };
}

module.exports = {
  CHARGE_SENSE_DEFAULT, CHARGE_STATES,
  validateChargeSenseBody, chargeSenseFieldPresent, storedChargeSense, chargeSenseIsStored,
  chargeSenseUpdatesFor, chargeSenseConflict, reportedCharge,
};
