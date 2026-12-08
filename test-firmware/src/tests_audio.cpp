// Audio tests (operator listens). Every tone plays until the question is
// answered. Level: gSet.volPct % of the product's 100 % gain (TaleLight
// 0.1066 / TalkieClockie 0.1333 of full scale), default 40 %.
#include "hwtest.h"
#include <math.h>
#include <driver/adc.h>
#include <esp_adc_cal.h>
#include <esp_timer.h>
#include <initializer_list>

using namespace hwt;

static void pollTone() { audioToneChunk(); }

static bool startAudio() {
  // 1.4.0 gain note: what drives the speaker on this revision
  if (revAmpOnBoard(gSet.board))
    con("  board %s: on-board PAM8403 (U4), %u dB%s\n", boardName(gSet.board), revAmpGainDb(gSet.board),
        revAmpGainDb(gSet.board) == 13 ? "; tones x 65/28 (+7.3 dB), as the products with ampGainDb 13" : "");
  else
    con("  board %s: plug-in PAM8403 module (~20 dB)\n", boardName(gSet.board));
  railOn(true);   // I2S silence from rail-on (3.7.44 order)
  if (!audioRunning()) {
    report(ST_FAIL, "I2S driver did not start");
    railOff();
    return false;
  }
  audioSilenceMs(200);   // past the v4.3 mute release (~135 ms)
  return true;
}

static void stopAudio() {
  audioSetTone(0, 3, 0);
  railOff();   // 50 ms zeros, I2S off, 40 ms, POWER_CTRL LOW 5 ms, INPUT
}

static Status ynStatus(Answer a) { return a == ANS_YES ? ST_PASS : a == ANS_NO ? ST_FAIL : ST_SKIP; }

static void toneTest(uint8_t mask, const char *q) {
  if (!startAudio()) return;
  float amp = toneAmp(gSet.volPct);
  audioSetTone(1000, mask, amp);
  con("  1 kHz, %s, level %u %% (%.4f FS)\n", mask == 1 ? "LEFT (J3)" : mask == 2 ? "RIGHT (J4)" : "both", gSet.volPct,
      amp);
  Answer a = askYN(q, pollTone);
  stopAudio();
  report(ynStatus(a), "1kHz %s @%u%%: %s", mask == 1 ? "L" : mask == 2 ? "R" : "L+R", gSet.volPct,
         a == ANS_YES ? "heard ok" : a == ANS_NO ? "NOT ok" : "skipped");
}

void tToneL() { toneTest(1, "Clean 1 kHz tone from the LEFT speaker (J3) only?"); }
void tToneR() { toneTest(2, "Clean 1 kHz tone from the RIGHT speaker (J4) only?"); }
void tToneLR() { toneTest(3, "Clean 1 kHz tone from BOTH speakers (or the one fitted)?"); }

static uint32_t sSweepT0;
static void pollSweep() {
  const float T = 5.0f;
  float t = fmodf((millis() - sSweepT0) / 1000.0f, T + 1.0f);
  audioSetTone(t <= T ? sweepFreq(100, 8000, t, T) : 0, 3, t <= T ? toneAmp(gSet.volPct) : 0);
  audioToneChunk();
}
void tSweep() {
  if (!startAudio()) return;
  con("  sweep 100 Hz -> 8 kHz in 5 s, 1 s pause, repeating\n");
  sSweepT0 = millis();
  Answer a = askYN("Smooth rising sweep, no rattle, buzz or dropouts?", pollSweep);
  stopAudio();
  report(ynStatus(a), "100Hz-8kHz sweep: %s", a == ANS_YES ? "ok" : a == ANS_NO ? "NOT ok" : "skipped");
}

static void pollSilence() { audioSilenceMs(6); }
void tHiss() {
  if (!startAudio()) return;
  con("  I2S running, all samples zero (DAC and amp un-muted)\n");
  Answer a = askYN("Ear close to the speaker: any hiss, hum or whine? (y = noise heard)", pollSilence);
  stopAudio();
  Status s = a == ANS_YES ? ST_FAIL : a == ANS_NO ? ST_PASS : ST_SKIP;
  report(s, "silence: %s", a == ANS_YES ? "NOISE heard" : a == ANS_NO ? "quiet" : "skipped");
}

static const uint8_t kSteps[] = {10, 25, 50, 75, 100};
static uint32_t sVolT0;
static void pollVolume() {
  uint32_t ms = (millis() - sVolT0) % 6000;   // 5 x 1 s + 1 s pause
  uint32_t i = ms / 1000;
  static uint32_t last = 99;
  if (i < 5) {
    audioSetTone(1000, 3, toneAmp(kSteps[i]));
    if (i != last) con("[%u%%]", kSteps[i]);
  } else {
    audioSetTone(0, 3, 0);
  }
  last = i;
  audioToneChunk();
}
void tVolume() {
  if (!startAudio()) return;
  con("  1 kHz at 10/25/50/75/100 %% of the product's max gain (100 %% = %.4f FS), 1 s each, repeating\n",
      toneAmp(100));
  sVolT0 = millis();
  Answer a = askYN("Five clearly rising steps, no distortion at the loudest?", pollVolume);
  stopAudio();
  report(ynStatus(a), "5 steps to %.3fFS (%udB amp): %s", toneAmp(100), revAmpGainDb(gSet.board),
         a == ANS_YES ? "ok" : a == ANS_NO ? "NOT ok" : "skipped");
}

// Rail switching clicks. A = the product sequence (TaleLight 3.7.44):
// soft-start ramp (`ramp`, default 75 ms since 1.2.2), I2S zeros started the
// moment the rail is fully on, and before the cut: 50 ms
// zeros, I2S off, 40 ms, POWER_CTRL LOW 5 ms, released. B = no sequencing:
// I2S started 500 ms late, rail released while I2S still clocks.
static void clickCycles(bool sequenced) {
  for (int i = 0; i < 3 && !gAbort; i++) {
    con("     cycle %d: rail on", i + 1);
    if (sequenced) {
      railOn(true);
    } else {
      railOnRaw();
      delay(500);
      audioBegin();
    }
    uint32_t t0 = millis();
    while (millis() - t0 < 1000) audioSilenceMs(10);
    con(" ... off\n");
    if (sequenced) {
      railOff();
    } else {
      railCutRaw();
      t0 = millis();
      while (millis() - t0 < 200) audioSilenceMs(10);
      audioEnd();
    }
    delay(1000);
    if (skipRequested()) break;
  }
}

void tClicks() {
  if (gAutoOnly) { report(ST_SKIP, "needs an operator"); return; }
  railOff();
  delay(500);
  bool v43 = gSet.board >= REV_V43;
  con("  Board %s: %s\n", boardName(gSet.board),
      v43 ? "on-board PAM8403 + /MUTE_N: sequence A must be click-free"
          : "no mute network: clicks on the rail edges are expected (INFO only)");
  con("  Sequence A (product 3.7.44 order), 3 on/off cycles:\n");
  clickCycles(true);
  Answer a = gAbort ? ANS_SKIP : askYN("Sequence A: any click or pop at rail on or off? (y = click heard)");
  con("  Sequence B (no audio sequencing, reference), 3 on/off cycles:\n");
  Answer b = gAbort ? ANS_SKIP : (clickCycles(false), askYN("Sequence B: any click or pop? (y = click heard)"));
  railOff();
  Status s;
  if (a == ANS_SKIP) s = ST_SKIP;
  else if (a == ANS_NO) s = ST_PASS;
  else s = v43 ? ST_FAIL : ST_INFO;
  report(s, "%s: A %s, B %s", boardName(gSet.board),
         a == ANS_YES ? "CLICKS" : a == ANS_NO ? "quiet" : "-", b == ANS_YES ? "clicks" : b == ANS_NO ? "quiet" : "-");
}

// ── `mute` (1.4.0): rail-on/off sequence timing vs the /MUTE_N RC ──────────
// What the MCU can measure: VCC_SW through R6 on GPIO36 (ADC1_CH0), sampled
// about every ms during the soft-start ramp and after it, and the times the
// firmware itself drove POWER_CTRL and started/stopped I2S. /MUTE_N (TP7) and
// XSMT (TP8) have no GPIO: scope them for the real RC timing (v4.4 B8).
static const int kMuteMax = 700;
static int64_t sMuteT[kMuteMax];
static uint16_t sMuteMv[kMuteMax];
static int sMuteN = 0;
static esp_adc_cal_characteristics_t sMuteCal;
static void muteSample() {
  if (sMuteN >= kMuteMax) return;
  const int r = adc1_get_raw(ADC1_CHANNEL_0);   // one read, ~40 us
  sMuteT[sMuteN] = esp_timer_get_time();
  sMuteMv[sMuteN] = (uint16_t)(r > 0 ? esp_adc_cal_raw_to_voltage((uint32_t)r, &sMuteCal) : 0);
  sMuteN++;
}

void tMute() {
  railOff();
  delay(revPullupsOnVccSw(gSet.board) ? 1500 : 500);   // VCC_SW down first
  adc1_config_width(ADC_WIDTH_BIT_12);
  adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_12);
  esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &sMuteCal);
  sMuteN = 0;
  RailTrace tr = {muteSample, 0, 0, 0};
  gRailTrace = &tr;
  muteSample();
  railOn(true);   // the product sequence: ramp, then I2S silence at once
  gRailTrace = nullptr;
  const uint32_t t0 = millis();
  while (millis() - t0 < 150) {   // keep sampling past the earliest un-mute, I2S zeros running
    audioSilenceMs(1);
    muteSample();
  }
  const int nOn = sMuteN;
  // Off, the product order (railOff): 50 ms zeros, I2S off, 40 ms, POWER_CTRL LOW; VCC_SW sampled right after.
  audioSilenceMs(50);
  audioEnd();
  const int64_t stopUs = esp_timer_get_time();
  delay(40);
  pinMode(PIN_POWER_CTRL, OUTPUT);
  digitalWrite(PIN_POWER_CTRL, LOW);
  const int64_t lowUs = esp_timer_get_time();
  int off1ms = -1, offFirst = -1;
  int32_t offBelow2V = -1;
  while (esp_timer_get_time() - lowUs < 100000 && sMuteN < kMuteMax) {
    muteSample();
    const int64_t dt = sMuteT[sMuteN - 1] - lowUs;
    if (offFirst < 0) offFirst = sMuteMv[sMuteN - 1];
    if (off1ms < 0 && dt >= 1000) off1ms = sMuteMv[sMuteN - 1];
    if (offBelow2V < 0 && sMuteMv[sMuteN - 1] < 2000) offBelow2V = (int32_t)(dt / 1000);
    delayMicroseconds(dt < 3000 ? 100 : 1000);
  }
  railOff();   // releases POWER_CTRL (already LOW), I2S pins undriven
  // Evaluate the rail-on part relative to POWER_CTRL fully on.
  MuteTiming m = {false, 0, -1, (int32_t)((lowUs - stopUs) / 1000), off1ms};
  for (int i = 0; i < nOn; i++)
    if (sMuteMv[i] >= kVccSwUpMv) {
      m.vccUp = true;
      m.vccUpMs = (int32_t)((sMuteT[i] - tr.fullUs) / 1000);
      break;
    }
  if (tr.i2sUs) m.i2sAfterFullMs = (int32_t)((tr.i2sUs - tr.fullUs) / 1000);
  con("  ramp: POWER_CTRL fully on at +%ld ms; %d VCC_SW samples (ms from ramp start):\n",
      (long)((tr.fullUs - tr.startUs) / 1000), nOn);
  for (int at : {0, 10, 25, 50, 75, 100, 150, 200, 250}) {   // ms from ramp start
    for (int i = 0; i < nOn; i++)
      if ((sMuteT[i] - tr.startUs) / 1000 >= at) {
        con("     +%3d ms  VCC_SW %4u mV\n", at, sMuteMv[i]);
        break;
      }
  }
  con("  VCC_SW >= %lu mV: %s; I2S silence started %+ld ms after fully on\n", (unsigned long)kVccSwUpMv,
      m.vccUp ? "yes" : "NEVER", (long)m.i2sAfterFullMs);
  if (m.vccUp) con("     reached at %+ld ms from fully on\n", (long)m.vccUpMs);
  con("  rail off: I2S stopped %ld ms before POWER_CTRL LOW; VCC_SW %d mV at once, %d mV at +1 ms, < 2000 mV at %s%ld ms\n",
      (long)m.stopToLowMs, offFirst, off1ms, offBelow2V < 0 ? ">" : "+", offBelow2V < 0 ? 100L : (long)offBelow2V);
  if (revAmpOnBoard(gSet.board))
    con("  v4.3+ RC: SHDN un-mutes %ld-58 ms after fully on, XSMT later; MUTE_N falls ~0.35 ms after LOW (D1+R22).\n"
        "  Scope TP7 (/MUTE_N), TP8 (XSMT), TP5 (VCC_SW), TP11 (BCK) for the RC itself (v4.4 bench B8).\n",
        (long)kShdnEarliestMs);
  const Verdict v = evalMute(gSet.board, m);
  report(v.status, "%s", v.text);
}
