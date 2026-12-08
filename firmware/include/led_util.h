#pragma once
#include <NeoPixelBus.h>
#include <common_led_util.h>
#include "constants.h"
#include "led_tx_stats.h"   // 3.7.41

// led_util — thin wrapper over exmachina-common-led-util's LedStrip/effect
// classes, replacing TaleLight's old bespoke Adafruit_NeoPixel-based
// led_util.cpp entirely.
//
// ─── led_util reuse-vs-port decision (deliverable 3, task 4) ───────────────
// common_led_util's real API surface (common_led_util.h) was read against
// TaleLight's OLD led_util.cpp's actual effects before deciding:
//   - LED_MODE_OFF/SOLID  -> SolidEffect (exact match: uniform fill, no anim)
//   - LED_MODE_PULSE      -> PulseEffect (breathing between two colours --
//     TaleLight only ever pulsed between black and one colour, which is
//     PulseEffect(RgbColor(0,0,0), color, periodMs), a strict subset)
//   - LED_MODE_RAINBOW    -> RainbowEffect (shifting HSV rainbow -- same
//     concept, common_led_util's version is the general form of the old
//     hand-rolled per-pixel HSV loop)
//   - ledPulseN() (blocking N-pulse cue: WiFi-erased red x3)
//                         -> ledBlinkBlocking() + BlinkEffect (blocking
//     on/off N times is exactly BlinkEffect's contract, modulo TaleLight's
//     old version being a smooth fade in/out per pulse rather than a hard
//     on/off -- accepted as a cosmetic difference, not a functional one:
//     the erase confirmation just needs to be visibly distinct, not pixel-
//     identical to the old S3 firmware's exact fade curve)
//   - ledScanStep() (OTA progress: one lit pixel sweeping the strip)
//                         -> no common_led_util primitive matches this
//     (ProgressEffect fills a *contiguous run* proportional to a fraction,
//     not a single moving pixel) -- OTA/firmware-update flow is out of
//     scope for this migration's first cut anyway (no OTA endpoint wiring
//     was requested), so this is simply dropped rather than ported; a
//     future OTA feature can add it back via rawBuffer() if ever needed.
//   - The old cross-fade-between-every-mode-change behaviour (_startFade in
//     the old file) has no common_led_util equivalent either -- FadeEffect
//     exists but this project's main.cpp calls ledFadeToBlocking() directly
//     at the specific moments that need a fade (mirroring TalkieClockie's
//     established use of that same helper) rather than baking an implicit
//     fade into every single mode transition the way the old code did.
// CONCLUSION: common_led_util's existing primitives genuinely cover every
// TaleLight lamp/pulse/rainbow/blink effect that matters for this
// migration. TaleLight's own led_util.cpp/h are DELETED (not ported) --
// this file is a thin, TaleLight-shaped call surface over the shared
// library instead, matching how StoryBox already uses common_led_util.

extern LedStrip<NeoGrbFeature, NeoEsp32I2s1800KbpsMethod> led;

// Persistent LED modes -- same four states TaleLight's old code exposed,
// now backed by common_led_util's effect objects instead of hand-rolled
// per-mode animation code.
enum LedMode {
  LED_MODE_OFF,
  LED_MODE_SOLID,     // steady color (lamp)
  LED_MODE_PULSE,     // breathing pulse (provisioning blue)
  LED_MODE_RAINBOW,   // shifting rainbow (playback)
  LED_MODE_PULSE_GAP, // 3.7.37: new-tales purple -- slow breathe, then dark (LED_NEWMSG_*)
  LED_MODE_BREATHE,   // 3.7.62: charging -- sine breathing between two scales of one colour (ledSetBreathe())
};

void setupLed();
// 3.7.41: the strip's power changed (rail_power.cpp): the next frame is sent
// even if it equals the last one sent (LedStrip::invalidateFrame()).
void ledForceNextFrame();
// 3.7.41: cumulative counters for ev=ledtx (led_tx_stats.h): frames sent
// (incl. the silent-sync blink), frames skipped as unchanged, frames deferred
// by the 30 fps cap.
LedTxCounters ledTxCounters();
void ledSetMode(LedMode mode, uint32_t color = 0);
void ledTick();

// Drive a pending cross-fade to completion (blocking). For call sites that
// enter a long blocking operation right after a mode/color change.
void ledFadeToBlocking(uint32_t toColor, uint16_t durationMs = LED_FADE_MS);

// Non-blocking crossfade to toColor (driven by ledTick() from loop()), for
// touch-driven lamp changes: a blocking fade stops touch sampling. Records
// toColor as the current mode/colour (0 = LED_MODE_OFF).
void ledFadeTo(uint32_t toColor, uint16_t durationMs = LED_FADE_MS);
// Blocks until a running ledFadeTo() fade has finished (no-op otherwise).
void ledFinishFade();

// Blocking fade from whatever's CURRENTLY lit on the strip -- pixel by
// pixel, not a single scalar colour -- down to black. Unlike
// ledFadeToBlocking (whose FadeEffect flattens every pixel to a single
// interpolated colour on its first tick), this works correctly for any
// mode, including LED_MODE_RAINBOW where every pixel is a different hue.
void ledFadeOutBlocking(uint16_t durationMs = LED_FADE_MS);

// Global strip brightness from the server config (0-100% -> 0-255).
void ledSetBrightnessPct(uint8_t pct);

// Blocking on/off blink cue (count of them), then restores the previous mode.
void ledPulseN(uint32_t color, int count);

// ─── OTA/content-sync progress scans ───────────────────────────────────────
// common_led_util's effect system has no moving-pixel scan primitive (see
// its header: ProgressEffect fills a contiguous run proportional to a
// fraction, not a single moving pixel) -- these use LedStrip::rawBuffer()
// directly, matching the old ESP32-S3 TaleLight's ledScanStep()/ledScanMulti()
// shape. Each call clearEffect()s first so ledTick()'s regular effect
// rendering doesn't overwrite the scan frame; whichever mode was active
// before is NOT automatically restored (call ledSetMode() again once the
// scan sequence ends, same as the old code's call sites already do).
//
// ledScanSingle: one lit pixel at position (percent/100 * pixelCount).
// ledScanMulti: `pixelCount` consecutive lit pixels starting at that
// position (clamped, not wrapped, matching old TaleLight's behaviour).
void ledScanSingle(uint32_t color, int percent);
void ledScanMulti(uint32_t color, int percent, int pixelCount);

// Same shape as ledScanMulti but driven by a raw step counter (not a 0-100
// percent) -- wraps every pixelCount() steps and keeps moving for as many
// calls as the caller makes. Use this instead of ledScanMulti wherever the
// number of progress calls isn't naturally bounded to 0-100 laid out over
// exactly one lap (e.g. firmware-update progress).
void ledScanMultiStep(uint32_t color, uint32_t step, int numPixels);

// Immediate solid fill, no fade -- syncs the internal mode/color state so a
// later ledSetMode()/ledFadeToBlocking() fades FROM this colour, not a
// stale one. Needed after ledScanSingle/ledScanMulti (which bypass that
// state entirely) to hand off to a normal fade cleanly.
void ledSetSolidImmediate(uint32_t color);

// ─── 3.7.31: silent mode (hourly silent content sync) ──────────────────────
// ledSetSilent(true): no led_util call pushes a frame to the strip or
// announces an LED change to the touch tracker until ledSetSilent(false);
// blocking fades/pulses return at once. Bookkeeping (mode, colour,
// brightness) still follows the calls, so the next ledTick() after leaving
// silent mode shows what they asked for.
void ledSetSilent(bool on);
// 3.7.62: charging indication. `color` breathes (sine, charge_state.h
// breatheValue()) between loX1000 and hiX1000 thousandths of itself, BEFORE
// the brightness % (applied per frame, so a brightness change keeps the
// phase), starting at startX1000 and rising. Re-applying the same colour /
// range / period keeps the phase (applyLeds() runs from ~30 places); a new
// range starts a new phase at startX1000. Channels clamp at 255.
void ledSetBreathe(uint32_t color, uint16_t loX1000, uint16_t hiX1000, uint16_t startX1000, uint32_t periodMs);
bool ledSilent();
// The sync-in-progress blink frame: pixel idx green (0, g, 0), the rest off,
// pushed straight to the bus. Only for the blink task while silent.
void ledSilentSinglePixel(int idx, uint8_t g);
