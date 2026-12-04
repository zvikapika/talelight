// OLED render harness: runs the REAL common_oled_util drawing code (and the
// product's activation_screen.cpp) on the host against a 128x64 1-bit
// canvas (shim/Adafruit_SH110X.h) and dumps each screen as a PBM. render.sh
// builds it and turns the PBMs into PNGs. Exit code != 0 if a screen
// clipped (drawLines() false) or the QR failed.
//
//   ./render.sh [outdir]
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_SH110X.h>
#include <common_oled_util.h>
#include "activation_screen.h"
#include "wifi_setup_screen.h"
#include "guide_screen.h"

TwoWire Wire;
// 3.7.52: settable clock, so the title renders can step the marquee
uint32_t g_harnessNowMs = 0;
uint32_t millis() { return g_harnessNowMs; }
int renderTitles(bool (*dump)(const char *));   // render_titles.cpp (3.7.52)

static Adafruit_SH1106G *g_disp = nullptr;
void harnessRegisterDisplay(Adafruit_SH1106G *d) { g_disp = d; }
Adafruit_SH1106G *harnessDisplay() { return g_disp; }

static const char *g_outDir = ".";

// The panel's own pixel buffer (GFXcanvas1 raw, i.e. what the SH1106 gets).
// With rotation 180 this is the image upside down -- right way up on a panel
// mounted the other way round.
static bool dumpPbm(const char *name) {
  char path[512];
  snprintf(path, sizeof(path), "%s/%s.pbm", g_outDir, name);
  FILE *f = fopen(path, "w");
  if (!f) { perror(path); return false; }
  const int W = g_disp->width(), H = g_disp->height();   // rotation 0 or 2: same as the raw size
  const uint8_t *buf = g_disp->getBuffer();
  fprintf(f, "P1\n%d %d\n", W, H);
  int lit = 0;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      const bool on = buf[y * ((W + 7) / 8) + x / 8] & (0x80 >> (x & 7));
      lit += on;
      fputc(on ? '1' : '0', f);
    }
    fputc('\n', f);
  }
  fclose(f);
  printf("%-28s %4d lit px -> %s\n", name, lit, path);
  return true;
}

int main(int argc, char **argv) {
  if (argc > 1) g_outDir = argv[1];
  OledConfig cfg;
  cfg.widthPx = 128;
  cfg.heightPx = 64;
  setupOled(cfg);
  if (!g_disp) { fprintf(stderr, "no display\n"); return 2; }

  const char *code = "7KQ2-M9";   // sample; the server sends "XXXX-XX" (X-TL-Code)
  const char *url  = "https://<project-id>.web.app/d/Ab3dEf6hIj9kLm2nOp5qRs8t";   // 24-char id
  int bad = 0;

  ActText t;
  actBuildText(t, code, false);
  for (int i = 0; i < ACT_TEXT_LINES; i++) {
    const OledFont f = t.large[i] ? OLED_FONT_LARGE : t.bold[i] ? OLED_FONT_SMALL_BOLD : OLED_FONT_SMALL;
    printf("  line %d %-20s %s %3d px wide\n", i + 1, t.line[i], t.large[i] ? "large" : t.bold[i] ? "bold " : "small",
           oledTextWidthPx(t.line[i], f));
  }
  // Worst case: the widest Crockford characters (3.7.50: the bare code, large).
  {
    const char *const worst[] = {"WWWW-WW", "MMMM-MM", "0000-00"};
    for (const char *w : worst)
      printf("  worst %-10s large %3d  small-bold %3d px\n", w, oledTextWidthPx(w, OLED_FONT_LARGE), oledTextWidthPx(w, OLED_FONT_SMALL_BOLD));
    if (!drawActivationText("WWWW-WW", true)) { fprintf(stderr, "worst code view clipped\n"); bad++; }
    dumpPbm("activation_code_worst");
    // the web app's "press the knob" animation (index.html) draws this one
    // (pbm2svgpath.py) next to activation_qr
    if (!drawActivationText("XXXX-XX", false)) { fprintf(stderr, "placeholder code view clipped\n"); bad++; }
    dumpPbm("activation_code_placeholder");
  }

  for (int rot = 0; rot < 2; rot++) {
    oledSetRotate180(rot == 1);
    const char *sfx = rot ? "_rot180_panel" : "";
    char n[64];
    if (!drawActivationText(code, false)) { fprintf(stderr, "code view clipped\n"); bad++; }
    snprintf(n, sizeof(n), "activation_code%s", sfx); dumpPbm(n);
    if (!drawActivationQr(url, 3)) { fprintf(stderr, "QR failed\n"); bad++; }
    snprintf(n, sizeof(n), "activation_qr%s", sfx); dumpPbm(n);
  }
  // 3.7.47: the Wi-Fi provisioning screen (wifi_setup_screen.h), with the
  // widest-ink SSID too (bold 'W' isn't in hex; '8'/'0'/'B' are full cells).
  for (int rot = 0; rot < 2; rot++) {
    oledSetRotate180(rot == 1);
    char n[64];
    if (!drawWifiSetupScreen("TaleLightAP-A1B2C3", "12345678")) { fprintf(stderr, "wifi setup clipped\n"); bad++; }
    snprintf(n, sizeof(n), "wifi_setup%s", rot ? "_rot180_panel" : ""); dumpPbm(n);
  }
  oledSetRotate180(false);
  // 3.7.48: the no-tales guidance screen (guide_screen.h)
  for (int rot = 0; rot < 2; rot++) {
    oledSetRotate180(rot == 1);
    char n[64];
    if (!drawGuideScreen()) { fprintf(stderr, "guide clipped\n"); bad++; }
    snprintf(n, sizeof(n), "guide%s", rot ? "_rot180_panel" : ""); dumpPbm(n);
  }
  oledSetRotate180(false);
  {
    GuideText g;
    guideBuildText(g);
    for (int i = 0; i < GUIDE_LINES; i++) printf("  guide %-18s small %3d px\n", g.line[i], oledTextWidthPx(g.line[i], OLED_FONT_SMALL));
  }
  {
    const char *w[] = {"TaleLight Wifi Setup", "Connect to network:", "Password:"};
    for (const char *s : w) printf("  wifi %-22s small %3d px\n", s, oledTextWidthPx(s, OLED_FONT_SMALL));
    printf("  wifi %-22s bold  %3d px\n", "TaleLightAP-8B8B8B", oledTextWidthPx("TaleLightAP-8B8B8B", OLED_FONT_SMALL_BOLD));
    if (!drawWifiSetupScreen("TaleLightAP-8B0D8B", "12345678")) { fprintf(stderr, "wifi setup (worst) clipped\n"); bad++; }
    dumpPbm("wifi_setup_worst");
  }
  if (!drawActivationText("", false)) { fprintf(stderr, "no-code view clipped\n"); bad++; }
  dumpPbm("activation_code_nocode");
  if (!drawActivationText(code, true)) { fprintf(stderr, "sd view clipped\n"); bad++; }
  dumpPbm("activation_code_sdfault");
  // 3.7.46: the activation session's status screens (activation_flow.h)
  {
    const struct { ActStatusScreen s; const char *name; } st[] = {
      {ASTAT_CONNECTING, "act_status_connecting"}, {ASTAT_NO_INTERNET, "act_status_no_internet"},
      {ASTAT_NO_CODE, "act_status_no_code"}, {ASTAT_ACTIVATED, "act_status_activated"},
      // 3.7.49 (sync_auth.h): the first sync's deviceState 401 without a code
      {ASTAT_AUTH_RETRY, "act_status_auth_retry"}, {ASTAT_NOT_ACTIVATED, "act_status_not_activated"}};
    for (const auto &e : st) {
      if (!drawActivationStatus(e.s)) { fprintf(stderr, "%s clipped\n", e.name); bad++; }
      dumpPbm(e.name);
    }
  }
  // 3.7.52: UTF-8 tale titles -- list, track menu, marquee, download screen
  bad += renderTitles(dumpPbm);
  return bad ? 1 : 0;
}
