> **Vendored copy** of `exmachina-common-led-util` 2.2.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-led-util

Object-oriented NeoPixelBus-based LED animation library, shared across
TalkieClockie, TaleLight, and StoryBox.

## Why NeoPixelBus (not Adafruit_NeoPixel)

`Adafruit_NeoPixel::show()` bit-bangs with interrupts disabled for the
duration of the transmission. On a product that also plays audio via I2S,
that blocks the audio DMA refill loop and causes an audible glitch —
confirmed on TalkieClockie, where `ledParticlesAnimation()` (driven every
audio-loop iteration during playback) was the direct cause of a known
stutter. `NeoPixelBus`'s `Show()` streams pixel data via DMA independently
of the CPU, so LED animation and I2S audio can run concurrently without
either blocking the other.

## API shape

- **`LedStrip<T_COLOR_FEATURE, T_METHOD>`** — owns a `NeoPixelBus` instance
  and pixel buffer. Runs exactly **one active effect at a time**, set via
  `strip.setEffect(effect)`. Call `strip.tick()` every loop iteration (and
  in any blocking wait loop that needs the LED to keep animating).
- **Effects** (`SolidEffect`, `FadeEffect`, `PulseEffect`, `RainbowEffect`,
  `BlinkEffect`, `ParticlesEffect`, `ProgressEffect`,
  `RainbowConfirmEffect`) are plain objects — construct each one once (as a
  local or member) and pass a reference to `setEffect()`. No heap
  allocation, no ownership transfer. Effects expose a `reset()`/setter to
  reconfigure parameters for reuse instead of requiring a new instance.

### Why no segments / multi-effect-per-strip

All three products' LED call sites were audited before finalizing this
design (TaleLight's mode state machine, StoryBox's state machine,
TalkieClockie's callback-driven cues): every one of them runs exactly one
visual effect on its LED hardware at any given moment. The only real
concurrency in any of the three is **LED-with-audio** (an LED effect
ticking while `audioLoopTick()` also runs), never LED-with-LED. Non-blocking
`Show()` alone already solves that; segment/effect composition on one strip
would have added real complexity for a use case none of the three products
has. A product needing two independent LED elements animating
simultaneously (a genuinely different physical concept, not a segment)
creates two separate `LedStrip` instances and ticks each independently.

## Usage

```cpp
#include "common_led_util.h"

LedStrip<NeoGrbFeature, NeoEsp32Rmt0Ws2812xMethod> led(LED_COUNT, LED_PIN);

SolidEffect  solid;
BlinkEffect  blink;
PulseEffect  pulse(RgbColor(0,0,0), RgbColor(0,0,255), 1200);
RainbowEffect rainbow(2000, 255);

void setup() {
  led.begin();
}

void loop() {
  led.tick();
}

// Swap the active effect at any time:
solid.reset(RgbColor(255, 0, 0));
led.setEffect(solid);

blink.reset(RgbColor(255,0,0), 200, 200, 3);
led.setEffect(blink);
// poll led.isEffectDone() to know when the 3 blinks finished

led.setEffect(pulse);   // continuous, no isDone()
led.setEffect(rainbow); // continuous
```

### Direct pixel access (icons, arbitrary bitmaps)

For non-uniform pixel data the effect system doesn't model (e.g. a matrix
icon rendered from an arbitrary bitmap), call `led.clearEffect()` then
write `led.rawBuffer()` directly, followed by `led.rawBus().Show()` for an
immediate render (or just keep calling `led.tick()`, which re-shows the
buffer as last written when no effect is active).

## Add as a dependency

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-led-util.git#v2.0.0
```

## Test sketches

Two self-contained PlatformIO projects under `examples/`, each exercising
the library standalone (no product code involved) before it's wired into
any real firmware:

- **`examples/all_effects_demo/`** — cycles through every effect
  (`SolidEffect`, `FadeEffect`, `PulseEffect`, `RainbowEffect`,
  `BlinkEffect`, `ParticlesEffect`, `ProgressEffect`,
  `RainbowConfirmEffect`) on a single `LedStrip`, holding each for a few
  seconds with a Serial banner describing the expected visual result.
  One-shot effects are driven to completion and their `isEffectDone()`
  transition is logged. Also exercises `reset()` on `SolidEffect` and
  `ParticlesEffect` to confirm effect instances can be reconfigured and
  reused without leaking or requiring a new instance.
- **`examples/two_strips_demo/`** — two independent `LedStrip` instances
  (different GPIO pins, different RMT channels) each running a different
  effect at a different speed, ticked every loop iteration side by side.
  Confirms the "multiple strips, no segments needed" model: each strip's
  state is fully independent, no interference between them.

Both are generic (`esp32dev` board, GPIO 4/5) — not tied to any product's
actual pinout. Build and flash either one:

```bash
cd examples/all_effects_demo   # or examples/two_strips_demo
pio run -t upload
pio device monitor
```

Each project's `lib_deps` points at the library via `symlink://../..` (the
local checkout, two directories up), so edits to the library source take
effect on the next build without a git push/tag round-trip. Wire an actual
WS2812/WS2812B strip's data line to the pin(s) declared at the top of each
demo's `src/main.cpp` (defaults: GPIO 4 for `all_effects_demo`, GPIO 4 +
5 for `two_strips_demo`) — any ESP32 dev board works, no product-specific
hardware required. Confirm every effect's actual on-strip behavior matches
its banner/comment before wiring the library into any product's real
firmware.

## Migration note (v1 -> v2)

v1 was a free-function API wrapping `Adafruit_NeoPixel` directly
(`ledSetup`, `ledFill`, `ledBlink`, etc., all operating on one implicit
global strip). v2 is a full rewrite: object-oriented, NeoPixelBus-based,
supports multiple independent `LedStrip` instances. There is no
source-compatible upgrade path — consumers must port their call sites.
`ledDim()` is the one function carried over with an equivalent signature
(now operating on `RgbColor` instead of a packed `unsigned long`).

## v2.1.0: LedEffect::tick() returns bool (boundary events)

`LedEffect::tick()` (and `LedStrip::tick()`, which propagates it) now
returns `bool` instead of `void`. Existing call sites that discard the
return value (`led.tick();` as a bare statement) keep compiling unchanged
— this is source-compatible for every effect except code that newly wants
to read the signal.

The return value is a per-effect "boundary event", not a general-purpose
signal:
- **`PulseEffect`**: `true` exactly once each time a full
  breathe-in-breathe-out cycle completes (the tick where its position
  within the period wraps back near zero). Lets a caller count exact
  pulse cycles (e.g. "pulsate 3 times, then stop") without approximating
  via elapsed-time math.
- **Every other effect**: always `false` — no boundary concept defined.
  `isDone()` remains the mechanism for one-shot completion (`FadeEffect`,
  `BlinkEffect`, `RainbowConfirmEffect`); the two are orthogonal signals
  (a continuous effect can report per-cycle boundaries while never being
  "done").

## v2.2.0: frame limit (rate cap + no re-send of unchanged frames), opt-in

Up to v2.1.x `LedStrip::tick()` sends a whole frame on every call, even when
nothing changed. Called from a loop with no delay that is a frame every pass
(TaleLight: ~1-2 kHz, bounded only by the I2S DMA frame time of ~0.5 ms for
16 pixels) -- data bursts on the strip wire at an audio-band rate.

```cpp
led.begin();
led.setFrameLimit(33);        // at most 30 frames/s, never re-send an unchanged frame
// led.setFrameLimit(33, false) = rate cap only; setFrameLimit(0, false) = off
```

- `tick()` still runs the effect on every call (all effects are time-based,
  so their speed is unchanged), then offers the rendered frame to a
  `LedFrameGate` (`led_frame_gate.h`, pure C++, host-native tested):
  identical to the last frame sent -> nothing is sent; changed but less than
  the min interval since the last send -> deferred (the newest frame goes out
  on a later `tick()` once the interval is over); otherwise sent.
- `flush()` sends a deferred frame now, waiting out the rest of the interval
  first. `ledFadeToBlocking()` / `ledBlinkBlocking()` call it at their end so
  the final frame is on the strip when they return. Call it yourself at the end
  of any other blocking animation loop.
- `invalidateFrame()`: the next frame is sent even if identical. Call it when
  the strip's real state changed behind the gate (its power was switched, or
  `rawBus()` was written directly).
- `framesSent()` counts transmitted frames (also without a frame limit);
  `frameGate().sameSkipped()` / `.deferred()` count the gate's other outcomes.
- Without `setFrameLimit()` the behaviour is exactly v2.1.2.
- Host-native tests: `pio test -e native` in this repo (`test/test_frame_gate`).
  `common_led_util.cpp` compiles to nothing on non-Arduino builds, so a native
  consumer can use `led_frame_gate.h` from this library.
