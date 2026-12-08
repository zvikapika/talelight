// device_config.cpp -- see device_config.h.
#include "device_config.h"
#include "touch_logic.h"
#include <stdio.h>
#include <string.h>
#include <ArduinoJson.h>

static bool isNumber(JsonVariantConst v) {
  return v.is<double>() || v.is<long>() || v.is<unsigned long>();
}

// 3.7.39: a 3.7.24-3.7.33 file (a press drop / level, no touchInput) was
// written by firmware that only knew the capacitive pad: that light IS
// capacitive. Say so explicitly now that the factory default is digital
// (main.cpp rewrites the file with the explicit key).
static DevCfgRead withLegacyInput(DevCfgRead r) {
  if (!r.hasInput && r.kind != DEVCFG_NONE) {
    r.hasInput = true;
    r.inputImplicit = true;
    r.input = TouchInputCfg();
    r.input.mode = TIN_CAPACITIVE;
  }
  return r;
}

DevCfgRead deviceConfigParse(const char *buf, size_t len) {
  DevCfgRead r{DEVCFG_NONE, kTouchDropDefaultX10, 0};
  if (!buf || !len) return r;
  StaticJsonDocument<512> doc;   // 3.7.34: 256 -> 512 (3 more keys + 2 string values)
  if (deserializeJson(doc, buf, len)) return r;
  if (!doc.is<JsonObjectConst>()) return r;
  JsonObjectConst o = doc.as<JsonObjectConst>();
  // 3.7.34: the touch input, independent of the press drop below.
  const char *ti = o["touchInput"].as<const char *>();
  if (ti && (!strcmp(ti, "digital") || !strcmp(ti, "capacitive"))) {
    r.hasInput = true;
    r.input.mode = !strcmp(ti, "digital") ? TIN_DIGITAL : TIN_CAPACITIVE;
    r.input = tinNormalize(r.input);   // 3.7.39: fixed active HIGH + 30 ms; digitalActiveLevel / digitalDebounceMs ignored
  }
  // 3.7.40: the screen rotation, independent of the rest (0 | 180 only).
  JsonVariantConst sr = o["screenRotation"];
  if (sr.is<long>() && (sr.as<long>() == 0 || sr.as<long>() == 180)) {
    r.hasRotation = true;
    r.rot180 = sr.as<long>() == 180;
  }
  // 3.7.55: the amplifier gain, independent of the rest (20 | 13 only).
  JsonVariantConst ag = o["ampGainDb"];
  if (ag.is<long>()) {
    bool ok = false;
    const bool a13 = ampGainFromDb(ag.as<long>(), &ok);
    if (ok) { r.hasAmpGain = true; r.amp13 = a13; }
  }
  if (o.containsKey("touchPressDropPct")) {
    JsonVariantConst v = o["touchPressDropPct"];
    if (v.isNull()) { r.kind = DEVCFG_PHYSICAL; return withLegacyInput(r); }   // explicit default
    if (isNumber(v)) { r.kind = DEVCFG_PHYSICAL; r.pressDropX10 = touchDropPctToX10(v.as<double>()); return withLegacyInput(r); }
    // wrong type: fall through to the legacy key, else NONE
  }
  JsonVariantConst lv = o["touchSensitivity"];
  if (lv.is<long>()) {
    r.kind = DEVCFG_LEGACY_LEVEL;
    r.legacyLevel = (int32_t)lv.as<long>();
    r.pressDropX10 = touchDropFromLegacyLevel(r.legacyLevel);
  }
  return withLegacyInput(r);
}

void touchDropFormatPct(char *out, size_t cap, uint16_t x10) {
  if (!out || !cap) return;
  if (x10 == kTouchDropDefaultX10) snprintf(out, cap, "null");
  else snprintf(out, cap, "%u.%u", (unsigned)(x10 / 10), (unsigned)(x10 % 10));
}

int deviceConfigFormat(char *out, size_t cap, uint16_t x10, const char *fw, unsigned long savedAt) {
  char pct[16];
  touchDropFormatPct(pct, sizeof(pct), touchDropClampX10(x10));
  int len = snprintf(out, cap, "{\"touchPressDropPct\":%s,\"fw\":\"%s\",\"savedAt\":%lu}\n",
                     pct, fw ? fw : "", savedAt);
  if (len <= 0 || (size_t)len >= cap) return -1;
  return len;
}

int deviceConfigFormatInput(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, const char *fw,
                            unsigned long savedAt) {
  char pct[16];
  touchDropFormatPct(pct, sizeof(pct), touchDropClampX10(x10));
  int len = snprintf(out, cap,
                     "{\"touchPressDropPct\":%s,\"touchInput\":\"%s\",\"digitalActiveLevel\":\"%s\","
                     "\"digitalDebounceMs\":%u,\"fw\":\"%s\",\"savedAt\":%lu}\n",
                     pct, tinModeName(in.mode), in.activeHigh ? "high" : "low",
                     (unsigned)dinClampDebounce(in.debounceMs), fw ? fw : "", savedAt);
  if (len <= 0 || (size_t)len >= cap) return -1;
  return len;
}

int deviceConfigFormatFull(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, bool rot180,
                           const char *fw, unsigned long savedAt) {
  char pct[16];
  touchDropFormatPct(pct, sizeof(pct), touchDropClampX10(x10));
  int len = snprintf(out, cap,
                     "{\"touchPressDropPct\":%s,\"touchInput\":\"%s\",\"digitalActiveLevel\":\"%s\","
                     "\"digitalDebounceMs\":%u,\"screenRotation\":%d,\"fw\":\"%s\",\"savedAt\":%lu}\n",
                     pct, tinModeName(in.mode), in.activeHigh ? "high" : "low",
                     (unsigned)dinClampDebounce(in.debounceMs), rot180 ? 180 : 0, fw ? fw : "", savedAt);
  if (len <= 0 || (size_t)len >= cap) return -1;
  return len;
}

int deviceConfigFormatAmp(char *out, size_t cap, uint16_t x10, const TouchInputCfg &in, bool rot180, bool amp13,
                          const char *fw, unsigned long savedAt) {
  char pct[16];
  touchDropFormatPct(pct, sizeof(pct), touchDropClampX10(x10));
  int len = snprintf(out, cap,
                     "{\"touchPressDropPct\":%s,\"touchInput\":\"%s\",\"digitalActiveLevel\":\"%s\","
                     "\"digitalDebounceMs\":%u,\"screenRotation\":%d,\"ampGainDb\":%u,\"fw\":\"%s\",\"savedAt\":%lu}\n",
                     pct, tinModeName(in.mode), in.activeHigh ? "high" : "low",
                     (unsigned)dinClampDebounce(in.debounceMs), rot180 ? 180 : 0, (unsigned)ampGainDb(amp13),
                     fw ? fw : "", savedAt);
  if (len <= 0 || (size_t)len >= cap) return -1;
  return len;
}

TouchInputCfg dsConfigInputCfg(const DsConfig &cfg, const TouchInputCfg &cur) {
  TouchInputCfg c = cur;
  if (cfg.hasTouchInput) c.mode = cfg.touchInputDigital ? TIN_DIGITAL : TIN_CAPACITIVE;
  // 3.7.39: digitalActiveLevel / digitalDebounceMs (sent by <= 3.7.38 servers)
  // are ignored: active HIGH + 30 ms are fixed.
  return tinNormalize(c);
}

uint16_t dsConfigPressDropX10(const DsConfig &cfg) {
  if (cfg.hasPressDropPct) return touchDropPctToX10(cfg.pressDropPct);
  if (cfg.hasTouchSensitivity) return touchDropFromLegacyLevel(cfg.touchSensitivity);
  return kTouchDropDefaultX10;
}

bool dsConfigApplyBoardRev(DsConfig &cfg) {
  if (!cfg.hasBoardRev) return false;
  const BoardRev r = (BoardRev)cfg.boardRev;
  cfg.hasAmpGain = true;
  cfg.ampGain13 = boardRevAmp13(r);
  cfg.hasChargeSense = true;
  cfg.chargeSense = boardRevChargeSense(r);
  if (boardRevForcesDigitalTouch(r)) {
    cfg.hasTouchInput = true;
    cfg.touchInputDigital = true;
  }
  return true;
}
