#pragma once
// FW 3.7.53: tale download with Range resume and fresh signed
// URLs. Pure (no Arduino): sd_util.cpp plugs in the HTTPClient transport and
// the SD .part file, native tests (test/test_dl_resume) a scripted server.
//
// The audio bucket is private: a tale's fileUrl is a V4 signed URL (60 min)
// from the light's own signed deviceState. During one download:
//  - a stall / dropped connection / transport error / 5xx resumes from the
//    bytes already on the card with "Range: bytes=<have>-" (same URL), at most
//    limits.maxResumes times;
//  - 400 / 401 / 403 (the signed URL expired or was refused) asks the hooks
//    for a FRESH URL (signed GET /api/talelight/trackUrl) and resumes with it,
//    at most limits.maxRefresh times;
//  - 404 / 410 = the tale's audio is gone: stop.
// A 206 must start exactly at the bytes we have and keep the same total; a
// 200 to a Range request (server ignored it) restarts the file from 0.
#include <stddef.h>
#include <stdint.h>

struct DlRange { uint32_t start, end, total; };
// "bytes 100-199/1000" -> {100,199,1000}. false for anything else ("*/1000",
// "bytes 1-2/*", junk).
bool dlParseContentRange(const char *v, DlRange &r);

enum DlHttpClass : uint8_t {
  DLH_FULL,          // 200
  DLH_PARTIAL,       // 206
  DLH_URL_REFUSED,   // 400 / 401 / 403: expired / invalid signature -> fresh URL
  DLH_GONE,          // 404 / 410
  DLH_RETRY,         // < 0 (transport), 408, 429, 5xx -> resume with the same URL
  DLH_FAIL,          // anything else (incl. 416)
};
DlHttpClass dlClassifyHttp(int code);

// One HTTP GET at a time. begin() returns the HTTP code (< 0 = no response).
class DlTransport {
 public:
  virtual ~DlTransport() {}
  virtual int begin(const char *url, uint32_t rangeFrom) = 0;   // rangeFrom > 0 -> Range header
  virtual int32_t contentLength() = 0;                          // -1 unknown
  virtual bool contentRange(DlRange &r) = 0;                    // of a 206
  virtual int read(uint8_t *buf, int cap) = 0;                  // > 0 bytes, 0 none yet, < 0 closed
  virtual void end() = 0;
  virtual uint32_t nowMs() = 0;
  virtual void idle() = 0;                                       // ~2 ms wait (no data yet)
};

// The file being written (the .part on the card).
class DlSink {
 public:
  virtual ~DlSink() {}
  virtual bool restart() = 0;                     // truncate to 0
  virtual bool write(const uint8_t *p, int n) = 0;
  virtual uint32_t size() = 0;                    // bytes kept
};

class DlHooks {
 public:
  virtual ~DlHooks() {}
  virtual bool abortRequested() { return false; }
  // Called once, when the total size is first known (total < 0 = unknown):
  // false refuses the download (too big / SD full).
  virtual bool acceptSize(int32_t total) { (void)total; return true; }
  virtual void progress(uint32_t have, int32_t total) { (void)have; (void)total; }
  // A fresh URL for this tale into out (NUL-terminated). false = none.
  virtual bool freshUrl(char *out, size_t cap) { (void)out; (void)cap; return false; }
  virtual void note(const char *what, int code, uint32_t have) { (void)what; (void)code; (void)have; }
  // 3.7.59: the chunk buffer for ONE response body, when dlRun()
  // is called with buf == nullptr. Taken only after a 200/206 arrived (the TLS
  // session and its two 16 KB record buffers already exist), given back
  // before the next request (Range resume, fresh-URL request). 3.7.53-3.7.58
  // malloc'ed the 32 KB buffer BEFORE connecting; on the light the largest
  // free block after the deviceState parse is ~36 KB (ev=cat), so it took
  // that block before mbedTLS needed its two ~16.7 KB record buffers, and no
  // new tale downloaded in the field. Up to 3.7.52 the buffer
  // came after the GET, as here. nullptr / len <= 0 = none.
  virtual uint8_t *takeBuffer(int &len) { len = 0; return nullptr; }
  virtual void giveBuffer(uint8_t *buf) { (void)buf; }
};

struct DlLimits {
  uint8_t  maxResumes;      // same-URL Range resumes per download
  uint8_t  maxRefresh;      // fresh URLs per download
  uint32_t idleTimeoutMs;   // no byte for this long = stalled
  uint32_t maxBytes;        // DL_MAX_BYTES
};

enum DlEnd : uint8_t {
  DLE_OK, DLE_ABORTED, DLE_HTTP, DLE_GONE, DLE_REFUSED, DLE_WRITE, DLE_TOO_BIG,
  DLE_STALLED, DLE_BAD_RANGE,
  DLE_NO_MEM,   // 3.7.59: no chunk buffer (hooks.takeBuffer() gave none)
};
const char *dlEndName(DlEnd e);

struct DlReport {
  DlEnd    end;
  int      lastHttp;
  uint32_t bytes;       // bytes in the sink at the end
  int32_t  total;       // -1 unknown
  uint8_t  attempts;    // GETs
  uint8_t  resumes;     // same-URL resumes used
  uint8_t  refreshes;   // fresh URLs used
  uint32_t bodyMs;      // first response to last byte
};

// buf: the chunk buffer (caller-owned), or nullptr = per body from
// hooks.takeBuffer()/giveBuffer() (3.7.59, the light); urlBuf: where fresh
// URLs go (cur URL may point into it afterwards, so it must outlive the call).
DlReport dlRun(const char *url, DlTransport &t, DlSink &s, DlHooks &h, const DlLimits &lim,
               uint8_t *buf, int bufLen, char *urlBuf, size_t urlCap);
