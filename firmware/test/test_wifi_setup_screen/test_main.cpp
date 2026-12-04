// FW 3.7.47: the Wi-Fi provisioning screen rows + the short hotspot SSID.
// pio test -e native -f test_wifi_setup_screen
// The pixels are checked by the render harness (scripts/oled_render/render.sh).
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "constants.h"
#include "wifi_setup_screen.h"

void setUp() {}
void tearDown() {}

// Same rule as connect-util v1.5.0 buildApName(): 4 conversions ("%s" + 3)
// -> the last three MAC bytes.
static int conversions(const char *t) {
  int n = 0;
  for (const char *p = t; *p; ++p) {
    if (*p != '%') continue;
    if (p[1] == '%') { ++p; continue; }
    ++n;
  }
  return n;
}

static void test_rows_verbatim() {
  WifiSetupText t;
  wifiSetupBuildText(t, "TaleLightAP-A1B2C3", WIFI_AP_PASS);
  TEST_ASSERT_EQUAL_STRING("TaleLight Wifi Setup", t.line[0]);
  TEST_ASSERT_EQUAL_STRING(" ", t.line[1]);
  TEST_ASSERT_EQUAL_STRING("Connect to network:", t.line[2]);
  TEST_ASSERT_EQUAL_STRING("TaleLightAP-A1B2C3", t.line[3]);
  TEST_ASSERT_EQUAL_STRING(" ", t.line[4]);
  TEST_ASSERT_EQUAL_STRING("Password:", t.line[5]);
  TEST_ASSERT_EQUAL_STRING("12345678", t.line[6]);
  for (int i = 0; i < WSS_LINES; i++)
    TEST_ASSERT_EQUAL(i == WSS_SSID_LINE || i == WSS_PASS_LINE, t.bold[i]);
}

static void test_password_unchanged() {
  TEST_ASSERT_EQUAL_STRING("12345678", WIFI_AP_PASS);
}

static void test_ssid_last_three_mac_bytes_uppercase() {
  TEST_ASSERT_EQUAL(4, conversions(WIFI_AP_TEMPLATE));
  const unsigned char mac[6] = {0x24, 0x6f, 0x28, 0xa1, 0xb2, 0xc3};
  char ssid[40];
  snprintf(ssid, sizeof(ssid), WIFI_AP_TEMPLATE, PRODUCT_NAME, mac[3], mac[4], mac[5]);
  TEST_ASSERT_EQUAL_STRING("TaleLightAP-A1B2C3", ssid);
  TEST_ASSERT_EQUAL(18, (int)strlen(ssid));
  const unsigned char z[3] = {0x00, 0x0a, 0xff};
  snprintf(ssid, sizeof(ssid), WIFI_AP_TEMPLATE, PRODUCT_NAME, z[0], z[1], z[2]);
  TEST_ASSERT_EQUAL_STRING("TaleLightAP-000AFF", ssid);   // zero-padded, always 18
}

// Widths in the fonts drawWifiSetupScreen() uses: built-in 6x8 (6 px/char)
// and the 7 px-pitch small bold (7n - 1). 7 rows x 8 px = 56 <= 64.
static void test_every_row_fits_128x64() {
  WifiSetupText t;
  wifiSetupBuildText(t, "TaleLightAP-FFFFFF", WIFI_AP_PASS);
  for (int i = 0; i < WSS_LINES; i++) {
    const int n = (int)strlen(t.line[i]);
    const int w = t.bold[i] ? n * 7 - 1 : n * 6;
    TEST_ASSERT_TRUE_MESSAGE(w <= 128, t.line[i]);
  }
  TEST_ASSERT_TRUE(WSS_LINES * 8 <= 64);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_rows_verbatim);
  RUN_TEST(test_password_unchanged);
  RUN_TEST(test_ssid_last_three_mac_bytes_uppercase);
  RUN_TEST(test_every_row_fits_128x64);
  return UNITY_END();
}
