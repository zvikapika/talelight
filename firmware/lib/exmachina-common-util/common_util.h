#pragma once

// common_util — project-agnostic helpers: timing, restart, HTTP GET, hashing.
// Reusable across ESP32 IoT/interactive projects. No app-specific dependencies.

#include <Arduino.h>
#include <WiFi.h>
#include <stdint.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <mbedtls/sha256.h>

// ── Debug logging ─────────────────────────────────────────────────────────────
// All debug output across these libraries (and the app) goes through DBG/DBGLN/
// DBGF. Build production firmware with -DDEBUG_ENABLED=0 (in platformio.ini
// build_flags) to compile every debug message out at once: the format strings
// are stripped from the binary and there is zero runtime cost. Defaults to on.
#ifndef DEBUG_ENABLED
#define DEBUG_ENABLED 1
#endif

#if DEBUG_ENABLED
  #define DBG(...)    Serial.print(__VA_ARGS__)
  #define DBGLN(...)  Serial.println(__VA_ARGS__)
  #define DBGF(...)   Serial.printf(__VA_ARGS__)
#else
  #define DBG(...)    do {} while (0)
  #define DBGLN(...)  do {} while (0)
  #define DBGF(...)   do {} while (0)
#endif

void yieldAndTinyDelay();
void delayAndYield(int dur);
void restart();
boolean wifiConnected();
int map_int(int v, int min1, int max1, int min2, int max2);
String base64UrlEncode(const uint8_t* data, size_t len);
String hashMacAddress(const String& macAddress);

// ── Brownout detector (inrush-current boot loops) ───────────────────────────
// Symptom this fixes: a peripheral rail (amp + LED strip, gated by a single
// power-enable pin) snapping HIGH all at once draws a real inrush current
// spike as decoupling caps charge and the amp's output stage powers up. On
// a board where that rail shares regulation headroom with the ESP32's own
// 3.3V, the resulting sag trips the ESP32's HARDWARE brownout detector,
// which resets the chip immediately -- which re-runs the exact same
// power-up sequence on the very next boot, so it resets again. Forever.
// Removing the current-hungry load (e.g. unplugging the amp) removes the
// sag, which is why the loop stops the moment that load is disconnected --
// that is diagnostic confirmation of this exact mechanism, not a coincidence.
//
// Call disableBrownoutTemporarily() as the ABSOLUTE FIRST line of setup(),
// before anything else runs (before Serial.begin(), before any peripheral
// power-up) -- the detector must be off BEFORE the inrush-causing
// digitalWrite(PERIPHERAL_POWER_PIN, HIGH) executes, not after. It
// schedules an esp_timer one-shot to re-enable the detector after
// reenableAfterMs (default 3000ms -- comfortably past every rail power-up
// this fleet does, tune down once confirmed fixed in the field, same
// convention as ANNOUNCEMENT_START_DELAY_MS's "start generous" precedent).
// The re-enable is deliberately NOT tied to any specific power-up call
// finishing: the whole point is a fixed grace window covering boot, not a
// dependency on the caller's own code being bug-free about when it powers
// the rail.
//
// Brownout stays OFF for the whole grace window, including any code the
// caller runs after this call returns -- if that code has a genuine crash
// (not an inrush sag) during the window, it will NOT get the brownout
// reset's usual data-corruption protection. This is an accepted trade-off:
// the alternative (leaving brownout on) is the boot loop this function
// exists to fix.
void disableBrownoutTemporarily(uint32_t reenableAfterMs = 3000);

// Stable per-device id: SHA-256 of the factory MAC, base64url, first `len` chars.
// This is the one device-id derivation for the whole fleet — StoryBox and
// TalkieClockie take the full 32, TaleLight takes 24 to fit its QR payload.
//
// Reads the MAC from eFuse (esp_read_mac) rather than WiFi.macAddress(). Same
// value, but it works before the WiFi driver is up: WiFi.macAddress() goes
// through esp_netif_get_mac(), which yields "00:00:00:00:00:00" when the netif
// does not exist yet — hashing that would mint a bogus, shared device id.
//
// len is clamped to 32, the width hashMacAddress() produces. A shorter id is a
// prefix of a longer one, so lengths stay mutually consistent across projects.
//
// NOT named computeDeviceId(): TaleLight already has a file-local function by
// that name, and merely declaring this one here was enough to break its build.
String deviceIdFromMac(size_t len = 32);

// HTTPS GET (TLS certificate not verified). Returns body on 200, else "".
// timeoutMs 0 (the default) leaves HTTPClient's own timeout untouched, which is
// the behaviour every existing caller already relies on.
String getHttpContent(String url, uint32_t timeoutMs = 0);
