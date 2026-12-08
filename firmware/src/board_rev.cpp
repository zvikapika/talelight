// board_rev.cpp -- see board_rev.h (pure, native-tested).
#include "board_rev.h"
#include <string.h>

bool boardRevParse(const char *s, BoardRev *out) {
  if (!s) return false;
  BoardRev r;
  if (!strcmp(s, "le43")) r = BREV_LE43;
  else if (!strcmp(s, "v44")) r = BREV_V44;
  else if (!strcmp(s, "v45")) r = BREV_V45;
  else return false;
  if (out) *out = r;
  return true;
}

const char *boardRevName(uint8_t rev) {
  switch (rev) { case BREV_LE43: return "le43"; case BREV_V44: return "v44"; case BREV_V45: return "v45"; }
  return "?";
}

const char *boardRevLabel(uint8_t rev) {
  switch (rev) { case BREV_LE43: return "up to v4.3"; case BREV_V44: return "v4.4"; case BREV_V45: return "v4.5"; }
  return "?";
}

bool boardRevFromNvs(uint8_t v, BoardRev *out) {
  if (v > BREV_V45) return false;
  if (out) *out = (BoardRev)v;
  return true;
}

BoardRev boardRevFromLegacy(bool amp13, bool chargeSense) {
  if (chargeSense) return BREV_V45;
  return amp13 ? BREV_V44 : BREV_LE43;
}
