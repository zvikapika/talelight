// Desktop sim of src/life_sim.cpp (the exact firmware code) on the 32 x 16
// torus -- used to pick the FW 3.7.37 playback-screen pattern table.
//   c++ -std=c++17 -O2 -I../../include ../../src/life_sim.cpp life_sim_tool.cpp -o life_sim_tool
//   ./life_sim_tool eval            liveliness stats of candidate rule+seed combos
//   ./life_sim_tool dump [frames] [seed] [stride]   kLifePatterns frames (every stride-th gen) as text, for contact_sheet.py
//   ./life_sim_tool bench           host cost of one generation (step + hash)
#include "life_sim.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <chrono>
#include <vector>
#include <algorithm>

struct Cand { const char *name, *rule; uint8_t seed, density; };

static const Cand kCands[] = {
  { "conway-soup30",   "B3/S23",        LS_SOUP, 30 },
  { "conway-rpent",    "B3/S23",        LS_R_PENTOMINO, 0 },
  { "conway-acorn",    "B3/S23",        LS_ACORN, 0 },
  { "highlife-repl",   "B36/S23",       LS_REPLICATOR, 0 },
  { "highlife-soup30", "B36/S23",       LS_SOUP, 30 },
  { "daynight-soup50", "B3678/S34678",  LS_SOUP, 50 },
  { "daynight-ctr60",  "B3678/S34678",  LS_SOUP_CENTER, 60 },
  { "seeds-sparks",    "B2/S",          LS_SPARKS, 0 },
  { "seeds-ctr10",     "B2/S",          LS_SOUP_CENTER, 10 },
  { "morley-soup30",   "B368/S245",     LS_SOUP, 30 },
  { "morley-ctr40",    "B368/S245",     LS_SOUP_CENTER, 40 },
  { "2x2-soup30",      "B36/S125",      LS_SOUP, 30 },
  { "2x2-ctr40",       "B36/S125",      LS_SOUP_CENTER, 40 },
  { "lwod-acorn",      "B3/S012345678", LS_ACORN, 0 },
  { "lwod-rpent",      "B3/S012345678", LS_R_PENTOMINO, 0 },
  { "maze-rpent",      "B3/S12345",     LS_R_PENTOMINO, 0 },
  { "maze-ctr30",      "B3/S12345",     LS_SOUP_CENTER, 30 },
  { "coral-ctr40",     "B3/S45678",     LS_SOUP_CENTER, 40 },
  { "amoeba-ctr45",    "B357/S1358",    LS_SOUP_CENTER, 45 },
  { "amoeba-soup30",   "B357/S1358",    LS_SOUP, 30 },
  { "anneal-soup50",   "B4678/S35678",  LS_SOUP, 50 },
  { "diamoeba-ctr50",  "B35678/S5678",  LS_SOUP_CENTER, 50 },
  { "replicator-rpent","B1357/S1357",   LS_R_PENTOMINO, 0 },
  { "morley-soup45",   "B368/S245",     LS_SOUP, 45 },
  { "morley-repl",     "B368/S245",     LS_REPLICATOR, 0 },
  { "highlife-soup40", "B36/S23",       LS_SOUP, 40 },
  { "drylife-soup30",  "B37/S23",       LS_SOUP, 30 },
  { "pedestr-soup30",  "B38/S23",       LS_SOUP, 30 },
  { "mazectric-rpent", "B3/S1234",      LS_R_PENTOMINO, 0 },
  { "walled-ctr50",    "B45678/S2345",  LS_SOUP_CENTER, 50 },
  { "longlife-ctr50",  "B345/S5",       LS_SOUP_CENTER, 50 },
  { "gnarl-sparks",    "B1/S1",         LS_SPARKS, 0 },
  { "daynight-soup45", "B3678/S34678",  LS_SOUP, 45 },
  { "daynight-soup42", "B3678/S34678",  LS_SOUP, 42 },
  { "daynight-soup38", "B3678/S34678",  LS_SOUP, 38 },
  { "daynight-wide50", "B3678/S34678",  LS_SOUP_WIDE, 50 },
  { "daynight-wide55", "B3678/S34678",  LS_SOUP_WIDE, 55 },
  { "daynight-wide60", "B3678/S34678",  LS_SOUP_WIDE, 60 },
  { "2x2-soup20",      "B36/S125",      LS_SOUP, 20 },
  { "amoeba-ctr35",    "B357/S1358",    LS_SOUP_CENTER, 35 },
};

static int eval(int gens, int runs) {
  printf("%-17s %5s %5s %6s %6s %6s %6s %6s\n", "cand", "died", "stag", "medEnd", "pop%", "chg%", "endPop", "full%");
  for (const Cand &c : kCands) {
    LifeRule r;
    if (!lifeParseRule(c.rule, &r)) { printf("%s: bad rule\n", c.name); return 1; }
    int died = 0, stag = 0;
    std::vector<int> ends;
    double popSum = 0, chgSum = 0, endPop = 0; long samples = 0; int full = 0;
    for (int k = 0; k < runs; k++) {
      uint32_t rng = 1234567u + 7919u * k;
      uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
      lifeSeedGrid(g, c.seed, c.density, &rng);
      LifeHistory h; lifeHistoryReset(&h); lifeHistoryPush(&h, lifeHash(g));
      int end = gens; int lastAlive = 0;
      for (int t = 1; t <= gens; t++) {
        uint16_t a = lifeStep(g, n, r);
        int chg = 0; for (int i = 0; i < LIFE_CELLS; i++) chg += g[i] != n[i];
        memcpy(g, n, LIFE_CELLS);
        popSum += a; chgSum += chg; samples++; lastAlive = a;
        if (a == 0) { died++; end = t; break; }
        if (lifeHistoryPush(&h, lifeHash(g))) { stag++; end = t; break; }
      }
      ends.push_back(end);
      endPop += lastAlive;
      if (lastAlive > LIFE_CELLS * 0.6) full++;
    }
    std::sort(ends.begin(), ends.end());
    printf("%-17s %5d %5d %6d %6.1f %6.1f %6.1f %6.0f\n", c.name, died, stag, ends[ends.size() / 2],
           100.0 * popSum / samples / LIFE_CELLS, 100.0 * chgSum / samples / LIFE_CELLS,
           100.0 * endPop / runs / LIFE_CELLS, 100.0 * full / runs);
  }
  return 0;
}

// Runs each kLifePatterns entry through the real LifeSim engine (stepping the
// clock by the entry's stepMs) and prints frames: "P <idx> <name> <rule>",
// then "G <gen>" + LIFE_H rows. Also prints a summary line per pattern
// ("S <name> gens=<n> end=<why> period=<k> secs=<t>") over a full run.
static int dump(int gens, uint32_t seed, int stride) {
  for (uint8_t i = 0; i < kLifePatternCount; i++) {
    LifePattern one = kLifePatterns[i];
    LifeSim *s = new LifeSim;
    lifeSimStart(s, &one, 1, seed + i, -1);
    uint32_t now = 1000;
    lifeSimTick(s, now);
    printf("P %u %s %s\n", i, one.name, one.rule);
    int shown = 0;
    uint8_t lastEnd = LE_NONE; uint32_t endAt = 0; uint16_t endGen = 0; uint8_t endPeriod = 0;
    bool frameDue = true;
    while (true) {
      if (frameDue && s->phase != LP_WIPE && shown < gens && s->gen % stride == 0) {
        printf("G %u\n", s->gen);
        for (int y = 0; y < LIFE_H; y++) {
          for (int x = 0; x < LIFE_W; x++) putchar(s->grid[y * LIFE_W + x] ? 'O' : '.');
          putchar('\n');
        }
        shown++;
      }
      uint8_t prevPhase = s->phase;
      uint16_t prevGen = s->gen; uint8_t prevPeriod = s->period;
      now += 10;
      frameDue = lifeSimTick(s, now);
      if (prevPhase != LP_WIPE && s->phase == LP_WIPE) {
        lastEnd = s->lastEnd; endAt = now; endGen = prevGen; endPeriod = prevPeriod;
        break;
      }
      if (now > 1000 + 120000) break;
    }
    const char *why[] = { "none", "timeout", "stagnant", "died" };
    printf("S %s gens=%u end=%s period=%u secs=%.1f\n", one.name, endGen, why[lastEnd], endPeriod, (endAt - 1000) / 1000.0);
    delete s;
  }
  return 0;
}

// Candidate frames at sampled generations (same text format as dump).
static int cdump(int argc, char **argv) {
  static const int kAt[] = { 0, 3, 8, 15, 30, 60, 100, 160 };
  for (int a = 2; a < argc; a++) {
    const Cand *c = nullptr;
    for (const Cand &k : kCands) if (!strcmp(k.name, argv[a])) c = &k;
    if (!c) { fprintf(stderr, "no cand %s\n", argv[a]); return 1; }
    LifeRule r; lifeParseRule(c->rule, &r);
    uint32_t rng = 1234567u;
    uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
    lifeSeedGrid(g, c->seed, c->density, &rng);
    printf("P %d %s %s\n", a, c->name, c->rule);
    int t = 0;
    for (int ai = 0; ai < 8; ai++) {
      while (t < kAt[ai]) { lifeStep(g, n, r); memcpy(g, n, LIFE_CELLS); t++; }
      printf("G %d\n", t);
      for (int y = 0; y < LIFE_H; y++) {
        for (int x = 0; x < LIFE_W; x++) putchar(g[y * LIFE_W + x] ? 'O' : '.');
        putchar('\n');
      }
    }
  }
  return 0;
}

// The 3.7.36 step (main.cpp _lifeStep/_lifeChecksum), kept here only as the
// "before" reference for bench.
static uint8_t g_old[LIFE_CELLS], g_oldNext[LIFE_CELLS];
static int oldStep() {
  int alive = 0;
  for (int y = 0; y < LIFE_H; y++)
    for (int x = 0; x < LIFE_W; x++) {
      int n = 0;
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
          if (dx == 0 && dy == 0) continue;
          n += g_old[((y + dy + LIFE_H) % LIFE_H) * LIFE_W + (x + dx + LIFE_W) % LIFE_W];
        }
      uint8_t c = g_old[y * LIFE_W + x];
      uint8_t v = c ? (n == 2 || n == 3) : (n == 3);
      g_oldNext[y * LIFE_W + x] = v;
      alive += v;
    }
  memcpy(g_old, g_oldNext, LIFE_CELLS);
  uint32_t h = 2166136261u;
  for (int i = 0; i < LIFE_CELLS; i++) { h ^= g_old[i]; h *= 16777619u; }
  return alive + (int)(h & 1);
}

static int bench() {
  {
    uint32_t rng = 42;
    const int N = 200000;
    volatile int sink = 0;
    lifeSeedGrid(g_old, LS_SOUP, 30, &rng);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
      sink += oldStep();
      if ((i & 1023) == 0) lifeSeedGrid(g_old, LS_SOUP, 30, &rng);
    }
    auto t1 = std::chrono::steady_clock::now();
    printf("host: %.2f us per generation, 3.7.36 step (reference)\n",
           std::chrono::duration<double, std::micro>(t1 - t0).count() / N);
  }
  uint8_t g[LIFE_CELLS], n[LIFE_CELLS];
  uint32_t rng = 42;
  LifeRule r; lifeParseRule("B3/S23", &r);
  lifeSeedGrid(g, LS_SOUP, 30, &rng);
  const int N = 200000;
  volatile uint32_t sink = 0;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < N; i++) {
    lifeStep(g, n, r);
    memcpy(g, n, LIFE_CELLS);
    sink += lifeHash(g);
    if ((i & 1023) == 0) lifeSeedGrid(g, LS_SOUP, 30, &rng);
  }
  auto t1 = std::chrono::steady_clock::now();
  double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / N;
  printf("host: %.2f us per generation (step + copy + hash), sizeof(LifeSim)=%zu B\n", us, sizeof(LifeSim));
  return 0;
}

int main(int argc, char **argv) {
  const char *cmd = argc > 1 ? argv[1] : "eval";
  if (!strcmp(cmd, "eval")) return eval(argc > 2 ? atoi(argv[2]) : 250, 40);
  if (!strcmp(cmd, "dump")) return dump(argc > 2 ? atoi(argv[2]) : 8, argc > 3 ? (uint32_t)atoi(argv[3]) : 7, argc > 4 ? atoi(argv[4]) : 1);
  if (!strcmp(cmd, "bench")) return bench();
  if (!strcmp(cmd, "cdump")) return cdump(argc, argv);
  fprintf(stderr, "usage: %s eval [gens] | dump [frames] [seed] [stride] | bench\n", argv[0]);
  return 2;
}
