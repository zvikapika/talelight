// v2.2.0: compiled only for Arduino targets. A host-native consumer (unit
// tests that use the pure led_frame_gate.cpp) gets an empty unit here instead
// of NeoPixelBus/Arduino errors.
#if defined(ARDUINO)
#include "common_led_util.h"
#include <stdlib.h>
#include <math.h>

// ─── Color helpers ────────────────────────────────────────────────────────

RgbColor ledDim(RgbColor color, uint8_t brightness) {
  return RgbColor(
    (uint16_t)color.R * brightness / 255,
    (uint16_t)color.G * brightness / 255,
    (uint16_t)color.B * brightness / 255);
}

static RgbColor lerpColor(RgbColor a, RgbColor b, uint8_t t) {
  return RgbColor(
    ((uint16_t)a.R * (255 - t) + (uint16_t)b.R * t) / 255,
    ((uint16_t)a.G * (255 - t) + (uint16_t)b.G * t) / 255,
    ((uint16_t)a.B * (255 - t) + (uint16_t)b.B * t) / 255);
}

// HSV (hue 0-65535, sat 0-255, value 0-255) -> RGB. Matches Adafruit_NeoPixel's
// ColorHSV() shape so ported effects behave identically to the originals.
static RgbColor colorHSV(uint16_t hue, uint8_t sat, uint8_t val) {
  uint8_t r, g, b;
  uint8_t region = hue / 10923;   // 65536 / 6
  uint16_t remainder = (hue - (region * 10923)) * 6;

  uint8_t p = (val * (255 - sat)) >> 8;
  uint8_t q = (val * (255 - ((sat * remainder) >> 16))) >> 8;
  uint8_t t = (val * (255 - ((sat * (65535 - remainder)) >> 16))) >> 8;

  switch (region) {
    case 0:  r = val; g = t;   b = p;   break;
    case 1:  r = q;   g = val; b = p;   break;
    case 2:  r = p;   g = val; b = t;   break;
    case 3:  r = p;   g = q;   b = val; break;
    case 4:  r = t;   g = p;   b = val; break;
    default: r = val; g = p;   b = q;   break;
  }
  return RgbColor(r, g, b);
}

static void fillAll(RgbColor *pixels, uint16_t count, RgbColor color) {
  for (uint16_t i = 0; i < count; ++i) pixels[i] = color;
}

// ─── SolidEffect ──────────────────────────────────────────────────────────

bool SolidEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  fillAll(pixels, count, _color);
  return false;
}

// ─── FadeEffect ───────────────────────────────────────────────────────────

void FadeEffect::reset(RgbColor from, RgbColor to, uint16_t durationMs) {
  _from = from;
  _to = to;
  _durationMs = durationMs;
  _startMs = 0;
  _started = false;
  _done = (durationMs == 0);
}

bool FadeEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (_done) { fillAll(pixels, count, _to); return false; }
  if (!_started) { _started = true; _startMs = nowMs; }

  uint32_t dt = nowMs - _startMs;
  if (dt >= _durationMs) {
    _done = true;
    fillAll(pixels, count, _to);
  } else {
    fillAll(pixels, count, lerpColor(_from, _to, (uint8_t)((uint32_t)dt * 255 / _durationMs)));
  }
  return false;
}

// ─── PulseEffect ──────────────────────────────────────────────────────────

void PulseEffect::reset(RgbColor low, RgbColor high, uint16_t periodMs) {
  _low = low;
  _high = high;
  _periodMs = (periodMs == 0) ? 1 : periodMs;
  _started = false;
  _hasPrevElapsed = false;
}

bool PulseEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (!_started) {
    _started = true;
    _startMs = nowMs;
    _lastElapsedInPeriod = 0;
  }

  // Triangle wave 0..255..0 over one period, matching the original
  // ledFadePulsate's up/down brightness ramp shape.
  uint32_t elapsed = (nowMs - _startMs) % _periodMs;
  uint32_t half = _periodMs / 2;
  uint8_t t = (elapsed < half)
    ? (uint8_t)((uint32_t)elapsed * 255 / half)
    : (uint8_t)(255 - (uint32_t)(elapsed - half) * 255 / half);

  fillAll(pixels, count, lerpColor(_low, _high, t));

  // Boundary event: elapsed-within-period wrapped back to (near) zero,
  // i.e. this tick's position in the period is earlier than last tick's --
  // a full breathe-in-breathe-out cycle just completed. Guards against
  // firing on the very first tick (nothing completed yet).
  bool boundary = _hasPrevElapsed && (elapsed < _lastElapsedInPeriod);
  _lastElapsedInPeriod = elapsed;
  _hasPrevElapsed = true;
  return boundary;
}

// ─── RainbowEffect ────────────────────────────────────────────────────────

void RainbowEffect::reset(uint16_t periodMs, uint8_t maxBrightness) {
  _periodMs = (periodMs == 0) ? 1 : periodMs;
  _maxBrightness = maxBrightness;
  _started = false;
}

bool RainbowEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (!_started) { _started = true; _startMs = nowMs; }

  uint32_t elapsed = (nowMs - _startMs) % _periodMs;
  uint16_t hueOffset = (uint16_t)((uint32_t)elapsed * 65536 / _periodMs);

  for (uint16_t i = 0; i < count; ++i) {
    uint16_t hue = hueOffset + (uint16_t)((uint32_t)i * 65536 / (count ? count : 1));
    pixels[i] = colorHSV(hue, 255, _maxBrightness);
  }
  return false;
}

// ─── BlinkEffect ──────────────────────────────────────────────────────────

void BlinkEffect::reset(RgbColor color, uint16_t onMs, uint16_t offMs, uint16_t times) {
  _color = color;
  _onMs = onMs;
  _offMs = offMs;
  _times = times;
  _phaseStartMs = 0;
  _cyclesDone = 0;
  _started = false;
  _inOnPhase = true;
  _done = (times == 0);
}

bool BlinkEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (_done) { fillAll(pixels, count, RgbColor(0, 0, 0)); return false; }
  if (!_started) { _started = true; _phaseStartMs = nowMs; }

  uint16_t phaseLen = _inOnPhase ? _onMs : _offMs;
  fillAll(pixels, count, _inOnPhase ? _color : RgbColor(0, 0, 0));

  if (nowMs - _phaseStartMs >= phaseLen) {
    _phaseStartMs = nowMs;
    if (_inOnPhase) {
      _inOnPhase = false;
    } else {
      _inOnPhase = true;
      ++_cyclesDone;
      if (_cyclesDone >= _times) {
        _done = true;
        fillAll(pixels, count, RgbColor(0, 0, 0));
      }
    }
  }
  return false;
}

// ─── ParticlesEffect ──────────────────────────────────────────────────────

ParticlesEffect::~ParticlesEffect() {
  free(_intensity);
}

void ParticlesEffect::reset(RgbColor color, uint16_t spawnIntervalMs, uint16_t fadeIntervalMs,
                             uint8_t maxBrightness) {
  _color = color;
  _spawnIntervalMs = spawnIntervalMs;
  _fadeIntervalMs = fadeIntervalMs;
  _maxBrightness = maxBrightness;
  _lastSpawnMs = 0;
  _lastFadeMs = 0;
  if (_intensity) {
    for (uint16_t i = 0; i < _allocatedCount; ++i) _intensity[i] = 0;
  }
}

bool ParticlesEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (_allocatedCount != count) {
    free(_intensity);
    _intensity = (uint8_t *)calloc(count, sizeof(uint8_t));
    _allocatedCount = count;
  }
  if (!_intensity) return false;

  if (_spawnIntervalMs > 0 && (nowMs - _lastSpawnMs) > _spawnIntervalMs) {
    _intensity[random(0, count)] = 255;
    _lastSpawnMs = nowMs;
  }
  if ((nowMs - _lastFadeMs) > _fadeIntervalMs) {
    for (uint16_t i = 0; i < count; ++i) {
      if (_intensity[i]) --_intensity[i];
    }
    _lastFadeMs = nowMs;
  }
  for (uint16_t i = 0; i < count; ++i) {
    pixels[i] = ledDim(_color, (uint16_t)_intensity[i] * _maxBrightness / 255);
  }
  return false;
}

// ─── ProgressEffect ───────────────────────────────────────────────────────

bool ProgressEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (_total <= 0 || count == 0) return false;
  float litFloat = (float)_completed * count / _total;
  int fullLit = (int)litFloat;
  uint8_t partialBrightness = (uint8_t)((litFloat - fullLit) * 255);

  for (uint16_t i = 0; i < count; ++i) {
    if ((int)i < fullLit) {
      pixels[i] = _color;
    } else if ((int)i == fullLit && partialBrightness > 0) {
      pixels[i] = ledDim(_color, partialBrightness);
    } else {
      pixels[i] = RgbColor(0, 0, 0);
    }
  }
  return false;
}

// ─── RainbowConfirmEffect ─────────────────────────────────────────────────

void RainbowConfirmEffect::reset(uint8_t maxBrightness, uint16_t totalMs, uint16_t fadeMs) {
  _maxBrightness = maxBrightness;
  _totalMs = totalMs;
  _fadeMs = fadeMs;
  _startMs = 0;
  _started = false;
  _done = (totalMs == 0);
}

bool RainbowConfirmEffect::tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) {
  if (_done) { fillAll(pixels, count, RgbColor(0, 0, 0)); return false; }
  if (!_started) { _started = true; _startMs = nowMs; }

  uint32_t elapsed = nowMs - _startMs;
  uint8_t value;

  if (elapsed < _fadeMs) {
    // Fade in
    value = (uint8_t)((uint32_t)elapsed * _maxBrightness / _fadeMs);
  } else if (elapsed < (uint32_t)(_totalMs - _fadeMs)) {
    // Full-brightness swirl
    value = _maxBrightness;
  } else if (elapsed < _totalMs) {
    // Fade out
    uint32_t remaining = _totalMs - elapsed;
    value = (uint8_t)((uint32_t)remaining * _maxBrightness / _fadeMs);
  } else {
    _done = true;
    fillAll(pixels, count, RgbColor(0, 0, 0));
    return false;
  }

  // Rotating-hue swirl: hue advances with elapsed time (matches the
  // original's per-frame hue-step shape).
  uint16_t hueOffset = (uint16_t)((elapsed * 256) & 0xFFFF);
  for (uint16_t i = 0; i < count; ++i) {
    uint16_t hue = hueOffset + (uint16_t)((uint32_t)i * 65536 / (count ? count : 1));
    pixels[i] = colorHSV(hue, 255, value);
  }
  return false;
}

#endif  // ARDUINO
