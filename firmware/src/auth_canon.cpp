// Pure helpers for Option A device authentication -- see auth_canon.h.
#include "auth_canon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ── SHA-256 ────────────────────────────────────────────────────────────────
static const uint32_t K256[64] = {
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256Block(TlSha256& c, const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = c.h[0], b = c.h[1], cc = c.h[2], d = c.h[3], e = c.h[4], f = c.h[5], g = c.h[6], h = c.h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
    uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
    h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
  }
  c.h[0] += a; c.h[1] += b; c.h[2] += cc; c.h[3] += d; c.h[4] += e; c.h[5] += f; c.h[6] += g; c.h[7] += h;
}

void tlSha256Init(TlSha256& c) {
  static const uint32_t H0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  memcpy(c.h, H0, sizeof(H0));
  c.bits = 0;
  c.used = 0;
}

void tlSha256Update(TlSha256& c, const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  c.bits += (uint64_t)len * 8;
  while (len) {
    size_t take = 64 - c.used;
    if (take > len) take = len;
    memcpy(c.buf + c.used, p, take);
    c.used += (uint32_t)take; p += take; len -= take;
    if (c.used == 64) { sha256Block(c, c.buf); c.used = 0; }
  }
}

void tlSha256Final(TlSha256& c, uint8_t out[TL_SHA256_LEN]) {
  uint64_t bits = c.bits;
  uint8_t pad = 0x80;
  tlSha256Update(c, &pad, 1);
  uint8_t zero = 0;
  while (c.used != 56) tlSha256Update(c, &zero, 1);
  uint8_t len[8];
  for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
  tlSha256Update(c, len, 8);
  for (int i = 0; i < 8; i++) {
    out[4 * i] = (uint8_t)(c.h[i] >> 24); out[4 * i + 1] = (uint8_t)(c.h[i] >> 16);
    out[4 * i + 2] = (uint8_t)(c.h[i] >> 8); out[4 * i + 3] = (uint8_t)c.h[i];
  }
}

void tlSha256(const void* data, size_t len, uint8_t out[TL_SHA256_LEN]) {
  TlSha256 c;
  tlSha256Init(c);
  tlSha256Update(c, data, len);
  tlSha256Final(c, out);
}

// ── encodings ──────────────────────────────────────────────────────────────
size_t tlB64url(const uint8_t* in, size_t n, char* out, size_t cap) {
  static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  size_t need = (n / 3) * 4 + (n % 3 ? n % 3 + 1 : 0);
  if (cap == 0) return 0;
  if (need + 1 > cap) { out[0] = 0; return 0; }
  size_t o = 0, i = 0;
  for (; i + 3 <= n; i += 3) {
    uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
    out[o++] = A[v >> 18]; out[o++] = A[(v >> 12) & 63]; out[o++] = A[(v >> 6) & 63]; out[o++] = A[v & 63];
  }
  if (n - i == 1) {
    uint32_t v = (uint32_t)in[i] << 16;
    out[o++] = A[v >> 18]; out[o++] = A[(v >> 12) & 63];
  } else if (n - i == 2) {
    uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8;
    out[o++] = A[v >> 18]; out[o++] = A[(v >> 12) & 63]; out[o++] = A[(v >> 6) & 63];
  }
  out[o] = 0;
  return o;
}

void tlHex(const uint8_t* in, size_t n, char* out) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) { out[2 * i] = H[in[i] >> 4]; out[2 * i + 1] = H[in[i] & 15]; }
  out[2 * n] = 0;
}

void tlKid(const uint8_t pub[TL_PUB_LEN], char out[TL_KID_CHARS + 1]) {
  uint8_t h[TL_SHA256_LEN];
  tlSha256(pub, TL_PUB_LEN, h);
  char b[48];
  tlB64url(h, sizeof(h), b, sizeof(b));
  memcpy(out, b, TL_KID_CHARS);
  out[TL_KID_CHARS] = 0;
}

// ── signed string ──────────────────────────────────────────────────────────
bool tlSignedEndpoint(const char* url, char* out, size_t cap) {
  if (!url || !out || cap == 0) return false;
  const char* q = strchr(url, '?');
  const char* pathEnd = q ? q : url + strlen(url);
  const char* seg = pathEnd;
  while (seg > url && seg[-1] != '/') seg--;
  size_t segLen = (size_t)(pathEnd - seg);
  if (segLen + 1 > cap) { out[0] = 0; return false; }
  memcpy(out, seg, segLen);
  out[segLen] = 0;
  if (!q || !q[1]) return true;
  // Query parameters SORTED (plain byte-wise string sort of the raw "k=v"
  // pieces): Firebase Hosting reorders them before the function sees them,
  // so both sides sign the sorted form (device_auth.js signedEndpoint).
  enum { MAX_PARTS = 12 };
  const char* part[MAX_PARTS];
  size_t plen[MAX_PARTS];
  int n = 0;
  for (const char* p = q + 1; *p;) {
    const char* e = strchr(p, '&');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    if (l) {
      if (n == MAX_PARTS) { out[0] = 0; return false; }
      part[n] = p; plen[n] = l; n++;
    }
    p += l + (e ? 1 : 0);
  }
  for (int i = 1; i < n; i++) {   // insertion sort, n is tiny
    for (int j = i; j > 0; j--) {
      size_t m = plen[j - 1] < plen[j] ? plen[j - 1] : plen[j];
      int c = memcmp(part[j - 1], part[j], m);
      if (c < 0 || (c == 0 && plen[j - 1] <= plen[j])) break;
      const char* tp = part[j]; part[j] = part[j - 1]; part[j - 1] = tp;
      size_t tl = plen[j]; plen[j] = plen[j - 1]; plen[j - 1] = tl;
    }
  }
  size_t o = segLen;
  for (int i = 0; i < n; i++) {
    if (o + 1 + plen[i] + 1 > cap) { out[0] = 0; return false; }
    out[o++] = i == 0 ? '?' : '&';
    memcpy(out + o, part[i], plen[i]);
    o += plen[i];
  }
  out[o] = 0;
  return true;
}

size_t tlCanonical(char* out, size_t cap, const char* deviceId, const char* method,
                   const char* endpoint, uint32_t ts, const uint8_t* body, size_t bodyLen) {
  uint8_t h[TL_SHA256_LEN];
  tlSha256(body ? body : (const uint8_t*)"", body ? bodyLen : 0, h);
  char hex[2 * TL_SHA256_LEN + 1];
  tlHex(h, sizeof(h), hex);
  int n = snprintf(out, cap, "TL1\n%s\n%s\n%s\n%lu\n%s", deviceId, method, endpoint, (unsigned long)ts, hex);
  if (n < 0 || (size_t)n >= cap) { if (cap) out[0] = 0; return 0; }
  return (size_t)n;
}

// ── response headers ───────────────────────────────────────────────────────
bool tlParseCode(const char* hdr, char out[TL_CODE_CHARS + 1]) {
  static const char C[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
  if (!hdr || strlen(hdr) != TL_CODE_CHARS || hdr[4] != '-') return false;
  for (int i = 0; i < TL_CODE_CHARS; i++) {
    if (i == 4) continue;
    if (!strchr(C, hdr[i]) || hdr[i] == 0) return false;
  }
  memcpy(out, hdr, TL_CODE_CHARS);
  out[TL_CODE_CHARS] = 0;
  return true;
}

bool tlParseServerTime(const char* hdr, int64_t& out) {
  if (!hdr || !*hdr) return false;
  int64_t v = 0;
  for (const char* p = hdr; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    v = v * 10 + (*p - '0');
    if (v > 99999999999LL) return false;
  }
  if (v < TL_CLOCK_VALID_AFTER) return false;
  out = v;
  return true;
}

bool tlClockNeedsSet(int64_t deviceNow, int64_t serverNow, int64_t maxSkewS) {
  if (deviceNow < TL_CLOCK_VALID_AFTER) return true;
  int64_t d = deviceNow - serverNow;
  if (d < 0) d = -d;
  return d > maxSkewS;
}

bool tlResignNeeded(int64_t signTs, int64_t nowAfter, bool clockMoved) {
  if (clockMoved) return true;
  return signTs < TL_CLOCK_VALID_AFTER && nowAfter >= TL_CLOCK_VALID_AFTER;
}

// ── 3.7.39: how long a shown activation code stays valid ──────────────────
bool tlParseCodeLeft(const char* hdr, uint32_t& out) {
  if (!hdr || !*hdr) return false;
  uint32_t v = 0;
  for (const char* p = hdr; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    v = v * 10 + (uint32_t)(*p - '0');
    if (v > 172800u) return false;   // 3.7.46: codes live 24 h (86400 s); 2 days of headroom
  }
  out = v;
  return true;
}

uint32_t tlCodeExpiry(uint32_t arrivedAt, bool haveLeft, uint32_t leftS, uint32_t fallbackShowS) {
  return arrivedAt + (haveLeft ? leftS : fallbackShowS);
}

bool tlCodeShowable(uint32_t now, uint32_t arrivedAt, uint32_t expiresAt, uint32_t marginS) {
  if (now < arrivedAt) return false;            // clock went backwards: don't trust it
  return (uint64_t)now + marginS <= (uint64_t)expiresAt;
}
