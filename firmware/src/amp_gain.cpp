// amp_gain.cpp -- see amp_gain.h.
#include "amp_gain.h"
#include <math.h>

bool ampGainFromDb(long db, bool *ok) {
  if (ok) *ok = (db == kAmpGainDb20 || db == kAmpGainDb13);
  return db == kAmpGainDb13;
}

float ampGainCeiling(float base, bool amp13) {
  float g = amp13 ? base * kAmpGain13Comp : base;
  if (!(g > 0.0f)) return 0.0f;                     // also NaN
  if (g > kDigitalFullScale) g = kDigitalFullScale;  // clipping guard
  return g;
}

uint16_t ampGainVolQ12(uint8_t pct, float ceiling) {
  if (pct > 100) pct = 100;
  float f = (float)pct * 4096.0f * ceiling / 100.0f + 0.5f;
  if (f > 4096.0f) f = 4096.0f;
  if (f < 0.0f) f = 0.0f;
  return (uint16_t)f;
}

float ampGainPeakDbfs(float ceiling) {
  if (!(ceiling > 0.0f)) return -200.0f;
  return 20.0f * log10f(ceiling);
}
