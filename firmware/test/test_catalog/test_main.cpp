// Host-side unit tests for the SD catalog (FW 3.7.20): pio test -e native
// src/catalog_store.cpp + src/catalog_json.cpp run unchanged against plain
// files through PosixIo (FAT-like: rename refuses to overwrite).
#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <chrono>
#include <string>
#include <vector>
#include <algorithm>
#include <new>
#include <ArduinoJson.h>
#include "catalog_store.h"
#include "catalog_json.h"
#include "device_config.h"   // 3.7.25
#include "touch_logic.h"

// ── C++ heap allocation counter (the catalog must not allocate) ─────────────
static long gNews = 0;
void *operator new(size_t n) { gNews++; void *p = malloc(n ? n : 1); if (!p) throw std::bad_alloc(); return p; }
void *operator new[](size_t n) { gNews++; void *p = malloc(n ? n : 1); if (!p) throw std::bad_alloc(); return p; }
void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }

// ── PosixIo ────────────────────────────────────────────────────────────────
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
    if (exists(b)) return false;   // FAT semantics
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

static void freshBase() {
  catEnd();
  const char *tmp = getenv("TMPDIR");
  snprintf(gBase, sizeof(gBase), "%s/tlcat_test_%d", tmp ? tmp : "/tmp", (int)getpid());
  rmTree(gBase);
  mkdir(gBase, 0755);
}

static void touchFile(const char *id) {
  char p[300]; snprintf(p, sizeof(p), "%s/%s.mp3", gBase, id);
  FILE *f = fopen(p, "wb"); fputs("ID3", f); fclose(f);
}
static bool fileThere(const char *id) {
  char p[300]; snprintf(p, sizeof(p), "%s/%s.mp3", gBase, id);
  struct stat st; return stat(p, &st) == 0;
}

static TrackMeta meta(const char *id, int64_t ord, uint64_t sentAt, bool pinned = false, bool hasFile = true) {
  TrackMeta m; memset(&m, 0, sizeof(m));
  strncpy(m.trackId, id, sizeof(m.trackId) - 1);
  snprintf(m.label, sizeof(m.label), "Label %s", id);
  m.playOrder = ord; m.sentAt = sentAt; m.pinned = m.reportedPinned = pinned; m.hasFile = hasFile;
  return m;
}

static std::vector<std::string> viewIds() {
  std::vector<std::string> v;
  for (int i = 0; i < catViewCount(); i++) {
    TrackMeta m; TEST_ASSERT_TRUE(catGet(catViewSlot(i), m)); v.push_back(m.trackId);
  }
  return v;
}

void setUp() { freshBase(); TEST_ASSERT_TRUE(catBegin(&gIo, gBase)); }
void tearDown() { catEnd(); rmTree(gBase); }

// ── Store basics ────────────────────────────────────────────────────────────
static void test_add_find_get_remove_and_slot_reuse() {
  int a = catAdd(meta("A", 1, 100));
  int b = catAdd(meta("B", 2, 200));
  TEST_ASSERT_EQUAL(0, a); TEST_ASSERT_EQUAL(1, b);
  TEST_ASSERT_EQUAL(-1, catAdd(meta("A", 9, 9)));   // duplicate id refused
  TEST_ASSERT_EQUAL(a, catFind("A")); TEST_ASSERT_EQUAL(b, catFind("B"));
  TEST_ASSERT_EQUAL(-1, catFind("C"));
  TrackMeta m; TEST_ASSERT_TRUE(catGet(b, m)); TEST_ASSERT_EQUAL_STRING("Label B", m.label);
  TEST_ASSERT_EQUAL(2, catCount());
  touchFile("A");
  TEST_ASSERT_TRUE(catRemove(a, true));
  TEST_ASSERT_FALSE(fileThere("A"));
  TEST_ASSERT_EQUAL(-1, catFind("A"));
  TEST_ASSERT_EQUAL(1, catCount());
  int c = catAdd(meta("C", 3, 300));
  TEST_ASSERT_EQUAL(a, c);                           // freed slot reused
  TEST_ASSERT_EQUAL(2, catSlotCount());
  TEST_ASSERT_EQUAL(c, catFind("C"));
}

static void test_sort_pinned_then_signed_playorder_then_sentat() {
  catAdd(meta("old", 5, 100));
  catAdd(meta("new1", -2000, 2000));      // new arrival: -sentAt -> first
  catAdd(meta("new2", -3000, 3000));      // newer -> before new1
  catAdd(meta("pin", 9, 50, true));       // pinned zone on top
  catAdd(meta("tieB", 7, 20));
  catAdd(meta("tieA", 7, 10));            // same playOrder: sentAt decides
  std::vector<std::string> want = {"pin", "new2", "new1", "old", "tieA", "tieB"};
  TEST_ASSERT_TRUE(viewIds() == want);
}

static void test_view_only_shows_visible_and_file_state_moves_in() {
  catAdd(meta("a", 1, 1));
  int b = catAdd(meta("b", 2, 2, false, false));   // no file yet
  TrackMeta f = meta("c", 3, 3); f.failed = true; catAdd(f);
  TEST_ASSERT_EQUAL(3, catCount());
  TEST_ASSERT_EQUAL(1, catViewCount());
  catSetFileState(b, true, false);
  std::vector<std::string> want = {"a", "b"};
  TEST_ASSERT_TRUE(viewIds() == want);
  catSetFileState(b, false, false);                  // file vanished
  TEST_ASSERT_EQUAL(1, catViewCount());
}

static void test_put_pin_toggle_moves_row_and_keeps_state() {
  int a = catAdd(meta("a", 1, 1));
  catAdd(meta("b", 2, 2));
  int c = catAdd(meta("c", 3, 3));
  TrackMeta m; catGet(c, m);
  m.pinned = true; m.resumePosSec = 42; m.fullyPlayed = true;
  TEST_ASSERT_TRUE(catPut(c, m));
  std::vector<std::string> want = {"c", "a", "b"};
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_EQUAL(0, catViewPosOf(c));
  TEST_ASSERT_EQUAL(1, catViewPosOf(a));
  TrackMeta back; catGet(c, back);
  TEST_ASSERT_EQUAL(42, back.resumePosSec); TEST_ASSERT_TRUE(back.fullyPlayed);
  TEST_ASSERT_TRUE(back.pinned); TEST_ASSERT_FALSE(back.reportedPinned);   // dirty -> reported next sync
}

static void test_persistence_and_repair() {
  for (int i = 0; i < 300; i++) { char id[16]; snprintf(id, sizeof(id), "t%03d", i); catAdd(meta(id, -i, i)); }
  std::vector<std::string> before = viewIds();
  catEnd();
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
  TEST_ASSERT_TRUE(viewIds() == before);
  TEST_ASSERT_EQUAL(300, catCount());
  // lose the index and the order: both rebuilt from rec.bin
  catEnd();
  char p[300];
  snprintf(p, sizeof(p), "%s/cat/idx.bin", gBase); ::remove(p);
  snprintf(p, sizeof(p), "%s/cat/ord.bin", gBase); ::remove(p);
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
  TEST_ASSERT_TRUE(viewIds() == before);
  TEST_ASSERT_EQUAL(123, catFind("t123"));
  // a dirty ord header (power cut mid-shift) forces a rebuild
  catEnd();
  snprintf(p, sizeof(p), "%s/cat/ord.bin", gBase);
  FILE *f = fopen(p, "r+b"); fseek(f, 6, SEEK_SET); fputc(1, f);
  fseek(f, 8, SEEK_SET); uint16_t junk = 7; fwrite(&junk, 2, 1, f); fclose(f);
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
  TEST_ASSERT_TRUE(viewIds() == before);
  // interrupted swap: only ord.tmp left
  catEnd();
  char q[300]; snprintf(q, sizeof(q), "%s/cat/ord.tmp", gBase);
  ::rename(p, q);
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
  TEST_ASSERT_TRUE(viewIds() == before);
}

static void test_index_grows_past_initial_capacity() {
  for (int i = 0; i < 700; i++) { char id[24]; snprintf(id, sizeof(id), "-P%018d", i); TEST_ASSERT_TRUE(catAdd(meta(id, i, i)) >= 0); }
  for (int i = 0; i < 700; i++) { char id[24]; snprintf(id, sizeof(id), "-P%018d", i); TEST_ASSERT_EQUAL(i, catFind(id)); }
  for (int i = 0; i < 700; i += 2) { char id[24]; snprintf(id, sizeof(id), "-P%018d", i); TEST_ASSERT_TRUE(catRemove(catFind(id), false)); }
  for (int i = 0; i < 700; i++) {
    char id[24]; snprintf(id, sizeof(id), "-P%018d", i);
    TEST_ASSERT_EQUAL(i % 2 ? i : -1, catFind(id));
  }
  TEST_ASSERT_EQUAL(350, catViewCount());
}

// ── deviceState streaming parser ────────────────────────────────────────────
struct Collect { std::vector<std::string> ids; std::vector<int64_t> ords; };
static void collectFn(const SrvTrack &t, void *ctx) {
  ((Collect *)ctx)->ids.push_back(t.trackId);
  ((Collect *)ctx)->ords.push_back(t.playOrder);
}

static DsResult parseStr(const std::string &s, Collect &c, DsConfig &cfg) {
  MemSource src(s.data(), s.size());
  DsStats st;
  return dsParseStream(src, cfg, collectFn, &c, &st);
}

static void test_parser_full_body_with_unknown_keys_and_config() {
  std::string s =
      "{\"deviceId\":\"dev\",\"n\":12,\"neg\":-3.5e2,\"ok\":true,\"x\":null,\"nest\":{\"a\":[1,{\"b\":\"}\"}]},"
      "\"config\":{\"name\":\"T\",\"brightnessPct\":40,\"volumePct\":55,\"oledTimeoutSec\":30,\"sleepTimeoutSec\":600,\"touchSensitivity\":7},"
      "\"tracks\":[{\"trackId\":\"a\",\"label\":\"A \\\"q\\\"\",\"fileUrl\":\"https://x/a.mp3\",\"sentAt\":1793125676199,"
      "\"playOrder\":-1793125676199,\"durationSeconds\":412.872,\"pinned\":false,\"senderName\":\"Z\",\"inQueue\":true},"
      " {\"trackId\":\"b\",\"fileUrl\":\"u\",\"sentAt\":5} , 17, {\"trackId\":\"c\"}],\"tail\":[]}";
  Collect c; DsConfig cfg;
  TEST_ASSERT_EQUAL(DS_OK, parseStr(s, c, cfg));
  TEST_ASSERT_EQUAL(3, (int)c.ids.size());
  TEST_ASSERT_EQUAL_STRING("a", c.ids[0].c_str());
  TEST_ASSERT_TRUE(c.ords[0] == -1793125676199LL);   // signed 64-bit survives
  TEST_ASSERT_TRUE(c.ords[1] == 5);                  // missing playOrder -> sentAt
  TEST_ASSERT_TRUE(cfg.present && cfg.hasVolume && cfg.volumePct == 55 && cfg.sleepTimeoutSec == 600);
  TEST_ASSERT_TRUE(cfg.hasTouchSensitivity && cfg.touchSensitivity == 7);   // 3.7.24
  TEST_ASSERT_FALSE(cfg.hasPressDropPct);                                    // 3.7.25 key absent
  TEST_ASSERT_EQUAL_UINT16(70, dsConfigPressDropX10(cfg));                   // old server: level 7 -> 7.0 %
}

// ── 3.7.25: physical touchPressDropPct in deviceState + /config/device.json ─
static DsConfig cfgOf(const char *configJson) {
  std::string s = std::string("{\"config\":") + configJson + ",\"tracks\":[]}";
  Collect c; DsConfig cfg;
  TEST_ASSERT_EQUAL(DS_OK, parseStr(s, c, cfg));
  TEST_ASSERT_TRUE(cfg.present);
  return cfg;
}

static void test_3725_deviceState_press_drop_resolution() {
  // 3.7.25 server: the physical value wins over the compat level next to it.
  DsConfig a = cfgOf("{\"brightnessPct\":40,\"volumePct\":55,\"oledTimeoutSec\":30,\"sleepTimeoutSec\":600,"
                     "\"touchPressDropPct\":14.5,\"touchSensitivity\":3}");
  TEST_ASSERT_TRUE(a.hasPressDropPct && a.hasTouchSensitivity && a.hasSleepTimeout);   // 6 keys fit the pool
  TEST_ASSERT_EQUAL_UINT16(145, dsConfigPressDropX10(a));
  // integer JSON number
  TEST_ASSERT_EQUAL_UINT16(120, dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":12}")));
  // null (= default) with the compat level 5 -> default
  DsConfig n = cfgOf("{\"touchPressDropPct\":null,\"touchSensitivity\":5}");
  TEST_ASSERT_FALSE(n.hasPressDropPct);
  TEST_ASSERT_EQUAL_UINT16(0, dsConfigPressDropX10(n));
  // nothing at all -> default (a future server without the compat key)
  TEST_ASSERT_EQUAL_UINT16(0, dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":null}")));
  TEST_ASSERT_EQUAL_UINT16(0, dsConfigPressDropX10(cfgOf("{}")));
  // firmware clamps again: out of range / junk
  TEST_ASSERT_EQUAL_UINT16(250, dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":99.9}")));
  TEST_ASSERT_EQUAL_UINT16(40,  dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":0.5}")));
  TEST_ASSERT_EQUAL_UINT16(0,   dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":-3}")));
  TEST_ASSERT_EQUAL_UINT16(0,   dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":\"12\"}")));   // string: ignored
  TEST_ASSERT_EQUAL_UINT16(103, dsConfigPressDropX10(cfgOf("{\"touchPressDropPct\":10.26}")));   // 0.1 % steps
  // a 3.7.24 server (level only), every level
  const uint16_t want[10] = {0, 200, 170, 145, 120, 0, 85, 70, 55, 40};
  for (int lv = 1; lv <= 9; lv++) {
    char b[64]; snprintf(b, sizeof(b), "{\"touchSensitivity\":%d}", lv);
    TEST_ASSERT_EQUAL_UINT16(want[lv], dsConfigPressDropX10(cfgOf(b)));
  }
}

static void test_3725_device_json_parse_format_and_migration() {
  char buf[192];
  // round trip, every value the firmware can hold
  for (uint16_t x10 = 0; x10 <= 260; x10++) {
    uint16_t want = touchDropClampX10(x10);
    int n = deviceConfigFormat(buf, sizeof(buf), x10, "3.7.25", 1793713310UL);
    TEST_ASSERT_TRUE(n > 0 && n < 120);
    DevCfgRead r = deviceConfigParse(buf, (size_t)n);
    TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
    TEST_ASSERT_EQUAL_UINT16(want, r.pressDropX10);
  }
  int n = deviceConfigFormat(buf, sizeof(buf), 145, "3.7.25", 7);
  TEST_ASSERT_EQUAL_STRING("{\"touchPressDropPct\":14.5,\"fw\":\"3.7.25\",\"savedAt\":7}\n", buf);
  deviceConfigFormat(buf, sizeof(buf), 0, "3.7.25", 7);
  TEST_ASSERT_EQUAL_STRING("{\"touchPressDropPct\":null,\"fw\":\"3.7.25\",\"savedAt\":7}\n", buf);
  TEST_ASSERT_EQUAL(-1, deviceConfigFormat(buf, 20, 145, "3.7.25", 7));   // too small: refused, not cut
  (void)n;
  // a 3.7.24 file holds a level -> converted (5 = default)
  const char *f24 = "{\"touchSensitivity\":7,\"fw\":\"3.7.24\",\"savedAt\":1793700000}\n";
  DevCfgRead r = deviceConfigParse(f24, strlen(f24));
  TEST_ASSERT_EQUAL(DEVCFG_LEGACY_LEVEL, r.kind);
  TEST_ASSERT_EQUAL_INT32(7, r.legacyLevel);
  TEST_ASSERT_EQUAL_UINT16(70, r.pressDropX10);
  const char *f5 = "{\"touchSensitivity\":5,\"fw\":\"3.7.24\",\"savedAt\":1}";
  r = deviceConfigParse(f5, strlen(f5));
  TEST_ASSERT_EQUAL(DEVCFG_LEGACY_LEVEL, r.kind);
  TEST_ASSERT_EQUAL_UINT16(0, r.pressDropX10);
  const char *f99 = "{\"touchSensitivity\":99}";   // 3.7.24 clamped junk to 9
  TEST_ASSERT_EQUAL_UINT16(40, deviceConfigParse(f99, strlen(f99)).pressDropX10);
  // physical wins if both are there; out-of-range physical is clamped
  const char *both = "{\"touchPressDropPct\":8.5,\"touchSensitivity\":1}";
  r = deviceConfigParse(both, strlen(both));
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind); TEST_ASSERT_EQUAL_UINT16(85, r.pressDropX10);
  const char *big = "{\"touchPressDropPct\":60}";
  TEST_ASSERT_EQUAL_UINT16(250, deviceConfigParse(big, strlen(big)).pressDropX10);
  // unusable -> NONE (main.cpp then falls back to NVS and rewrites the card)
  const char *bad[] = {"", "{", "[]", "{}", "{\"touchPressDropPct\":\"x\"}", "{\"touchSensitivity\":\"7\"}", "null"};
  for (const char *b : bad) TEST_ASSERT_EQUAL(DEVCFG_NONE, deviceConfigParse(b, strlen(b)).kind);
  TEST_ASSERT_EQUAL(DEVCFG_NONE, deviceConfigParse(nullptr, 0).kind);
}

static void test_parser_never_ok_on_malformed_or_partial() {
  Collect c; DsConfig cfg;
  std::string good = "{\"config\":{},\"tracks\":[{\"trackId\":\"a\",\"fileUrl\":\"u\"},{\"trackId\":\"b\",\"fileUrl\":\"u\"}]}";
  TEST_ASSERT_EQUAL(DS_OK, parseStr(good, c, cfg));
  // every truncation point must be rejected (a cut body never prunes)
  for (size_t cut = 0; cut < good.size(); cut++) {
    Collect cc; DsConfig cf;
    TEST_ASSERT_NOT_EQUAL(DS_OK, parseStr(good.substr(0, cut), cc, cf));
  }
  TEST_ASSERT_EQUAL(DS_NO_TRACKS, parseStr("{\"config\":{}}", c, cfg));
  TEST_ASSERT_EQUAL(DS_NO_TRACKS, parseStr("{\"tracks\":{\"a\":1}}", c, cfg));
  TEST_ASSERT_EQUAL(DS_NO_TRACKS, parseStr("{\"tracks\":null}", c, cfg));
  TEST_ASSERT_EQUAL(DS_JSON_ERROR, parseStr("<html>Hosting 404</html>", c, cfg));
  TEST_ASSERT_EQUAL(DS_JSON_ERROR, parseStr("{\"tracks\":[{\"trackId\":\"a\",}]}", c, cfg));
  TEST_ASSERT_EQUAL(DS_JSON_ERROR, parseStr("{\"tracks\":[{\"trackId\":\"a\"} {\"trackId\":\"b\"}]}", c, cfg));
  Collect e; TEST_ASSERT_EQUAL(DS_OK, parseStr("{\"tracks\":[]}", e, cfg));   // empty but valid
  TEST_ASSERT_EQUAL(0, (int)e.ids.size());
}

// ── Sync (parse -> upsert -> prune) ─────────────────────────────────────────
static void upsertFn(const SrvTrack &t, void *) { catSyncUpsert(t); }

static std::string trackJson(const char *id, int64_t ord, uint64_t sentAt, bool pinned, const char *url = nullptr) {
  char b[700];
  snprintf(b, sizeof(b),
           "{\"trackId\":\"%s\",\"durationSeconds\":412.872,\"fileUrl\":\"%s\",\"inQueue\":true,"
           "\"label\":\"Tale %s - a reasonably long title\",\"playOrder\":%lld,\"played\":false,"
           "\"senderName\":\"Zvika Markfeld\",\"senderUid\":\"hGsTyD7dVzMgsrQUhmCkHyaLMJ02\",\"sentAt\":%llu%s}",
           id, url ? url : (std::string("https://storage.googleapis.com/<project-id>-talelight-audio/TESTunitB000000000000000/") + id + ".mp3").c_str(),
           id, (long long)ord, (unsigned long long)sentAt, pinned ? ",\"pinned\":true" : "");
  return b;
}
static std::string body(const std::vector<std::string> &tracks) {
  std::string s = "{\"deviceId\":\"TESTunitB000000000000000\",\"config\":{\"name\":\"TaleLight\",\"brightnessPct\":40,"
                  "\"volumePct\":50,\"oledTimeoutSec\":30,\"sleepTimeoutSec\":300},\"tracks\":[";
  for (size_t i = 0; i < tracks.size(); i++) { if (i) s += ","; s += tracks[i]; }
  return s + "]}";
}

static DsResult runSync(const std::string &b, bool downloadAll = true) {
  catSyncBegin();
  MemSource src(b.data(), b.size());
  DsConfig cfg; DsStats st;
  DsResult r = dsParseStream(src, cfg, upsertFn, nullptr, &st);
  if (r != DS_OK) { catSyncAbort(); catPendingClose(); return r; }
  catSyncPrune();
  if (catPendingOpen()) {
    int slot; char url[512];
    while (catPendingNext(slot, url, sizeof(url))) {
      TrackMeta m; catGet(slot, m);
      if (downloadAll) { touchFile(m.trackId); catSetFileState(slot, true, false); }
      else catSetFileState(slot, false, true);
    }
  }
  catPendingClose();
  return r;
}

static void test_sync_adds_downloads_orders_and_prunes() {
  std::vector<std::string> t = {trackJson("p", 1, 10, true), trackJson("n2", -300, 300, false),
                                trackJson("n1", -200, 200, false), trackJson("o", 2, 5, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  std::vector<std::string> want = {"p", "n2", "n1", "o"};
  TEST_ASSERT_TRUE(viewIds() == want);
  TEST_ASSERT_EQUAL(4, catSyncStats.pending);
  // second sync: n1 deleted server-side, nothing to download
  t.erase(t.begin() + 2);
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  TEST_ASSERT_EQUAL(0, catSyncStats.pending);
  TEST_ASSERT_EQUAL(1, catSyncStats.pruned);
  TEST_ASSERT_FALSE(fileThere("n1"));
  want = {"p", "n2", "o"};
  TEST_ASSERT_TRUE(viewIds() == want);
}

// 3.7.48 (t_4d10d8d9): Zvika's unit -- a card holding tales from before a
// flash erase, an unactivated light (its 401 deviceState never prunes), then
// the first sync after the activation: every old tale goes, the one new tale
// is downloaded, and right after that sync -- no reboot, no catalog reload --
// the list's first row IS the new tale, with its file at the path the player
// opens.
static void test_3748_first_sync_after_activation_is_playable_at_once() {
  std::vector<std::string> old = {trackJson("old1", 1, 10, false), trackJson("old2", 2, 20, true),
                                  trackJson("old3", 3, 30, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(old)));
  TEST_ASSERT_EQUAL(3, catViewCount());
  // the new tale (sentAt 10:54:30, playOrder -sentAt as the web app sends it)
  std::vector<std::string> now = {trackJson("-P7qO3F1nqAv_k6QWhXy", -1796208870971LL, 1796208870971ULL, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(now)));
  TEST_ASSERT_EQUAL(3, catSyncStats.pruned);
  TEST_ASSERT_EQUAL(1, catSyncStats.added);
  TEST_ASSERT_FALSE(fileThere("old1") || fileThere("old2") || fileThere("old3"));
  // what main.cpp's buildView() + selectView(0) + startSelected() read
  TEST_ASSERT_EQUAL(1, catViewCount());
  const int slot = catViewSlot(0);
  TEST_ASSERT_TRUE(slot >= 0);
  TrackMeta m;
  TEST_ASSERT_TRUE(catGet(slot, m));
  TEST_ASSERT_EQUAL_STRING("-P7qO3F1nqAv_k6QWhXy", m.trackId);
  TEST_ASSERT_TRUE(m.hasFile);
  TEST_ASSERT_FALSE(m.failed);
  TEST_ASSERT_TRUE(fileThere(m.trackId));
  TEST_ASSERT_EQUAL(slot, catFind(m.trackId));
  TEST_ASSERT_EQUAL(0, catViewPosOf(slot));
}

// 3.7.52: labels are UTF-8 and up to CAT_LABEL_LEN - 1 = 111 bytes. A label
// longer than that is cut at a character boundary (never mid-character), and
// a repeat sync of the same long label leaves the record alone (it compares
// the label as stored, not the raw server text).
static std::string labelTrackJson(const char *id, const std::string &label) {
  return std::string("{\"trackId\":\"") + id + "\",\"fileUrl\":\"https://x/" + id +
         ".mp3\",\"label\":\"" + label + "\",\"playOrder\":1,\"sentAt\":1}";
}
static bool validUtf8Tail(const char *s) {
  size_t n = strlen(s);
  if (!n) return true;
  size_t i = n;   // find the last lead byte, check its sequence is complete
  while (i > 0 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) i--;
  if (i == 0) return false;
  uint8_t b = (uint8_t)s[i - 1];
  size_t need = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : 4;
  return n - (i - 1) == need;
}
static void test_3752_utf8_labels_cut_on_boundary_and_stable() {
  TEST_ASSERT_EQUAL(112, CAT_LABEL_LEN);
  // 110 ASCII + "é" (2 B) -> byte 111 would split é: stored as the 110 ASCII
  std::string a(110, 'a');
  // 37 x "Ж" (2 B) = 74 B + "…" x 13 (3 B) = 39 B -> 113 B: cut after 37 Ж + 12 …
  std::string zh;
  for (int i = 0; i < 37; i++) zh += "\xD0\x96";
  for (int i = 0; i < 13; i++) zh += "\xE2\x80\xA6";
  std::string greek = "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC";   // Ελληνικά
  std::vector<std::string> t = {labelTrackJson("u1", a + "\xC3\xA9"), labelTrackJson("u2", zh),
                                labelTrackJson("u3", greek)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  TrackMeta m;
  TEST_ASSERT_TRUE(catGet(catFind("u1"), m));
  TEST_ASSERT_EQUAL_STRING(a.c_str(), m.label);
  TEST_ASSERT_TRUE(catGet(catFind("u2"), m));
  TEST_ASSERT_EQUAL_UINT(74 + 36, strlen(m.label));
  TEST_ASSERT_TRUE(validUtf8Tail(m.label));
  TEST_ASSERT_EQUAL_MEMORY(zh.data(), m.label, 110);
  TEST_ASSERT_TRUE(catGet(catFind("u3"), m));
  TEST_ASSERT_EQUAL_STRING(greek.c_str(), m.label);
  // same body again: nothing to write
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  TEST_ASSERT_EQUAL(0, catSyncStats.updated);
  TEST_ASSERT_EQUAL(3, catSyncStats.unchanged);
  // a 3.7.51-era record (label cut by BYTES at 95, mid-character) is
  // replaced by the boundary-cut 111-byte form once, then stays put
  int s = catFind("u2");
  TEST_ASSERT_TRUE(catGet(s, m));
  memset(m.label, 0, sizeof(m.label));
  memcpy(m.label, zh.data(), 94);   // 37 x Ж + 6 x … + 2 bytes of the 7th … (cut mid-character)
  TEST_ASSERT_TRUE(catPut(s, m));
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  TEST_ASSERT_EQUAL(1, catSyncStats.updated);
  TEST_ASSERT_TRUE(catGet(s, m));
  TEST_ASSERT_EQUAL_UINT(110, strlen(m.label));
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  TEST_ASSERT_EQUAL(0, catSyncStats.updated);
  // catCopyUtf8 at every cut point of the mixed label
  for (size_t n = 1; n <= zh.size() + 1; n++) {
    char buf[200];
    size_t k = catCopyUtf8(buf, zh.c_str(), n);
    TEST_ASSERT_TRUE(k < n);
    TEST_ASSERT_EQUAL_UINT(k, strlen(buf));
    TEST_ASSERT_TRUE(validUtf8Tail(buf));
  }
}

static void test_sync_malformed_never_prunes() {
  std::vector<std::string> t = {trackJson("a", 1, 1, false), trackJson("b", 2, 2, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  std::string cut = body({trackJson("a", 1, 1, false)});
  cut = cut.substr(0, cut.size() - 10);                      // truncated body
  TEST_ASSERT_EQUAL(DS_JSON_ERROR, runSync(cut));
  TEST_ASSERT_EQUAL(2, catCount());
  TEST_ASSERT_EQUAL(DS_NO_TRACKS, runSync("{\"deviceId\":\"x\"}"));
  TEST_ASSERT_EQUAL(2, catCount());
  TEST_ASSERT_TRUE(fileThere("a") && fileThere("b"));
  TEST_ASSERT_EQUAL(DS_OK, runSync("{\"tracks\":[]}"));   // valid empty list does prune
  TEST_ASSERT_EQUAL(0, catCount());
}

static void test_sync_stub_entries_and_duplicates() {
  std::vector<std::string> t = {trackJson("a", 1, 1, false), trackJson("b", 2, 2, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  // b is now a content-less stub {wasPlayed} (syncPlayed re-creates those): pruned
  // a appears twice: processed once, no second download
  std::vector<std::string> t2 = {trackJson("a", 1, 1, false), "{\"trackId\":\"b\",\"wasPlayed\":true}",
                                 trackJson("a", 1, 1, false), trackJson("c", 3, 3, false), trackJson("c", 3, 3, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t2)));
  TEST_ASSERT_EQUAL(2, catSyncStats.duplicates);
  TEST_ASSERT_EQUAL(1, catSyncStats.ignored);
  TEST_ASSERT_EQUAL(1, catSyncStats.pending);   // only c
  std::vector<std::string> want = {"a", "c"};
  TEST_ASSERT_TRUE(viewIds() == want);
}

static void test_sync_local_unreported_pin_wins_and_server_pin_applies() {
  std::vector<std::string> t = {trackJson("a", 1, 1, false), trackJson("b", 2, 2, false)};
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  int b = catFind("b");
  TrackMeta m; catGet(b, m); m.pinned = true; catPut(b, m);   // local pin, not reported yet
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));                  // server still says unpinned
  catGet(b, m); TEST_ASSERT_TRUE(m.pinned); TEST_ASSERT_FALSE(m.reportedPinned);
  std::vector<std::string> want = {"b", "a"};
  TEST_ASSERT_TRUE(viewIds() == want);
  // server pins a (reported state in sync with local) -> applied
  t[0] = trackJson("a", 1, 1, true);
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  int a = catFind("a"); catGet(a, m); TEST_ASSERT_TRUE(m.pinned && m.reportedPinned);
  // server reorders: playOrder follows
  t[0] = trackJson("a", 9, 1, true);
  TEST_ASSERT_EQUAL(DS_OK, runSync(body(t)));
  catGet(a, m); TEST_ASSERT_TRUE(m.playOrder == 9);
}

static void test_failed_download_hidden_and_retried() {
  TEST_ASSERT_EQUAL(DS_OK, runSync(body({trackJson("a", 1, 1, false)}), false));
  TEST_ASSERT_EQUAL(1, catCount()); TEST_ASSERT_EQUAL(0, catViewCount());
  TEST_ASSERT_EQUAL(DS_OK, runSync(body({trackJson("a", 1, 1, false)}), true));
  TEST_ASSERT_EQUAL(1, catSyncStats.pending);
  TEST_ASSERT_EQUAL(1, catViewCount());
}

static void test_fabricated_tales_survive_sync_until_unfab() {
  TEST_ASSERT_EQUAL(DS_OK, runSync(body({trackJson("a", 1, 1, false)})));
  TEST_ASSERT_EQUAL(50, catFabricate(50));
  TEST_ASSERT_EQUAL(51, catViewCount());
  TEST_ASSERT_EQUAL(DS_OK, runSync(body({trackJson("a", 1, 1, false)})));
  TEST_ASSERT_EQUAL(51, catCount());
  TEST_ASSERT_EQUAL(50, catUnfabricate());
  TEST_ASSERT_EQUAL(1, catViewCount());
}

static void test_ceiling_refuses_and_flags() {
  catFabricate(CAT_MAX_TALES);
  TEST_ASSERT_EQUAL(CAT_MAX_TALES, catCount());
  TEST_ASSERT_EQUAL(DS_OK, runSync(body({trackJson("a", 1, 1, false)})));
  TEST_ASSERT_EQUAL(1, catSyncStats.full);
  TEST_ASSERT_TRUE(catCeilingHit());
  TEST_ASSERT_EQUAL(-1, catFind("a"));
}

// ── Migration from 3.7.19 catalog.json + rollback mirror ────────────────────
static void writeFile(const char *path, const std::string &s) {
  FILE *f = fopen(path, "wb"); fwrite(s.data(), 1, s.size(), f); fclose(f);
}
static std::string readFile(const char *path) {
  FILE *f = fopen(path, "rb"); std::string s; char b[4096]; size_t n;
  while ((n = fread(b, 1, sizeof(b), f)) > 0) s.append(b, n);
  fclose(f); return s;
}

static int importPath(const char *p) {
  TEST_ASSERT_TRUE(gIo.open(CH_AUX, p, CM_READ));
  CatFileSource src(&gIo, CH_AUX);
  int n = catImportJson(src);
  gIo.close(CH_AUX);
  return n;
}

static void test_migrate_legacy_catalog_json() {
  // 3.7.19 shape, incl. legacy entries (no ord/rep/prep, "fav")
  std::string js =
      "{\"tracks\":[{\"id\":\"x1\",\"label\":\"One\",\"sentAt\":100,\"ord\":-100,\"dur\":12.5,\"played\":true,"
      "\"rep\":false,\"pin\":false,\"prep\":false,\"pos\":33,\"failed\":false},"
      "{\"id\":\"x2\",\"label\":\"Two\",\"sentAt\":50,\"dur\":3,\"played\":true,\"fav\":true,\"pos\":0,\"failed\":false},"
      "{\"id\":\"x3\",\"label\":\"Three\",\"sentAt\":70,\"ord\":4,\"failed\":true}]}";
  char p[300]; snprintf(p, sizeof(p), "%s/catalog.json", gBase);
  writeFile(p, js);
  touchFile("x1"); touchFile("x2"); touchFile("x3");
  TEST_ASSERT_EQUAL(3, importPath(p));
  TrackMeta m;
  catGet(catFind("x1"), m);
  TEST_ASSERT_TRUE(m.fullyPlayed && !m.reportedPlayed && m.resumePosSec == 33 && m.playOrder == -100 && m.hasFile);
  catGet(catFind("x2"), m);
  TEST_ASSERT_TRUE(m.pinned && !m.reportedPinned && m.reportedPlayed && m.playOrder == 50);
  catGet(catFind("x3"), m);
  TEST_ASSERT_TRUE(m.failed);
  std::vector<std::string> want = {"x2", "x1"};      // x3 failed -> hidden
  TEST_ASSERT_TRUE(viewIds() == want);
}

static void test_mirror_is_3719_readable_and_detects_rollback() {
  for (int i = 0; i < 100; i++) {
    char id[24]; snprintf(id, sizeof(id), "-P4ybbBFitrDlm%05d", i);
    TrackMeta m = meta(id, -1793125676199LL + i, 1793125676199ULL - i, i == 7);
    snprintf(m.label, sizeof(m.label), "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d \"quoted\" \\ tale number %d with a very long title for the marquee", i);
    m.resumePosSec = i; m.fullyPlayed = i % 2;
    catAdd(m);
  }
  char p[300]; snprintf(p, sizeof(p), "%s/catalog.json", gBase);
  TEST_ASSERT_TRUE(catWriteMirror(p));
  TEST_ASSERT_TRUE(catMirrorIsCurrent(p));
  // 3.7.19's catalogLoad(): DynamicJsonDocument(CATALOG_JSON_CAPACITY) from the file
  std::string js = readFile(p);
  const size_t CAP = JSON_ARRAY_SIZE(64) + 64 * JSON_OBJECT_SIZE(11) + 4096;
  DynamicJsonDocument doc(CAP);
  DeserializationError err = deserializeJson(doc, js);
  TEST_ASSERT_EQUAL_STRING("Ok", err.c_str());
  JsonArray arr = doc["tracks"];
  TEST_ASSERT_TRUE(arr.size() > 0 && arr.size() <= 64);
  TEST_ASSERT_EQUAL_STRING("-P4ybbBFitrDlm00007", arr[0]["id"]);     // pinned first, list order
  TEST_ASSERT_TRUE((int64_t)arr[1]["ord"].as<long long>() == -1793125676199LL);
  // 3.7.19 rewrites catalog.json (no "mirror" key) -> not current -> merge it back
  std::string as3719 = "{\"tracks\":[{\"id\":\"-P4ybbBFitrDlm00003\",\"label\":\"x\",\"sentAt\":1,\"ord\":-5,"
                       "\"dur\":1,\"played\":true,\"rep\":true,\"pin\":false,\"prep\":false,\"pos\":99,\"failed\":false},"
                       "{\"id\":\"NEW\",\"label\":\"n\",\"sentAt\":2,\"ord\":-6,\"dur\":1,\"played\":false,\"rep\":false,"
                       "\"pin\":false,\"prep\":false,\"pos\":0,\"failed\":false}]}";
  writeFile(p, as3719);
  TEST_ASSERT_FALSE(catMirrorIsCurrent(p));
  touchFile("NEW");
  TEST_ASSERT_EQUAL(2, importPath(p));
  TrackMeta m; catGet(catFind("-P4ybbBFitrDlm00003"), m);
  TEST_ASSERT_EQUAL(99, m.resumePosSec);
  TEST_ASSERT_TRUE(catFind("NEW") >= 0);
  TEST_ASSERT_EQUAL(101, catCount());                 // tales beyond 3.7.19's 64 kept
}

// No card mounted: a sync must still run (config, OTA) without touching I/O.
static void test_no_card_sync_is_inert() {
  catEnd();
  catSyncBegin();
  std::string b = body({trackJson("a", 1, 1, false)});
  MemSource src(b.data(), b.size());
  DsConfig cfg; DsStats st;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, upsertFn, nullptr, &st));
  TEST_ASSERT_EQUAL(0, catSyncPrune());
  TEST_ASSERT_FALSE(catPendingOpen());
  catSyncAbort(); catPendingClose();
  TEST_ASSERT_EQUAL(0, catViewCount());
  TEST_ASSERT_EQUAL(-1, catFind("a"));
  TEST_ASSERT_TRUE(cfg.present);
}

// ── Scale: 10 / 64 / 300 / 1000 tales ───────────────────────────────────────
static double msSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

static void test_scale_report() {
  const int Ns[] = {10, 64, 300, 1000};
  printf("\n[scale] N | body KB | parse+upsert ms (host) | SD ops parse | elem pool B | C++ news | "
         "prune+sort ms | knob step: reads (bytes) avg/max | window load reads | order ok\n");
  for (int N : Ns) {
    freshBase();
    TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
    std::vector<std::string> t;
    for (int i = 0; i < N; i++) {
      char id[24]; snprintf(id, sizeof(id), "-P%018d", i);
      uint64_t sentAt = 1790000000000ULL + (uint64_t)i * 3600000ULL;
      int64_t ord = (i % 5 == 0) ? (int64_t)(i + 1) : -(int64_t)sentAt;
      t.push_back(trackJson(id, ord, sentAt, i % 41 == 0));
    }
    std::string b = body(t);
    // first sync: everything new (files "downloaded")
    auto tf = std::chrono::steady_clock::now();
    CatStats f0 = catStats;
    TEST_ASSERT_EQUAL(DS_OK, runSync(b));
    double firstMs = msSince(tf);
    uint32_t firstOps = (catStats.reads - f0.reads) + (catStats.writes - f0.writes);
    auto tr = std::chrono::steady_clock::now();
    CatStats r0 = catStats;
    TEST_ASSERT_TRUE(catRebuildOrder());
    double rebuildMs = msSince(tr);
    uint32_t rebuildOps = (catStats.reads - r0.reads) + (catStats.writes - r0.writes);
    // second sync = the steady state that matters: measure it
    catStats = CatStats{};
    long news0 = gNews;
    auto t0 = std::chrono::steady_clock::now();
    catSyncBegin();
    MemSource src(b.data(), b.size());
    DsConfig cfg; DsStats st;
    TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, upsertFn, nullptr, &st));
    double parseMs = msSince(t0);
    CatStats parseOps = catStats;
    auto t1 = std::chrono::steady_clock::now();
    catSyncPrune();
    double pruneMs = msSince(t1);
    catPendingClose();
    long news = gNews - news0;
    TEST_ASSERT_EQUAL(0, news);
    TEST_ASSERT_EQUAL(N, catViewCount());
    // order check against a reference sort
    std::vector<std::pair<std::tuple<int, int64_t, uint64_t>, std::string>> ref;
    for (int i = 0; i < N; i++) {
      char id[24]; snprintf(id, sizeof(id), "-P%018d", i);
      uint64_t sentAt = 1790000000000ULL + (uint64_t)i * 3600000ULL;
      int64_t ord = (i % 5 == 0) ? (int64_t)(i + 1) : -(int64_t)sentAt;
      ref.push_back({{(i % 41 == 0) ? 0 : 1, ord, sentAt}, id});
    }
    std::sort(ref.begin(), ref.end());
    std::vector<std::string> v = viewIds();
    bool orderOk = v.size() == ref.size();
    for (size_t i = 0; orderOk && i < v.size(); i++) orderOk = v[i] == ref[i].second;
    TEST_ASSERT_TRUE(orderOk);
    // knob steps: what main.cpp's browser does per step (selected record +
    // a 4-row window when the window scrolls)
    uint32_t maxR = 0, maxB = 0, sumR = 0, sumB = 0, winReads = 0;
    int top = 0;
    for (int sel = 0; sel < N; sel++) {
      CatStats s0 = catStats;
      TrackMeta m; catGet(catViewSlot(sel), m);
      if (sel >= top + 4 || sel == 0) {
        top = sel >= 4 ? sel - 3 : 0;
        CatStats w0 = catStats;
        for (int r = 0; r < 4 && top + r < N; r++) { TrackMeta rm; catGet(catViewSlot(top + r), rm); }
        winReads = catStats.reads - w0.reads;
      }
      uint32_t dr = catStats.reads - s0.reads, db = catStats.bytesRead - s0.bytesRead;
      sumR += dr; sumB += db; if (dr > maxR) maxR = dr; if (db > maxB) maxB = db;
    }
    printf("[scale] %4d | %7.1f | %8.1f | %6u r %6u w | %5u | %ld | %7.1f | %.1f (%.0f) / %u (%u) | %u | %s\n", N,
           b.size() / 1024.0, parseMs, parseOps.reads, parseOps.writes, st.maxDocBytes, news, pruneMs,
           (double)sumR / N, (double)sumB / N, maxR, maxB, winReads, orderOk ? "yes" : "NO");
    printf("[scale] %4d   first sync (all new): %.1f ms host, %u SD ops | full order rebuild: %.1f ms host, %u SD ops\n",
           N, firstMs, firstOps, rebuildMs, rebuildOps);
    catEnd();
    rmTree(gBase);
  }
  freshBase();
  TEST_ASSERT_TRUE(catBegin(&gIo, gBase));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_add_find_get_remove_and_slot_reuse);
  RUN_TEST(test_sort_pinned_then_signed_playorder_then_sentat);
  RUN_TEST(test_view_only_shows_visible_and_file_state_moves_in);
  RUN_TEST(test_put_pin_toggle_moves_row_and_keeps_state);
  RUN_TEST(test_persistence_and_repair);
  RUN_TEST(test_index_grows_past_initial_capacity);
  RUN_TEST(test_parser_full_body_with_unknown_keys_and_config);
  RUN_TEST(test_parser_never_ok_on_malformed_or_partial);
  RUN_TEST(test_3725_deviceState_press_drop_resolution);
  RUN_TEST(test_3725_device_json_parse_format_and_migration);
  RUN_TEST(test_sync_adds_downloads_orders_and_prunes);
  RUN_TEST(test_3748_first_sync_after_activation_is_playable_at_once);
  RUN_TEST(test_3752_utf8_labels_cut_on_boundary_and_stable);
  RUN_TEST(test_sync_malformed_never_prunes);
  RUN_TEST(test_sync_stub_entries_and_duplicates);
  RUN_TEST(test_sync_local_unreported_pin_wins_and_server_pin_applies);
  RUN_TEST(test_failed_download_hidden_and_retried);
  RUN_TEST(test_fabricated_tales_survive_sync_until_unfab);
  RUN_TEST(test_ceiling_refuses_and_flags);
  RUN_TEST(test_migrate_legacy_catalog_json);
  RUN_TEST(test_mirror_is_3719_readable_and_detects_rollback);
  RUN_TEST(test_no_card_sync_is_inert);
  RUN_TEST(test_scale_report);
  return UNITY_END();
}
