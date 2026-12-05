#pragma once
// FW 3.7.58: strip geometry for every positional LED pattern, in one pure
// (no Arduino) place so test/test_led_layout checks it at the real LED_COUNT.
// The TaleLight band has 13 pixels (60 LED/m strip, 13 cut; LED_COUNT in
// constants.h). Nothing positional may hard-code a
// pixel index or a strip length: derive it from these helpers.
//
// Patterns and where they live:
//   - silent-sync green blink (main.cpp, SILENT_BLINK_PIXEL) -> ledCentreIndex()
//   - purple tale-download scan (1 px) and orange firmware scan (4 px)
//     (main.cpp dlScan*, led_util.cpp ledScanMultiStep) -> ledScanLit(wrap)
//   - percent scans (ledScanSingle / ledScanMulti) -> ledPercentIndex()
//   - playback rainbow fade-in ramp (led_util.cpp ledTick) -> ledRainbowHue(),
//     the same per-pixel hue spacing as common-led-util's RainbowEffect
//   - lamp levels, new-tale gap pulse, provisioning pulse, red cues: whole
//     strip, one colour -- no geometry. The OLED Game of Life is not on the
//     strip.
#include <stdint.h>

// The single centre pixel of an n-pixel strip. Odd n (13): a true centre,
// (n-1)/2 pixels on each side (index 6). Even n: the first pixel past the
// midpoint (16 -> 8), as 3.7.57 did.
constexpr int ledCentreIndex(int n) { return n > 0 ? n / 2 : 0; }

// Pixel index of a 0..100 % position (clamped) on an n-pixel strip: 0 % = 0,
// 100 % = n-1 (the last pixel, never past the end).
int ledPercentIndex(int percent, int n);

// Is pixel i lit by a `width`-pixel scan whose first pixel is at `start`?
// wrap = true: pixels past the end continue from index 0 in the same frame
// (a width >= n lights every pixel once). wrap = false: clipped at the end.
bool ledScanLit(int i, int start, int width, int n, bool wrap);

// First pixel of a step-driven scan (ledScanMultiStep): one lap = n steps.
int ledScanStart(uint32_t step, int n);

// Hue (0..65535, wraps) of pixel i in the rainbow: pixels spread one full
// hue circle evenly over the strip, offset by `offset`. Same integer math as
// common-led-util v2.2.0 RainbowEffect::tick.
uint16_t ledRainbowHue(int i, int n, uint16_t offset);
