#pragma once
// Daily background-sync schedule (FW 3.7.18). Pure C/C++ (time.h only), so
// it builds and is unit-tested on the host: pio test -e native
// (test/test_daily_schedule/).
//
// Up to 3.7.17 the device timer-woke every hour (WAKE_POLL_US) for a ~20 s
// background poll. From 3.7.18 it wakes once a day, at DAILY_SYNC_HOUR:
// DAILY_SYNC_MINUTE local time (TZ_INFO, set with setenv("TZ")/tzset() at
// boot), and the timer is armed right before every deep sleep for "seconds
// until the next 02:00". All local-time math goes through localtime_r() only
// (no mktime()), so DST transitions behave the same on newlib and the host:
//  - spring forward (Israel: Friday 02:00 -> 03:00): 02:00 does not exist
//    that day; the target is the first instant after the gap (03:00 IDT, the
//    moment 02:00 standard time would have been);
//  - fall back (last Sunday of October 02:00 -> 01:00): 02:00 exists once;
//    01:xx happens twice and a target in the repeated hour takes the first.
#include <stdint.h>
#include <time.h>

// time() at or above this is a real date (SNTP ran since power-up). The RTC
// starts at 0 on power-on and keeps counting through deep sleep and software
// resets.
#define SCHED_EPOCH_VALID 1704067200L   // 2024-01-01T00:00:00Z

struct DailyTarget {
  time_t   at;    // the target instant
  uint32_t inS;   // at - now (seconds)
};

// The next instant at local hh:mm that is MORE than minLeadS seconds after
// now (a target within minLeadS -- or exactly minLeadS -- is skipped for the
// next day's).
DailyTarget nextDailyTarget(time_t now, int hour, int minute, uint32_t minLeadS);

// The most recent instant at local hh:mm that is <= now.
time_t prevDailyTarget(time_t now, int hour, int minute);

inline bool schedClockValid(time_t now) { return now >= (time_t)SCHED_EPOCH_VALID; }

// Drift guard for the internal RC slow clock (used only when the 32 kHz
// crystal isn't running): a sleep longer than minSleepS is armed sleepS/div
// early, so a fast OR slow RC wakes BEFORE the target; the early wake then
// re-checks the RTC and sleeps the (short) rest. Returns the seconds to arm.
uint32_t schedRcArmS(uint32_t sleepS, uint32_t minSleepS, uint32_t div);

// Timer wake: true if this is an EARLY wake (the drift-guard wake, or any
// timer wake that came too soon): today's target is still more than minLeadS
// away and no more than windowS away. *remainS = seconds to that target.
// False = the sync is due now (within minLeadS of the target, or past it, or
// the wake is unrelated to a near target -- sync anyway).
bool schedEarlyWake(time_t now, int hour, int minute, uint32_t minLeadS, uint32_t windowS,
                    uint32_t *remainS);

enum SleepPlanReason : uint8_t {
  PLAN_DAILY    = 0,   // next hh:mm (crystal: armed exactly; RC: armed early, see schedRcArmS)
  PLAN_NO_CLOCK = 1,   // clock never set since power-up: fixed fallback period
  PLAN_RECHECK  = 2,   // re-arm after an early (drift-guard) wake; set by the caller
  PLAN_CATCH_UP = 3,   // last sync attempt was before the most recent hh:mm: sync soon
  PLAN_HOURLY   = 4,   // 3.7.31: the next hourly silent content sync (planSyncSleep())
};

struct SleepPlanCfg {
  int      hour, minute;
  uint32_t minLeadS;      // skip a target closer than this (DAILY_SYNC_MIN_LEAD_S)
  uint32_t noClockS;      // sleep when the clock is invalid (DAILY_SYNC_NO_CLOCK_S)
  uint32_t catchUpS;      // sleep before a catch-up sync (DAILY_SYNC_CATCH_UP_S)
  uint32_t windowS;       // early-wake / catch-up window (DAILY_SYNC_RECHECK_WINDOW_S)
  uint32_t rcMinSleepS;   // RC drift guard: only sleeps longer than this are armed early
  uint32_t rcDiv;         // RC drift guard: armed sleepS/rcDiv early
};

struct SleepPlan {
  SleepPlanReason reason;
  uint32_t sleepS;    // seconds until the target (or the fallback period)
  uint32_t armedS;    // seconds actually armed (sleepS minus the RC drift guard)
  time_t   target;    // target instant (now + sleepS)
};

// lastTryTs = time() at the end of the last sync attempt (any trigger), 0 =
// unknown (RTC_DATA reloaded by a reset). A catch-up is planned only when it
// is a real date older than the most recent target minus minLeadS, and the
// next target is more than windowS away.
SleepPlan planSleep(time_t now, bool slowClkXtal, time_t lastTryTs, const SleepPlanCfg &cfg);

// ── FW 3.7.31: hourly silent content sync ──────────────────────────────────
// On top of the daily hh:mm FULL sync (firmware check included) the light
// wakes once an hour for a SILENT content-only sync. Next wake = the earlier
// of the next hourly slot and the daily target; the daily slot itself (and a
// no-clock or catch-up plan) is always the full sync.
//  - Hourly slots sit on the UTC hour grid shifted by periodOffsetS
//    (instants with (t - offset) % periodS == 0). For Israel (whole-hour
//    offsets) that is local hh:00 in summer and winter alike, so the daily
//    02:00 is one of the slots, and a DST change neither skips nor repeats a
//    slot (a local-time grid would repeat 01:00 on the fall-back night).
//  - A slot closer than hourlyMinLeadS is skipped (no seconds-long sleeps).
//  - Spacing: a slot less than spacingS after the end of the last sync
//    attempt of ANY kind (lastAnyTryTs) is skipped, and no silent slot is
//    planned less than spacingS before the daily target.
//  - hourly = false (low battery, see main.cpp) -> the 3.7.18 daily plan.
enum SyncKind : uint8_t { SYNC_KIND_FULL = 0, SYNC_KIND_SILENT = 1 };

struct SyncPlanCfg {
  SleepPlanCfg daily;
  bool     hourly;          // hourly silent syncs on (battery permitting)
  uint32_t periodS;         // 3600
  uint32_t periodOffsetS;   // grid offset from the UTC hour (0)
  uint32_t hourlyMinLeadS;  // skip a slot closer than this (HOURLY_SYNC_MIN_LEAD_S)
  uint32_t spacingS;        // skip a slot this soon after any sync (HOURLY_SYNC_SPACING_S)
};

struct SyncPlan {
  SleepPlan plan;
  SyncKind  kind;
};

// The first hourly slot that is more than minLeadS after now and at least
// spacingS after lastAnyTryTs (ignored unless a real date).
time_t nextHourlySlot(time_t now, time_t lastAnyTryTs, uint32_t periodS, uint32_t offsetS,
                      uint32_t minLeadS, uint32_t spacingS);

// lastFullTryTs feeds the missed-night catch-up (planSleep()); lastAnyTryTs
// the hourly spacing.
SyncPlan planSyncSleep(time_t now, bool slowClkXtal, time_t lastFullTryTs, time_t lastAnyTryTs,
                       const SyncPlanCfg &cfg);

// What a TIMER wake does. The plan of the sleep that ended (target + kind)
// is kept in RTC memory by the caller; plannedTarget 0 / not a real date =
// unknown (falls back to the 3.7.18 rule: early wake if the daily target is
// within (minLeadS, windowS]).
enum TimerWakeAct : uint8_t {
  TWAKE_FULL_SYNC   = 0,   // daily / catch-up / no-clock: the full background sync
  TWAKE_SILENT_SYNC = 1,   // an hourly slot: silent content sync
  TWAKE_RECHECK     = 2,   // came early (RC drift guard): re-plan and sleep, no sync
  TWAKE_SKIP        = 3,   // hourly slot, but a sync ended < spacingS ago: re-plan and sleep
};
TimerWakeAct classifyTimerWake(time_t now, time_t plannedTarget, SyncKind plannedKind, time_t lastAnyTryTs,
                               const SyncPlanCfg &cfg, uint32_t *remainS);

// Local hh*100+mm of t (for logs).
int schedLocalHhmm(time_t t);
// Local time minus UTC at t, in minutes (120 = IST, 180 = IDT; for logs).
int schedUtcOffsetMin(time_t t);
