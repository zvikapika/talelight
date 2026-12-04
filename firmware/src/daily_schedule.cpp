// Daily background-sync schedule (FW 3.7.18) -- see daily_schedule.h.
#include "daily_schedule.h"

// Days since 1970-01-01 of a proleptic Gregorian date (H. Hinnant).
static int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}

// Local wall-clock time of t as "seconds since 1970-01-01 00:00 local".
static int64_t localSeconds(time_t t) {
  struct tm lt;
  localtime_r(&t, &lt);
  return daysFromCivil(lt.tm_year + 1900, (unsigned)(lt.tm_mon + 1), (unsigned)lt.tm_mday) * 86400 +
         lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
}

static int64_t floorDiv(int64_t a, int64_t b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }

// The instant whose local wall-clock time is L. Tries the UTC offsets seen
// around the hint; the earliest exact match wins (the first pass through a
// repeated hour). No match = L falls into a spring-forward gap: the later
// candidate, i.e. L read with the pre-transition offset (02:00 -> 03:00 DST).
static time_t localToInstant(int64_t L, time_t hint) {
  time_t c[3];
  c[0] = (time_t)(L - (localSeconds(hint) - (int64_t)hint));
  c[1] = (time_t)(L - (localSeconds(c[0]) - (int64_t)c[0]));
  c[2] = (time_t)(L - (localSeconds(c[1]) - (int64_t)c[1]));
  bool found = false;
  time_t best = 0;
  for (time_t t : c) {
    if (localSeconds(t) == L && (!found || t < best)) { best = t; found = true; }
  }
  if (found) return best;
  best = c[0];
  for (time_t t : c) if (t > best) best = t;
  return best;
}

DailyTarget nextDailyTarget(time_t now, int hour, int minute, uint32_t minLeadS) {
  const int64_t day = floorDiv(localSeconds(now), 86400);
  const int64_t tod = (int64_t)hour * 3600 + (int64_t)minute * 60;
  for (int k = 0; k < 4; k++) {
    time_t t = localToInstant((day + k) * 86400 + tod, now);
    if ((int64_t)t - (int64_t)now > (int64_t)minLeadS) return DailyTarget{t, (uint32_t)(t - now)};
  }
  // Unreachable for minLeadS < 2 days; keep a sane answer anyway.
  return DailyTarget{now + 86400, 86400};
}

time_t prevDailyTarget(time_t now, int hour, int minute) {
  // Start ~26 h back (covers a 25 h DST day) and walk forward.
  time_t t = nextDailyTarget(now - 26 * 3600, hour, minute, 0).at;
  for (;;) {
    time_t n = nextDailyTarget(t, hour, minute, 0).at;
    if (n > now) return t;
    t = n;
  }
}

uint32_t schedRcArmS(uint32_t sleepS, uint32_t minSleepS, uint32_t div) {
  if (div == 0 || sleepS <= minSleepS) return sleepS;
  return sleepS - sleepS / div;
}

bool schedEarlyWake(time_t now, int hour, int minute, uint32_t minLeadS, uint32_t windowS,
                    uint32_t *remainS) {
  DailyTarget t = nextDailyTarget(now, hour, minute, minLeadS);
  if (remainS) *remainS = t.inS;
  return t.inS <= windowS;
}

SleepPlan planSleep(time_t now, bool slowClkXtal, time_t lastTryTs, const SleepPlanCfg &cfg) {
  SleepPlan p;
  if (!schedClockValid(now)) {
    p.reason = PLAN_NO_CLOCK;
    p.sleepS = p.armedS = cfg.noClockS;
    p.target = now + cfg.noClockS;
    return p;
  }
  DailyTarget next = nextDailyTarget(now, cfg.hour, cfg.minute, cfg.minLeadS);
  if (schedClockValid(lastTryTs) && next.inS > cfg.windowS) {
    time_t prev = prevDailyTarget(now, cfg.hour, cfg.minute);
    if ((int64_t)lastTryTs < (int64_t)prev - (int64_t)cfg.minLeadS) {
      p.reason = PLAN_CATCH_UP;
      p.sleepS = p.armedS = cfg.catchUpS;
      p.target = now + cfg.catchUpS;
      return p;
    }
  }
  p.reason = PLAN_DAILY;
  p.sleepS = next.inS;
  p.armedS = slowClkXtal ? next.inS : schedRcArmS(next.inS, cfg.rcMinSleepS, cfg.rcDiv);
  p.target = next.at;
  return p;
}

int schedLocalHhmm(time_t t) {
  struct tm lt;
  localtime_r(&t, &lt);
  return lt.tm_hour * 100 + lt.tm_min;
}

// ── FW 3.7.31: hourly silent content sync -- see daily_schedule.h ───────────
time_t nextHourlySlot(time_t now, time_t lastAnyTryTs, uint32_t periodS, uint32_t offsetS,
                      uint32_t minLeadS, uint32_t spacingS) {
  if (periodS == 0) periodS = 3600;
  int64_t h = (floorDiv((int64_t)now - (int64_t)offsetS, periodS) + 1) * (int64_t)periodS + (int64_t)offsetS;
  while (h - (int64_t)now <= (int64_t)minLeadS) h += periodS;
  if (schedClockValid(lastAnyTryTs)) {
    while (h - (int64_t)lastAnyTryTs < (int64_t)spacingS) h += periodS;
  }
  return (time_t)h;
}

SyncPlan planSyncSleep(time_t now, bool slowClkXtal, time_t lastFullTryTs, time_t lastAnyTryTs,
                       const SyncPlanCfg &cfg) {
  SyncPlan sp;
  sp.plan = planSleep(now, slowClkXtal, lastFullTryTs, cfg.daily);
  sp.kind = SYNC_KIND_FULL;
  // No clock (no slots to compute) and a missed-night catch-up stay full syncs.
  if (!cfg.hourly || sp.plan.reason != PLAN_DAILY) return sp;
  time_t h = nextHourlySlot(now, lastAnyTryTs, cfg.periodS, cfg.periodOffsetS, cfg.hourlyMinLeadS, cfg.spacingS);
  // The daily target comes first, or the slot is too close before it: the
  // daily full sync covers it.
  if ((int64_t)sp.plan.target - (int64_t)h < (int64_t)cfg.spacingS) return sp;
  sp.plan.reason = PLAN_HOURLY;
  sp.plan.sleepS = (uint32_t)(h - now);
  sp.plan.armedS = slowClkXtal ? sp.plan.sleepS
                               : schedRcArmS(sp.plan.sleepS, cfg.daily.rcMinSleepS, cfg.daily.rcDiv);
  sp.plan.target = h;
  sp.kind = SYNC_KIND_SILENT;
  return sp;
}

TimerWakeAct classifyTimerWake(time_t now, time_t plannedTarget, SyncKind plannedKind, time_t lastAnyTryTs,
                               const SyncPlanCfg &cfg, uint32_t *remainS) {
  if (remainS) *remainS = 0;
  if (!schedClockValid(now)) return TWAKE_FULL_SYNC;   // no-clock fallback wake
  const SleepPlanCfg &d = cfg.daily;
  if (!schedClockValid(plannedTarget)) {
    // Plan unknown: the 3.7.18 rule against the daily target.
    uint32_t r = 0;
    bool early = schedEarlyWake(now, d.hour, d.minute, d.minLeadS, d.windowS, &r);
    if (remainS) *remainS = r;
    return early ? TWAKE_RECHECK : TWAKE_FULL_SYNC;
  }
  int64_t remain = (int64_t)plannedTarget - (int64_t)now;
  if (remain > (int64_t)d.minLeadS && remain <= (int64_t)d.windowS) {
    if (remainS) *remainS = (uint32_t)remain;
    return TWAKE_RECHECK;
  }
  if (plannedKind != SYNC_KIND_SILENT) return TWAKE_FULL_SYNC;
  if (schedClockValid(lastAnyTryTs) && now >= lastAnyTryTs &&
      (int64_t)now - (int64_t)lastAnyTryTs < (int64_t)cfg.spacingS) {
    return TWAKE_SKIP;
  }
  return TWAKE_SILENT_SYNC;
}

int schedUtcOffsetMin(time_t t) { return (int)((localSeconds(t) - (int64_t)t) / 60); }
