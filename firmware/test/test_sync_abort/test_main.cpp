// Host-side tests for FW 3.7.32: aborting a background sync on user input
// (src/sync_abort.cpp) -- pio test -e native -f test_sync_abort
//
// The abort rules (SyncAbort), the manifest gate (AbortableSource,
// syncMayApplySettings / syncMayPrune) and the download loop
// (catDownloadPending) are the firmware's own code; they run here against
// the real SD catalog (catalog_store.cpp + catalog_json.cpp on plain files,
// as in test_catalog). driveSync() below walks the phases in
// pollAndSyncCore()'s order and takes the same exits at each safe point, so
// "abort at phase X" can be checked for catalog integrity afterwards
// (including a reload from the card and a clean retry).
#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <string>
#include <vector>
#include "catalog_store.h"
#include "catalog_json.h"
#include "sync_abort.h"

// ── PosixIo (FAT-like: rename refuses to overwrite) ─────────────────────────
class PosixIo : public CatIo {
 public:
  FILE *f[CH_COUNT] = {};
  bool open(uint8_t h, const char *path, uint8_t mode) override {
    close(h);
    const char *m = mode == CM_READ ? "rb" : (mode == CM_RW ? "r+b" : "w+b");
    f[h] = fopen(path, m);
    return f[h] != nullptr;
  }
  void close(uint8_t h) override { if (f[h]) { fclose(f[h]); f[h] = nullptr; } }
  bool isOpen(uint8_t h) override { return f[h] != nullptr; }
  bool readAt(uint8_t h, uint32_t off, void *buf, uint32_t n) override {
    if (!f[h] || fseek(f[h], off, SEEK_SET)) return false;
    return fread(buf, 1, n, f[h]) == n;
  }
  bool writeAt(uint8_t h, uint32_t off, const void *buf, uint32_t n) override {
    if (!f[h] || fseek(f[h], off, SEEK_SET)) return false;
    return fwrite(buf, 1, n, f[h]) == n;
  }
  uint32_t size(uint8_t h) override {
    if (!f[h]) return 0;
    fseek(f[h], 0, SEEK_END);
    return (uint32_t)ftell(f[h]);
  }
  void flush(uint8_t h) override { if (f[h]) fflush(f[h]); }
  bool exists(const char *p) override { struct stat st; return ::stat(p, &st) == 0; }
  bool remove(const char *p) override { return ::remove(p) == 0; }
  bool rename(const char *a, const char *b) override {
    if (exists(b)) return false;
    return ::rename(a, b) == 0;
  }
  bool mkdir(const char *p) override { return ::mkdir(p, 0755) == 0; }
};

static PosixIo gIo;
static char gBase[256];

static void rmTree(const char *dir) {
  DIR *d = opendir(dir);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    std::string p = std::string(dir) + "/" + e->d_name;
    struct stat st;
    if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) rmTree(p.c_str());
    else ::remove(p.c_str());
  }
  closedir(d);
  rmdir(dir);
}

static std::string mp3(const char *id) { return std::string(gBase) + "/" + id + ".mp3"; }
static std::string part(const char *id) { return std::string(gBase) + "/" + id + ".part"; }
static bool there(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }
static long fsize(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (long)st.st_size : -1; }

static int partFiles() {
  int n = 0;
  DIR *d = opendir(gBase);
  if (!d) return 0;
  struct dirent *e;
  while ((e = readdir(d))) {
    size_t l = strlen(e->d_name);
    if (l > 5 && !strcmp(e->d_name + l - 5, ".part")) n++;
  }
  closedir(d);
  return n;
}

static std::vector<std::string> viewIds() {
  std::vector<std::string> v;
  for (int i = 0; i < catViewCount(); i++) {
    TrackMeta m;
    TEST_ASSERT_TRUE(catGet(catViewSlot(i), m));
    v.push_back(m.trackId);
  }
  return v;
}

static TrackMeta metaOf(const char *id) {
  TrackMeta m;
  memset(&m, 0, sizeof(m));
  int s = catFind(id);
  TEST_ASSERT_TRUE_MESSAGE(s >= 0, id);
  TEST_ASSERT_TRUE(catGet(s, m));
  return m;
}

void setUp() {
  catEnd();
  const char *tmp = getenv("TMPDIR");
  snprintf(gBase, sizeof(gBase), "%s/tlabort_%d", tmp ? tmp : "/tmp", (int)getpid());
  rmTree(gBase);
  mkdir(gBase, 0755);
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
}
void tearDown() { catEnd(); rmTree(gBase); }

// ── deviceState bodies ──────────────────────────────────────────────────────
static std::string track(const char *id, int64_t ord, const char *label = nullptr) {
  char b[600];
  snprintf(b, sizeof(b),
           "{\"trackId\":\"%s\",\"durationSeconds\":60,\"fileUrl\":\"https://storage.googleapis.com/b/%s.mp3\","
           "\"label\":\"%s\",\"playOrder\":%lld,\"sentAt\":%lld}",
           id, id, label ? label : id, (long long)ord, (long long)(1000 + ord));
  return b;
}
static std::string body(const std::vector<std::string> &t, int brightness) {
  std::string s = "{\"deviceId\":\"dev\",\"config\":{\"brightnessPct\":" + std::to_string(brightness) +
                  ",\"volumePct\":50},\"tracks\":[";
  for (size_t i = 0; i < t.size(); i++) { if (i) s += ","; s += t[i]; }
  return s + "]}";
}

// ── The sync driver: pollAndSyncCore()'s phases and abort exits ─────────────
// Where to inject the user's input (SyncAbort::request()).
struct Inject {
  SyncPhase phase = SPH_IDLE;   // request when this phase is entered (connecting/report/settings/...)
  long manifestByte = -1;       // request after this many manifest bytes
  int dlFile = -1, dlChunk = -1;// request inside file #dlFile (0-based) before chunk #dlChunk
  int betweenAfter = -1;        // request at the safe point after this many files
};

struct Settings { int brightness = 40; int applied = 0; };

struct Run {
  SyncAbort ab;
  Inject in;
  Settings *set = nullptr;
  uint32_t now = 0;             // fake millis()
  int files = 0;                // download calls
  int chunksWritten = 0;
};
static Run *gRun = nullptr;

static void maybeAt(SyncPhase p) {
  gRun->ab.enter(p);
  if (gRun->in.phase == p) gRun->ab.request(gRun->now);
}

class TriggerSource : public ByteSource {
 public:
  TriggerSource(const std::string &b) : mem_(b.data(), b.size()) {}
  int read() override {
    if (gRun->in.manifestByte >= 0 && n_ == gRun->in.manifestByte) gRun->ab.request(gRun->now);
    n_++;
    return mem_.read();
  }
  size_t readBytes(char *b, size_t n) override {
    size_t k = 0;
    while (k < n) { int c = read(); if (c < 0) break; b[k++] = (char)c; }
    return k;
  }
 private:
  MemSource mem_;
  long n_ = 0;
};

static void upsertFn(const SrvTrack &t, void *) { catSyncUpsert(t); }

// Fake downloadTrack(): .part first, 4 chunks, abort checked before every
// chunk (the firmware checks between chunks), rename into place only once
// complete; on abort the .part is deleted.
static DlOutcome fakeDl(int, const TrackMeta &m, const char *, void *) {
  const int file = gRun->files++;
  ::remove(part(m.trackId).c_str());
  FILE *f = fopen(part(m.trackId).c_str(), "wb");
  for (int c = 0; c < 4; c++) {
    if (gRun->in.dlFile == file && gRun->in.dlChunk == c) gRun->ab.request(gRun->now);
    if (gRun->ab.requested()) {
      fclose(f);
      ::remove(part(m.trackId).c_str());
      return DLO_ABORTED;
    }
    fputs("0123456789", f);
    gRun->chunksWritten++;
    gRun->now += 40;   // ~one chunk: TLS read + SD write
  }
  fclose(f);
  ::remove(mp3(m.trackId).c_str());
  ::rename(part(m.trackId).c_str(), mp3(m.trackId).c_str());
  if (gRun->in.betweenAfter == file + 1) gRun->ab.request(gRun->now);   // lands at the next safe point
  return DLO_OK;
}

static void commit() {
  catPendingClose();
  catWriteMirror((std::string(gBase) + "/catalog.json").c_str());
  catFlush();
}

enum DriveRc { RC_DONE = 0, RC_ABORTED = -2 };

// Returns RC_DONE or RC_ABORTED; on abort ab.stopped() was called at the
// safe point (as syncAborted() does).
static int driveSync(Run &r, const std::string &b, bool abortable = true) {
  gRun = &r;
  r.ab.begin(abortable);
  auto stop = [&]() { r.ab.stopped(r.now); return (int)RC_ABORTED; };
  if (r.ab.requested()) return stop();
  maybeAt(SPH_WIFI);    r.now += 20;  if (r.ab.requested()) return stop();
  maybeAt(SPH_CLOCK);   r.now += 20;  if (r.ab.requested()) return stop();
  maybeAt(SPH_REPORT);  r.now += 20;  if (r.ab.requested()) return stop();
  maybeAt(SPH_MANIFEST);
  catSyncBegin();
  TriggerSource ts(b);
  AbortableSource src(ts, &r.ab);
  DsConfig cfg; memset(&cfg, 0, sizeof(cfg));
  DsStats st;
  DsResult res = dsParseStream(src, cfg, upsertFn, nullptr, &st);
  const bool parsed = true;
  if (r.ab.requested()) { catSyncAbort(); commit(); return stop(); }
  if (res == DS_JSON_ERROR) { catSyncAbort(); commit(); return RC_DONE; }
  maybeAt(SPH_SETTINGS);
  if (cfg.present && cfg.hasBrightness && syncMayApplySettings(res, parsed, r.ab.requested())) {
    r.set->brightness = cfg.brightnessPct;
    r.set->applied++;
  }
  if (r.ab.requested()) { catSyncAbort(); commit(); return stop(); }
  if (res == DS_NO_TRACKS) { catSyncAbort(); commit(); return RC_DONE; }
  maybeAt(SPH_PRUNE);
  if (syncMayPrune(res, parsed, r.ab.requested())) catSyncPrune();
  bool dlAborted = r.ab.requested();
  if (!dlAborted && catSyncStats.pending && catPendingOpen()) {
    char url[256];
    CatDlResult dr = catDownloadPending(fakeDl, nullptr, &r.ab, url, sizeof(url));
    dlAborted = dr.aborted;
  }
  r.ab.enter(SPH_COMMIT);
  commit();
  if (dlAborted) return stop();
  r.ab.markContentComplete();
  maybeAt(SPH_RLOG);
  if (r.ab.requested()) r.ab.stopped(r.now);
  r.ab.enter(SPH_END);
  return RC_DONE;
}

// Every visible tale has its file, nothing partial on the card, and the
// catalog reads back the same after a remount.
static void checkIntegrity() {
  TEST_ASSERT_EQUAL(0, partFiles());
  std::vector<std::string> before = viewIds();
  for (auto &id : before) TEST_ASSERT_TRUE_MESSAGE(there(mp3(id.c_str())), id.c_str());
  int count = catCount();
  catEnd();
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
  TEST_ASSERT_TRUE(viewIds() == before);
  TEST_ASSERT_EQUAL(count, catCount());
  // A hidden tale is never marked as having a file it doesn't have.
  int slot = -1;
  TrackMeta m;
  while (catNextLive(slot, m)) {
    if (m.hasFile) TEST_ASSERT_TRUE_MESSAGE(there(mp3(m.trackId)), m.trackId);
  }
}

// Baseline: a and b downloaded and visible, brightness 40.
static Settings gSet;
static void seed() {
  gSet = Settings();
  Run r; r.set = &gSet;
  TEST_ASSERT_EQUAL(RC_DONE, driveSync(r, body({track("a", 1), track("b", 2)}, 40)));
  std::vector<std::string> want = {"a", "b"};
  TEST_ASSERT_TRUE(viewIds() == want);
  gSet.applied = 0;
}
// The next server state: a renamed, b deleted, c/d/e new, brightness 70.
static std::string nextBody() {
  return body({track("a", 1, "a2"), track("c", 3), track("d", 4), track("e", 5)}, 70);
}
// After an abort: a clean retry brings the catalog to the server's state.
static void retryCompletes() {
  Run r; r.set = &gSet;
  TEST_ASSERT_EQUAL(RC_DONE, driveSync(r, nextBody()));
  TEST_ASSERT_FALSE(r.ab.aborted());
  TEST_ASSERT_TRUE(r.ab.countsAsDone());
  std::vector<std::string> want = {"a", "c", "d", "e"};
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_EQUAL(-1, catFind("b"));
  TEST_ASSERT_EQUAL(70, gSet.brightness);
  checkIntegrity();
}

// ── SyncAbort rules ────────────────────────────────────────────────────────
static void test_request_rules_per_phase() {
  SyncAbort a;
  a.reset();
  TEST_ASSERT_EQUAL(ABORT_NOT_NEEDED, a.request(5));   // no sync running
  a.begin(false);                                      // interactive (hold / cold boot)
  a.enter(SPH_MANIFEST);
  TEST_ASSERT_EQUAL(ABORT_REFUSED, a.request(5));
  TEST_ASSERT_FALSE(a.requested());
  for (uint8_t p = SPH_START; p <= SPH_RLOG; p++) {
    a.begin(true);
    a.enter((SyncPhase)p);
    TEST_ASSERT_EQUAL_MESSAGE(ABORT_ACCEPTED, a.request(100), syncPhaseName(p));
    TEST_ASSERT_TRUE(a.requested());
    TEST_ASSERT_EQUAL(p, a.requestPhase());
    TEST_ASSERT_EQUAL(ABORT_ALREADY, a.request(110));
    a.stopped(130);
    TEST_ASSERT_TRUE(a.aborted());
    TEST_ASSERT_EQUAL(30, a.latencyMs());
    TEST_ASSERT_FALSE(a.countsAsDone());
  }
  a.begin(true);
  a.enter(SPH_FIRMWARE);   // an OTA is never aborted
  TEST_ASSERT_EQUAL(ABORT_REFUSED, a.request(1));
  TEST_ASSERT_FALSE(a.requested());
  a.begin(true);
  a.enter(SPH_END);
  TEST_ASSERT_EQUAL(ABORT_NOT_NEEDED, a.request(1));
  a.begin(true);
  a.stopped(9);            // no request -> nothing recorded
  TEST_ASSERT_FALSE(a.aborted());
  TEST_ASSERT_TRUE(a.countsAsDone());
  // content complete, then input during the log upload: counts as done
  a.begin(true);
  a.markContentComplete();
  a.enter(SPH_RLOG);
  TEST_ASSERT_EQUAL(ABORT_ACCEPTED, a.request(1));
  a.stopped(2);
  TEST_ASSERT_TRUE(a.aborted());
  TEST_ASSERT_TRUE(a.countsAsDone());
}

static void test_settings_and_prune_gates() {
  TEST_ASSERT_TRUE(syncMayApplySettings(DS_OK, true, false));
  TEST_ASSERT_TRUE(syncMayApplySettings(DS_NO_TRACKS, true, false));
  TEST_ASSERT_FALSE(syncMayApplySettings(DS_JSON_ERROR, true, false));
  TEST_ASSERT_FALSE(syncMayApplySettings(DS_OK, false, false));
  TEST_ASSERT_FALSE(syncMayApplySettings(DS_OK, true, true));
  TEST_ASSERT_TRUE(syncMayPrune(DS_OK, true, false));
  TEST_ASSERT_FALSE(syncMayPrune(DS_NO_TRACKS, true, false));
  TEST_ASSERT_FALSE(syncMayPrune(DS_JSON_ERROR, true, false));
  TEST_ASSERT_FALSE(syncMayPrune(DS_OK, true, true));
}

static void test_abortable_source_ends_a_valid_body() {
  std::string b = body({track("x", 1), track("y", 2)}, 40);
  SyncAbort a;
  a.begin(true);
  a.enter(SPH_MANIFEST);
  MemSource m(b.data(), b.size());
  AbortableSource src(m, &a);
  for (int i = 0; i < 20; i++) TEST_ASSERT_TRUE(src.read() >= 0);
  a.request(0);
  TEST_ASSERT_EQUAL(-1, src.read());
  TEST_ASSERT_TRUE(src.cut());
  // through the parser: a body cut by the abort is never DS_OK
  a.begin(true);
  MemSource m2(b.data(), b.size());
  AbortableSource src2(m2, &a);
  a.request(0);
  DsConfig cfg; DsStats st;
  TEST_ASSERT_EQUAL(DS_JSON_ERROR, dsParseStream(src2, cfg, upsertFn, nullptr, &st));
}

// ── Abort at each phase + catalog integrity ─────────────────────────────────
static void test_abort_while_connecting() {
  seed();
  Run r; r.set = &gSet; r.in.phase = SPH_WIFI;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(SPH_WIFI, r.ab.requestPhase());
  TEST_ASSERT_EQUAL(SPH_WIFI, r.ab.stopPhase());
  TEST_ASSERT_FALSE(r.ab.countsAsDone());
  std::vector<std::string> want = {"a", "b"};   // catalog untouched
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_EQUAL_STRING("a", metaOf("a").label);
  TEST_ASSERT_EQUAL(40, gSet.brightness);
  TEST_ASSERT_EQUAL(0, r.files);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_during_report() {
  seed();
  Run r; r.set = &gSet; r.in.phase = SPH_REPORT;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(SPH_REPORT, r.ab.stopPhase());
  std::vector<std::string> want = {"a", "b"};
  TEST_ASSERT_TRUE(viewIds() == want);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_mid_manifest() {
  seed();
  std::string b = nextBody();
  // cut right after a's element (its update may land), before c/d/e and
  // long before the end of the body
  long cut = (long)b.find("{\"trackId\":\"c\"");
  TEST_ASSERT_TRUE(cut > 0);
  Run r; r.set = &gSet; r.in.manifestByte = cut;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, b));
  TEST_ASSERT_EQUAL(SPH_MANIFEST, r.ab.requestPhase());
  TEST_ASSERT_EQUAL(SPH_MANIFEST, r.ab.stopPhase());
  TEST_ASSERT_EQUAL(-1, catFind("c"));           // never reached
  TEST_ASSERT_TRUE(catFind("b") >= 0);           // NOT pruned (manifest incomplete)
  TEST_ASSERT_TRUE(there(mp3("b")));
  TEST_ASSERT_EQUAL(40, gSet.brightness);        // settings NOT applied
  TEST_ASSERT_EQUAL(0, gSet.applied);
  TEST_ASSERT_EQUAL(0, r.files);
  std::vector<std::string> want = {"a", "b"};
  TEST_ASSERT_TRUE(viewIds() == want);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_mid_manifest_after_new_tale_parsed() {
  seed();
  std::string b = nextBody();
  long cut = (long)b.find("{\"trackId\":\"d\"");   // c parsed and added, d not
  Run r; r.set = &gSet; r.in.manifestByte = cut;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, b));
  int c = catFind("c");
  TEST_ASSERT_TRUE(c >= 0);                      // in the catalog...
  TrackMeta m = metaOf("c");
  TEST_ASSERT_FALSE(m.hasFile);                  // ...but hidden: no file was downloaded
  TEST_ASSERT_FALSE(m.failed);
  TEST_ASSERT_EQUAL(-1, catViewPosOf(c));
  TEST_ASSERT_TRUE(catFind("b") >= 0);           // no prune
  TEST_ASSERT_EQUAL(40, gSet.brightness);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_during_settings() {
  seed();
  Run r; r.set = &gSet; r.in.phase = SPH_SETTINGS;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(SPH_SETTINGS, r.ab.requestPhase());
  TEST_ASSERT_EQUAL(SPH_SETTINGS, r.ab.stopPhase());
  // The request came as the (atomic) apply started: the manifest was complete
  // but the gate is checked with the abort pending -> not applied; nothing
  // half-applied either way.
  TEST_ASSERT_EQUAL(40, gSet.brightness);
  TEST_ASSERT_EQUAL(0, gSet.applied);
  TEST_ASSERT_TRUE(catFind("b") >= 0);           // stopped before the prune
  TEST_ASSERT_EQUAL(0, r.files);                 // and before any download
  TEST_ASSERT_EQUAL(-1, catViewPosOf(catFind("c")));
  checkIntegrity();
  retryCompletes();
}

static void test_abort_mid_download_discards_partial() {
  seed();
  Run r; r.set = &gSet; r.in.dlFile = 1; r.in.dlChunk = 2;   // inside d, after 2 of its 4 chunks
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(SPH_DOWNLOAD, r.ab.requestPhase());
  TEST_ASSERT_EQUAL(SPH_COMMIT, r.ab.stopPhase());   // the catalog is committed, then the exit
  TEST_ASSERT_EQUAL(2, r.files);                 // e never started
  TEST_ASSERT_EQUAL(4 + 2, r.chunksWritten);
  TEST_ASSERT_FALSE(there(part("d")));           // partial deleted
  TEST_ASSERT_FALSE(there(mp3("d")));
  TrackMeta d = metaOf("d");
  TEST_ASSERT_FALSE(d.hasFile);
  TEST_ASSERT_FALSE(d.failed);                   // an abort is not a failure
  TEST_ASSERT_EQUAL(40, fsize(mp3("c")));        // c complete...
  std::vector<std::string> want = {"a", "c"};   // ...and visible; b pruned (full manifest)
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_EQUAL_STRING("a2", metaOf("a").label);
  TEST_ASSERT_EQUAL(70, gSet.brightness);        // complete manifest: settings applied
  TEST_ASSERT_FALSE(r.ab.countsAsDone());
  checkIntegrity();
  retryCompletes();
}

static void test_abort_in_first_chunk() {
  seed();
  Run r; r.set = &gSet; r.in.dlFile = 0; r.in.dlChunk = 0;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(0, r.chunksWritten);
  std::vector<std::string> want = {"a"};
  TEST_ASSERT_TRUE(viewIds() == want);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_between_files() {
  seed();
  Run r; r.set = &gSet; r.in.betweenAfter = 1;   // right after c completed
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_EQUAL(SPH_DOWNLOAD, r.ab.requestPhase());   // asked as c's last chunk landed
  TEST_ASSERT_EQUAL(1, r.files);                 // d not started
  TEST_ASSERT_EQUAL(4, r.chunksWritten);
  std::vector<std::string> want = {"a", "c"};
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_FALSE(metaOf("d").failed);
  TEST_ASSERT_FALSE(metaOf("e").failed);
  checkIntegrity();
  retryCompletes();
}

static void test_abort_at_prune_point_keeps_everything() {
  seed();
  Run r; r.set = &gSet; r.in.phase = SPH_PRUNE;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_TRUE(catFind("b") >= 0);           // the gate refuses the prune once asked
  TEST_ASSERT_EQUAL(0, r.files);
  checkIntegrity();
  retryCompletes();
}

static void test_input_during_log_upload_counts_as_done() {
  seed();
  Run r; r.set = &gSet; r.in.phase = SPH_RLOG;
  TEST_ASSERT_EQUAL(RC_DONE, driveSync(r, nextBody()));
  TEST_ASSERT_TRUE(r.ab.aborted());
  TEST_ASSERT_TRUE(r.ab.contentComplete());
  TEST_ASSERT_TRUE(r.ab.countsAsDone());
  std::vector<std::string> want = {"a", "c", "d", "e"};
  TEST_ASSERT_TRUE(viewIds() == want);
  checkIntegrity();
}

static void test_interactive_sync_ignores_input() {
  seed();
  Run r; r.set = &gSet; r.in.dlFile = 0; r.in.dlChunk = 1;
  TEST_ASSERT_EQUAL(RC_DONE, driveSync(r, nextBody(), false));
  TEST_ASSERT_FALSE(r.ab.requested());
  TEST_ASSERT_EQUAL(3, r.files);
  std::vector<std::string> want = {"a", "c", "d", "e"};
  TEST_ASSERT_TRUE(viewIds() == want);
  checkIntegrity();
}

// Latency model per phase in this driver (fake clock): a request is honoured
// at the very next safe point -- 0 ms in the connect/report/manifest/
// settings phases (checked right after the step), <= one chunk mid-download.
static void test_latency_is_bounded_by_one_step() {
  struct { SyncPhase p; } cases[] = {{SPH_WIFI}, {SPH_CLOCK}, {SPH_REPORT}, {SPH_SETTINGS}, {SPH_PRUNE}};
  for (auto &c : cases) {
    seed();
    Run r; r.set = &gSet; r.in.phase = c.p;
    TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
    TEST_ASSERT_TRUE_MESSAGE(r.ab.latencyMs() <= 20, syncPhaseName(c.p));
    tearDown(); setUp();
  }
  seed();
  Run r; r.set = &gSet; r.in.dlFile = 0; r.in.dlChunk = 3;
  TEST_ASSERT_EQUAL(RC_ABORTED, driveSync(r, nextBody()));
  TEST_ASSERT_TRUE(r.ab.latencyMs() <= 40);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_request_rules_per_phase);
  RUN_TEST(test_settings_and_prune_gates);
  RUN_TEST(test_abortable_source_ends_a_valid_body);
  RUN_TEST(test_abort_while_connecting);
  RUN_TEST(test_abort_during_report);
  RUN_TEST(test_abort_mid_manifest);
  RUN_TEST(test_abort_mid_manifest_after_new_tale_parsed);
  RUN_TEST(test_abort_during_settings);
  RUN_TEST(test_abort_mid_download_discards_partial);
  RUN_TEST(test_abort_in_first_chunk);
  RUN_TEST(test_abort_between_files);
  RUN_TEST(test_abort_at_prune_point_keeps_everything);
  RUN_TEST(test_input_during_log_upload_counts_as_done);
  RUN_TEST(test_interactive_sync_ignores_input);
  RUN_TEST(test_latency_is_bounded_by_one_step);
  return UNITY_END();
}
