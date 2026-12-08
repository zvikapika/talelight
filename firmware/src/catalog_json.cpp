// catalog_json.cpp -- see catalog_json.h.
#include "catalog_json.h"
#include "board_rev.h"   // 3.7.63
#include <string.h>
#include <stdint.h>
#include <ArduinoJson.h>

// ── CatFileSource ───────────────────────────────────────────────────────────
bool CatFileSource::fill() {
  if (off_ >= size_) return false;
  uint32_t n = size_ - off_;
  if (n > sizeof(buf_)) n = sizeof(buf_);
  if (!io_->readAt(h_, off_, buf_, n)) return false;
  off_ += n; len_ = (uint16_t)n; pos_ = 0;
  return true;
}
int CatFileSource::read() {
  if (pos_ >= len_ && !fill()) return -1;
  return (uint8_t)buf_[pos_++];
}
size_t CatFileSource::readBytes(char *b, size_t n) {
  size_t k = 0;
  while (k < n) { int c = read(); if (c < 0) break; b[k++] = (char)c; }
  return k;
}

// ── One-byte lookahead shared by the tokenizer and ArduinoJson ─────────────
namespace {
class PeekSource {
 public:
  explicit PeekSource(ByteSource &s) : s_(s) {}
  int peek() { if (pk_ == -2) pk_ = s_.read(); return pk_; }
  int read() {
    int c;
    if (pk_ != -2) { c = pk_; pk_ = -2; } else c = s_.read();
    if (c >= 0) consumed++;
    return c;
  }
  size_t readBytes(char *b, size_t n) {
    size_t k = 0;
    while (k < n) { int c = read(); if (c < 0) break; b[k++] = (char)c; }
    return k;
  }
  uint32_t consumed = 0;
 private:
  ByteSource &s_;
  int pk_ = -2;   // -2 = nothing buffered
};

void skipWs(PeekSource &ps) {
  for (;;) {
    int c = ps.peek();
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ps.read(); else return;
  }
}

// Reads a JSON string (opening quote next); keeps up to cap-1 bytes.
bool readString(PeekSource &ps, char *out, size_t cap) {
  if (ps.read() != '"') return false;
  size_t o = 0;
  for (;;) {
    int c = ps.read();
    if (c < 0) return false;
    if (c == '"') break;
    if (c == '\\') { c = ps.read(); if (c < 0) return false; }
    if (out && o + 1 < cap) out[o++] = (char)c;
  }
  if (out && cap) out[o] = '\0';
  return true;
}

// Skips any JSON value without storing it (strings honour escapes; nesting
// counted outside strings; a bare primitive ends at a delimiter, which is
// left unread).
bool skipValue(PeekSource &ps) {
  skipWs(ps);
  int c = ps.peek();
  if (c < 0) return false;
  if (c == '"') return readString(ps, nullptr, 0);
  if (c == '{' || c == '[') {
    int depth = 0;
    for (;;) {
      c = ps.peek();
      if (c < 0) return false;
      if (c == '"') { if (!readString(ps, nullptr, 0)) return false; continue; }
      ps.read();
      if (c == '{' || c == '[') depth++;
      else if (c == '}' || c == ']') { if (--depth == 0) return true; }
    }
  }
  bool any = false;
  for (;;) {
    c = ps.peek();
    if (c < 0 || c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n')
      return any;
    ps.read(); any = true;
  }
}

typedef bool (*ElemFn)(JsonObjectConst o, void *ctx);
typedef void (*CfgFn)(JsonObjectConst o, void *ctx);

// Fixed pools (static, not stack: the sync runs on the 8 KB loop task).
StaticJsonDocument<2048> gElem;
// 3.7.24: 192 -> 256 / 384 (host) for the 5th key (touchSensitivity): the
// pool holds 5 slots + the copied key strings (~85 B); 192 overflowed on the
// 64-bit host (32 B slots) and left the ESP32 with ~40 B to spare.
// 3.7.25: 6th key (touchPressDropPct, 18 B) -> 320 / 512.
// 3.7.34: 9 keys (touchInput, digitalActiveLevel, digitalDebounceMs + two
// string values, ~75 B) -> 448 / 768.
// 3.7.40: 10th key (screenRotation, a number) -> 512 / 896.
// 3.7.55: 11th key (ampGainDb, a number) -> 576 / 1024.
// 3.7.62: 12th key (chargeSense) -> 640 / 1152. 3.7.63: 13th key (boardRev +
// a short string value) -> 704 / 1280.
#if UINTPTR_MAX > 0xFFFFFFFFu
StaticJsonDocument<1280> gCfg;
#else
StaticJsonDocument<704>  gCfg;
#endif

DsResult walkTopLevel(PeekSource &ps, const char *arrayKey, JsonDocument &elemFilter, ElemFn efn,
                      const char *cfgKey, JsonDocument *cfgFilter, CfgFn cfn, void *ctx, DsStats *st) {
  skipWs(ps);
  if (ps.read() != '{') return DS_JSON_ERROR;
  bool sawArray = false;
  skipWs(ps);
  if (ps.peek() == '}') { ps.read(); return DS_NO_TRACKS; }
  for (;;) {
    skipWs(ps);
    char key[32];
    if (!readString(ps, key, sizeof(key))) return DS_JSON_ERROR;
    skipWs(ps);
    if (ps.read() != ':') return DS_JSON_ERROR;
    skipWs(ps);
    if (strcmp(key, arrayKey) == 0 && ps.peek() == '[') {
      ps.read();
      skipWs(ps);
      if (ps.peek() == ']') {
        ps.read();
      } else {
        for (;;) {
          skipWs(ps);
          if (ps.peek() == '{') {
            gElem.clear();
            DeserializationError err =
                deserializeJson(gElem, ps, DeserializationOption::Filter(elemFilter));
            if (err) { if (st) st->errorCode = (uint8_t)err.code(); return DS_JSON_ERROR; }
            if (st) {
              st->elements++;
              if (gElem.memoryUsage() > st->maxDocBytes) st->maxDocBytes = (uint16_t)gElem.memoryUsage();
            }
            if (!efn(gElem.as<JsonObjectConst>(), ctx)) return DS_JSON_ERROR;
          } else {
            if (!skipValue(ps)) return DS_JSON_ERROR;   // non-object element: ignored
            if (st) st->elements++;
          }
          skipWs(ps);
          int c = ps.read();
          if (c == ',') continue;
          if (c == ']') break;
          return DS_JSON_ERROR;
        }
      }
      sawArray = true;
    } else if (cfgKey && cfn && strcmp(key, cfgKey) == 0 && ps.peek() == '{') {
      gCfg.clear();
      DeserializationError err = deserializeJson(gCfg, ps, DeserializationOption::Filter(*cfgFilter));
      if (err) return DS_JSON_ERROR;
      cfn(gCfg.as<JsonObjectConst>(), ctx);
    } else {
      // includes a "tracks" that is not an array -> DS_NO_TRACKS below
      if (!skipValue(ps)) return DS_JSON_ERROR;
    }
    skipWs(ps);
    int c = ps.read();
    if (c == ',') continue;
    if (c == '}') break;
    return DS_JSON_ERROR;
  }
  return sawArray ? DS_OK : DS_NO_TRACKS;
}

// ── deviceState ────────────────────────────────────────────────────────────
struct DsCtx { DsTrackFn fn; void *ctx; DsConfig *cfg; };

bool dsElem(JsonObjectConst t, void *vctx) {
  DsCtx *c = (DsCtx *)vctx;
  SrvTrack s;
  s.trackId     = t["trackId"] | "";
  s.label       = t["label"]   | "(no name)";
  s.fileUrl     = t["fileUrl"] | "";
  s.sentAt      = t["sentAt"]  | 0ULL;
  // (int64_t) default: read signed; missing -> sentAt (3.7.19 semantics)
  s.playOrder   = t["playOrder"] | (int64_t)s.sentAt;
  s.durationSec = t["durationSeconds"] | 0.0f;
  s.pinned      = t["pinned"] | false;
  if (c->fn) c->fn(s, c->ctx);
  return true;
}

void dsCfg(JsonObjectConst o, void *vctx) {
  DsConfig *cfg = ((DsCtx *)vctx)->cfg;
  cfg->present = true;
  if (o["brightnessPct"].is<int>())   { cfg->hasBrightness   = true; cfg->brightnessPct   = o["brightnessPct"]; }
  if (o["volumePct"].is<int>())       { cfg->hasVolume       = true; cfg->volumePct       = o["volumePct"]; }
  if (o["oledTimeoutSec"].is<int>())  { cfg->hasOledTimeout  = true; cfg->oledTimeoutSec  = o["oledTimeoutSec"]; }
  if (o["sleepTimeoutSec"].is<int>()) { cfg->hasSleepTimeout = true; cfg->sleepTimeoutSec = o["sleepTimeoutSec"]; }
  if (o["touchSensitivity"].is<int>()) { cfg->hasTouchSensitivity = true; cfg->touchSensitivity = o["touchSensitivity"]; }
  // 3.7.25: the physical awake press drop (% of the baseline); null = default.
  JsonVariantConst pd = o["touchPressDropPct"];
  if (pd.is<double>() || pd.is<long>()) { cfg->hasPressDropPct = true; cfg->pressDropPct = pd.as<double>(); }
  // 3.7.34: the touch input (admin console). Unknown strings are ignored.
  const char *ti = o["touchInput"].as<const char *>();
  if (ti && !strcmp(ti, "digital"))         { cfg->hasTouchInput = true; cfg->touchInputDigital = true; }
  else if (ti && !strcmp(ti, "capacitive")) { cfg->hasTouchInput = true; cfg->touchInputDigital = false; }
  const char *al = o["digitalActiveLevel"].as<const char *>();
  if (al && !strcmp(al, "high"))     { cfg->hasActiveLevel = true; cfg->activeHigh = true; }
  else if (al && !strcmp(al, "low")) { cfg->hasActiveLevel = true; cfg->activeHigh = false; }
  JsonVariantConst db = o["digitalDebounceMs"];
  if (db.is<long>() || db.is<double>()) { cfg->hasDebounce = true; cfg->debounceMs = (int)db.as<double>(); }
  // 3.7.40: 0 | 180 only (a number); junk / other angles are ignored.
  JsonVariantConst sr = o["screenRotation"];
  if (sr.is<long>()) {
    const long deg = sr.as<long>();
    if (deg == 0 || deg == 180) { cfg->hasScreenRotation = true; cfg->screenRot180 = deg == 180; }
  }
  // 3.7.55: amplifier gain 20 | 13 dB only (a number); junk is ignored.
  JsonVariantConst ag = o["ampGainDb"];
  if (ag.is<long>()) {
    const long db = ag.as<long>();
    if (db == 20 || db == 13) { cfg->hasAmpGain = true; cfg->ampGain13 = db == 13; }
  }
  // 3.7.62: charge sense (soundapp v4.5+ GPIO15 USB divider): a boolean only.
  JsonVariantConst cs = o["chargeSense"];
  if (cs.is<bool>()) { cfg->hasChargeSense = true; cfg->chargeSense = cs.as<bool>(); }
  // 3.7.63: the board revision ("le43" | "v44" | "v45"); junk is ignored.
  BoardRev br;
  if (boardRevParse(o["boardRev"].as<const char *>(), &br)) { cfg->hasBoardRev = true; cfg->boardRev = (uint8_t)br; }
}

// Sized for 64-bit hosts too (a slot is 16 B on the ESP32, 32 B on the host);
// an overflowing filter silently drops keys.
#if UINTPTR_MAX > 0xFFFFFFFFu
StaticJsonDocument<384> gTrkFilter;
StaticJsonDocument<704> gCfgFilter;   // 3.7.40: 448 -> 512 (10 keys); 3.7.55: 576 (11 keys); 3.7.62: 640 (12); 3.7.63: 704 (13)
StaticJsonDocument<512> gImpFilter;
#else
StaticJsonDocument<192> gTrkFilter;
StaticJsonDocument<416> gCfgFilter;   // 3.7.25: 6 keys; 3.7.34: 9 keys; 3.7.40: 10 keys (256 -> 320); 3.7.55: 11 keys (352); 3.7.62: 12 keys (384); 3.7.63: 13 (416)
StaticJsonDocument<256> gImpFilter;
#endif
bool gFiltersReady = false;

void initFilters() {
  if (gFiltersReady) return;
  gTrkFilter["trackId"] = true; gTrkFilter["label"] = true; gTrkFilter["fileUrl"] = true;
  gTrkFilter["sentAt"] = true;  gTrkFilter["playOrder"] = true;
  gTrkFilter["durationSeconds"] = true; gTrkFilter["pinned"] = true;
  gCfgFilter["brightnessPct"] = true; gCfgFilter["volumePct"] = true;
  gCfgFilter["oledTimeoutSec"] = true; gCfgFilter["sleepTimeoutSec"] = true;
  gCfgFilter["touchSensitivity"] = true;
  gCfgFilter["touchPressDropPct"] = true;   // 3.7.25
  gCfgFilter["touchInput"] = true;          // 3.7.34
  gCfgFilter["digitalActiveLevel"] = true;
  gCfgFilter["digitalDebounceMs"] = true;
  gCfgFilter["screenRotation"] = true;      // 3.7.40
  gCfgFilter["ampGainDb"] = true;           // 3.7.55
  gCfgFilter["chargeSense"] = true;         // 3.7.62
  gCfgFilter["boardRev"] = true;            // 3.7.63
  const char *imp[] = {"id", "label", "sentAt", "ord", "dur", "played", "rep",
                       "pin", "fav", "prep", "pos", "failed"};
  for (const char *k : imp) gImpFilter[k] = true;
  gFiltersReady = !gTrkFilter.overflowed() && !gCfgFilter.overflowed() && !gImpFilter.overflowed();
}
}  // namespace

DsResult dsParseStream(ByteSource &src, DsConfig &cfg, DsTrackFn fn, void *ctx, DsStats *st) {
  initFilters();
  memset(&cfg, 0, sizeof(cfg));
  if (st) memset(st, 0, sizeof(*st));
  PeekSource ps(src);
  DsCtx c = {fn, ctx, &cfg};
  DsResult r = walkTopLevel(ps, "tracks", gTrkFilter, dsElem, "config", &gCfgFilter, dsCfg, &c, st);
  if (st) st->bytes = ps.consumed;
  return r;
}

// ── catalog.json import (3.7.19 format == our mirror) ───────────────────────
namespace {
bool impElem(JsonObjectConst t, void *vctx) {
  int *count = (int *)vctx;
  TrackMeta m;
  memset(&m, 0, sizeof(m));
  const char *id = t["id"] | "";
  if (!id[0] || strlen(id) >= sizeof(m.trackId)) return true;
  strncpy(m.trackId, id, sizeof(m.trackId) - 1);
  catCopyUtf8(m.label, t["label"] | "", sizeof(m.label));   // 3.7.52: UTF-8 safe
  m.sentAt       = t["sentAt"] | 0ULL;
  m.playOrder    = t["ord"] | (int64_t)m.sentAt;   // legacy: order by sentAt
  m.durationSec  = t["dur"] | 0.0f;
  m.fullyPlayed  = t["played"] | false;
  m.reportedPlayed = t["rep"] | m.fullyPlayed;     // legacy: played == reported
  m.pinned       = t["pin"] | (t["fav"] | false);  // legacy "fav" -> pinned
  m.reportedPinned = t["prep"] | false;
  m.resumePosSec = t["pos"] | 0;
  m.failed       = t["failed"] | false;
  if (catImportEntry(m) >= 0) (*count)++;
  return true;
}
}  // namespace

int catImportJson(ByteSource &src) {
  initFilters();
  PeekSource ps(src);
  int count = 0;
  DsResult r = walkTopLevel(ps, "tracks", gImpFilter, impElem, nullptr, nullptr, nullptr, &count, nullptr);
  return r == DS_OK ? count : -1;
}
