// Host-side unit tests for src/life_sim.cpp (FW 3.7.37): pio test -e native
// Rule masks, the step on the 32 x 16 torus, stagnation detection, pattern
// cycling order and the engine's pattern lifecycle (run / hold / wipe).
#include <unity.h>
#include <string.h>
#include "life_sim.h"

void setUp() {}
void tearDown() {}

#define M(n) (1u << (n))

// ── B/S parsing ─────────────────────────────────────────────────────────────
static void test_parse_rules() {
  LifeRule r;
  TEST_ASSERT_TRUE(lifeParseRule("B3/S23", &r));
  TEST_ASSERT_EQUAL_HEX16(M(3), r.birth);
  TEST_ASSERT_EQUAL_HEX16(M(2) | M(3), r.survive);
  TEST_ASSERT_TRUE(lifeParseRule("B36/S23", &r));
  TEST_ASSERT_EQUAL_HEX16(M(3) | M(6), r.birth);
  TEST_ASSERT_TRUE(lifeParseRule("B3678/S34678", &r));
  TEST_ASSERT_EQUAL_HEX16(M(3) | M(6) | M(7) | M(8), r.birth);
  TEST_ASSERT_EQUAL_HEX16(M(3) | M(4) | M(6) | M(7) | M(8), r.survive);
  TEST_ASSERT_TRUE(lifeParseRule("B2/S", &r));                       // Seeds: nothing survives
  TEST_ASSERT_EQUAL_HEX16(M(2), r.birth);
  TEST_ASSERT_EQUAL_HEX16(0, r.survive);
  TEST_ASSERT_TRUE(lifeParseRule("B3/S012345678", &r));              // Life without Death
  TEST_ASSERT_EQUAL_HEX16(0x1FF, r.survive);
  LifeRule a, b;
  TEST_ASSERT_TRUE(lifeParseRule("s23/b3", &a));                     // order / case free
  TEST_ASSERT_TRUE(lifeParseRule("B3S23", &b));                      // '/' optional
  TEST_ASSERT_EQUAL_HEX16(M(3), a.birth);  TEST_ASSERT_EQUAL_HEX16(M(2) | M(3), a.survive);
  TEST_ASSERT_EQUAL_HEX16(M(3), b.birth);  TEST_ASSERT_EQUAL_HEX16(M(2) | M(3), b.survive);
}

static void test_parse_rejects() {
  LifeRule r = { 0xABC, 0xDEF };
  const char *bad[] = { "B9/S23", "3/23", "B3", "S23", "", "B3/S2x", "B3/B6/S23", "/B3/S23", "B3 /S23" };
  for (const char *s : bad) {
    TEST_ASSERT_FALSE_MESSAGE(lifeParseRule(s, &r), s);
    TEST_ASSERT_EQUAL_HEX16(0xABC, r.birth);                         // untouched
    TEST_ASSERT_EQUAL_HEX16(0xDEF, r.survive);
  }
  TEST_ASSERT_FALSE(lifeParseRule(nullptr, &r));
}

static void test_pattern_table() {
  TEST_ASSERT_TRUE(kLifePatternCount >= 5 && kLifePatternCount <= 10);
  int rules = 0;
  for (uint8_t i = 0; i < kLifePatternCount; i++) {
    const LifePattern &p = kLifePatterns[i];
    LifeRule r;
    TEST_ASSERT_TRUE_MESSAGE(lifeParseRule(p.rule, &r), p.name);
    TEST_ASSERT_TRUE_MESSAGE(r.birth & ~M(0), p.name);                // B0 would strobe the panel
    TEST_ASSERT_TRUE(p.seed < LS_COUNT);
    TEST_ASSERT_TRUE(p.stepMs >= 80 && p.stepMs <= 400);
    TEST_ASSERT_TRUE(p.runSec >= 3 && p.runSec <= 40);
    bool newRule = true;
    for (uint8_t j = 0; j < i; j++) if (!strcmp(kLifePatterns[j].rule, p.rule)) newRule = false;
    rules += newRule;
  }
  TEST_ASSERT_TRUE(rules >= 5 && rules <= 8);
}

// ── Step ────────────────────────────────────────────────────────────────────
static void clear(uint8_t *g) { memset(g, 0, LIFE_CELLS); }
static uint8_t at(const uint8_t *g, int x, int y) {
  return g[(((y % LIFE_H) + LIFE_H) % LIFE_H) * LIFE_W + ((x % LIFE_W) + LIFE_W) % LIFE_W];
}
static LifeRule conway() { LifeRule r; lifeParseRule("B3/S23", &r); return r; }

static void test_step_conway_basics() {
  uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
  const char *blk[] = { "OO", "OO" };
  clear(g); lifeStamp(g, blk, 2, 5, 5);
  TEST_ASSERT_EQUAL_UINT16(4, lifeStep(g, n, conway()));
  TEST_ASSERT_EQUAL_MEMORY(g, n, LIFE_CELLS);                        // block = still life

  const char *blinker[] = { "OOO" };
  clear(g); lifeStamp(g, blinker, 1, 10, 7);
  TEST_ASSERT_EQUAL_UINT16(3, lifeStep(g, n, conway()));
  TEST_ASSERT_EQUAL_UINT8(1, at(n, 11, 6)); TEST_ASSERT_EQUAL_UINT8(1, at(n, 11, 7)); TEST_ASSERT_EQUAL_UINT8(1, at(n, 11, 8));
  TEST_ASSERT_EQUAL_UINT8(0, at(n, 10, 7));
  uint8_t n2[LIFE_CELLS]; lifeStep(n, n2, conway());
  TEST_ASSERT_EQUAL_MEMORY(g, n2, LIFE_CELLS);                       // period 2
}

static void test_step_torus_wrap() {
  uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
  const char *blinker[] = { "OOO" };
  clear(g); lifeStamp(g, blinker, 1, LIFE_W - 1, 0);                // cells x = 31, 0, 1 on row 0
  TEST_ASSERT_EQUAL_UINT8(1, at(g, 31, 0)); TEST_ASSERT_EQUAL_UINT8(1, at(g, 1, 0));
  lifeStep(g, n, conway());
  TEST_ASSERT_EQUAL_UINT8(1, at(n, 0, LIFE_H - 1));                 // vertical, through the top edge
  TEST_ASSERT_EQUAL_UINT8(1, at(n, 0, 0));
  TEST_ASSERT_EQUAL_UINT8(1, at(n, 0, 1));
  // a glider is back to its shape one cell diagonally on after 4 gens -- also across the corner
  const char *glider[] = { ".O.", "..O", "OOO" };
  uint8_t ref[LIFE_CELLS];
  clear(g); lifeStamp(g, glider, 3, LIFE_W - 2, LIFE_H - 2);
  clear(ref); lifeStamp(ref, glider, 3, LIFE_W - 1, LIFE_H - 1);
  for (int k = 0; k < 4; k++) { lifeStep(g, n, conway()); memcpy(g, n, LIFE_CELLS); }
  TEST_ASSERT_EQUAL_MEMORY(ref, g, LIFE_CELLS);
}

static void test_step_other_rules() {
  uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
  LifeRule seeds; lifeParseRule("B2/S", &seeds);
  const char *dom[] = { "OO" };
  clear(g); lifeStamp(g, dom, 1, 10, 8);
  TEST_ASSERT_EQUAL_UINT16(4, lifeStep(g, n, seeds));               // domino -> 2 cells above, 2 below; originals die
  TEST_ASSERT_EQUAL_UINT8(0, at(n, 10, 8)); TEST_ASSERT_EQUAL_UINT8(1, at(n, 10, 7)); TEST_ASSERT_EQUAL_UINT8(1, at(n, 11, 9));
  LifeRule hl; lifeParseRule("B36/S23", &hl);
  const char *six[] = { "OOO", "...", "OOO" };                       // centre row cells have 6 neighbours
  clear(g); lifeStamp(g, six, 3, 4, 4);
  lifeStep(g, n, hl);
  TEST_ASSERT_EQUAL_UINT8(1, at(n, 5, 5));                           // B6: born in HighLife
  lifeStep(g, n, conway());
  TEST_ASSERT_EQUAL_UINT8(0, at(n, 5, 5));                           // ... not in Conway
}

// ── Stagnation ──────────────────────────────────────────────────────────────
static void test_history_periods() {
  LifeHistory h; lifeHistoryReset(&h);
  TEST_ASSERT_EQUAL_UINT8(0, lifeHistoryPush(&h, 1));
  TEST_ASSERT_EQUAL_UINT8(1, lifeHistoryPush(&h, 1));               // still life
  lifeHistoryReset(&h);
  lifeHistoryPush(&h, 10); lifeHistoryPush(&h, 20);
  TEST_ASSERT_EQUAL_UINT8(2, lifeHistoryPush(&h, 10));              // period 2
  lifeHistoryReset(&h);
  lifeHistoryPush(&h, 1); lifeHistoryPush(&h, 2); lifeHistoryPush(&h, 3);
  TEST_ASSERT_EQUAL_UINT8(3, lifeHistoryPush(&h, 1));               // period 3 (pulsar-like)
  lifeHistoryReset(&h);
  for (uint32_t i = 0; i < 100; i++) TEST_ASSERT_EQUAL_UINT8(0, lifeHistoryPush(&h, 1000 + i));
  // a repeat older than LIFE_HIST generations is not stagnation (a glider lapping the torus)
  lifeHistoryReset(&h);
  for (uint32_t i = 0; i <= LIFE_HIST; i++) lifeHistoryPush(&h, 500 + i);   // 500 .. 508
  TEST_ASSERT_EQUAL_UINT8(0, lifeHistoryPush(&h, 500));
  TEST_ASSERT_EQUAL_UINT8(LIFE_HIST, lifeHistoryPush(&h, 502));    // 8 back is still detected
}

static void test_history_on_real_boards() {
  uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
  const char *blinker[] = { "OOO" };
  clear(g); lifeStamp(g, blinker, 1, 3, 3);
  LifeHistory h; lifeHistoryReset(&h); lifeHistoryPush(&h, lifeHash(g));
  lifeStep(g, n, conway()); memcpy(g, n, LIFE_CELLS);
  TEST_ASSERT_EQUAL_UINT8(0, lifeHistoryPush(&h, lifeHash(g)));
  lifeStep(g, n, conway()); memcpy(g, n, LIFE_CELLS);
  TEST_ASSERT_EQUAL_UINT8(2, lifeHistoryPush(&h, lifeHash(g)));
}

// ── Cycling order ───────────────────────────────────────────────────────────
static void test_cycle_permutations_and_no_repeat() {
  for (uint32_t seed = 1; seed < 400; seed++) {
    for (uint8_t n = 2; n <= LIFE_MAX_PATTERNS; n++) {
      LifeCycle c; lifeCycleInit(&c, n, seed * 2654435761u, (int)(seed % n));
      int prev = -1;
      uint8_t first = 0;
      for (int pass = 0; pass < 4; pass++) {
        uint16_t seen = 0;
        for (uint8_t k = 0; k < n; k++) {
          uint8_t p = lifeCycleNext(&c);
          if (pass == 0 && k == 0) first = p;
          TEST_ASSERT_TRUE(p < n);
          TEST_ASSERT_FALSE(seen & (1u << p));                       // each pass = a permutation
          seen |= (uint16_t)(1u << p);
          TEST_ASSERT_TRUE(p != prev);                               // never the same twice running
          prev = p;
        }
        TEST_ASSERT_EQUAL_HEX16((1u << n) - 1, seen);
      }
      TEST_ASSERT_TRUE(first != seed % n);                           // the previous playback's last pattern doesn't open
    }
  }
}

static void test_cycle_deterministic_and_single() {
  LifeCycle a, b;
  lifeCycleInit(&a, 8, 12345, -1); lifeCycleInit(&b, 8, 12345, -1);
  for (int i = 0; i < 40; i++) TEST_ASSERT_EQUAL_UINT8(lifeCycleNext(&a), lifeCycleNext(&b));
  // different seeds give different orders (over 8! orders, some pair must differ)
  int diff = 0;
  for (uint32_t s = 1; s < 20; s++) {
    lifeCycleInit(&a, 8, s, -1); lifeCycleInit(&b, 8, s + 1000, -1);
    for (int i = 0; i < 8; i++) diff += lifeCycleNext(&a) != lifeCycleNext(&b);
  }
  TEST_ASSERT_TRUE(diff > 0);
  LifeCycle one; lifeCycleInit(&one, 1, 99, 0);
  for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL_UINT8(0, lifeCycleNext(&one));
}

// ── Engine ──────────────────────────────────────────────────────────────────
// Runs the sim with a 10 ms clock until the pattern changes (or limitMs);
// returns the time it changed and the frames it drew.
struct RunOut { uint32_t endMs; uint8_t end; uint16_t gens; int wipeFrames; uint8_t period; };
static RunOut runPattern(LifeSim *s, uint32_t *now, uint32_t limitMs) {
  RunOut o = { 0, LE_NONE, 0, 0, 0 };
  uint16_t shown = s->patternsShown;
  uint32_t stop = *now + limitMs;
  while (*now < stop) {
    *now += 10;
    uint8_t ph = s->phase;
    bool drawn = lifeSimTick(s, *now);
    if (s->patternsShown != shown) { o.endMs = *now; return o; }
    if (ph != LP_WIPE && s->phase == LP_WIPE) { o.end = s->lastEnd; o.gens = s->gen; o.period = s->period; }
    if (s->phase == LP_WIPE && drawn) o.wipeFrames++;
  }
  return o;
}

static void test_engine_stagnation_hold_wipe() {
  // Everything survives and only 5-neighbour cells are born: a 30 % soup
  // fills a few holes and freezes within a few generations (a still life).
  static const LifePattern t[] = {
    { "frozen", "B5/S012345678", LS_SOUP, 30, 100, 30 },
    { "frozen2", "B5/S012345678", LS_SOUP, 30, 100, 30 },
  };
  LifeSim *s = new LifeSim;
  lifeSimStart(s, t, 2, 777, -1);
  uint32_t now = 5000;
  TEST_ASSERT_TRUE(lifeSimTick(s, now));                              // gen 0 drawn at once
  TEST_ASSERT_EQUAL_UINT16(1, s->patternsShown);
  uint8_t first = s->pattern;
  RunOut o = runPattern(s, &now, 60000);
  TEST_ASSERT_EQUAL_UINT8(LE_STAGNANT, o.end);
  TEST_ASSERT_EQUAL_UINT8(1, o.period);
  TEST_ASSERT_EQUAL_INT(LIFE_W / LIFE_WIPE_COLS, o.wipeFrames);
  // stagnant soon after start, then LIFE_HOLD_MS hold + the wipe -- far before the 30 s run time
  TEST_ASSERT_TRUE(o.endMs - 5000 < 10000);
  TEST_ASSERT_TRUE(o.endMs - 5000 >= LIFE_HOLD_MS);
  TEST_ASSERT_EQUAL_UINT16(2, s->patternsShown);
  TEST_ASSERT_TRUE(s->pattern != first);
  TEST_ASSERT_EQUAL_UINT8(LP_RUN, s->phase);
  TEST_ASSERT_EQUAL_UINT16(0, s->gen);
  delete s;
}

static void test_engine_die_out_and_timeout() {
  static const LifePattern t[] = {
    { "dies", "B/S", LS_SOUP, 30, 100, 30 },                          // nothing born, nothing survives
    { "repl", "B36/S23", LS_REPLICATOR, 0, 100, 1 },                  // lively ~55 gens; capped at 1 s
  };
  LifeSim *s = new LifeSim;
  lifeSimStart(s, t, 2, 4242, 1);                                     // avoidFirst = 1 -> "dies" first
  uint32_t now = 0;
  lifeSimTick(s, now);
  TEST_ASSERT_EQUAL_UINT8(0, s->pattern);
  RunOut o = runPattern(s, &now, 60000);
  TEST_ASSERT_EQUAL_UINT8(LE_DIED, o.end);
  TEST_ASSERT_EQUAL_UINT16(1, o.gens);
  TEST_ASSERT_EQUAL_UINT8(1, s->pattern);
  uint32_t start = now;
  o = runPattern(s, &now, 60000);
  TEST_ASSERT_EQUAL_UINT8(LE_TIMEOUT, o.end);
  TEST_ASSERT_TRUE(o.gens >= 9 && o.gens <= 10);                      // 1 s at 100 ms
  TEST_ASSERT_TRUE(now - start >= 1000 && now - start < 1000 + 6 * LIFE_WIPE_STEP_MS);
  delete s;
}

static void test_engine_step_interval_and_wipe_clears() {
  static const LifePattern t[] = { { "repl", "B36/S23", LS_REPLICATOR, 0, 150, 2 } };
  LifeSim *s = new LifeSim;
  lifeSimStart(s, t, 1, 1, -1);
  uint32_t now = 100;
  lifeSimTick(s, now);
  TEST_ASSERT_FALSE(lifeSimTick(s, now + 149));                      // not due yet
  TEST_ASSERT_TRUE(lifeSimTick(s, now + 150));
  TEST_ASSERT_EQUAL_UINT16(1, s->gen);
  now += 150;
  while (s->phase != LP_WIPE) { now += 10; lifeSimTick(s, now); }
  int frames = 0;
  while (s->phase == LP_WIPE) {
    now += 10;
    if (lifeSimTick(s, now) && s->phase == LP_WIPE) {
      frames++;
      for (int y = 0; y < LIFE_H; y++)
        for (int x = 0; x < frames * LIFE_WIPE_COLS; x++) TEST_ASSERT_EQUAL_UINT8(0, at(s->grid, x, y));
    }
  }
  TEST_ASSERT_EQUAL_INT(LIFE_W / LIFE_WIPE_COLS, frames);
  TEST_ASSERT_EQUAL_UINT16(2, s->patternsShown);                     // single pattern: restarts itself
  delete s;
}

static void test_real_table_cycles_all_patterns() {
  LifeSim *s = new LifeSim;
  lifeSimStart(s, kLifePatterns, kLifePatternCount, 2024, -1);
  uint32_t now = 0;
  uint16_t seen = 0;
  lifeSimTick(s, now);
  seen |= (uint16_t)(1u << s->pattern);
  uint32_t total = 0;
  for (uint8_t i = 0; i < kLifePatternCount; i++) total += kLifePatterns[i].runSec * 1000u + LIFE_HOLD_MS + 1000;
  while (now < total && s->patternsShown <= kLifePatternCount) {
    now += 10;
    lifeSimTick(s, now);
    seen |= (uint16_t)(1u << s->pattern);
  }
  TEST_ASSERT_EQUAL_HEX16((1u << kLifePatternCount) - 1, seen);      // every pattern shown within one pass
  TEST_ASSERT_TRUE(sizeof(LifeSim) < 1200);                           // bounded RAM, no heap in firmware
  delete s;
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_parse_rules);
  RUN_TEST(test_parse_rejects);
  RUN_TEST(test_pattern_table);
  RUN_TEST(test_step_conway_basics);
  RUN_TEST(test_step_torus_wrap);
  RUN_TEST(test_step_other_rules);
  RUN_TEST(test_history_periods);
  RUN_TEST(test_history_on_real_boards);
  RUN_TEST(test_cycle_permutations_and_no_repeat);
  RUN_TEST(test_cycle_deterministic_and_single);
  RUN_TEST(test_engine_stagnation_hold_wipe);
  RUN_TEST(test_engine_die_out_and_timeout);
  RUN_TEST(test_engine_step_interval_and_wipe_clears);
  RUN_TEST(test_real_table_cycles_all_patterns);
  return UNITY_END();
}
