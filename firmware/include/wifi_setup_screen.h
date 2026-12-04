#pragma once
// 3.7.47: the Wi-Fi provisioning ("WiFi Setup" portal) screen (Zvika
// 2026-12-02). Exactly these seven rows, on a 9 px pitch (1 px margins):
//     TaleLight Wifi Setup
//     <blank>
//     Connect to network:
//     TaleLightAP-A1B2C3        <- bold (the hotspot's SSID)
//     <blank>
//     Password:
//     12345678                  <- bold (WIFI_AP_PASS)
// The SSID is 'TaleLightAP-' + the last 3 MAC bytes as 6 uppercase hex chars
// (constants.h WIFI_AP_TEMPLATE, connect-util v1.5.0): 18 chars = 125 px in
// the 7 px-pitch bold font, so it always fits one line. It is drawn once per
// portal run on EVERY provisioning entry (first boot / no network stored,
// the activation session's click -> Wi-Fi setup and "No internet" -> click,
// a sync whose staged connect falls through to the portal); hold-to-reset
// erases Wi-Fi and reboots into the same path. The panel's 180 deg setting
// (3.7.40) is applied by common_oled_util itself.
// The rows are pure (native-tested, test_wifi_setup_screen); the drawing
// goes through drawLines() on the device and in the render harness.

static const int WSS_LINES = 7;
static const int WSS_SSID_LINE = 3;
static const int WSS_PASS_LINE = 6;

struct WifiSetupText {
  const char *line[WSS_LINES];   // " " = a blank row (keeps the 8 px row height)
  bool        bold[WSS_LINES];
};

void wifiSetupBuildText(WifiSetupText &t, const char *apName, const char *apPass);

#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
// Draw it. Returns false if a line clipped (drawLines()).
bool drawWifiSetupScreen(const char *apName, const char *apPass);
#endif
