#pragma once
#include <Arduino.h>
#include "constants.h"

// audio_util — MP3 playback via exmachina-common-audio-util's v2.2.0
// background-task Helix decode path (audioTask*), replacing TaleLight's old
// bespoke ES8311/TCA9555 bring-up + hand-written Helix decode task entirely.
//
// This project has NO I2C codec and NO GPIO expander at all (PAM8403 amp +
// PCM5102-style I2S DAC straight off the ESP32's I2S peripheral -- see
// constants.h's AUDIO_SW_PIN comment) -- there is nothing left to "bring
// up" the way _ensureAudio()/_configCodec()/_paSet() did on the old
// hardware. The new common_audio_util's audioTaskSetup()/audioTaskPlaySdFile()/
// audioTaskJog()/audioTaskPositionSec()/audioTaskDurationSec()/
// audioTaskStopSavePosition()/audioTaskLoopTick()/audioTaskPowerDown() were
// read directly from the real, current common_audio_util.h (not assumed
// from a prompt) and cover every behaviour TaleLight's old audio_util.cpp
// hand-rolled: Helix decode on a FreeRTOS task, byte-seek jog via CBR byte
// rate, fade-in after start/seek. This project calls those task functions
// directly and does its own MP3 decoding NOWHERE -- no #include of
// mp3dec.h, no direct arduino-libhelix usage -- so arduino-libhelix is
// deliberately NOT listed in this project's own platformio.ini; it is
// common_audio_util's own transitive dependency, declared in that
// library's library.json, not this project's.
void setupAudio();

// Playback volume from the server config (0-100%).
void audioSetVolumePct(uint8_t pct);

// 3.7.55: the board's amplifier gain (admin setting "Amplifier gain", see
// amp_gain.h): amp13 = AudioApp 4.4+ (13 dB) -> the digital gain ceiling is
// AUDIO_MAX_GAIN x 2.321 (clamped to full scale), else AUDIO_MAX_GAIN.
// Applied at once, also mid-tale (the current volume is re-applied under the
// new ceiling); no restart. Safe before or after the audio task is configured.
void audioSetAmpGain13(bool amp13);
float audioGainCeiling();   // the ceiling in effect (for logs)

// Play a file from SD, starting startSec seconds in (0 = from the beginning).
bool playAudioFromFile(const char* path, uint32_t startSec = 0);

// Stop playback. Returns the position (seconds) reached, for resume.
uint32_t stopAudioSavePosition();

// Seek +/-sec from the current position while playing.
void jogAudio(int sec);

uint32_t audioPositionSec();   // current position (seconds)
uint32_t audioDurationSec();   // duration estimate (CBR; 0 when unknown)

// Call every loop iteration while playing. Returns false once playback ended.
bool loopAudio();

// Force the amp off -- belt and braces before deep sleep.
void audioPowerDown();

// Stops playback and frees the I2S driver + MP3 decoder heap (see
// common_audio_util's audioTaskRelease()). Playback brings them back lazily.
// Used right before an OTA download.
void releaseAudio();
// 3.7.13: after a sync released the I2S/decoder buffers (see main.cpp
// pollAndSync()), bring them back on the clean post-sync heap -- only if
// setupAudio() already ran this wake (otherwise the next setupAudio() does it).
void rewarmAudio();

// 3.7.44: the audio side of the peripheral rail sequence (rail_seq.h; called
// only by rail_power.cpp).
//  - audioSilenceStart(): right after every rail switch-on -- the I2S driver
//    alone (common_audio_util v2.2.5 audioTaskI2sBegin()): clocks running,
//    DMA ring zeroed (calloc + i2s_zero_dma_buffer, tx_desc_auto_clear), so
//    the DAC streams continuous silence from the moment the rail is fully on.
//    Costs the DMA ring, I2S_DMA_BUF_COUNT * I2S_DMA_BUF_LEN * 4 = 32 KB of
//    internal heap (8 x 4092 B: the legacy driver caps a buffer at 4092 B,
//    1023 frames; + the small driver object/queue), from rail-on instead
//    of from setupAudio(). The Helix decoder (~23 KB) is NOT allocated here:
//    it still comes with setupAudio()'s warmup or the first play. A sync
//    still releases both (releaseAudio()) for its TLS heap.
//  - audioFadeStopForRailOff(): a running tale fades to zero (v2.2.5
//    audioTaskStopFade()) instead of being cut.
//  - audioI2sStop(): uninstall the driver (BCK/LRCK stop) + free the decoder.
// The 3.7.15 quiet-down (zeros, uninstall, quiet) that audioQuietForRailOff()
// did before the sleep's railOff() is now part of railOff() itself.
bool audioSilenceStart();
bool audioI2sMaybeOn();
bool audioTaleRunning();
void audioFadeStopForRailOff(uint32_t fadeMs);
void audioI2sStop();
// 3.7.26: setupAudio() ran and the I2S driver is (probably) installed -- the
// state the light runs in while awake; touch calibrations count only in this
// state. 3.7.44: I2S alone (rail-on silence) is not the run state.
bool audioWarm();
