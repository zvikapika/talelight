#include "led_util.h"
#include "touch_sense.h"   // 3.7.26: strip changes move the touch baseline (F1)
#include "pulse_timing.h"  // 3.7.37: new-tales gap pulse
#include "led_layout.h"    // 3.7.58: every positional pattern derives from LED_COUNT
#include "charge_state.h"  // 3.7.62: breatheValue()

// GRB-order strip on this board, driven via I2S1 DMA -- see
// exmachina-common-led-util's header comment for why NeoPixelBus (not
// Adafruit_NeoPixel) is required: its Show() is DMA-driven and
// non-blocking, so LED animation never stalls the I2S0 audio DMA refill
// loop the way Adafruit_NeoPixel's bit-banged Show() would.
LedStrip<NeoGrbFeature, NeoEsp32I2s1800KbpsMethod> led(LED_COUNT, LED_PIN);

static LedMode  _mode  = LED_MODE_OFF;
static uint32_t _color = 0;
// True while a ledFadeTo() crossfade may still be running (see ledFinishFade()).
static bool     _fadeToActive = false;
// Server-driven device brightness (0-100%), applied uniformly to every
// colour this file hands to common_led_util -- lamp, pulse, rainbow, and
// the raw-buffer scan/fade helpers below. common_led_util's effects have
// no brightness knob of their own (each just writes full-scale colours),
// so every entry point here dims its input colour by this percentage
// before handing it off, exactly once, rather than relying on any one
// effect class to do it.
static uint8_t  _brightnessPct = 100;

// 3.7.26 (docs/touch.md F1): the strip's current (VBAT_SW, the touch lead
// runs 4.2 mm behind the LED band) is one of the state changes that move the
// untouched touch reading. Tell the touch tracker whenever what the strip
// shows changes -- mode, colour or brightness -- not on the re-applies
// applyLeds() does all the time with the same values. extraMs = how long
// the change itself takes (a fade). PULSE/RAINBOW keep changing after their
// start; only the start is announced.
static LedMode  _nMode = (LedMode)-2;
static uint32_t _nColor = 0xFFFFFFFFu;
static uint8_t  _nBright = 0xFF;

// 3.7.31: silent mode (the hourly silent sync). While set, nothing in this
// file pushes a frame to the strip (no led.tick()/Show(), blocking fades and
// pulses return at once) and no LED state change is announced to the touch
// tracker -- the strip physically doesn't change. Mode/colour/brightness
// bookkeeping still follows every call, so the first ledTick() after
// ledSetSilent(false) shows exactly what the calls asked for. The only frames
// while silent come from ledSilentSinglePixel() (the sync-in-progress blink
// task, then the strip's sole user).
static volatile bool _silent = false;
// 3.7.41: frames ledSilentSinglePixel() pushed (the blink task; loop-task
// frames are counted by LedStrip::framesSent()).
static volatile uint32_t _silentFrames = 0;
void ledSetSilent(bool on) {
  // 3.7.41: the blink task wrote the bus directly while silent, so the frame
  // gate's "last frame sent" no longer matches the strip: re-send the next one.
  if (!on && _silent) led.invalidateFrame();
  _silent = on;
}
bool ledSilent() { return _silent; }

static void noteLed(uint32_t extraMs) { if (!_silent) touchSenseNoteStateChange(TSTEP_LED, extraMs); }
static void noteLedIfChanged(uint32_t extraMs) {
  if (_silent) return;
  if (_mode == _nMode && _color == _nColor && _brightnessPct == _nBright) return;
  _nMode = _mode; _nColor = _color; _nBright = _brightnessPct;
  noteLed(extraMs);
}
// Every led.tick() in this file goes through here.
static void _show() { if (!_silent) led.tick(); }

// Rainbow fade-in: once ledSetMode(RAINBOW) is entered, whatever mode
// change/fade the caller is separately driving (ledFadeOutBlocking then
// applyLeds(), same as old TaleLight) lands on a black strip first as
// usual. Rather than cut straight to full-brightness rainbow the instant
// that happens, this ramps the rainbow's own brightness from 0 to full
// over LED_FADE_MS, driving the raw buffer directly (bypassing
// RainbowEffect, which has no brightness ramp of its own) until the ramp
// completes, then handing off to the real effect.
static bool     _rainbowFadingIn      = false;
static uint32_t _rainbowFadeInStartMs = 0;
// RainbowEffect's own reset() params, kept so the real effect can be handed
// off to once the fade-in ramp completes, with the exact same period/
// brightness it would have used had it started immediately.
static uint16_t _rainbowPeriodMs      = 0;
static uint8_t  _rainbowMaxBrightness = 0;

// 3.7.37: new-tales breathing with a dark gap (LED_MODE_PULSE_GAP): fade in
// LED_NEWMSG_RAMP_MS, fade out LED_NEWMSG_RAMP_MS, dark LED_NEWMSG_DARK_MS,
// repeat (pulse_timing.cpp). Same black -> colour lerp as PulseEffect.
// Non-blocking: ledTick() renders whatever the clock says. setHigh() changes
// the colour/brightness without restarting the cycle: applyLeds() re-applies
// the mode (via ledSetBrightnessPct) at every state change, and each re-apply
// used to restart the old pulse from black.
class GapPulseEffect : public LedEffect {
public:
  void reset(RgbColor high, uint32_t rampMs, uint32_t darkMs) {
    _high = high; _rampMs = rampMs; _darkMs = darkMs; _started = false;
  }
  void setHigh(RgbColor high) { _high = high; }
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override {
    if (!_started) { _started = true; _startMs = nowMs; }
    uint8_t t = gapPulseLevel(nowMs - _startMs, _rampMs, _darkMs);
    RgbColor c((uint16_t)_high.R * t / 255, (uint16_t)_high.G * t / 255, (uint16_t)_high.B * t / 255);
    for (uint16_t i = 0; i < count; i++) pixels[i] = c;
    return false;
  }
private:
  RgbColor _high{0, 0, 0};
  uint32_t _rampMs = 1, _darkMs = 0, _startMs = 0;
  bool     _started = false;
};

static SolidEffect   _solid;
static PulseEffect    _pulse;
static GapPulseEffect _gapPulse;

// 3.7.62: charging breathing (see ledSetBreathe()). The brightness % is read
// per frame, so ledSetBrightnessPct() (applyLeds() calls it every time) never
// restarts the phase.
class BreatheEffect : public LedEffect {
public:
  void reset(uint32_t color, uint16_t lo, uint16_t hi, uint16_t start, uint32_t periodMs) {
    _color = color; _lo = lo; _hi = hi; _start = start; _periodMs = periodMs; _started = false;
  }
  bool same(uint32_t color, uint16_t lo, uint16_t hi, uint32_t periodMs) const {
    return color == _color && lo == _lo && hi == _hi && periodMs == _periodMs;
  }
  void setPct(uint8_t pct) { _pct = pct; }
  bool tick(RgbColor *pixels, uint16_t count, uint32_t nowMs) override {
    if (!_started) { _started = true; _startMs = nowMs; }
    const float v = breatheValue(_lo, _hi, _start, _periodMs, nowMs - _startMs) * (float)_pct / 100000.0f;
    RgbColor c(ch((_color >> 16) & 0xFF, v), ch((_color >> 8) & 0xFF, v), ch(_color & 0xFF, v));
    for (uint16_t i = 0; i < count; i++) pixels[i] = c;
    return false;
  }
private:
  static uint8_t ch(uint32_t full, float scale) {
    const float x = (float)full * scale + 0.5f;
    return x >= 255.0f ? 255 : x <= 0.0f ? 0 : (uint8_t)x;
  }
  uint32_t _color = 0, _periodMs = 1, _startMs = 0;
  uint16_t _lo = 0, _hi = 0, _start = 0;
  uint8_t  _pct = 100;
  bool     _started = false;
};
static BreatheEffect  _breathe;
// The gap pulse is the strip's live effect and its cycle should continue
// (a forced re-apply of the same colour keeps the phase). Cleared by every
// other path that takes the strip over.
static bool           _gapActive = false;
static uint32_t       _gapColor  = 0;
static RainbowEffect  _rainbow;
static FadeEffect     _fade;
static BlinkEffect    _blink;

static RgbColor _toRgb(uint32_t c) {
  return RgbColor((uint8_t)((c >> 16) & 0xFF), (uint8_t)((c >> 8) & 0xFF), (uint8_t)(c & 0xFF));
}

// Converts + dims in one step -- the single choke point every colour must
// pass through before reaching common_led_util, so _brightnessPct applies
// uniformly no matter which entry point (mode change, fade, scan) painted
// it.
static RgbColor _toRgbDimmed(uint32_t c) {
  return ledDim(_toRgb(c), (uint8_t)((uint16_t)255 * _brightnessPct / 100));
}

void setupLed() {
  led.begin();
  // 3.7.41: at most 30 frames/s, and no frame identical to the last one sent
  // (constants.h LED_MIN_FRAME_MS). Every led.tick() below goes through it.
  led.setFrameLimit(LED_MIN_FRAME_MS, true);
}

// 3.7.41: the strip lost (rail off) or regained (rail on, dark) power, so
// what it shows is no longer the last frame sent: send the next one anyway.
void ledForceNextFrame() { led.invalidateFrame(); }

LedTxCounters ledTxCounters() {
  const LedFrameGate &g = led.frameGate();
  return LedTxCounters{led.framesSent() + _silentFrames, g.sameSkipped(), g.deferred()};
}

void ledSetMode(LedMode mode, uint32_t color) {
  if (mode == _mode && color == _color) return;
  _fadeToActive = false;   // an explicit mode change replaces a ledFadeTo() fade
  _mode  = mode;
  _color = color;
  if (mode != LED_MODE_RAINBOW) _rainbowFadingIn = false;   // e.g. paused mid ramp
  bool keepGapPhase = (mode == LED_MODE_PULSE_GAP && _gapActive && _gapColor == color);
  _gapActive = (mode == LED_MODE_PULSE_GAP);
  _gapColor  = color;

  switch (mode) {
    case LED_MODE_OFF:
      _solid.reset(RgbColor(0, 0, 0));
      led.setEffect(_solid);
      break;
    case LED_MODE_SOLID:
      _solid.reset(_toRgbDimmed(color));
      led.setEffect(_solid);
      break;
    case LED_MODE_PULSE:
      // TaleLight only ever pulses between black and one colour -- see
      // led_util.h's reuse-decision comment.
      _pulse.reset(RgbColor(0, 0, 0), _toRgbDimmed(color), LED_PULSE_STEP_MS * (255 / LED_PULSE_SPEED));
      led.setEffect(_pulse);
      break;
    case LED_MODE_PULSE_GAP:
      if (keepGapPhase) _gapPulse.setHigh(_toRgbDimmed(color));
      else _gapPulse.reset(_toRgbDimmed(color), LED_NEWMSG_RAMP_MS, LED_NEWMSG_DARK_MS);
      led.setEffect(_gapPulse);
      break;
    case LED_MODE_BREATHE:   // 3.7.62: only re-applied here (ledSetBrightnessPct); the range comes from ledSetBreathe()
      _breathe.setPct(_brightnessPct);
      led.setEffect(_breathe);
      break;
    case LED_MODE_RAINBOW:
      // Fade in from black over LED_FADE_MS rather than cutting straight to
      // full brightness -- caller is expected to have already faded
      // whatever was showing before (lamp/off) to black first, e.g.
      // ledFadeOutBlocking(LED_FADE_MS) immediately before this call.
      // Held off from led.setEffect(_rainbow) until the ramp completes (see
      // ledTick) -- ledTick drives the raw buffer directly during the ramp.
      _rainbowFadingIn      = true;
      _rainbowFadeInStartMs = millis();
      _rainbowPeriodMs      = LED_RAINBOW_STEP_MS * (65536 / 512);
      _rainbowMaxBrightness = (uint8_t)((uint16_t)MAX_BRIGHTNESS * _brightnessPct / 100);
      led.clearEffect();
      break;
  }
  noteLedIfChanged(mode == LED_MODE_RAINBOW ? LED_FADE_MS : 0);
}

void ledTick() {
  if (_silent) return;   // 3.7.31: nothing reaches the strip while silent
  if (_rainbowFadingIn) {
    uint32_t elapsed = millis() - _rainbowFadeInStartMs;
    if (elapsed >= (uint32_t)LED_FADE_MS) {
      // Ramp complete -- hand off to the real effect, which starts its own
      // hue cycle fresh from full brightness (a one-tick brightness match
      // at the ramp's tail end, not worth chasing further).
      _rainbowFadingIn = false;
      _rainbow.reset(_rainbowPeriodMs, _rainbowMaxBrightness);
      led.setEffect(_rainbow);
    } else {
      // Manually drive the raw buffer at ramped-down brightness -- same
      // hue-per-pixel shape as RainbowEffect::tick, just scaled by the
      // fade-in progress. A static hue snapshot (not advancing during the
      // brief 250ms ramp) is visually indistinguishable from a moving one
      // at low brightness and keeps this simple.
      uint8_t rampedBrightness = (uint8_t)((uint32_t)elapsed * _rainbowMaxBrightness / LED_FADE_MS);
      RgbColor *buf = led.rawBuffer();
      uint16_t n = led.pixelCount();
      for (uint16_t i = 0; i < n; i++) {
        uint16_t hue = ledRainbowHue(i, n, 0);
        buf[i] = RgbColor(HsbColor(hue / 65536.0f, 1.0f, rampedBrightness / 255.0f));
      }
      led.tick();
      return;
    }
  }
  led.tick();
}

void ledFadeToBlocking(uint32_t toColor, uint16_t durationMs) {
  _gapActive = false;
  if (_silent) return;   // 3.7.31: no frames, no wait
  noteLed(durationMs);
  ledFadeToBlocking(led, _fade, _toRgbDimmed(toColor), durationMs);
}

// Non-blocking version of ledFadeToBlocking(): starts the same crossfade
// (from what pixel 0 shows now) and returns; ledTick() drives it from
// loop(). Updates _mode/_color to the target, so a following ledSetMode()
// with the same target is a no-op and doesn't cut the fade short.
// toColor == 0 is recorded as LED_MODE_OFF (what applyLeds() uses for off).
void ledFadeTo(uint32_t toColor, uint16_t durationMs) {
  _gapActive = false;
  _rainbowFadingIn = false;
  RgbColor *buf = led.rawBuffer();
  RgbColor from = led.pixelCount() > 0 ? buf[0] : RgbColor(0, 0, 0);
  _fade.reset(from, _toRgbDimmed(toColor), durationMs);
  led.setEffect(_fade);
  _mode  = toColor ? LED_MODE_SOLID : LED_MODE_OFF;
  _color = toColor;
  _fadeToActive = true;
  noteLedIfChanged(durationMs);
}

void ledFinishFade() {
  if (!_fadeToActive) return;
  if (_silent) { _fadeToActive = false; return; }   // 3.7.31
  uint32_t start = millis();
  while (!_fade.isDone() && millis() - start < (uint32_t)LED_FADE_MS * 4) {
    led.tick();
    delay(4);
  }
  led.flush();   // 3.7.41: the fade's last frame may have been deferred (30 fps cap)
  _fadeToActive = false;
}

// Blocking fade from whatever's CURRENTLY lit on the strip -- pixel by
// pixel, not a single scalar colour -- down to black. common_led_util's
// FadeEffect (used by ledFadeToBlocking above) reads buf[0] as "from" and
// fillAll()s every pixel with the interpolated result on its very first
// tick -- for LED_MODE_RAINBOW (every pixel a different hue) that means an
// instant flatten to a single flat hue (whatever pixel 0 happened to be),
// THEN a fade of that flat hue to black -- a visible cut, not a crossfade.
// This snapshots the strip's actual live per-pixel buffer once via
// rawBuffer() and dims every pixel individually from its own real colour.
void ledFadeOutBlocking(uint16_t durationMs) {
  _gapActive = false;
  if (_silent) { _mode = LED_MODE_OFF; _color = 0; return; }   // 3.7.31: bookkeeping only
  noteLed(durationMs);
  led.clearEffect();   // stop any active effect from overwriting our raw writes
  uint16_t n = led.pixelCount();
  RgbColor *buf = led.rawBuffer();
  RgbColor snapshot[LED_COUNT];
  for (uint16_t i = 0; i < n && i < LED_COUNT; i++) snapshot[i] = buf[i];

  uint32_t startMs = millis();
  while (true) {
    uint32_t elapsed = millis() - startMs;
    if (elapsed >= durationMs) {
      for (uint16_t i = 0; i < n && i < LED_COUNT; i++) buf[i] = RgbColor(0, 0, 0);
      led.tick();
      led.flush();   // 3.7.41: black must be on the strip on return (30 fps cap)
      break;
    }
    uint8_t t = (uint8_t)((uint32_t)elapsed * 255 / durationMs);   // 0 -> 255 (black)
    for (uint16_t i = 0; i < n && i < LED_COUNT; i++) {
      RgbColor c = snapshot[i];
      buf[i] = RgbColor((uint16_t)c.R * (255 - t) / 255,
                        (uint16_t)c.G * (255 - t) / 255,
                        (uint16_t)c.B * (255 - t) / 255);
    }
    led.tick();
    delay(10);
  }

  _mode  = LED_MODE_OFF;
  _color = 0;
}

void ledSetBrightnessPct(uint8_t pct) {
  if (pct > 100) pct = 100;
  _brightnessPct = pct;
  // Re-render whatever mode/colour is currently active at the new
  // brightness immediately (not just on the next mode change) -- force
  // ledSetMode to re-apply by invalidating its dedupe check.
  LedMode m = _mode; uint32_t c = _color;
  _mode = (LedMode)-1;
  ledSetMode(m, c);
}

void ledPulseN(uint32_t color, int count) {
  _gapActive = false;
  if (_silent) return;   // 3.7.31: e.g. the SD-error cue during a silent sync
  noteLed((uint32_t)count * 240);
  ledBlinkBlocking(led, _blink, _toRgbDimmed(color), 120, 120, (uint16_t)count);
  // Restore whatever mode was active before the blocking cue.
  LedMode m = _mode; uint32_t c = _color;
  _mode = LED_MODE_OFF; _color = c + 1;   // force ledSetMode to re-apply
  ledSetMode(m, c);
}

// 3.7.62
void ledSetBreathe(uint32_t color, uint16_t loX1000, uint16_t hiX1000, uint16_t startX1000, uint32_t periodMs) {
  const bool keepPhase = _mode == LED_MODE_BREATHE && !_fadeToActive && _breathe.same(color, loX1000, hiX1000, periodMs);
  _fadeToActive = false;
  _gapActive = false;
  _rainbowFadingIn = false;
  if (!keepPhase) _breathe.reset(color, loX1000, hiX1000, startX1000, periodMs);
  _breathe.setPct(_brightnessPct);
  led.setEffect(_breathe);
  _mode  = LED_MODE_BREATHE;
  _color = color;
  noteLedIfChanged(0);
}

// Immediate solid fill, no fade -- syncs _mode/_color so a later
// ledSetMode()/ledFadeToBlocking() fades FROM this colour, not a stale
// one. Needed after ledScanSingle/ledScanMulti (which paint the raw
// buffer directly via _scanFill, bypassing SolidEffect/_mode/_color
// entirely) to hand off to a normal fade cleanly.
void ledSetSolidImmediate(uint32_t color) {
  _gapActive = false;
  _solid.reset(_toRgbDimmed(color));
  led.setEffect(_solid);
  _show();
  if (!_silent) led.flush();   // 3.7.41: "immediate" -- on the strip on return
  _mode  = LED_MODE_SOLID;
  _color = color;
  noteLedIfChanged(0);
}

// 3.7.23: wrap = true lights pixels past the strip end from index 0 in the
// SAME frame (ledScanMultiStep used to Show() a clipped frame and then a
// second, wrapped one -- two strip refreshes per step).
static void _scanFill(uint32_t color, int startIdx, int count, bool wrap = false) {
  _gapActive = false;
  led.clearEffect();
  RgbColor *buf = led.rawBuffer();
  uint16_t total = led.pixelCount();
  RgbColor rgb = _toRgbDimmed(color);
  for (uint16_t i = 0; i < total; i++)
    buf[i] = ledScanLit(i, startIdx, count, total, wrap) ? rgb : RgbColor(0, 0, 0);
  _show();   // pushes buf as-is (no active effect) and Show()s once (3.7.31: not while silent)
  // Keep _mode/_color in sync with what's actually on the strip (treating
  // the scan's colour as if it were a solid fill) so a later
  // ledFadeToBlocking()/ledSetMode() call crossfades FROM this colour
  // instead of whatever solid colour was active before the scan started
  // -- without this, handing off from a scan to a fade produced a hard
  // jump, not a crossfade.
  _mode  = LED_MODE_SOLID;
  _color = color;
}

void ledScanSingle(uint32_t color, int percent) {
  _scanFill(color, ledPercentIndex(percent, led.pixelCount()), 1);
}

void ledScanMulti(uint32_t color, int percent, int pixelCount) {
  _scanFill(color, ledPercentIndex(percent, led.pixelCount()), pixelCount);
}

// Same shape as ledScanMulti but driven by a raw step counter (not a 0-100
// percent) -- wraps every led.pixelCount() steps and keeps moving for as
// many calls as the caller makes. Use this instead of ledScanMulti
// wherever the number of progress calls isn't naturally bounded to 0-100
// laid out over exactly one lap (e.g. firmware-update progress, which
// needs to keep visibly moving on every single call -- with a small
// pixel count, squeezing 100 percent values onto one lap can make the
// scan barely move at all; one lap = LED_COUNT steps, 13 on the TaleLight
// band, and this function stays the right tool for any strip length).
void ledScanMultiStep(uint32_t color, uint32_t step, int numPixels) {
  int total = (int)led.pixelCount();
  if (total <= 0) return;
  // Wraps past the strip end so the scan keeps moving smoothly instead of
  // clipping at the last pixel each lap -- one Show() per step (3.7.23).
  _scanFill(color, ledScanStart(step, total), numPixels, true);
}

// 3.7.31: one frame for the silent-sync "sync in progress" blink: pixel idx
// = (0, g, 0), every other pixel off. Straight to the NeoPixelBus (I2S1 DMA:
// Show() hands the frame to DMA and returns; it waits only for a previous
// frame still being clocked out, < 1 ms for 13 pixels), bypassing the
// effects, _buffer and the silent guard. Called ONLY by the blink task, and
// only while silent mode keeps every other caller off the strip, so nothing
// else touches the bus meanwhile -- no lock shared with the sync (SD/SPI,
// Wi-Fi/lwIP, logging) is taken here.
void ledSilentSinglePixel(int idx, uint8_t g) {
  NeoPixelBus<NeoGrbFeature, NeoEsp32I2s1800KbpsMethod> &bus = led.rawBus();
  uint16_t n = led.pixelCount();
  for (uint16_t i = 0; i < n; i++) bus.SetPixelColor(i, (int)i == idx ? RgbColor(0, g, 0) : RgbColor(0, 0, 0));
  bus.Show();
  _silentFrames = _silentFrames + 1;   // 3.7.41: ev=ledtx (only this task writes it)
}
