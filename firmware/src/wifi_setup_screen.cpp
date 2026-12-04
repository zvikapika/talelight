#include "wifi_setup_screen.h"

void wifiSetupBuildText(WifiSetupText &t, const char *apName, const char *apPass) {
  t.line[0] = "TaleLight Wifi Setup";
  t.line[1] = " ";
  t.line[2] = "Connect to network:";
  t.line[3] = apName ? apName : "";
  t.line[4] = " ";
  t.line[5] = "Password:";
  t.line[6] = apPass ? apPass : "";
  for (int i = 0; i < WSS_LINES; i++) t.bold[i] = false;
  t.bold[WSS_SSID_LINE] = true;
  t.bold[WSS_PASS_LINE] = true;
}

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
#include <common_oled_util.h>

bool drawWifiSetupScreen(const char *apName, const char *apPass) {
  WifiSetupText t;
  wifiSetupBuildText(t, apName, apPass);
  // Every row is a built-in 6x8 cell (8 px high, the blanks too): 7 x 8 =
  // 56 px, drawLines() spreads the 8 spare px -> rows at y = 1, 10, ..., 55.
  OledTextLine lines[WSS_LINES];
  for (int i = 0; i < WSS_LINES; i++)
    lines[i] = {t.line[i], t.bold[i] ? OLED_FONT_SMALL_BOLD : OLED_FONT_SMALL, true};
  return drawLines(lines, WSS_LINES);
}
#endif
