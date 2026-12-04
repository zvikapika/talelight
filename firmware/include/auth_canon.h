#pragma once
// Pure (no Arduino) helpers for Option A device authentication (FW 3.7.21).
// Built into both the firmware and the native tests (test/test_auth), which
// check them against vectors made by the server's own device_auth.js.
// Protocol: docs/privacy/device-auth-option-a.md.
#include <stddef.h>
#include <stdint.h>

#define TL_SHA256_LEN  32
#define TL_PUB_LEN     32
#define TL_SIG_LEN     64
#define TL_KID_CHARS   16
#define TL_PUB_B64     43   // base64url, no padding, of 32 bytes
#define TL_SIG_B64     86   // ... of 64 bytes
#define TL_CODE_CHARS  7    // "XXXX-XX"

// One-shot and incremental SHA-256 (FIPS 180-4), portable C.
struct TlSha256 {
  uint32_t h[8];
  uint64_t bits;
  uint8_t  buf[64];
  uint32_t used;
};
void tlSha256Init(TlSha256& c);
void tlSha256Update(TlSha256& c, const void* data, size_t len);
void tlSha256Final(TlSha256& c, uint8_t out[TL_SHA256_LEN]);
void tlSha256(const void* data, size_t len, uint8_t out[TL_SHA256_LEN]);

// base64url without padding. Returns chars written (excl. NUL), or 0 if cap
// is too small. out is always NUL-terminated when cap > 0.
size_t tlB64url(const uint8_t* in, size_t n, char* out, size_t cap);
// Lowercase hex. out needs 2*n+1.
void tlHex(const uint8_t* in, size_t n, char* out);

// kid = first 16 chars of base64url(SHA-256(pub)). out needs 17.
void tlKid(const uint8_t pub[TL_PUB_LEN], char out[TL_KID_CHARS + 1]);

// The endpoint part of the signed string: last path segment of url plus its
// query parameters sorted ("https://h/api/talelight/checkUpdate?deviceId=x&
// version=1&hwId=P" -> "checkUpdate?deviceId=x&hwId=P&version=1"); Firebase
// Hosting reorders query parameters, so both sides sign the sorted form. A
// bare '?' is dropped (the server does the same). false if it doesn't fit.
bool tlSignedEndpoint(const char* url, char* out, size_t cap);

// "TL1\n<deviceId>\n<method>\n<endpoint>\n<ts>\n<hex sha256(body)>".
// Returns length (excl. NUL), or 0 if cap is too small.
size_t tlCanonical(char* out, size_t cap, const char* deviceId, const char* method,
                   const char* endpoint, uint32_t ts, const uint8_t* body, size_t bodyLen);

// Validates an X-TL-Code header ("XXXX-XX", Crockford base32) and copies it.
bool tlParseCode(const char* hdr, char out[TL_CODE_CHARS + 1]);

// Parses an X-TL-Time header (decimal Unix seconds). false on garbage.
bool tlParseServerTime(const char* hdr, int64_t& out);

// True when the device clock should be set from the server: not yet valid
// (before 2024-01-01) or more than maxSkewS off.
bool tlClockNeedsSet(int64_t deviceNow, int64_t serverNow, int64_t maxSkewS);

#define TL_CLOCK_VALID_AFTER 1704067200LL   // 2024-01-01T00:00:00Z

// FW 3.7.49 (t_fb2187b2): sign the request again after this answer? True
// when the answer set the clock (clockMoved) OR the signature was made with
// an unset clock (signTs before 2024: seconds since boot) and the clock is
// valid now. The second case is the 2026-12-02 bug: SNTP set the clock WHILE
// the first request was in flight, so the X-TL-Time in the answer no longer
// moved it and the 3.7.21 "401 with a corrected clock" retry never ran.
bool tlResignNeeded(int64_t signTs, int64_t nowAfter, bool clockMoved);

// FW 3.7.39: X-TL-Code-Left (decimal seconds the shown code stays valid on
// the server; sent from functions 3.7.39 on). false on garbage / > 2 days
// (3.7.46: codes live 24 h).
bool tlParseCodeLeft(const char* hdr, uint32_t& out);
// The code's server expiry as the device knows it: arrival + left when the
// server sent X-TL-Code-Left (haveLeft), else arrival + fallbackShowS (the
// 3.7.21 rule: codes live 30 min, show for 25 min after arrival -- wrong for
// a code the server re-sent late in its life).
uint32_t tlCodeExpiry(uint32_t arrivedAt, bool haveLeft, uint32_t leftS, uint32_t fallbackShowS);
// Show the code at 'now' only while it stays valid for the whole activation
// screen time plus a margin (marginS): no code on screen that dies mid-way.
bool tlCodeShowable(uint32_t now, uint32_t arrivedAt, uint32_t expiresAt, uint32_t marginS);
