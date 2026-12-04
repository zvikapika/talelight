#pragma once

// ota_util — project-agnostic OTA firmware update from a URL.
// The library does NOT decide *whether* to update or talk to any check-API:
// the caller fetches its own "is there an update / what URL" answer and passes
// the binary URL here. Reboots automatically on a successful update.

#include <Arduino.h>

// Download and apply a firmware image from binUrl. The TLS certificate is
// verified against the CA bundle set with otaSetCaBundle() (v1.4.0); without
// one it is NOT verified (setInsecure, the behaviour of every older version).
// onStart (if provided) is called once, just before the update begins (e.g.
// to show a "flashing" UI cue). onProgress (if provided) is called with the
// download's percent complete (0-100) each time the percentage actually
// changes -- deduplicated internally so callers never have to track "did the
// percent change since last call" themselves; the callback fires at most
// once per distinct percentage, not once per raw byte-chunk event. Typical
// use: drive a per-percent LED/OLED progress cue.
// onDone (if provided) is called once, only on a fully successful update,
// AFTER the download+flash-write+verification all complete but BEFORE the
// reboot -- e.g. to play a distinct "done, restarting" cue (a fade to solid,
// a confirmation tone) that's visually/audibly different from whatever
// onProgress was showing during the transfer. The library still performs
// the reboot itself once onDone returns; callers never call ESP.restart()
// themselves for this path.
// Returns true if an update was applied (device then reboots); false otherwise.
// On false, otaLastResult() says why.
//
// v1.3.0: no longer goes through HTTPUpdate. The transfer is an explicit read
// loop with a stall timeout (OTA_STALL_MS without a single byte). When the
// stream stalls or closes early it resumes from the next byte on a fresh
// connection with an HTTP Range request (up to OTA_MAX_RESUMES times) instead
// of failing. When the server sends an MD5 (GCS "x-goog-hash: md5=..." or
// "x-MD5"), Update.end() verifies it. See common_ota_util.cpp for why.
bool otaUpdateFromUrl(const char* binUrl, void (*onStart)() = nullptr,
                       void (*onProgress)(int pct) = nullptr,
                       void (*onDone)() = nullptr);

// v1.4.0: verify the firmware server's certificate against an ESP-IDF x509
// CA bundle (the binary format of esp-idf's gen_crt_bundle.py: u16 count, then
// per cert u16 name_len, u16 key_len, subject DER, SubjectPublicKeyInfo DER,
// sorted by subject). The buffer must stay valid for the program's lifetime.
// nullptr / 0 = no verification (setInsecure), the default.
// esp_crt_bundle_set() is process-wide, so every client in one firmware that
// uses a bundle should pass the SAME bundle.
void otaSetCaBundle(const uint8_t* bundle, size_t len);

// v1.5.0: byte-level progress. When set, onBytes(got, total) is called after
// EVERY chunk handed to Update during otaUpdateFromUrl() (one call per read,
// at most OTA_BUF_BYTES each -- many calls per percent), in addition to the
// per-percent onProgress above, which is unchanged. got = image bytes
// received so far, total = image size. Use it for animations that must move
// on sub-percent progress; throttle in the callback (it runs inside the read
// loop, so keep it short). nullptr (the default) = off. Stays set for later
// updates, like otaSetCaBundle().
void otaSetByteProgress(void (*onBytes)(uint32_t got, uint32_t total));

// Which step of otaUpdateFromUrl() produced the last result.
enum OtaStage : uint8_t {
  OTA_STAGE_NONE = 0,   // never ran
  OTA_STAGE_OK,         // update applied (only observable if the reboot is skipped)
  OTA_STAGE_HTTP,       // connect / HTTP status / missing Content-Length
  OTA_STAGE_BEGIN,      // Update.begin() refused (size / partition)
  OTA_STAGE_STREAM,     // bytes stopped arriving and every resume failed
  OTA_STAGE_WRITE,      // Update.write() failed (flash erase/write)
  OTA_STAGE_END,        // Update.end() failed (MD5 / image verify / activate)
  OTA_STAGE_TIMEOUT,    // whole update exceeded OTA_TOTAL_TIMEOUT_MS
};

struct OtaResult {
  OtaStage stage = OTA_STAGE_NONE;
  // HTTP stage: the HTTP status, or HTTPClient's negative HTTPC_ERROR_* code.
  // BEGIN/WRITE/END stages: Update.getError() (UPDATE_ERROR_*).
  // STREAM/TIMEOUT stages: the HTTP status of the last failed resume, or 0.
  int      code = 0;
  char     msg[48] = "";       // human-readable error, e.g. Update.errorString()
  uint32_t bytes = 0;          // body bytes received and handed to Update
  uint32_t total = 0;          // image size (Content-Length of the first response)
  uint8_t  resumes = 0;        // Range resumes performed
  bool     md5Checked = false; // true when an MD5 from the server was set for end()
  uint32_t elapsedMs = 0;
  uint32_t minFreeHeap = 0;    // lowest free heap seen during the transfer
};

// Result of the most recent otaUpdateFromUrl() call (stage NONE if none).
const OtaResult& otaLastResult();

// Short stage name for logs/screens: "none", "ok", "http", "begin",
// "stream", "write", "end", "timeout".
const char* otaStageName(OtaStage stage);
