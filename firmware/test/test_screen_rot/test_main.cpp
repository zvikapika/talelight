// FW 3.7.40: per-device 180-degree screen rotation.
// pio test -e native -f test_screen_rot
//
// Through the REAL firmware logic, on the host:
//  - config round trip: server deviceState (fixture shared with the functions
//    test firebase/functions/test/screen_rotation.test.js) -> dsParseStream ->
//    /config/device.json (deviceConfigFormatFull) -> boot parse
//    (deviceConfigParse) -> NVS bytes -> screenRotBoot();
//  - older files / servers / junk values keep the current rotation;
//  - the precedence rules (screen_rot.cpp): NVS at boot, SD card once read,
//    admin change from a sync, local "Rotate screen 180" + its report;
//  - rotation applied before the FIRST draw: the boot is replayed step by step
//    from the real bootPlan() (boot_seq.cpp) against a fake panel that has
//    the same contract as common_oled_util v1.3.0 (OledConfig::rotate180 is
//    applied inside setupOled(); oledSetRotate180() affects later draws) --
//    every screen drawn on every wake path must carry the stored rotation.
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "screen_rot.h"
#include "device_config.h"
#include "catalog_json.h"
#include "boot_seq.h"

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

// ── config round trip ──────────────────────────────────────────────────────
static void test_round_trip_server_sd_boot_nvs() {
  // 1. the server's deviceState for a device with screenRotation 180
  DsConfig ds = parseDs(readFile("test/test_screen_rot/fixture_deviceState_rot180.json"));
  TEST_ASSERT_TRUE(ds.hasScreenRotation);
  TEST_ASSERT_TRUE(ds.screenRot180);
  TEST_ASSERT_TRUE(ds.hasTouchInput && ds.hasDebounce && ds.hasSleepTimeout);   // all 10 keys fit the pools
  // 2. applied (light was normal) and written to the card
  ScreenRot s;
  TEST_ASSERT_TRUE(screenRotFromSync(s, false, ds.hasScreenRotation, ds.screenRot180));
  TEST_ASSERT_TRUE(s.r180);
  char file[192];   // DEVICE_CONFIG_MAX_BYTES
  TouchInputCfg in = dsConfigInputCfg(ds, tinFactoryDefault());
  int n = deviceConfigFormatFull(file, sizeof(file), 0, in, s.r180, "3.7.40", 1796070000UL);
  TEST_ASSERT_TRUE(n > 0 && n < (int)sizeof(file));
  TEST_ASSERT_EQUAL_STRING("{\"touchPressDropPct\":null,\"touchInput\":\"digital\",\"digitalActiveLevel\":\"high\","
                           "\"digitalDebounceMs\":30,\"screenRotation\":180,\"fw\":\"3.7.40\",\"savedAt\":1796070000}\n",
                           file);
  // 3. next boot: NVS (written with it) sets the panel up, the card agrees
  ScreenRot b = screenRotBoot(s.r180 ? 1 : 0, 0);
  TEST_ASSERT_TRUE(b.r180);
  DevCfgRead r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_TRUE(r.hasRotation);
  TEST_ASSERT_TRUE(r.rot180);
  TEST_ASSERT_TRUE(r.hasInput);
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_FALSE(screenRotFromCard(b, r.hasRotation, r.rot180));   // no change, no redraw
  // 4. back to normal from the admin console
  std::string body = readFile("test/test_screen_rot/fixture_deviceState_rot180.json");
  body.replace(body.find("\"screenRotation\":180"), 20, "\"screenRotation\":0");
  DsConfig ds0 = parseDs(body);
  TEST_ASSERT_TRUE(ds0.hasScreenRotation && !ds0.screenRot180);
  TEST_ASSERT_TRUE(screenRotFromSync(b, false, ds0.hasScreenRotation, ds0.screenRot180));
  TEST_ASSERT_FALSE(b.r180);
  n = deviceConfigFormatFull(file, sizeof(file), 0, in, b.r180, "3.7.40", 1UL);
  r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_TRUE(r.hasRotation && !r.rot180);
}

static void test_longest_file_fits_and_old_readers() {
  char file[192];   // DEVICE_CONFIG_MAX_BYTES
  TouchInputCfg longest; longest.mode = TIN_CAPACITIVE; longest.debounceMs = 200;
  int n = deviceConfigFormatFull(file, sizeof(file), 250, longest, true, "3.7.100", 4294967295UL);
  TEST_ASSERT_TRUE(n > 0 && n < 192);   // DEVICE_CONFIG_MAX_BYTES: also what 3.7.25-3.7.39 read
  // the touch keys are still read from the new file (a downgrade keeps them)
  DevCfgRead r = deviceConfigParse(file, (size_t)n);
  TEST_ASSERT_EQUAL(DEVCFG_PHYSICAL, r.kind);
  TEST_ASSERT_EQUAL_UINT16(250, r.pressDropX10);
  TEST_ASSERT_EQUAL(TIN_CAPACITIVE, r.input.mode);
  TEST_ASSERT_TRUE(r.hasRotation && r.rot180);
}

static void test_old_file_old_server_junk_keep_current() {
  // a 3.7.39 file: no screenRotation -> hasRotation false (main.cpp keeps NVS, rewrites)
  const char *f39 = "{\"touchPressDropPct\":null,\"touchInput\":\"digital\",\"digitalActiveLevel\":\"high\","
                    "\"digitalDebounceMs\":30,\"fw\":\"3.7.39\",\"savedAt\":1}\n";
  DevCfgRead r = deviceConfigParse(f39, strlen(f39));
  TEST_ASSERT_FALSE(r.hasRotation);
  TEST_ASSERT_TRUE(r.hasInput);
  ScreenRot s = screenRotBoot(1, 0);
  TEST_ASSERT_FALSE(screenRotFromCard(s, r.hasRotation, r.rot180));
  TEST_ASSERT_TRUE(s.r180);
  // junk in the file: 90, "180", true -> ignored
  const char *junk[] = {"{\"screenRotation\":90}", "{\"screenRotation\":\"180\"}", "{\"screenRotation\":true}",
                        "{\"screenRotation\":null}", "{\"screenRotation\":180.5}"};
  for (const char *j : junk) {
    DevCfgRead jr = deviceConfigParse(j, strlen(j));
    TEST_ASSERT_FALSE_MESSAGE(jr.hasRotation, j);
  }
  // a 3.7.39 server (no key) / junk from the server: the light keeps 180
  DsConfig old = parseDs("{\"deviceId\":\"x\",\"config\":{\"brightnessPct\":40,\"touchInput\":\"digital\"},\"tracks\":[]}");
  TEST_ASSERT_FALSE(old.hasScreenRotation);
  TEST_ASSERT_FALSE(screenRotFromSync(s, false, old.hasScreenRotation, old.screenRot180));
  TEST_ASSERT_TRUE(s.r180);
  DsConfig bad = parseDs("{\"config\":{\"screenRotation\":270},\"tracks\":[]}");
  TEST_ASSERT_FALSE(bad.hasScreenRotation);
  DsConfig bad2 = parseDs("{\"config\":{\"screenRotation\":\"180\"},\"tracks\":[]}");
  TEST_ASSERT_FALSE(bad2.hasScreenRotation);
  // fresh NVS (never set) = normal
  ScreenRot f = screenRotBoot(0, 0);
  TEST_ASSERT_FALSE(f.r180);
  TEST_ASSERT_FALSE(f.reportPending);
  TEST_ASSERT_FALSE(screenRotBoot(7, 9).r180);   // corrupt byte -> normal, no report
  bool ok = true;
  TEST_ASSERT_TRUE(screenRotFromDeg(180, &ok)); TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_FALSE(screenRotFromDeg(0, &ok));  TEST_ASSERT_TRUE(ok);
  screenRotFromDeg(90, &ok);                    TEST_ASSERT_FALSE(ok);
}

// ── precedence: card at boot, admin via sync, local menu + report ──────────
static void test_card_wins_over_nvs_at_boot() {
  ScreenRot s = screenRotBoot(0, 0);           // NVS says normal (e.g. NVS erased)
  TEST_ASSERT_TRUE(screenRotFromCard(s, true, true));   // the card says 180: applied
  TEST_ASSERT_TRUE(s.r180);
}

static void test_local_change_reported_then_admin_wins_later() {
  ScreenRot s;                                  // normal, nothing pending
  TEST_ASSERT_EQUAL_STRING("", screenRotReportParam(s));
  screenRotToggleLocal(s);                      // "Rotate screen 180" on the light
  TEST_ASSERT_TRUE(s.r180);
  TEST_ASSERT_TRUE(s.reportPending);
  TEST_ASSERT_EQUAL_STRING("&screenRotation=180", screenRotReportParam(s));
  // survives a reboot / deep sleep (NVS bytes)
  ScreenRot b = screenRotBoot(s.r180 ? 1 : 0, s.reportPending ? 1 : 0);
  TEST_ASSERT_TRUE(b.r180 && b.reportPending);
  // a failed sync (no config): nothing changes, still pending -- caller does not call FromSync
  // the next sync carries the report; the server stored it and echoes 180
  const bool reported = b.reportPending;
  TEST_ASSERT_FALSE(screenRotFromSync(b, reported, true, true));
  TEST_ASSERT_FALSE(b.reportPending);
  TEST_ASSERT_EQUAL_STRING("", screenRotReportParam(b));
  // later the admin sets Normal: the next sync applies it
  TEST_ASSERT_TRUE(screenRotFromSync(b, false, true, false));
  TEST_ASSERT_FALSE(b.r180);
  // local toggle back -> report "0"
  screenRotToggleLocal(b);
  screenRotToggleLocal(b);
  TEST_ASSERT_EQUAL_STRING("&screenRotation=0", screenRotReportParam(b));
}

static void test_report_ignored_by_server_then_server_value_applies() {
  // an old / unverified server ignores the report and answers with its value
  ScreenRot s;
  screenRotToggleLocal(s);                      // 180, pending
  TEST_ASSERT_TRUE(screenRotFromSync(s, true, true, false));   // server still says 0
  TEST_ASSERT_FALSE(s.r180);
  TEST_ASSERT_FALSE(s.reportPending);           // no endless retry
}

static void test_change_made_after_request_left_is_kept() {
  ScreenRot s;                                  // normal
  const bool reported = s.reportPending;        // URL built: no report
  screenRotToggleLocal(s);                      // knob menu while the request is out
  TEST_ASSERT_FALSE(screenRotFromSync(s, reported, true, false));   // server's 0 must not undo it
  TEST_ASSERT_TRUE(s.r180);
  TEST_ASSERT_TRUE(s.reportPending);            // goes with the next sync
}

// ── rotation applied before the first draw (every wake path) ───────────────
// Fake panel with common_oled_util v1.3.0's contract.
struct FakeOled {
  bool up = false, rot = false;
  struct Draw { std::string what; bool rotated, stored; };
  std::vector<Draw> draws;   // screen, drawn rotated?, the stored setting at that moment
  void setup(bool rotate180) { up = true; rot = rotate180; }
  void setRot(bool r) { rot = r; }
  void draw(const char *what, bool stored) { if (up) draws.push_back({what, rot, stored}); }
};

static void replayBoot(BootWake wake, bool needsAct, bool postOta, uint8_t nvsRot, bool cardHas, bool cardRot,
                       bool expectRot) {
  BootPlanIn in;
  in.wake = wake; in.silentSync = false; in.needsActivation = needsAct; in.postOta = postOta;
  const BootPlan p = bootPlan(in);
  // setup(): NVS before the step loop
  ScreenRot s = screenRotBoot(nvsRot, 0);
  FakeOled o;
  bool redraw = false;
  for (uint8_t i = 0; i < p.n; i++) {
    switch (p.steps[i]) {
      case BS_OLED: o.setup(s.r180); break;   // bringUpOled(): OledConfig::rotate180
      case BS_EARLY_UI:
        if (p.early == BES_ACTIVATION) o.draw("activation", s.r180);
        else if (p.early == BES_STARTING) o.draw("starting", s.r180);
        break;
      case BS_SD_CONFIG:
        if (screenRotFromCard(s, cardHas, cardRot)) { o.setRot(s.r180); redraw = true; }
        break;
      default: break;
    }
  }
  if (postOta) o.draw("updated-to", s.r180);
  o.draw("home", s.r180);                         // end of setup(): showHome()
  if (redraw) o.draw("loop-redraw", s.r180);      // loop(): gScrRotRedraw
  char msg[96];
  snprintf(msg, sizeof(msg), "wake %d act %d ota %d nvs %u card %d/%d", (int)wake, needsAct, postOta, nvsRot,
           cardHas, cardRot);
  if (bootStepIndex(p, BS_OLED) < 0) {      // a timer wake without the screen: nothing drawn
    TEST_ASSERT_TRUE_MESSAGE(o.draws.empty(), msg);
    return;
  }
  TEST_ASSERT_FALSE_MESSAGE(o.draws.empty(), msg);
  // every screen -- the FIRST one included -- is drawn with the rotation
  // stored at that moment (NVS until the card is read, then the card)
  for (const auto &d : o.draws) TEST_ASSERT_EQUAL_MESSAGE(d.stored, d.rotated, (std::string(msg) + " " + d.what).c_str());
  // a stored 180 is never drawn unrotated, not even the first screen
  if (nvsRot == 1 && (!cardHas || cardRot)) TEST_ASSERT_TRUE_MESSAGE(o.draws.front().rotated, msg);
  // and what stays on the screen has the effective rotation
  TEST_ASSERT_EQUAL_MESSAGE(expectRot, o.draws.back().rotated, msg);
}

static void test_rotation_applied_before_first_draw_all_wakes() {
  const BootWake wakes[] = {BW_COLD, BW_KNOB, BW_TOUCH, BW_TIMER};
  for (BootWake w : wakes)
    for (int act = 0; act < 2; act++)
      for (int ota = 0; ota < 2; ota++) {
        replayBoot(w, act, ota, 1, true, true, true);     // 180 everywhere
        replayBoot(w, act, ota, 0, true, false, false);   // normal everywhere
        replayBoot(w, act, ota, 1, false, false, true);   // 3.7.39 card (no key): NVS kept
        replayBoot(w, act, ota, 0, true, true, true);     // card differs: redrawn rotated
      }
}

static void test_ui_first_boot_draws_before_the_card_is_read() {
  // Why NVS (not the card) must feed the first screen: on knob / touch /
  // activation wakes the screen is drawn before the SD card is mounted.
  BootPlanIn in = {BW_KNOB, false, true, false};
  const BootPlan p = bootPlan(in);
  TEST_ASSERT_TRUE(bootStepIndex(p, BS_EARLY_UI) >= 0);
  TEST_ASSERT_TRUE(bootStepIndex(p, BS_OLED) < bootStepIndex(p, BS_EARLY_UI));
  TEST_ASSERT_TRUE(bootStepIndex(p, BS_EARLY_UI) < bootStepIndex(p, BS_SD_CONFIG));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_round_trip_server_sd_boot_nvs);
  RUN_TEST(test_longest_file_fits_and_old_readers);
  RUN_TEST(test_old_file_old_server_junk_keep_current);
  RUN_TEST(test_card_wins_over_nvs_at_boot);
  RUN_TEST(test_local_change_reported_then_admin_wins_later);
  RUN_TEST(test_report_ignored_by_server_then_server_value_applies);
  RUN_TEST(test_change_made_after_request_left_is_kept);
  RUN_TEST(test_rotation_applied_before_first_draw_all_wakes);
  RUN_TEST(test_ui_first_boot_draws_before_the_card_is_read);
  return UNITY_END();
}
