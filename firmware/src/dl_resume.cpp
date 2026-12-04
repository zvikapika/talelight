// FW 3.7.53 (t_f8420342): see dl_resume.h. Pure; native-tested.
#include "dl_resume.h"

#include <stdlib.h>
#include <string.h>

static bool parseU32(const char *&p, uint32_t &out) {
  if (*p < '0' || *p > '9') return false;
  uint64_t v = 0;
  while (*p >= '0' && *p <= '9') {
    v = v * 10 + (uint64_t)(*p - '0');
    if (v > 0xFFFFFFFFull) return false;
    p++;
  }
  out = (uint32_t)v;
  return true;
}

bool dlParseContentRange(const char *v, DlRange &r) {
  if (!v) return false;
  while (*v == ' ') v++;
  if (strncmp(v, "bytes", 5) != 0) return false;
  v += 5;
  while (*v == ' ') v++;
  DlRange t;
  if (!parseU32(v, t.start) || *v++ != '-') return false;
  if (!parseU32(v, t.end) || *v++ != '/') return false;
  if (!parseU32(v, t.total)) return false;
  while (*v == ' ') v++;
  if (*v) return false;
  if (t.end < t.start || t.end >= t.total) return false;
  r = t;
  return true;
}

DlHttpClass dlClassifyHttp(int code) {
  if (code == 200) return DLH_FULL;
  if (code == 206) return DLH_PARTIAL;
  if (code == 400 || code == 401 || code == 403) return DLH_URL_REFUSED;
  if (code == 404 || code == 410) return DLH_GONE;
  if (code < 0 || code == 408 || code == 429 || (code >= 500 && code <= 599)) return DLH_RETRY;
  return DLH_FAIL;
}

const char *dlEndName(DlEnd e) {
  switch (e) {
    case DLE_OK: return "ok";
    case DLE_ABORTED: return "aborted";
    case DLE_HTTP: return "http";
    case DLE_GONE: return "gone";
    case DLE_REFUSED: return "refused";
    case DLE_WRITE: return "write";
    case DLE_TOO_BIG: return "too-big";
    case DLE_STALLED: return "stalled";
    case DLE_BAD_RANGE: return "bad-range";
  }
  return "?";
}

DlReport dlRun(const char *url, DlTransport &t, DlSink &s, DlHooks &h, const DlLimits &lim,
               uint8_t *buf, int bufLen, char *urlBuf, size_t urlCap) {
  DlReport rep;
  memset(&rep, 0, sizeof(rep));
  rep.total = -1;
  const char *cur = url;
  bool sizeChecked = false;
  bool timing = false;
  uint32_t t0 = 0;

  auto finish = [&](DlEnd e) {
    rep.end = e;
    rep.bytes = s.size();
    if (timing) rep.bodyMs = t.nowMs() - t0;
    return rep;
  };

  for (;;) {
    if (h.abortRequested()) return finish(DLE_ABORTED);
    const uint32_t from = s.size();
    rep.attempts++;
    const int code = t.begin(cur, from);
    rep.lastHttp = code;
    const DlHttpClass cls = dlClassifyHttp(code);

    if (cls == DLH_URL_REFUSED) {
      t.end();
      h.note("url-refused", code, from);
      if (h.abortRequested()) return finish(DLE_ABORTED);
      if (rep.refreshes < lim.maxRefresh && urlBuf && urlCap && h.freshUrl(urlBuf, urlCap) && urlBuf[0]) {
        rep.refreshes++;
        cur = urlBuf;
        h.note("fresh-url", code, from);
        continue;
      }
      return finish(DLE_HTTP);
    }
    if (cls == DLH_GONE) { t.end(); return finish(DLE_GONE); }
    if (cls == DLH_FAIL) { t.end(); return finish(DLE_HTTP); }
    if (cls == DLH_RETRY) {
      t.end();
      if (h.abortRequested()) return finish(DLE_ABORTED);
      if (rep.resumes < lim.maxResumes) { rep.resumes++; h.note("retry", code, from); continue; }
      return finish(DLE_HTTP);
    }

    // 200 or 206: work out where this body starts and the total size.
    int32_t thisTotal = -1;
    if (cls == DLH_FULL) {
      if (from > 0) {   // the server ignored the Range: start over
        if (!s.restart()) { t.end(); return finish(DLE_WRITE); }
        h.note("range-ignored", code, from);
      }
      thisTotal = t.contentLength();
    } else {
      DlRange r;
      if (from == 0 || !t.contentRange(r) || r.start != from) { t.end(); return finish(DLE_BAD_RANGE); }
      thisTotal = (int32_t)r.total;
    }
    if (!sizeChecked) {
      sizeChecked = true;
      rep.total = thisTotal;
      if (thisTotal > 0 && (uint32_t)thisTotal > lim.maxBytes) { t.end(); return finish(DLE_TOO_BIG); }
      if (!h.acceptSize(thisTotal)) { t.end(); return finish(DLE_REFUSED); }
    } else if (thisTotal != rep.total) {
      t.end();   // the object changed between two requests
      return finish(DLE_BAD_RANGE);
    }
    if (!timing) { timing = true; t0 = t.nowMs(); }

    // Body.
    bool closed = false, stalled = false;
    uint32_t lastData = t.nowMs();
    for (;;) {
      if (h.abortRequested()) { t.end(); return finish(DLE_ABORTED); }
      const int n = t.read(buf, bufLen);
      if (n > 0) {
        if (!s.write(buf, n)) { t.end(); return finish(DLE_WRITE); }
        lastData = t.nowMs();
        const uint32_t have = s.size();
        h.progress(have, rep.total);
        if (rep.total > 0 && have >= (uint32_t)rep.total) break;   // all bytes in
        if (have > lim.maxBytes) { t.end(); return finish(DLE_TOO_BIG); }
      } else if (n < 0) {
        closed = true; break;
      } else if (t.nowMs() - lastData > lim.idleTimeoutMs) {
        stalled = true; break;
      } else {
        t.idle();
      }
    }
    t.end();
    const uint32_t have = s.size();
    if (rep.total > 0 && have >= (uint32_t)rep.total) return finish(DLE_OK);
    if (rep.total <= 0) {
      // Unknown length: the server closing the connection ends the body
      // (as before 3.7.53); a stall with nothing received is a failure.
      if (closed && have > 0) return finish(DLE_OK);
      return finish(have > 0 && !stalled ? DLE_OK : DLE_STALLED);
    }
    if (h.abortRequested()) return finish(DLE_ABORTED);
    if (rep.resumes < lim.maxResumes) {
      rep.resumes++;
      h.note(stalled ? "stalled" : "closed", 0, have);
      continue;
    }
    return finish(DLE_STALLED);
  }
}
