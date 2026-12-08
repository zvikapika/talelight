#pragma once
// Shared declarations of the soundapp hardware test firmware.
#include <Arduino.h>
#include "board_pins.h"
#include "hwtest_logic.h"

#ifndef HWTEST_VERSION
#define HWTEST_VERSION "dev"
#endif

// ── Profiles + settings (NVS namespace "hwtest") ───────────────────────────
enum Profile : uint8_t { PROF_TALELIGHT = 0, PROF_TALKIECLOCKIE = 1 };
// BoardRev (v3 .. v4.5) lives in hwtest_logic.h since 1.3.0 (host-tested rules).

struct Settings {
  uint8_t profile;     // Profile
  uint8_t board;       // BoardRev
  uint8_t volPct;      // tone level, % of the product's 100 % gain
  uint8_t ledCount;    // expected strip length (0 = not set: drive 64, the most any product has)
  uint8_t detents;     // encoder clicks the operator turns each way
};
extern Settings gSet;
void settingsLoad();
void settingsSave();
const char *profileName(uint8_t p);
const char *boardName(uint8_t b);
bool parseBoard(const char *s, uint8_t *out);
uint8_t expectedLedCount();   // pixels the LED test drives: gSet.ledCount, or 64 when not set (1.1.0)
float profileMaxGain();       // full-scale fraction at 100 % volume

// ── Console (console.cpp) ──────────────────────────────────────────────────
void con(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Non-blocking: true once a full line was typed (CR/LF), copied to buf.
bool lineReady(char *buf, size_t len);
// Waits for a line, calling poll() in between (nullptr = none). false on timeout.
bool waitLine(char *buf, size_t len, uint32_t timeoutMs, void (*poll)() = nullptr);
// y/n question; Enter (empty line) = skip, q = abort the running `all`.
// The question is printed with "[y/n, Enter=skip]". poll() runs while waiting.
hwt::Answer askYN(const char *question, void (*poll)() = nullptr, uint32_t timeoutMs = 120000);
// Number; false = skipped (Enter) / timeout / q.
bool askNumber(const char *question, long *out, void (*poll)() = nullptr, uint32_t timeoutMs = 120000);
// Non-blocking during an operator action: true if Enter (any line) was typed.
bool skipRequested();
extern bool gAbort;   // set by 'q' at any prompt; the `all` runner stops

// ── Results (main.cpp) ──────────────────────────────────────────────────────
// Records the running test's result (kept in RTC memory: survives the deep
// sleep tests) and prints "  => PASS  <value>".
void report(hwt::Status s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
extern bool gAutoOnly;   // `all auto`: no operator present

// ── Rail (hw_rail.cpp) ──────────────────────────────────────────────────────
// Soft start like TalkieClockie 1.9.90 (1.2.2): I2S pins undriven, 75 ms
// 20 kHz PWM ramp (75 steps x 1 ms; TaleLight: 150 ms), brownout detector
// held off for ramp + 1.5 s after
// fully on, then (i2sSilence) I2S zeros started at once, first LED frame at
// +20 ms. rampMs 0 = gRailCfg.rampMs.
static const uint32_t kRailRampMsDefault = 75;      // TalkieClockie 1.9.90 RAIL_ON_RAMP_MS (<= 1.2.1: 150)
static const uint32_t kRailPwmHzDefault = 20000;    // RAIL_PWM_FREQ_HZ
struct RailCfg {        // 1.2.0 experiment knobs, RAM only (a reset restores the defaults)
  uint32_t rampMs;      // `ramp <ms>` (0 = hard switch)
  uint32_t pwmHz;       // `railhz <hz>`
  bool boHold;          // `bo hold|keep`: brownout detector held off around the ramp
};
extern RailCfg gRailCfg;
void railOn(bool i2sSilence = true, uint32_t rampMs = 0);
// Stops I2S after 50 ms of zeros, waits 40 ms, POWER_CTRL LOW 5 ms, then
// INPUT (as deep sleep leaves it).
void railOff();
bool railIsOn();
// For the click A/B test: rail on without starting I2S / cut without the
// audio quiet-down.
void railOnRaw();
void railCutRaw();
// 1.2.1 bisect aid: `count` single on-pulses of POWER_CTRL, `us` each (no
// PWM, no ramp), `gapMs` apart, then LOW 5 ms and released. A short on
// VCC_SW/VBAT_SW would hurt at any width; an inrush/load problem only above
// some width. Rail must be off. Q2 (VBAT->VBAT_SW) and Q3 (3V3->VCC_SW) share
// ONE gate net (Q1 collector, R2 to VBAT) on v4.2: they can't be pulsed apart.
void railPulse(uint32_t us, uint32_t count, uint32_t gapMs);

// ── No-cell guard (main.cpp, 1.2.0) ─────────────────────────────────────────
// VBAT (rail off) > hwt::kNoCellMv = no 18650 cell: switching the rail drops
// the USB serial link (the D32's CH340 resets; the ESP32 keeps running).
// railBlocked() reads
// VBAT and, with no cell and no `force`, prints the warning and returns true:
// the caller must not switch the rail. Rail already on / `force` armed ->
// false. gForce is armed by `force` and cleared after the next command.
bool railBlocked();
extern bool gForce;
uint32_t readVbatMv(uint32_t *rawOut = nullptr, int *calType = nullptr);   // tests_core.cpp
// Highest (and lowest) of 20 reads over ~200 ms: with no cell the charger
// output is not steady (4.6-4.95 V single reads on the v4.2 bench board).
uint32_t vbatPeakMv(uint32_t *minOut = nullptr);
// 1.2.3: VCC_SW seen through R6 (10K VCC_SW -> SD_MISO = GPIO36, ADC1_CH0).
// Valid while SPI is idle (no SD transfer driving MISO). The 12 dB range
// clips near 3.1 V, so a fully-on rail reads ~3100+.
uint32_t readVccSwMv();
// `bp`: rail-off back-powering of VCC_SW through the I/O pins (tests_core.cpp)
void backpowerDiag();

// ── Audio (hw_audio.cpp): legacy I2S driver on I2S0, 44.1 kHz 16-bit ───────
bool audioBegin();          // install + zeros (no-op if running)
void audioEnd();            // uninstall (clocks stop)
bool audioRunning();
void audioSilenceMs(uint32_t ms);
// Channel mask: 1 = left, 2 = right, 3 = both. amp = full-scale fraction.
void audioSetTone(float hz, uint8_t chMask, float amp);
void audioToneChunk();      // write ~5.8 ms of the current tone (blocking on DMA)
float toneAmp(uint8_t volPct);   // profileMaxGain() * volPct / 100

// ── LEDs (tests_io.cpp) ─────────────────────────────────────────────────────
void ledsOff();

// ── Test entry points ───────────────────────────────────────────────────────
void tChip();
void tBattery();
void tUsb();
// 1.3.0: the `usb` cell-only check keeps its result in NVS ("usbres") until
// it was reported: replugging USB and reopening a serial monitor resets the
// board (DTR/RTS), which reloads RTC memory. Called from setup().
void usbFinishPending(uint8_t usbTestIdx);
// 1.3.0: GPIO15 (ADC2_CH3) in mV, pin left INPUT with no pull; -1 = ADC2 busy.
int readGpio15Mv();
void tRail();
void tI2c();
void tXtal();
void tOled();
void tLeds();
void tSd();
void tSpiffs();
void tToneL();
void tToneR();
void tToneLR();
void tSweep();
void tHiss();
void tVolume();
void tClicks();
void tEncoder();
void tKnobBtn();
void tBackBtn();
void tConfirmBtn();
void tTouch();
void tDin();
void tWifiScan();
void tWifiJoin();
void tSleepTimer();
void tSleepDin();
void tSleepKnob();
void tSleepTouch();
// 1.4.0
void tLevels();   // rail-off GPIO39 / GPIO34 / VCC_SW levels (S1), tests_sleep.cpp
void tSleep();    // deep sleep with ext1 knob + ext0 TTP223 armed together, tests_sleep.cpp
void tMute();     // rail-on sequence timing vs the /MUTE_N RC (VCC_SW on GPIO36), tests_audio.cpp
void tProt();     // battery protection gates G1-G3 (S5), tests_prot.cpp
// `prot <sub>` sub-commands (g1, g2, g2rail, cut, off, clear); false = unknown
bool protCommand(const char *sub, const char *arg);
void protBoot();  // setup(): the armed protection logger's boot hook (G1 count, G2 lost run, cut log)
void protPoll();  // loop(): the cut logger's VBAT sampling
// tests_sleep.cpp: rail off, every pin that could feed VCC_SW parked
void parkPinsRailOff();
// 1.4.0: ADC1 reading in mV (12 dB) of GPIO 32-39; the pin is put back to a plain digital input.
int readAdc1PinMv(uint8_t pin);
uint32_t readVccSwLowMvPub();   // VCC_SW on the 0 dB range (tests_core.cpp readVccSwLowMv)
// LED strip (tests_io.cpp): every pixel up to expectedLedCount() one colour; LED 1 only.
void ledsFill(uint32_t rgb);
void ledsShowFirst(uint32_t rgb);
// Rail-on trace (1.4.0 `mute`): while set, the ramp loop calls `sample` about
// every millisecond; railOn records when POWER_CTRL was fully on and when the
// I2S silence started (esp_timer us).
struct RailTrace {
  void (*sample)();
  int64_t startUs, fullUs, i2sUs;
};
extern RailTrace *gRailTrace;
int64_t railLastOffLowUs();      // esp_timer us when railOff() drove POWER_CTRL LOW
int64_t railLastI2sStopUs();     // esp_timer us when railOff() stopped I2S (0 = it was not running)

// Wi-Fi credentials typed with `wifi <ssid> <pass>`: RAM only, never printed.
void wifiSetCreds(const char *ssid, const char *pass);
bool wifiHaveCreds();

// ── Deep-sleep tests (tests_sleep.cpp) ─────────────────────────────────────
enum SleepKind : uint8_t { SLEEP_NONE = 0, SLEEP_TIMER, SLEEP_DIN, SLEEP_KNOB, SLEEP_TOUCH, SLEEP_DUAL };

// Run state in RTC slow memory: survives deep sleep (not a reset/power cut),
// so `all` continues after the sleep tests and the summary keeps every result.
enum RunMode : uint8_t { RUN_NONE = 0, RUN_ALL = 1, RUN_AUTO = 2 };
static const uint32_t kRunMagic = 0x48575432;   // "HWT2" (1.4.0: layout changed)
static const int kMaxResults = 36;
static const uint8_t kNoTest = 0xFF;
struct RunState {
  uint32_t magic;
  uint8_t mode;          // RunMode of the `all` in progress
  uint8_t nextIdx;       // next test-table index for `all`
  uint8_t pendingTest;   // test-table index of a sleep test in flight
  uint8_t sleepKind;     // SleepKind
  int64_t sleepStartMs;  // gettimeofday() ms at sleep entry (RTC keeps time)
  uint32_t sleepTimerMs; // armed timer (the expected wake / the fallback)
  // 1.4.0 `sleep`: rounds 0 quiet / 1 knob / 2 TTP223 (WakeExpect), one deep sleep each
  uint8_t dualRound;     // round in flight
  uint8_t dualTodo;      // bit per round still to run
  uint8_t dualArmed;     // bit 0 ext0 (GPIO34) armed, bit 1 ext1 (GPIO39) armed
  uint8_t dualSt[3];     // Status per round (ST_NONE = not run)
  char dualTxt[3][56];
  int nResults;
  hwt::Result results[kMaxResults];
};
extern RunState gRun;
extern uint8_t gCurTest;   // test-table index of the running test
const char *testName(uint8_t idx);
// Saves the pending test in RTC memory, rails off, sleeps. Never returns.
void sleepNow(SleepKind kind, uint64_t timerUs, uint8_t testIdx);
// Called from setup() after a wake: completes the pending test (if any).
void sleepFinishPending();
