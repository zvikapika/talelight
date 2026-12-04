// Audio tests (operator listens). Every tone plays until the question is
// answered. Level: gSet.volPct % of the product's 100 % gain (TaleLight
// 0.1066 / TalkieClockie 0.1333 of full scale), default 40 %.
#include "hwtest.h"
#include <math.h>

using namespace hwt;

static void pollTone() { audioToneChunk(); }

static bool startAudio() {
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
      profileMaxGain());
  sVolT0 = millis();
  Answer a = askYN("Five clearly rising steps, no distortion at the loudest?", pollVolume);
  stopAudio();
  report(ynStatus(a), "5 steps to %.3fFS: %s", profileMaxGain(),
         a == ANS_YES ? "ok" : a == ANS_NO ? "NOT ok" : "skipped");
}

// Rail switching clicks. A = the product sequence (TaleLight 3.7.44):
// 150 ms soft-start ramp, I2S zeros started the moment the rail is fully on
// (~150 ms after POWER_CTRL first goes high), and before the cut: 50 ms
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
