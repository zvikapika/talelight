#include "common_util.h"
#include <esp_mac.h>   // esp_read_mac, for deviceIdFromMac()
#include <esp_timer.h> // esp_timer_create/start_once, for disableBrownoutTemporarily()
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>

void yieldAndTinyDelay() {
  delay(1);
  yield();
}

void delayAndYield(int dur) {
  long start = millis();
  while ((millis() - start) < dur) {
    yieldAndTinyDelay();
  }
}

void restart() {
  DBGLN(F("*** R E S T A R T I N G"));
  delay(100);
  esp_restart();
}

boolean wifiConnected() {
  return (WiFi.status() == WL_CONNECTED);
}

int map_int(int v, int min1, int max1, int min2, int max2) {
  return (float(v - min1) / float(max1 - min1)) * (max2 - min2) + min2;
}

String base64UrlEncode(const uint8_t* data, size_t len) {
  String result = "";
  const char* base64_chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  int val = 0, valb = -6;
  for (size_t i = 0; i < len; ++i) {
    val = (val << 8) + data[i];
    valb += 8;
    while (valb >= 0) {
      result += base64_chars[(val >> valb) & 0x3F];
      valb -= 6;
    }
  }
  if (valb > -6) result += base64_chars[((val << 8) >> (valb + 8)) & 0x3F];
  return result;
}

String hashMacAddress(const String& macAddress) {
  uint8_t hash[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, (const unsigned char*)macAddress.c_str(), macAddress.length());
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  String encoded = base64UrlEncode(hash, sizeof(hash));
  return encoded.substring(0, 32);
}

String deviceIdFromMac(size_t len) {
  // Produce the same colon-separated uppercase hex string Arduino's
  // WiFi.macAddress() returns, then hash it — so an id derived here matches one
  // derived from WiFi.macAddress() on the same device.
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  // Deliberately goes through hashMacAddress() rather than re-implementing the
  // hash: that keeps this byte-identical to what the fleet already computes.
  String id = hashMacAddress(String(macStr));
  if (len == 0 || len >= id.length()) return id;   // clamped at 32 by hashMacAddress
  return id.substring(0, len);
}

String getHttpContent(String url, uint32_t timeoutMs) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (timeoutMs > 0) http.setTimeout(timeoutMs);
  http.begin(client, url);
  int httpCode = http.GET();
  if (httpCode > 0 && httpCode == HTTP_CODE_OK) {
    String payload = http.getString();
    http.end();
    return payload;
  }
  DBGF("GET failed, HTTP code: %d, error: %s\n", httpCode, http.errorToString(httpCode).c_str());
  http.end();
  return String();
}

static void _reenableBrownout(void* /*arg*/) {
  // Setting the ENA bit back to 1 restores hardware brownout detection to
  // its normal (default-on) behaviour -- same register, same bit
  // disableBrownoutTemporarily() cleared.
  SET_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
  DBGLN(F("[brownout] re-enabled after grace window"));
}

void disableBrownoutTemporarily(uint32_t reenableAfterMs) {
  // Direct register clear -- the standard, well-known ESP32 Arduino-core
  // idiom for this (no public driver API exists for brownout on this
  // chip). Must run before the inrush-causing power-up call, which is why
  // this function's own doc comment insists on "absolute first line of
  // setup()": once the sag happens with the detector still armed, it's
  // already too late.
  CLEAR_PERI_REG_MASK(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_BROWN_OUT_ENA);
  DBGF("[brownout] disabled for %lu ms grace window\n", (unsigned long)reenableAfterMs);

  esp_timer_handle_t timer;
  esp_timer_create_args_t args = {};
  args.callback = _reenableBrownout;
  args.name     = "reenable_bod";
  // esp_timer_create can fail (e.g. out of timer slots) -- if it does,
  // brownout simply stays off for the rest of this boot rather than the
  // function silently doing nothing at all. Logged so a failure here is
  // visible in the field rather than looking like the grace window itself
  // just never re-armed for no reason.
  if (esp_timer_create(&args, &timer) == ESP_OK) {
    esp_timer_start_once(timer, (uint64_t)reenableAfterMs * 1000ULL);
  } else {
    DBGLN(F("[brownout] esp_timer_create failed -- brownout will stay disabled for the rest of this boot"));
  }
}
