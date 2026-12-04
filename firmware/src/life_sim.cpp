#include "life_sim.h"
#include <string.h>

// ── Pattern table ───────────────────────────────────────────────────────────
// Picked with scripts/life_sim_tool (desktop sim of exactly this code on the
// 32 x 16 torus; see docs/firmware.md "Playback screen"). Each entry = one
// rule + a seed that shows it off. Chaotic rules step slower, sparse ones
// faster; runSec caps the boring tail (sparse debris, endless soup).
//
// Rejected on the 32 x 16 torus (life_sim_tool eval + contact sheet): Life
// without Death B3/S012345678 and Anneal B4678/S35678 (end as a mostly-white
// static screen), Coral B3/S45678, Diamoeba, Replicator B1357/S1357 (die in
// 10-20 generations), 2x2 B36/S125, Amoeba B357/S1358 from a full soup,
// Gnarl B1/S1 (flicker noise), Long Life B345/S5 (one small oscillator), a
// glider/LWSS fleet (7 cells that never meet), Amoeba from a centre soup
// (dwindles to a few dots).
const LifePattern kLifePatterns[] = {
  // name         rule             seed            dens step  run s
  { "conway",    "B3/S23",        LS_SOUP,         30, 160,  30 },  // classic soup, ~230 gens before it settles
  { "rpent",     "B3/S23",        LS_R_PENTOMINO,   0, 120,  25 },  // methuselah: 5 cells -> chaos -> debris (~140 gens)
  { "highlife",  "B36/S23",       LS_REPLICATOR,    0, 150,  12 },  // the replicator copies itself, copies collide (~55 gens)
  { "daynight",  "B3678/S34678",  LS_SOUP_WIDE,    55, 200,  20 },  // blobs on black that merge and shrink (a full-board soup ends half white)
  { "morley",    "B368/S245",     LS_SOUP,         45, 160,  25 },  // dense churning soup that thins out (~120 gens)
  { "walled",    "B45678/S2345",  LS_SOUP_CENTER,  50, 180,  20 },  // a walled "city" with life moving inside
  { "maze",      "B3/S12345",     LS_R_PENTOMINO,   0, 120,  12 },  // grows into a maze, then freezes (~55 gens)
  { "seeds",     "B2/S",          LS_SPARKS,        0, 250,   5 },  // 3 dominoes explode symmetrically; noise after ~20 gens
};
const uint8_t kLifePatternCount = sizeof(kLifePatterns) / sizeof(kLifePatterns[0]);
static_assert(sizeof(kLifePatterns) / sizeof(kLifePatterns[0]) <= LIFE_MAX_PATTERNS, "too many patterns");

// ── Rules ───────────────────────────────────────────────────────────────────
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

bool lifeParseRule(const char *s, LifeRule *out) {
  if (!s || !out) return false;
  uint16_t b = 0, sv = 0;
  bool haveB = false, haveS = false;
  uint16_t *cur = nullptr;
  for (const char *p = s; *p; p++) {
    char c = lower(*p);
    if (c == 'b') { if (haveB) return false; haveB = true; cur = &b; }
    else if (c == 's') { if (haveS) return false; haveS = true; cur = &sv; }
    else if (c == '/') { if (!cur) return false; }
    else if (c >= '0' && c <= '8') { if (!cur) return false; *cur |= (uint16_t)(1u << (c - '0')); }
    else return false;
  }
  if (!haveB || !haveS) return false;
  out->birth = b;
  out->survive = sv;
  return true;
}

// ── Grid ────────────────────────────────────────────────────────────────────
uint32_t lifeRand(uint32_t *state) {
  uint32_t x = *state ? *state : 0x9E3779B9u;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  *state = x;
  return x;
}

uint16_t lifeStep(const uint8_t *cur, uint8_t *next, LifeRule r) {
  uint16_t alive = 0;
  for (int y = 0; y < LIFE_H; y++) {
    const uint8_t *up = cur + ((y + LIFE_H - 1) % LIFE_H) * LIFE_W;
    const uint8_t *md = cur + y * LIFE_W;
    const uint8_t *dn = cur + ((y + 1) % LIFE_H) * LIFE_W;
    uint8_t *out = next + y * LIFE_W;
    for (int x = 0; x < LIFE_W; x++) {
      int l = (x + LIFE_W - 1) % LIFE_W, rr = (x + 1) % LIFE_W;
      unsigned n = up[l] + up[x] + up[rr] + md[l] + md[rr] + dn[l] + dn[x] + dn[rr];
      uint16_t mask = md[x] ? r.survive : r.birth;
      uint8_t v = (uint8_t)((mask >> n) & 1u);
      out[x] = v;
      alive += v;
    }
  }
  return alive;
}

uint32_t lifeHash(const uint8_t *g) {
  uint32_t h = 2166136261u;
  for (int i = 0; i < LIFE_CELLS; i++) { h ^= g[i]; h *= 16777619u; }
  return h;
}

void lifeStamp(uint8_t *g, const char *const *rows, int nRows, int x0, int y0) {
  for (int j = 0; j < nRows; j++) {
    for (int i = 0; rows[j][i]; i++) {
      if (rows[j][i] != 'O') continue;
      int x = ((x0 + i) % LIFE_W + LIFE_W) % LIFE_W;
      int y = ((y0 + j) % LIFE_H + LIFE_H) % LIFE_H;
      g[y * LIFE_W + x] = 1;
    }
  }
}

static const char *const kRPent[]  = { ".OO", "OO.", ".O." };
static const char *const kAcorn[]  = { ".O.....", "...O...", "OO..OOO" };
static const char *const kRepl[]   = { "..OOO", ".O..O", "O...O", "O..O.", "OOO.." };

static void soup(uint8_t *g, int x0, int y0, int w, int h, uint8_t density, uint32_t *rng) {
  for (int y = y0; y < y0 + h; y++)
    for (int x = x0; x < x0 + w; x++)
      if (lifeRand(rng) % 100 < density) g[y * LIFE_W + x] = 1;
}

void lifeSeedGrid(uint8_t *g, uint8_t seed, uint8_t density, uint32_t *rng) {
  memset(g, 0, LIFE_CELLS);
  const int cx = LIFE_W / 2, cy = LIFE_H / 2;
  switch (seed) {
    case LS_SOUP:
      soup(g, 0, 0, LIFE_W, LIFE_H, density, rng);
      break;
    case LS_SOUP_CENTER:
      soup(g, cx - 8, cy - 4, 16, 8, density, rng);
      break;
    case LS_SOUP_WIDE:
      soup(g, cx - 12, cy - 6, 24, 12, density, rng);
      break;
    case LS_R_PENTOMINO:
      lifeStamp(g, kRPent, 3, cx - 1, cy - 1);
      break;
    case LS_ACORN:
      lifeStamp(g, kAcorn, 3, cx - 3, cy - 1);
      break;
    case LS_REPLICATOR:
      lifeStamp(g, kRepl, 5, cx - 2, cy - 2);
      break;
    case LS_SPARKS:
      for (int k = 0; k < 3; k++) {
        int x = (int)(lifeRand(rng) % LIFE_W), y = (int)(lifeRand(rng) % LIFE_H);
        g[y * LIFE_W + x] = 1;
        g[((y + 1) % LIFE_H) * LIFE_W + x] = 1;
      }
      break;
    default:
      soup(g, 0, 0, LIFE_W, LIFE_H, 30, rng);
      break;
  }
}

// ── Stagnation ──────────────────────────────────────────────────────────────
void lifeHistoryReset(LifeHistory *hi) { hi->len = 0; }

uint8_t lifeHistoryPush(LifeHistory *hi, uint32_t hash) {
  uint8_t period = 0;
  for (int k = 1; k <= hi->len; k++) {
    if (hi->h[hi->len - k] == hash) { period = (uint8_t)k; break; }
  }
  if (hi->len < LIFE_HIST) {
    hi->h[hi->len++] = hash;
  } else {
    memmove(hi->h, hi->h + 1, (LIFE_HIST - 1) * sizeof(uint32_t));
    hi->h[LIFE_HIST - 1] = hash;
  }
  return period;
}

// ── Pattern order ───────────────────────────────────────────────────────────
static void shuffle(LifeCycle *c, int avoidFirst) {
  for (uint8_t i = 0; i < c->n; i++) c->order[i] = i;
  for (int i = c->n - 1; i > 0; i--) {
    int j = (int)(lifeRand(&c->rng) % (uint32_t)(i + 1));
    uint8_t t = c->order[i]; c->order[i] = c->order[j]; c->order[j] = t;
  }
  if (c->n > 1 && avoidFirst >= 0 && c->order[0] == (uint8_t)avoidFirst) {
    int j = 1 + (int)(lifeRand(&c->rng) % (uint32_t)(c->n - 1));
    uint8_t t = c->order[0]; c->order[0] = c->order[j]; c->order[j] = t;
  }
  c->pos = 0;
}

void lifeCycleInit(LifeCycle *c, uint8_t n, uint32_t rngSeed, int avoidFirst) {
  if (n > LIFE_MAX_PATTERNS) n = LIFE_MAX_PATTERNS;
  c->n = n;
  c->rng = rngSeed ? rngSeed : 0x2545F491u;
  shuffle(c, avoidFirst);
}

uint8_t lifeCycleNext(LifeCycle *c) {
  if (c->n == 0) return 0;
  if (c->pos >= c->n) shuffle(c, c->order[c->n - 1]);
  return c->order[c->pos++];
}

// ── Engine ──────────────────────────────────────────────────────────────────
static void loadPattern(LifeSim *s, uint32_t now) {
  s->pattern = lifeCycleNext(&s->cycle);
  const LifePattern &p = s->table[s->pattern];
  if (!lifeParseRule(p.rule, &s->rule)) { s->rule.birth = 1u << 3; s->rule.survive = (1u << 2) | (1u << 3); }
  lifeSeedGrid(s->grid, p.seed, p.density, &s->rng);
  lifeHistoryReset(&s->hist);
  lifeHistoryPush(&s->hist, lifeHash(s->grid));
  s->phase = LP_RUN;
  s->gen = 0;
  s->period = 0;
  s->patternStartMs = now;
  s->lastStepMs = now;
  s->phaseStartMs = now;
  s->patternsShown++;
}

void lifeSimStart(LifeSim *s, const LifePattern *table, uint8_t n, uint32_t rngSeed, int avoidFirst) {
  memset(s, 0, sizeof(*s));
  s->table = table;
  s->tableN = n;
  s->rng = rngSeed ? rngSeed : 0x6C8E9CF5u;
  lifeCycleInit(&s->cycle, n, lifeRand(&s->rng), avoidFirst);
}

static void beginWipe(LifeSim *s, uint8_t why, uint32_t now) {
  s->lastEnd = why;
  s->phase = LP_WIPE;
  s->wipeCol = 0;
  s->phaseStartMs = now;
}

bool lifeSimTick(LifeSim *s, uint32_t now) {
  if (s->tableN == 0) return false;
  if (!s->started) {
    s->started = true;
    loadPattern(s, now);
    return true;
  }
  const LifePattern &p = s->table[s->pattern];

  if (s->phase == LP_WIPE) {
    if (now - s->lastStepMs < LIFE_WIPE_STEP_MS) return false;
    s->lastStepMs = now;
    if (s->wipeCol >= LIFE_W) { loadPattern(s, now); return true; }
    for (int y = 0; y < LIFE_H; y++)
      memset(s->grid + y * LIFE_W + s->wipeCol, 0, LIFE_WIPE_COLS);
    s->wipeCol += LIFE_WIPE_COLS;
    return true;
  }

  if (now - s->lastStepMs < p.stepMs) return false;
  s->lastStepMs = now;

  if (s->phase == LP_HOLD) {
    if (now - s->phaseStartMs >= LIFE_HOLD_MS) { beginWipe(s, LE_STAGNANT, now); return false; }
  } else if (now - s->patternStartMs >= (uint32_t)p.runSec * 1000u) {
    beginWipe(s, LE_TIMEOUT, now);
    return false;
  }

  uint16_t alive = lifeStep(s->grid, s->next, s->rule);
  memcpy(s->grid, s->next, LIFE_CELLS);
  s->gen++;
  if (s->phase == LP_RUN) {
    if (alive == 0) {
      beginWipe(s, LE_DIED, now);
    } else {
      uint8_t k = lifeHistoryPush(&s->hist, lifeHash(s->grid));
      if (k) { s->period = k; s->phase = LP_HOLD; s->phaseStartMs = now; }
    }
  }
  return true;
}
