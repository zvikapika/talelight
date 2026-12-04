#pragma once
// Option A device authentication on the light (FW 3.7.21).
// Design + protocol: docs/privacy/device-auth-option-a.md.
//
//  - deviceAuthEnsureKey(): on the first sync with Wi-Fi up, makes an Ed25519
//    key pair from the hardware RNG (true random only while the radio is on),
//    self-tests it and stores the 32-byte seed in NVS ("tlauth"/"seed"). Later
//    boots just load it. The seed never leaves the chip.
//  - deviceAuthSign(): adds X-TL-Kid / X-TL-Pub / X-TL-Ts / X-TL-Sig / X-TL-Fw
//    to a request for API_BASE (never to downloads, OTA or the debug log).
//  - deviceAuthOnResponse(): reads X-TL-Time (sets the clock when it is unset
//    or > 30 s off), X-TL-Auth and X-TL-Code (the activation code to show).
//  - 3.7.45: the activation state + code also go to NVS ("tlact",
//    activation_state.h) and come back on every boot (deviceAuthRestore()),
//    so a reset (OTA, brownout, power loss) no longer forgets "unactivated".
#include <Arduino.h>

#include "activation_state.h"   // DevAuthState (3.7.45: moved there)

class HTTPClient;

struct DeviceAuthDiag {
  bool    keyReady;
  bool    keyNew;          // generated during this boot
  uint8_t selfTest;        // 0 not run, 1 ok, 2 sign/verify failed, 3 golden vector mismatch
  uint16_t signMs;         // last signature (canonical + Ed25519)
  uint16_t signMaxMs;
  uint8_t clockSets;       // clock set from X-TL-Time since the last ev=auth record
  int32_t lastSkewS;       // device - server at the last X-TL-Time that moved the clock
};

// The deviceId that goes into every signed string (main.cpp's deviceId).
void deviceAuthSetDeviceId(const char* id);
// True if a key seed is already in NVS (cheap; no crypto, no Wi-Fi needed).
bool deviceAuthKeyStored();
bool deviceAuthEnsureKey();
bool deviceAuthHasKey();
const char* deviceAuthKid();   // "" until the key is ready

// HTTPClient::collectHeaders() list for API responses.
extern const char* DEVICE_AUTH_RESPONSE_HEADERS[];
extern const size_t DEVICE_AUTH_RESPONSE_HEADER_COUNT;

// True if url is an API_BASE request that must be signed.
bool deviceAuthIsApiUrl(const char* url);
// Adds the X-TL-* headers (no-op if the key isn't ready). body may be null.
// 3.7.49: returns true when the request was signed; the timestamp it was
// signed with is deviceAuthLastSignTs() (tlResignNeeded() after the answer).
bool deviceAuthSign(HTTPClient& http, const char* method, const char* url, const uint8_t* body, size_t bodyLen);
uint32_t deviceAuthLastSignTs();
// After an API response: returns true if it moved the clock (the caller then
// retries a 401 once, since the old timestamp was outside the server window).
bool deviceAuthOnResponse(HTTPClient& http);
// 3.7.46: the same in two halves, so the activation poll worker (another
// task) only COPIES the answer headers and the loop task applies them (the
// RTC/NVS state, the clock and the code on screen stay single-writer).
struct DevAuthAnswer {
  char time[16] = {0};   // X-TL-Time
  char auth[12] = {0};   // X-TL-Auth
  char code[12] = {0};   // X-TL-Code
  char left[12] = {0};   // X-TL-Code-Left
};
void deviceAuthCollect(HTTPClient& http, DevAuthAnswer& a);
bool deviceAuthApply(const DevAuthAnswer& a);

DevAuthState deviceAuthState();
// The activation code to show ("XXXX-XX"), or "" if none / it would expire
// within DEVICE_AUTH_CODE_MARGIN_S by the light's clock (3.7.46: the server's
// codes live 24 h; a power loss resets the clock, which makes it "").
const char* deviceAuthCode();
// The server asked for activation (with or without a still-fresh code).
// 3.7.45: also true after a reset when NVS says so, or with no key at all.
bool deviceAuthNeedsActivation();

// 3.7.45: early in setup(), before anything asks deviceAuthNeedsActivation():
// RTC state empty (any reset) -> state + code from NVS "tlact" (no key in
// NVS = never activated). Cheap (one NVS read), no Wi-Fi.
void deviceAuthRestore();
// The stored record (state ACTS_UNKNOWN until a 3.7.45+ firmware saw an answer).
const ActPersist& deviceAuthPersisted();
// 3.7.42 wipe: store "needs activation" (call after the NVS namespaces were cleared).
void deviceAuthMarkWiped();

const DeviceAuthDiag& deviceAuthDiag();
void deviceAuthDiagResetSync();
