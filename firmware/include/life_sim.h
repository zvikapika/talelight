#pragma once
// Playback-screen cellular automaton (FW 3.7.37; pure C++, no Arduino --
// native-tested: test/test_life_sim). Until 3.7.36 the playback screen ran
// plain Conway B3/S23 from a 30 % soup and reseeded on stagnation; 3.7.37
// cycles through a table of life-like rules, each with a seed picked to
// show the rule off, its own generation interval and a run time, with a
// short wipe between patterns.
//
// Everything is static: grid 2 x 512 B, an 8-entry hash ring, a 10-entry
// shuffle order. No heap. main.cpp draws LifeSim::grid with drawPixelGrid().
#include <stdint.h>

#define LIFE_W 32            // 128 px / 4 px cells
#define LIFE_H 16            //  64 px / 4 px cells
#define LIFE_CELLS (LIFE_W * LIFE_H)
#define LIFE_HIST 8          // stagnation = the board repeats with period <= 8
#define LIFE_MAX_PATTERNS 10
#define LIFE_HOLD_MS     1500   // after stagnation: keep showing (stepping) this long, then wipe
#define LIFE_WIPE_STEP_MS  70   // wipe = LIFE_W / LIFE_WIPE_COLS frames this far apart
#define LIFE_WIPE_COLS      8

// Life-like rule "B<digits>/S<digits>": bit n of birth/survive set = a dead /
// live cell with n live neighbours (0..8) is alive next generation.
struct LifeRule {
  uint16_t birth;
  uint16_t survive;
};
// Accepts "B3/S23", "b36/s23", "B2/S" (empty set), "S23/B3"; '/' optional.
// Returns false (out untouched) on anything else (digit 9, junk, no B part).
bool lifeParseRule(const char *s, LifeRule *out);

enum LifeSeed : uint8_t {
  LS_SOUP = 0,        // whole board random, density %
  LS_SOUP_CENTER,     // random in the central 16 x 8, density %
  LS_SOUP_WIDE,       // random in the central 24 x 12, density %
  LS_R_PENTOMINO,     // R-pentomino in the centre
  LS_ACORN,           // acorn in the centre
  LS_REPLICATOR,      // HighLife replicator in the centre
  LS_SPARKS,          // a few dominoes scattered (Seeds-style ignition)
  LS_COUNT
};

struct LifePattern {
  const char *name;   // short id for logs / the sim tool
  const char *rule;   // "B3/S23"
  uint8_t  seed;      // LifeSeed
  uint8_t  density;   // % for the soup seeds
  uint16_t stepMs;    // generation interval
  uint16_t runSec;    // max run time (earlier on stagnation / die-out)
};

extern const LifePattern kLifePatterns[];
extern const uint8_t     kLifePatternCount;

// xorshift32; *state must be non-zero (0 is replaced by a constant).
uint32_t lifeRand(uint32_t *state);

// One generation on the LIFE_W x LIFE_H torus. Returns the live-cell count of next.
uint16_t lifeStep(const uint8_t *cur, uint8_t *next, LifeRule r);
// FNV-1a over the cells.
uint32_t lifeHash(const uint8_t *g);
// Clears g and lays down the seed.
void lifeSeedGrid(uint8_t *g, uint8_t seed, uint8_t density, uint32_t *rng);
// Stamps rows of '.'/'O' with (x0, y0) = top-left, wrapping on the torus.
void lifeStamp(uint8_t *g, const char *const *rows, int nRows, int x0, int y0);

// Stagnation: ring of the last LIFE_HIST board hashes.
struct LifeHistory {
  uint32_t h[LIFE_HIST];
  uint8_t  len;     // valid entries, oldest first
};
void lifeHistoryReset(LifeHistory *hi);
// Records hash; returns k (1..LIFE_HIST) if the board equals the one k
// generations ago (1 = still life, 2 = period-2 oscillator, ...), else 0.
uint8_t lifeHistoryPush(LifeHistory *hi, uint32_t hash);

// Pattern order: a shuffle of 0..n-1, reshuffled after each full pass; the
// next pass never starts with the pattern that ended the last one, and the
// very first pick is never avoidFirst (the last pattern of the previous
// playback; -1 = none).
struct LifeCycle {
  uint8_t  order[LIFE_MAX_PATTERNS];
  uint8_t  n;
  uint8_t  pos;
  uint32_t rng;
};
void    lifeCycleInit(LifeCycle *c, uint8_t n, uint32_t rngSeed, int avoidFirst);
uint8_t lifeCycleNext(LifeCycle *c);

enum LifePhase : uint8_t { LP_RUN = 0, LP_HOLD, LP_WIPE };
enum LifeEnd : uint8_t { LE_NONE = 0, LE_TIMEOUT, LE_STAGNANT, LE_DIED };

struct LifeSim {
  uint8_t     grid[LIFE_CELLS];
  uint8_t     next[LIFE_CELLS];
  LifeRule    rule;
  LifeHistory hist;
  LifeCycle   cycle;
  const LifePattern *table;
  uint8_t     tableN;
  uint8_t     pattern;      // index into table
  uint8_t     phase;        // LifePhase
  uint8_t     lastEnd;      // LifeEnd of the previous pattern
  uint8_t     wipeCol;
  uint8_t     period;       // stagnation period found (0 = none)
  bool        started;
  uint16_t    gen;          // generations of the current pattern
  uint16_t    patternsShown;
  uint32_t    patternStartMs;
  uint32_t    lastStepMs;
  uint32_t    phaseStartMs;
  uint32_t    rng;
};

// table/n = kLifePatterns/kLifePatternCount in firmware (tests may pass their own).
void lifeSimStart(LifeSim *s, const LifePattern *table, uint8_t n, uint32_t rngSeed, int avoidFirst);
// Advance by wall clock; true = s->grid changed (redraw it).
bool lifeSimTick(LifeSim *s, uint32_t nowMs);
