#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "common_connect_util.h"
#include "log_util.h"

// 3.7.9: one diagnostic line per failed HTTP(S) request, so a field log tells
// the failure classes apart without a debugger:
//  - code < 0 is HTTPClient's own error (no HTTP response at all); -1
//    (HTTPC_ERROR_CONNECTION_REFUSED) means the TCP connect or the TLS
//    handshake failed. tls="..." is mbedtls' last error: empty with -1 means
//    TCP/DNS never connected, non-empty means the handshake failed.
//  - net=... is the live IP config and whether it was a cached lease
//    (connect-util "DHCP skip") or a fresh DHCP lease.
//  - largestBefore is the largest free heap block right before the request;
//    a TLS session needs a few contiguous ~16 KB buffers.
inline void logHttpFailure(const char* what, int code, WiFiClientSecure& client,
                           uint32_t largestBefore) {
  char tls[96];
  tls[0] = '\0';
  if (code < 0) client.lastError(tls, sizeof(tls));
  LOGF("%s -> %d (%s) tls=\"%s\" heap largest before=%u now=%u | %s\n", what, code,
       code < 0 ? HTTPClient::errorToString(code).c_str() : "HTTP status", tls,
       (unsigned)largestBefore, (unsigned)ESP.getMaxAllocHeap(),
       wifiConnectNetInfo().c_str());
}
