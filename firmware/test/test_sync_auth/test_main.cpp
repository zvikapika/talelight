// FW 3.7.49 (t_fb2187b2): a deleted -> erased -> re-provisioned light's FIRST
// sync must end on the activation screen, never on "Not authorised / code 401".
//   pio test -e native -f test_sync_auth -v
//
// The field sequence (Cloud Run + RTDB, bench unit C..., 2026-12-02):
//   11:44:17Z admin delete (tombstone: the two old kids)
//   11:45:41Z first deviceState of the NEW key, X-TL-Ts = seconds since boot
//             -> functions: invalid / bad-ts -> 401, X-TL-Auth invalid, NO code
//             -> no re-sign (SNTP had set the clock while the request was in
//                flight, so the answer's X-TL-Time no longer moved it)
//             -> "Not authorised / code 401" on the OLED
//   11:45:44Z checkUpdate (firmware check after the failed sync) -> code
//   11:45:53Z.. activationState polls; 11:47:05Z activated; 11:47:10Z sync 200
// Here: a model of the sync's request + retry rules (main.cpp httpsOnce /
// httpsWithLeaseRetry / pollAndSyncCore) over the pure functions, against a
// fake server with the 3.7.48 and the 3.7.49 functions rules.
#include <unity.h>
#include <string.h>
#include "sync_auth.h"
#include "auth_canon.h"
#include "activation_flow.h"
#include "activation_screen.h"

void setUp() {}
void tearDown() {}

static const int64_t NOW = 1796211941;   // 2026-12-02T11:45:41Z

// ── the decision table ────────────────────────────────────────────────────
static void test_step_table() {
  // not a 401: the existing handling
  TEST_ASSERT_EQUAL(SAS_NONE, syncAuthStep(200, false, false, false));
  TEST_ASSERT_EQUAL(SAS_NONE, syncAuthStep(500, false, false, false));
  TEST_ASSERT_EQUAL(SAS_NONE, syncAuthStep(-1, true, true, false));
  TEST_ASSERT_EQUAL(SAS_NONE, syncAuthStep(410, false, false, true));
  // 401 + activate + code: the activation view at once, retried or not
  TEST_ASSERT_EQUAL(SAS_ACTIVATION, syncAuthStep(401, true, true, false));
  TEST_ASSERT_EQUAL(SAS_ACTIVATION, syncAuthStep(401, true, true, true));
  // 401 without a showable code: one retry, then "click to retry"
  TEST_ASSERT_EQUAL(SAS_RETRY, syncAuthStep(401, false, false, false));     // invalid / unsigned
  TEST_ASSERT_EQUAL(SAS_RETRY, syncAuthStep(401, true, false, false));      // activate, code missing / not showable
  TEST_ASSERT_EQUAL(SAS_NO_CODE, syncAuthStep(401, false, false, true));
  TEST_ASSERT_EQUAL(SAS_NO_CODE, syncAuthStep(401, true, false, true));
  // a code without "activate" is never shown (deviceAuthCode() needs DA_ACTIVATE)
  TEST_ASSERT_EQUAL(SAS_RETRY, syncAuthStep(401, false, true, false));
}

static void test_resign_rule() {
  // the answer set the clock (3.7.21 rule)
  TEST_ASSERT_TRUE(tlResignNeeded(NOW, NOW, true));
  // 3.7.49: signed at 37 s since boot, SNTP set the clock meanwhile
  TEST_ASSERT_TRUE(tlResignNeeded(37, NOW, false));
  // signed with a real clock: nothing to fix
  TEST_ASSERT_FALSE(tlResignNeeded(NOW - 2, NOW, false));
  // clock still unset after the answer (no X-TL-Time): re-signing can't help
  TEST_ASSERT_FALSE(tlResignNeeded(37, 39, false));
}

// ── the model ──────────────────────────────────────────────────────────────
struct FakeServer {
  bool rules3749;          // functions 3.7.49: clock-only invalid of an unbound key -> code
  bool neverCode;          // e.g. the light's key isn't ready: unsigned -> never a code
  bool activated = false;
  int deviceStateCalls = 0;
  // one deviceState / activationState answer for a request signed at signTs
  void answer(int64_t signTs, int64_t serverNow, bool isPoll, int &code, char auth[16], bool &haveCode) {
    if (!isPoll) deviceStateCalls++;
    haveCode = false;
    if (neverCode) { strcpy(auth, "unsigned"); code = isPoll ? 200 : 401; return; }
    const bool fresh = signTs >= TL_CLOCK_VALID_AFTER && (signTs > serverNow ? signTs - serverNow : serverNow - signTs) <= 300;
    if (fresh && activated) { strcpy(auth, "ok"); code = 200; return; }
    if (fresh || rules3749) { strcpy(auth, "activate"); haveCode = true; code = isPoll ? 200 : 401; return; }
    strcpy(auth, "invalid"); code = isPoll ? 200 : 401;   // <= 3.7.48: bad-ts / ts-skew -> no code
  }
};

struct FakeLight {
  int64_t clock;           // time(nullptr)
  bool sntpDuringFirst;    // SNTP lands while the first request is in flight
  bool needs = false;      // deviceAuthNeedsActivation()
  bool code = false;       // deviceAuthCode()[0]
  int requests = 0;
  // httpsOnce(): sign, the server answers, deviceAuthApply(), lastHttp.resign
  int once(FakeServer &s, bool isPoll, bool &resign) {
    const int64_t signTs = clock;
    requests++;
    if (sntpDuringFirst && requests == 1) clock = NOW;   // SNTP set it meanwhile
    int c; char auth[16]; bool hc;
    s.answer(signTs, NOW, isPoll, c, auth, hc);
    const bool moved = tlClockNeedsSet(clock, NOW, 30);
    if (moved) clock = NOW;
    lastMoved = moved;
    if (!strcmp(auth, "activate")) { needs = true; if (hc) code = true; }
    if (!strcmp(auth, "ok")) { needs = false; code = false; }
    resign = tlResignNeeded(signTs, clock, moved);
    return c;
  }
  bool lastMoved = false;  // lastHttp.clockMoved
  // httpsWithLeaseRetry(): the 401 re-sign retry (3.7.48: clockMoved only)
  int request(FakeServer &s, bool fw3749) {
    bool resign = false;
    int c = once(s, false, resign);
    if (c == 401 && (fw3749 ? resign : lastMoved)) c = once(s, false, resign);
    return c;
  }
};

// The interactive first sync after provisioning -> what the user sees.
static SyncAuthStep firstSync(FakeServer &s, FakeLight &l, bool fw3749) {
  int ds = l.request(s, fw3749);
  if (!fw3749) return syncAuthStep(ds, l.needs, l.code, true);   // 3.7.48: no UI-level retry
  SyncAuthStep st = syncAuthStep(ds, l.needs, l.code, false);
  if (st == SAS_RETRY) {
    ds = l.request(s, true);
    st = syncAuthStep(ds, l.needs, l.code, true);
  }
  return st;
}

// 3.7.48 firmware + 3.7.48 functions: the reported bug (raw 401: no code,
// not "needs activation" -> main.cpp drew "Not authorised / code 401").
static void test_bug_reproduced_on_3748() {
  FakeServer s{false, false};
  FakeLight l{37, true};
  SyncAuthStep st = firstSync(s, l, false);
  TEST_ASSERT_EQUAL(1, s.deviceStateCalls);   // exactly one deviceState, as in Cloud Run
  TEST_ASSERT_FALSE(l.needs);
  TEST_ASSERT_FALSE(l.code);
  TEST_ASSERT_EQUAL(SAS_NO_CODE, st);         // (3.7.48 had no such screen: it drew the raw status)
}

// 3.7.49 firmware alone (functions still 3.7.48): the re-sign retry fixes it.
static void test_3749_fw_alone_resigns_and_gets_the_code() {
  FakeServer s{false, false};
  FakeLight l{37, true};
  TEST_ASSERT_EQUAL(SAS_ACTIVATION, firstSync(s, l, true));
  TEST_ASSERT_EQUAL(2, s.deviceStateCalls);
  TEST_ASSERT_TRUE(l.code);
}

// 3.7.49 functions alone (an old light): the very first answer carries the code.
static void test_3749_server_alone_answers_the_code() {
  FakeServer s{true, false};
  FakeLight l{37, true};
  int ds = l.request(s, false);
  TEST_ASSERT_EQUAL(401, ds);
  TEST_ASSERT_TRUE(l.needs && l.code);         // 3.7.48 then shows "Not activated" -> activation screen
  TEST_ASSERT_EQUAL(SAS_ACTIVATION, syncAuthStep(ds, l.needs, l.code, false));
}

// Both 3.7.49, clock unset with no SNTP at all: one request, code view.
static void test_3749_both_unset_clock() {
  FakeServer s{true, false};
  FakeLight l{37, false};
  TEST_ASSERT_EQUAL(SAS_ACTIVATION, firstSync(s, l, true));
  // the answer set the clock, so the transport re-signs once (3.7.21 rule;
  // same code back) -- never a UI-level retry
  TEST_ASSERT_EQUAL(2, s.deviceStateCalls);
  TEST_ASSERT_TRUE(l.code);
}

// No code at all (unsigned light): "Not activated yet - connecting..." ->
// retry -> "Not activated / click to retry"; a click -> connect -> code ->
// poll -> activated -> the full sync (tales; a new tale plays from there).
static void test_no_code_ends_on_click_to_retry_then_activates() {
  FakeServer s{true, true};
  FakeLight l{NOW, false};
  TEST_ASSERT_EQUAL(SAS_NO_CODE, firstSync(s, l, true));
  TEST_ASSERT_EQUAL(2, s.deviceStateCalls);   // exactly one UI-level retry
  ActFlow f;
  uint16_t a = f.start(0, l.code, true, false, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NOT_ACTIVATED | AFA_WIFI_OFF, a);
  TEST_ASSERT_EQUAL(AF_NO_CODE, f.state());
  TEST_ASSERT_TRUE(f.clickIsAction());
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NOT_ACTIVATED, f.start(100, false));   // a home request redraws the same screen
  // the key is fine now: the click's activationState brings the code
  s.neverCode = false;
  a = f.onClick(1000, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_CONNECTING | AFA_RUN_CONNECT, a);
  bool resign;
  TEST_ASSERT_EQUAL(200, l.once(s, true, resign));
  TEST_ASSERT_TRUE(l.code);
  a = f.onConnectDone(3000, true, AFV_NEEDS, l.code);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, a);
  // the owner types the code; the next poll says ok
  s.activated = true;
  l.once(s, true, resign);
  TEST_ASSERT_FALSE(l.needs);
  a = f.onPollAnswer(8000, AFV_ACTIVATED, false, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_DRAW_ACTIVATED, a);
  TEST_ASSERT_EQUAL_HEX16(AFA_FULL_SYNC, f.tick(8000 + ACT_ACTIVATED_SCREEN_MS));
  // the full sync: served
  TEST_ASSERT_EQUAL(SAS_NONE, firstSync(s, l, true));
}

// A plain session "no code" (server error, 3.7.46) keeps its own screen.
static void test_session_no_code_screen_unchanged() {
  ActFlow g;
  g.start(0, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NO_CODE | AFA_WIFI_OFF, g.onConnectDone(9000, true, AFV_NONE, false));
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NO_CODE, g.start(9100, false));
  // with a showable code the authNoCode flag is ignored (path a)
  ActFlow h;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, h.start(0, true, false, false, true));
}

static void test_status_texts() {
  const char *l[ACT_STATUS_MAX_LINES];
  bool b[ACT_STATUS_MAX_LINES];
  TEST_ASSERT_EQUAL(2, actStatusText(ASTAT_AUTH_RETRY, l, b));
  TEST_ASSERT_EQUAL_STRING("Not activated", l[0]);
  TEST_ASSERT_EQUAL_STRING("yet - connecting...", l[1]);
  TEST_ASSERT_TRUE(b[0]);
  TEST_ASSERT_EQUAL(3, actStatusText(ASTAT_NOT_ACTIVATED, l, b));
  TEST_ASSERT_EQUAL_STRING("Not activated", l[0]);
  TEST_ASSERT_EQUAL_STRING("no code yet", l[1]);
  TEST_ASSERT_EQUAL_STRING("click to retry", l[2]);
  // nothing anywhere says 401 / "authorised"
  for (int s = ASTAT_CONNECTING; s <= ASTAT_NOT_ACTIVATED; s++) {
    int n = actStatusText((ActStatusScreen)s, l, b);
    for (int i = 0; i < n; i++) {
      TEST_ASSERT_NULL(strstr(l[i], "401"));
      TEST_ASSERT_NULL(strstr(l[i], "uthoris"));
    }
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_step_table);
  RUN_TEST(test_resign_rule);
  RUN_TEST(test_bug_reproduced_on_3748);
  RUN_TEST(test_3749_fw_alone_resigns_and_gets_the_code);
  RUN_TEST(test_3749_server_alone_answers_the_code);
  RUN_TEST(test_3749_both_unset_clock);
  RUN_TEST(test_no_code_ends_on_click_to_retry_then_activates);
  RUN_TEST(test_session_no_code_screen_unchanged);
  RUN_TEST(test_status_texts);
  return UNITY_END();
}
