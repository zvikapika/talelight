// Host-side tests for src/auth_canon.cpp (Option A device auth, FW 3.7.21):
// pio test -e native -f test_auth
// vectors.h is generated from the SERVER's device_auth.js
// (firmware/scripts/gen_auth_vectors.js), so these prove the firmware builds
// byte-for-byte the strings the functions verify. The Ed25519 signatures in
// vectors.h are checked on the device itself (device_auth.cpp self-test),
// since libsodium is only linked into the ESP32 build.
#include <unity.h>
#include <string.h>
#include "auth_canon.h"
#include "ca_bundle.h"
#include "vectors.h"

void setUp() {}
void tearDown() {}

static void hexOf(const uint8_t* d, size_t n, char* out) { tlHex(d, n, out); }

static void test_sha256_vectors() {
  for (const ShaVec& v : SHA_VECS) {
    uint8_t h[32]; char hx[65];
    tlSha256(v.in, strlen(v.in), h);
    hexOf(h, 32, hx);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v.hex, hx, v.name);
  }
}

static void test_sha256_incremental_matches_oneshot() {
  // feed "a"*1000 in odd-sized chunks across block boundaries
  char a[1000]; memset(a, 'a', sizeof(a));
  TlSha256 c; tlSha256Init(c);
  size_t sizes[] = {1, 63, 64, 65, 7, 300, 500};
  size_t off = 0;
  for (size_t s : sizes) { tlSha256Update(c, a + off, s); off += s; }
  TEST_ASSERT_EQUAL(1000, off);
  uint8_t h[32]; char hx[65];
  tlSha256Final(c, h); hexOf(h, 32, hx);
  TEST_ASSERT_EQUAL_STRING(SHA_VECS[2].hex, hx);
}

static void test_b64url_vectors() {
  for (const B64Vec& v : B64_VECS) {
    char out[32];
    size_t n = tlB64url((const uint8_t*)v.in, v.len, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING(v.out, out);
    TEST_ASSERT_EQUAL(strlen(v.out), n);
  }
  char small[4];
  TEST_ASSERT_EQUAL(0, tlB64url((const uint8_t*)"foo", 3, small, sizeof(small)));   // needs 5
  char pub[TL_PUB_B64 + 1];
  TEST_ASSERT_EQUAL(TL_PUB_B64, tlB64url(PUB, 32, pub, sizeof(pub)));
  TEST_ASSERT_EQUAL_STRING(PUB_B64, pub);
}

static void test_kid() {
  char kid[TL_KID_CHARS + 1];
  tlKid(PUB, kid);
  TEST_ASSERT_EQUAL_STRING(KID, kid);
}

static void test_signed_endpoint_vectors() {
  for (const EpVec& v : EP_VECS) {
    char out[160];
    TEST_ASSERT_TRUE_MESSAGE(tlSignedEndpoint(v.url, out, sizeof(out)), v.url);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(v.endpoint, out, v.url);
  }
  char tiny[8];
  TEST_ASSERT_FALSE(tlSignedEndpoint(EP_VECS[0].url, tiny, sizeof(tiny)));
}

static void test_canonical_vectors() {
  for (const CanonVec& v : CANON_VECS) {
    char ep[160], out[400];
    TEST_ASSERT_TRUE(tlSignedEndpoint(v.url, ep, sizeof(ep)));
    size_t n = tlCanonical(out, sizeof(out), DEV_ID, v.method, ep, v.ts,
                           (const uint8_t*)v.body, strlen(v.body));
    TEST_ASSERT_EQUAL_STRING(v.canonical, out);
    TEST_ASSERT_EQUAL(strlen(v.canonical), n);
  }
  char small[20];
  TEST_ASSERT_EQUAL(0, tlCanonical(small, sizeof(small), DEV_ID, "GET", "x", 1, nullptr, 0));
}

static void test_parse_code() {
  char c[TL_CODE_CHARS + 1];
  TEST_ASSERT_TRUE(tlParseCode("VM6A-QE", c));
  TEST_ASSERT_EQUAL_STRING("VM6A-QE", c);
  TEST_ASSERT_FALSE(tlParseCode("VM6AQE", c));
  TEST_ASSERT_FALSE(tlParseCode("VM6A-QEX", c));
  TEST_ASSERT_FALSE(tlParseCode("vm6a-qe", c));
  TEST_ASSERT_FALSE(tlParseCode("VM6I-QE", c));   // I is not Crockford
  TEST_ASSERT_FALSE(tlParseCode("VM6A_QE", c));
  TEST_ASSERT_FALSE(tlParseCode(nullptr, c));
}

static void test_server_time_and_clock() {
  int64_t t = 0;
  TEST_ASSERT_TRUE(tlParseServerTime("1793304454", t));
  TEST_ASSERT_EQUAL_INT64(1793304454LL, t);
  TEST_ASSERT_FALSE(tlParseServerTime("", t));
  TEST_ASSERT_FALSE(tlParseServerTime("12a", t));
  TEST_ASSERT_FALSE(tlParseServerTime("1000", t));          // before 2024: not a real server time
  TEST_ASSERT_FALSE(tlParseServerTime("999999999999", t));  // absurd
  TEST_ASSERT_TRUE(tlClockNeedsSet(5, 1793304454LL, 30));   // RTC at epoch
  TEST_ASSERT_TRUE(tlClockNeedsSet(1793304454LL - 31, 1793304454LL, 30));
  TEST_ASSERT_TRUE(tlClockNeedsSet(1793304454LL + 31, 1793304454LL, 30));
  TEST_ASSERT_FALSE(tlClockNeedsSet(1793304454LL + 30, 1793304454LL, 30));
}

// The CA bundle header is well-formed: count matches, entries sorted by
// subject DER (esp_crt_bundle binary-searches), and the roots the Google
// chains need today are in it (by their DER CN bytes).
static bool bundleHas(const char* cn) {
  size_t n = strlen(cn);
  for (size_t i = 0; i + n <= CA_BUNDLE_LEN; i++) if (!memcmp(CA_BUNDLE + i, cn, n)) return true;
  return false;
}
static void test_ca_bundle_format() {
  TEST_ASSERT_TRUE(CA_BUNDLE_LEN > 2);
  uint16_t count = (uint16_t)(CA_BUNDLE[0] << 8 | CA_BUNDLE[1]);
  TEST_ASSERT_EQUAL(CA_BUNDLE_COUNT, count);
  size_t off = 2;
  const uint8_t* prevName = nullptr; size_t prevLen = 0;
  for (uint16_t i = 0; i < count; i++) {
    TEST_ASSERT_TRUE(off + 4 <= CA_BUNDLE_LEN);
    size_t nl = (size_t)(CA_BUNDLE[off] << 8 | CA_BUNDLE[off + 1]);
    size_t kl = (size_t)(CA_BUNDLE[off + 2] << 8 | CA_BUNDLE[off + 3]);
    const uint8_t* name = CA_BUNDLE + off + 4;
    TEST_ASSERT_EQUAL_HEX8(0x30, name[0]);            // DER SEQUENCE
    TEST_ASSERT_EQUAL_HEX8(0x30, name[nl]);           // SubjectPublicKeyInfo SEQUENCE
    if (prevName) {
      size_t m = prevLen < nl ? prevLen : nl;
      int c = memcmp(prevName, name, m);
      TEST_ASSERT_TRUE(c < 0 || (c == 0 && prevLen <= nl));
    }
    prevName = name; prevLen = nl;
    off += 4 + nl + kl;
  }
  TEST_ASSERT_EQUAL(CA_BUNDLE_LEN, off);
  TEST_ASSERT_TRUE(bundleHas("GTS Root R1"));
  TEST_ASSERT_TRUE(bundleHas("GTS Root R4"));
  TEST_ASSERT_TRUE(bundleHas("GlobalSign Root CA"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_sha256_vectors);
  RUN_TEST(test_sha256_incremental_matches_oneshot);
  RUN_TEST(test_b64url_vectors);
  RUN_TEST(test_kid);
  RUN_TEST(test_signed_endpoint_vectors);
  RUN_TEST(test_canonical_vectors);
  RUN_TEST(test_parse_code);
  RUN_TEST(test_server_time_and_clock);
  RUN_TEST(test_ca_bundle_format);
  return UNITY_END();
}
