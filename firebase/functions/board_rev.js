'use strict';
// The light's BOARD REVISION, per device (FW 3.7.63; Zvika 2026-12-08): ONE
// admin setting the per-board settings are derived from, replacing the
// separate "Amplifier gain" (3.7.55) and "Charge sense" (3.7.62) settings.
//
// Stored at tale-light/<deviceId>/config/boardRev and sent to the light in the
// deviceState config (always, default filled in):
//   boardRev  'le43' (DEFAULT) up to v4.3: soundapp v3, v4.1, v4.2, v4.3
//                    -> ampGainDb 20 (no digital boost), chargeSense false
//             'v44'  AudioApp 4.4 -> ampGainDb 13 (+7.3 dB digital, so it plays
//                    as loud as a 20 dB board), chargeSense false
//             'v45'  AudioApp 4.5 -> ampGainDb 13 (+7.3 dB digital),
//                    chargeSense true, touchInput 'digital' (GPIO15 is the USB
//                    sense on v4.5, so it can't be the capacitive touch pad)
// The derived ampGainDb / chargeSense (and touchInput on v45) are what the
// deviceState sends in their own keys too, so FW 3.7.55 - 3.7.62 (which don't
// know boardRev) get the same settings. 3.7.63+ derives them itself.
// A device with no stored boardRev: derived from its stored 3.7.55 / 3.7.62
// keys (chargeSense true -> v45, ampGainDb 13 -> v44, else le43), i.e.
// exactly what it was set to before 3.7.63 (the whole fleet: le43).
// Set in the admin console only (talelightSetDeviceConfig, admin-only like the
// other hardware settings). Saving it removes the superseded ampGainDb /
// chargeSense keys; saving v45 also resets touchInput to the default (digital).
const BOARD_REVS = ['le43', 'v44', 'v45'];
const BOARD_REV_DEFAULT = 'le43';
const BOARD_REV_LABELS = { le43: 'up to v4.3', v44: 'v4.4', v45: 'v4.5' };

function boardRevFromLegacy(cfg) {
  cfg = cfg || {};
  if (cfg.chargeSense === true) return 'v45';
  if (cfg.ampGainDb === 13) return 'v44';
  return BOARD_REV_DEFAULT;
}

// Stored config (maybe missing / junk) -> 'le43' | 'v44' | 'v45'.
function storedBoardRev(cfg) {
  cfg = cfg || {};
  return BOARD_REVS.includes(cfg.boardRev) ? cfg.boardRev : boardRevFromLegacy(cfg);
}

// true when the device has an explicit valid value (admin console label).
function boardRevIsStored(cfg) {
  return !!cfg && BOARD_REVS.includes(cfg.boardRev);
}

// The settings a revision means.
function boardRevDerived(rev) {
  return {
    ampGainDb: rev === 'v44' || rev === 'v45' ? 13 : 20,
    chargeSense: rev === 'v45',
    forcesDigitalTouch: rev === 'v45',
  };
}

function boardRevFieldPresent(body) {
  return !!body && Object.prototype.hasOwnProperty.call(body, 'boardRev');
}

// talelightSetDeviceConfig's whole board-revision step: admins only (a
// non-admin's boardRev is ignored, not an error). null = reset to the default
// (removes the key). -> { ok, updates, error, ignored }
function boardRevUpdatesFor(body, isAdmin) {
  if (!boardRevFieldPresent(body)) return { ok: true, updates: {}, ignored: false };
  if (!isAdmin) return { ok: true, updates: {}, ignored: true };
  const v = body.boardRev;
  if (v !== null && !BOARD_REVS.includes(v)) return { ok: false, error: 'Invalid boardRev (le43|v44|v45)', ignored: false };
  const updates = { boardRev: v, ampGainDb: null, chargeSense: null };   // the 3.7.55 / 3.7.62 keys are derived now
  if (v === 'v45') Object.assign(updates, { touchInput: null, digitalActiveLevel: null, digitalDebounceMs: null });
  return { ok: true, updates, ignored: false };
}

// The touch-input rule (Zvika 2026-12-09, until native touch is removed):
// capacitive (GPIO15) stays possible ONLY on a light whose stored config is
// already capacitive, and never on v4.5. cur = stored config; touchUpdate =
// the requested touchInput (undefined = not in the request); revUpdate = the
// requested boardRev (undefined = not in the request). -> error string | null
function touchInputConflict(cur, touchUpdate, revUpdate) {
  cur = cur || {};
  if (touchUpdate !== 'capacitive') return null;
  const rev = revUpdate !== undefined ? (revUpdate === null ? BOARD_REV_DEFAULT : revUpdate) : storedBoardRev(cur);
  if (boardRevDerived(rev).forcesDigitalTouch) return 'touchInput capacitive is not possible on board revision v4.5 (GPIO15 = USB sense)';
  if (cur.touchInput !== 'capacitive') return 'touchInput capacitive is only kept on lights that already use it (new lights: digital GPIO34)';
  return null;
}

module.exports = {
  BOARD_REVS, BOARD_REV_DEFAULT, BOARD_REV_LABELS,
  boardRevFromLegacy, storedBoardRev, boardRevIsStored, boardRevDerived, boardRevFieldPresent, boardRevUpdatesFor,
  touchInputConflict,
};
