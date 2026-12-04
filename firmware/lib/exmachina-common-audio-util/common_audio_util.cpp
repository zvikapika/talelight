#include "common_audio_util.h"
#include "common_util.h"   // DBG/DBGLN/DBGF debug macros
#include <SPIFFS.h>
#include <SD.h>
#include <FS.h>
#include <AudioGeneratorMP3.h>
#include <AudioFileSourceSPIFFS.h>
#include <AudioFileSourceSD.h>
#include <AudioFileSourceFS.h>
#include <AudioFileSourceBuffer.h>
#include <AudioFileSourcePROGMEM.h>
#include <AudioOutputI2S.h>

// ── Internal module state ─────────────────────────────────────────────────────
static AudioConfig             _cfg;

static AudioOutputI2S         *audioOut   = nullptr;
static AudioGeneratorMP3      *mp3Gen     = nullptr;   // allocated once in audioSetup()

// Per-play sources. At most one "raw" source is live at a time; audioSrcBuf, if
// used, wraps it and is what the generator actually reads from.
static AudioFileSourceSPIFFS  *audioSrcSpiffs = nullptr;
static AudioFileSourceSD      *audioSrcSd     = nullptr;
static AudioFileSourceFS      *audioSrcFs     = nullptr;   // any other fs::FS (e.g. SD_MMC)
static AudioFileSourcePROGMEM *audioSrcMem    = nullptr;
static AudioFileSourceBuffer  *audioSrcBuf    = nullptr;   // RAM pre-read wrapper

static bool     _rangeMode  = false;
static uint32_t _rangeEndMs = 0;   // millis() deadline for a byte-range stop

// ID3v2 header detection: cached per path so a file is only probed once. Without
// this offset, startMs*bytesPerMs undershoots the real audio data by headerSize
// bytes, shifting every range seek by headerSize/bytesPerMs ms.
static String   _id3CachedPath = "";
static uint32_t _id3StartByte  = 0;

static uint32_t _mp3StartByte(const char *path, fs::FS &fs = SD) {
  if (_id3CachedPath == path) return _id3StartByte;
  _id3CachedPath = path;
  _id3StartByte  = 0;
  File f = fs.open(path, FILE_READ);
  if (f) {
    uint8_t h[10];
    if (f.read(h, 10) == 10 && h[0] == 'I' && h[1] == 'D' && h[2] == '3') {
      // ID3v2 synchsafe size in bytes 6-9 (7 bits per byte, MSB first)
      uint32_t sz = ((uint32_t)(h[6] & 0x7F) << 21) | ((uint32_t)(h[7] & 0x7F) << 14) |
                    ((uint32_t)(h[8] & 0x7F) <<  7) |  (uint32_t)(h[9] & 0x7F);
      _id3StartByte = 10 + sz;
    }
    f.close();
  }
  DBGF("[AUDIO] MP3 audio start byte: %lu  %s\n", (unsigned long)_id3StartByte, path);
  return _id3StartByte;
}

// Wrap a raw source in the RAM pre-read buffer when one was configured and hand
// the result to the decoder.
//
// NOTE: buffering is currently disabled at every call site below (all pass
// buffered=false explicitly, or the default here is bypassed) -- confirmed
// via real device testing that AudioFileSourceBuffer causes roughly the
// first ~500ms of audio to be lost from playback (measured wall-clock: a
// 2769ms file played back in 2242ms with buffering on, and its full 2769ms+
// decode overhead with buffering off). Extensive host-side reproduction of
// AudioFileSourceBuffer's exact read()/fill() logic against real files,
// including the decoder's actual variable-length sync-scan read pattern,
// found ZERO byte-level data loss in the buffer's own plumbing -- so
// whatever causes this is in the ESP32-specific interaction between the
// buffer's read timing and the I2S/DMA output path, not something we could
// pin down or safely fix upstream without real hardware to verify against.
// Left in place (not deleted) in case a future investigation wants to
// revisit it with proper on-device profiling.
static bool _beginDecoder(AudioFileSource *raw, const char *what, bool buffered = true) {
  AudioFileSource *src = raw;
  if (buffered && _cfg.fileBufferBytes > 0) {
    audioSrcBuf = new AudioFileSourceBuffer(raw, _cfg.fileBufferBytes);
    src = audioSrcBuf;
  }
  if (!mp3Gen->begin(src, audioOut)) {
    DBGF("[AUDIO] mp3 begin failed: %s\n", what);
    audioStop();
    return false;
  }
  return true;
}

// Push the first frames out before returning, so the I2S DMA buffers are not
// starved while the caller gets back to its loop.
static void _prefillDma() {
  for (int i = 0; i < _cfg.prefillLoops; i++) {
    if (!mp3Gen->isRunning()) break;
    mp3Gen->loop();
  }
}

static bool _beginPlayback(AudioFileSource *raw, const char *what, bool buffered = true) {
  if (!_beginDecoder(raw, what, buffered)) return false;
  _prefillDma();
  return true;
}

// ── Public API ────────────────────────────────────────────────────────────────

void audioSetup(const AudioConfig &cfg) {
  _cfg     = cfg;
  audioOut = new AudioOutputI2S(0, AudioOutputI2S::EXTERNAL_I2S, _cfg.dmaBufCount);
  audioOut->SetPinout(_cfg.bclk, _cfg.lrc, _cfg.dout);

  // With a caller-supplied pool the libmad buffers (~17 KB) live in the caller's
  // BSS, so begin()/stop() never malloc or free them — that is what keeps the
  // heap from fragmenting across thousands of plays. Without one they come from
  // the heap on each begin(), as they always did.
  mp3Gen = _cfg.preallocPool ? new AudioGeneratorMP3(_cfg.preallocPool, _cfg.preallocSize)
                             : new AudioGeneratorMP3();

  audioSetVolume(_cfg.volumePct);

  if (_cfg.ampPin >= 0) {
    pinMode(_cfg.ampPin, OUTPUT);
    digitalWrite(_cfg.ampPin, HIGH);  // enable amplifier
  }
  DBGLN(F("Audio ready."));
}

void audioSetVolume(int pct) {
  if (pct < 0)   pct = 0;
  if (pct > 100) pct = 100;
  float gain = (float)pct / 100.0f * _cfg.maxGain;
  DBGF("Setting audio volume to %d%% (gain %.2f)\n", pct, gain);
  if (audioOut) {
    audioOut->SetGain(gain);
  } else {
    DBGLN(F("Audio output not initialized yet; volume will be applied when ready"));
  }
}

void audioAmpEnable(bool on) {
  if (_cfg.ampPin >= 0) digitalWrite(_cfg.ampPin, on ? HIGH : LOW);
}

void audioStop() {
  if (mp3Gen && mp3Gen->isRunning()) mp3Gen->stop();
  // audioSrcBuf wraps a raw source; delete the wrapper first so it stops reading.
  if (audioSrcBuf)    { delete audioSrcBuf;    audioSrcBuf    = nullptr; }
  if (audioSrcSpiffs) { delete audioSrcSpiffs; audioSrcSpiffs = nullptr; }
  if (audioSrcSd)     { delete audioSrcSd;     audioSrcSd     = nullptr; }
  if (audioSrcFs)      { delete audioSrcFs;      audioSrcFs      = nullptr; }
  if (audioSrcMem)    { delete audioSrcMem;    audioSrcMem    = nullptr; }
  _rangeMode  = false;
  _rangeEndMs = 0;
}

bool audioIsPlaying() {
  return mp3Gen && mp3Gen->isRunning();
}

bool audioPlaySpiffsFile(const char *path) {
  if (!path || !*path) return false;
  DBG(F("Playing: ")); DBGLN(path);
  audioStop();
  audioSrcSpiffs = new AudioFileSourceSPIFFS(path);
  // buffered=false -- see _beginDecoder's comment: buffering was found to
  // lose ~500ms of audio at playback start on real hardware.
  return _beginPlayback(audioSrcSpiffs, path, /*buffered=*/false);
}

bool audioPlaySdFile(const char *path) {
  if (!path || !*path) return false;
  audioStop();
  uint32_t mp3Start = _mp3StartByte(path);   // skip ID3v2 tag (same as audioPlaySdRange)
  audioSrcSd = new AudioFileSourceSD(path);
  if (mp3Start > 0) audioSrcSd->seek(mp3Start, SEEK_SET);
  // buffered=false -- see _beginDecoder's comment: buffering was found to
  // lose ~500ms of audio at playback start on real hardware.
  return _beginPlayback(audioSrcSd, path, /*buffered=*/false);
}

// Generic fs::FS entry point: works with SD_MMC (4-bit SDIO, via
// exmachina-common-sd-mmc-util), LittleFS, or any other Arduino filesystem
// object -- not just SD.h's SPI-mode SD global. Added specifically because
// SD_MMC and SD.h are different ESP32 peripherals/drivers entirely and this
// library previously only supported the latter (audioPlaySdFile ->
// AudioFileSourceSD, which is hardcoded to SD.h). ESP8266Audio's
// AudioFileSourceFS already accepts any fs::FS reference, so no new
// decoder-level code is needed -- this is a thin wrapper matching the shape
// of audioPlaySdFile/audioPlaySpiffsFile.
bool audioPlayFsFile(fs::FS &fs, const char *path) {
  if (!path || !*path) return false;
  DBG(F("Playing (fs): ")); DBGLN(path);
  audioStop();
  uint32_t mp3Start = _mp3StartByte(path, fs);   // skip ID3v2 tag, same as the SD.h path
  audioSrcFs = new AudioFileSourceFS(fs, path);
  if (mp3Start > 0) audioSrcFs->seek(mp3Start, SEEK_SET);
  // buffered=false -- see _beginDecoder's comment: buffering was found to
  // lose ~500ms of audio at playback start on real hardware.
  return _beginPlayback(audioSrcFs, path, /*buffered=*/false);
}

bool audioPlayProgmem(const uint8_t *data, uint32_t len) {
  audioStop();
  if (len == 0) return false;
  audioSrcMem = new AudioFileSourcePROGMEM(data, len);
  // No read-ahead buffer: the source is already in flash/RAM, so there is no
  // SPI latency to absorb and the wrapper would only cost heap.
  return _beginPlayback(audioSrcMem, "progmem", /*buffered=*/false);
}

// Range stop is time-based: audioSrcSd->getPos() would report the buffer's
// read-ahead position (up to fileBufferBytes ahead of the decoder), causing an
// early cutoff.
bool audioPlaySdRange(const char *path, uint32_t startMs, uint32_t endMs,
                      uint32_t bytesPerMs, uint32_t earlyStopMs) {
  if (!path || !*path) return false;
  audioStop();
  uint32_t mp3Start = _mp3StartByte(path);   // skip ID3v2 header for an accurate seek
  audioSrcSd = new AudioFileSourceSD(path);
  if (!audioSrcSd->isOpen()) {
    DBGF("[AUDIO] file open failed: %s\n", path);
    audioStop();
    return false;
  }
  audioSrcSd->seek(mp3Start + startMs * bytesPerMs, SEEK_SET);

  if (!_beginDecoder(audioSrcSd, path, /*buffered=*/false)) return false;   // audioStop() clears the range state

  DBGF("[AUDIO] playing range %lums..%lums  (bytes %lu+%lu)  %s\n",
       (unsigned long)startMs, (unsigned long)endMs,
       (unsigned long)mp3Start, (unsigned long)(startMs * bytesPerMs), path);

  // Deadline starts after begin() (which reads from SD) but before the prefill,
  // so the prefilled samples count against the range, as they always did.
  _rangeMode        = true;
  uint32_t duration = (endMs > startMs) ? (endMs - startMs) : 0;
  _rangeEndMs       = millis() + (duration > earlyStopMs ? duration - earlyStopMs : 0);

  _prefillDma();
  return true;
}

bool audioLoopTick() {
  if (!mp3Gen || !mp3Gen->isRunning()) return false;
  if (!mp3Gen->loop()) {
    DBGLN(F("[AUDIO] stopped (source exhausted)"));
    audioStop();
    return false;
  }
  if (_rangeMode && _rangeEndMs != 0) {
    // Time-based stop: avoids firing early due to the read-ahead buffer.
    if ((long)(millis() - _rangeEndMs) >= 0) {
      DBGLN(F("[AUDIO] stopped (range end)"));
      audioStop();
      return false;
    }
  }
  return true;
}

void audioTestTone(int freqHz, int durationMs) {
  if (!audioOut) return;
  DBGLN(F("Audio test: playing tone..."));

  const int   sampleRate  = 22050;
  const int   numSamples  = (sampleRate * durationMs) / 1000;
  const float angularFreq = 2.0f * M_PI * (float)freqHz / (float)sampleRate;

  audioOut->SetRate(sampleRate);
  audioOut->SetBitsPerSample(16);
  audioOut->SetChannels(2);
  audioOut->begin();

  for (int i = 0; i < numSamples; i++) {
    float    wave = sinf(angularFreq * (float)i);
    int16_t  s    = (int16_t)(wave * 8000.0f);   // ~50% full-scale
    int16_t  sample[2] = {s, s};
    while (!audioOut->ConsumeSample(sample)) yield(); // retry if I2S buffer full
  }

  audioOut->stop();
  DBGLN(F("Audio test: done."));
}

// ── Background task playback (additive, v2.2.0) ─────────────────────────────
//
// Deliberately a SEPARATE implementation from the ESP8266Audio path above --
// see the header comment for why (no clean mid-stream seek in
// AudioGeneratorMP3). Ported near-verbatim from TaleLight's proven
// audio_util.cpp (Helix decode task + byte-seek jog + fade-in on
// start/seek), generalized to take its tuning through AudioTaskConfig instead
// of a product's constants.h.
#include <driver/i2s.h>
#include <atomic>
#include "mp3dec.h"   // Helix MP3 (arduino-libhelix)

static AudioTaskConfig       _taskCfg;
static HMP3Decoder           _taskDec        = NULL;
static bool                  _taskI2sReady   = false;
static bool                  _taskAmpActive  = false;

static TaskHandle_t          _taskHandle     = NULL;
static File                  _taskFile;
static volatile bool         _taskPlaying    = false;
static volatile bool         _taskStopReq    = false;
static std::atomic<int32_t>  _taskJogSec(0);
static volatile uint32_t     _taskPosBytes   = 0;
static uint32_t              _taskByteRate   = 0;
static uint32_t              _taskFileBytes  = 0;
static uint32_t              _taskFirstFrameOff = 0;
static volatile uint16_t     _taskVolFactor  = 2048;  // PCM scale, Q12: 4096 = unity (v2.2.4; was Q8, 256 = unity)
static uint32_t              _taskSampleRate = 44100; // v2.2.5: I2S rate now (per file), for fade/ring times
static volatile uint32_t     _taskFadeOutReq = 0;     // v2.2.5: >0 = audioTaskStopFade() asked for a fade of N frames

static uint8_t  _taskInBuf[6144];
static int16_t  _taskPcm[1152 * 2];
static int16_t  _taskOut[1152 * 2];

static void _taskAmpSet(bool on) {
  if (_taskCfg.ampPin < 0 || _taskAmpActive == on) return;
  _taskAmpActive = on;
  digitalWrite(_taskCfg.ampPin, on ? HIGH : LOW);
  if (_taskCfg.ampSettleMs) delay(_taskCfg.ampSettleMs);
}

void audioTaskSetup(const AudioTaskConfig &cfg) {
  _taskCfg = cfg;
  if (_taskCfg.ampPin >= 0) {
    pinMode(_taskCfg.ampPin, OUTPUT);
    digitalWrite(_taskCfg.ampPin, LOW);   // amp off until a track actually plays
  }
  _taskAmpActive = false;
  DBGLN(F("[audio_task] configured (lazy I2S/decoder bring-up on first play)"));
}

void audioTaskSetVolumePct(uint8_t pct) {
  if (pct > 100) pct = 100;
  // maxGainTask ceilings the UNITY value (4096) itself, mirroring
  // AudioConfig::maxGain's role on the ESP8266Audio path -- e.g.
  // maxGainTask=0.1333 means 100% UI volume maps to _taskVolFactor=546
  // (4096*0.1333), not the full unattenuated 4096.
  // v2.2.4: Q12 instead of Q8. With a low ceiling the Q8 factor had only a
  // few dozen distinct values (0..27 at maxGainTask 0.1066), so 1 % volume
  // steps changed nothing for 3-4 steps and then jumped; Q12 gives every
  // 1 % step its own gain (0..437 at 0.1066). 32767 * 4096 still fits int32.
  float f = (float)pct * 4096.0f * _taskCfg.maxGainTask / 100.0f + 0.5f;
  if (f > 4096.0f) f = 4096.0f;
  _taskVolFactor = (uint16_t)f;
}

// I2S half of the bring-up (v2.2.5: split from the decoder half, so
// audioTaskI2sBegin() can start the clocks + silence without the decoder).
// The legacy driver starts TX inside i2s_driver_install() on calloc'ed (zero)
// DMA buffers; tx_desc_auto_clear zeroes each buffer once it has been sent
// (TX EOF ISR), so an installed, idle driver streams continuous silence.
static bool _taskEnsureI2s() {
  if (_taskI2sReady) return true;

  i2s_config_t i2sCfg = {};
  i2sCfg.mode                 = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  i2sCfg.sample_rate          = _taskCfg.sampleRate;
  i2sCfg.bits_per_sample      = I2S_BITS_PER_SAMPLE_16BIT;
  i2sCfg.channel_format       = I2S_CHANNEL_FMT_RIGHT_LEFT;
  i2sCfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  i2sCfg.intr_alloc_flags     = ESP_INTR_FLAG_LEVEL1;
  i2sCfg.dma_buf_count        = _taskCfg.dmaBufCount;
  i2sCfg.dma_buf_len          = _taskCfg.dmaBufLen;
  i2sCfg.use_apll             = false;
  i2sCfg.tx_desc_auto_clear   = true;
  i2sCfg.fixed_mclk           = 0;

  i2s_pin_config_t pins = {};
  pins.mck_io_num   = (_taskCfg.mclk >= 0) ? _taskCfg.mclk : I2S_PIN_NO_CHANGE;
  pins.bck_io_num   = _taskCfg.bclk;
  pins.ws_io_num    = _taskCfg.lrc;
  pins.data_out_num = _taskCfg.dout;
  pins.data_in_num  = I2S_PIN_NO_CHANGE;

  if (i2s_driver_install(I2S_NUM_0, &i2sCfg, 0, NULL) != ESP_OK) {
    DBGLN(F("[audio_task] I2S install failed"));
    return false;
  }
  i2s_set_pin(I2S_NUM_0, &pins);
  i2s_zero_dma_buffer(I2S_NUM_0);
  _taskSampleRate = _taskCfg.sampleRate;
  _taskI2sReady = true;
  return true;
}

// Lazy bring-up: I2S driver + Helix decoder, on first playback -- matches
// TaleLight's _ensureAudio(), so a brief non-audio wake never pays I2S init
// time or (if an amp pin is configured) an amp click. v2.2.5: either half
// may already be up (audioTaskI2sBegin() brings up only the I2S half); up to
// v2.2.4 a decoder-init failure left I2S installed with _taskI2sReady false,
// so every later attempt failed in i2s_driver_install().
static bool _taskEnsureAudio() {
  if (!_taskEnsureI2s()) return false;
  if (_taskDec) return true;
  _taskDec = MP3InitDecoder();
  if (!_taskDec) {
    DBGLN(F("[audio_task] MP3 decoder init failed"));
    return false;
  }
  return true;
}

static void _audioTaskFn(void *) {
  int      bytesLeft = 0;
  uint8_t *readPtr    = _taskInBuf;
  uint32_t fade       = _taskCfg.fadeFrames;
  uint32_t outLen     = 0;   // v2.2.5: fade-out length in frames (0 = none requested)
  uint32_t outLeft    = 0;   // v2.2.5: frames of that fade-out still to go

  while (!_taskStopReq) {
    if (!outLen && _taskFadeOutReq) outLen = outLeft = _taskFadeOutReq;
    if (outLen && outLeft == 0) break;   // faded out: drain below
    int32_t jog = _taskJogSec.exchange(0);
    if (jog != 0 && _taskByteRate > 0 && !outLen) {   // no seek once fading out
      int64_t target = (int64_t)_taskFile.position() - bytesLeft +
                        (int64_t)jog * _taskByteRate;
      if (target < (int64_t)_taskFirstFrameOff) target = _taskFirstFrameOff;
      if (target >= (int64_t)_taskFileBytes)    break;
      _taskFile.seek((uint32_t)target);
      bytesLeft = 0;
      i2s_zero_dma_buffer(I2S_NUM_0);
      fade = _taskCfg.fadeFrames;
    }

    if (bytesLeft < 2048) {
      if (bytesLeft > 0) memmove(_taskInBuf, readPtr, bytesLeft);
      readPtr = _taskInBuf;
      int got = _taskFile.read(_taskInBuf + bytesLeft, sizeof(_taskInBuf) - bytesLeft);
      if (got <= 0 && bytesLeft == 0) break;
      if (got > 0) bytesLeft += got;
    }

    int sync = MP3FindSyncWord(readPtr, bytesLeft);
    if (sync < 0) { bytesLeft = 0; continue; }
    readPtr   += sync;
    bytesLeft -= sync;

    int err = MP3Decode(_taskDec, &readPtr, &bytesLeft, _taskPcm, 0);
    if (err == ERR_MP3_INDATA_UNDERFLOW || err == ERR_MP3_MAINDATA_UNDERFLOW) {
      if (_taskFile.available() == 0) break;
      continue;
    }
    if (err != ERR_MP3_NONE) { readPtr++; bytesLeft--; continue; }

    MP3FrameInfo fi;
    MP3GetLastFrameInfo(_taskDec, &fi);
    int samples = fi.outputSamps;
    if (samples <= 0) continue;

    uint16_t vol = _taskVolFactor;
    int frames = (fi.nChans == 2) ? samples / 2 : samples;
    if (fi.nChans == 2) {
      for (int i = 0; i < samples; i++) {
        int32_t s = ((int32_t)_taskPcm[i] * vol) >> 12;
        if (fade) {
          s = s * (int32_t)(_taskCfg.fadeFrames - fade) / (int32_t)_taskCfg.fadeFrames;
          if (i & 1) fade--;
        }
        if (outLen) {   // v2.2.5: linear fade to zero, then zeros
          s = s * (int32_t)outLeft / (int32_t)outLen;
          if ((i & 1) && outLeft) outLeft--;
        }
        _taskOut[i] = (int16_t)s;
      }
    } else {
      for (int i = 0; i < frames; i++) {
        int32_t s = ((int32_t)_taskPcm[i] * vol) >> 12;
        if (fade) {
          s = s * (int32_t)(_taskCfg.fadeFrames - fade) / (int32_t)_taskCfg.fadeFrames;
          fade--;
        }
        if (outLen) {   // v2.2.5: linear fade to zero, then zeros
          s = s * (int32_t)outLeft / (int32_t)outLen;
          if (outLeft) outLeft--;
        }
        _taskOut[i * 2]     = (int16_t)s;
        _taskOut[i * 2 + 1] = (int16_t)s;
      }
    }

    size_t bw = 0;
    i2s_write(I2S_NUM_0, _taskOut, frames * 2 * sizeof(int16_t), &bw, portMAX_DELAY);
    _taskPosBytes = _taskFile.position() - bytesLeft;
  }

  // v2.2.5: after a fade-out (audioTaskStopFade()), play out what is still
  // queued -- the fade itself -- instead of zeroing it away: one ring plus one
  // buffer of zeros pushes every faded sample through the DAC. Bounded per
  // write, and a plain stop request still cuts it short.
  if (outLen && !_taskStopReq) {
    memset(_taskOut, 0, sizeof(_taskOut));
    uint32_t left = (uint32_t)(_taskCfg.dmaBufCount + 1) * (uint32_t)_taskCfg.dmaBufLen;
    const uint32_t chunk = sizeof(_taskOut) / (2 * sizeof(int16_t));
    while (left && !_taskStopReq) {
      uint32_t n = left < chunk ? left : chunk;
      size_t bw = 0;
      i2s_write(I2S_NUM_0, _taskOut, n * 2 * sizeof(int16_t), &bw, pdMS_TO_TICKS(200));
      if (bw == 0) break;
      uint32_t done = bw / (2 * sizeof(int16_t));
      left = done >= left ? 0 : left - done;
    }
  }

  i2s_zero_dma_buffer(I2S_NUM_0);
  _taskFile.close();
  _taskPlaying = false;
  _taskHandle  = NULL;
  vTaskDelete(NULL);
}

static bool _taskStartCommon(uint32_t startSec) {
  int got = _taskFile.read(_taskInBuf, sizeof(_taskInBuf));
  if (got <= 0) { _taskFile.close(); return false; }
  int sync = MP3FindSyncWord(_taskInBuf, got);
  MP3FrameInfo fi;
  if (sync < 0 || MP3GetNextFrameInfo(_taskDec, &fi, _taskInBuf + sync) != ERR_MP3_NONE ||
      fi.samprate == 0) {
    DBGLN(F("[audio_task] no valid MP3 frame found"));
    _taskFile.close();
    return false;
  }
  _taskFirstFrameOff = sync;
  _taskByteRate       = fi.bitrate / 8;
  _taskSampleRate     = fi.samprate;
  _taskFadeOutReq     = 0;

  i2s_set_clk(I2S_NUM_0, fi.samprate, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_STEREO);
  i2s_zero_dma_buffer(I2S_NUM_0);

  uint32_t startByte = _taskFirstFrameOff;
  if (startSec > 0 && _taskByteRate > 0) {
    uint64_t b = (uint64_t)startSec * _taskByteRate;
    if (b < _taskFileBytes) startByte = max((uint32_t)b, _taskFirstFrameOff);
  }
  _taskFile.seek(startByte);
  _taskPosBytes = startByte;
  _taskJogSec   = 0;
  _taskStopReq  = false;
  _taskPlaying  = true;

  _taskAmpSet(true);   // amp last, on silence -- the decode task's fade-in covers the rest

  if (xTaskCreatePinnedToCore(_audioTaskFn, "audio_task", _taskCfg.taskStackBytes,
                              NULL, _taskCfg.taskPriority, &_taskHandle,
                              _taskCfg.taskCoreId) != pdPASS) {
    DBGLN(F("[audio_task] task create failed"));
    _taskFile.close();
    _taskPlaying = false;
    _taskAmpSet(false);
    return false;
  }
  return true;
}

bool audioTaskWarmup() {
  return _taskEnsureAudio();
}

bool audioTaskI2sBegin() {
  return _taskEnsureI2s();
}

bool audioTaskI2sReady() { return _taskI2sReady; }

void audioTaskRelease() {
  if (_taskPlaying) audioTaskStopSavePosition();
  _taskAmpSet(false);
  if (_taskDec) {
    MP3FreeDecoder(_taskDec);
    _taskDec = NULL;
  }
  if (_taskI2sReady) {
    i2s_driver_uninstall(I2S_NUM_0);
    _taskI2sReady = false;
  }
  DBGLN(F("[audio_task] released I2S + decoder"));
}

bool audioTaskPlayFsFile(fs::FS &fs, const char *path, uint32_t startSec) {
  if (_taskPlaying) audioTaskStopSavePosition();
  if (!_taskEnsureAudio()) return false;

  _taskFile = fs.open(path, FILE_READ);
  if (!_taskFile) { DBGF("[audio_task] can't open %s\n", path); return false; }
  _taskFileBytes = _taskFile.size();

  return _taskStartCommon(startSec);
}

bool audioTaskPlaySdFile(const char *path, uint32_t startSec) {
  return audioTaskPlayFsFile(SD, path, startSec);
}

uint32_t audioTaskStopSavePosition() {
  uint32_t pos = audioTaskPositionSec();
  _taskStopReq = true;
  unsigned long t0 = millis();
  while (_taskPlaying && millis() - t0 < 1000) delay(5);
  _taskAmpSet(false);
  return pos;
}

uint32_t audioTaskStopFade(uint32_t fadeMs) {
  uint32_t pos = audioTaskPositionSec();
  if (_taskPlaying) {
    const uint32_t rate = _taskSampleRate ? _taskSampleRate : 44100;
    uint64_t frames = (uint64_t)fadeMs * rate / 1000;
    if (frames < 1) frames = 1;
    if (frames > 48000) frames = 48000;   // keeps s * outLeft inside int32
    _taskFadeOutReq = (uint32_t)frames;
    const uint32_t ringMs =
        (uint32_t)((uint64_t)(_taskCfg.dmaBufCount + 1) * (uint32_t)_taskCfg.dmaBufLen * 1000 / rate);
    const uint32_t limit = fadeMs + 2 * ringMs + 500;
    unsigned long t0 = millis();
    while (_taskPlaying && millis() - t0 < limit) delay(5);
    if (_taskPlaying) {   // never seen it end: plain stop
      DBGLN(F("[audio_task] fade-out stop timed out -- plain stop"));
      _taskStopReq = true;
      t0 = millis();
      while (_taskPlaying && millis() - t0 < 1000) delay(5);
    }
  }
  _taskFadeOutReq = 0;
  _taskAmpSet(false);
  return pos;
}

void audioTaskJog(int sec) {
  if (_taskPlaying) _taskJogSec += sec;
}

uint32_t audioTaskPositionSec() {
  if (_taskByteRate == 0) return 0;
  return _taskPosBytes / _taskByteRate;
}

uint32_t audioTaskDurationSec() {
  if (_taskByteRate == 0) return 0;
  return _taskFileBytes / _taskByteRate;
}

bool audioTaskIsPlaying() { return _taskPlaying; }

bool audioTaskLoopTick() {
  if (!_taskPlaying && _taskAmpActive) _taskAmpSet(false);
  return _taskPlaying;
}

void audioTaskPowerDown() { _taskAmpSet(false); }
