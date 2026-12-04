// FW 3.7.55: per-device amplifier gain 20 / 13 dB (AudioApp 4.4 boards).
// pio test -e native -f test_amp_gain
//
// Through the REAL firmware logic, on the host:
//  - gain math: the 13 dB ceiling is AUDIO_MAX_GAIN x 65/28 (= x2.321, +7.32 dB),
//    the 20 dB ceiling is AUDIO_MAX_GAIN unchanged (existing devices);
//  - clipping guard: the PCM scale stays <= digital full scale (Q12 4096) at
//    100 % volume, a full-scale decoded sample never overflows int16, and the
//    ceiling is clamped for any (future) base that would exceed full scale;
//  - every 1 % volume step plays 7.3 dB louder on a 13 dB board (so the speaker
//    level matches a 20 dB board), and the steps stay monotonic;
//  - config round trip: server deviceState (fixture shared with the functions
//    test firebase/functions/test/amp_gain.test.js) -> dsParseStream ->
//    /config/device.json (deviceConfigFormatAmp) -> boot parse -> NVS byte;
//  - older files / servers / junk values keep the current setting.
#include <unity.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "constants.h"
#include "amp_gain.h"
#include "device_config.h"
#include "catalog_json.h"

void setUp() {}
void tearDown() {}

struct NoTracks { int n = 0; };
static void noTrack(const SrvTrack &, void *ctx) { ((NoTracks *)ctx)->n++; }

static DsConfig parseDs(const std::string &body) {
  MemSource src(body.data(), body.size());
  DsConfig cfg; DsStats st; NoTracks nt;
  TEST_ASSERT_EQUAL(DS_OK, dsParseStream(src, cfg, noTrack, &nt, &st));
  TEST_ASSERT_TRUE(cfg.present);
  return cfg;
}

static std::string readFile(const std::string &path) {
  FILE *f = fopen(path.c_str(), "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path.c_str());
  std::string s;
  char buf[512];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
  return s;
}

// common_audio_util v2.2.5's per-sample scaling (stereo path, no fade): the
// exact expression in _audioTaskFn, kept here to prove the guard end to end.
static int32_t libScale(int16_t pcm, uint16_t volQ12) { return ((int32_t)pcm * volQ12) >> 12; }

// ── gain math ──────────────────────────────────────────────────────────────
static void test_ceiling_math() {
  // 20 dB (default): exactly the 3.7.17..3.7.54 ceiling -> existing devices unchanged
  TEST_ASSERT_EQUAL_FLOAT(AUDIO_MAX_GAIN, ampGainCeiling(AUDIO_MAX_GAIN, false));
  TEST_ASSERT_EQUAL_UINT16(437, ampGainVolQ12(100, ampGainCeiling(AUDIO_MAX_GAIN, false)));   // 3.7.17 Q12 value
  // 13 dB: x 65/28
  const float c13 = ampGainCeiling(AUDIO_MAX_GAIN, true);
  TEST_ASSERT_FLOAT_WITHIN(0.0005f, 2.321f, kAmpGain13Comp);
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.24746f, c13);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 7.32f, 20.0f * log10f(c13 / AUDIO_MAX_GAIN));
  // the board numbers behind 65/28: PAM8403 2 x 142K / (18K + Rext)
  const float g43 = 2.0f * 142.0f / (18.0f + 10.0f), g44 = 2.0f * 142.0f / (18.0f + 47.0f);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 20.1f, 20.0f * log10f(g43));
  TEST_ASSERT_FLOAT_WITHIN(0.05f, 12.8f, 20.0f * log10f(g44));
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, g43 / g44, kAmpGain13Comp);
  // same speaker drive at every volume: ceiling x amp gain is equal for both boards
  TEST_ASSERT_FLOAT_WITHIN(0.0001f, AUDIO_MAX_GAIN * g43, c13 * g44);
}

// ── clipping guard ─────────────────────────────────────────────────────────
static void test_clip_guard_at_max_volume() {
  for (bool a13 : {false, true}) {
    const float c = ampGainCeiling(AUDIO_MAX_GAIN, a13);
    TEST_ASSERT_TRUE(c <= kDigitalFullScale);
    const uint16_t q = ampGainVolQ12(100, c);
    TEST_ASSERT_TRUE(q < 4096);   // a real attenuation, below unity
    // full-scale decoded samples (both rails) stay inside int16 with margin
    for (int16_t s : {(int16_t)32767, (int16_t)-32768}) {
      const int32_t out = libScale(s, q);
      TEST_ASSERT_TRUE(out <= 32767 && out >= -32768);
    }
    // headroom left at 100 %: 20 dB 19.4 dB, 13 dB 12.1 dB
    const float pk = ampGainPeakDbfs(c);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, a13 ? -12.13f : -19.44f, pk);
    printf("amp %u dB: ceiling %.4f, Q12 %u at 100 %%, full-scale sample -> %ld (%.2f dBFS peak, %.1f dB headroom)\n",
           (unsigned)ampGainDb(a13), (double)c, (unsigned)q, (long)libScale(32767, q), (double)pk, (double)-pk);
  }
  // the 13 dB ceiling's Q12 factor
  TEST_ASSERT_EQUAL_UINT16(1014, ampGainVolQ12(100, ampGainCeiling(AUDIO_MAX_GAIN, true)));
}

static void test_clip_guard_clamps_any_base() {
  // a base that would exceed full scale after x2.321 is clamped to 1.0 (unity)
  TEST_ASSERT_EQUAL_FLOAT(1.0f, ampGainCeiling(0.5f, true));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, ampGainCeiling(1.0f, true));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, ampGainCeiling(3.0f, false));
  TEST_ASSERT_EQUAL_UINT16(4096, ampGainVolQ12(100, ampGainCeiling(0.9f, true)));
  TEST_ASSERT_EQUAL_INT32(32767, libScale(32767, 4096));   // unity never exceeds the input
  // largest base that still gets the full +7.32 dB: 28/65 = 0.4308
  TEST_ASSERT_FLOAT_WITHIN(0.0002f, 0.4308f, 1.0f / kAmpGain13Comp);
  // nonsense -> silent, never NaN / negative
  TEST_ASSERT_EQUAL_FLOAT(0.0f, ampGainCeiling(-0.1f, true));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, ampGainCeiling(NAN, true));
  TEST_ASSERT_EQUAL_UINT16(0, ampGainVolQ12(100, 0.0f));
  TEST_ASSERT_EQUAL_UINT16(437, ampGainVolQ12(250, AUDIO_MAX_GAIN));   // pct clamped to 100
}

static void test_every_volume_step_plus_7_3_db() {
  uint16_t prev13 = 0, prev20 = 0;
  for (int pct = 0; pct <= 100; pct++) {
    const uint16_t q20 = ampGainVolQ12((uint8_t)pct, ampGainCeiling(AUDIO_MAX_GAIN, false));
    const uint16_t q13 = ampGainVolQ12((uint8_t)pct, ampGainCeiling(AUDIO_MAX_GAIN, true));
    TEST_ASSERT_TRUE(q13 >= prev13 && q20 >= prev20);   // monotonic
    if (pct > 0) TEST_ASSERT_TRUE(q13 > prev13);         // every 1 % step still changes the gain
    if (pct >= 5) {   // Q12 rounding is < 1 LSB: within 0.4 dB from 5 % up, 0.05 dB from 40 %
      const float db = 20.0f * log10f((float)q13 / (float)q20);
      TEST_ASSERT_FLOAT_WITHIN(pct >= 40 ? 0.05f : 0.4f, 7.32f, db);
    }
    prev13 = q13; prev20 = q20;
  }
}

static void test_db_values_and_nvs() {
  bool ok = false;
  TEST_ASSERT_FALSE(ampGainFromDb(20, &ok)); TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_TRUE(ampGainFromDb(13, &ok));  TEST_ASSERT_TRUE(ok);
  for (long bad : {0L, 12L, 14L, 19L, 21L, -13L, 26L}) {
    TEST_ASSERT_FALSE(ampGainFromDb(bad, &ok));
    TEST_ASSERT_FALSE(ok);
  }
  TEST_ASSERT_EQUAL_UINT8(20, ampGainDb(false));
  TEST_ASSERT_EQUAL_UINT8(13, ampGainDb(true));
  // NVS: only exactly 1 means 13 dB (absent -> 0, garbage -> default 20 dB)
  TEST_ASSERT_FALSE(ampGainFromNvs(0));
  TEST_ASSERT_TRUE(ampGainFromNvs(1));
  TEST_ASSERT_FALSE(ampGainFromNvs(2));
  TEST_ASSERT_FALSE(ampGainFromNvs(0xFF));
}

// ── config round trip ──────────────────────────────────────────────────────
static void test_round_trip_server_sd_boot_nvs() {
  // 1. the server's deviceState for a device set to 13 dB in the admin console
  DsConfig ds = parseDs(readFile("test/test_amp_gain/fixture_deviceState_amp13.json"));
  TEST_ASSERT_TRUE(ds.hasAmpGain);
  TEST_ASSERT_TRUE(ds.ampGain13);
  TEST_ASSERT_TRUE(ds.hasScreenRotation && ds.hasTouchInput && ds.hasDebounce && ds.hasSleepTimeout);   // all 11 keys fit
  TEST_ASSERT_TRUE(ds.hasBrightness && ds.hasVolume && ds.hasOledTimeout);
  // 2. written to the card
  char file[DEVICE_CONFIG_MAX_BYTES];
  TouchInputCfg in = dsConfigInputCfg(ds, tinFactoryDefault());
  int n = deviceConfigFormatAmp(file, sizeof(file), 0, in, false, ds.ampGain13, "3.7.55", 1796340000UL);
  TEST_ASSERT_TRUE(n > 0 && n < (int)sizeof(file));
  TEST_ASSERT_EQUAL_STRING("{\"touchPressDropPct\":null,\"touchInput\":\"digital\",\"digitalActiveLevel\":\"high\","
                           "\"digitalDebounceMs\":30,\"screenRotation\":0,\"ampGainDb\":13,\"fw\":\"3.7.55\","
                           "\"savedAt\":1796340000}\n",
                           file);
  // 3. next boot: card says 13 dB (and so does NVS, written with it)
  DevCfgRead r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_TRUE(r.hasAmpGain);
  TEST_ASSERT_TRUE(r.amp13);
  TEST_ASSERT_TRUE(r.hasRotation && !r.rot180);
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_TRUE(ampGainFromNvs(r.amp13 ? 1 : 0));
  // 4. back to 20 dB from the admin console
  std::string body = readFile("test/test_amp_gain/fixture_deviceState_amp13.json");
  body.replace(body.find("\"ampGainDb\":13"), 14, "\"ampGainDb\":20");
  DsConfig ds20 = parseDs(body);
  TEST_ASSERT_TRUE(ds20.hasAmpGain && !ds20.ampGain13);
  n = deviceConfigFormatAmp(file, sizeof(file), 0, in, false, ds20.ampGain13, "3.7.55", 1UL);
  r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_TRUE(r.hasAmpGain && !r.amp13);
}

static void test_longest_file_fits_and_old_readers() {
  char file[192];   // DEVICE_CONFIG_MAX_BYTES: also what 3.7.25-3.7.54 read
  TouchInputCfg longest; longest.mode = TIN_CAPACITIVE; longest.debounceMs = 200;
  int n = deviceConfigFormatAmp(file, sizeof(file), 250, longest, true, false, "3.7.100", 4294967295UL);
  TEST_ASSERT_TRUE(n > 0 && n < 192);
  printf("longest 3.7.55 device.json: %d B (cap 191)\n", n);
  DevCfgRead r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_EQUAL_UINT16(250, r.pressDropX10);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, r.input.mode);
  TEST_ASSERT_TRUE(r.hasRotation && r.rot180);
  TEST_ASSERT_TRUE(r.hasAmpGain && !r.amp13);
}

static void test_old_file_old_server_junk_keep_current() {
  // a 3.7.40-3.7.54 file: no ampGainDb -> hasAmpGain false (main.cpp keeps NVS, rewrites)
  char f54[192];
  TouchInputCfg in = tinFactoryDefault();
  int n = deviceConfigFormatFull(f54, sizeof(f54), 0, in, true, "3.7.54", 1UL);
  DevCfgRead r = deviceConfigParse(f54, (size_t)n);
  TEST_ASSERT_FALSE(r.hasAmpGain);
  TEST_ASSERT_TRUE(r.hasRotation && r.rot180);
  // junk in the file -> ignored
  const char *junk[] = {"{\"ampGainDb\":14}", "{\"ampGainDb\":\"13\"}", "{\"ampGainDb\":true}",
                        "{\"ampGainDb\":null}", "{\"ampGainDb\":13.5}", "{\"ampGainDb\":0}"};
  for (const char *j : junk) {
    DevCfgRead jr = deviceConfigParse(j, strlen(j));
    TEST_ASSERT_FALSE_MESSAGE(jr.hasAmpGain, j);
  }
  // a 3.7.54 server (no key) / junk from the server: the light keeps its value
  DsConfig old = parseDs("{\"deviceId\":\"x\",\"config\":{\"brightnessPct\":40,\"screenRotation\":0},\"tracks\":[]}");
  TEST_ASSERT_FALSE(old.hasAmpGain);
  const char *bad[] = {"{\"config\":{\"ampGainDb\":6},\"tracks\":[]}", "{\"config\":{\"ampGainDb\":\"13\"},\"tracks\":[]}",
                       "{\"config\":{\"ampGainDb\":13.2},\"tracks\":[]}", "{\"config\":{\"ampGainDb\":null},\"tracks\":[]}"};
  for (const char *b : bad) {
    DsConfig d = parseDs(b);
    TEST_ASSERT_FALSE_MESSAGE(d.hasAmpGain, b);
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_ceiling_math);
  RUN_TEST(test_clip_guard_at_max_volume);
  RUN_TEST(test_clip_guard_clamps_any_base);
  RUN_TEST(test_every_volume_step_plus_7_3_db);
  RUN_TEST(test_db_values_and_nvs);
  RUN_TEST(test_round_trip_server_sd_boot_nvs);
  RUN_TEST(test_longest_file_fits_and_old_readers);
  RUN_TEST(test_old_file_old_server_junk_keep_current);
  return UNITY_END();
}
