// soundapp hardware test firmware -- serial console, test table, `all` runner.
// See README.md. Safe defaults: rail off between tests, LEDs ~10 %, tones at
// 40 % of the product's max gain, rail off at the end of every test.
#include "hwtest.h"
#include <Preferences.h>
#include <esp_sleep.h>
#include <stdarg.h>

using namespace hwt;

// ── Settings ────────────────────────────────────────────────────────────────
Settings gSet = {PROF_TALELIGHT, REV_V42, 40, 0, 5};

static const char *kBoardNames[REV_COUNT] = {"v3", "v4", "v4.1", "v4.2", "v4.3", "v4.4"};
const char *boardName(uint8_t b) { return b < REV_COUNT ? kBoardNames[b] : "?"; }
bool parseBoard(const char *s, uint8_t *out) {
  if (s && (s[0] == 'v' || s[0] == 'V')) s++;
  for (uint8_t i = 0; i < REV_COUNT; i++)
    if (s && !strcmp(s, kBoardNames[i] + 1)) { *out = i; return true; }
  return false;
}
const char *profileName(uint8_t p) { return p == PROF_TALKIECLOCKIE ? "talkieclockie" : "talelight"; }
// 1.1.0: no per-profile default any more (16 / 13 / 8 went stale as strips changed): with no `leds N` the
// test drives 64 pixels, the most any product has, and its patterns read right on a shorter strip.
uint8_t expectedLedCount() { return (uint8_t)ledsDriven(gSet.ledCount); }
float profileMaxGain() { return gSet.profile == PROF_TALKIECLOCKIE ? 0.1333f : 0.1066f; }

void settingsLoad() {
  Preferences p;
  if (!p.begin("hwtest", true)) return;   // namespace absent on a fresh board: defaults
  gSet.profile = p.getUChar("profile", gSet.profile) ? PROF_TALKIECLOCKIE : PROF_TALELIGHT;
  uint8_t b = p.getUChar("board", gSet.board);
  gSet.board = b < REV_COUNT ? b : REV_V42;
  gSet.volPct = p.getUChar("vol", gSet.volPct);
  if (gSet.volPct > 100) gSet.volPct = 40;
  gSet.ledCount = p.getUChar("leds", gSet.ledCount);
  gSet.detents = p.getUChar("detents", gSet.detents);
  p.end();
}
void settingsSave() {
  Preferences p;
  if (!p.begin("hwtest", false)) return;
  p.putUChar("profile", gSet.profile);
  p.putUChar("board", gSet.board);
  p.putUChar("vol", gSet.volPct);
  p.putUChar("leds", gSet.ledCount);
  p.putUChar("detents", gSet.detents);
  p.end();
}

// ── Test table ──────────────────────────────────────────────────────────────
enum : uint8_t {
  F_HUMAN = 1,      // needs an operator; `all auto` skips it...
  F_AUTOPART = 2,   // ...unless it also has an unattended part (then it runs degraded)
  F_TL = 4,         // TaleLight profile only
  F_TC = 8,         // TalkieClockie profile only
  F_SLEEP = 16,     // deep-sleeps; result recorded after the wake
};
struct TestDef {
  const char *name;
  uint8_t flags;
  void (*fn)();
  const char *help;
};
// `all` runs them in this order.
static const TestDef kTests[] = {
    {"chip", 0, tChip, "chip model/rev, flash, MAC, heap, PSRAM (none expected)"},
    {"battery", 0, tBattery, "VBAT on GPIO35 (calibrated ADC), rail off"},
    {"xtal", 0, tXtal, "32.768 kHz crystal start time + frequency (rtc_clk_cal)"},
    {"i2c", 0, tI2c, "SDA/SCL pull-ups + bus scan (TaleLight expects OLED 0x3C)"},
    {"rail", F_HUMAN | F_AUTOPART, tRail, "POWER_CTRL GPIO27: OLED follows the rail; LED on/off (operator)"},
    {"sd", F_TL, tSd, "microSD: mount, type/size, 1 MiB write/read/verify + speed, delete"},
    {"spiffs", F_TC, tSpiffs, "SPIFFS mount (formats only a blank one), 64 KB write/verify/delete"},
    {"wifi", 0, tWifiScan, "Wi-Fi scan: networks + strongest RSSI"},
    {"wifi_join", 0, tWifiJoin, "join the network given with `wifi <ssid> <pass>`"},
    {"oled", F_HUMAN | F_AUTOPART | F_TL, tOled, "SH1106: pattern, white, black, 180 deg"},
    {"leds", F_HUMAN, tLeds, "WS2812 colours, running dots, count (green every 5th)"},
    {"tone_l", F_HUMAN, tToneL, "1 kHz left channel (J3)"},
    {"tone_r", F_HUMAN, tToneR, "1 kHz right channel (J4)"},
    {"tone_lr", F_HUMAN, tToneLR, "1 kHz both channels"},
    {"sweep", F_HUMAN, tSweep, "100 Hz - 8 kHz sweep"},
    {"hiss", F_HUMAN, tHiss, "I2S silence: listen for hiss/hum"},
    {"volume", F_HUMAN, tVolume, "1 kHz at 10/25/50/75/100 % of the product max gain"},
    {"clicks", F_HUMAN, tClicks, "rail on/off clicks: product sequence (A) vs none (B)"},
    {"encoder", F_HUMAN | F_TL, tEncoder, "ENC_A/B 18/19: N clicks CW then CCW"},
    {"knob", F_HUMAN | F_TL, tKnobBtn, "knob button GPIO39 (active LOW, external pull-up)"},
    {"back", F_HUMAN | F_TL, tBackBtn, "BACK button GPIO5 (v4+)"},
    {"confirm", F_HUMAN | F_TL, tConfirmBtn, "CONFIRM button GPIO26 (v4+)"},
    {"touch", F_HUMAN, tTouch, "capacitive pad GPIO15/T3: untouched vs touched"},
    {"din", F_HUMAN, tDin, "digital input GPIO34 (TTP223, active HIGH): 3 taps"},
    {"sleep_timer", F_SLEEP, tSleepTimer, "deep sleep 5 s, timer wake"},
    {"sleep_din", F_HUMAN | F_SLEEP, tSleepDin, "deep sleep, wake by GPIO34 (ext0)"},
    {"sleep_knob", F_HUMAN | F_SLEEP | F_TL, tSleepKnob, "deep sleep, wake by the knob GPIO39 (ext1)"},
    {"sleep_touch", F_HUMAN | F_SLEEP, tSleepTouch, "deep sleep, wake by the touch pad (best effort)"},
};
static const uint8_t kNumTests = sizeof kTests / sizeof kTests[0];
const char *testName(uint8_t i) { return i < kNumTests ? kTests[i].name : "?"; }

static bool onProfile(const TestDef &t) {
  if ((t.flags & F_TL) && gSet.profile != PROF_TALELIGHT) return false;
  if ((t.flags & F_TC) && gSet.profile != PROF_TALKIECLOCKIE) return false;
  return true;
}

// ── Run state (RTC slow memory) + results ──────────────────────────────────
RTC_DATA_ATTR RunState gRun;
uint8_t gCurTest = kNoTest;
bool gAutoOnly = false;

static void runReset() {
  memset(&gRun, 0, sizeof gRun);
  gRun.magic = kRunMagic;
  gRun.mode = RUN_NONE;
  gRun.pendingTest = kNoTest;
}

void report(Status s, const char *fmt, ...) {
  char v[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(v, sizeof v, fmt, ap);
  va_end(ap);
  con("  => %-4s  %s\n", statusName(s), v);
  if (gCurTest != kNoTest && !putResult(gRun.results, &gRun.nResults, kMaxResults, gCurTest, s, v))
    con("  (result table full)\n");
}

static void emitLine(void *, const char *l) { con("%s\n", l); }
static void printSummary() {
  con("\nSUMMARY  profile %s, board %s, fw %s\n", profileName(gSet.profile), boardName(gSet.board), HWTEST_VERSION);
  formatSummary(gRun.results, gRun.nResults, testName, emitLine, nullptr);
}

static void runOne(uint8_t i) {
  const TestDef &t = kTests[i];
  gCurTest = i;
  con("\n== %s: %s\n", t.name, t.help);
  t.fn();
  gCurTest = kNoTest;
  railOff();   // safe default after every test
}

// `all` / `all auto`, starting at gRun.nextIdx (continues after a sleep wake).
static void runAll() {
  gAutoOnly = gRun.mode == RUN_AUTO;
  for (uint8_t i = gRun.nextIdx; i < kNumTests; i++) {
    gRun.nextIdx = i + 1;   // before the test: a sleep test resumes after itself
    const TestDef &t = kTests[i];
    if (!onProfile(t)) continue;
    if (gAutoOnly && (t.flags & F_HUMAN) && !(t.flags & F_AUTOPART)) continue;
    if (t.fn == tWifiJoin && !wifiHaveCreds()) continue;
    runOne(i);
    if (gAbort) {
      con("\n** aborted by operator (q) **\n");
      break;
    }
  }
  gRun.mode = RUN_NONE;
  gAutoOnly = false;
  gAbort = false;
  railOff();
  ledsOff();
  printSummary();
  con("Rail OFF. Type `help` for commands.\n");
}

static void startAll(bool autoOnly) {
  runReset();
  gRun.mode = autoOnly ? RUN_AUTO : RUN_ALL;
  gRun.nextIdx = 0;
  con("\n#### %s -- profile %s, board %s ####\n", autoOnly ? "ALL AUTO (no operator)" : "ALL", profileName(gSet.profile),
      boardName(gSet.board));
  if (!autoOnly)
    con("Answer y/n + Enter. Enter alone skips a step, q aborts. Have a microSD card in, speaker connected,\n"
        "serial monitor open (it stays open through the deep-sleep tests).\n");
  runAll();
}

// ── Commands ────────────────────────────────────────────────────────────────
static void printHelp() {
  con("\nsoundapp hardware test %s -- profile %s, board %s, volume %u %%, LEDs %u, detents %u\n", HWTEST_VERSION,
      profileName(gSet.profile), boardName(gSet.board), gSet.volPct, expectedLedCount(),
      gSet.detents ? gSet.detents : 5);
  con("  help                 this list\n");
  con("  all                  every test in order (operator answers y/n, Enter = skip, q = abort)\n");
  con("  all auto             unattended subset only\n");
  con("  summary | clear      result table / forget results\n");
  con("  profile tl|tc        TaleLight / TalkieClockie peripherals (saved)\n");
  con("  board v3|v4|v4.1|v4.2|v4.3|v4.4   board revision (saved; sets expectations)\n");
  con("  vol <0-100>          tone level in %% of the product max gain (saved)\n");
  con("  leds <n>             expected LED count, 0 = not set: drive 64 (saved)\n");
  con("  detents <n>          encoder clicks to turn each way (saved)\n");
  con("  wifi <ssid> [pass]   set Wi-Fi credentials (RAM only) and run wifi_join; quote SSIDs with spaces\n");
  con("  rail on|off          switch POWER_CTRL by hand (on = soft start + I2S silence)\n");
  con("  tone <hz> [l|r|lr]   play a tone until Enter (rail on)\n");
  con("  status               settings, wake cause, rail state\n");
  con("  reboot               restart\n");
  con("Tests (one command each; * = needs an operator, z = deep-sleeps):\n");
  for (uint8_t i = 0; i < kNumTests; i++) {
    const TestDef &t = kTests[i];
    con("  %c%c %-12s %s%s\n", (t.flags & F_HUMAN) ? '*' : ' ', (t.flags & F_SLEEP) ? 'z' : ' ', t.name, t.help,
        onProfile(t) ? "" : "  [other profile]");
  }
  con("Groups: audio (tone_l..clicks), inputs (encoder..din), sleep (sleep_*)\n");
}

static void printStatus() {
  con("  profile %s, board %s, vol %u %% (%.4f FS), LEDs %u, detents %u, rail %s\n", profileName(gSet.profile),
      boardName(gSet.board), gSet.volPct, toneAmp(gSet.volPct), expectedLedCount(), gSet.detents ? gSet.detents : 5,
      railIsOn() ? "ON" : "off");
  con("  wake cause %d, reset reason %d, results stored %d, Wi-Fi creds %s\n", (int)esp_sleep_get_wakeup_cause(),
      (int)esp_reset_reason(), gRun.nResults, wifiHaveCreds() ? "set (hidden)" : "none");
}

static uint8_t findTest(const char *name) {
  for (uint8_t i = 0; i < kNumTests; i++)
    if (!strcasecmp(name, kTests[i].name)) return i;
  return kNoTest;
}

static void runGroup(uint8_t from, uint8_t to) {
  for (uint8_t i = from; i <= to && !gAbort; i++)
    if (onProfile(kTests[i])) runOne(i);
  gAbort = false;
}

static void manualTone(float hz, uint8_t mask) {
  railOn(true);
  audioSilenceMs(200);
  audioSetTone(hz, mask, toneAmp(gSet.volPct));
  con("  %.0f Hz on %s at %u %% -- Enter stops\n", hz, mask == 1 ? "L" : mask == 2 ? "R" : "L+R", gSet.volPct);
  char l[8];
  waitLine(l, sizeof l, 0, audioToneChunk);
  audioSetTone(0, 3, 0);
  railOff();
}

static void handleLine(const char *line) {
  char masked[160];
  con("> %s\n", maskSecrets(line, masked, sizeof masked));
  char tok[kMaxTokens][kTokLen];
  int n = tokenize(line, tok, kMaxTokens);
  if (n == 0) return;
  const char *c = tok[0];
  long v;
  if (!strcasecmp(c, "help") || !strcmp(c, "?")) printHelp();
  else if (!strcasecmp(c, "all")) startAll(n > 1 && !strcasecmp(tok[1], "auto"));
  else if (!strcasecmp(c, "summary")) printSummary();
  else if (!strcasecmp(c, "clear")) { runReset(); con("  results cleared\n"); }
  else if (!strcasecmp(c, "status")) printStatus();
  else if (!strcasecmp(c, "reboot")) { railOff(); Serial.flush(); ESP.restart(); }
  else if (!strcasecmp(c, "profile") && n > 1) {
    if (!strcasecmp(tok[1], "tl") || !strcasecmp(tok[1], "talelight")) gSet.profile = PROF_TALELIGHT;
    else if (!strcasecmp(tok[1], "tc") || !strcasecmp(tok[1], "talkieclockie")) gSet.profile = PROF_TALKIECLOCKIE;
    else { con("  profile tl|tc\n"); return; }
    settingsSave();
    con("  profile %s (LEDs %u)\n", profileName(gSet.profile), expectedLedCount());
  } else if (!strcasecmp(c, "board") && n > 1) {
    uint8_t b;
    if (!parseBoard(tok[1], &b)) { con("  board v3|v4|v4.1|v4.2|v4.3|v4.4\n"); return; }
    gSet.board = b;
    settingsSave();
    con("  board %s\n", boardName(b));
  } else if (!strcasecmp(c, "vol") && n > 1 && parseInt(tok[1], &v) && v >= 0 && v <= 100) {
    gSet.volPct = (uint8_t)v;
    settingsSave();
    con("  volume %u %% = %.4f of full scale\n", gSet.volPct, toneAmp(gSet.volPct));
  } else if (!strcasecmp(c, "leds") && n > 1) {
    // 1.1.0: `leds` alone is the LED test (it hit the usage line up to 1.0.2).
    if (!parseInt(tok[1], &v) || v < 0 || v > 64) { con("  usage: leds <0-64>   (`leds` alone runs the LED test)\n"); return; }
    gSet.ledCount = (uint8_t)v;
    settingsSave();
    con(gSet.ledCount ? "  expected LEDs %u\n" : "  LED count not set: the test drives %u\n", expectedLedCount());
  } else if (!strcasecmp(c, "detents") && n > 1 && parseInt(tok[1], &v) && v >= 1 && v <= 30) {
    gSet.detents = (uint8_t)v;
    settingsSave();
    con("  encoder: %u clicks each way\n", gSet.detents);
  } else if (!strcasecmp(c, "wifi") && n > 1) {
    wifiSetCreds(tok[1], n > 2 ? tok[2] : "");
    memset(tok, 0, sizeof tok);   // drop the password copy
    runOne(findTest("wifi_join"));
  } else if (!strcasecmp(c, "rail") && n > 1) {
    if (!strcasecmp(tok[1], "on")) railOn(true);
    else if (!strcasecmp(tok[1], "off")) railOff();
    else con("  usage: rail on|off\n");
  } else if (!strcasecmp(c, "tone") && n > 1 && parseInt(tok[1], &v) && v >= 20 && v <= 20000) {
    uint8_t m = 3;
    if (n > 2) m = !strcasecmp(tok[2], "l") ? 1 : !strcasecmp(tok[2], "r") ? 2 : 3;
    manualTone((float)v, m);
  } else if (!strcasecmp(c, "audio")) runGroup(findTest("tone_l"), findTest("clicks"));
  else if (!strcasecmp(c, "inputs")) runGroup(findTest("encoder"), findTest("din"));
  else if (!strcasecmp(c, "sleep")) runGroup(findTest("sleep_timer"), findTest("sleep_touch"));
  else {
    static const char *const kUsage[][2] = {
        {"vol", "vol <0-100>"},          {"detents", "detents <1-30>"},
        {"tone", "tone <20-20000> [l|r|lr]"}, {"profile", "profile tl|tc"}, {"board", "board v3|v4|v4.1|v4.2|v4.3|v4.4"},
    };
    // (`rail`, `wifi` and `leds` alone are tests: the rail test / the Wi-Fi scan / the LED test.)
    for (auto &u : kUsage)
      if (!strcasecmp(c, u[0])) { con("  usage: %s\n", u[1]); return; }
    uint8_t i = findTest(c);
    if (i == kNoTest) { con("  unknown command '%s' -- type help\n", c); return; }
    if (!onProfile(kTests[i])) con("  (note: %s is not part of the %s profile)\n", kTests[i].name, profileName(gSet.profile));
    runOne(i);
  }
}

// ── Arduino entry points ────────────────────────────────────────────────────
void setup() {
  pinMode(PIN_POWER_CTRL, INPUT);   // rails off until a test asks
  Serial.begin(115200);
  delay(300);
  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (gRun.magic != kRunMagic) runReset();   // cold boot: RTC memory reloaded
  settingsLoad();
  con("\n\nsoundapp hardware test firmware %s (built %s %s)\n", HWTEST_VERSION, __DATE__, __TIME__);
  con("profile %s, board %s -- wake cause %d, reset reason %d\n", profileName(gSet.profile), boardName(gSet.board),
      (int)cause, (int)esp_reset_reason());
  if (gRun.pendingTest != kNoTest) {   // a sleep test in flight (a reset reports FAIL)
    sleepFinishPending();
    railOff();
  }
  if (gRun.mode != RUN_NONE && cause != ESP_SLEEP_WAKEUP_UNDEFINED) {
    con("continuing `all` at test %u/%u\n", gRun.nextIdx + 1, kNumTests);
    runAll();
  } else {
    gRun.mode = RUN_NONE;
    con("Type `help` for the command list, `all` to test everything.\n");
  }
}

void loop() {
  static char line[160];
  if (lineReady(line, sizeof line)) {
    handleLine(line);
    memset(line, 0, sizeof line);
  }
  delay(5);
}
