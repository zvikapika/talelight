#pragma once

// common_led_util — object-oriented NeoPixelBus-based LED animation library.
//
// A LedStrip owns a NeoPixelBus instance and a pixel buffer. It runs exactly
// one active effect at a time — set via strip.setEffect(effect) — matching
// how every current product's LED hardware is actually driven: one visual
// mode/state at a time, never two effects layered on one physical strip.
// A product needing two independent LED elements animating simultaneously
// creates two separate LedStrip instances, each ticked independently.
//
// Effects are plain, reusable objects — construct each one once (as a local
// or member) and hand a reference to setEffect(); no heap allocation, no
// ownership transfer. Effects that take parameters expose a reset()/setter
// to reconfigure them for reuse instead of requiring a fresh instance.
//
// NeoPixelBus's Show() is DMA-driven and non-blocking (unlike
// Adafruit_NeoPixel's bit-banged, interrupts-disabled Show()), which is
// specifically why this library exists: a status LED animating while I2S
// audio plays must not stall the audio DMA refill loop. Verified against
// TalkieClockie's confirmed glitch during ledParticlesAnimation while audio
// plays (Adafruit_NeoPixel's blocking Show() was the cause).
//
// No segments, no blending: every product's LED call sites were audited
// (TaleLight's mode state machine, StoryBox's state machine, TalkieClockie's
// callback-driven cues) and none ever run two LED effects at once on the
// same physical strip — the only real concurrency in any of the three is
// LED-with-audio, which non-blocking Show() already solves without needing
// per-pixel segment composition.

#include <NeoPixelBus.h>
#include <stdint.h>
#include "led_frame_gate.h"   // v2.2.0

// ─── Effect base class ───────────────────────────────────────────────────

class LedEffect {
public:
  virtual ~LedEffect() = default;

  // Called once per tick with the strip's full pixel buffer. Implementations
  // write colours into pixels[0..count) directly; they must NOT call Show()
  // (LedStrip::tick() does that once per frame, after the effect ticks).
  //
  // Returns true on a per-effect "boundary event" so callers can react to
  // discrete moments without doing their own duration/elapsed-time math:
  //   - PulseEffect: true exactly once each time a full breathe-in-breathe-
  //     out cycle completes (crosses back to its starting phase).
  //   - All other effects: always false (no boundary concept defined yet).
  // This is distinct from isDone() (one-shot completion) -- a continuous
  // effect like PulseEffect never isDone(), but still reports per-cycle
  // boundaries via this return value.
  virtual bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) = 0;

  // One-shot effects (blink N times, a confirmation swirl, a fade) return
  // true once finished, so callers can poll and swap in a follow-up effect.
  // Continuous effects (solid, pulse, rainbow, particles) never finish.
  virtual bool isDone() const { return false; }
};

// ─── Strip ────────────────────────────────────────────────────────────────

template <typename T_COLOR_FEATURE, typename T_METHOD>
class LedStrip {
public:
  LedStrip(uint16_t pixelCount, uint8_t pin)
    : _bus(pixelCount, pin), _pixelCount(pixelCount) {
    _buffer = new RgbColor[pixelCount];
  }

  ~LedStrip() { delete[] _buffer; delete[] _pack; }

  void begin() {
    _bus.Begin();
    // _bus's internal pixel buffer is uninitialized memory until the first
    // explicit SetPixelColor call -- Show() right after Begin() would push
    // whatever garbage was already sitting there to the physical LEDs,
    // producing a brief flash of a random/wrong color before any real
    // effect (e.g. the wake-up blue fade-in) gets a chance to paint over
    // it. Clear every pixel to black first so the very first Show() is
    // deliberately blank, not garbage.
    for (uint16_t i = 0; i < _pixelCount; i++) _bus.SetPixelColor(i, RgbColor(0, 0, 0));
    _bus.Show();
    _framesSent++;
  }

  // Sets the active effect. Does not take ownership or allocate — pass a
  // reference to an effect object the caller constructed once and keeps
  // alive for as long as it might be used again.
  void setEffect(LedEffect &effect) { _effect = &effect; }

  // Stops ticking any effect; the buffer keeps whatever it last held until
  // the next setEffect()/rawBuffer() write. Use effect-less black fill via
  // a shared SolidEffect(black) instance instead if you want tick() to keep
  // rendering solid black every frame.
  void clearEffect() { _effect = nullptr; }

  // Ticks the active effect (if any), then pushes the buffer to the strip
  // and calls Show() exactly once. Call every loop iteration, and in any
  // blocking wait loop that needs the LED to keep animating (e.g. waiting
  // on a one-shot effect's isDone(), or pumping audioLoopTick() alongside
  // a continuous effect).
  //
  // v2.2.0: after setFrameLimit(), the frame is sent only when it differs
  // from the last frame sent and the minimum interval is over (see
  // led_frame_gate.h); the effect itself still ticks on every call, so its
  // timing is unchanged. Without setFrameLimit(): v2.1.x, a frame per call.
  //
  // Returns the active effect's boundary-event flag (see LedEffect::tick),
  // or false if no effect is active.
  bool tick() {
    uint32_t now = millis();
    bool boundary = _effect ? _effect->tick(_buffer, _pixelCount, now) : false;
    if (!_gate.enabled()) {
      for (uint16_t i = 0; i < _pixelCount; ++i) _bus.SetPixelColor(i, _buffer[i]);
      _bus.Show();
      _framesSent++;
      return boundary;
    }
    _offer(now);
    return boundary;
  }

  // v2.2.0 (opt-in): cap the frame rate and/or skip unchanged frames.
  // minIntervalMs 33 = at most 30 frames/s; skipUnchanged = a frame identical
  // to the last one sent is never re-sent (steady colour = no transmissions).
  // Call after begin(). minIntervalMs 0 + skipUnchanged false = off again.
  // Returns false if the gate couldn't allocate its frame copy (then off).
  bool setFrameLimit(uint16_t minIntervalMs, bool skipUnchanged = true) {
    if (!_pack) _pack = new uint8_t[(size_t)_pixelCount * 3];
    return _gate.configure((size_t)_pixelCount * 3, minIntervalMs, skipUnchanged);
  }

  // v2.2.0: a changed frame is waiting for the rate cap (tick() deferred it).
  bool framePending() const { return _gate.pending(); }

  // v2.2.0: sends a deferred frame now, waiting out the rest of the min
  // interval (at most minIntervalMs) first. Call at the end of a blocking
  // animation so its last frame is on the strip before the code moves on.
  // No-op without setFrameLimit() or when nothing is pending. Returns true if
  // a frame went out.
  bool flush() {
    if (!_gate.enabled() || !_gate.pending()) return false;
    uint32_t w = _gate.waitMs(millis());
    if (w) delay(w);
    return _offer(millis()) == LED_FRAME_SEND;
  }

  // v2.2.0: forget the last frame sent, so the next one goes out even if it
  // is identical. Call when the strip's real state changed behind the gate:
  // its power was switched, or rawBus() was written directly.
  void invalidateFrame() { _gate.invalidate(); }

  // v2.2.0: frames actually transmitted by tick()/flush()/begin() (Show()
  // calls that sent data), and the gate's counters.
  uint32_t framesSent() const { return _framesSent; }
  const LedFrameGate &frameGate() const { return _gate; }

  bool isEffectDone() const { return _effect ? _effect->isDone() : true; }

  uint16_t pixelCount() const { return _pixelCount; }

  // Escape hatch for direct pixel addressing that the effect system
  // deliberately doesn't support (e.g. StoryBox's arbitrary icon bitmaps on
  // the matrix, which aren't a uniform colour/animation over the whole
  // strip). Call clearEffect() first so tick() doesn't overwrite these
  // writes on the next frame, then either call rawBus().Show() directly for
  // an immediate one-off render, or keep calling strip.tick() (with no
  // effect active it will just re-Show() the buffer as last written).
  NeoPixelBus<T_COLOR_FEATURE, T_METHOD> &rawBus() { return _bus; }
  RgbColor *rawBuffer() { return _buffer; }

private:
  // Gate the current buffer; send it if the gate says so.
  LedFrameVerdict _offer(uint32_t now) {
    for (uint16_t i = 0; i < _pixelCount; ++i) {
      _pack[i * 3 + 0] = _buffer[i].R;
      _pack[i * 3 + 1] = _buffer[i].G;
      _pack[i * 3 + 2] = _buffer[i].B;
    }
    LedFrameVerdict v = _gate.offer(_pack, now);
    if (v == LED_FRAME_SEND) {
      for (uint16_t i = 0; i < _pixelCount; ++i) _bus.SetPixelColor(i, _buffer[i]);
      _bus.Show();
      _framesSent++;
    }
    return v;
  }

  NeoPixelBus<T_COLOR_FEATURE, T_METHOD> _bus;
  RgbColor *_buffer;
  uint16_t  _pixelCount;
  LedEffect *_effect = nullptr;
  LedFrameGate _gate;               // v2.2.0, off until setFrameLimit()
  uint8_t  *_pack = nullptr;        // v2.2.0: buffer as R,G,B bytes for the gate
  uint32_t  _framesSent = 0;        // v2.2.0
};

// ─── Built-in effects ─────────────────────────────────────────────────────

// Solid fill, no animation. reset() to change colour without a new instance.
class SolidEffect : public LedEffect {
public:
  explicit SolidEffect(RgbColor color = RgbColor(0, 0, 0)) : _color(color) {}
  void reset(RgbColor color) { _color = color; }
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
private:
  RgbColor _color;
};

// One-shot linear cross-fade from `from` to `to` over durationMs, then holds
// at `to`. isDone() true once the fade completes. reset() to start a new
// fade (e.g. from the colour currently shown to a new target).
class FadeEffect : public LedEffect {
public:
  FadeEffect() {}
  FadeEffect(RgbColor from, RgbColor to, uint16_t durationMs) { reset(from, to, durationMs); }
  void reset(RgbColor from, RgbColor to, uint16_t durationMs);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
  bool isDone() const override { return _done; }
private:
  RgbColor _from{0, 0, 0}, _to{0, 0, 0};
  uint16_t _durationMs = 0;
  uint32_t _startMs = 0;
  bool     _started = false;
  bool     _done = true;
};

// Continuous breathing pulse between `low` and `high` with the given period.
// reset() to change colours/speed without a new instance.
class PulseEffect : public LedEffect {
public:
  PulseEffect() {}
  PulseEffect(RgbColor low, RgbColor high, uint16_t periodMs) { reset(low, high, periodMs); }
  void reset(RgbColor low, RgbColor high, uint16_t periodMs);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
private:
  RgbColor _low{0, 0, 0}, _high{0, 0, 0};
  uint16_t _periodMs = 1000;
  uint32_t _startMs = 0;
  bool     _started = false;
  uint32_t _lastElapsedInPeriod = 0;   // for boundary-event (cycle-complete) detection
  bool     _hasPrevElapsed = false;    // guards against a false boundary on the first tick
};

// Continuous rainbow cycle across the strip's pixels, at the given period
// per full cycle and HSV brightness ceiling. reset() to change speed/cap.
class RainbowEffect : public LedEffect {
public:
  RainbowEffect() {}
  RainbowEffect(uint16_t periodMs, uint8_t maxBrightness = 255) { reset(periodMs, maxBrightness); }
  void reset(uint16_t periodMs, uint8_t maxBrightness = 255);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
private:
  uint16_t _periodMs = 2000;
  uint8_t  _maxBrightness = 255;
  uint32_t _startMs = 0;
  bool     _started = false;
};

// One-shot blink: on/off `times` times, then holds dark. isDone() true once
// all cycles complete. reset() to re-arm with new (or the same) parameters.
class BlinkEffect : public LedEffect {
public:
  BlinkEffect() {}
  BlinkEffect(RgbColor color, uint16_t onMs, uint16_t offMs, uint16_t times) {
    reset(color, onMs, offMs, times);
  }
  void reset(RgbColor color, uint16_t onMs, uint16_t offMs, uint16_t times);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
  bool isDone() const override { return _done; }
private:
  RgbColor _color{0, 0, 0};
  uint16_t _onMs = 0, _offMs = 0, _times = 0;
  uint32_t _phaseStartMs = 0;
  uint16_t _cyclesDone = 0;
  bool     _started = false;
  bool     _inOnPhase = true;
  bool     _done = true;
};

// Sparkle: continuously spawns random pixels at full intensity and fades
// them out. Continuous (isDone() always false). Allocates its own per-pixel
// intensity buffer sized to the strip on first tick(); reset() to change
// colour/timing without reallocating.
class ParticlesEffect : public LedEffect {
public:
  ParticlesEffect() {}
  ParticlesEffect(RgbColor color, uint16_t spawnIntervalMs, uint16_t fadeIntervalMs,
                   uint8_t maxBrightness = 255) {
    reset(color, spawnIntervalMs, fadeIntervalMs, maxBrightness);
  }
  ~ParticlesEffect() override;
  void reset(RgbColor color, uint16_t spawnIntervalMs, uint16_t fadeIntervalMs,
             uint8_t maxBrightness = 255);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
private:
  RgbColor  _color{0, 0, 0};
  uint16_t  _spawnIntervalMs = 0, _fadeIntervalMs = 0;
  uint8_t   _maxBrightness = 255;
  uint8_t  *_intensity = nullptr;   // per-pixel fade level, allocated to strip size on first tick
  uint16_t  _allocatedCount = 0;
  uint32_t  _lastSpawnMs = 0, _lastFadeMs = 0;
};

// Static progress bar: `completed`/`total` fraction lit in `color`, with the
// partial (fractional) pixel dimmed proportionally. Not time-driven — call
// setProgress() whenever the value changes; tick() just re-renders it every
// frame (cheap: no allocation, no animation state to advance).
class ProgressEffect : public LedEffect {
public:
  explicit ProgressEffect(RgbColor color = RgbColor(0, 0, 0)) : _color(color) {}
  void setProgress(int completed, int total, RgbColor color) {
    _completed = completed; _total = total; _color = color;
  }
  void setProgress(int completed, int total) { _completed = completed; _total = total; }
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
private:
  RgbColor _color;
  int _completed = 0, _total = 1;
};

// One-shot rainbow swirl confirmation: fade in, full-brightness swirl, fade
// out — matches the original ledRainbowConfirmation() timing/shape.
// isDone() true once the fade-out completes. reset() to re-arm.
class RainbowConfirmEffect : public LedEffect {
public:
  RainbowConfirmEffect() {}
  explicit RainbowConfirmEffect(uint8_t maxBrightness, uint16_t totalMs = 1500,
                                 uint16_t fadeMs = 250) {
    reset(maxBrightness, totalMs, fadeMs);
  }
  void reset(uint8_t maxBrightness, uint16_t totalMs = 1500, uint16_t fadeMs = 250);
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override;
  bool isDone() const override { return _done; }
private:
  uint8_t  _maxBrightness = 255;
  uint16_t _totalMs = 1500, _fadeMs = 250;
  uint32_t _startMs = 0;
  bool     _started = false;
  bool     _done = true;
};

// Dim a packed colour by a 0-255 brightness scale. Free function kept for
// call sites building a colour before configuring an effect (e.g.
// solid.reset(ledDim(baseColor, batteryPct))).
RgbColor ledDim(RgbColor color, uint8_t brightness);

// ─── Blocking effect-driver helpers ──────────────────────────────────────
//
// Thin, generic wrappers over FadeEffect/BlinkEffect that spin-tick a strip
// until the effect finishes -- the exact pattern TalkieClockie's
// ledFadeToBlocking()/ledBlinkBlocking() hand-wrote locally (StoryBox's
// led_util.cpp separately hand-wrote its own crossfade/blink-N helpers by
// manipulating rawBuffer() directly, not through this effect system).
// Templated the same way LedStrip itself is, since each product's strip is
// a different NeoPixelBus<ColorFeature, Method> instantiation. Callers
// still own the FadeEffect/BlinkEffect instance (no allocation here) --
// pass the same reusable instance you'd otherwise call strip.setEffect()
// with directly.
//
// tickDelayMs matches the ~4ms cadence both existing hand-rolled versions
// used (TalkieClockie's ledFade cadence); pass 0 to tick as fast as
// possible instead.
template <typename T_COLOR_FEATURE, typename T_METHOD>
void ledFadeToBlocking(LedStrip<T_COLOR_FEATURE, T_METHOD> &strip, FadeEffect &fade,
                       RgbColor to, uint16_t durationMs, uint8_t tickDelayMs = 4) {
  RgbColor *buf = strip.rawBuffer();
  RgbColor from = strip.pixelCount() > 0 ? buf[0] : RgbColor(0, 0, 0);
  fade.reset(from, to, durationMs);
  strip.setEffect(fade);
  while (!strip.isEffectDone()) {
    strip.tick();
    if (tickDelayMs) delay(tickDelayMs);
  }
  strip.flush();   // v2.2.0: the final frame may have been deferred by setFrameLimit()
}

template <typename T_COLOR_FEATURE, typename T_METHOD>
void ledBlinkBlocking(LedStrip<T_COLOR_FEATURE, T_METHOD> &strip, BlinkEffect &blink,
                      RgbColor color, uint16_t onMs, uint16_t offMs, uint16_t times,
                      uint8_t tickDelayMs = 4) {
  blink.reset(color, onMs, offMs, times);
  strip.setEffect(blink);
  while (!strip.isEffectDone()) {
    strip.tick();
    if (tickDelayMs) delay(tickDelayMs);
  }
  strip.flush();   // v2.2.0: the final frame may have been deferred by setFrameLimit()
}
