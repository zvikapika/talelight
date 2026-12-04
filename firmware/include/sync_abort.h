#pragma once
// FW 3.7.32: abort a BACKGROUND sync (the hourly silent one, and the 02:00
// full sync's content phase) when the user touches the pad or uses the knob,
// instead of making them wait for it to finish. Pure C++ (no Arduino), so the
// rules below run unchanged in the native tests: pio test -e native
// (test/test_sync_abort/).
//
// Who does what
//  - The input monitor task (main.cpp, core 1) calls request() when the first
//    interaction latches. ABORT_ACCEPTED -> it "kicks" the network (shuts the
//    open sockets down, stops a Wi-Fi scan) and the blink task shows the green
//    centre LED until the sync has stopped (after a short grace, so an abort
//    that is instant never blinks).
//  - The sync (loop task) calls enter() at every phase change and polls
//    requested() at its safe points; where it stops it calls stopped(), which
//    records the latency (request -> stopped).
//
// Safe points and what an abort leaves behind (the integrity rules):
//  - START / WIFI / CLOCK / REPORT: nothing of the catalog has been touched.
//    A syncPlayed POST cut off is simply resent by the next sync (the tales'
//    "reported" flags are only set after a 200).
//  - MANIFEST: the streaming parser is fed through AbortableSource, which
//    ends the body at once -> DS_JSON_ERROR -> the 3.7.11 never-prune path:
//    no prune, settings NOT applied (syncMayApplySettings()), tales merged so
//    far keep their metadata, new ones stay hidden until their file is down.
//  - SETTINGS / PRUNE / COMMIT: short, atomic steps (NVS + a tmp+rename file
//    write; one pass over rec.bin; a mirror write + fsync). An abort during
//    them is honoured right after the step.
//  - DOWNLOAD: the transfer is cut between two chunks; the .part file is
//    deleted (there is no resume logic, so nothing partial is ever kept) and
//    the tale's record is left as it was (hidden, pending) -- it is NOT marked
//    failed. BETWEEN: before the next file starts. Tales completed before the
//    abort are in the catalog (renamed .part -> .mp3, then catSetFileState()).
//  - After the content is complete (catalog committed) only the remote-log
//    upload is left: an abort there skips the rest of it (records stay in the
//    RTC ring) and the sync COUNTS AS DONE.
//  - FIRMWARE (check / OTA): never aborted -- request() refuses it. Background
//    syncs never run the firmware check, so this only guards the rule.
// An aborted sync counts as NOT done (countsAsDone()): the caller doesn't
// stamp rtcSyncTryTs / rtcFullSyncTryTs, so the next plan retries it.
#include <stdint.h>
#include <stddef.h>
#include "catalog_json.h"   // ByteSource, DsResult
#include "catalog_store.h"  // TrackMeta, catPending*, catSetFileState

enum SyncPhase : uint8_t {
  SPH_IDLE = 0,    // no sync running (request -> ABORT_NOT_NEEDED)
  SPH_START,       // sync entered, nothing done yet
  SPH_WIFI,        // connecting (scan / association / lease probe)
  SPH_CLOCK,       // SNTP wait + device key
  SPH_REPORT,      // syncPlayed POST(s)
  SPH_MANIFEST,    // deviceState GET + streaming parse into the catalog
  SPH_SETTINGS,    // applying the owner settings from the manifest (atomic)
  SPH_PRUNE,       // removing tales the server no longer lists (atomic)
  SPH_DOWNLOAD,    // a tale transfer in progress
  SPH_BETWEEN,     // between two tale downloads
  SPH_COMMIT,      // catalog commit (atomic)
  SPH_RLOG,        // content complete; remote-log upload
  SPH_FIRMWARE,    // firmware check / OTA -- never aborted
  SPH_END,         // sync over (Wi-Fi off, calibration): nothing left to abort
  SPH_COUNT
};

const char *syncPhaseName(uint8_t p);

enum AbortReq : uint8_t {
  ABORT_ACCEPTED = 0,   // the sync will stop at its next safe point
  ABORT_NOT_NEEDED,     // nothing (left) to abort: wake right away
  ABORT_REFUSED,        // not abortable (interactive sync, or the firmware phase)
  ABORT_ALREADY,        // a request was already accepted
};

class SyncAbort {
 public:
  // abortable = a background sync (the user didn't ask for it). Interactive
  // syncs (hold-to-sync, cold boot, post-OTA) are never aborted.
  void begin(bool abortable);
  void reset() { begin(false); _phase = SPH_IDLE; }
  void enter(SyncPhase p) {
    const bool changed = _phase != p;
    _phase = p; if (p > _reached) _reached = p;
    if (changed && _hook) _hook((uint8_t)p);   // 3.7.33: phase steps are touch state changes
  }
  // 3.7.33: called on every phase change (nullptr = none; kept across begin()).
  void setPhaseHook(void (*fn)(uint8_t phase)) { _hook = fn; }
  bool abortable() const { return _abortable; }
  SyncPhase phase() const { return (SyncPhase)_phase; }
  // Highest phase reached (diagnostics).
  SyncPhase reached() const { return (SyncPhase)_reached; }
  // Any task. nowMs = millis().
  AbortReq request(uint32_t nowMs);
  // The sync polls this at its safe points.
  bool requested() const { return _requested; }
  // The sync stopped at a safe point because of the request.
  void stopped(uint32_t nowMs);
  bool aborted() const { return _stopped; }
  SyncPhase requestPhase() const { return (SyncPhase)_reqPhase; }
  SyncPhase stopPhase() const { return (SyncPhase)_stopPhase; }
  uint32_t requestMs() const { return _reqMs; }
  uint32_t latencyMs() const { return _stopped ? _stopMs - _reqMs : 0; }
  // The content sync finished (catalog committed after the last download);
  // an abort after this only skips the remote-log upload.
  void markContentComplete() { _contentDone = true; }
  bool contentComplete() const { return _contentDone; }
  // false -> don't stamp the sync-attempt time: the plan retries it.
  bool countsAsDone() const { return !_stopped || _contentDone; }

 private:
  volatile uint8_t  _phase = SPH_IDLE, _reached = SPH_IDLE, _reqPhase = SPH_IDLE, _stopPhase = SPH_IDLE;
  volatile bool     _abortable = false, _requested = false, _stopped = false, _contentDone = false;
  volatile uint32_t _reqMs = 0, _stopMs = 0;
  void (*_hook)(uint8_t) = nullptr;
};

// What the sync may do with the manifest it got. Settings come only from a
// response that arrived completely (DS_OK, or a complete body without a
// tracks array -- the 3.7.20 rule); pruning only from a complete DS_OK; and
// neither once the sync is being aborted.
bool syncMayApplySettings(DsResult r, bool parsed, bool abortRequested);
bool syncMayPrune(DsResult r, bool parsed, bool abortRequested);

// The deviceState body, ended at once (read() -> -1) when an abort is
// requested: the parser then reports DS_JSON_ERROR (never prunes).
class AbortableSource : public ByteSource {
 public:
  AbortableSource(ByteSource &in, const SyncAbort *ab) : in_(in), ab_(ab) {}
  int read() override;
  size_t readBytes(char *b, size_t n) override;
  bool cut() const { return cut_; }
 private:
  ByteSource &in_;
  const SyncAbort *ab_;
  bool cut_ = false;
};

// ── Pending downloads (the loop of pollAndSyncCore()) ──────────────────────
enum DlOutcome : uint8_t {
  DLO_OK = 0,     // complete, renamed to the real .mp3
  DLO_FAILED,     // failed (network/size/rename): tale hidden + marked failed, retried next sync
  DLO_SD_FULL,    // no room: this and the remaining tales are skipped (stay pending)
  DLO_ABORTED,    // cut by an abort between two chunks: .part deleted, record untouched
};
typedef DlOutcome (*CatDownloadFn)(int slot, const TrackMeta &m, const char *url, void *ctx);

struct CatDlResult {
  uint16_t ok, failed, skippedUrl, skippedFull;
  bool sdFull, aborted;
};

// Walks the pending list (catPendingOpen() must have returned true) and
// downloads each tale through fn. Checks the abort between files (phase
// SPH_BETWEEN) and hands fn the transfer (phase SPH_DOWNLOAD); stops at the
// first DLO_ABORTED or when an abort is requested between files. Only a
// DLO_OK tale is made visible (catSetFileState(slot, true, false)).
CatDlResult catDownloadPending(CatDownloadFn fn, void *ctx, SyncAbort *ab, char *urlBuf, size_t urlCap);
