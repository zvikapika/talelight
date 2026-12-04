// FW 3.7.46 (t_075cab07): the activation session of an unactivated light --
// click paths a-e, the waking click, the 5 s poll + "Activated!", expiry by
// the light's own clock, and background syncs that never light the screen.
//   pio test -e native -f test_activation_flow -v
#include <unity.h>
#include <string.h>
#include "activation_flow.h"
#include "activation_state.h"
#include "activation_screen.h"
#include "boot_seq.h"
#include "auth_canon.h"

void setUp() {}
void tearDown() {}

static const uint32_t T0 = 1796200000u;   // a real date (> TL_CLOCK_VALID_AFTER)
static const uint32_t DAY = 86400u;
static const uint32_t MARGIN_S = 180u;    // constants.h DEVICE_AUTH_CODE_MARGIN_S

// ── a: a saved, showable code -> the text view AT ONCE + the poll ─────────
static void test_a_saved_code_shows_at_once_then_polls() {
  ActFlow f;
  uint16_t a = f.start(1000, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, a);   // 3.7.50: the QR view first, network behind it
  TEST_ASSERT_EQUAL(AF_SHOWING, f.state());
  TEST_ASSERT_FALSE(a & AFA_DRAW_CONNECTING);
  TEST_ASSERT_FALSE(a & (AFA_RUN_CONNECT | AFA_RUN_PROVISION));   // nothing blocks the first screen
  TEST_ASSERT_TRUE(actPathA(true));
  // the same code comes back on every poll: nothing to redraw
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.onPollAnswer(6000, AFV_NEEDS, false, true));
  // a different code (e.g. the attempt limit dropped the old one): redraw
  TEST_ASSERT_EQUAL_HEX16(AFA_REDRAW_CODE, f.onPollAnswer(11000, AFV_NEEDS, true, true));
  // unsigned / invalid / no answer: keep polling, keep the screen
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.onPollAnswer(16000, AFV_OTHER, false, true));
  TEST_ASSERT_EQUAL(AF_SHOWING, f.state());
  // a second home request while running: the screen again, no second worker
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR, f.start(17000, true));
  // after the cold boot's Wi-Fi setup the QR view comes first (3.7.21 rule)
  ActFlow g;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, g.start(0, true, true));
}

// ── b: no showable code -> "Connecting..." -> connect -> code -> poll ──────
static void test_b_no_code_connects_then_shows_the_code() {
  ActFlow f;
  uint16_t a = f.start(0, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_CONNECTING | AFA_RUN_CONNECT, a);
  TEST_ASSERT_EQUAL(AF_CONNECTING, f.state());
  TEST_ASSERT_FALSE(actPathA(false));
  // joined, the server sent the code: text view + poll worker (Wi-Fi stays up)
  a = f.onConnectDone(8000, true, AFV_NEEDS, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, a);
  TEST_ASSERT_FALSE(a & AFA_WIFI_OFF);
  TEST_ASSERT_EQUAL(AF_SHOWING, f.state());
  // joined but no code (server error): "No code yet", Wi-Fi off; a click retries
  ActFlow g;
  g.start(0, false);
  a = g.onConnectDone(9000, true, AFV_NONE, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NO_CODE | AFA_WIFI_OFF, a);
  TEST_ASSERT_TRUE(g.clickIsAction());
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_CONNECTING | AFA_RUN_CONNECT, g.onClick(10000, false));
  TEST_ASSERT_EQUAL(AF_CONNECTING, g.state());
  // the cold boot's / hold-to-sync's own connect + portal just failed and
  // there is no code: straight to "No internet" (no second portal)
  ActFlow h;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NO_INTERNET | AFA_WIFI_OFF, h.start(0, false, false, true));
  TEST_ASSERT_EQUAL(AF_NO_INTERNET, h.state());
  // ...but a valid saved code is still shown first (offline only matters without one)
  ActFlow k;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, k.start(0, true, false, true));
}

// ── c: no Wi-Fi / can't join -> the portal; after it, b ───────────────────
static void test_c_provisioning_paths() {
  // b's connect includes the portal (connect-util opens it itself when no
  // network is stored / none in range / the stored one can't be joined).
  // The portal timed out and there is no code: "No internet"; a click opens
  // Wi-Fi setup again (the portal stage only).
  ActFlow f;
  f.start(0, false);
  uint16_t a = f.onConnectDone(300000, false, AFV_NONE, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_NO_INTERNET | AFA_WIFI_OFF, a);
  TEST_ASSERT_EQUAL(AF_NO_INTERNET, f.state());
  TEST_ASSERT_TRUE(f.clickIsAction());
  TEST_ASSERT_TRUE(f.screenIsSession());
  TEST_ASSERT_EQUAL_HEX16(AFA_RUN_PROVISION, f.onClick(301000, false));
  TEST_ASSERT_EQUAL(AF_PROVISION, f.state());
  // setup done, the code arrives: on with b (code on screen + poll)
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, f.onConnectDone(400000, true, AFV_NEEDS, true));
  TEST_ASSERT_FALSE(f.clickIsAction());   // clicks toggle the views again

  // a's background join (no portal) fails -> stop the worker, Wi-Fi setup
  ActFlow g;
  g.start(0, true);
  a = g.onJoinFailed(12000);
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_RUN_PROVISION, a);
  TEST_ASSERT_EQUAL(AF_PROVISION, g.state());
  // setup failed too, but the saved code is still valid: keep showing it (no polling)
  a = g.onConnectDone(312000, false, AFV_NONE, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_WIFI_OFF, a);
  TEST_ASSERT_EQUAL(AF_OFFLINE_CODE, g.state());
  TEST_ASSERT_FALSE(g.clickIsAction());   // its clicks toggle text <-> QR
  // a worker join failure outside SHOWING means nothing
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, g.onJoinFailed(313000));
}

// ── d: activation seen -> "Activated!" 2.5 s -> full sync -> normal UI ────
static void test_d_poll_sees_activation() {
  ActFlow f;
  f.start(0, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.onPollAnswer(5000, AFV_NEEDS, false, true));
  uint16_t a = f.onPollAnswer(10000, AFV_ACTIVATED, false, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_DRAW_ACTIVATED, a);
  TEST_ASSERT_EQUAL(AF_ACTIVATED, f.state());
  TEST_ASSERT_EQUAL_UINT32(10000, f.activatedAt());
  // clicks do nothing on "Activated!"
  TEST_ASSERT_FALSE(f.clickIsAction());
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.onClick(11000, false));
  // the screen stays ACT_ACTIVATED_SCREEN_MS (2-3 s), then the full sync
  TEST_ASSERT_TRUE(ACT_ACTIVATED_SCREEN_MS >= 2000 && ACT_ACTIVATED_SCREEN_MS <= 3000);
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.tick(10000 + ACT_ACTIVATED_SCREEN_MS - 1));
  TEST_ASSERT_EQUAL_HEX16(AFA_FULL_SYNC, f.tick(10000 + ACT_ACTIVATED_SCREEN_MS));
  TEST_ASSERT_EQUAL(AF_IDLE, f.state());
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.tick(20000));   // once
  // activated while the light slept: b's code request already says ok
  ActFlow g;
  g.start(0, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_ACTIVATED, g.onConnectDone(7000, true, AFV_ACTIVATED, false));
  TEST_ASSERT_EQUAL_HEX16(AFA_FULL_SYNC, g.tick(7000 + ACT_ACTIVATED_SCREEN_MS));
  // millis() wrap during "Activated!"
  ActFlow h;
  h.start(0, true);
  h.onPollAnswer(0xFFFFF000u, AFV_ACTIVATED, false, false);
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, h.tick(0xFFFFF000u + 100));
  TEST_ASSERT_EQUAL_HEX16(AFA_FULL_SYNC, h.tick(0xFFFFF000u + ACT_ACTIVATED_SCREEN_MS));
  // deleted by the admin meanwhile: the full sync's 2x410 confirm + wipe
  ActFlow k;
  k.start(0, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_FULL_SYNC, k.onPollAnswer(5000, AFV_DELETED, false, false));
  TEST_ASSERT_EQUAL(AF_IDLE, k.state());
}

// ── e: the activation-screen time runs out -> worker + Wi-Fi off, sleep ───
static void test_e_timeout_ends_the_session_and_keeps_the_code() {
  // >= 2 min whatever the owner's screen timeout (boot_seq.h)
  TEST_ASSERT_EQUAL_UINT32(120000, screenOffAfterMs(30, true));
  TEST_ASSERT_EQUAL_UINT32(300000, screenOffAfterMs(300, true));
  ActFlow f;
  f.start(0, true);
  TEST_ASSERT_TRUE(f.screenIsSession());
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_WIFI_OFF, f.stop());
  TEST_ASSERT_EQUAL(AF_IDLE, f.state());
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.stop());
  // stopped from every state the same way (sleep / a hold-to-sync)
  for (int s = 0; s < 4; s++) {
    ActFlow g;
    g.start(0, false);
    if (s >= 1) g.onConnectDone(1, false, AFV_NONE, false);   // NO_INTERNET
    if (s >= 2) g.onClick(2, false);                           // PROVISION
    if (s >= 3) g.onConnectDone(3, true, AFV_NEEDS, true);     // SHOWING
    TEST_ASSERT_TRUE(g.active());
    TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_WIFI_OFF, g.stop());
    TEST_ASSERT_FALSE(g.active());
  }
  // the code was kept (NVS "tlact"): the next click is path a again
  ActPersist p;
  TEST_ASSERT_TRUE(actPersistAfterVerdict(p, DA_ACTIVATE, "K7Q2-9X", T0, T0 + DAY));
  TEST_ASSERT_TRUE(tlCodeShowable(T0 + 600, p.codeAt, p.codeExp, MARGIN_S));
  ActFlow h;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL,
                          h.start(0, tlCodeShowable(T0 + 600, p.codeAt, p.codeExp, MARGIN_S)));
}

// ── the waking click is not a press; later presses show the code ──────────
static void test_waking_click_does_not_toggle() {
  KnobWakeGate g;
  g.onInputUp(true);                    // the press that woke the light is still down
  ActFlow f;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_QR | AFA_START_POLL, f.start(0, true));   // 3.7.50: the QR view
  ActScreen cur = ASCR_ACT_QR;
  TEST_ASSERT_FALSE(g.click(false, true));
  TEST_ASSERT_FALSE(g.click(true, false));   // its release: swallowed
  TEST_ASSERT_EQUAL(ASCR_ACT_QR, cur);
  // the next press shows the code view (3 s, activation_screen.h), a press there goes back to the QR (3.7.51)
  TEST_ASSERT_TRUE(g.click(true, false));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_TEXT, actClickWhileBrowsing(cur, true, 0));
  TEST_ASSERT_EQUAL(ACLK_SHOW_ACT_QR, actClickWhileBrowsing(ASCR_ACT_TEXT, true, 0));
  // the views are main.cpp's job, not a session action
  TEST_ASSERT_FALSE(f.clickIsAction());
  TEST_ASSERT_EQUAL_HEX16(AFA_NONE, f.onClick(1000, true));
}

// ── the code's expiry is judged by the light's own clock ──────────────────
static void test_expiry_by_the_lights_clock() {
  // a 24 h code (X-TL-Code-Left 86400) that arrived at T0
  uint32_t left = 0;
  TEST_ASSERT_TRUE(tlParseCodeLeft("86400", left));
  TEST_ASSERT_TRUE(tlParseCodeLeft("172800", left));
  TEST_ASSERT_FALSE(tlParseCodeLeft("172801", left));
  const uint32_t exp = tlCodeExpiry(T0, true, 86400, 25 * 60);
  TEST_ASSERT_EQUAL_UINT32(T0 + DAY, exp);
  // shown while >= 3 min (2 min screen + 1 min to type) are left
  TEST_ASSERT_TRUE(tlCodeShowable(T0 + 3600, T0, exp, MARGIN_S));
  TEST_ASSERT_TRUE(tlCodeShowable(T0 + DAY - MARGIN_S, T0, exp, MARGIN_S));
  TEST_ASSERT_FALSE(tlCodeShowable(T0 + DAY - MARGIN_S + 1, T0, exp, MARGIN_S));
  // a power loss resets the clock (time() ~ 0 < arrival): not shown -> b
  TEST_ASSERT_FALSE(tlCodeShowable(100, T0, exp, MARGIN_S));
  ActFlow f;
  TEST_ASSERT_EQUAL_HEX16(AFA_DRAW_CONNECTING | AFA_RUN_CONNECT, f.start(0, tlCodeShowable(100, T0, exp, MARGIN_S)));
  // the server's rule keeps a shown code alive: it re-issues below 10 min
  // left (device_auth.js CODE_FRESH_BELOW_MS) and the light polls every 5 s,
  // so a code on screen never has less than 10 min - 5 s at the server,
  // more than the light's own 3-min show margin
  TEST_ASSERT_TRUE(600u - ACT_POLL_MS / 1000 > MARGIN_S);
  // the same code with a jittering expiry is NOT re-written to NVS on every poll
  ActPersist p;
  TEST_ASSERT_TRUE(actPersistAfterVerdict(p, DA_ACTIVATE, "K7Q2-9X", T0, exp));
  for (uint32_t i = 1; i <= 24; i++)   // 2 min of 5 s polls, expiry +-1 s
    TEST_ASSERT_FALSE(actPersistAfterVerdict(p, DA_ACTIVATE, "K7Q2-9X", T0 + 5 * i, exp + (i & 1)));
  // a fresh code (re-issued / after the attempt limit): written once
  TEST_ASSERT_TRUE(actPersistAfterVerdict(p, DA_ACTIVATE, "M3ZT-4R", T0 + 200, T0 + 200 + DAY));
  TEST_ASSERT_EQUAL_STRING("M3ZT-4R", p.code);
}

// ── ~every 5 s ─────────────────────────────────────────────────────────────
static void test_poll_timer() {
  TEST_ASSERT_EQUAL_UINT32(5000, ACT_POLL_MS);
  ActPollTimer t;
  TEST_ASSERT_TRUE(t.due(123));   // first request right after the join
  t.mark(1000);
  TEST_ASSERT_FALSE(t.due(1000));
  TEST_ASSERT_FALSE(t.due(5999));
  TEST_ASSERT_TRUE(t.due(6000));
  t.mark(0xFFFFFF00u);             // millis() wrap
  TEST_ASSERT_FALSE(t.due(0x00000100u));
  TEST_ASSERT_TRUE(t.due(0xFFFFFF00u + ACT_POLL_MS));
  // 2 min of screen time = 24 polls
  ActPollTimer u;
  int n = 0;
  for (uint32_t ms = 0; ms < 120000; ms += 50) if (u.due(ms)) { u.mark(ms); n++; }
  TEST_ASSERT_EQUAL(24, n);
}

// ── background syncs never light the screen ───────────────────────────────
static void test_background_syncs_stay_dark() {
  for (int silent = 0; silent <= 1; silent++) {
    BootPlanIn in{BW_TIMER, silent != 0, true /* needs activation */, false};
    BootPlan p = bootPlan(in);
    TEST_ASSERT_EQUAL(BES_NONE, p.early);                    // no activation screen
    TEST_ASSERT_EQUAL(-1, bootStepIndex(p, BS_EARLY_UI));
    if (silent) TEST_ASSERT_EQUAL(-1, bootStepIndex(p, BS_OLED));   // the panel never powers up
  }
  // ...but their signed deviceState refreshes the saved state + code (24 h)
  ActPersist p;
  TEST_ASSERT_TRUE(actPersistAfterVerdict(p, DA_ACTIVATE, "K7Q2-9X", T0, T0 + DAY));
  TEST_ASSERT_EQUAL(ACTS_NEEDS, p.state);
  // an hour later the same code is still saved, nothing written
  TEST_ASSERT_FALSE(actPersistAfterVerdict(p, DA_ACTIVATE, "K7Q2-9X", T0 + 3600, T0 + DAY));
  // and the click after it is path a
  TEST_ASSERT_TRUE(tlCodeShowable(T0 + 3700, p.codeAt, p.codeExp, MARGIN_S));
  // interactive wakes of an unactivated light do show the activation screen
  BootPlanIn k{BW_KNOB, false, true, false};
  TEST_ASSERT_EQUAL(BES_ACTIVATION, bootPlan(k).early);
  BootPlanIn t{BW_TOUCH, false, true, false};
  TEST_ASSERT_EQUAL(BES_ACTIVATION, bootPlan(t).early);
}

// ── the status screens' text ───────────────────────────────────────────────
static void test_status_screens() {
  const char *l[ACT_STATUS_MAX_LINES];
  bool b[ACT_STATUS_MAX_LINES];
  TEST_ASSERT_EQUAL(1, actStatusText(ASTAT_CONNECTING, l, b));
  TEST_ASSERT_EQUAL_STRING("Connecting...", l[0]);
  TEST_ASSERT_EQUAL(1, actStatusText(ASTAT_ACTIVATED, l, b));
  TEST_ASSERT_EQUAL_STRING("Activated!", l[0]);
  TEST_ASSERT_TRUE(b[0]);
  TEST_ASSERT_EQUAL(3, actStatusText(ASTAT_NO_INTERNET, l, b));
  TEST_ASSERT_EQUAL_STRING("No internet -", l[0]);
  TEST_ASSERT_EQUAL_STRING("check Wi-Fi", l[1]);
  TEST_ASSERT_EQUAL_STRING("click: Wi-Fi setup", l[2]);
  TEST_ASSERT_EQUAL(3, actStatusText(ASTAT_NO_CODE, l, b));
  // the small-font lines fit 128 px in the 6x8 font (<= 21 chars)
  for (int s = ASTAT_CONNECTING; s <= ASTAT_NOT_ACTIVATED; s++) {   // 3.7.49: + the 401 screens
    int n = actStatusText((ActStatusScreen)s, l, b);
    for (int i = 1; i < n; i++) TEST_ASSERT_TRUE(strlen(l[i]) <= 21);
  }
  // no more "hold lamp 5 s" anywhere: the text view without a code says it is getting one
  ActText t;
  actBuildText(t, "", false);
  TEST_ASSERT_EQUAL_STRING("Getting code...", t.line[ACT_CODE_LINE]);
  TEST_ASSERT_NULL(strstr(t.line[ACT_CODE_LINE], "hold"));
}

// ══════════════════════════════════════════════════════════════════════════
//  3.7.48 (t_4d10d8d9): the poll runs on EVERY path that shows the code
// ══════════════════════════════════════════════════════════════════════════
// A model of main.cpp's actSessionTick() + actExec() around the pure
// actLoopStep(): the loop task joins (JOIN_MS) and polls (POLL_MS, blocking)
// itself. The fake server answers "activate" until the owner types the code
// at ownerAt, then "ok".
struct Sim {
  ActFlow f;
  ActPollTimer t;
  uint32_t now = 0;
  bool wifi = false;          // pollAndSync() ends with Wi-Fi off
  bool screenOn = true;
  int  view = 0;              // 0 none, 1 act text, 2 act qr, 3 status, 4 other
  bool needs = true;
  bool code = true;           // a showable code is saved
  uint32_t ownerAt = 0xFFFFFFFFu;
  int polls = 0, joins = 0;
  uint32_t activatedShownAt = 0, fullSyncAt = 0;
  static const uint32_t JOIN_MS = 3000, POLL_MS = 1200;

  void exec(uint16_t a) {
    if (a & AFA_WIFI_OFF) wifi = false;
    if (a & AFA_DRAW_QR) view = 2;   // 3.7.50: the session draws the QR (the code: a knob press)
    else if (a & (AFA_DRAW_CONNECTING | AFA_DRAW_NO_INTERNET | AFA_DRAW_NO_CODE)) view = 3;
    else if (a & AFA_DRAW_ACTIVATED) { view = 3; activatedShownAt = now; }
    if (a & (AFA_RUN_CONNECT | AFA_RUN_PROVISION)) {   // b / c: join + one code request (the code is "activate")
      now += JOIN_MS + POLL_MS;
      wifi = true;
      const bool act = now >= ownerAt;
      if (act) needs = false;
      exec(f.onConnectDone(now, true, act ? AFV_ACTIVATED : AFV_NEEDS, true));
      if (!act) code = true;
    }
    if (a & AFA_START_POLL) { t = ActPollTimer(); if (wifi) t.mark(now); }
    if (a & AFA_FULL_SYNC) { fullSyncAt = now; view = 4; }
  }
  // main.cpp actSessionBegin(): a showHome() of an unactivated light.
  void home(bool preferQr = false) { exec(f.start(now, code, preferQr, false)); }
  void loopPass() {
    ActLoopIn in{needs, screenOn, view == 1 || view == 2, false, wifi};
    switch (actLoopStep(f, t, in, now)) {
      case ALO_START_SESSION: {
        uint16_t a = f.start(now, code, view == 2, false);
        a &= ~(AFA_DRAW_QR);   // keepView
        exec(a);
        break;
      }
      case ALO_JOIN: now += JOIN_MS; joins++; wifi = true; break;
      case ALO_POLL: {
        now += POLL_MS;
        t.mark(now);
        polls++;
        const bool act = now >= ownerAt;
        if (act) needs = false;
        exec(f.onPollAnswer(now, act ? AFV_ACTIVATED : AFV_NEEDS, false, !act));
        break;
      }
      default: break;
    }
    exec(f.tick(now));
  }
  // Runs loop() passes (50 ms apart) until `until`; a knob press every
  // pressEvery ms shows the code view for ACT_CODE_VIEW_MS from the QR, and
  // goes straight back to the QR from the code view (3.7.51; 3.7.50 restarted
  // the 3 s; 3.7.48 toggled the views by tap, as Zvika did) -- it never touches the poll.
  void run(uint32_t until, uint32_t pressEvery = 0) {
    uint32_t nextPress = pressEvery ? now + pressEvery : 0xFFFFFFFFu;
    uint32_t codeAt = 0;
    while (now < until && !fullSyncAt) {
      if (now >= nextPress) {
        if (view == 2)      { view = 1; codeAt = now; }
        else if (view == 1) { view = 2; }
        nextPress += pressEvery;
      }
      if (view == 1 && now - codeAt >= ACT_CODE_VIEW_MS) view = 2;
      loopPass();
      now += 50;
    }
  }
};

// The reported case: erased unit, cold boot -> Wi-Fi portal -> sync (401,
// code) -> Wi-Fi off -> the activation QR (preferQr) -> taps toggle the
// views -> the owner types the code 67 s later. 3.7.47 left this to a worker
// task whose requests never arrived; now the loop polls.
static void test_3748_reported_case_cold_boot_after_provisioning() {
  Sim s;
  s.now = 10000;
  s.wifi = false;               // pollAndSyncCore() turned it off
  s.home(true);                 // showHome(portalUsed)
  TEST_ASSERT_EQUAL(2, s.view); // the QR first
  TEST_ASSERT_EQUAL(AF_SHOWING, s.f.state());
  s.ownerAt = s.now + 67000;
  s.run(s.now + 120000, 7000);
  TEST_ASSERT_EQUAL(1, s.joins);                                   // joined once (no portal)
  TEST_ASSERT_TRUE(s.polls >= 10);                                 // ~every 6.2 s for 67 s
  TEST_ASSERT_TRUE(s.activatedShownAt >= s.ownerAt);
  TEST_ASSERT_TRUE(s.activatedShownAt - s.ownerAt <= ACT_POLL_MS + Sim::POLL_MS + 100);   // seen by the next poll
  TEST_ASSERT_TRUE(s.fullSyncAt >= s.activatedShownAt + ACT_ACTIVATED_SCREEN_MS);
  TEST_ASSERT_TRUE(s.fullSyncAt <= s.activatedShownAt + ACT_ACTIVATED_SCREEN_MS + 100);
}

// Every other way the code view comes up: knob wake, touch wake, the end of
// a hold-to-sync, path b (Connecting -> code), the QR / text view drawn
// directly (no session -- 3.7.45's click from a plain QR, the SD hint,
// anything later): each one polls and sees the activation.
static void test_3748_every_activation_screen_path_polls() {
  enum { KNOB, TOUCH, HOLD_SYNC_END, PATH_B, DRAWN_DIRECTLY_TEXT, DRAWN_DIRECTLY_QR, N };
  for (int p = 0; p < N; p++) {
    Sim s;
    s.now = 5000;
    switch (p) {
      case KNOB: case TOUCH: case HOLD_SYNC_END: s.home(false); break;
      case PATH_B: s.code = false; s.home(false); s.exec(AFA_NONE); break;
      case DRAWN_DIRECTLY_TEXT: s.view = 1; break;   // no session at all
      case DRAWN_DIRECTLY_QR:   s.view = 2; break;
    }
    if (p == DRAWN_DIRECTLY_TEXT || p == DRAWN_DIRECTLY_QR) {
      TEST_ASSERT_FALSE(s.f.active());
      ActLoopIn in{true, true, true, false, false};
      TEST_ASSERT_EQUAL(ALO_START_SESSION, actLoopStep(s.f, s.t, in, s.now));
    }
    s.ownerAt = s.now + 20000;
    s.run(s.now + 120000);
    TEST_ASSERT_TRUE_MESSAGE(s.polls >= 1, "never polled");
    TEST_ASSERT_TRUE_MESSAGE(s.activatedShownAt >= s.ownerAt, "activation not seen");
    TEST_ASSERT_TRUE_MESSAGE(s.activatedShownAt - s.ownerAt <= ACT_POLL_MS + Sim::POLL_MS + 100, "seen late");
    TEST_ASSERT_TRUE_MESSAGE(s.fullSyncAt != 0, "no full sync after Activated!");
  }
}

// The rules of actLoopStep() one by one.
static void test_3748_loop_step_rules() {
  ActFlow idle;
  ActPollTimer t;
  ActLoopIn in{true, true, true, false, true};
  TEST_ASSERT_EQUAL(ALO_START_SESSION, actLoopStep(idle, t, in, 0));
  in.onCodeScreen = false;                    // e.g. "Starting..." / a sync screen / the list
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(idle, t, in, 0));
  in.onCodeScreen = true; in.needsActivation = false;   // activated: never
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(idle, t, in, 0));
  in.needsActivation = true; in.screenOn = false;       // dark: the session is over
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(idle, t, in, 0));
  in.screenOn = true; in.busy = true;                   // playing / menu / setup()
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(idle, t, in, 0));
  in.busy = false;

  ActFlow f;
  f.start(0, true);                                     // AF_SHOWING
  in.wifiUp = false;
  TEST_ASSERT_EQUAL(ALO_JOIN, actLoopStep(f, t, in, 0));
  in.wifiUp = true;
  TEST_ASSERT_EQUAL(ALO_POLL, actLoopStep(f, t, in, 0));          // first poll at once
  t.mark(100);
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(f, t, in, 100 + ACT_POLL_MS - 1));
  TEST_ASSERT_EQUAL(ALO_POLL, actLoopStep(f, t, in, 100 + ACT_POLL_MS));
  in.onCodeScreen = false;                              // QR <-> text toggles, status redraws: still polls
  TEST_ASSERT_EQUAL(ALO_POLL, actLoopStep(f, t, in, 100 + ACT_POLL_MS));
  in.onCodeScreen = true;
  // a failed join goes to Wi-Fi setup (c), and the portal states never poll
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_RUN_PROVISION, f.onJoinFailed(200));
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(f, t, in, 99999));
  ActFlow g;
  g.start(0, false);                                    // AF_CONNECTING (b)
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(g, t, in, 99999));
  // "Activated!" -> no more polls; the tick runs the full sync
  ActFlow h;
  h.start(0, true);
  h.onPollAnswer(1000, AFV_ACTIVATED, false, false);
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(h, t, in, 99999));
  TEST_ASSERT_EQUAL_HEX16(AFA_FULL_SYNC, h.tick(1000 + ACT_ACTIVATED_SCREEN_MS));
}

// A hold-to-sync during the session (Zvika's long press): the sync ends the
// session (pollAndSync() -> stop() without Wi-Fi off), the sync finds the
// light activated, and the home screen is the list -- whose click plays.
static void test_3748_hold_sync_during_session_then_playable() {
  ActFlow f;
  f.start(0, true);
  TEST_ASSERT_EQUAL_HEX16(AFA_STOP_POLL | AFA_WIFI_OFF, f.stop());   // main masks WIFI_OFF for the sync
  TEST_ASSERT_FALSE(f.active());
  // the sync's deviceState said ok -> not unactivated any more, 1 new tale
  const bool needs = false;
  const int tales = 1;
  ActLoopIn in{needs, true, false, false, false};
  ActPollTimer t;
  TEST_ASSERT_EQUAL(ALO_NONE, actLoopStep(f, t, in, 0));          // nothing left of the session
  TEST_ASSERT_EQUAL(ASCR_LIST, actHomeScreen(needs, tales, false));
  TEST_ASSERT_EQUAL(ACLK_START_TALE, actClickWhileBrowsing(ASCR_LIST, needs, tales));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_a_saved_code_shows_at_once_then_polls);
  RUN_TEST(test_b_no_code_connects_then_shows_the_code);
  RUN_TEST(test_c_provisioning_paths);
  RUN_TEST(test_d_poll_sees_activation);
  RUN_TEST(test_e_timeout_ends_the_session_and_keeps_the_code);
  RUN_TEST(test_waking_click_does_not_toggle);
  RUN_TEST(test_expiry_by_the_lights_clock);
  RUN_TEST(test_poll_timer);
  RUN_TEST(test_background_syncs_stay_dark);
  RUN_TEST(test_status_screens);
  RUN_TEST(test_3748_reported_case_cold_boot_after_provisioning);
  RUN_TEST(test_3748_every_activation_screen_path_polls);
  RUN_TEST(test_3748_loop_step_rules);
  RUN_TEST(test_3748_hold_sync_during_session_then_playable);
  return UNITY_END();
}
