// I2S output: legacy driver on I2S0 (the driver common-audio-util uses on
// this board; NeoPixelBus drives the strip on I2S1). 44.1 kHz, 16-bit stereo,
// no MCLK. Tones from a 1024-point sine table + 32-bit phase accumulator.
#include "hwtest.h"
#include <driver/i2s.h>
#include <math.h>

static const int kRate = 44100;
static const int kChunk = 256;   // frames per write (~5.8 ms)
static bool sRun = false;
static int16_t sSine[1024];
static uint32_t sPhase = 0, sStep = 0;
static uint8_t sMask = 3;
static int32_t sAmpQ15 = 0;
static int16_t sBuf[kChunk * 2];

bool audioRunning() { return sRun; }

bool audioBegin() {
  if (sRun) return true;
  if (!sSine[256]) {
    for (int i = 0; i < 1024; i++) sSine[i] = (int16_t)lrintf(32767.0f * sinf(2.0f * (float)M_PI * i / 1024.0f));
  }
  i2s_config_t c = {};
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  c.sample_rate = kRate;
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  c.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.intr_alloc_flags = 0;
  c.dma_buf_count = 8;
  c.dma_buf_len = kChunk;
  c.use_apll = false;
  c.tx_desc_auto_clear = true;   // underrun -> zeros, never a repeated buffer
  if (i2s_driver_install(I2S_NUM_0, &c, 0, nullptr) != ESP_OK) {
    con("  [i2s] driver install failed\n");
    return false;
  }
  i2s_pin_config_t p = {};
  p.mck_io_num = I2S_PIN_NO_CHANGE;
  p.bck_io_num = PIN_I2S_BCLK;
  p.ws_io_num = PIN_I2S_LRCK;
  p.data_out_num = PIN_I2S_DOUT;
  p.data_in_num = I2S_PIN_NO_CHANGE;
  i2s_set_pin(I2S_NUM_0, &p);
  i2s_zero_dma_buffer(I2S_NUM_0);
  sRun = true;
  return true;
}

void audioEnd() {
  if (!sRun) return;
  i2s_driver_uninstall(I2S_NUM_0);
  sRun = false;
}

void audioSilenceMs(uint32_t ms) {
  if (!sRun) return;
  memset(sBuf, 0, sizeof sBuf);
  uint32_t frames = (uint32_t)((uint64_t)kRate * ms / 1000);
  size_t bw;
  while (frames) {
    uint32_t n = frames > (uint32_t)kChunk ? (uint32_t)kChunk : frames;
    i2s_write(I2S_NUM_0, sBuf, n * 4, &bw, pdMS_TO_TICKS(200));
    frames -= n;
  }
}

void audioSetTone(float hz, uint8_t chMask, float amp) {
  sStep = (uint32_t)((double)hz * 4294967296.0 / kRate);
  sMask = chMask;
  if (amp < 0) amp = 0;
  if (amp > 1) amp = 1;
  sAmpQ15 = (int32_t)(amp * 32767.0f);
}

void audioToneChunk() {
  if (!sRun) return;
  for (int i = 0; i < kChunk; i++) {
    int32_t s = ((int32_t)sSine[sPhase >> 22] * sAmpQ15) >> 15;
    sPhase += sStep;
    sBuf[2 * i] = (sMask & 1) ? (int16_t)s : 0;       // left
    sBuf[2 * i + 1] = (sMask & 2) ? (int16_t)s : 0;   // right
  }
  size_t bw;
  i2s_write(I2S_NUM_0, sBuf, sizeof sBuf, &bw, pdMS_TO_TICKS(200));
}

// 1.4.0: on a 13 dB board (v4.4+) the products play every volume x 65/28
// (ampGainDb 13); the test does the same, so a tone is as loud as the
// product plays it. Clamped to digital full scale.
float toneAmp(uint8_t volPct) {
  const float a = profileMaxGain() * hwt::ampGainComp(gSet.board) * (float)volPct / 100.0f;
  return a > 1.0f ? 1.0f : a;
}
