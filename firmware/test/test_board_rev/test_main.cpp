// Host-side unit tests for src/board_rev.cpp + the deviceState boardRev path
// (FW 3.7.63): pio test -e native -f test_board_rev
#include <unity.h>
#include <stdio.h>
#include <string>
#include "board_rev.h"
#include "amp_gain.h"
#include "constants.h"
#include "catalog_json.h"
#include "device_config.h"

void setUp() {}
void tearDown() {}

struct NoTracks { int n = 0; };
static void noTrack(const SrvTrack &, void *ctx) { ((NoTracks *)ctx)->n++; }
static DsConfig parseDs(const std::string &body) {
  MemSource src(body.data(), body.size());
  DsConfig cfg = {}; DsStats st; NoTracks nt;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, noTrack, &nt, &st));
  TEST_ASSERT_TRUE(cfg.present);
  return cfg;
}
static std::string readFile(const char *path) {
  FILE *f = fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string s;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}
static std::string withRev(std::string body, const char *from, const char *to) {
  const std::string a = std::string("\"boardRev\":\"") + from + "\"";
  const size_t at = body.find(a);
  TEST_ASSERT_TRUE(at != std::string::npos);
  body.replace(at, a.size(), to ? std::string("\"boardRev\":") + to : std::string("\"boardRevX\":0"));
  return body;
}

static void test_names_and_parse() {
  BoardRev r;
  TEST_ASSERT_TRUE(boardRevParse("le43", &r)); TEST_ASSERT_EQUAL(BREV_LE43, r);
  TEST_ASSERT_TRUE(boardRevParse("v44", &r));  TEST_ASSERT_EQUAL(BREV_V44, r);
  TEST_ASSERT_TRUE(boardRevParse("v45", &r));  TEST_ASSERT_EQUAL(BREV_V45, r);
  for (const char *bad : {"", "V45", "v4.5", "45", "le44"}) TEST_ASSERT_FALSE_MESSAGE(boardRevParse(bad, &r), bad);
  TEST_ASSERT_FALSE(boardRevParse(nullptr, &r));
  TEST_ASSERT_EQUAL_STRING("le43", boardRevName(BREV_LE43));
  TEST_ASSERT_EQUAL_STRING("v45", boardRevName(BREV_V45));
  TEST_ASSERT_EQUAL_STRING("up to v4.3", boardRevLabel(BREV_LE43));
  TEST_ASSERT_EQUAL_STRING("v4.4", boardRevLabel(BREV_V44));
  TEST_ASSERT_EQUAL(BREV_LE43, kBoardRevDefault);
  TEST_ASSERT_TRUE(boardRevFromNvs(2, &r)); TEST_ASSERT_EQUAL(BREV_V45, r);
  TEST_ASSERT_FALSE(boardRevFromNvs(3, &r));
  TEST_ASSERT_FALSE(boardRevFromNvs(0xFF, &r));
}

static void test_mapping() {
  TEST_ASSERT_FALSE(boardRevAmp13(BREV_LE43)); TEST_ASSERT_FALSE(boardRevChargeSense(BREV_LE43));
  TEST_ASSERT_TRUE(boardRevAmp13(BREV_V44));   TEST_ASSERT_FALSE(boardRevChargeSense(BREV_V44));
  TEST_ASSERT_TRUE(boardRevAmp13(BREV_V45));   TEST_ASSERT_TRUE(boardRevChargeSense(BREV_V45));
  TEST_ASSERT_FALSE(boardRevForcesDigitalTouch(BREV_LE43));
  TEST_ASSERT_FALSE(boardRevForcesDigitalTouch(BREV_V44));
  TEST_ASSERT_TRUE(boardRevForcesDigitalTouch(BREV_V45));
  TEST_ASSERT_EQUAL(20, ampGainDb(boardRevAmp13(BREV_LE43)));
  TEST_ASSERT_EQUAL(13, ampGainDb(boardRevAmp13(BREV_V45)));
  // legacy (3.7.55 / 3.7.62 settings, no boardRev stored yet)
  TEST_ASSERT_EQUAL(BREV_LE43, boardRevFromLegacy(false, false));
  TEST_ASSERT_EQUAL(BREV_V44, boardRevFromLegacy(true, false));
  TEST_ASSERT_EQUAL(BREV_V45, boardRevFromLegacy(true, true));
  TEST_ASSERT_EQUAL(BREV_V45, boardRevFromLegacy(false, true));
}

// The +7.3 dB boost: the gain ceiling on a 13 dB board (v44/v45) is the 20 dB
// ceiling x 65/28, never above digital full scale, so loudness normalisation
// (server side, -20 LUFS, the same file for every board) is not applied twice.
static void test_boost_and_clip_guard() {
  const float base = AUDIO_MAX_GAIN;
  const float c20 = ampGainCeiling(base, boardRevAmp13(BREV_LE43));
  const float c13 = ampGainCeiling(base, boardRevAmp13(BREV_V45));
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, base, c20);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 7.32f, ampGainPeakDbfs(c13) - ampGainPeakDbfs(c20));
  TEST_ASSERT_TRUE(ampGainPeakDbfs(c13) <= 0.0f);
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.0f, ampGainCeiling(0.9f, true));   // clamped at full scale
}

static void test_ds_board_rev_parsed_and_applied() {
  // v45 fixture (shared with firebase/functions/test/board_rev.test.js)
  const std::string body = readFile("test/test_charge_state/fixture_deviceState_charge.json");
  DsConfig c = parseDs(body);
  TEST_ASSERT_TRUE(c.hasBoardRev);
  TEST_ASSERT_EQUAL(BREV_V45, c.boardRev);
  // all 13 keys still fit the 32/64-bit pools
  TEST_ASSERT_TRUE(c.hasChargeSense && c.hasAmpGain && c.hasScreenRotation && c.hasTouchInput && c.hasDebounce);
  TEST_ASSERT_TRUE(c.hasBrightness && c.hasVolume && c.hasOledTimeout && c.hasSleepTimeout && c.hasPressDropPct == false);

  // boardRev wins over the keys sent next to it: v44 with contradicting keys
  DsConfig v44 = parseDs(withRev(body, "v45", "\"v44\""));
  TEST_ASSERT_TRUE(v44.chargeSense);           // what the (edited) body said
  TEST_ASSERT_TRUE(dsConfigApplyBoardRev(v44));
  TEST_ASSERT_TRUE(v44.hasAmpGain && v44.ampGain13);
  TEST_ASSERT_TRUE(v44.hasChargeSense && !v44.chargeSense);

  // le43 on a capacitive light: 20 dB, no charge sense, the pad is kept
  std::string cap = readFile("test/test_digital_input/fixture_deviceState_capacitive.json");
  DsConfig le = parseDs(cap);
  TEST_ASSERT_TRUE(le.hasBoardRev);
  TEST_ASSERT_EQUAL(BREV_LE43, le.boardRev);
  TEST_ASSERT_TRUE(dsConfigApplyBoardRev(le));
  TEST_ASSERT_FALSE(le.ampGain13);
  TEST_ASSERT_FALSE(le.chargeSense);
  TEST_ASSERT_TRUE(le.hasTouchInput && !le.touchInputDigital);

  // v45 forces the digital input even if the body said capacitive
  DsConfig f = parseDs(withRev(cap, "le43", "\"v45\""));
  TEST_ASSERT_TRUE(dsConfigApplyBoardRev(f));
  TEST_ASSERT_TRUE(f.hasTouchInput && f.touchInputDigital);
  TEST_ASSERT_TRUE(f.ampGain13 && f.chargeSense);

  // junk / a server before 3.7.63: no boardRev -> the per-key values untouched
  for (const char *junk : {"\"V45\"", "45", "null", "true"}) {
    DsConfig j = parseDs(withRev(body, "v45", junk));
    TEST_ASSERT_FALSE_MESSAGE(j.hasBoardRev, junk);
    TEST_ASSERT_FALSE(dsConfigApplyBoardRev(j));
    TEST_ASSERT_TRUE(j.ampGain13 && j.chargeSense);
  }
  DsConfig old = parseDs(withRev(body, "v45", nullptr));
  TEST_ASSERT_FALSE(old.hasBoardRev);
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_names_and_parse);
  RUN_TEST(test_mapping);
  RUN_TEST(test_boost_and_clip_guard);
  RUN_TEST(test_ds_board_rev_parsed_and_applied);
  return UNITY_END();
}
