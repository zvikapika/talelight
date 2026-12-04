// FW 3.7.41: LED strip frame limit -- pio test -e native
//
// 1. The frame gate TaleLight turns on (exmachina-common-led-util v2.2.0
//    LedFrameGate, LED_MIN_FRAME_MS 33, skip unchanged) driven by models of
//    every TaleLight animation, at the call rates the firmware ticks them:
//    frames sent per second before (every tick sent, 3.7.40) and after, plus
//    checks that animation timing is unchanged (pulse peaks, fade end, gap).
//    The effect models below use the SAME integer math as common_led_util.cpp
//    (PulseEffect / RainbowEffect colorHSV / FadeEffect lerp / BlinkEffect)
//    and TaleLight's own gapPulseLevel() (pulse_timing.cpp).
// 2. LedTxStats (src/led_tx_stats.cpp): the ev=ledtx per-minute counter.
//
// Run with -v to see the before/after table.
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include "led_frame_gate.h"
#include "led_tx_stats.h"
#include "pulse_timing.h"
#include "constants.h"

void setUp() {}
void tearDown() {}

static const int NPX = LED_COUNT;
static const size_t FB = NPX * 3;
typedef void (*RenderFn)(uint8_t *frame, uint32_t ms);

// ── Effect models (common_led_util.cpp v2.2.0 math) ─────────────────────────
static uint8_t dimByte(uint8_t c) { return (uint16_t)c * (uint8_t)((uint16_t)255 * 40 / 100) / 255; }   // owner brightness 40 %
static void fill(uint8_t *f, uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < NPX; i++) { f[i * 3] = r; f[i * 3 + 1] = g; f[i * 3 + 2] = b; }
}
static uint8_t lerp8(uint8_t a, uint8_t b, uint8_t t) { return ((uint16_t)a * (255 - t) + (uint16_t)b * t) / 255; }
static uint8_t tri(uint32_t ms, uint32_t period) {
  uint32_t e = ms % period, half = period / 2;
  return e < half ? (uint8_t)(e * 255 / half) : (uint8_t)(255 - (e - half) * 255 / half);
}
static void colorHSV(uint16_t hue, uint8_t sat, uint8_t val, uint8_t *o) {
  uint8_t region = hue / 10923;
  uint16_t remainder = (hue - (region * 10923)) * 6;
  uint8_t p = (val * (255 - sat)) >> 8;
  uint8_t q = (val * (255 - ((sat * remainder) >> 16))) >> 8;
  uint8_t t = (val * (255 - ((sat * (65535 - remainder)) >> 16))) >> 8;
  uint8_t r, g, b;
  switch (region) {
    case 0: r = val; g = t; b = p; break;
    case 1: r = q; g = val; b = p; break;
    case 2: r = p; g = val; b = t; break;
    case 3: r = p; g = q; b = val; break;
    case 4: r = t; g = p; b = val; break;
    default: r = val; g = p; b = q; break;
  }
  o[0] = r; o[1] = g; o[2] = b;
}

static const uint32_t PULSE_MS = LED_PULSE_STEP_MS * (255 / LED_PULSE_SPEED);   // 1020
// Provisioning: LED_MODE_PULSE blue (PulseEffect black -> COLOR_PROVISION).
static void rProvision(uint8_t *f, uint32_t ms) { fill(f, 0, 0, lerp8(0, dimByte(0xFF), tri(ms, PULSE_MS))); }
// New tales: LED_MODE_PULSE_GAP purple (gapPulseLevel, 1020 + 1020 + 3000 dark).
static void rNewTales(uint8_t *f, uint32_t ms) {
  uint8_t t = gapPulseLevel(ms, LED_NEWMSG_RAMP_MS, LED_NEWMSG_DARK_MS);
  fill(f, (uint16_t)dimByte(0x80) * t / 255, 0, (uint16_t)dimByte(0xFF) * t / 255);
}
// Playback: RainbowEffect, period LED_RAINBOW_STEP_MS * 128, MAX_BRIGHTNESS * 40 %.
static void rRainbow(uint8_t *f, uint32_t ms) {
  const uint32_t period = LED_RAINBOW_STEP_MS * (65536 / 512);
  const uint8_t val = (uint8_t)((uint16_t)MAX_BRIGHTNESS * 40 / 100);
  uint16_t off = (uint16_t)((uint32_t)(ms % period) * 65536 / period);
  for (int i = 0; i < NPX; i++) colorHSV(off + (uint16_t)((uint32_t)i * 65536 / NPX), 255, val, f + i * 3);
}
// Lamp level 2 (36,28,4 at 40 %) fading in over LED_FADE_MS, then steady.
static void rLampFade(uint8_t *f, uint32_t ms) {
  uint8_t t = ms >= LED_FADE_MS ? 255 : (uint8_t)(ms * 255 / LED_FADE_MS);
  fill(f, lerp8(0, 36, t), lerp8(0, 28, t), lerp8(0, 4, t));
}
static void rLampSteady(uint8_t *f, uint32_t) { fill(f, 36, 28, 4); }
static void rOff(uint8_t *f, uint32_t) { fill(f, 0, 0, 0); }
// Sync: ledFadeToBlocking(COLOR_SYNC_BLUE, 400) then green, 400 ms each.
static void rSyncBlueGreen(uint8_t *f, uint32_t ms) {
  uint8_t B = dimByte(0xFF);
  if (ms < 400) { uint8_t t = ms * 255 / 400; fill(f, 0, 0, lerp8(0, B, t)); return; }
  ms -= 400;
  uint8_t t = ms >= 400 ? 255 : ms * 255 / 400;
  fill(f, 0, lerp8(0, B, t), lerp8(B, 0, t));
}
// Status flash: ledPulseN(red, 3) -- BlinkEffect 120 on / 120 off.
static void rRedFlash(uint8_t *f, uint32_t ms) {
  bool on = (ms % 240) < 120 && ms < 720;
  fill(f, on ? dimByte(0xFF) : 0, 0, 0);
}
// Download (purple, 1 px) / OTA (orange, 4 px) scans: one step per
// DL_LED_MIN_INTERVAL_MS at full link speed (dlScanBytes()).
static void scan(uint8_t *f, uint32_t ms, uint8_t r, uint8_t g, uint8_t b, int w) {
  fill(f, 0, 0, 0);
  uint32_t step = ms / DL_LED_MIN_INTERVAL_MS;
  for (int i = 0; i < w; i++) { int idx = (int)((step + i) % NPX); f[idx * 3] = r; f[idx * 3 + 1] = g; f[idx * 3 + 2] = b; }
}
static void rDownloadScan(uint8_t *f, uint32_t ms) { scan(f, ms, dimByte(0x80), 0, dimByte(0xFF), 1); }
static void rOtaScan(uint8_t *f, uint32_t ms) { scan(f, ms, dimByte(0xFF), dimByte(0x80), 0, 4); }

// ── Simulation: tick every tickUs (the caller's rate), gate on or off ───────
struct SimResult { uint32_t sent; double fps; };
static SimResult simulate(RenderFn fn, uint32_t durMs, uint32_t tickUs, bool gated,
                          uint32_t *sentAtMs = nullptr, uint8_t (*sentFrames)[FB] = nullptr, uint32_t cap = 0) {
  LedFrameGate g;
  if (gated) g.configure(FB, LED_MIN_FRAME_MS, true);
  uint8_t f[FB];
  uint32_t sent = 0;
  for (uint64_t us = 0; us < (uint64_t)durMs * 1000; us += tickUs) {
    uint32_t ms = (uint32_t)(us / 1000);
    fn(f, ms);
    if (g.offer(f, ms) == LED_FRAME_SEND) {
      if (sentAtMs && sent < cap) { sentAtMs[sent] = ms; if (sentFrames) memcpy(sentFrames[sent], f, FB); }
      sent++;
    }
  }
  return SimResult{sent, sent * 1000.0 / durMs};
}

struct Row { const char *name; RenderFn fn; uint32_t durMs; uint32_t tickUs; const char *rate; };
// 3.7.40 tick rates: loop() and the Wi-Fi portal wait loop call ledTick() with
// no delay -- bounded by the I2S1 DMA time of one frame (16 px x 24 bit x
// 1.25 us + 50 us reset = 0.53 ms -> ~1.9 kHz); modelled as a 1 kHz loop.
// ledFadeToBlocking/ledBlinkBlocking: tick + delay(4) ~ 4.5 ms;
// ledFadeOutBlocking: delay(10).
static const Row kRows[] = {
  {"provisioning pulse (portal loop)", rProvision, 10200, 1000, "1 kHz"},
  {"new-tales purple gap pulse", rNewTales, 10080, 1000, "1 kHz"},
  {"playback rainbow", rRainbow, 9600, 1000, "1 kHz"},
  {"lamp fade-in 250 ms (non-blocking)", rLampFade, 250, 1000, "1 kHz"},
  {"steady lamp level 2", rLampSteady, 10000, 1000, "1 kHz"},
  {"lamp off (dark)", rOff, 10000, 1000, "1 kHz"},
  {"sync blue -> green fades (blocking)", rSyncBlueGreen, 800, 4500, "222 Hz"},
  {"red status flash x3 (blocking)", rRedFlash, 720, 4500, "222 Hz"},
  {"purple download scan", rDownloadScan, 10000, 1000, "1 kHz"},
  {"orange OTA scan", rOtaScan, 10000, 1000, "1 kHz"},
};

static void test_fps_table_and_cap() {
  printf("\n%-38s %8s %12s %12s\n", "animation (tick rate)", "", "3.7.40 fps", "3.7.41 fps");
  for (const Row &r : kRows) {
    SimResult before = simulate(r.fn, r.durMs, r.tickUs, false);
    SimResult after = simulate(r.fn, r.durMs, r.tickUs, true);
    printf("%-38s %8s %12.1f %12.1f\n", r.name, r.rate, before.fps, after.fps);
    // Hard cap: never more than one frame per LED_MIN_FRAME_MS (+ the first).
    TEST_ASSERT_TRUE_MESSAGE(after.sent <= r.durMs / LED_MIN_FRAME_MS + 1, r.name);
    TEST_ASSERT_TRUE(after.sent <= before.sent);
  }
}

static void test_steady_lamp_and_dark_send_one_frame_only() {
  // The first frame after setup / an invalidate, then nothing for 10 s.
  TEST_ASSERT_EQUAL_UINT32(1, simulate(rLampSteady, 10000, 1000, true).sent);
  TEST_ASSERT_EQUAL_UINT32(1, simulate(rOff, 10000, 1000, true).sent);
  TEST_ASSERT_EQUAL_UINT32(10000, simulate(rLampSteady, 10000, 1000, false).sent);   // 3.7.40
}

static void test_gap_pulse_dark_gap_sends_nothing() {
  static uint32_t at[400];
  simulate(rNewTales, 5040, 1000, true, at, nullptr, 400);
  SimResult r = simulate(rNewTales, 5040, 1000, true);
  // Frames only inside the 2040 ms breathe; the one entering black at
  // 2 x 1020 ms is the last until the next cycle at 5040 ms.
  uint32_t inGap = 0;
  for (uint32_t i = 0; i < r.sent && i < 400; i++) if (at[i] > 2 * LED_NEWMSG_RAMP_MS + LED_MIN_FRAME_MS) inGap++;
  TEST_ASSERT_EQUAL_UINT32(0, inGap);
}

// Speed unchanged: the provisioning pulse still peaks every 1020 ms (510 ms
// in), the sent peak frame within one frame interval of the true peak.
static void test_pulse_period_unchanged() {
  static uint32_t at[600];
  static uint8_t fr[600][FB];
  SimResult r = simulate(rProvision, 5100, 1000, true, at, fr, 600);
  const uint8_t top = dimByte(0xFF);
  int peaks = 0;
  for (uint32_t i = 1; i + 1 < r.sent; i++) {
    uint8_t b = fr[i][2];
    if (b >= fr[i - 1][2] && b > fr[i + 1][2] && b >= top - 8) {
      uint32_t truePeak = (uint32_t)peaks * PULSE_MS + PULSE_MS / 2;
      TEST_ASSERT_UINT32_WITHIN(LED_MIN_FRAME_MS, truePeak, at[i]);
      peaks++;
    }
  }
  TEST_ASSERT_EQUAL_INT(5, peaks);   // 5100 ms / 1020 ms
}

// A 250 ms lamp fade at 30 fps: ~8 steps instead of ~250, and its final
// colour is on the strip no later than one frame interval after the end
// (LedStrip::flush() / the next tick sends a deferred last frame).
static void test_fade_reaches_target_on_time() {
  static uint32_t at[64];
  static uint8_t fr[64][FB];
  SimResult r = simulate(rLampFade, 400, 1000, true, at, fr, 64);
  uint32_t last = r.sent - 1;
  TEST_ASSERT_EQUAL_UINT8(36, fr[last][0]);
  TEST_ASSERT_EQUAL_UINT8(28, fr[last][1]);
  TEST_ASSERT_EQUAL_UINT8(4, fr[last][2]);
  TEST_ASSERT_UINT32_WITHIN(LED_MIN_FRAME_MS, LED_FADE_MS, at[last]);
  TEST_ASSERT_TRUE(r.sent >= LED_FADE_MS / LED_MIN_FRAME_MS && r.sent <= LED_FADE_MS / LED_MIN_FRAME_MS + 2);
}

// Every blink edge (120 ms apart) is sent, each within one interval.
static void test_red_flash_edges_kept() {
  static uint32_t at[64];
  static uint8_t fr[64][FB];
  SimResult r = simulate(rRedFlash, 800, 4500, true, at, fr, 64);
  TEST_ASSERT_EQUAL_UINT32(6, r.sent);   // on, off, on, off, on, off
  for (uint32_t i = 0; i < r.sent; i++) {
    TEST_ASSERT_UINT32_WITHIN(5, i * 120, at[i]);   // a tick lands every 4.5 ms
    TEST_ASSERT_EQUAL_UINT8(i % 2 == 0 ? dimByte(0xFF) : 0, fr[i][0]);
  }
}

// Scans step every DL_LED_MIN_INTERVAL_MS (50 ms > 33 ms): every step still
// goes out, so their speed is unchanged.
static void test_scans_keep_every_step() {
  SimResult d = simulate(rDownloadScan, 10000, 1000, true);
  TEST_ASSERT_EQUAL_UINT32(10000 / DL_LED_MIN_INTERVAL_MS, d.sent);
  SimResult o = simulate(rOtaScan, 10000, 1000, true);
  TEST_ASSERT_EQUAL_UINT32(10000 / DL_LED_MIN_INTERVAL_MS, o.sent);
}

// ── LedTxStats (ev=ledtx) ───────────────────────────────────────────────────
static void test_ledtx_per_minute_values() {
  LedTxStats s(60000);
  LedTxRecord r;
  LedTxCounters c{0, 0, 0};
  s.begin(0, c);
  bool got = false;
  // 7 minutes: minute i sends 30 * i frames/s (0, 30, 60.. -> x10)
  for (uint32_t ms = 10; ms <= 7 * 60000; ms += 10) {
    uint32_t minute = (ms - 1) / 60000;
    if (ms % 100 == 0) c.sent += 3 * minute;   // 30*minute frames/s
    c.same += 5;
    if (s.poll(ms, c, &r)) { got = true; break; }
  }
  TEST_ASSERT_TRUE(got);
  TEST_ASSERT_EQUAL_UINT8(7, r.minutes);
  TEST_ASSERT_EQUAL_UINT16(60, r.lastLenS);
  for (int i = 0; i < 7; i++) TEST_ASSERT_UINT32_WITHIN(1, (uint32_t)(300 * i), r.txX10[i]);
  TEST_ASSERT_UINT32_WITHIN(1, 180, r.peakFps);
  TEST_ASSERT_EQUAL_UINT32(0, r.startUptimeS);
}

static void test_ledtx_steady_lamp_is_zero() {
  LedTxStats s(60000);
  LedTxRecord r;
  LedTxCounters c{1, 0, 0};   // the one frame at wake
  s.begin(0, c);
  for (uint32_t ms = 1; ms < 7 * 60000; ms++) { c.same++; TEST_ASSERT_FALSE(s.poll(ms, c, &r)); }
  TEST_ASSERT_TRUE(s.poll(7 * 60000, c, &r));
  for (int i = 0; i < 7; i++) TEST_ASSERT_EQUAL_UINT32(0, r.txX10[i]);
  TEST_ASSERT_EQUAL_UINT32(0, r.frames);
  TEST_ASSERT_EQUAL_UINT32(0, r.peakFps);
}

static void test_ledtx_flush_partial_minute() {
  LedTxStats s(60000);
  LedTxRecord r;
  LedTxCounters c{0, 0, 0};
  TEST_ASSERT_FALSE(s.flush(0, c, &r));   // never started
  s.begin(5000, c);
  for (uint32_t ms = 5000; ms <= 65000; ms += 33) { c.sent++; s.poll(ms, c, &r); }   // minute 1 at ~30 fps
  for (uint32_t ms = 65033; ms <= 95000; ms += 100) s.poll(ms, c, &r);               // 30 s nothing
  TEST_ASSERT_TRUE(s.flush(95000, c, &r));
  TEST_ASSERT_EQUAL_UINT8(2, r.minutes);
  TEST_ASSERT_EQUAL_UINT32(5, r.startUptimeS);
  TEST_ASSERT_UINT32_WITHIN(3, 303, r.txX10[0]);
  TEST_ASSERT_EQUAL_UINT32(0, r.txX10[1]);
  TEST_ASSERT_UINT32_WITHIN(1, 30, r.lastLenS);
  TEST_ASSERT_UINT32_WITHIN(1, 30, r.peakFps);
  TEST_ASSERT_FALSE(s.flush(95100, c, &r));   // restarted: nothing new yet
}

// A blocking call (no polls for 5 s) is averaged, not lost.
static void test_ledtx_late_poll_keeps_frames() {
  LedTxStats s(60000);
  LedTxRecord r;
  LedTxCounters c{0, 0, 0};
  s.begin(0, c);
  s.poll(1000, c, &r);
  c.sent += 150;                // 5 s at 30 fps inside a blocking sync
  s.poll(6000, c, &r);
  TEST_ASSERT_TRUE(s.flush(60000, c, &r));
  TEST_ASSERT_EQUAL_UINT32(150, r.frames);
  TEST_ASSERT_EQUAL_UINT32(30, r.peakFps);
  TEST_ASSERT_EQUAL_UINT32(25, r.txX10[0]);   // 150 frames / 60 s = 2.5/s
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_fps_table_and_cap);
  RUN_TEST(test_steady_lamp_and_dark_send_one_frame_only);
  RUN_TEST(test_gap_pulse_dark_gap_sends_nothing);
  RUN_TEST(test_pulse_period_unchanged);
  RUN_TEST(test_fade_reaches_target_on_time);
  RUN_TEST(test_red_flash_edges_kept);
  RUN_TEST(test_scans_keep_every_step);
  RUN_TEST(test_ledtx_per_minute_values);
  RUN_TEST(test_ledtx_steady_lamp_is_zero);
  RUN_TEST(test_ledtx_flush_partial_minute);
  RUN_TEST(test_ledtx_late_poll_keeps_frames);
  return UNITY_END();
}
