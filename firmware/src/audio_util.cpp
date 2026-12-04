#include "audio_util.h"
#include "log_util.h"
#include <common_audio_util.h>
#include <SD.h>
#include "amp_gain.h"      // 3.7.55: per-device amp gain -> gain ceiling
#include "touch_sense.h"   // 3.7.26: I2S/playback start/stop moves the touch baseline (F1)

// Tracks the last volume audioSetVolumePct() was told to apply, so
// setupAudio() can re-apply it once the real gain ceiling is configured --
// see setupAudio()'s own comment. Defaults to DEFAULT_VOLUME_PCT, matching
// cfgVolumePct's own compiled-in default in main.cpp for the (rare) case
// setupAudio() runs before main.cpp's own applyDeviceConfig() ever calls
// audioSetVolumePct() at all.
static uint8_t gCurrentVolumePct = DEFAULT_VOLUME_PCT;

// True once setupAudio() has handed common_audio_util the real I2S pins /
// sample rate / gain ceiling this wake (plain static: every deep-sleep wake
// is a fresh boot, so it is false again on each wake -- nothing in RTC).
//
// Why this exists (FW 3.7.7, "no sound after wake from sleep"): the touch-
// wake branch of main.cpp's setup() never called setupAudio(), so on a
// touch wake audioTaskSetup() never ran and common_audio_util's _taskCfg
// kept its compiled-in defaults (bclk/lrc/dout = -1, maxGainTask = 1.0).
// The first play then hit the lib's lazy _taskEnsureAudio(), which happily
// installed the I2S driver with NO pins routed and latched _taskI2sReady --
// so the track "played" (task running, no error) but nothing reached the
// DAC, for the rest of that wake. Cold boot/reset goes through the default
// branch (which does call setupAudio()), hence "a reset fixes it".
// playAudioFromFile() now runs setupAudio() itself if no call site did, so
// no current or future wake path can reach the decoder unconfigured.
static bool gAudioSetupDone = false;
// 3.7.15: the I2S driver may be installed (it is brought up by setupAudio()'s
// warmup, rewarmAudio(), lazily by a play, and since 3.7.44 at every rail
// switch-on by audioSilenceStart()). railOff()'s quiet-down (rail_seq.cpp) only
// spends its ~90 ms when this is set.
static bool gI2sMaybeOn = false;
// 3.7.26: a tale is playing (for the touch state-change notes).
static bool gPlaying = false;

// 3.7.44: the I2S half now starts at every rail switch-on (audioSilenceStart())
// -- also on timer wakes, which never reach setupAudio(). The run state the
// touch calibrations need is still "setupAudio() ran and I2S is up", exactly
// what gI2sMaybeOn alone meant through 3.7.43 (every path that set it ran
// setupAudio() first).
bool audioWarm() { return gAudioSetupDone && gI2sMaybeOn; }
bool audioI2sMaybeOn() { return gI2sMaybeOn; }
bool audioTaleRunning() { return audioTaskIsPlaying(); }

// 3.7.44: hand common_audio_util the real pins / rate / ring / gain ceiling
// (config only, no hardware). Once per wake, from whichever comes first: the
// rail-on silence or setupAudio().
// 3.7.55: the gain ceiling depends on the per-device amp gain setting
// (audioSetAmpGain13()); gAmp13 is set from NVS in setup() and from the card /
// a sync later. A change after configuration re-runs audioTaskSetup() with
// the new ceiling (see audioSetAmpGain13()).
static bool gTaskConfigured = false;
static bool gAmp13 = false;
static AudioTaskConfig gTaskCfg;
static void configureAudioTask() {
  if (gTaskConfigured) return;
  AudioTaskConfig cfg;
  cfg.bclk = I2S_BCLK;
  cfg.lrc  = I2S_LRC;
  cfg.dout = I2S_DOUT;
  cfg.sampleRate  = AUDIO_SAMPLE_RATE;
  cfg.dmaBufCount = I2S_DMA_BUF_COUNT;
  cfg.dmaBufLen   = I2S_DMA_BUF_LEN;
  cfg.fadeFrames  = AUDIO_FADE_FRAMES;
  cfg.ampPin      = AUDIO_SW_PIN;   // -1: no dedicated amp-enable pin on this board
  // headroom ceiling at 100% UI volume (common_audio_util v2.2.1+) -- AUDIO_MAX_GAIN
  // for a 20 dB amp, x 2.321 for a 13 dB one (3.7.55, amp_gain.h)
  cfg.maxGainTask = ampGainCeiling(AUDIO_MAX_GAIN, gAmp13);
  gTaskCfg = cfg;
  audioTaskSetup(cfg);
  gTaskConfigured = true;
}

float audioGainCeiling() { return ampGainCeiling(AUDIO_MAX_GAIN, gAmp13); }

void audioSetAmpGain13(bool amp13) {
  if (amp13 == gAmp13) return;
  gAmp13 = amp13;
  const float ceiling = audioGainCeiling();
  if (gTaskConfigured) {
    // audioTaskSetup() (common_audio_util v2.2.5) only copies the config
    // struct and, with ampPin -1, touches no hardware; maxGainTask is read
    // only by audioTaskSetVolumePct() (this task). Every other field is
    // rewritten with its current value, so a running decode task sees no
    // change. Then the current volume is re-applied under the new ceiling:
    // the next decoded frame plays at the new level.
    gTaskCfg.maxGainTask = ceiling;
    audioTaskSetup(gTaskCfg);
    audioTaskSetVolumePct(gCurrentVolumePct);
  }
  LOGF("[audio] amp gain %u dB -> gain ceiling %.4f (%.1f dBFS peak at 100 %%, Q12 %u)%s\n",
       (unsigned)ampGainDb(amp13), (double)ceiling, (double)ampGainPeakDbfs(ceiling),
       (unsigned)ampGainVolQ12(100, ceiling), gTaskConfigured ? ", applied now" : "");
}

bool audioSilenceStart() {
  configureAudioTask();
  if (audioTaskI2sReady()) { gI2sMaybeOn = true; return true; }
  const uint32_t t0 = micros();
  const bool ok = audioTaskI2sBegin();   // common_audio_util v2.2.5: I2S only, no decoder
  if (ok) gI2sMaybeOn = true;
  LOGF("[audio] I2S silence %s (%lu us); decoder %s\n", ok ? "on" : "FAILED to start",
       (unsigned long)(micros() - t0), gAudioSetupDone ? "follows" : "lazy (setupAudio / first play)");
  LOG_HEAP("after-i2s-silence");
  return ok;
}

void audioFadeStopForRailOff(uint32_t fadeMs) {
  if (!audioTaskIsPlaying()) return;
  uint32_t t0 = millis();
  audioTaskStopFade(fadeMs);   // common_audio_util v2.2.5
  if (gPlaying) { gPlaying = false; touchSenseNoteStateChange(TSTEP_AUDIO_OFF); }
  LOGF("[audio] playback faded out for rail off: %lu ms\n", (unsigned long)(millis() - t0));
}

void audioI2sStop() {
  audioTaskRelease();   // i2s_driver_uninstall (BCK/LRCK stop) + decoder freed
  gI2sMaybeOn = false;
}

// setupAudio() is deliberately NOT called from setup() before WiFi settles --
// mirroring StoryBox/TalkieClockie's own comment on this (I2S clocking during
// WiFiManager's tight portal loop -> audible DMA starvation clicking). 3.7.44:
// the I2S CLOCKS now run from rail-on (audioSilenceStart()), portal included;
// that is safe on this driver config: the ring is zeroed at install and
// tx_desc_auto_clear zeroes each buffer once it has been sent (TX EOF ISR,
// IDF 5.5 i2s_legacy.c), so a starved DMA
// replays zeros (silence), never stale audio. This function now adds the
// gain/volume, the decoder and the run state. Call it once WiFi/the portal
// has resolved, same as StoryBox's main.cpp.
void setupAudio() {
  if (gAudioSetupDone) return;   // idempotent: once per wake is enough
  // 3.7.28: announced before AND after (the I2S bring-up's own step lands
  // inside the blanked window instead of in front of it).
  touchSenseNoteStateChange(TSTEP_AUDIO_ON);
  configureAudioTask();   // 3.7.44: usually done already by the rail-on silence
  gAudioSetupDone = true;
  gI2sMaybeOn = true;
  touchSenseNoteStateChange(TSTEP_AUDIO_ON);
  // main.cpp's setup() runs the lamp-handling block (which calls
  // applyDeviceConfig() -> audioSetVolumePct()) BEFORE this function is
  // ever called on a fresh wake -- at that point common_audio_util's
  // _taskVolFactor was computed against its own DEFAULT maxGainTask
  // (1.0, unattenuated), not the real AUDIO_MAX_GAIN ceiling this call
  // just configured above. Any volume applied earlier this wake is
  // stuck at that wrong, much-louder gain until something re-applies it
  // -- and applyDeviceConfig()'s own dedupe (added to fix a separate LED
  // flicker) now skips the re-apply whenever the value hasn't actually
  // changed, which is the common case (server config unchanged since
  // last sync). Re-apply here, unconditionally, right after the real
  // ceiling is in effect -- every setupAudio() call site is covered by
  // one fix instead of needing to remember this at each call site.
  audioSetVolumePct(gCurrentVolumePct);

  // Force the I2S driver + Helix decoder's one-shot bring-up allocation
  // (common_audio_util v2.2.2+'s audioTaskWarmup(), wrapping the same
  // _taskEnsureAudio() a lazy first playAudioFromFile() call would
  // otherwise trigger) to happen HERE, right after WiFi connects and
  // BEFORE pollAndSync()'s own HTTP/TLS/JSON/SD-download heap churn --
  // not lazily on the first post-sync playback attempt, when that churn
  // (compounded by this board having no PSRAM to absorb any of it) has
  // already fragmented the heap as badly as it's going to get this wake.
  //
  // Real-device investigation (heap_caps_get_largest_free_block logging)
  // confirmed the lazy path's ~64KB+ allocation was landing on a heap
  // with barely more contiguous room than the audio task's own 16KB
  // stack needs immediately after it -- causing intermittent
  // "[audio_task] task create failed" on tracks that had just downloaded
  // successfully. Warming up first means that allocation competes
  // against a clean heap instead of a fragmented one; if it still fails
  // here (logged, not fatal), at least it fails once at boot instead of
  // silently on every later playback attempt this wake.
  if (!audioTaskWarmup()) {
    LOGLN("[audio] warmup failed -- I2S/decoder bring-up will retry lazily on first play");
  }
  LOG_HEAP("after-audio-warmup");   // one-off diagnostic, see log_util.h's LOG_HEAP comment
}

void audioSetVolumePct(uint8_t pct) {
  gCurrentVolumePct = pct;
  audioTaskSetVolumePct(pct);
}

bool playAudioFromFile(const char* path, uint32_t startSec) {
  // Safety net (see gAudioSetupDone's comment): never let the lib's lazy
  // I2S bring-up run against an unconfigured AudioTaskConfig. Playback is
  // only ever started from user input in loop(), never inside the WiFi
  // portal's own loop, so running setupAudio() here respects its
  // "not during the portal" constraint.
  if (!gAudioSetupDone) {
    LOGLN("[audio] setupAudio() had not run this wake -- running it now");
    setupAudio();
  }
  LOG_HEAP("before-play");   // one-off diagnostic, see log_util.h's LOG_HEAP comment
  gI2sMaybeOn = true;
  bool ok = audioTaskPlaySdFile(path, startSec);
  if (ok) { gPlaying = true; touchSenseNoteStateChange(TSTEP_AUDIO_ON); }
  if (!ok) {
    LOGF("Audio: can't play %s\n", path);
    LOG_HEAP("play-failed");
  }
  return ok;
}

uint32_t stopAudioSavePosition() {
  uint32_t pos = audioTaskStopSavePosition();
  if (gPlaying) { gPlaying = false; touchSenseNoteStateChange(TSTEP_AUDIO_OFF); }
  return pos;
}

void jogAudio(int sec) {
  audioTaskJog(sec);
}

uint32_t audioPositionSec() { return audioTaskPositionSec(); }
uint32_t audioDurationSec() { return audioTaskDurationSec(); }

bool loopAudio() {
  bool running = audioTaskLoopTick();
  if (!running && gPlaying) { gPlaying = false; touchSenseNoteStateChange(TSTEP_AUDIO_OFF); }   // tale ended
  return running;
}

void audioPowerDown() {
  audioTaskPowerDown();
  gPlaying = false;
  touchSenseNoteStateChange(TSTEP_AUDIO_OFF);
}

void releaseAudio() {
  audioTaskRelease();   // common_audio_util v2.2.3+
  gI2sMaybeOn = false;
  gPlaying = false;
  touchSenseNoteStateChange(TSTEP_AUDIO_OFF);
}

void rewarmAudio() {
  if (!gAudioSetupDone) return;
  gI2sMaybeOn = true;
  if (!audioTaskWarmup()) LOGLN("[audio] re-warmup after sync failed -- will retry lazily on first play");
  touchSenseNoteStateChange(TSTEP_AUDIO_ON);
  LOG_HEAP("after-audio-rewarm");
}

