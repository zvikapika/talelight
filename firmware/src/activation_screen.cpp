#include "activation_screen.h"

#include <stdio.h>
#include <string.h>

static bool actCodeChar(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
}

bool actFormatCode(const char *code, char *out, size_t outSize) {
  if (!out || outSize == 0) return false;
  out[0] = 0;
  if (!code || outSize < 8) return false;
  const size_t n = strlen(code);
  char raw[7];
  if (n == 7 && code[4] == '-') {
    memcpy(raw, code, 4); memcpy(raw + 4, code + 5, 2);
  } else if (n == 6) {
    memcpy(raw, code, 6);
  } else {
    return false;
  }
  for (int i = 0; i < 6; i++) if (!actCodeChar(raw[i])) return false;
  snprintf(out, outSize, "%.4s-%.2s", raw, raw + 4);
  return true;
}

void actBuildText(ActText &t, const char *code, bool sdFault) {
  // 3.7.50: the code view (activation_screen.h).
  t.line[0] = "Activate this";
  t.line[1] = "TaleLight with";
  t.line[2] = "this code in";
  t.line[3] = sdFault ? "the app: SD error" : "the app:";
  for (int i = 0; i < ACT_TEXT_LINES; i++) { t.bold[i] = false; t.large[i] = false; }
  char shown[8];
  t.bold[ACT_CODE_LINE] = true;
  if (actFormatCode(code, shown, sizeof(shown))) {
    snprintf(t.codeLine, sizeof(t.codeLine), "%s", shown);
    t.large[ACT_CODE_LINE] = true;     // 7 x 12 px = 84 px wide, 16 high
  } else {
    // No code the light may show yet: the activation session (3.7.46,
    // activation_flow.h) is fetching one ("Code: hold lamp 5 s" until 3.7.45).
    // Too wide for the large font: the small bold one.
    snprintf(t.codeLine, sizeof(t.codeLine), "Getting code...");
  }
  t.line[ACT_CODE_LINE] = t.codeLine;
}

int actStatusText(ActStatusScreen s, const char *line[ACT_STATUS_MAX_LINES], bool bold[ACT_STATUS_MAX_LINES]) {
  for (int i = 0; i < ACT_STATUS_MAX_LINES; i++) { line[i] = ""; bold[i] = false; }
  bold[0] = true;
  switch (s) {
    case ASTAT_CONNECTING:
      line[0] = "Connecting...";
      return 1;
    case ASTAT_NO_INTERNET:
      line[0] = "No internet -";
      line[1] = "check Wi-Fi";
      line[2] = "click: Wi-Fi setup";
      return 3;
    case ASTAT_NO_CODE:
      line[0] = "No code yet";
      line[1] = "server busy";
      line[2] = "click to retry";
      return 3;
    case ASTAT_AUTH_RETRY:          // 3.7.49
      line[0] = "Not activated";
      line[1] = "yet - connecting...";
      return 2;
    case ASTAT_NOT_ACTIVATED:       // 3.7.49
      line[0] = "Not activated";
      line[1] = "no code yet";
      line[2] = "click to retry";
      return 3;
    case ASTAT_ACTIVATED:
    default:
      line[0] = "Activated!";
      return 1;
  }
}

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
#include <common_oled_util.h>

bool drawActivationText(const char *code, bool sdFault) {
  ActText t;
  actBuildText(t, code, sdFault);
  OledTextLine lines[ACT_TEXT_LINES];
  for (int i = 0; i < ACT_TEXT_LINES; i++)
    lines[i] = {t.line[i], t.large[i] ? OLED_FONT_LARGE : t.bold[i] ? OLED_FONT_SMALL_BOLD : OLED_FONT_SMALL, true};
  return drawLines(lines, ACT_TEXT_LINES);
}

bool drawActivationQr(const char *url, uint8_t qrVersion) {
  if (drawQR(url, qrVersion)) return true;
  drawText("QR failed", url);
  return false;
}

bool drawActivationStatus(ActStatusScreen s) {
  const char *l[ACT_STATUS_MAX_LINES];
  bool b[ACT_STATUS_MAX_LINES];
  const int n = actStatusText(s, l, b);
  OledTextLine lines[ACT_STATUS_MAX_LINES];
  for (int i = 0; i < n; i++) lines[i] = {l[i], b[i] ? OLED_FONT_SANS_BOLD : OLED_FONT_SMALL, true};
  return drawLines(lines, n);
}
#endif
