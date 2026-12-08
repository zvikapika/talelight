#pragma once
// catalog_json -- streaming JSON for the SD catalog (FW 3.7.20).
//
// deviceState used to be read whole into a String (~380 B per tale) and
// parsed into a 16 KB DynamicJsonDocument sized for 64 tales. Here the HTTP
// body is consumed byte by byte: a tiny tokenizer walks the top-level object
// and the "tracks" array, and ArduinoJson deserializes ONE array element at a
// time into a fixed 2 KB document (filtered to the 7 fields the device uses).
// RAM is the same for 1 tale or 5000.
//
// Never-prune rule (3.7.11): only a body that parses completely -- top-level
// object closed, "tracks" present and an array, every element well-formed --
// returns DS_OK. Anything else is DS_JSON_ERROR / DS_NO_TRACKS and the caller
// must not prune.
//
// Platform-neutral (ArduinoJson only): the native tests feed it from memory.
#include <stdint.h>
#include <stddef.h>
#include "catalog_store.h"

class ByteSource {
 public:
  virtual ~ByteSource() {}
  virtual int    read() = 0;                          // next byte or -1
  virtual size_t readBytes(char *buf, size_t n) = 0;  // ArduinoJson's reader API
};

// In-memory source (tests, small files).
class MemSource : public ByteSource {
 public:
  MemSource(const char *p, size_t n) : p_(p), n_(n) {}
  int read() override { return i_ < n_ ? (uint8_t)p_[i_++] : -1; }
  size_t readBytes(char *b, size_t n) override {
    size_t k = 0;
    while (k < n && i_ < n_) b[k++] = p_[i_++];
    return k;
  }
 private:
  const char *p_; size_t n_, i_ = 0;
};

// Source over a CatIo handle (catalog.json import on the device + in tests).
class CatFileSource : public ByteSource {
 public:
  CatFileSource(CatIo *io, uint8_t h) : io_(io), h_(h), size_(io->size(h)) {}
  int read() override;
  size_t readBytes(char *b, size_t n) override;
 private:
  bool fill();
  CatIo *io_; uint8_t h_; uint32_t size_, off_ = 0;
  char buf_[256]; uint16_t len_ = 0, pos_ = 0;
};

enum DsResult : uint8_t { DS_OK = 0, DS_JSON_ERROR, DS_NO_TRACKS };

struct DsConfig {
  bool present;
  bool hasBrightness, hasVolume, hasOledTimeout, hasSleepTimeout;
  int  brightnessPct, volumePct, oledTimeoutSec, sleepTimeoutSec;
  bool hasTouchSensitivity;   // 3.7.24 legacy level 1..9 (older servers; the 3.7.25 server sends it for 3.7.24 lights)
  int  touchSensitivity;
  bool   hasPressDropPct;     // 3.7.25: config.touchPressDropPct is a number (null/absent = false)
  double pressDropPct;        // % of the untouched baseline (device_config.h dsConfigPressDropX10())
  // 3.7.34: touch input (device_config.h dsConfigInputCfg()); has* = the key
  // was there with a usable value.
  bool hasTouchInput, touchInputDigital;          // "touchInput": "capacitive" | "digital"
  bool hasActiveLevel, activeHigh;                // "digitalActiveLevel": "high" | "low"
  bool hasDebounce;   int debounceMs;             // "digitalDebounceMs": number
  // 3.7.40: "screenRotation": 0 | 180 (screen_rot.h); anything else = absent.
  bool hasScreenRotation, screenRot180;
  // 3.7.55: "ampGainDb": 20 | 13 (amp_gain.h); anything else = absent.
  bool hasAmpGain, ampGain13;
  // 3.7.62: "chargeSense": true | false (charge_state.h); anything else = absent.
  bool hasChargeSense, chargeSense;
  // 3.7.63: "boardRev": "le43" | "v44" | "v45" (board_rev.h; uint8_t BoardRev);
  // anything else = absent. When present it wins over ampGainDb / chargeSense.
  bool hasBoardRev; uint8_t boardRev;
};

struct DsStats {
  uint32_t bytes;          // body bytes consumed
  uint16_t elements;       // array elements seen
  uint16_t maxDocBytes;    // largest per-element ArduinoJson pool use
  uint8_t  errorCode;      // ArduinoJson DeserializationError::Code of a failed element (0 none)
};

typedef void (*DsTrackFn)(const SrvTrack &t, void *ctx);

// Parse a deviceState body. Calls fn for every element of "tracks" (also
// ones without trackId/fileUrl -- catSyncUpsert decides) and fills cfg from
// the "config" object.
DsResult dsParseStream(ByteSource &src, DsConfig &cfg, DsTrackFn fn, void *ctx, DsStats *st);

// Import a 3.7.19 catalog.json (or our own mirror) through catImportEntry().
// Returns the number of entries imported, or -1 if the file is malformed
// (entries parsed before the error stay imported).
int catImportJson(ByteSource &src);
