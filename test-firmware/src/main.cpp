// soundapp hardware test firmware -- serial console, test table, `all` runner.
// See README.md. Safe defaults: rail off between tests, LEDs ~10 %, tones at
// 40 % of the product's max gain, rail off at the end of every test.
#include "hwtest.h"
#include <Preferences.h>
#include <esp_sleep.h>
#include <stdarg.h>

using namespace hwt;

// ── Settings ────────────────────────────────────────────────────────────────
// 1.4.0: a board that never stored a revision is taken as v4.5 (the board
// being built now); older boards keep the `board` they stored, and
// `board v4.2` etc. still sets one. 1.0.2-1.3.0 defaulted to v4.2.
Settings gSet = {PROF_TALELIGHT, REV_V45, 40, 0, 5};
static bool sBoardStored = false;

static const char *kBoardNames[REV_COUNT] = {"v3", "v4", "v4.1", "v4.2", "v4.3", "v4.4", "v4.5"};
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
  sBoardStored = p.isKey("board");
  gSet.board = b < REV_COUNT ? b : REV_V45;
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
  sBoardStored = true;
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
  F_RAIL = 32,      // switches the rail: the no-cell guard skips it (1.2.0)
  F_NOALL = 64,     // 1.4.0: by name only, not part of `all`
};
struct TestDef {
  const char *name;
  uint8_t flags;
  void (*fn)();
  const char *help;
};
// `all` runs them in this order (1.4.0: the v4.5 first-article order, README).
static const TestDef kTests[] = {
    {"chip", 0, tChip, "chip model/rev, flash, MAC, heap, PSRAM (none expected)"},
    {"battery", 0, tBattery, "VBAT on GPIO35 (calibrated ADC), rail off"},
    {"usb", F_HUMAN | F_AUTOPART, tUsb, "v4.5+: USB sense GPIO15 (no pull): HIGH with USB; alone: unplug check on the cell"},
    {"xtal", 0, tXtal, "32.768 kHz crystal start time + frequency (rtc_clk_cal)"},
    {"levels", 0, tLevels, "rail off, pins parked: GPIO39 knob / GPIO34 TTP223 / VCC_SW levels (S1)"},
    {"i2c", F_RAIL, tI2c, "SDA/SCL pull-ups + bus scan (TaleLight expects OLED 0x3C)"},
    {"rail", F_HUMAN | F_AUTOPART | F_RAIL, tRail, "POWER_CTRL GPIO27: OLED follows the rail; LED on/off (operator)"},
    {"mute", F_RAIL, tMute, "rail-on/off order vs the /MUTE_N RC: VCC_SW (GPIO36) + I2S timing"},
    {"sd", F_TL | F_RAIL, tSd, "microSD: mount, type/size, 1 MiB write/read/verify + speed, delete"},
    {"spiffs", F_TC, tSpiffs, "SPIFFS mount (formats only a blank one), 64 KB write/verify/delete"},
    {"wifi", 0, tWifiScan, "Wi-Fi scan: networks + strongest RSSI"},
    {"wifi_join", 0, tWifiJoin, "join the network given with `wifi <ssid> <pass>`"},
    {"oled", F_HUMAN | F_AUTOPART | F_TL | F_RAIL, tOled, "SH1106: pattern, white, black, 180 deg"},
    {"leds", F_HUMAN | F_RAIL, tLeds, "WS2812 colours, running dots, count (green every 5th)"},
    {"tone_l", F_HUMAN | F_RAIL, tToneL, "1 kHz left channel (J3)"},
    {"tone_r", F_HUMAN | F_RAIL, tToneR, "1 kHz right channel (J4)"},
    {"tone_lr", F_HUMAN | F_RAIL, tToneLR, "1 kHz both channels"},
    {"sweep", F_HUMAN | F_RAIL, tSweep, "100 Hz - 8 kHz sweep"},
    {"hiss", F_HUMAN | F_RAIL, tHiss, "I2S silence: listen for hiss/hum"},
    {"volume", F_HUMAN | F_RAIL, tVolume, "1 kHz at 10/25/50/75/100 % of the product max gain"},
    {"clicks", F_HUMAN | F_RAIL, tClicks, "rail on/off clicks: product sequence (A) vs none (B)"},
    {"encoder", F_HUMAN | F_TL, tEncoder, "ENC_A/B 18/19: N clicks CW then CCW"},
    {"knob", F_HUMAN | F_TL, tKnobBtn, "knob button GPIO39 (active LOW, external pull-up)"},
    {"back", F_HUMAN | F_TL, tBackBtn, "BACK button GPIO5 (v4+)"},
    {"confirm", F_HUMAN | F_TL, tConfirmBtn, "CONFIRM button GPIO26 (v4+)"},
    {"touch", F_HUMAN | F_RAIL, tTouch, "capacitive pad GPIO15/T3 (v3-v4.4): untouched vs touched"},
    {"din", F_HUMAN | F_RAIL, tDin, "digital input GPIO34 (TTP223, active HIGH): 3 taps (v4.5: rail off)"},
    {"sleep_timer", F_SLEEP, tSleepTimer, "deep sleep 5 s, timer wake"},
    {"sleep_din", F_HUMAN | F_SLEEP | F_NOALL, tSleepDin, "deep sleep, wake by GPIO34 alone (ext0)"},
    {"sleep_knob", F_HUMAN | F_SLEEP | F_TL | F_NOALL, tSleepKnob, "deep sleep, wake by the knob GPIO39 alone (ext1)"},
    {"sleep_touch", F_HUMAN | F_SLEEP, tSleepTouch, "deep sleep, wake by the touch pad (v3-v4.4, best effort)"},
    {"sleep", F_HUMAN | F_AUTOPART | F_SLEEP, tSleep, "ext1 knob + ext0 TTP223 armed: quiet, knob, touch rounds; wake-loop = FAIL"},
    {"prot", F_HUMAN | F_NOALL, tProt, "v4.4+ cell protection G1-G3 + cut-off (guided; `prot g1|g2|g2rail|cut` arm them)"},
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

// ── No-cell guard (1.2.0) ───────────────────────────────────────────────────
// Without an 18650 cell VBAT is only the D32's USB charger output (4.2-5.2 V,
// not steady). Measured on the v4.2 bench board (README "Rail soft start"):
// every rail switch-on then drops the USB serial link -- the CH340
// disconnects and re-enumerates ~0.3 s later -- whatever the ramp (hard,
// 75 ms ... 2 s, 20 kHz / 1 kHz / 200 Hz) or brownout setting. The ESP32
// itself keeps running (uptime continuous, rail stays on), but the console
// output is lost and a serial monitor that reopens the port resets the board
// (DTR/RTS). So with no cell the tests that switch the rail are SKIPPED, not
// failed. `force` runs them anyway, for the next command only.
// With no cell the charger output is not steady: single reads on the v4.2
// bench board spread 4.6-4.95 V and can catch a low point, which let a rail
// test through in the first 1.2.0 build. A cell never reads above ~4.25 V, so
// the guard takes the HIGHEST of 20 reads over ~200 ms.
bool gForce = false;
static bool sGuardWarned = false;   // full warning once per command


static void noCellWarning(uint32_t mv) {
  con("\n  !! No 18650 cell detected (VBAT %lu.%02lu V = USB charger only). Rail tests would drop the USB serial\n"
      "  !! link (the D32's USB chip resets): skipping them. Insert a charged cell, or type `force` to run them anyway.\n\n",
      (unsigned long)(mv / 1000), (unsigned long)((mv % 1000) / 10));
}

bool railBlocked() {
  if (railIsOn()) return false;   // already on (and the board survived it)
  uint32_t lo;
  const uint32_t mv = vbatPeakMv(&lo);
  if (!cellMissing(mv)) return false;
  if (gForce) {
    con("  [guard] no cell (VBAT %lu-%lu mV) -- `force`: switching the rail anyway (the USB link will drop ~0.3 s)\n",
        (unsigned long)lo, (unsigned long)mv);
    return false;
  }
  if (!sGuardWarned) noCellWarning(mv);
  else con("  [guard] no cell (VBAT peak %lu mV): skipped\n", (unsigned long)mv);
  sGuardWarned = true;
  return true;
}

static void runOne(uint8_t i) {
  const TestDef &t = kTests[i];
  gCurTest = i;
  con("\n== %s: %s\n", t.name, t.help);
  if ((t.flags & F_RAIL) && !(t.fn == tDin && revTtpAlwaysOn(gSet.board)) && railBlocked()) {
    report(ST_SKIP, "no cell (USB only): rail test skipped; `force` runs it");
    gCurTest = kNoTest;
    return;
  }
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
    if (t.flags & F_NOALL) continue;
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

// 1.3.0: what the operator has to have fitted for this revision's jumpers /
// GPIO15 role, printed by `board <rev>` and at the start of `all`.
// 1.4.0: v4.5 texts follow the FINAL board (amendment 2, ships pre-configured;
// JP5 pad labels VCC_SW / TOUCH34_PWR / VCC).
static void printBoardNotes() {
  const uint8_t b = gSet.board;
  if (revPullFit(b) == PULL_SOLDER_JP)
    con("  board %s pulls: bottom SOLDER jumpers, all open as shipped. TaleLight knob: %s. TTP223: JP2 SW34 DN or none.\n"
        "  One bridge per pin, never UP and DN together. TTP223 supply: %s.\n",
        boardName(b), knobPullHint(b), ttpPowerHint(b));
  else if (revPullFit(b) == PULL_SOLDER_3PAD) {
    con("  board %s ships pre-configured, nothing to solder (bottom 3-pad jumpers, centre = pin/supply):\n"
        "    JP2 BTN39  centre+UP bridged (copper neck): knob pull-up R10 (2.2K since amendment 3) to VCC, sleep wake\n"
        "    JP1 SW34   open: TTP223 (push-pull) needs no pull. centre+UP = switch to GND, centre+DN = J10 left empty\n",
        boardName(b));
    con("    JP5        centre (TOUCH34_PWR = J10 pin 2) + VCC bridged (neck): TTP223 always on, wakes from sleep;\n"
        "               cut + bridge centre+VCC_SW = TTP223 off with the rail\n"
        "  To change a default cut its neck, then solder the other side; never bridge all three pads.\n");
  } else if (revPullFit(b) == PULL_0R_JP)
    con("  board %s pulls: 0R positions, JP3 BTN39 UP fitted by JLC; JP1/JP2/JP4 open. TTP223 supply: %s.\n", boardName(b),
        ttpPowerHint(b));
  if (revHasUsbSense(b)) con("  board %s: GPIO15 = USB sense (`usb`), no touch pad (`touch`/`sleep_touch` SKIP); I2C\n"
                             "  pull-ups on VCC_SW: rail-off VCC_SW < 100 mV and SDA/SCL LOW are PASS criteria.\n",
                             boardName(b));
  if (revAmpOnBoard(b))
    con("  board %s: on-board PAM8403 %u dB + /MUTE_N RC (`mute`, `clicks`)%s%s\n", boardName(b), revAmpGainDb(b),
        revAmpGainDb(b) == 13 ? "; tones x 65/28 as the products' ampGainDb 13" : "",
        revHasProtection(b) ? "; DW01A cell protection (`prot`)" : "");
}

static void startAll(bool autoOnly) {
  runReset();
  gRun.mode = autoOnly ? RUN_AUTO : RUN_ALL;
  gRun.nextIdx = 0;
  con("\n#### %s -- profile %s, board %s ####\n", autoOnly ? "ALL AUTO (no operator)" : "ALL", profileName(gSet.profile),
      boardName(gSet.board));
  printBoardNotes();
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
  con("  board v3|v4|v4.1|v4.2|v4.3|v4.4|v4.5   board revision (saved; sets expectations)\n");
  con("  vol <0-100>          tone level in %% of the product max gain (saved)\n");
  con("  leds <n>             expected LED count, 0 = not set: drive 64 (saved)\n");
  con("  detents <n>          encoder clicks to turn each way (saved)\n");
  con("  wifi <ssid> [pass]   set Wi-Fi credentials (RAM only) and run wifi_join; quote SSIDs with spaces\n");
  con("  rail on [ms]|off     switch POWER_CTRL by hand (on = soft start + I2S silence; ms = this ramp only)\n");
  con("  rail pulse <us> [n] [gap ms]  n single on-pulses (no ramp), rail off after: short vs inrush bisect\n");
  con("  ramp <ms>            soft-start ramp for this session (default %lu; 0 = hard switch; RAM only)\n",
      (unsigned long)kRailRampMsDefault);
  con("  railhz <hz>          ramp PWM frequency (default %lu; RAM only)\n", (unsigned long)kRailPwmHzDefault);
  con("  bo hold|keep         brownout detector held off around the ramp (default) / left on (RAM only)\n");
  con("  force [command]      next command runs its rail tests although no cell is detected (may reset)\n");
  con("  tone <hz> [l|r|lr]   play a tone until Enter (rail on)\n");
  con("  status               settings, wake cause, rail state\n");
  con("  bp                   rail-off back-powering: VCC_SW (via R6/GPIO36), SDA/SCL, 0x3C per pin state\n");
  con("  prot g1|g2 [min]|g2rail [n]|cut|off|clear   arm the cell-protection logger (NVS); `prot` = the guided test\n");
  con("  reboot               restart\n");
  con("Tests (one command each; * = needs an operator, z = deep-sleeps, - = by name only, not in `all`):\n");
  for (uint8_t i = 0; i < kNumTests; i++) {
    const TestDef &t = kTests[i];
    con("  %c%c%c %-11s %s%s\n", (t.flags & F_HUMAN) ? '*' : ' ', (t.flags & F_SLEEP) ? 'z' : ' ',
        (t.flags & F_NOALL) ? '-' : ' ', t.name, t.help, onProfile(t) ? "" : "  [other profile]");
  }
  con("Groups: audio (tone_l..clicks), inputs (encoder..din), sleeps (sleep_timer..sleep)\n");
}

static void printStatus() {
  con("  profile %s, board %s, vol %u %% (%.4f FS), LEDs %u, detents %u, rail %s\n", profileName(gSet.profile),
      boardName(gSet.board), gSet.volPct, toneAmp(gSet.volPct), expectedLedCount(), gSet.detents ? gSet.detents : 5,
      railIsOn() ? "ON" : "off");
  uint32_t lo;
  const uint32_t mv = vbatPeakMv(&lo);
  con("  VBAT %lu-%lu mV (20 reads/200 ms)%s; ramp %lu ms @ %lu Hz, brownout %s; uptime %lu ms\n", (unsigned long)lo,
      (unsigned long)mv,
      railIsOn() ? " (rail on)" : cellMissing(mv) ? " = NO CELL (rail tests skipped unless `force`)" : "",
      (unsigned long)gRailCfg.rampMs, (unsigned long)gRailCfg.pwmHz, gRailCfg.boHold ? "held" : "kept on",
      (unsigned long)millis());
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
    if (onProfile(kTests[i]) && !(kTests[i].flags & F_NOALL)) runOne(i);
  gAbort = false;
}

static void manualTone(float hz, uint8_t mask) {
  if (railBlocked()) return;
  railOn(true);
  audioSilenceMs(200);
  audioSetTone(hz, mask, toneAmp(gSet.volPct));
  con("  %.0f Hz on %s at %u %% -- Enter stops\n", hz, mask == 1 ? "L" : mask == 2 ? "R" : "L+R", gSet.volPct);
  char l[8];
  waitLine(l, sizeof l, 0, audioToneChunk);
  audioSetTone(0, 3, 0);
  railOff();
}

static void handleCommand(const char *line);

// 1.2.0: `force` arms the no-cell override for the NEXT command only;
// `force <command>` arms it and runs that command.
static void handleLine(const char *line) {
  char masked[160];
  while (*line == ' ' || *line == '\t') line++;
  bool forced = false;
  if (!strncasecmp(line, "force", 5) && (line[5] == 0 || line[5] == ' ' || line[5] == '\t')) {
    line += 5;
    while (*line == ' ' || *line == '\t') line++;
    forced = true;
  }
  con("> %s%s\n", forced ? (*line ? "force " : "force") : "", maskSecrets(line, masked, sizeof masked));
  if (forced) {
    gForce = true;
    if (!*line) {
      con("  force armed: the next command runs its rail tests even with no cell (they may reset the board)\n");
      return;   // stays armed for the next line
    }
  }
  sGuardWarned = false;
  handleCommand(line);
  gForce = false;
}

static void handleCommand(const char *line) {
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
  else if (!strcasecmp(c, "bp") || !strcasecmp(c, "vccsw")) backpowerDiag();
  else if (!strcasecmp(c, "reboot")) { railOff(); Serial.flush(); ESP.restart(); }
  else if (!strcasecmp(c, "profile") && n > 1) {
    if (!strcasecmp(tok[1], "tl") || !strcasecmp(tok[1], "talelight")) gSet.profile = PROF_TALELIGHT;
    else if (!strcasecmp(tok[1], "tc") || !strcasecmp(tok[1], "talkieclockie")) gSet.profile = PROF_TALKIECLOCKIE;
    else { con("  profile tl|tc\n"); return; }
    settingsSave();
    con("  profile %s (LEDs %u)\n", profileName(gSet.profile), expectedLedCount());
  } else if (!strcasecmp(c, "board") && n > 1) {
    uint8_t b;
    if (!parseBoard(tok[1], &b)) { con("  board v3|v4|v4.1|v4.2|v4.3|v4.4|v4.5\n"); return; }
    gSet.board = b;
    settingsSave();
    con("  board %s\n", boardName(b));
    printBoardNotes();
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
    if (!strcasecmp(tok[1], "on")) {
      long ms = 0;
      if (n > 2 && (!parseInt(tok[2], &ms) || ms < 1 || ms > 10000)) { con("  usage: rail on [1-10000 ms]\n"); return; }
      if (!railBlocked()) railOn(true, (uint32_t)ms);
    } else if (!strcasecmp(tok[1], "off")) railOff();
    else if (!strcasecmp(tok[1], "pulse") && n > 2) {
      long us, cnt = 1, gap = 100;
      if (!parseInt(tok[2], &us) || us < 1 || us > 100000 || (n > 3 && (!parseInt(tok[3], &cnt) || cnt < 1 || cnt > 1000)) ||
          (n > 4 && (!parseInt(tok[4], &gap) || gap < 0 || gap > 10000))) {
        con("  usage: rail pulse <1-100000 us> [count 1-1000] [gap 0-10000 ms]\n");
        return;
      }
      if (!railBlocked()) railPulse((uint32_t)us, (uint32_t)cnt, (uint32_t)gap);
    } else if (!strcasecmp(tok[1], "vcc") || !strcasecmp(tok[1], "vbat")) {
      con("  not possible on this board: Q2 (VBAT->VBAT_SW) and Q3 (3V3->VCC_SW) share one gate net (Q1 collector,\n"
          "  R2 10K to VBAT) driven by the one POWER_CTRL pin. Unplug modules to split the loads instead.\n");
    }
    else con("  usage: rail on [ms]|off|pulse <us> [count] [gap ms]\n");
  } else if (!strcasecmp(c, "ramp") && n > 1 && parseInt(tok[1], &v) && v >= 0 && v <= 10000) {
    gRailCfg.rampMs = (uint32_t)v;
    con(v ? "  soft-start ramp %ld ms (RAM only; default %lu = TalkieClockie 1.9.90, TaleLight 150)\n"
          : "  ramp %ld = HARD switch-on (default %lu)\n",
        v, (unsigned long)kRailRampMsDefault);
  } else if (!strcasecmp(c, "railhz") && n > 1 && parseInt(tok[1], &v) && v >= 100 && v <= 40000) {
    gRailCfg.pwmHz = (uint32_t)v;
    con("  ramp PWM %ld Hz (RAM only; product default %lu)\n", v, (unsigned long)kRailPwmHzDefault);
  } else if (!strcasecmp(c, "bo") && n > 1 && (!strcasecmp(tok[1], "hold") || !strcasecmp(tok[1], "keep"))) {
    gRailCfg.boHold = !strcasecmp(tok[1], "hold");
    con(gRailCfg.boHold ? "  brownout detector held off from ramp start to +1500 ms after fully on (product)\n"
                        : "  brownout detector left ON during the ramp (experiment)\n");
  } else if (!strcasecmp(c, "tone") && n > 1 && parseInt(tok[1], &v) && v >= 20 && v <= 20000) {
    uint8_t m = 3;
    if (n > 2) m = !strcasecmp(tok[2], "l") ? 1 : !strcasecmp(tok[2], "r") ? 2 : 3;
    manualTone((float)v, m);
  } else if (!strcasecmp(c, "audio")) runGroup(findTest("tone_l"), findTest("clicks"));
  else if (!strcasecmp(c, "inputs")) runGroup(findTest("encoder"), findTest("din"));
  // 1.4.0: `sleep` is now the dual-source test; the group is `sleeps` (F_NOALL members skipped there too)
  else if (!strcasecmp(c, "sleeps")) runGroup(findTest("sleep_timer"), findTest("sleep"));
  else if (!strcasecmp(c, "prot") && n > 1) {
    if (!protCommand(tok[1], n > 2 ? tok[2] : nullptr)) con("  usage: prot [g1 | g2 [min] | g2rail [n] | cut | off | clear]\n");
  }
  else {
    static const char *const kUsage[][2] = {
        {"vol", "vol <0-100>"},          {"detents", "detents <1-30>"},
        {"ramp", "ramp <0-10000 ms>"},   {"railhz", "railhz <100-40000>"}, {"bo", "bo hold|keep"},
        {"tone", "tone <20-20000> [l|r|lr]"}, {"profile", "profile tl|tc"}, {"board", "board v3|v4|v4.1|v4.2|v4.3|v4.4|v4.5"},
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
  // 1.3.0, v4.5: GPIO15 (USB sense) leaves reset with its MTDO pull-up on; drop it at once (input, no pull).
  if (revHasUsbSense(gSet.board)) pinMode(PIN_USB_SENSE, INPUT);
  con("\n\nsoundapp hardware test firmware %s (built %s %s)\n", HWTEST_VERSION, __DATE__, __TIME__);
  con("profile %s, board %s -- wake cause %d, reset reason %d\n", profileName(gSet.profile), boardName(gSet.board),
      (int)cause, (int)esp_reset_reason());
  if (!sBoardStored)
    con("board %s is the 1.4.0 DEFAULT (no revision stored on this board): type `board v4.2` (etc.) for an older board.\n",
        boardName(gSet.board));
  protBoot();   // 1.4.0: an armed protection logger (G1 boot count, a G2 run that lost power, the cut log)
  if (gRun.pendingTest != kNoTest) {   // a sleep test in flight (a reset reports FAIL)
    sleepFinishPending();
    railOff();
  }
  usbFinishPending(findTest("usb"));   // 1.3.0: a `usb` cell-only check finished before a reset
  if (gRun.mode != RUN_NONE && cause != ESP_SLEEP_WAKEUP_UNDEFINED) {
    con("continuing `all` at test %u/%u\n", gRun.nextIdx + 1, kNumTests);
    runAll();
  } else {
    gRun.mode = RUN_NONE;
    const uint32_t mv = vbatPeakMv();
    if (cellMissing(mv)) noCellWarning(mv);
    con("Type `help` for the command list, `all` to test everything.\n");
  }
}

void loop() {
  static char line[160];
  if (lineReady(line, sizeof line)) {
    handleLine(line);
    memset(line, 0, sizeof line);
  }
  protPoll();   // 1.4.0: the `prot cut` VBAT logger (no-op unless armed)
  delay(5);
}
