// FW 3.7.46: the activation session of an unactivated light -- see activation_flow.h.
#include "activation_flow.h"

uint16_t ActFlow::start(uint32_t now, bool codeShowable, bool preferQr, bool offline, bool authNoCode) {
  (void)now;
  (void)preferQr;   // 3.7.50: every start shows the QR view (activation_screen.h)
  switch (st_) {
    case AF_IDLE:
      break;
    case AF_SHOWING:
    case AF_OFFLINE_CODE:
      return AFA_DRAW_QR;          // already running: just the screen again
    case AF_NO_INTERNET:
      return AFA_DRAW_NO_INTERNET;
    case AF_NO_CODE:
      return authNoCode_ ? AFA_DRAW_NOT_ACTIVATED : AFA_DRAW_NO_CODE;
    default:
      return AFA_NONE;               // connecting / portal / "Activated!": nothing to add
  }
  if (codeShowable) {                // a: the saved code at once, the network behind it
    st_ = AF_SHOWING;
    return AFA_DRAW_QR | AFA_START_POLL;   // 3.7.50: the QR first, always
  }
  if (authNoCode) {                  // 3.7.49: the sync's deviceState 401 (x2) brought no code
    st_ = AF_NO_CODE;
    authNoCode_ = true;
    return AFA_DRAW_NOT_ACTIVATED | AFA_WIFI_OFF;
  }
  if (offline) {                     // the sync's own connect + portal just failed
    st_ = AF_NO_INTERNET;
    return AFA_DRAW_NO_INTERNET | AFA_WIFI_OFF;
  }
  st_ = AF_CONNECTING;               // b (c inside the connect)
  return AFA_DRAW_CONNECTING | AFA_RUN_CONNECT;
}

uint16_t ActFlow::afterCode(bool codeShowable, bool joined) {
  if (joined && codeShowable) { st_ = AF_SHOWING;      return AFA_DRAW_QR | AFA_START_POLL; }
  if (joined)                 { st_ = AF_NO_CODE; authNoCode_ = false; return AFA_DRAW_NO_CODE | AFA_WIFI_OFF; }
  if (codeShowable)           { st_ = AF_OFFLINE_CODE; return AFA_DRAW_QR | AFA_WIFI_OFF; }
  st_ = AF_NO_INTERNET;
  return AFA_DRAW_NO_INTERNET | AFA_WIFI_OFF;
}

uint16_t ActFlow::onConnectDone(uint32_t now, bool joined, AfVerdict v, bool codeShowable) {
  if (st_ != AF_CONNECTING && st_ != AF_PROVISION) return AFA_NONE;
  if (joined && v == AFV_ACTIVATED) {   // the owner typed the code while the light slept
    st_ = AF_ACTIVATED;
    actAt_ = now;
    return AFA_DRAW_ACTIVATED;
  }
  if (joined && v == AFV_DELETED) {     // the full sync confirms the 410 twice and wipes
    st_ = AF_IDLE;
    return AFA_FULL_SYNC;
  }
  return afterCode(codeShowable, joined);
}

uint16_t ActFlow::onJoinFailed(uint32_t now) {
  (void)now;
  if (st_ != AF_SHOWING) return AFA_NONE;
  st_ = AF_PROVISION;                // c: the saved network can't be joined
  return AFA_STOP_POLL | AFA_RUN_PROVISION;
}

uint16_t ActFlow::onPollAnswer(uint32_t now, AfVerdict v, bool codeChanged, bool codeShowable) {
  if (st_ != AF_SHOWING) return AFA_NONE;
  switch (v) {
    case AFV_ACTIVATED:
      st_ = AF_ACTIVATED;
      actAt_ = now;
      return AFA_STOP_POLL | AFA_DRAW_ACTIVATED;
    case AFV_DELETED:
      st_ = AF_IDLE;
      return AFA_STOP_POLL | AFA_FULL_SYNC;
    case AFV_NEEDS:
      return (codeChanged || !codeShowable) ? AFA_REDRAW_CODE : AFA_NONE;
    default:
      return AFA_NONE;               // unsigned / invalid / no answer: keep polling
  }
}

uint16_t ActFlow::onClick(uint32_t now, bool codeShowable) {
  (void)now;
  (void)codeShowable;
  if (st_ == AF_NO_INTERNET) { st_ = AF_PROVISION;  return AFA_RUN_PROVISION; }
  if (st_ == AF_NO_CODE)     { st_ = AF_CONNECTING; return AFA_DRAW_CONNECTING | AFA_RUN_CONNECT; }
  return AFA_NONE;                   // the code views toggle in main.cpp (activation_state.h)
}

uint16_t ActFlow::tick(uint32_t now) {
  if (st_ == AF_ACTIVATED && (uint32_t)(now - actAt_) >= ACT_ACTIVATED_SCREEN_MS) {
    st_ = AF_IDLE;
    return AFA_FULL_SYNC;
  }
  return AFA_NONE;
}

uint16_t ActFlow::stop() {
  if (st_ == AF_IDLE) return AFA_NONE;
  st_ = AF_IDLE;
  return AFA_STOP_POLL | AFA_WIFI_OFF;
}

// 3.7.48: level-triggered -- see activation_flow.h. Polling depends only on
// the session state (AF_SHOWING) plus the timer, never on an earlier
// "start the worker" action having run, so no screen path can skip it.
ActLoopOp actLoopStep(const ActFlow &f, const ActPollTimer &t, const ActLoopIn &in, uint32_t now) {
  if (in.busy || !in.screenOn) return ALO_NONE;
  if (!f.active()) return (in.needsActivation && in.onCodeScreen) ? ALO_START_SESSION : ALO_NONE;
  if (!f.polling()) return ALO_NONE;
  if (!in.wifiUp) return ALO_JOIN;
  return t.due(now) ? ALO_POLL : ALO_NONE;
}
