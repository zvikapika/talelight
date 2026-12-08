// Host-side tests for FW 3.7.53: tale download with Range resume
// and fresh signed URLs (src/dl_resume.cpp), plus "a deviceState with signed
// URLs fits the streaming parser" (src/catalog_json.cpp).
//   pio test -e native -f test_dl_resume
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "dl_resume.h"
#include "catalog_json.h"
#include "constants.h"

// ── a scripted server ───────────────────────────────────────────────────────
// Each GET takes the next step. kind: what the server does with the body.
enum StepKind { ST_OK, ST_STALL_AT, ST_CLOSE_AT, ST_STATUS, ST_IGNORE_RANGE, ST_BAD_START, ST_OTHER_TOTAL };
struct Step { StepKind kind; int code; uint32_t at; };   // at: absolute byte offset where a stall / close happens

struct FakeServer : public DlTransport {
  std::vector<uint8_t> data;
  std::vector<Step> steps;
  size_t next = 0;
  // per request
  std::vector<std::string> urls;
  std::vector<uint32_t> froms;
  int code = 0;
  uint32_t pos = 0, stopAt = 0, rangeStart = 0;
  bool stall = false, closeAtStop = false, open = false;
  int32_t reportTotal = 0;
  uint32_t now = 0;
  int ends = 0;
  // validity of URLs: anything containing "expired" gets 403
  int begin(const char *url, uint32_t from) override {
    urls.push_back(url); froms.push_back(from);
    if (strstr(url, "expired")) { code = 403; return code; }
    Step s = next < steps.size() ? steps[next++] : Step{ST_OK, 0, 0};
    reportTotal = (int32_t)data.size();
    stall = closeAtStop = false;
    stopAt = (uint32_t)data.size();
    if (s.kind == ST_STATUS) { code = s.code; return code; }
    if (s.kind == ST_IGNORE_RANGE || from == 0) { code = 200; pos = 0; }
    else { code = 206; pos = from; }
    rangeStart = pos;
    if (s.kind == ST_BAD_START) rangeStart = pos + 7;
    if (s.kind == ST_OTHER_TOTAL) reportTotal = (int32_t)data.size() + 1;
    if (s.kind == ST_STALL_AT) { stall = true; stopAt = s.at; }
    if (s.kind == ST_CLOSE_AT) { closeAtStop = true; stopAt = s.at; }
    open = true;
    return code;
  }
  int32_t contentLength() override { return code == 200 ? reportTotal : (int32_t)(data.size() - pos); }
  bool contentRange(DlRange &r) override {
    if (code != 206) return false;
    char h[64];
    snprintf(h, sizeof(h), "bytes %u-%u/%d", rangeStart, (unsigned)data.size() - 1, reportTotal);
    return dlParseContentRange(h, r);
  }
  int read(uint8_t *buf, int cap) override {
    if (!open) return -1;
    if (pos >= stopAt) return closeAtStop || pos >= data.size() ? -1 : 0;   // stall: no data, still open
    int n = (int)std::min<uint32_t>((uint32_t)cap, stopAt - pos);
    n = std::min(n, 1000);
    memcpy(buf, &data[pos], n);
    pos += n;
    return n;
  }
  void end() override { open = false; ends++; }
  uint32_t nowMs() override { return now; }
  void idle() override { now += 2; }
};

struct MemSink : public DlSink {
  std::vector<uint8_t> f;
  int restarts = 0;
  bool failWrites = false;
  bool restart() override { f.clear(); restarts++; return true; }
  bool write(const uint8_t *p, int n) override { if (failWrites) return false; f.insert(f.end(), p, p + n); return true; }
  uint32_t size() override { return (uint32_t)f.size(); }
};

struct Hooks : public DlHooks {
  std::vector<std::string> fresh = {"https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=fresh1",
                                    "https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=fresh2"};
  size_t freshUsed = 0;
  int freshCalls = 0;
  bool accept = true;
  int32_t acceptedTotal = -2;
  int abortAfterProgress = -1, progressCalls = 0;
  bool abortRequested() override { return abortAfterProgress >= 0 && progressCalls >= abortAfterProgress; }
  bool acceptSize(int32_t total) override { acceptedTotal = total; return accept; }
  void progress(uint32_t, int32_t) override { progressCalls++; }
  bool freshUrl(char *out, size_t cap) override {
    freshCalls++;
    if (freshUsed >= fresh.size()) return false;
    snprintf(out, cap, "%s", fresh[freshUsed++].c_str());
    return true;
  }
};

static FakeServer srv;
static MemSink sink;
static Hooks hooks;
static uint8_t buf[4096];
static char urlBuf[DL_URL_MAX];
static const DlLimits LIM = {DL_MAX_RESUMES, DL_MAX_URL_REFRESH, 15000, 64u * 1024 * 1024};

static void reset(uint32_t size, std::vector<Step> steps) {
  srv = FakeServer();
  srv.data.resize(size);
  for (uint32_t i = 0; i < size; i++) srv.data[i] = (uint8_t)((i * 2654435761u) >> 13);
  srv.steps = steps;
  sink = MemSink();
  hooks = Hooks();
  memset(urlBuf, 0, sizeof(urlBuf));
}
static DlReport run(const char *url = "https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=first") {
  return dlRun(url, srv, sink, hooks, LIM, buf, sizeof(buf), urlBuf, sizeof(urlBuf));
}
static bool sameBytes() { return sink.f == srv.data; }

void setUp() {}
void tearDown() {}

// ── pure helpers ────────────────────────────────────────────────────────────
static void test_content_range_parse() {
  DlRange r;
  TEST_ASSERT_TRUE(dlParseContentRange("bytes 100-199/1000", r));
  TEST_ASSERT_EQUAL_UINT32(100, r.start); TEST_ASSERT_EQUAL_UINT32(199, r.end); TEST_ASSERT_EQUAL_UINT32(1000, r.total);
  TEST_ASSERT_TRUE(dlParseContentRange("bytes 0-46137343/46137344", r));
  TEST_ASSERT_EQUAL_UINT32(46137344, r.total);
  TEST_ASSERT_FALSE(dlParseContentRange("bytes */1000", r));
  TEST_ASSERT_FALSE(dlParseContentRange("bytes 1-2/*", r));
  TEST_ASSERT_FALSE(dlParseContentRange("bytes 5-4/10", r));
  TEST_ASSERT_FALSE(dlParseContentRange("bytes 0-10/10", r));
  TEST_ASSERT_FALSE(dlParseContentRange("items 0-1/2", r));
  TEST_ASSERT_FALSE(dlParseContentRange("", r));
  TEST_ASSERT_FALSE(dlParseContentRange(nullptr, r));
  TEST_ASSERT_FALSE(dlParseContentRange("bytes 0-1/99999999999", r));
}

static void test_classify() {
  TEST_ASSERT_EQUAL(DLH_FULL, dlClassifyHttp(200));
  TEST_ASSERT_EQUAL(DLH_PARTIAL, dlClassifyHttp(206));
  TEST_ASSERT_EQUAL(DLH_URL_REFUSED, dlClassifyHttp(403));
  TEST_ASSERT_EQUAL(DLH_URL_REFUSED, dlClassifyHttp(400));   // GCS ExpiredToken can be 400
  TEST_ASSERT_EQUAL(DLH_URL_REFUSED, dlClassifyHttp(401));
  TEST_ASSERT_EQUAL(DLH_GONE, dlClassifyHttp(404));
  TEST_ASSERT_EQUAL(DLH_GONE, dlClassifyHttp(410));
  TEST_ASSERT_EQUAL(DLH_RETRY, dlClassifyHttp(-1));
  TEST_ASSERT_EQUAL(DLH_RETRY, dlClassifyHttp(503));
  TEST_ASSERT_EQUAL(DLH_RETRY, dlClassifyHttp(429));
  TEST_ASSERT_EQUAL(DLH_FAIL, dlClassifyHttp(416));
  TEST_ASSERT_EQUAL(DLH_FAIL, dlClassifyHttp(302));   // downloads don't follow redirects
}

// ── download scenarios ──────────────────────────────────────────────────────
static void test_plain_200() {
  reset(100000, {{ST_OK, 0, 0}});
  DlReport r = run();
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_TRUE(sameBytes());
  TEST_ASSERT_EQUAL(1, r.attempts);
  TEST_ASSERT_EQUAL(0, r.resumes);
  TEST_ASSERT_EQUAL(100000, hooks.acceptedTotal);
}

static void test_stall_then_range_resume() {
  reset(300000, {{ST_STALL_AT, 0, 120000}, {ST_OK, 0, 0}});
  DlReport r = run();
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_TRUE(sameBytes());
  TEST_ASSERT_EQUAL(1, r.resumes);
  TEST_ASSERT_EQUAL(2, (int)srv.froms.size());
  TEST_ASSERT_EQUAL_UINT32(120000, srv.froms[1]);   // "Range: bytes=120000-"
  TEST_ASSERT_EQUAL_STRING(srv.urls[0].c_str(), srv.urls[1].c_str());   // same URL
}

// The case the task names: the signed URL expires mid-download -> the resume
// is refused (403) -> a fresh URL -> Range resume from the bytes kept.
static void test_403_mid_download_fresh_url_and_resume() {
  // The first GET is served but the connection drops at 400000; by then the
  // signed URL has expired, so the same-URL resume gets 403.
  reset(700000, {{ST_CLOSE_AT, 0, 400000}, {ST_OK, 0, 0}});
  static char oldUrl[128];
  snprintf(oldUrl, sizeof(oldUrl), "%s", "https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=first");
  // A transport that answers 403 for the OLD url after its first use.
  struct Wrap : public DlTransport {
    FakeServer *s; int uses = 0;
    int begin(const char *u, uint32_t from) override {
      if (strstr(u, "Signature=first") && uses++ > 0) { s->urls.push_back(u); s->froms.push_back(from); return 403; }
      return s->begin(u, from);
    }
    int32_t contentLength() override { return s->contentLength(); }
    bool contentRange(DlRange &r) override { return s->contentRange(r); }
    int read(uint8_t *b, int c) override { return s->read(b, c); }
    void end() override { s->end(); }
    uint32_t nowMs() override { return s->nowMs(); }
    void idle() override { s->idle(); }
  } w;
  w.s = &srv;
  DlReport r2 = dlRun(oldUrl, w, sink, hooks, LIM, buf, sizeof(buf), urlBuf, sizeof(urlBuf));
  TEST_ASSERT_EQUAL(DLE_OK, r2.end);
  TEST_ASSERT_TRUE(sameBytes());
  TEST_ASSERT_EQUAL(1, r2.refreshes);
  TEST_ASSERT_EQUAL(1, r2.resumes);
  TEST_ASSERT_EQUAL(1, hooks.freshCalls);
  // GETs: first (0), old URL again (400000) -> 403, fresh URL (400000) -> 206
  TEST_ASSERT_EQUAL(3, (int)srv.urls.size());
  TEST_ASSERT_EQUAL_UINT32(400000, srv.froms[1]);
  TEST_ASSERT_EQUAL_UINT32(400000, srv.froms[2]);
  TEST_ASSERT_TRUE(strstr(srv.urls[2].c_str(), "fresh1") != nullptr);
  TEST_ASSERT_EQUAL(0, sink.restarts);
}

static void test_403_at_start_fresh_url() {
  reset(50000, {{ST_OK, 0, 0}});
  DlReport r = run("https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=expired");
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_TRUE(sameBytes());
  TEST_ASSERT_EQUAL(1, r.refreshes);
  TEST_ASSERT_EQUAL_UINT32(0, srv.froms[1]);
}

static void test_refresh_budget_and_failure() {
  reset(50000, {});
  hooks.fresh = {"https://x/expired1", "https://x/expired2", "https://x/ok"};
  DlReport r = run("https://x/expired0");
  TEST_ASSERT_EQUAL(DLE_HTTP, r.end);
  TEST_ASSERT_EQUAL(403, r.lastHttp);
  TEST_ASSERT_EQUAL(DL_MAX_URL_REFRESH, r.refreshes);
  TEST_ASSERT_EQUAL(1 + DL_MAX_URL_REFRESH, r.attempts);
  // trackUrl itself failing (offline / tale deleted meanwhile)
  reset(50000, {});
  hooks.fresh = {};
  r = run("https://x/expired0");
  TEST_ASSERT_EQUAL(DLE_HTTP, r.end);
  TEST_ASSERT_EQUAL(1, hooks.freshCalls);
  TEST_ASSERT_EQUAL(0, r.refreshes);
}

static void test_gone_and_other_status() {
  reset(1000, {{ST_STATUS, 404, 0}});
  TEST_ASSERT_EQUAL(DLE_GONE, run().end);
  reset(1000, {{ST_STATUS, 416, 0}});
  TEST_ASSERT_EQUAL(DLE_HTTP, run().end);
  reset(1000, {{ST_STATUS, 503, 0}, {ST_STATUS, -1, 0}, {ST_OK, 0, 0}});
  DlReport r = run();
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_EQUAL(2, r.resumes);
  TEST_ASSERT_TRUE(sameBytes());
}

static void test_range_answers_checked() {
  // server ignores the Range (200 again): start over, content still exact
  reset(200000, {{ST_STALL_AT, 0, 50000}, {ST_IGNORE_RANGE, 0, 0}});
  DlReport r = run();
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_EQUAL(1, sink.restarts);
  TEST_ASSERT_TRUE(sameBytes());
  // a 206 that starts somewhere else: refuse (never splice wrong bytes)
  reset(200000, {{ST_STALL_AT, 0, 50000}, {ST_BAD_START, 0, 0}});
  TEST_ASSERT_EQUAL(DLE_BAD_RANGE, run().end);
  // the object changed size between two requests
  reset(200000, {{ST_STALL_AT, 0, 50000}, {ST_OTHER_TOTAL, 0, 0}});
  TEST_ASSERT_EQUAL(DLE_BAD_RANGE, run().end);
}

static void test_limits_abort_write() {
  reset(1000, {{ST_OK, 0, 0}});
  hooks.accept = false;   // SD full
  TEST_ASSERT_EQUAL(DLE_REFUSED, run().end);
  TEST_ASSERT_EQUAL_UINT32(0, sink.size());
  DlLimits small = LIM; small.maxBytes = 999;
  reset(1000, {{ST_OK, 0, 0}});
  TEST_ASSERT_EQUAL(DLE_TOO_BIG, dlRun("https://x/a", srv, sink, hooks, small, buf, sizeof(buf), urlBuf, sizeof(urlBuf)).end);
  reset(100000, {{ST_OK, 0, 0}});
  hooks.abortAfterProgress = 3;
  TEST_ASSERT_EQUAL(DLE_ABORTED, run().end);
  reset(100000, {{ST_OK, 0, 0}});
  sink.failWrites = true;
  TEST_ASSERT_EQUAL(DLE_WRITE, run().end);
  // resumes exhausted: every request stalls a bit further
  std::vector<Step> st;
  for (int i = 0; i <= DL_MAX_RESUMES; i++) st.push_back({ST_STALL_AT, 0, (uint32_t)(10000 * (i + 1))});
  reset(500000, st);
  DlReport r = run();
  TEST_ASSERT_EQUAL(DLE_STALLED, r.end);
  TEST_ASSERT_EQUAL(DL_MAX_RESUMES, r.resumes);
  TEST_ASSERT_EQUAL(1 + DL_MAX_RESUMES, r.attempts);
}

// ── a deviceState with signed URLs fits the light ───────────────────────────
// A real V4 URL (same shape and lengths as the one signed by the functions'
// service account; signature = 512 hex chars).
static std::string signedUrl(const char *dev, const char *trk) {
  std::string sig(512, 'a');
  return std::string("https://storage.googleapis.com/<project-id>-talelight-audio/") + dev + "/" + trk +
         ".mp3?X-Goog-Algorithm=GOOG4-RSA-SHA256&X-Goog-Credential=123456789012-compute%40developer"
         ".gserviceaccount.com%2F20261203%2Fauto%2Fstorage%2Fgoog4_request&X-Goog-Date=20261203T013000Z"
         "&X-Goog-Expires=3600&X-Goog-SignedHeaders=host&X-Goog-Signature=" + sig;
}
struct Seen { int n = 0; bool urlsOk = true; size_t maxUrl = 0; };
static void seenFn(const SrvTrack &t, void *ctx) {
  Seen *s = (Seen *)ctx;
  s->n++;
  std::string want = signedUrl("TESTunitB000000000000000", t.trackId);
  if (want != t.fileUrl) s->urlsOk = false;
  s->maxUrl = std::max(s->maxUrl, strlen(t.fileUrl));
}
static void test_signed_url_payload_fits() {
  std::string body = "{\"deviceId\":\"TESTunitB000000000000000\",\"config\":{\"brightnessPct\":40,\"volumePct\":50},\"tracks\":[";
  const int N = 120;   // far more tales than any light has today (16)
  for (int i = 0; i < N; i++) {
    char id[24]; snprintf(id, sizeof(id), "-Oh%017d", i);
    // longest label the server accepts: 80 chars, here 2-byte UTF-8 each (160 B)
    std::string label;
    for (int k = 0; k < 80; k++) label += "\xc3\xa9";
    body += std::string(i ? "," : "") + "{\"trackId\":\"" + id + "\",\"label\":\"" + label + "\",\"fileUrl\":\"" +
            signedUrl("TESTunitB000000000000000", id) + "\",\"sentAt\":1796253206000,\"playOrder\":-1796253206000,"
            "\"durationSeconds\":2763.84,\"pinned\":true}";
  }
  body += "]}";
  MemSource src(body.data(), body.size());
  DsConfig cfg; DsStats st; Seen seen;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, seenFn, &seen, &st));
  TEST_ASSERT_EQUAL(N, seen.n);
  TEST_ASSERT_TRUE(seen.urlsOk);
  TEST_ASSERT_TRUE(seen.maxUrl + 1 <= DL_URL_MAX);
  printf("signed URL %u chars, body %u KB for %d tales, largest element pool %u B (of 2048)\n",
         (unsigned)seen.maxUrl, (unsigned)(body.size() / 1024), N, (unsigned)st.maxDocBytes);
  TEST_ASSERT_TRUE(st.maxDocBytes < 2048);
}

// ── 3.7.59: the chunk buffer exists only while a body is read ──
// The light (sd_util.cpp) passes buf == nullptr: dlRun() must take the buffer
// after the server answered and give it back before ANY next request (Range
// resume, fresh URL), so a TLS connect never runs next to the 32 KB block.
struct LazyHooks : public Hooks {
  uint8_t mem[4096];
  bool held = false;
  int takes = 0, gives = 0, heldAtFresh = 0;
  bool none = false;
  uint8_t *takeBuffer(int &len) override {
    if (none) { len = 0; return nullptr; }
    TEST_ASSERT_FALSE(held);
    held = true; takes++; len = (int)sizeof(mem); return mem;
  }
  void giveBuffer(uint8_t *b) override { TEST_ASSERT_TRUE(b == mem); TEST_ASSERT_TRUE(held); held = false; gives++; }
  bool freshUrl(char *out, size_t cap) override { if (held) heldAtFresh++; return Hooks::freshUrl(out, cap); }
};
struct WatchServer : public FakeServer {
  LazyHooks *lh = nullptr;
  int heldAtBegin = 0;
  int begin(const char *url, uint32_t from) override {
    if (lh && lh->held) heldAtBegin++;
    return FakeServer::begin(url, from);
  }
};
static void test_3759_lazy_buffer_never_held_across_a_request() {
  // stall -> resume, close -> resume, 403 mid-file -> fresh URL -> resume
  reset(50000, {{ST_STALL_AT, 0, 9000}, {ST_CLOSE_AT, 0, 21000}, {ST_STATUS, 403, 0}, {ST_OK, 0, 0}});
  WatchServer w; w.data = srv.data; w.steps = srv.steps;
  LazyHooks lh; w.lh = &lh;
  DlReport r = dlRun("https://storage.googleapis.com/b/d/t.mp3?X-Goog-Signature=first", w, sink, lh, LIM,
                     nullptr, 0, urlBuf, sizeof(urlBuf));
  TEST_ASSERT_EQUAL(DLE_OK, r.end);
  TEST_ASSERT_TRUE(sink.f == w.data);
  TEST_ASSERT_EQUAL(0, w.heldAtBegin);
  TEST_ASSERT_EQUAL(0, lh.heldAtFresh);
  TEST_ASSERT_FALSE(lh.held);
  TEST_ASSERT_EQUAL(3, lh.takes);   // one per body (3 bodies: 0-9000, 9000-21000, 21000-end)
  TEST_ASSERT_EQUAL(lh.takes, lh.gives);
  TEST_ASSERT_EQUAL(1, r.refreshes);

  // a refused size / write failure / abort mid-body still gives it back
  reset(20000, {});
  WatchServer w2; w2.data = srv.data; LazyHooks l2; w2.lh = &l2;
  sink.failWrites = true;
  TEST_ASSERT_EQUAL(DLE_WRITE, dlRun("https://x/a", w2, sink, l2, LIM, nullptr, 0, urlBuf, sizeof(urlBuf)).end);
  TEST_ASSERT_FALSE(l2.held); TEST_ASSERT_EQUAL(l2.takes, l2.gives);
  reset(20000, {});
  WatchServer w3; w3.data = srv.data; LazyHooks l3; w3.lh = &l3; l3.abortAfterProgress = 2;
  TEST_ASSERT_EQUAL(DLE_ABORTED, dlRun("https://x/a", w3, sink, l3, LIM, nullptr, 0, urlBuf, sizeof(urlBuf)).end);
  TEST_ASSERT_FALSE(l3.held); TEST_ASSERT_EQUAL(1, l3.gives);

  // no buffer at all: a clean failure, nothing written
  reset(20000, {});
  WatchServer w4; w4.data = srv.data; LazyHooks l4; w4.lh = &l4; l4.none = true;
  TEST_ASSERT_EQUAL(DLE_NO_MEM, dlRun("https://x/a", w4, sink, l4, LIM, nullptr, 0, urlBuf, sizeof(urlBuf)).end);
  TEST_ASSERT_EQUAL(0, (int)sink.f.size());
  TEST_ASSERT_EQUAL_STRING("no-mem", dlEndName(DLE_NO_MEM));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_content_range_parse);
  RUN_TEST(test_classify);
  RUN_TEST(test_plain_200);
  RUN_TEST(test_stall_then_range_resume);
  RUN_TEST(test_403_mid_download_fresh_url_and_resume);
  RUN_TEST(test_403_at_start_fresh_url);
  RUN_TEST(test_refresh_budget_and_failure);
  RUN_TEST(test_gone_and_other_status);
  RUN_TEST(test_range_answers_checked);
  RUN_TEST(test_limits_abort_write);
  RUN_TEST(test_signed_url_payload_fits);
  RUN_TEST(test_3759_lazy_buffer_never_held_across_a_request);
  return UNITY_END();
}
