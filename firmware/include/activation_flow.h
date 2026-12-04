#pragma once
// FW 3.7.46 (t_075cab07): the activation SESSION of an unactivated light --
// what a knob click / touch tap does, from the first screen to "Activated!".
// Pure logic (no Arduino), native-tested in test/test_activation_flow;
// main.cpp executes the returned actions (screens, Wi-Fi, the poll).
//
// The paths (plan approved by Zvika 2026-12-02):
//  a. A saved code that is still showable by the light's own clock
//     (deviceAuthCode(): saved code + the server's expiry, >= 3 min left)
//     -> the activation TEXT view at once; then the light joins Wi-Fi (no
//     portal), makes a signed activationState request and polls every
//     ACT_POLL_MS while the screen is on. A different code in an answer
//     replaces the one on screen.
//  b. No showable code -> "Connecting..." -> join Wi-Fi in the loop task
//     (every stage, the portal included) -> one signed request -> the code
//     on the text view -> poll as in a.
//  c. No Wi-Fi saved, or the saved network can't be joined: connect-util's
//     staged connect opens the WiFi Setup portal itself (no network stored /
//     none in range: right after the ~2-3 s scan; in range but not joinable:
//     after S1 4 s + S3 6 s, ~12 s with the scan). In path a a failed join
//     (no portal) sends the light to the portal too. After a successful
//     setup the light continues with b. Portal timed out
//     (WIFI_PORTAL_TIMEOUT_S) and no code: "No internet / check Wi-Fi"; a
//     click opens the portal again.
//  d. An answer says activated -> "Activated!" for ACT_ACTIVATED_SCREEN_MS
//     -> an immediate full interactive sync (tales) -> the normal UI.
//  e. No activation within the activation-screen time (boot_seq.h
//     screenOffAfterMs(), >= 2 min after the last input) -> the session
//     ends: polling stopped, Wi-Fi off, screen off -> deep sleep (a lit lamp
//     glows its normal sleep timeout first). The code stays saved (NVS
//     "tlact"), so the next click is path a again.
// A background sync (hourly silent / 02:00) never starts a session: it only
// refreshes the saved state + code with the screen dark (activation_state.h).
//
// FW 3.7.48 (t_4d10d8d9, Zvika 2026-12-02: the code was typed in the web app
// but the light stayed on the activation screen): 3.7.46/3.7.47 joined and
// polled from a separate FreeRTOS worker task. Not one activationState
// request from a real light ever reached the server (Cloud Run has only the
// e2e script's), while the same wake's loop-task requests (deviceState,
// checkUpdate) all arrived. The worker is gone: the join and every poll run
// in the loop task through the same request code as every sync, and the
// poll is LEVEL-triggered (actLoopStep()): whenever an unactivated light
// shows its activation text / QR view with the screen on, a session is
// started if none runs (any path that draws the view directly), Wi-Fi is
// joined if it is down, and a poll goes out every ACT_POLL_MS.
//
// FW 3.7.50 (t_508d5500): "the activation TEXT view" above now means the
// activation screen, whose default view is the QR; the code shows for 3 s
// per knob press (activation_screen.h ActCodeView). The flow draws
// AFA_DRAW_QR wherever it drew the text view; polling is unchanged (the
// code view and the QR view both count as onCodeScreen).
#include <stdint.h>

static const uint32_t ACT_POLL_MS = 5000;               // poll period (from the END of the last poll)
static const uint32_t ACT_ACTIVATED_SCREEN_MS = 2500;   // "Activated!" before the sync

enum AfState : uint8_t {
  AF_IDLE = 0,       // no session
  AF_CONNECTING,     // b: "Connecting..." -- blocking join (+ portal) + code request
  AF_PROVISION,      // c: the portal (after a failed join in a / a click on "No internet")
  AF_SHOWING,        // the code on screen: join (no portal) if Wi-Fi is down, then poll
  AF_OFFLINE_CODE,   // the code on screen, no network (setup failed) -- no polling
  AF_NO_CODE,        // joined, but no code came back (server error) -- click: retry
  AF_NO_INTERNET,    // "No internet / check Wi-Fi" -- click: the portal again
  AF_ACTIVATED,      // "Activated!" until ACT_ACTIVATED_SCREEN_MS have passed
};

// Actions for main.cpp, executed in this order: STOP_POLL, WIFI_OFF, the
// DRAW_* (at most one), RUN_CONNECT / RUN_PROVISION (blocking, they report
// back through onConnectDone()), START_POLL, FULL_SYNC.
enum AfAct : uint16_t {
  AFA_NONE             = 0,
  AFA_DRAW_TEXT        = 1 << 0,   // (unused since 3.7.50: the code view is a 3 s knob-press view, main.cpp)
  AFA_DRAW_QR          = 1 << 1,   // the activation screen = its QR view (3.7.50: every session screen)
  AFA_DRAW_CONNECTING  = 1 << 2,   // "Connecting..."
  AFA_DRAW_NO_INTERNET = 1 << 3,
  AFA_DRAW_NO_CODE     = 1 << 4,
  AFA_DRAW_ACTIVATED   = 1 << 5,   // "Activated!"
  AFA_RUN_CONNECT      = 1 << 6,   // join with every stage incl. the portal, then one code request
  AFA_RUN_PROVISION    = 1 << 7,   // the portal (stage S4 only), then one code request
  AFA_START_POLL       = 1 << 8,   // (re)start the poll timer (3.7.46: started the worker task)
  AFA_STOP_POLL        = 1 << 9,   // polling ends (3.7.46: stopped the worker task)
  AFA_WIFI_OFF         = 1 << 10,
  AFA_FULL_SYNC        = 1 << 11,  // pollAndSync(true) + showHome(): the session is over
  AFA_REDRAW_CODE      = 1 << 12,  // a new code arrived: redraw the code view if it is up
  AFA_DRAW_NOT_ACTIVATED = 1 << 13, // 3.7.49: "Not activated / no code yet / click to retry" (AF_NO_CODE)
};

// What a server answer said (deviceAuthState() after it was applied).
enum AfVerdict : uint8_t { AFV_NONE = 0, AFV_ACTIVATED, AFV_NEEDS, AFV_DELETED, AFV_OTHER };

class ActFlow {
 public:
  AfState state() const { return st_; }
  bool active() const { return st_ != AF_IDLE; }
  // A click / tap means something to the session itself (not a view toggle).
  bool clickIsAction() const { return st_ == AF_NO_INTERNET || st_ == AF_NO_CODE; }
  // The session's screens get the activation-screen time (>= 2 min).
  bool screenIsSession() const { return st_ != AF_IDLE; }
  // 3.7.48: the code is on screen and the light polls for the activation.
  bool polling() const { return st_ == AF_SHOWING; }

  // An interactive wake / click / sync end wants the home screen of an
  // unactivated light. codeShowable: deviceAuthCode()[0]. preferQr: right
  // after Wi-Fi setup (the cold boot's portal): QR view first. offline: the
  // sync that just ran (cold boot / hold-to-sync, with the portal) could not
  // join Wi-Fi -- without a code that goes straight to "No internet" instead
  // of a second connect + portal.
  // 3.7.49 authNoCode: the sync that just ran got deviceState 401 twice
  // without a code (sync_auth.h SAS_NO_CODE) -> without a code now, the
  // "Not activated / click to retry" screen (AF_NO_CODE) instead of a connect.
  uint16_t start(uint32_t now, bool codeShowable, bool preferQr = false, bool offline = false,
                 bool authNoCode = false);
  // The end of RUN_CONNECT / RUN_PROVISION. joined: Wi-Fi up; v: what the
  // code request said (AFV_NONE = no answer); codeShowable: deviceAuthCode()[0]
  // after it.
  uint16_t onConnectDone(uint32_t now, bool joined, AfVerdict v, bool codeShowable);
  // The join (no portal) in front of path a's first poll failed.
  uint16_t onJoinFailed(uint32_t now);
  // A poll answer (already applied). codeChanged: the code on screen changed.
  uint16_t onPollAnswer(uint32_t now, AfVerdict v, bool codeChanged, bool codeShowable);
  // A click / tap while clickIsAction().
  uint16_t onClick(uint32_t now, bool codeShowable);
  // Every loop pass: the "Activated!" screen's end.
  uint16_t tick(uint32_t now);
  // The activation screen timed out (e) / something else takes over (a sync,
  // sleep, playback): end the session.
  uint16_t stop();

  uint32_t activatedAt() const { return actAt_; }

 private:
  uint16_t afterCode(bool codeShowable, bool joined);
  AfState st_ = AF_IDLE;
  uint32_t actAt_ = 0;
  bool authNoCode_ = false;   // 3.7.49: AF_NO_CODE came from the sync's 401 (which screen it redraws)
};

// Which first action an interactive home-screen request takes (a / b), for
// the logs: true = the saved code is shown at once.
inline bool actPathA(bool codeShowable) { return codeShowable; }

// The poll schedule: the first request right after the join (or ACT_POLL_MS
// after the loop's own code request), then ACT_POLL_MS after each one ended.
struct ActPollTimer {
  uint32_t last = 0;
  bool     any = false;
  void     mark(uint32_t now) { last = now; any = true; }
  bool     due(uint32_t now) const { return !any || (uint32_t)(now - last) >= ACT_POLL_MS; }
};

// ── 3.7.48: the per-loop decision (level-triggered) ─────────────────────────
struct ActLoopIn {
  bool needsActivation;   // deviceAuthNeedsActivation()
  bool screenOn;          // oledIsOn()
  bool onCodeScreen;      // the activation text or QR view is up
  bool busy;              // playing / track menu / still inside setup(): nothing here
  bool wifiUp;            // WiFi.status() == WL_CONNECTED
};
enum ActLoopOp : uint8_t {
  ALO_NONE = 0,
  ALO_START_SESSION,   // the code view is up with no session (a path that drew it directly): start one
  ALO_JOIN,            // AF_SHOWING, Wi-Fi down: join the saved network (no portal)
  ALO_POLL,            // AF_SHOWING, Wi-Fi up, poll due: one signed activationState request
};
ActLoopOp actLoopStep(const ActFlow &f, const ActPollTimer &t, const ActLoopIn &in, uint32_t now);
