#pragma once
// 3.7.43: the activation screen (Zvika 2026-12-01). While the light's key is
// not activated (device_auth.h deviceAuthNeedsActivation()) it shows a TEXT
// view, exactly these five lines:
//     Activate this
//     TaleLight by
//     scanning QR
//     (click to show)
//     Use Code: XXXX-XX        <- bold, the most legible line
// A knob click or a touch tap toggles to the QR view (the light's page,
// <project-id>.web.app/d/<id>, full screen) and back. Knob turning does nothing
// there. The 2 min screen time (boot_seq.h ACTIVATION_SCREEN_MIN_MS) covers
// both views; every wake starts on the text view.
//
// Without a showable code (none yet, or it would expire while on screen) the
// last line asks for a sync instead; with a failed SD card (3.7.39) the hint
// line names it. The strings are pure (native-tested, test_activation_screen);
// the drawing goes through common_oled_util drawLines()/drawQR() on the
// device and in the render harness (scripts/oled_render).
//
// FW 3.7.50 (t_508d5500, Zvika 2026-12-02): the QR view (the light's page) is
// the activation screen's DEFAULT view -- every wake / session start shows
// it. Only a knob (encoder button) press shows the CODE view, for
// ACT_CODE_VIEW_MS, then the QR comes back by itself; a press during those
// 3 s restarts them (ActCodeView). A touch tap does nothing to the views any
// more (it still cycles the lamp, and the 5 s hold-to-sync still works). The
// waking click is not a press (activation_state.h KnobWakeGate). The code
// view's text (orchestrator decision, Zvika may adjust):
//     Activate this
//     TaleLight with
//     this code in
//     the app:
//     XXXX-XX                  <- OLED_FONT_LARGE (12x16 cells), the most legible
// With a failed SD card the fourth line reads "the app: SD error".
//
// FW 3.7.51 (t_e887948d, Zvika 2026-12-02): a knob press ON the code view
// switches straight back to the QR (a toggle) instead of restarting the 3 s:
//     QR (default) --press--> code view --press OR ACT_CODE_VIEW_MS--> QR
// (activation_state.h actClickWhileBrowsing(ASCR_ACT_TEXT) -> ACLK_SHOW_ACT_QR).

#include <stddef.h>
#include <stdint.h>

static const int ACT_TEXT_LINES = 5;
static const int ACT_CODE_LINE  = 4;   // index of the code line

struct ActText {
  const char *line[ACT_TEXT_LINES];
  bool        bold[ACT_TEXT_LINES];    // the code line
  bool        large[ACT_TEXT_LINES];   // 3.7.50: drawn in OLED_FONT_LARGE (a real code)
  char        codeLine[32];            // backing store for line[ACT_CODE_LINE]
};

// 3.7.50: how long a knob press shows the code view.
static const uint32_t ACT_CODE_VIEW_MS = 3000;

// 3.7.50: the code view's timer. press(): a knob press on the QR shows the
// code view and starts the 3 s (3.7.51: a press on the code view hides it --
// the QR -- instead of restarting them). expired(): the code view had its
// time -> back to the QR. hide(): any other screen took over.
struct ActCodeView {
  bool     shown = false;
  uint32_t since = 0;
  void press(uint32_t now) { shown = true; since = now; }
  void hide() { shown = false; }
  bool expired(uint32_t now) const { return shown && (uint32_t)(now - since) >= ACT_CODE_VIEW_MS; }
};

// 3.7.50: the inputs that reach the activation screen and what they do there.
enum ActInput : uint8_t { ACTIN_KNOB_PRESS = 0, ACTIN_TOUCH_TAP, ACTIN_KNOB_TURN };
// true = this input shows the code view (only the knob press).
inline bool actInputShowsCode(ActInput in) { return in == ACTIN_KNOB_PRESS; }

// The code as shown: "XXXX-XX". Accepts the 7-char dashed form the server
// sends (X-TL-Code) or 6 bare characters; anything else -> "" (false).
bool actFormatCode(const char *code, char *out, size_t outSize);

// The five lines for `code` ("" / nullptr = no showable code).
void actBuildText(ActText &t, const char *code, bool sdFault);

// (3.7.43-3.7.49 toggled text <-> QR on every click / tap: actViewAfterClick()
// is gone with 3.7.50's knob-only, timed code view.)

// 3.7.46 (activation_flow.h): the session's status screens.
enum ActStatusScreen : uint8_t {
  ASTAT_CONNECTING = 0,   // b: "Connecting..."
  ASTAT_NO_INTERNET,      // no code + Wi-Fi setup failed / timed out; a click opens the portal again
  ASTAT_NO_CODE,          // joined, but the server gave no code; a click retries
  ASTAT_ACTIVATED,        // d: "Activated!" (then the full sync)
  // 3.7.49 (sync_auth.h): the interactive sync's deviceState 401 without a code
  ASTAT_AUTH_RETRY,       // "Not activated / yet - connecting..." while the sync asks once more
  ASTAT_NOT_ACTIVATED,    // still no code: "Not activated / no code yet / click to retry"
};
static const int ACT_STATUS_MAX_LINES = 3;
// The lines of a status screen (bold[i]: the title). Returns the count.
int actStatusText(ActStatusScreen s, const char *line[ACT_STATUS_MAX_LINES], bool bold[ACT_STATUS_MAX_LINES]);

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
// Draw the text view. Returns false if a line clipped (drawLines()).
bool drawActivationText(const char *code, bool sdFault);
// Draw the QR view (the light's page). Returns false if the QR failed (a
// "QR failed" text screen with the URL is drawn instead).
bool drawActivationQr(const char *url, uint8_t qrVersion);
// 3.7.46: a status screen. Returns false if a line clipped.
bool drawActivationStatus(ActStatusScreen s);
#endif
