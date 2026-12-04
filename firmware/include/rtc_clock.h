#pragma once
// RTC slow clock: the external 32.768 kHz crystal (FW 3.7.18).
//
// PCB v3 has a 32.768 kHz crystal (Y1) on GPIO32/33 (XTAL_32K_P/N), but the
// Arduino core's prebuilt sdkconfig has CONFIG_RTC_CLK_SRC_INT_RC=y: IDF's
// startup code selects the internal ~150 kHz RC oscillator and powers the
// crystal down on EVERY boot and deep-sleep wake. The RC drifts with
// temperature (the 3.7.16 remote logs show "hourly" timer wakes 59 min
// apart, ~2 % fast) -- fine for an hourly poll, ~30 min off over a day.
// Ported from TalkieClockie (firmware/src/main.cpp selectRtcCrystal(), 1.9.72
// production): start the crystal, wait until rtc_clk_cal() actually MEASURES
// it running (rtc_clk_32k_enabled() only reflects the enable bit), switch
// RTC_SLOW_CLK to it and store a fresh slow-clock calibration
// (esp_clk_slowclk_cal_set keeps time() continuous across the switch). If it
// doesn't start, stay on the RC (switching to a crystal that isn't
// oscillating left TalkieClockie 1.9.69 with no slow clock at all: touch wake
// dead, boot hang). Needs the 10M bias resistor across XP/XN (Espressif's
// checklist; hand-fitted on TalkieClockie's PCBV3) -- without it the crystal
// never starts and the RC fallback + daily_schedule.h's drift guard apply.
//
// MUST run before the first touchRead() of the boot: the touch peripheral's
// measurement timing is programmed in RTC_SLOW_CLK ticks when the core's
// touch driver initialises (see the exmachina-firmware-ops notes on
// TalkieClockie 1.9.69). setup() calls it right after
// touchSenseCaptureHwSnapshot() (register reads only).
//
// Lock-wait budget (TalkieClockie field data: ~35 ms on most deep-sleep
// wakes, up to ~330 ms; 1.1-1.5 s on a cold boot, one cold-boot timeout at
// 2 s):
//  - power-on / any reset, and timer wakes: XTAL_LOCK_MAX_MS (not latency
//    critical: a sync follows);
//  - touch / knob wakes: XTAL_LOCK_WAKE_MAX_MS if the crystal ran on the
//    previous attempt, else 0 (skip -- a board whose crystal doesn't start
//    must not pay the full wait on every tap), and a shorter calibration
//    (XTAL_SLOWCLK_CAL_CYCLES_WAKE). The lamp-on-touch latency grows by the
//    lock time + calibration (~35 + 8 ms typical).
//  - 3.7.22: a failed start on a power-up/reset/timer wake is remembered in
//    NVS; the next XTAL_RETRY_AFTER_BOOTS such boots skip the probe (RC, no
//    wait), then one tries again. RTC_DATA alone was reset by every reset, so
//    a board without a running crystal waited the full 3 s on every reset.
// The slow clock that is active when the device goes to sleep is the one
// that times that sleep.
#include <Arduino.h>
#include <esp_sleep.h>

enum RtcClkOutcome : uint8_t {
  RTCCLK_XTAL_LOCKED = 0,   // crystal measured running, RTC_SLOW_CLK = crystal
  RTCCLK_RC_TIMEOUT  = 1,   // crystal didn't start within the budget: RC
  RTCCLK_RC_SKIPPED  = 2,   // not tried this wake (touch/knob wake after a failed attempt)
  RTCCLK_RC_BADCAL   = 3,   // locked, but calibrating it failed: switched back to RC
};

struct RtcClockInfo {
  RtcClkOutcome outcome;
  bool     xtal;          // RTC_SLOW_CLK is the crystal now (read back from the hardware)
  int32_t  lockMs;        // ms until the crystal measured running (-1 = didn't)
  uint32_t budgetMs;      // lock-wait budget used this boot
  uint32_t cal;           // slow-clock period in use, Q13.19 us (esp_clk_slowclk_cal_get)
  uint32_t slowHz;        // = 2^19 * 1e6 / cal
  int32_t  ppm;           // crystal only: (32768 Hz nominal / measured) - 1, in ppm (vs the 40 MHz XTAL)
  uint8_t  retryIn;       // 3.7.22: skipped after a remembered failure -- the Nth boot from now probes again (0 = n/a)
};

void rtcClockSelect(esp_sleep_wakeup_cause_t cause);   // first thing in setup(), before any touchRead()
const RtcClockInfo &rtcClockInfo();
inline bool rtcClockIsXtal() { return rtcClockInfo().xtal; }
// Serial line + remote-log ev=rtcclk record: on every new session (reset /
// power-on), and on any wake where the outcome differs from the last logged
// one. Call after remoteLogBegin().
void rtcClockLog(bool newSession, int wakeCause);
