'use strict';
// The `config` object of GET /api/talelight/deviceState (what the light
// applies on every sync), built from the stored tale-light/<id>/config.
// Its own module (3.7.34) so the exact JSON can be tested against the
// firmware's parser fixture (firmware/test/test_digital_input/fixture_*.json).
const { storedTouchPressDropPct, dropPctToLegacyLevel } = require('./touch_sensitivity');
const { storedTouchInput } = require('./touch_input');
const { storedScreenRotation } = require('./screen_rotation');
const { storedBoardRev, boardRevDerived } = require('./board_rev');   // FW 3.7.63

// defaults: { brightnessPct, volumePct, oledTimeoutSec, sleepTimeoutSec }
function deviceStateConfig(cfg, defaults) {
  cfg = cfg || {};
  const ti = storedTouchInput(cfg);
  // FW 3.7.63: the board revision decides amp gain + charge sense (+ digital
  // touch on v4.5); the derived keys are sent for 3.7.55 - 3.7.62 too.
  const rev = storedBoardRev(cfg);
  const derived = boardRevDerived(rev);
  return {
    name:            cfg.name            || 'TaleLight',
    brightnessPct:   cfg.brightnessPct   == null ? defaults.brightnessPct   : cfg.brightnessPct,
    volumePct:       cfg.volumePct       == null ? defaults.volumePct       : cfg.volumePct,
    oledTimeoutSec:  cfg.oledTimeoutSec  == null ? defaults.oledTimeoutSec  : cfg.oledTimeoutSec,
    sleepTimeoutSec: cfg.sleepTimeoutSec == null ? defaults.sleepTimeoutSec : cfg.sleepTimeoutSec,
    // FW 3.7.25: physical awake press drop (% of baseline), null = the
    // light's calibrated default. Older firmware ignores it. Capacitive
    // input only (3.7.34); set in the admin console.
    touchPressDropPct: storedTouchPressDropPct(cfg),
    // Compat copy for lights still on 3.7.24 (they only know the 1..9
    // level): the nearest level. 3.7.25 ignores it when touchPressDropPct
    // is a number. Remove once no light runs 3.7.24.
    touchSensitivity: dropPctToLegacyLevel(storedTouchPressDropPct(cfg)),
    // FW 3.7.34: capacitive (GPIO15) / digital (GPIO34) input. See touch_input.js.
    touchInput: derived.forcesDigitalTouch ? 'digital' : ti.touchInput,
    digitalActiveLevel: ti.digitalActiveLevel,
    digitalDebounceMs: ti.digitalDebounceMs,
    // FW 3.7.40: 0 | 180 (screen_rotation.js). Older firmware ignores it.
    screenRotation: storedScreenRotation(cfg),
    // FW 3.7.55: amplifier gain 20 | 13 dB -- 3.7.63: derived from boardRev. Older firmware ignores it.
    ampGainDb: derived.ampGainDb,
    chargeSense: derived.chargeSense,   // FW 3.7.62: v4.5 only -- 3.7.63: derived from boardRev
    boardRev: rev,                      // FW 3.7.63: 'le43' (default) | 'v44' | 'v45' (board_rev.js)
  };
}

module.exports = { deviceStateConfig };
