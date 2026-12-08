#pragma once
// FW 3.7.25: the owner's touch sensitivity as a PHYSICAL value, wherever it
// is stored or transmitted -- pure (ArduinoJson + touch_logic only), so the
// conversion and clamping are unit-tested on the host (pio test -e native).
//
// Field:  touchPressDropPct  (server config, deviceState config, SD file)
// Unit:   % of the untouched baseline the awake press needs to drop by
//         (float, 0.1 % resolution; firmware keeps tenths: x10)
// Range:  4.0 .. 25.0 (touch_logic.h kTouchSensMinPct/MaxPct; firmware clamps)
// Unset:  absent or null = the calibrated default (exactly 3.7.23)
//
// 3.7.24 stored a slider LEVEL ("touchSensitivity": 1..9, 5 = default). A file
// or a deviceState config that only has the level is converted with the
// frozen 3.7.24 table (touchDropFromLegacyLevel()).
#include <stddef.h>
#include <stdint.h>
#include "catalog_json.h"
#include "digital_input.h"   // 3.7.34: TouchInputCfg
#include "amp_gain.h"        // 3.7.55: ampGainDb
#include "board_rev.h"       // 3.7.63: boardRev

enum DevCfgKind : uint8_t {
  DEVCFG_NONE = 0,       // no usable value (missing / unparsable / wrong type)
  DEVCFG_PHYSICAL,       // 3.7.25 touchPressDropPct (number or null)
  DEVCFG_LEGACY_LEVEL,   // 3.7.24 touchSensitivity level -> converted
};

struct DevCfgRead {
  DevCfgKind kind;
  uint16_t   pressDropX10;   // 0 = default
  int32_t    legacyLevel;    // DEVCFG_LEGACY_LEVEL only
  // 3.7.34: the touch input ("touchInput" capacitive|digital,
  // "digitalActiveLevel" high|low, "digitalDebounceMs"). hasInput = the file
  // has a valid touchInput (a 3.7.24-3.7.33 file has none: capacitive).
  // 3.7.39: such a legacy file (press drop / level present, no touchInput)
  // reports hasInput = true, capacitive, inputImplicit = true (the factory
  // default became digital; that light was capacitive).
  bool          hasInput = false;
  bool          inputImplicit = false;
  TouchInputCfg input;
  // 3.7.40: "screenRotation" 0 | 180 (screen_rot.h). hasRotation = the file
  // has a valid one (older files have none: main.cpp keeps the NVS value and
  // rewrites the file with it).
  bool          hasRotation = false;
  bool          rot180 = false;
  // 3.7.55: "ampGainDb" 20 | 13 (amp_gain.h). hasAmpGain = the file has a
  // valid one (older files have none: main.cpp keeps the NVS value and
  // rewrites the file with it).
  bool          hasAmpGain = false;
  bool          amp13 = false;
};

// Parse the contents of /config/device.json.
DevCfgRead deviceConfigParse(const char *buf, size_t len);

// Format /config/device.json for `x10` (0 -> null). Returns the length, or
// -1 if it does not fit in `cap`.
int deviceConfigFormat(char *out, size_t cap, uint16_t x10, const char *fw, unsigned long savedAt);

// 3.7.34: the same plus the touch input keys (what 3.7.34+ writes):
// {"touchPressDropPct":..,"touchInput":"digital","digitalActiveLevel":"high",
//  "digitalDebounceMs":30,"fw":..,"savedAt":..} -- stays under 192 bytes, so
// a downgrade to 3.7.25-3.7.33 still reads its touchPressDropPct.
int deviceConfigFormatInput(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, const char *fw,
                            unsigned long savedAt);

// 3.7.40: what 3.7.40+ writes -- the 3.7.34 keys plus "screenRotation":0|180
// (before "fw"). The longest file is ~150 B: still under 192, so 3.7.25-3.7.39
// read it (they ignore the new key).
int deviceConfigFormatFull(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, bool rot180,
                           const char *fw, unsigned long savedAt);

// 3.7.55: what 3.7.55+ writes -- the 3.7.40 keys plus "ampGainDb":20|13
// (before "fw"). The longest file is 177 B: still under 192, so 3.7.25-3.7.54
// read it (they ignore the new key).
int deviceConfigFormatAmp(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, bool rot180, bool amp13,
                          const char *fw, unsigned long savedAt);

// "14.5" / "null" for x10 (logs, the file).
void touchDropFormatPct(char *out, size_t cap, uint16_t x10);

// The press drop a deviceState config asks for (call only when cfg.present):
// touchPressDropPct when it is a number, else the 3.7.24 level when the
// server sent one (a not-yet-updated server, or the compat copy next to a
// null), else the default (0).
uint16_t dsConfigPressDropX10(const DsConfig &cfg);

// 3.7.34: the touch input a deviceState config asks for (call only when
// cfg.present). Keys missing (a server before 3.7.34) or junk keep the
// current value (cur) field by field; the debounce is clamped (dinClampDebounce()).
TouchInputCfg dsConfigInputCfg(const DsConfig &cfg, const TouchInputCfg &cur);

// 3.7.63: the board revision (board_rev.h) decides the per-board settings. When
// the deviceState config carries "boardRev", this overwrites the derived keys
// in `cfg` -- ampGainDb (13 on v44/v45, else 20), chargeSense (v45 only) and,
// on v45, touchInput digital (GPIO15 is the USB sense there) -- so the
// existing per-key apply code (3.7.55 / 3.7.62 / 3.7.34) does the rest.
// No boardRev (a server before 3.7.63): cfg unchanged. Returns cfg.hasBoardRev.
bool dsConfigApplyBoardRev(DsConfig &cfg);
