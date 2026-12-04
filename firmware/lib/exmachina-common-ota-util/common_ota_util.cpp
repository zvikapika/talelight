#include "common_ota_util.h"
#include "common_util.h"   // DBG/DBGLN/DBGF debug macros
#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <mbedtls/base64.h>
#include <memory>

// v1.3.0 -- why this no longer calls HTTPUpdate::update():
//
// Field report (TaleLight-nextgen 3.7.6 -> 3.7.8, PCB v3): progress reached
// 99%, sat there, then "Update failed". In arduino-esp32 3.3.x, HTTPUpdate
// hands the TLS stream to Update.writeStream(), which retries a zero-byte
// readBytes() 300 times with delay(100) between tries and then aborts with
// UPDATE_ERROR_STREAM ("Stream Read Timeout"). That loop has no way to
// recover a stream that stops delivering bytes: it cannot reconnect, and it
// reports nothing beyond a generic error the caller never displayed.
// (Also: v1.2.0's client.setTimeout(60) was 60 ms, not 60 s -- core 3.x
// has no NetworkClient::setTimeout(seconds) override, so it hit
// Stream::setTimeout(ms). HTTPClient overwrote it with its own 8 s anyway.)
//
// This version owns the read loop:
//  - a stall timeout (OTA_STALL_MS with no byte at all) instead of 300 blind
//    retries;
//  - on a stall or early close, a fresh TLS connection with
//    "Range: bytes=<next>-" continues into the SAME Update session (bytes
//    already handed to Update are never re-requested), up to OTA_MAX_RESUMES
//    times. GCS answers 206 with Content-Range. A server that ignores Range
//    (200 + full body) is handled by discarding the already-written prefix;
//  - HTTP/1.0 (no keep-alive, no chunked encoding), like HTTPUpdate;
//  - MD5 check in Update.end() when the server sends one (GCS x-goog-hash
//    md5=<base64>, or HTTPUpdate's x-MD5 hex). The image's own appended
//    SHA-256 is verified by esp_ota_set_boot_partition() in any case, so a
//    badly stitched resume can never be booted;
//  - WiFi modem sleep off for the transfer (restored on failure);
//  - a structured result (otaLastResult()) so the caller can show WHY.

#ifndef OTA_STALL_MS
#define OTA_STALL_MS 15000          // no byte for this long -> resume
#endif
#ifndef OTA_MAX_RESUMES
#define OTA_MAX_RESUMES 5           // Range resumes before giving up
#endif
#ifndef OTA_TOTAL_TIMEOUT_MS
#define OTA_TOTAL_TIMEOUT_MS 300000 // hard cap on the whole update
#endif
#ifndef OTA_HTTP_TIMEOUT_MS
#define OTA_HTTP_TIMEOUT_MS 15000   // connect + header read timeout (ms)
#endif
#ifndef OTA_BUF_BYTES
#define OTA_BUF_BYTES 2048          // read chunk; Update keeps its own 4 KB sector buffer
#endif

static OtaResult s_res;

const OtaResult& otaLastResult() { return s_res; }

static const uint8_t* s_caBundle = nullptr;
static size_t s_caBundleLen = 0;
void otaSetCaBundle(const uint8_t* bundle, size_t len) {
  s_caBundle = (bundle && len) ? bundle : nullptr;
  s_caBundleLen = s_caBundle ? len : 0;
}

static void (*s_onBytes)(uint32_t got, uint32_t total) = nullptr;   // v1.5.0
void otaSetByteProgress(void (*onBytes)(uint32_t got, uint32_t total)) { s_onBytes = onBytes; }

const char* otaStageName(OtaStage stage) {
  switch (stage) {
    case OTA_STAGE_NONE:    return "none";
    case OTA_STAGE_OK:      return "ok";
    case OTA_STAGE_HTTP:    return "http";
    case OTA_STAGE_BEGIN:   return "begin";
    case OTA_STAGE_STREAM:  return "stream";
    case OTA_STAGE_WRITE:   return "write";
    case OTA_STAGE_END:     return "end";
    case OTA_STAGE_TIMEOUT: return "timeout";
  }
  return "?";
}

static void _setFail(OtaStage stage, int code, const char* msg) {
  s_res.stage = stage;
  s_res.code = code;
  strlcpy(s_res.msg, msg ? msg : "", sizeof(s_res.msg));
}

static void _heapMark() {
  uint32_t h = ESP.getFreeHeap();
  if (h < s_res.minFreeHeap) s_res.minFreeHeap = h;
}

// MD5 (32 lowercase hex chars) from the response headers, or "" if none.
static String _md5FromHeaders(HTTPClient& http) {
  String x = http.header("x-MD5");
  x.trim();
  if (x.length() == 32) return x;
  // GCS sends two "x-goog-hash" headers (crc32c=..., md5=...); HTTPClient
  // keeps only the last one, which is md5 in GCS's order. If it isn't, we
  // just skip the MD5 check (the image SHA-256 check still runs).
  String g = http.header("x-goog-hash");
  int i = g.indexOf("md5=");
  if (i < 0) return String();
  String b64 = g.substring(i + 4);
  int comma = b64.indexOf(',');
  if (comma >= 0) b64 = b64.substring(0, comma);
  b64.trim();
  uint8_t raw[16];
  size_t olen = 0;
  if (mbedtls_base64_decode(raw, sizeof(raw), &olen, (const uint8_t*)b64.c_str(), b64.length()) != 0 ||
      olen != sizeof(raw)) {
    return String();
  }
  char hex[33];
  for (int k = 0; k < 16; k++) snprintf(hex + 2 * k, 3, "%02x", raw[k]);
  return String(hex);
}

// Opens binUrl from byte `from` (0 = whole file). Returns the HTTP status, or
// HTTPClient's negative HTTPC_ERROR_* code.
static int _openAt(HTTPClient& http, WiFiClientSecure& client, const char* url, uint32_t from) {
  if (s_caBundle) client.setCACertBundle(s_caBundle, s_caBundleLen);   // v1.4.0
  else            client.setInsecure();
  client.setTimeout(OTA_HTTP_TIMEOUT_MS);   // milliseconds on core 3.x
  http.useHTTP10(true);                     // Connection: close, never chunked
  http.setReuse(false);
  http.setTimeout(OTA_HTTP_TIMEOUT_MS);
  http.setConnectTimeout(OTA_HTTP_TIMEOUT_MS);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setUserAgent("ESP32-http-Update");
  if (!http.begin(client, url)) return HTTPC_ERROR_CONNECTION_REFUSED;
  http.addHeader("Cache-Control", "no-cache");
  if (from > 0) http.addHeader("Range", String("bytes=") + String(from) + "-");
  const char* keys[] = {"x-MD5", "x-goog-hash", "Content-Range"};
  http.collectHeaders(keys, sizeof(keys) / sizeof(keys[0]));
  return http.GET();
}

// Progress dedupe state (Update keeps the callback globally, so no captures
// of locals that die when this function returns).
static void (*s_onProgress)(int pct) = nullptr;
static int s_lastPct = -1;

bool otaUpdateFromUrl(const char* binUrl, void (*onStart)(), void (*onProgress)(int pct), void (*onDone)()) {
  DBG(F("OTA: fetching firmware from: ")); DBGLN(binUrl);
  s_res = OtaResult();
  s_res.minFreeHeap = ESP.getFreeHeap();
  const uint32_t startMs = millis();

  if (onStart) onStart();

  const bool prevSleep = WiFi.getSleep();
  WiFi.setSleep(false);

  s_onProgress = onProgress;
  s_lastPct = -1;
  if (onProgress) {
    Update.onProgress([](size_t cur, size_t total) {
      int pct = total > 0 ? (int)((uint64_t)cur * 100 / total) : 0;
      if (pct != s_lastPct) {
        s_lastPct = pct;
        if (pct % 10 == 0) DBGF("OTA progress: %d%% (%u/%u bytes)\n", pct, (unsigned)cur, (unsigned)total);
        if (s_onProgress) s_onProgress(pct);
      }
    });
  }

  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[OTA_BUF_BYTES]);
  bool begun = false, fatal = false;
  uint32_t got = 0, total = 0;
  int lastResumeCode = 0;

  if (!buf) {
    _setFail(OTA_STAGE_BEGIN, 0, "no RAM for read buffer");
    fatal = true;
  }

  while (!fatal && (!begun || got < total)) {
    if (millis() - startMs > OTA_TOTAL_TIMEOUT_MS) {
      char m[48];
      snprintf(m, sizeof(m), "total timeout at %u/%u", (unsigned)got, (unsigned)total);
      _setFail(OTA_STAGE_TIMEOUT, lastResumeCode, m);
      fatal = true;
      break;
    }

    bool opened = false;
    uint32_t skip = 0;
    {
      WiFiClientSecure client;
      HTTPClient http;
      _heapMark();
      int code = _openAt(http, client, binUrl, begun ? got : 0);
      _heapMark();

      if (!begun) {
        if (code == HTTP_CODE_OK) {
          int len = http.getSize();
          if (len <= 0) {
            _setFail(OTA_STAGE_HTTP, code, "no Content-Length");
            fatal = true;
          } else if (!Update.begin((size_t)len, U_FLASH)) {
            _setFail(OTA_STAGE_BEGIN, Update.getError(), Update.errorString());
            fatal = true;
          } else {
            begun = true;
            total = (uint32_t)len;
            s_res.total = total;
            String md5 = _md5FromHeaders(http);
            if (md5.length() && Update.setMD5(md5.c_str())) s_res.md5Checked = true;
            DBGF("OTA: %u bytes, md5 %s\n", (unsigned)total, md5.length() ? md5.c_str() : "(none)");
            if (s_onProgress) { s_lastPct = 0; s_onProgress(0); }
            opened = true;
          }
        } else {
          // 4xx: the URL is wrong; retrying can't help. Connection errors
          // (<0) and 5xx get the same retry budget as a mid-stream stall.
          lastResumeCode = code;
          if (code > 0 && code < 500) {
            char m[48];
            snprintf(m, sizeof(m), "HTTP %d", code);
            _setFail(OTA_STAGE_HTTP, code, m);
            fatal = true;
          } else if (s_res.resumes >= OTA_MAX_RESUMES) {
            _setFail(OTA_STAGE_HTTP, code, code < 0 ? http.errorToString(code).c_str() : "server error");
            fatal = true;
          }
        }
      } else if (code == HTTP_CODE_PARTIAL_CONTENT) {
        String cr = http.header("Content-Range");   // "bytes <got>-<total-1>/<total>"
        String want = String("bytes ") + String(got) + "-";
        if (cr.startsWith(want)) {
          opened = true;
        } else {
          DBGF("OTA: resume got Content-Range '%s', wanted '%s...'\n", cr.c_str(), want.c_str());
          lastResumeCode = code;
        }
      } else if (code == HTTP_CODE_OK && http.getSize() == (int)total) {
        skip = got;   // server ignored Range: drop the prefix Update already has
        opened = true;
      } else {
        lastResumeCode = code;
      }

      if (opened) {
        uint32_t lastData = millis();
        while (got < total) {
          int avail = client.available();
          if (avail > 0) {
            size_t want = (size_t)avail < OTA_BUF_BYTES ? (size_t)avail : OTA_BUF_BYTES;
            if (skip) {
              if (want > skip) want = skip;
            } else if (want > total - got) {
              want = total - got;
            }
            int n = client.read(buf.get(), want);
            if (n < 0) break;               // TLS/socket error -> resume
            if (n == 0) { delay(1); continue; }
            lastData = millis();
            if (skip) { skip -= (uint32_t)n; continue; }
            if (Update.write(buf.get(), (size_t)n) != (size_t)n) {
              _setFail(OTA_STAGE_WRITE, Update.getError(), Update.errorString());
              fatal = true;
              break;
            }
            got += (uint32_t)n;
            s_res.bytes = got;
            _heapMark();
            if (s_onBytes) s_onBytes(got, total);   // v1.5.0: every chunk
          } else {
            if (millis() - lastData > OTA_STALL_MS) {
              DBGF("OTA: no data for %ums at %u/%u\n", (unsigned)OTA_STALL_MS, (unsigned)got, (unsigned)total);
              break;
            }
            if (!client.connected()) {
              DBGF("OTA: connection closed at %u/%u\n", (unsigned)got, (unsigned)total);
              break;
            }
            delay(2);
          }
        }
      }
      http.end();
    }   // client + http destroyed here: TLS context freed before any retry

    if (fatal || (begun && got >= total)) break;

    if (s_res.resumes >= OTA_MAX_RESUMES) {
      char m[48];
      snprintf(m, sizeof(m), "stalled at %u/%u", (unsigned)got, (unsigned)total);
      _setFail(begun ? OTA_STAGE_STREAM : OTA_STAGE_HTTP, lastResumeCode, m);
      fatal = true;
      break;
    }
    s_res.resumes++;
    DBGF("OTA: resume #%u from byte %u\n", (unsigned)s_res.resumes, (unsigned)got);
    delay(1000);
  }

  bool ok = false;
  if (!fatal && begun && got == total) {
    if (Update.end()) {
      ok = true;
    } else {
      _setFail(OTA_STAGE_END, Update.getError(), Update.errorString());
    }
  }
  if (!ok && begun && Update.isRunning()) Update.abort();
  Update.onProgress(nullptr);
  s_onProgress = nullptr;
  s_res.elapsedMs = millis() - startMs;

  if (ok) {
    s_res.stage = OTA_STAGE_OK;
    DBGF("OTA update verified in %lums (%u resumes, md5 %s).\n", (unsigned long)s_res.elapsedMs,
         (unsigned)s_res.resumes, s_res.md5Checked ? "checked" : "n/a");
    if (onDone) onDone();
    DBGLN(F("OTA: rebooting now."));
    ESP.restart();
    return true;   // unreachable after ESP.restart(), kept for signature clarity
  }

  WiFi.setSleep(prevSleep);
  DBGF("OTA failed after %lums: stage=%s code=%d msg=%s bytes=%u/%u resumes=%u minHeap=%u\n",
       (unsigned long)s_res.elapsedMs, otaStageName(s_res.stage), s_res.code, s_res.msg,
       (unsigned)s_res.bytes, (unsigned)s_res.total, (unsigned)s_res.resumes, (unsigned)s_res.minFreeHeap);
  return false;
}
