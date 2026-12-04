// Option A device authentication on the light (FW 3.7.21) -- see device_auth.h.
#include "device_auth.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <esp_random.h>
#include <sodium.h>
#include <sys/time.h>
#include <time.h>

#include "auth_canon.h"
#include "constants.h"
#include "log_util.h"

// One golden vector made by the server's own device_auth.js (seed -> exact
// Ed25519 signature of a canonical string): proves on the real chip that
// libsodium + auth_canon sign byte-for-byte what the functions verify.
#include "../test/test_auth/vectors.h"

static const char* NVS_NS = "tlauth";
static const char* NVS_SEED = "seed";

static bool s_ready = false;
static uint8_t s_pk[crypto_sign_ed25519_PUBLICKEYBYTES];
static uint8_t s_sk[crypto_sign_ed25519_SECRETKEYBYTES];
static char s_kid[TL_KID_CHARS + 1] = "";
static char s_pubB64[TL_PUB_B64 + 1] = "";
static DeviceAuthDiag s_diag = {};
static const char* s_deviceId = "";

void deviceAuthSetDeviceId(const char* id) { s_deviceId = id ? id : ""; }

// Survive deep sleep (reloaded on reset/power-up: 3.7.45 restores them from
// NVS "tlact" in deviceAuthRestore()).
RTC_DATA_ATTR static uint8_t rtcState = DA_UNKNOWN;
RTC_DATA_ATTR static char rtcCode[TL_CODE_CHARS + 1] = "";
RTC_DATA_ATTR static uint32_t rtcCodeAt = 0;   // time() when it arrived
RTC_DATA_ATTR static uint32_t rtcCodeExp = 0;  // 3.7.39: time() when the server lets it expire

// 3.7.45: the persisted activation record (activation_state.h).
static const char* NVS_ACT_NS = "tlact";
static ActPersist s_act;
static bool s_actLoaded = false;

static void actLoad() {
  if (s_actLoaded) return;
  s_actLoaded = true;
  s_act = ActPersist();
  Preferences p;
  if (!p.begin(NVS_ACT_NS, true)) return;   // namespace absent = nothing stored yet
  s_act.state = (int8_t)p.getChar("st", ACTS_UNKNOWN);
  if (s_act.state != ACTS_NEEDS && s_act.state != ACTS_ACTIVATED) s_act.state = ACTS_UNKNOWN;
  String c = p.getString("code", "");
  if (c.length() < ACT_CODE_BUF) memcpy(s_act.code, c.c_str(), c.length() + 1);
  s_act.codeAt = p.getUInt("at", 0);
  s_act.codeExp = p.getUInt("exp", 0);
  p.end();
}

static void actSave() {
  Preferences p;
  if (!p.begin(NVS_ACT_NS, false)) { LOGLN("[auth] tlact: NVS open failed"); return; }
  bool ok = p.putChar("st", s_act.state) == 1;
  ok = p.putString("code", s_act.code) == strlen(s_act.code) && ok;
  ok = p.putUInt("at", s_act.codeAt) == 4 && ok;
  ok = p.putUInt("exp", s_act.codeExp) == 4 && ok;
  p.end();
  LOGF("[auth] tlact stored: %s%s%s%s\n", s_act.state == ACTS_NEEDS ? "needs activation" : "activated",
       s_act.code[0] ? " code " : "", s_act.code, ok ? "" : " (write FAILED)");
}

// 3.7.42: + Content-Type (the "device deleted" 410 must be JSON, deleted_reset.h)
const char* DEVICE_AUTH_RESPONSE_HEADERS[] = {"X-TL-Time", "X-TL-Auth", "X-TL-Code", "X-TL-Code-Left", "Content-Type"};
const size_t DEVICE_AUTH_RESPONSE_HEADER_COUNT = 5;   // 3.7.39: + X-TL-Code-Left

static bool selfTest() {
  // 1) the device key signs and verifies
  static const char msg[] = "TL1 self-test";
  uint8_t sig[crypto_sign_ed25519_BYTES];
  if (crypto_sign_ed25519_detached(sig, nullptr, (const uint8_t*)msg, sizeof(msg) - 1, s_sk) != 0 ||
      crypto_sign_ed25519_verify_detached(sig, (const uint8_t*)msg, sizeof(msg) - 1, s_pk) != 0) {
    s_diag.selfTest = 2;
    return false;
  }
  // 2) server golden vector: same seed + canonical string -> same signature
  uint8_t vpk[32], vsk[64];
  crypto_sign_ed25519_seed_keypair(vpk, vsk, SEED);
  const CanonVec& v = CANON_VECS[1];   // the POST one (non-empty body hash)
  char ep[96], canon[400], b64[TL_SIG_B64 + 1];
  bool ok = memcmp(vpk, PUB, 32) == 0 && tlSignedEndpoint(v.url, ep, sizeof(ep));
  size_t n = ok ? tlCanonical(canon, sizeof(canon), DEV_ID, v.method, ep, v.ts, (const uint8_t*)v.body, strlen(v.body)) : 0;
  ok = ok && n > 0 && strcmp(canon, v.canonical) == 0;
  if (ok) {
    crypto_sign_ed25519_detached(sig, nullptr, (const uint8_t*)canon, n, vsk);
    tlB64url(sig, sizeof(sig), b64, sizeof(b64));
    ok = strcmp(b64, v.sigB64) == 0;
  }
  sodium_memzero(vsk, sizeof(vsk));
  s_diag.selfTest = ok ? 1 : 3;
  return ok;
}

bool deviceAuthEnsureKey() {
  if (s_ready) return true;
  // No sodium_init(): it only picks implementations for the generic-hash,
  // pwhash (argon2), stream and onetimeauth families -- ~90 KB of flash this
  // firmware never uses. The Ed25519 calls below are plain ref10 + SHA-512
  // and need none of that; the self-test (incl. the server's golden vector)
  // proves the signatures on the chip before the key is used.
  uint8_t seed[32];
  bool have = false;
  {
    Preferences p;
    if (p.begin(NVS_NS, true)) {
      have = p.getBytesLength(NVS_SEED) == sizeof(seed) && p.getBytes(NVS_SEED, seed, sizeof(seed)) == sizeof(seed);
      p.end();
    }
  }
  bool fresh = false;
  if (!have) {
    // Wi-Fi is up when the sync calls this, so esp_fill_random() is fed by
    // the RF noise source (true random).
    esp_fill_random(seed, sizeof(seed));
    fresh = true;
  }
  crypto_sign_ed25519_seed_keypair(s_pk, s_sk, seed);
  bool ok = selfTest();
  if (ok && fresh) {
    Preferences p;
    ok = p.begin(NVS_NS, false) && p.putBytes(NVS_SEED, seed, sizeof(seed)) == sizeof(seed);
    p.end();
    if (!ok) LOGLN("[auth] could not store the key seed in NVS");
  }
  sodium_memzero(seed, sizeof(seed));
  if (!ok) {
    LOGF("[auth] key NOT ready (selftest=%u)\n", s_diag.selfTest);
    sodium_memzero(s_sk, sizeof(s_sk));
    return false;
  }
  tlKid(s_pk, s_kid);
  tlB64url(s_pk, sizeof(s_pk), s_pubB64, sizeof(s_pubB64));
  s_ready = true;
  s_diag.keyReady = true;
  s_diag.keyNew = fresh;
  LOGF("[auth] device key %s, kid %s\n", fresh ? "GENERATED" : "loaded", s_kid);
  return true;
}

bool deviceAuthHasKey() { return s_ready; }

bool deviceAuthKeyStored() {
  if (s_ready) return true;
  Preferences p;
  if (!p.begin(NVS_NS, true)) return false;   // namespace absent = never made
  bool have = p.getBytesLength(NVS_SEED) == 32;
  p.end();
  return have;
}
const char* deviceAuthKid() { return s_kid; }

bool deviceAuthIsApiUrl(const char* url) {
  static const size_t n = strlen(API_BASE);
  return url && strncmp(url, API_BASE, n) == 0 && (url[n] == '/' || url[n] == '?' || url[n] == 0);
}

static uint32_t s_lastSignTs = 0;
uint32_t deviceAuthLastSignTs() { return s_lastSignTs; }

bool deviceAuthSign(HTTPClient& http, const char* method, const char* url, const uint8_t* body, size_t bodyLen) {
  http.addHeader("X-TL-Fw", FW_VERSION);
  if (!s_ready || !deviceAuthIsApiUrl(url)) return false;
  uint32_t t0 = millis();
  char ep[192];
  if (!tlSignedEndpoint(url, ep, sizeof(ep))) { LOGLN("[auth] endpoint too long -- unsigned"); return false; }
  uint32_t ts = (uint32_t)time(nullptr);
  static char canon[512];   // static: keeps the TLS-heavy call path's stack small
  size_t n = tlCanonical(canon, sizeof(canon), s_deviceId, method, ep, ts, body, bodyLen);
  if (!n) { LOGLN("[auth] canonical string too long -- unsigned"); return false; }
  uint8_t sig[crypto_sign_ed25519_BYTES];
  crypto_sign_ed25519_detached(sig, nullptr, (const uint8_t*)canon, n, s_sk);
  char sigB64[TL_SIG_B64 + 1];
  tlB64url(sig, sizeof(sig), sigB64, sizeof(sigB64));
  char tsBuf[12];
  snprintf(tsBuf, sizeof(tsBuf), "%lu", (unsigned long)ts);
  http.addHeader("X-TL-Kid", s_kid);
  http.addHeader("X-TL-Pub", s_pubB64);
  http.addHeader("X-TL-Ts", tsBuf);
  http.addHeader("X-TL-Sig", sigB64);
  uint32_t dt = millis() - t0;
  s_diag.signMs = (uint16_t)(dt > 65535 ? 65535 : dt);
  if (s_diag.signMs > s_diag.signMaxMs) s_diag.signMaxMs = s_diag.signMs;
  s_lastSignTs = ts;
  if (ts < (uint32_t)TL_CLOCK_VALID_AFTER) LOGF("[auth] signed with an UNSET clock (ts %lu) -- re-signing once the clock is set\n", (unsigned long)ts);
  return true;
}

bool deviceAuthOnResponse(HTTPClient& http) {
  DevAuthAnswer a;
  deviceAuthCollect(http, a);
  return deviceAuthApply(a);
}

static void copyHdr(HTTPClient& http, const char* name, char* out, size_t n) {
  String v = http.header(name);
  if (v.length() >= n) { out[0] = 0; return; }   // longer than any valid value: ignored
  memcpy(out, v.c_str(), v.length() + 1);
}

void deviceAuthCollect(HTTPClient& http, DevAuthAnswer& a) {
  copyHdr(http, "X-TL-Time", a.time, sizeof(a.time));
  copyHdr(http, "X-TL-Auth", a.auth, sizeof(a.auth));
  copyHdr(http, "X-TL-Code", a.code, sizeof(a.code));
  copyHdr(http, "X-TL-Code-Left", a.left, sizeof(a.left));
}

bool deviceAuthApply(const DevAuthAnswer& ans) {
  bool moved = false;
  int64_t server = 0;
  if (tlParseServerTime(ans.time, server)) {
    int64_t now = (int64_t)time(nullptr);
    if (tlClockNeedsSet(now, server, DEVICE_AUTH_MAX_SKEW_S)) {
      struct timeval tv = {(time_t)server, 0};
      settimeofday(&tv, nullptr);
      s_diag.lastSkewS = (int32_t)(now - server);
      if (s_diag.clockSets < 255) s_diag.clockSets++;
      LOGF("[auth] clock set from server (was %+ld s off)\n", (long)s_diag.lastSkewS);
      moved = true;
    }
  }
  const char* a = ans.auth;
  if (a[0]) {
    if (strcmp(a, "ok") == 0) {
      rtcState = DA_OK;
      rtcCode[0] = 0;
      // 3.7.45: activated -- the stored "needs activation" goes.
      actLoad();
      if (actPersistAfterVerdict(s_act, DA_OK, nullptr, 0, 0)) actSave();
    } else if (strcmp(a, "activate") == 0) {
      rtcState = DA_ACTIVATE;
      char c[TL_CODE_CHARS + 1];
      const bool haveCode = tlParseCode(ans.code, c);
      if (haveCode) {
        if (strcmp(c, rtcCode) != 0) LOGF("[auth] activation code %s\n", c);
        memcpy(rtcCode, c, sizeof(c));
        rtcCodeAt = (uint32_t)time(nullptr);
        // 3.7.39: the server re-sends the SAME code until it expires (3.7.46:
        // 24 h after it was made); X-TL-Code-Left says how long that is from now.
        uint32_t left = 0;
        const bool haveLeft = tlParseCodeLeft(ans.left, left);
        rtcCodeExp = tlCodeExpiry(rtcCodeAt, haveLeft, left, DEVICE_AUTH_CODE_SHOW_S);
      }
      // 3.7.45: keep "needs activation" + the code across resets (written only
      // when the code or its expiry changes -- not on every 5 s poll, 3.7.46).
      actLoad();
      if (actPersistAfterVerdict(s_act, DA_ACTIVATE, haveCode ? c : nullptr, rtcCodeAt, rtcCodeExp)) actSave();
    } else if (strcmp(a, "unsigned") == 0) {
      rtcState = DA_UNSIGNED;
    } else if (strcmp(a, "invalid") == 0) {
      rtcState = DA_INVALID;
    } else if (strcmp(a, "deleted") == 0) {   // 3.7.42: this key belongs to a deleted device
      rtcState = DA_DELETED;
    }
  }
  return moved;
}

DevAuthState deviceAuthState() { return (DevAuthState)rtcState; }

const char* deviceAuthCode() {
  if (rtcState != DA_ACTIVATE || !rtcCode[0]) return "";
  uint32_t now = (uint32_t)time(nullptr);
  // 3.7.39: only while it stays valid for the whole activation screen time
  // (ACTIVATION_SCREEN_MIN_MS) + DEVICE_AUTH_CODE_MARGIN_S.
  if (!tlCodeShowable(now, rtcCodeAt, rtcCodeExp, DEVICE_AUTH_CODE_MARGIN_S)) return "";
  return rtcCode;
}

bool deviceAuthNeedsActivation() { return rtcState == DA_ACTIVATE; }

void deviceAuthRestore() {
  actLoad();
  const bool keyStored = deviceAuthKeyStored();
  const DevAuthState was = (DevAuthState)rtcState;
  const DevAuthState now = actRestoreState(was, s_act, keyStored);
  if (actRestoreCode(now, rtcCode, s_act) && strlen(s_act.code) == TL_CODE_CHARS) {
    memcpy(rtcCode, s_act.code, TL_CODE_CHARS + 1);
    rtcCodeAt = s_act.codeAt;
    rtcCodeExp = s_act.codeExp;
  }
  rtcState = now;
  if (was != now)
    LOGF("[auth] state restored after reset: %u (stored %d, key %s, code %s)\n", (unsigned)now, (int)s_act.state,
         keyStored ? "yes" : "none", rtcCode[0] ? rtcCode : "-");
}

const ActPersist& deviceAuthPersisted() {
  actLoad();
  return s_act;
}

void deviceAuthMarkWiped() {
  s_act = actPersistAfterWipe();
  s_actLoaded = true;
  actSave();
  rtcState = DA_ACTIVATE;   // (the restart reloads RTC anyway; deviceAuthRestore() brings it back)
  rtcCode[0] = 0;
}

const DeviceAuthDiag& deviceAuthDiag() { return s_diag; }
void deviceAuthDiagResetSync() { s_diag.clockSets = 0; s_diag.signMaxMs = 0; s_diag.keyNew = false; }
