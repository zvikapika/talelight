// RTC slow clock: external 32.768 kHz crystal (FW 3.7.18) -- see rtc_clock.h.
#include "rtc_clock.h"
#include "constants.h"
#include "log_util.h"
#include "remote_log.h"
#include <soc/rtc.h>
#include <esp_private/esp_clk.h>
#include <Preferences.h>

// Outcome of the last attempt, kept through deep sleep. RTC_DATA is reloaded
// by the bootloader on every reset, but check for these EXACT values anyway
// (anything else = unknown) rather than "nonzero".
static const uint8_t XS_OK = 0xA5, XS_FAILED = 0x5A;
static RTC_DATA_ATTR uint8_t rtcXtalState;
// Last outcome written to the remote log (+0x40, so 0 = none yet).
static RTC_DATA_ATTR uint8_t rtcXtalLogged;

// 3.7.22: the last power-up/reset/timer-wake outcome in NVS, which survives
// resets (RTC_DATA doesn't: a board whose crystal never starts paid the full
// XTAL_LOCK_MAX_MS on every reset -- 3 s before the rail came up, the lab
// light's brownout loop). "st" = XS_OK / XS_FAILED (anything else: unknown),
// "skip" = probes skipped since that failure (XTAL_RETRY_AFTER_BOOTS).
static const char *const kNvsNs = "rtcclk";

static RtcClockInfo sInfo = {RTCCLK_RC_SKIPPED, false, -1, 0, 0, 0, 0, 0};

static void fillCal() {
  sInfo.xtal = rtc_clk_slow_src_get() == SOC_RTC_SLOW_CLK_SRC_XTAL32K;
  sInfo.cal = esp_clk_slowclk_cal_get();
  sInfo.slowHz = sInfo.cal ? (uint32_t)((1000000ULL << 19) / sInfo.cal) : 0;
  // 32768 Hz <=> cal = 2^19 * 1e6 / 32768 = 16 000 000 exactly.
  sInfo.ppm = (sInfo.xtal && sInfo.cal) ? (int32_t)(((int64_t)16000000 - (int64_t)sInfo.cal) * 1000000 / (int64_t)sInfo.cal) : 0;
}

void rtcClockSelect(esp_sleep_wakeup_cause_t cause) {
  uint32_t budget, calCycles = XTAL_SLOWCLK_CAL_CYCLES;
  // 3.7.34: EXT0 = the GPIO34 digital input -- a user wake like touch / knob.
  if (cause == ESP_SLEEP_WAKEUP_TOUCHPAD || cause == ESP_SLEEP_WAKEUP_EXT1 || cause == ESP_SLEEP_WAKEUP_EXT0) {
    budget = rtcXtalState == XS_OK ? XTAL_LOCK_WAKE_MAX_MS : 0;
    calCycles = XTAL_SLOWCLK_CAL_CYCLES_WAKE;
  } else {
    budget = XTAL_LOCK_MAX_MS;   // power-on / reset / timer wake (and anything unexpected)
  }
  sInfo.budgetMs = budget;
  sInfo.lockMs = -1;
  sInfo.retryIn = 0;

  // 3.7.22: power-up / reset / timer wake after a remembered failure: skip the
  // probe for XTAL_RETRY_AFTER_BOOTS such boots, then try once more.
  bool remember = false;
  uint8_t nvsSt = 0;
  if (budget == XTAL_LOCK_MAX_MS) {
    Preferences p;
    if (p.begin(kNvsNs, false)) {
      remember = true;
      nvsSt = p.getUChar("st", 0);
      uint8_t skip = p.getUChar("skip", 0);
      if (nvsSt == XS_FAILED && skip < XTAL_RETRY_AFTER_BOOTS) {
        p.putUChar("skip", skip + 1);
        sInfo.retryIn = (uint8_t)(XTAL_RETRY_AFTER_BOOTS - skip);   // the Nth boot from now tries again
        budget = 0;
        remember = false;
        rtcXtalState = XS_FAILED;   // touch/knob wakes after this skip too
      }
      p.end();
    }
    sInfo.budgetMs = budget;
  }

  if (budget == 0) {
    sInfo.outcome = RTCCLK_RC_SKIPPED;
    fillCal();
    return;
  }

  rtc_clk_32k_enable(true);
  const uint32_t t0 = millis();
  bool locked = false;
  for (;;) {
    // A real frequency measurement against the 40 MHz XTAL; returns 0 on
    // timeout (crystal not oscillating). Bounded internally (~3 ms here).
    if (rtc_clk_cal(RTC_CAL_32K_XTAL, XTAL_LOCK_CAL_CYCLES) != 0) { locked = true; break; }
    if (millis() - t0 >= budget) break;
    delay(XTAL_LOCK_POLL_MS);
  }

  if (locked) {
    sInfo.lockMs = (int32_t)(millis() - t0);
    // Measure the crystal while the RC is still RTC_SLOW_CLK, then switch and
    // store its calibration back to back, so the RTC timer never runs on the
    // crystal under the RC's stored calibration (TalkieClockie switches first
    // and calibrates the mux after, ~31 ms in that state).
    // esp_clk_slowclk_cal_set() folds the ticks so far into the RTC time at
    // the calibration in force before writing the new one.
    uint32_t cal = rtc_clk_cal(RTC_CAL_32K_XTAL, calCycles);
    if (cal != 0) {
      esp_clk_slowclk_cal_set(esp_clk_slowclk_cal_get());   // fold the RC ticks in at the RC rate
      rtc_clk_slow_src_set(SOC_RTC_SLOW_CLK_SRC_XTAL32K);
      esp_clk_slowclk_cal_set(cal);   // from here on: crystal ticks at the crystal rate
      sInfo.outcome = RTCCLK_XTAL_LOCKED;
      rtcXtalState = XS_OK;
    } else {
      // Ran for the probe but not for the full calibration: stay on the RC
      // (never select a slow clock without a matching stored calibration).
      rtc_clk_32k_enable(false);
      sInfo.outcome = RTCCLK_RC_BADCAL;
      rtcXtalState = XS_FAILED;
    }
  } else {
    rtc_clk_32k_enable(false);
    sInfo.outcome = RTCCLK_RC_TIMEOUT;
    rtcXtalState = XS_FAILED;
  }
  if (remember) {   // write only what changed (no NVS write per boot on a good board)
    Preferences p;
    if (p.begin(kNvsNs, false)) {
      uint8_t st = rtcXtalState == XS_OK ? XS_OK : XS_FAILED;
      if (nvsSt != st) p.putUChar("st", st);
      if (st == XS_FAILED) p.putUChar("skip", 0);
      p.end();
    }
  }
  fillCal();
}

const RtcClockInfo &rtcClockInfo() { return sInfo; }

static const char *outcomeName(RtcClkOutcome o) {
  switch (o) {
    case RTCCLK_XTAL_LOCKED: return "xtal";
    case RTCCLK_RC_TIMEOUT:  return "rc (crystal did not start)";
    case RTCCLK_RC_SKIPPED:  return sInfo.retryIn ? "rc (crystal failed before, not tried this boot)" : "rc (crystal not tried this wake)";
    case RTCCLK_RC_BADCAL:   return "rc (crystal calibration failed)";
  }
  return "?";
}

void rtcClockLog(bool newSession, int wakeCause) {
  LOGF("[rtcclk] slow clock: %s | lock=%ld ms (budget %lu) cal=%lu (%lu Hz, %ld ppm)",
       outcomeName(sInfo.outcome), (long)sInfo.lockMs, (unsigned long)sInfo.budgetMs,
       (unsigned long)sInfo.cal, (unsigned long)sInfo.slowHz, (long)sInfo.ppm);
  if (sInfo.retryIn) LOGF(" | retry in %u boots", (unsigned)sInfo.retryIn);
  LOGLN("");
  uint8_t tag = (uint8_t)(0x40 + sInfo.outcome);
  if (!newSession && rtcXtalLogged == tag) return;
  rtcXtalLogged = tag;
  int32_t v[] = {sInfo.xtal ? 1 : 0, sInfo.lockMs, (int32_t)sInfo.budgetMs, (int32_t)sInfo.cal,
                 (int32_t)sInfo.slowHz, sInfo.ppm, wakeCause};
  remoteLogAdd(RL_RTCCLK, (uint8_t)sInfo.outcome, 0, v, sizeof(v) / sizeof(*v));
}
