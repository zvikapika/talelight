// Host-side unit tests for src/daily_schedule.cpp: pio test -e native
// Israel TZ (TZ_INFO in constants.h): IST = UTC+2, IDT = UTC+3.
// 2026: DST starts Fri 27 Mar 02:00 IST -> 03:00 IDT (00:00 UTC),
//       DST ends   Sun 25 Oct 02:00 IDT -> 01:00 IST (23:00 UTC on the 24th).
#include <unity.h>
#include <stdlib.h>
#include <time.h>
#include "daily_schedule.h"

static const char *TZ_ISRAEL = "IST-2IDT,M3.4.4/26,M10.5.0";   // == TZ_INFO
static const uint32_t LEAD = 600;                               // DAILY_SYNC_MIN_LEAD_S
static const uint32_t H = 3600;

static time_t utc(int y, int mo, int d, int hh, int mm, int ss = 0) {
  struct tm t = {};
  t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d;
  t.tm_hour = hh; t.tm_min = mm; t.tm_sec = ss;
  return timegm(&t);
}

static SleepPlanCfg cfg() {
  SleepPlanCfg c;
  c.hour = 2; c.minute = 0; c.minLeadS = LEAD; c.noClockS = 6 * H; c.catchUpS = 60;
  c.windowS = 3 * H; c.rcMinSleepS = 2 * H; c.rcDiv = 16;
  return c;
}

void setUp() { setenv("TZ", TZ_ISRAEL, 1); tzset(); }
void tearDown() {}

// ── the TZ string itself ────────────────────────────────────────────────────
void test_tz_rule_parses_like_israel() {
  TEST_ASSERT_EQUAL_INT(1200, schedLocalHhmm(utc(2026, 1, 15, 10, 0)));   // winter, +2
  TEST_ASSERT_EQUAL_INT(1300, schedLocalHhmm(utc(2026, 7, 15, 10, 0)));   // summer, +3
  TEST_ASSERT_EQUAL_INT(159, schedLocalHhmm(utc(2026, 3, 26, 23, 59)));   // 01:59 IST
  TEST_ASSERT_EQUAL_INT(300, schedLocalHhmm(utc(2026, 3, 27, 0, 0)));     // jumps to 03:00 IDT
  TEST_ASSERT_EQUAL_INT(159, schedLocalHhmm(utc(2026, 10, 24, 22, 59)));  // 01:59 IDT
  TEST_ASSERT_EQUAL_INT(100, schedLocalHhmm(utc(2026, 10, 24, 23, 0)));   // back to 01:00 IST
  TEST_ASSERT_EQUAL_INT(120, schedUtcOffsetMin(utc(2026, 1, 15, 10, 0)));
  TEST_ASSERT_EQUAL_INT(180, schedUtcOffsetMin(utc(2026, 7, 15, 23, 30)));   // local date already the 16th
}

// ── next 02:00, ordinary days ───────────────────────────────────────────────
void test_next_from_morning_is_tonight() {
  time_t now = utc(2026, 6, 10, 7, 0);                 // 10:00 IDT
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 6, 10, 23, 0), t.at);   // 11 Jun 02:00 IDT
  TEST_ASSERT_EQUAL_UINT32(16 * H, t.inS);
}

void test_next_before_target_is_same_night() {
  time_t now = utc(2026, 1, 9, 23, 0);                 // 10 Jan 01:00 IST
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(H, t.inS);
}

void test_just_after_target_takes_tomorrow() {
  time_t now = utc(2026, 1, 10, 0, 0, 30);             // 02:00:30 IST (end of the 02:00 sync)
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(24 * H - 30, t.inS);
}

void test_exactly_at_target_takes_tomorrow() {
  time_t now = utc(2026, 1, 10, 0, 0);                 // 02:00:00 IST
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), nextDailyTarget(now, 2, 0, LEAD).at);
}

// ── the "within a few minutes" rule ─────────────────────────────────────────
void test_within_lead_takes_tomorrow() {
  time_t now = utc(2026, 1, 9, 23, 55);                // 01:55 IST: 5 min to go
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(24 * H + 5 * 60, t.inS);
}

void test_lead_boundary() {
  // exactly LEAD before: skipped; one second more: kept.
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), nextDailyTarget(utc(2026, 1, 9, 23, 50), 2, 0, LEAD).at);
  DailyTarget t = nextDailyTarget(utc(2026, 1, 9, 23, 49, 59), 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(LEAD + 1, t.inS);
}

void test_zero_lead_keeps_a_target_seconds_away() {
  DailyTarget t = nextDailyTarget(utc(2026, 1, 9, 23, 59, 58), 2, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(2, t.inS);
}

// ── DST: spring forward (02:00 doesn't exist on Fri 27 Mar 2026) ────────────
void test_spring_forward_day_target_is_end_of_gap() {
  time_t now = utc(2026, 3, 26, 10, 0);                // Thu 12:00 IST
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 0, 0), t.at);   // 03:00 IDT == 02:00 IST
  TEST_ASSERT_EQUAL_UINT32(14 * H, t.inS);
  TEST_ASSERT_EQUAL_INT(300, schedLocalHhmm(t.at));
}

void test_spring_forward_from_just_before_gap() {
  time_t now = utc(2026, 3, 26, 23, 30);               // 01:30 IST, 30 min of wall clock to 02:00
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(30 * 60, t.inS);
}

void test_day_after_spring_forward_is_02_idt() {
  time_t now = utc(2026, 3, 27, 0, 0, 30);             // 03:00:30 IDT, the sync just ran
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 23, 0), t.at);  // Sat 02:00 IDT
  TEST_ASSERT_EQUAL_UINT32(23 * H - 30, t.inS);            // a 23 h day
  TEST_ASSERT_EQUAL_INT(200, schedLocalHhmm(t.at));
}

// ── DST: fall back (Sun 25 Oct 2026: 01:00-01:59 happens twice) ─────────────
void test_fall_back_day_is_25_hours() {
  time_t now = utc(2026, 10, 24, 9, 0);                // Sat 12:00 IDT
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 0), t.at);  // 02:00 IST
  TEST_ASSERT_EQUAL_UINT32(15 * H, t.inS);                 // 14 h of wall clock, 15 h real
  TEST_ASSERT_EQUAL_INT(200, schedLocalHhmm(t.at));
}

void test_fall_back_first_pass_of_repeated_hour() {
  time_t now = utc(2026, 10, 24, 22, 30);              // 01:30 IDT (first pass)
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(90 * 60, t.inS);                // not 30 min
}

void test_fall_back_second_pass_of_repeated_hour() {
  time_t now = utc(2026, 10, 24, 23, 30);              // 01:30 IST (second pass)
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(30 * 60, t.inS);
}

void test_target_inside_repeated_hour_takes_first_pass() {
  // 01:30 on the fall-back day exists twice; from the evening before, the first.
  DailyTarget t = nextDailyTarget(utc(2026, 10, 24, 18, 0), 1, 30, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 24, 22, 30), t.at);
}

void test_day_after_fall_back() {
  time_t now = utc(2026, 10, 25, 0, 0, 30);            // 02:00:30 IST
  DailyTarget t = nextDailyTarget(now, 2, 0, LEAD);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 26, 0, 0), t.at);
  TEST_ASSERT_EQUAL_UINT32(24 * H - 30, t.inS);
}

// ── prevDailyTarget ─────────────────────────────────────────────────────────
void test_prev_target() {
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), prevDailyTarget(utc(2026, 1, 10, 6, 0), 2, 0));
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), prevDailyTarget(utc(2026, 1, 10, 0, 0), 2, 0));
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 9, 0, 0), prevDailyTarget(utc(2026, 1, 9, 23, 59), 2, 0));
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 0, 0), prevDailyTarget(utc(2026, 3, 27, 8, 0), 2, 0));
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 0), prevDailyTarget(utc(2026, 10, 25, 8, 0), 2, 0));
}

// ── RC drift guard + early wake ─────────────────────────────────────────────
void test_rc_arm_early() {
  TEST_ASSERT_EQUAL_UINT32(86400 - 5400, schedRcArmS(86400, 2 * H, 16));   // 90 min early
  TEST_ASSERT_EQUAL_UINT32(2 * H, schedRcArmS(2 * H, 2 * H, 16));         // short: exact
  TEST_ASSERT_EQUAL_UINT32(90 * 60, schedRcArmS(90 * 60, 2 * H, 16));
}

void test_early_wake_rechecks() {
  uint32_t rem = 0;
  // drift-guard wake 90 min before 02:00 -> re-sleep 90 min, no sync
  TEST_ASSERT_TRUE(schedEarlyWake(utc(2026, 1, 9, 22, 30), 2, 0, LEAD, 3 * H, &rem));
  TEST_ASSERT_EQUAL_UINT32(90 * 60, rem);
  // 5 min before (inside the lead): due now
  TEST_ASSERT_FALSE(schedEarlyWake(utc(2026, 1, 9, 23, 55), 2, 0, LEAD, 3 * H, &rem));
  // just after 02:00: due now
  TEST_ASSERT_FALSE(schedEarlyWake(utc(2026, 1, 10, 0, 0, 5), 2, 0, LEAD, 3 * H, &rem));
  // far from 02:00 (fallback / catch-up wake): sync
  TEST_ASSERT_FALSE(schedEarlyWake(utc(2026, 1, 9, 20, 0), 2, 0, LEAD, 3 * H, &rem));
  // 11 min before: still early (one more short sleep)
  TEST_ASSERT_TRUE(schedEarlyWake(utc(2026, 1, 9, 23, 49), 2, 0, LEAD, 3 * H, &rem));
  TEST_ASSERT_EQUAL_UINT32(11 * 60, rem);
}

// ── planSleep ───────────────────────────────────────────────────────────────
void test_plan_xtal_arms_exactly() {
  time_t now = utc(2026, 1, 9, 8, 0);                  // 10:00 IST
  SleepPlan p = planSleep(now, true, now - 60, cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.reason);
  TEST_ASSERT_EQUAL_UINT32(16 * H, p.sleepS);
  TEST_ASSERT_EQUAL_UINT32(16 * H, p.armedS);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), p.target);
}

void test_plan_rc_arms_early() {
  time_t now = utc(2026, 1, 9, 0, 0, 30);              // 02:00:30, after the sync
  SleepPlan p = planSleep(now, false, now - 10, cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.reason);
  TEST_ASSERT_EQUAL_UINT32(24 * H - 30, p.sleepS);
  TEST_ASSERT_EQUAL_UINT32((24 * H - 30) - (24 * H - 30) / 16, p.armedS);
}

void test_plan_no_clock_fallback() {
  SleepPlan p = planSleep(1234, true, 0, cfg());       // 20 min after power-up, never synced
  TEST_ASSERT_EQUAL_UINT8(PLAN_NO_CLOCK, p.reason);
  TEST_ASSERT_EQUAL_UINT32(6 * H, p.sleepS);
  TEST_ASSERT_EQUAL_UINT32(6 * H, p.armedS);
}

void test_plan_catch_up_when_02_was_missed() {
  // Awake across 02:00 (lamp/playback); last sync attempt yesterday 02:00.
  time_t now = utc(2026, 1, 10, 0, 40);                // 02:40 IST
  SleepPlan p = planSleep(now, true, utc(2026, 1, 9, 0, 0, 20), cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_CATCH_UP, p.reason);
  TEST_ASSERT_EQUAL_UINT32(60, p.armedS);
}

void test_plan_no_catch_up_after_sync_inside_lead() {
  // The 02:00 timer wake came 8 min early (within the lead) and synced at 01:52;
  // a knob wake at 08:00 must not schedule a catch-up.
  time_t now = utc(2026, 1, 10, 6, 0);
  SleepPlan p = planSleep(now, true, utc(2026, 1, 9, 23, 52, 30), cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.reason);
}

void test_plan_no_catch_up_with_unknown_or_dateless_last_try() {
  time_t now = utc(2026, 1, 10, 6, 0);
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, planSleep(now, true, 0, cfg()).reason);      // after a reset
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, planSleep(now, true, 5000, cfg()).reason);   // pre-SNTP stamp
}

void test_plan_no_catch_up_when_next_is_near() {
  // Missed yesterday, but 02:00 is only 1 h away: just wait for it.
  time_t now = utc(2026, 1, 9, 23, 0);                 // 01:00 IST
  SleepPlan p = planSleep(now, true, utc(2026, 1, 7, 0, 0), cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.reason);
  TEST_ASSERT_EQUAL_UINT32(H, p.armedS);
}

void test_plan_within_lead_after_manual_sync_skips_tonight() {
  time_t now = utc(2026, 1, 9, 23, 55);                // hold-sync finished 01:55
  SleepPlan p = planSleep(now, true, now, cfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.reason);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), p.target);
}

// ── FW 3.7.31: hourly silent content sync ───────────────────────────────────
static const uint32_t SPACING = 50 * 60;

static SyncPlanCfg scfg(bool hourly = true) {
  SyncPlanCfg c;
  c.daily = cfg();
  c.hourly = hourly; c.periodS = H; c.periodOffsetS = 0; c.hourlyMinLeadS = 60; c.spacingS = SPACING;
  return c;
}

void test_hourly_next_slot_is_next_top_of_hour() {
  time_t now = utc(2026, 1, 10, 8, 0, 40);             // 10:00:40 IST, the 10:00 silent sync just ended
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 10, 0, 0, 20), now, scfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_HOURLY, p.plan.reason);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 9, 0), p.plan.target);   // 11:00 IST
  TEST_ASSERT_EQUAL_INT(1100, schedLocalHhmm(p.plan.target));
  TEST_ASSERT_EQUAL_UINT32(H - 40, p.plan.sleepS);
  TEST_ASSERT_EQUAL_UINT32(H - 40, p.plan.armedS);
}

void test_hourly_slot_is_local_hh00_in_summer_too() {
  time_t now = utc(2026, 7, 15, 9, 20);                // 12:20 IDT, knob wake ends; last sync 12:00
  SyncPlan p = planSyncSleep(now, true, utc(2026, 7, 14, 23, 0), utc(2026, 7, 15, 9, 0, 30), scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT(1300, schedLocalHhmm(p.plan.target));
}

void test_hourly_spacing_skips_a_slot_after_a_manual_sync() {
  // Hold-to-sync ended 10:20: 11:00 is only 40 min later -> 12:00.
  time_t now = utc(2026, 1, 10, 8, 25);
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 10, 8, 20), utc(2026, 1, 10, 8, 20), scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT(1200, schedLocalHhmm(p.plan.target));
  // 10:10 instead: 11:00 is exactly 50 min later -> kept.
  p = planSyncSleep(now, true, utc(2026, 1, 10, 8, 10), utc(2026, 1, 10, 8, 10), scfg());
  TEST_ASSERT_EQUAL_INT(1100, schedLocalHhmm(p.plan.target));
}

void test_hourly_min_lead() {
  // Going to sleep at 10:59:30 (no sync for hours): 11:00 is 30 s away -> 12:00.
  time_t now = utc(2026, 1, 10, 8, 59, 30);
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 10, 0, 0), utc(2026, 1, 10, 0, 0), scfg());
  TEST_ASSERT_EQUAL_INT(1200, schedLocalHhmm(p.plan.target));
  // 10:58:59: 61 s away -> 11:00 kept.
  p = planSyncSleep(utc(2026, 1, 10, 8, 58, 59), true, utc(2026, 1, 10, 0, 0), utc(2026, 1, 10, 0, 0), scfg());
  TEST_ASSERT_EQUAL_INT(1100, schedLocalHhmm(p.plan.target));
}

void test_hourly_0100_silent_0200_full() {
  time_t now = utc(2026, 1, 9, 22, 0, 30);             // 00:00:30 IST, after the 00:00 silent sync
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 9, 0, 0, 20), now, scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT(100, schedLocalHhmm(p.plan.target));
  now = utc(2026, 1, 9, 23, 0, 30);                    // 01:00:30, after the 01:00 one
  p = planSyncSleep(now, true, utc(2026, 1, 9, 0, 0, 20), now, scfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.plan.reason);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), p.plan.target);   // 02:00 IST = the full sync
}

void test_hourly_manual_sync_at_0130_keeps_the_0200_full_sync() {
  time_t now = utc(2026, 1, 9, 23, 31);                // hold-sync ended 01:30
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 9, 23, 30), utc(2026, 1, 9, 23, 30), scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), p.plan.target);
  // ...and the next slot after the 02:00 sync is 03:00.
  now = utc(2026, 1, 10, 0, 0, 25);
  p = planSyncSleep(now, true, now, now, scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT(300, schedLocalHhmm(p.plan.target));
}

void test_hourly_no_silent_slot_just_before_0200() {
  // A slot less than SPACING before the 02:00 target: the full sync covers it.
  // Grid offset 30 min (a :30 grid) puts a slot at 01:30 -> skipped for 02:00.
  SyncPlanCfg c = scfg();
  c.periodOffsetS = 30 * 60;
  time_t now = utc(2026, 1, 9, 22, 31);                // 00:31 IST, last sync 00:30
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 9, 0, 0), utc(2026, 1, 9, 22, 30, 20), c);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 10, 0, 0), p.plan.target);
}

void test_hourly_off_is_the_3718_daily_plan() {
  time_t now = utc(2026, 1, 10, 8, 0, 40);
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 10, 0, 0, 20), now, scfg(false));
  TEST_ASSERT_EQUAL_UINT8(PLAN_DAILY, p.plan.reason);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), p.plan.target);
}

void test_hourly_catch_up_and_no_clock_stay_full() {
  // Awake across 02:00 (lamp lit); the last FULL sync was yesterday, a silent
  // one ran at 01:00: going to sleep at 02:40 -> catch-up full sync in 60 s.
  time_t now = utc(2026, 1, 10, 0, 40);
  SyncPlan p = planSyncSleep(now, true, utc(2026, 1, 9, 0, 0, 20), utc(2026, 1, 9, 23, 0, 20), scfg());
  TEST_ASSERT_EQUAL_UINT8(PLAN_CATCH_UP, p.plan.reason);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
  TEST_ASSERT_EQUAL_UINT32(60, p.plan.armedS);
  // A silent sync after 02:00 doesn't count as tonight's full sync, but the
  // full one at 02:00 did: no catch-up, next slot 04:00 (03:00 is 30 min
  // after the 02:30 hold-sync).
  now = utc(2026, 1, 10, 1, 10);                       // 03:10
  p = planSyncSleep(now, true, utc(2026, 1, 10, 0, 0, 20), utc(2026, 1, 10, 0, 30), scfg());
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_SILENT, p.kind);
  TEST_ASSERT_EQUAL_INT(400, schedLocalHhmm(p.plan.target));
  p = planSyncSleep(1234, true, 0, 0, scfg());         // clock never set
  TEST_ASSERT_EQUAL_UINT8(PLAN_NO_CLOCK, p.plan.reason);
  TEST_ASSERT_EQUAL_UINT8(SYNC_KIND_FULL, p.kind);
}

void test_hourly_rc_slot_armed_exactly() {
  // <= DAILY_SYNC_RC_MIN_SLEEP_S: no drift guard even on the RC clock.
  time_t now = utc(2026, 1, 10, 8, 5);
  SyncPlan p = planSyncSleep(now, false, utc(2026, 1, 10, 0, 0), utc(2026, 1, 10, 8, 4), scfg());
  TEST_ASSERT_EQUAL_INT(1100, schedLocalHhmm(p.plan.target));
  TEST_ASSERT_EQUAL_UINT32(p.plan.sleepS, p.plan.armedS);
}

// A day (or several) of sleeps: each wake syncs for syncS and plans again.
// Every gap must be exactly one hour; full syncs only at the daily target.
static void simulateDays(time_t start, int hours, int *silent, int *full, time_t *fullAt, int maxFull) {
  time_t lastAny = start, lastFull = start, now = start;
  *silent = *full = 0;
  time_t prevTarget = 0;
  for (int i = 0; i < hours; i++) {
    SyncPlan p = planSyncSleep(now, true, lastFull, lastAny, scfg());
    if (prevTarget) TEST_ASSERT_EQUAL_INT64(prevTarget + (time_t)H, p.plan.target);
    prevTarget = p.plan.target;
    TEST_ASSERT_EQUAL_INT64(0, (p.plan.target % H));   // UTC hour grid
    now = p.plan.target + 25;                           // a 25 s sync
    lastAny = now;
    if (p.kind == SYNC_KIND_FULL) { if (*full < maxFull) fullAt[*full] = p.plan.target; (*full)++; lastFull = now; }
    else (*silent)++;
  }
}

void test_hourly_ordinary_day_23_silent_1_full() {
  int s = 0, f = 0; time_t at[4];
  simulateDays(utc(2026, 1, 10, 0, 0, 25), 24, &s, &f, at, 4);   // from 02:00:25 IST, 24 wakes
  TEST_ASSERT_EQUAL_INT(23, s);
  TEST_ASSERT_EQUAL_INT(1, f);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 1, 11, 0, 0), at[0]);
}

void test_hourly_spring_forward_night() {
  // 27 Mar 2026: 02:00 IST -> 03:00 IDT at 00:00 UTC. Slots stay hourly; that
  // night's full sync is at 03:00 IDT (the end of the gap: still 24 h after
  // the previous one), the next night's at 02:00 IDT, 23 h later: 23 + 22
  // silent syncs in between.
  int s = 0, f = 0; time_t at[4];
  simulateDays(utc(2026, 3, 26, 0, 0, 25), 47, &s, &f, at, 4);   // from 02:00 IST on the 26th
  TEST_ASSERT_EQUAL_INT(2, f);
  TEST_ASSERT_EQUAL_INT(45, s);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 0, 0), at[0]);
  TEST_ASSERT_EQUAL_INT(300, schedLocalHhmm(at[0]));
  TEST_ASSERT_EQUAL_INT64(utc(2026, 3, 27, 23, 0), at[1]);
  TEST_ASSERT_EQUAL_INT(200, schedLocalHhmm(at[1]));
}

void test_hourly_fall_back_night() {
  // 25 Oct 2026: 02:00 IDT -> 01:00 IST at 23:00 UTC on the 24th. Both 01:00s
  // get a silent slot (one hour apart); the full sync is 02:00 IST; 24 silent.
  int s = 0, f = 0; time_t at[4];
  simulateDays(utc(2026, 10, 23, 23, 0, 25), 25, &s, &f, at, 4);   // from 02:00 IDT on the 24th
  TEST_ASSERT_EQUAL_INT(1, f);
  TEST_ASSERT_EQUAL_INT(24, s);
  TEST_ASSERT_EQUAL_INT64(utc(2026, 10, 25, 0, 0), at[0]);
  TEST_ASSERT_EQUAL_INT(200, schedLocalHhmm(at[0]));
}

void test_classify_timer_wake() {
  SyncPlanCfg c = scfg();
  uint32_t r = 0;
  time_t slot = utc(2026, 1, 10, 9, 0);                // 11:00 IST silent slot
  time_t last = utc(2026, 1, 10, 8, 0, 30);
  TEST_ASSERT_EQUAL_UINT8(TWAKE_SILENT_SYNC, classifyTimerWake(slot, slot, SYNC_KIND_SILENT, last, c, &r));
  // RC 2 % fast over the hour: 72 s early -> still the slot.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_SILENT_SYNC, classifyTimerWake(slot - 72, slot, SYNC_KIND_SILENT, last, c, &r));
  TEST_ASSERT_EQUAL_UINT8(TWAKE_SILENT_SYNC, classifyTimerWake(slot + 120, slot, SYNC_KIND_SILENT, last, c, &r));
  // 20 min early (more than the 10 min lead) -> re-check.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_RECHECK, classifyTimerWake(slot - 1200, slot, SYNC_KIND_SILENT, last, c, &r));
  TEST_ASSERT_EQUAL_UINT32(1200, r);
  // A sync ended 10 min before the slot -> skip.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_SKIP, classifyTimerWake(slot, slot, SYNC_KIND_SILENT, slot - 600, c, &r));
  // ...but exactly SPACING ago is fine.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_SILENT_SYNC, classifyTimerWake(slot, slot, SYNC_KIND_SILENT, slot - SPACING, c, &r));
  // Full plan: the full sync, even right after another sync.
  time_t daily = utc(2026, 1, 10, 0, 0);
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FULL_SYNC, classifyTimerWake(daily - 30, daily, SYNC_KIND_FULL, daily - 600, c, &r));
  // RC drift-guard wake 90 min before 02:00 -> re-check.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_RECHECK, classifyTimerWake(daily - 5400, daily, SYNC_KIND_FULL, 0, c, &r));
  // Plan unknown: the 3.7.18 rule.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_RECHECK, classifyTimerWake(utc(2026, 1, 9, 23, 0), 0, SYNC_KIND_SILENT, 0, c, &r));
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FULL_SYNC, classifyTimerWake(utc(2026, 1, 10, 8, 0), 0, SYNC_KIND_SILENT, 0, c, &r));
  // No clock: the full (no-clock fallback) sync.
  TEST_ASSERT_EQUAL_UINT8(TWAKE_FULL_SYNC, classifyTimerWake(5000, slot, SYNC_KIND_SILENT, 0, c, &r));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_tz_rule_parses_like_israel);
  RUN_TEST(test_next_from_morning_is_tonight);
  RUN_TEST(test_next_before_target_is_same_night);
  RUN_TEST(test_just_after_target_takes_tomorrow);
  RUN_TEST(test_exactly_at_target_takes_tomorrow);
  RUN_TEST(test_within_lead_takes_tomorrow);
  RUN_TEST(test_lead_boundary);
  RUN_TEST(test_zero_lead_keeps_a_target_seconds_away);
  RUN_TEST(test_spring_forward_day_target_is_end_of_gap);
  RUN_TEST(test_spring_forward_from_just_before_gap);
  RUN_TEST(test_day_after_spring_forward_is_02_idt);
  RUN_TEST(test_fall_back_day_is_25_hours);
  RUN_TEST(test_fall_back_first_pass_of_repeated_hour);
  RUN_TEST(test_fall_back_second_pass_of_repeated_hour);
  RUN_TEST(test_target_inside_repeated_hour_takes_first_pass);
  RUN_TEST(test_day_after_fall_back);
  RUN_TEST(test_prev_target);
  RUN_TEST(test_rc_arm_early);
  RUN_TEST(test_early_wake_rechecks);
  RUN_TEST(test_plan_xtal_arms_exactly);
  RUN_TEST(test_plan_rc_arms_early);
  RUN_TEST(test_plan_no_clock_fallback);
  RUN_TEST(test_plan_catch_up_when_02_was_missed);
  RUN_TEST(test_plan_no_catch_up_after_sync_inside_lead);
  RUN_TEST(test_plan_no_catch_up_with_unknown_or_dateless_last_try);
  RUN_TEST(test_plan_no_catch_up_when_next_is_near);
  RUN_TEST(test_plan_within_lead_after_manual_sync_skips_tonight);
  RUN_TEST(test_hourly_next_slot_is_next_top_of_hour);
  RUN_TEST(test_hourly_slot_is_local_hh00_in_summer_too);
  RUN_TEST(test_hourly_spacing_skips_a_slot_after_a_manual_sync);
  RUN_TEST(test_hourly_min_lead);
  RUN_TEST(test_hourly_0100_silent_0200_full);
  RUN_TEST(test_hourly_manual_sync_at_0130_keeps_the_0200_full_sync);
  RUN_TEST(test_hourly_no_silent_slot_just_before_0200);
  RUN_TEST(test_hourly_off_is_the_3718_daily_plan);
  RUN_TEST(test_hourly_catch_up_and_no_clock_stay_full);
  RUN_TEST(test_hourly_rc_slot_armed_exactly);
  RUN_TEST(test_hourly_ordinary_day_23_silent_1_full);
  RUN_TEST(test_hourly_spring_forward_night);
  RUN_TEST(test_hourly_fall_back_night);
  RUN_TEST(test_classify_timer_wake);
  return UNITY_END();
}
