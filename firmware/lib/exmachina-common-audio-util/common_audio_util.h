#pragma once

// audio_util — project-agnostic I2S MP3 playback (earlephilhower/ESP8266Audio).
//
// Sources: SPIFFS file, SD file, PROGMEM blob, and a byte-range slice of an SD
// file (for sentence playback out of a single CBR-encoded MP3).
//
// No LED or app dependencies: audioLoopTick() only reports playback state —
// drive any visual feedback from the caller. Every tunable arrives through
// AudioConfig so pin numbers and sizes stay in each project's constants.h.
//
// Call audioSetup() once before anything else.

#include <Arduino.h>
#include <FS.h>

// ── Setup configuration ───────────────────────────────────────────────────────
// Defaults describe the simplest consumer: SPIFFS whole-file playback, no amp
// pin, heap-allocated decoder, no RAM pre-read. Projects that need the SD /
// range path override the relevant fields.
struct AudioConfig {
  int      bclk = -1;                 // I2S bit clock pin
  int      lrc  = -1;                 // I2S word select pin
  int      dout = -1;                 // I2S data out pin

  int      ampPin          = -1;      // amp-enable pin, driven HIGH in setup; -1 = none
  int      volumePct       = 50;      // initial volume, 0-100
  float    maxGain         = 1.0f;    // gain applied at 100% (library range 0.0-4.0)

  int      dmaBufCount     = 8;       // I2S DMA buffers; 8 ≈ 11 ms at 44.1 kHz
  int      prefillLoops    = 0;       // mp3Gen->loop() calls right after begin()

  uint32_t fileBufferBytes = 0;       // AudioFileSourceBuffer RAM pre-read; 0 = none

  // Caller-owned pool for AudioGeneratorMP3's internal libmad buffers (~17 KB).
  // Supply a static array of AudioGeneratorMP3::preAllocSize() bytes to keep
  // them out of the heap; leave nullptr to let the decoder malloc them.
  uint8_t *preallocPool    = nullptr;
  size_t   preallocSize    = 0;
};

void audioSetup(const AudioConfig &cfg);

// ── Playback control ──────────────────────────────────────────────────────────
void audioSetVolume(int pct);       // 0-100, scaled by AudioConfig::maxGain
void audioAmpEnable(bool on);       // drive the amp-enable pin, if one was configured
void audioStop();                   // stop and release the per-play source objects
bool audioIsPlaying();

// Pumps the decoder; call every loop while playing. Returns true while playing,
// false once the source is exhausted or a byte range has finished.
bool audioLoopTick();

// ── Sources ───────────────────────────────────────────────────────────────────
bool audioPlaySpiffsFile(const char *path);
bool audioPlaySdFile(const char *path);

// Any Arduino fs::FS -- SD_MMC (4-bit SDIO, see exmachina-common-sd-mmc-util),
// LittleFS, or anything else that implements the interface. Distinct from
// audioPlaySdFile because SD_MMC and SD.h are different ESP32 peripherals;
// AudioFileSourceSD is hardcoded to the latter, so it cannot serve SD_MMC
// callers no matter what pins/config are passed to it.
bool audioPlayFsFile(fs::FS &fs, const char *path);

bool audioPlayProgmem(const uint8_t *data, uint32_t len);

// Play [startMs..endMs] of an SD MP3. Requires a constant-bitrate encode: the
// byte offset is estimated as startMs * bytesPerMs (e.g. 8 for 64 kbps), past
// any ID3v2 tag. The decoder resyncs to the next frame boundary, so the audible
// artefact is at most one frame (~26 ms at 38.4 frames/s) of silence at the
// start. earlyStopMs trims the stop timer to hide the decoder's read-ahead.
bool audioPlaySdRange(const char *path, uint32_t startMs, uint32_t endMs,
                      uint32_t bytesPerMs, uint32_t earlyStopMs = 0);

// Play a sine-wave test tone directly to I2S (no file/generator needed).
void audioTestTone(int freqHz, int durationMs);

// ── Background task playback (additive, v2.2.0) ─────────────────────────────
//
// The API above pumps ESP8266Audio's AudioGeneratorMP3 synchronously from
// audioLoopTick() -- fine for uninterrupted playback, but ESP8266Audio's MP3
// decoder does not support a clean mid-stream seek, so anything needing
// jog/seek-while-playing (TaleLight-nextgen's track scrubbing) can't be built
// on it. This second, entirely separate playback path is additive: it uses
// its own Helix MP3 decoder (arduino-libhelix) on a dedicated FreeRTOS task
// doing raw legacy-i2s-driver writes -- the same architecture TaleLight's
// bespoke audio_util.cpp already proved out (Helix decode task + jog via
// byte-seek on the CBR byte rate + fade-in after seek to hide the
// discontinuity). Existing consumers (StoryBox, TalkieClockie) are pinned to
// tags before this path existed and never call any of these functions, so
// none of the below changes their behavior even after a version bump.
//
// Call audioTaskSetup() once (separately from audioSetup() -- the two paths
// do NOT share I2S state; do not call both against the same I2S port in the
// same build). Every size/pin/timing tunable arrives through
// AudioTaskConfig, mirroring AudioConfig's pattern.
struct AudioTaskConfig {
  int      bclk = -1;
  int      lrc  = -1;
  int      dout = -1;
  int      mclk = -1;               // -1 = not used (most boards don't need it)

  uint32_t sampleRate     = 44100;   // initial I2S clock; reprogrammed per-file
                                     // from the MP3's own frame header
  int      dmaBufCount    = 16;
  int      dmaBufLen      = 1024;

  uint32_t fadeFrames     = 4096;    // fade-in length after start/seek, in PCM
                                     // frames -- hides the seek discontinuity
                                     // (TaleLight's AUDIO_FADE_FRAMES default)

  int      taskStackBytes = 16384;
  int      taskPriority   = 5;
  int      taskCoreId     = 0;

  int      ampPin         = -1;      // amp-enable pin, driven around playback;
                                     // -1 = none (amp always powered, or the
                                     // caller drives it itself e.g. via
                                     // PERIPHERAL_POWER_PIN)
  uint32_t ampSettleMs    = 50;      // delay after toggling ampPin, either
                                     // direction -- covers relay/pop settle

  // Ceiling applied at 100% volume, mirroring AudioConfig::maxGain's role
  // on the ESP8266Audio path (added in v2.2.1) -- the task path scales PCM
  // directly rather than calling AudioOutput::SetGain(), so it never had
  // an equivalent headroom knob until now. 1.0 = task path's original
  // behaviour (100% UI volume = unattenuated PCM, _taskVolFactor's full
  // unity value; Q12 = 4096 since v2.2.4) -- existing consumers pinned before this field
  // existed get that same 1.0 default, so this change alone does not
  // silently change their volume. Lower it (e.g. 0.1333, matching
  // TalkieClockie's own AUDIO_MAX_GAIN on the OTHER playback path) if
  // 100% UI volume is too loud on your hardware/speaker at unity gain.
  float    maxGainTask    = 1.0f;
};

void audioTaskSetup(const AudioTaskConfig &cfg);

// Volume for the task-based path (0-100). Separate from audioSetVolume()
// since the two decode paths don't share output state.
void audioTaskSetVolumePct(uint8_t pct);

// Start playing `path` on `fs` from `startSec` seconds in (0 = beginning).
// If something is already playing, it is stopped first (equivalent to
// calling audioTaskStopSavePosition() and discarding the returned position).
// Requires a constant-bitrate MP3 (position/duration/jog math is CBR-based,
// same assumption ESP8266Audio's range-play API already makes elsewhere in
// this library).
bool audioTaskPlayFsFile(fs::FS &fs, const char *path, uint32_t startSec = 0);
bool audioTaskPlaySdFile(const char *path, uint32_t startSec = 0);   // SD.h convenience wrapper

// Stop playback and return the position (seconds) reached, so the caller can
// persist it and resume later via audioTaskPlay*FsFile(..., startSec=pos).
uint32_t audioTaskStopSavePosition();

// Seek by +/-sec from wherever playback currently is. No-op if not playing.
void audioTaskJog(int sec);

uint32_t audioTaskPositionSec();   // current position (seconds)
uint32_t audioTaskDurationSec();   // duration estimate (CBR; 0 when unknown)

bool audioTaskIsPlaying();

// Call every loop iteration while playing. Returns false once playback ended
// naturally (end of file) -- mirrors audioLoopTick()'s return contract, but
// for the background-task path there is no decoding to pump here; this only
// notices end-of-playback and (if an ampPin was configured) cuts the amp at
// that moment, same as ESP8266Audio path's audioLoopTick() calling
// audioStop() on exhaustion.
bool audioTaskLoopTick();

// Force the amp (if configured) off -- belt and braces before deep sleep,
// mirrors TaleLight's audioPowerDown().
void audioTaskPowerDown();

// Eagerly brings up I2S + the Helix decoder right now, instead of waiting
// for the first audioTaskPlay*File() call to do it lazily. Idempotent --
// a no-op returning true immediately once already brought up this wake.
//
// Why this exists: bring-up allocates a large one-time block (I2S DMA
// buffers sized off AudioTaskConfig::dmaBufCount/dmaBufLen, plus the Helix
// decoder's own state) that xTaskCreatePinnedToCore()'s own stack
// allocation then has to compete against. On a board with NO PSRAM, that
// competition is with the SAME internal heap pool WiFi/TLS/JSON/download
// churn during a sync also fragments -- calling this proactively BEFORE
// that churn runs (e.g. right after WiFi connects, before the sync's own
// HTTP/JSON/SD-download work) lets the one big contiguous allocation
// happen while the heap is at its cleanest, rather than lazily on the
// first post-sync playback attempt when fragmentation is already worst.
// See TaleLight-nextgen's own investigation of intermittent
// "task create failed" playback failures for the motivating real-device
// case (confirmed via heap_caps_get_largest_free_block logging).
//
// Returns false if the I2S driver install or decoder init failed (also
// logged via DBGLN either way, same as a lazy bring-up failure would be).
bool audioTaskWarmup();

// The inverse of audioTaskWarmup(): stops any playback, then uninstalls the
// I2S driver (frees its DMA buffers: dmaBufCount * dmaBufLen * 4 bytes) and
// frees the Helix decoder, returning that internal heap. Safe to call when
// nothing was brought up. The next audioTaskWarmup() / audioTaskPlay*File()
// brings everything back lazily from the stored AudioTaskConfig, so playback
// keeps working afterwards. Use before a heap-hungry one-off such as an OTA
// download on a board without PSRAM. (v2.2.3)
void audioTaskRelease();

// v2.2.5: start ONLY the I2S half of the bring-up now -- driver installed on
// the configured pins (audioTaskSetup() first), DMA ring zeroed, clocks
// running, continuous silence (tx_desc_auto_clear). The Helix decoder is
// NOT allocated: audioTaskWarmup() or the first audioTaskPlay*File() still
// brings it up lazily. For boards whose DAC must see its clocks soon after
// its supply comes up (a hardware mute that releases on a timer). Idempotent.
// Costs dmaBufCount * dmaBufLen * 4 bytes of internal heap (DMA ring) plus
// the driver object; audioTaskRelease() frees it again.
bool audioTaskI2sBegin();
bool audioTaskI2sReady();   // v2.2.5: I2S driver installed (clocks running)

// v2.2.5: stop playback with a linear fade to zero over fadeMs, then let the
// DMA ring play out (the faded tail is heard, not cut) before the task ends
// and the ring is zeroed. Blocks for about fadeMs + the ring's length
// (dmaBufCount * dmaBufLen frames; 8 x 1024 at 44.1 kHz = 186 ms), with a
// timeout that falls back to a plain stop. The I2S driver stays installed,
// streaming zeros. Returns the position like audioTaskStopSavePosition()
// (taken when the fade starts). No-op returning the position when idle.
uint32_t audioTaskStopFade(uint32_t fadeMs);

