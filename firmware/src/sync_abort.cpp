// FW 3.7.32: aborting a background sync on user input -- see sync_abort.h.
#include "sync_abort.h"

const char *syncPhaseName(uint8_t p) {
  static const char *const k[SPH_COUNT] = {"idle",     "start",    "wifi",     "clock",  "report",
                                           "manifest", "settings", "prune",    "download", "between",
                                           "commit",   "rlog",     "firmware", "end"};
  return p < SPH_COUNT ? k[p] : "?";
}

void SyncAbort::begin(bool abortable) {
  _requested = false;
  _stopped = false;
  _contentDone = false;
  _reqPhase = _stopPhase = SPH_IDLE;
  _reqMs = _stopMs = 0;
  _abortable = abortable;
  _phase = _reached = SPH_START;
}

AbortReq SyncAbort::request(uint32_t nowMs) {
  if (_requested) return ABORT_ALREADY;
  const uint8_t p = _phase;
  if (p == SPH_IDLE || p == SPH_END) return ABORT_NOT_NEEDED;
  if (!_abortable || p == SPH_FIRMWARE) return ABORT_REFUSED;
  _reqPhase = p;
  _reqMs = nowMs;
  _requested = true;   // last: the sync may act on it from here on
  return ABORT_ACCEPTED;
}

void SyncAbort::stopped(uint32_t nowMs) {
  if (!_requested || _stopped) return;
  _stopPhase = _phase;
  _stopMs = nowMs;
  _stopped = true;
}

bool syncMayApplySettings(DsResult r, bool parsed, bool abortRequested) {
  return parsed && !abortRequested && (r == DS_OK || r == DS_NO_TRACKS);
}

bool syncMayPrune(DsResult r, bool parsed, bool abortRequested) {
  return parsed && !abortRequested && r == DS_OK;
}

int AbortableSource::read() {
  if (cut_) return -1;
  if (ab_ && ab_->requested()) { cut_ = true; return -1; }
  return in_.read();
}

size_t AbortableSource::readBytes(char *b, size_t n) {
  size_t k = 0;
  while (k < n) {
    int c = read();
    if (c < 0) break;
    b[k++] = (char)c;
  }
  return k;
}

CatDlResult catDownloadPending(CatDownloadFn fn, void *ctx, SyncAbort *ab, char *urlBuf, size_t urlCap) {
  CatDlResult r = {0, 0, 0, 0, false, false};
  int slot;
  for (;;) {
    if (ab) ab->enter(SPH_BETWEEN);
    if (ab && ab->requested()) { r.aborted = true; break; }   // before the next file starts
    if (!catPendingNext(slot, urlBuf, urlCap)) break;
    TrackMeta m;
    if (!catGet(slot, m)) continue;
    if (!urlBuf[0]) { r.skippedUrl++; continue; }   // fileUrl too long for the buffer
    if (r.sdFull) { r.skippedFull++; continue; }    // stays hidden, retried once there is room
    if (ab) ab->enter(SPH_DOWNLOAD);
    const DlOutcome o = fn(slot, m, urlBuf, ctx);
    if (o == DLO_OK) {
      catSetFileState(slot, true, false);
      r.ok++;
    } else if (o == DLO_FAILED) {
      catSetFileState(slot, false, true);
      r.failed++;
    } else if (o == DLO_SD_FULL) {
      r.sdFull = true;
      r.skippedFull++;
    } else {   // DLO_ABORTED: nothing written to the catalog; the .part is gone
      r.aborted = true;
      break;
    }
  }
  if (ab) ab->enter(SPH_BETWEEN);
  return r;
}
