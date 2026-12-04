// Host-side tests for FW 3.7.42: a deleted light resets itself to a new device
// (src/deleted_reset.cpp) -- pio test -e native -f test_deleted_reset
#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include "deleted_reset.h"

static const char *OK_BODY = "{\"error\":\"device_deleted\"}";
static bool del(int code, const char *auth, const char *ct, const char *body) {
  return tlIsDeletedResponse(code, auth, ct, body, body ? strlen(body) : 0);
}

// ── what counts as the server's "device deleted" answer ─────────────────────
void test_deleted_answer_exact(void) {
  TEST_ASSERT_TRUE(del(410, "deleted", "application/json; charset=utf-8", OK_BODY));
  TEST_ASSERT_TRUE(del(410, "deleted", "application/json", OK_BODY));
  TEST_ASSERT_TRUE(del(410, "deleted", "application/json", "{ \"error\" : \"device_deleted\" , \"x\":1}"));
}

void test_deleted_answer_needs_all_markers(void) {
  // status: 5xx / other 4xx / 200 / transport failures never count
  const int codes[] = {200, 400, 401, 403, 404, 409, 429, 500, 502, 503, 504, -1, -11, 0};
  for (int c : codes) TEST_ASSERT_FALSE(del(c, "deleted", "application/json", OK_BODY));
  // header
  TEST_ASSERT_FALSE(del(410, nullptr, "application/json", OK_BODY));
  TEST_ASSERT_FALSE(del(410, "", "application/json", OK_BODY));
  TEST_ASSERT_FALSE(del(410, "ok", "application/json", OK_BODY));
  TEST_ASSERT_FALSE(del(410, "Deleted", "application/json", OK_BODY));
  // content type: an HTML / text 410 page (proxy, captive portal) is not ours
  TEST_ASSERT_FALSE(del(410, "deleted", "text/html", OK_BODY));
  TEST_ASSERT_FALSE(del(410, "deleted", nullptr, OK_BODY));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/jsonx", OK_BODY));
  // body
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", nullptr));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", ""));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "<html>Gone</html>"));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "{\"error\":\"expired\"}"));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "{\"error\":\"device_deleted_not\"}"));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "[\"device_deleted\"]"));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "\"device_deleted\""));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "{\"error\":1}"));
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", "{\"error\":\"device_deleted\""));   // cut off
  // oversized body
  std::string big = "{\"error\":\"device_deleted\",\"pad\":\"" + std::string(400, 'x') + "\"}";
  TEST_ASSERT_FALSE(del(410, "deleted", "application/json", big.c_str()));
}

// ── the 2-hit rule ───────────────────────────────────────────────────────────
void test_two_hits_at_least_5s_apart(void) {
  DelConfirm s = {};
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 1000));
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 1000 + DELETED_CONFIRM_GAP_MS - 1));   // too soon
  TEST_ASSERT_EQUAL(DEL_WIPE, delConfirmStep(s, true, 1000 + DELETED_CONFIRM_GAP_MS));
  // the firmware's own wait satisfies the gap
  TEST_ASSERT_TRUE(DELETED_CONFIRM_WAIT_MS >= DELETED_CONFIRM_GAP_MS);
}

void test_single_hit_never_wipes(void) {
  DelConfirm s = {};
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 0));
  TEST_ASSERT_EQUAL(DEL_NONE, delConfirmStep(s, false, 6000));   // e.g. a 200 or a 503 in between
  TEST_ASSERT_EQUAL(0, s.hits);
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 12000));   // counting starts over
  TEST_ASSERT_EQUAL(DEL_WIPE, delConfirmStep(s, true, 17000));
}

void test_non_deleted_answers_only(void) {
  DelConfirm s = {};
  for (int i = 0; i < 10; i++) TEST_ASSERT_EQUAL(DEL_NONE, delConfirmStep(s, false, i * 10000));
}

void test_millis_wrap(void) {
  DelConfirm s = {};
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 0xFFFFF000u));
  TEST_ASSERT_EQUAL(DEL_CONFIRM, delConfirmStep(s, true, 0x00000100u));   // 4.4 s later
  TEST_ASSERT_EQUAL(DEL_WIPE, delConfirmStep(s, true, 0x00001000u + DELETED_CONFIRM_GAP_MS));
}

// The decision as pollAndSync runs it: only (deleted, wait, deleted) wipes.
static bool decide(const int codes[2], const char *auth2 = "deleted") {
  DelConfirm s = {};
  uint32_t t = 50000;
  DelStep st = delConfirmStep(s, del(codes[0], "deleted", "application/json", OK_BODY), t);
  if (st != DEL_CONFIRM) return false;
  t += DELETED_CONFIRM_WAIT_MS;
  st = delConfirmStep(s, del(codes[1], auth2, "application/json", OK_BODY), t);
  return st == DEL_WIPE;
}
void test_sync_decision(void) {
  const int a[2] = {410, 410}; TEST_ASSERT_TRUE(decide(a));
  const int b[2] = {410, 503}; TEST_ASSERT_FALSE(decide(b));
  const int c[2] = {410, 200}; TEST_ASSERT_FALSE(decide(c));
  const int d[2] = {410, -1};  TEST_ASSERT_FALSE(decide(d));
  const int e[2] = {500, 410}; TEST_ASSERT_FALSE(decide(e));
  const int f[2] = {401, 401}; TEST_ASSERT_FALSE(decide(f));
  TEST_ASSERT_FALSE(decide(a, "activate"));
}

// ── what may be wiped ────────────────────────────────────────────────────────
void test_wipe_path_policy(void) {
  TEST_ASSERT_TRUE(tlWipePathAllowed("/messages"));
  TEST_ASSERT_TRUE(tlWipePathAllowed("/messages/abc.mp3"));
  TEST_ASSERT_TRUE(tlWipePathAllowed("/messages/cat/rec.bin"));
  TEST_ASSERT_TRUE(tlWipePathAllowed("/config/device.json"));
  TEST_ASSERT_TRUE(tlWipePathAllowed("/config/device.json.tmp"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/config"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/config/wifi.txt"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/messagesX"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/messages2/a"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/messages/../photos/a.jpg"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/messages//x"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("/photos/a.jpg"));
  TEST_ASSERT_FALSE(tlWipePathAllowed("messages/a"));
  TEST_ASSERT_FALSE(tlWipePathAllowed(""));
  TEST_ASSERT_FALSE(tlWipePathAllowed(nullptr));
}

// ── the wipe on a real directory tree (the card's layout) ───────────────────
static std::string gRoot;
static void mk(const std::string &rel) { mkdir((gRoot + rel).c_str(), 0755); }
static void put(const std::string &rel) {
  FILE *f = fopen((gRoot + rel).c_str(), "wb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, rel.c_str());
  fputs("x", f);
  fclose(f);
}
static bool exists(const std::string &rel) { struct stat st; return stat((gRoot + rel).c_str(), &st) == 0; }

static void makeRoot() {
  char tmpl[] = "/tmp/tlwipeXXXXXX";
  TEST_ASSERT_NOT_NULL(mkdtemp(tmpl));
  gRoot = tmpl;
}

void test_wipe_removes_only_ours(void) {
  makeRoot();
  mk("/messages"); mk("/messages/cat"); mk("/config"); mk("/photos"); mk("/messages-old");
  for (int i = 0; i < 37; i++) put("/messages/-P7hx9KShiwstjNSXJ" + std::to_string(i) + ".mp3");   // > one pass
  put("/messages/-Pabc.part");
  put("/messages/catalog.json");
  put("/messages/cat/rec.bin"); put("/messages/cat/idx.bin"); put("/messages/cat/ord.bin");
  put("/messages/cat/catalog-pre-3.7.20.json");
  put("/config/device.json");
  put("/config/notes.txt");           // not ours
  put("/photos/a.jpg");               // not ours
  put("/messages-old/keep.mp3");      // not ours (prefix only)
  put("/readme.txt");                 // not ours
  TlWipeStats s = tlWipeTaleLightFiles(gRoot.c_str());
  TEST_ASSERT_FALSE(exists("/messages"));
  TEST_ASSERT_FALSE(exists("/config/device.json"));
  TEST_ASSERT_TRUE(exists("/config"));            // still holds the owner's file
  TEST_ASSERT_TRUE(exists("/config/notes.txt"));
  TEST_ASSERT_TRUE(exists("/photos/a.jpg"));
  TEST_ASSERT_TRUE(exists("/messages-old/keep.mp3"));
  TEST_ASSERT_TRUE(exists("/readme.txt"));
  TEST_ASSERT_EQUAL(37 + 2 + 4 + 1, s.files);
  TEST_ASSERT_EQUAL(2, s.dirs);
  TEST_ASSERT_EQUAL(0, s.failed);
  TEST_ASSERT_EQUAL(0, s.refused);
}

void test_wipe_empty_config_dir_and_missing_card_dirs(void) {
  makeRoot();
  mk("/config");
  put("/config/device.json");
  put("/config/device.json.tmp");
  TlWipeStats s = tlWipeTaleLightFiles(gRoot.c_str());
  TEST_ASSERT_FALSE(exists("/config"));           // only ours -> removed
  TEST_ASSERT_EQUAL(2, s.files);
  TEST_ASSERT_EQUAL(1, s.dirs);
  TEST_ASSERT_EQUAL(0, s.failed);
  // a second run (nothing left) is a no-op
  s = tlWipeTaleLightFiles(gRoot.c_str());
  TEST_ASSERT_EQUAL(0, s.files + s.dirs + s.failed);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_deleted_answer_exact);
  RUN_TEST(test_deleted_answer_needs_all_markers);
  RUN_TEST(test_two_hits_at_least_5s_apart);
  RUN_TEST(test_single_hit_never_wipes);
  RUN_TEST(test_non_deleted_answers_only);
  RUN_TEST(test_millis_wrap);
  RUN_TEST(test_sync_decision);
  RUN_TEST(test_wipe_path_policy);
  RUN_TEST(test_wipe_removes_only_ours);
  RUN_TEST(test_wipe_empty_config_dir_and_missing_card_dirs);
  return UNITY_END();
}
