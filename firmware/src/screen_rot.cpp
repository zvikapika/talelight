// screen_rot.cpp -- see screen_rot.h.
#include "screen_rot.h"

bool screenRotFromDeg(long deg, bool *ok) {
  if (ok) *ok = (deg == 0 || deg == 180);
  return deg == 180;
}

ScreenRot screenRotBoot(uint8_t nvsRot, uint8_t nvsRep) {
  ScreenRot s;
  s.r180 = nvsRot == 1;
  s.reportPending = nvsRep == 1;
  return s;
}

bool screenRotFromCard(ScreenRot &s, bool has, bool r180) {
  if (!has || s.r180 == r180) return false;
  s.r180 = r180;
  return true;
}

void screenRotToggleLocal(ScreenRot &s) {
  s.r180 = !s.r180;
  s.reportPending = true;
}

const char *screenRotReportParam(const ScreenRot &s) {
  if (!s.reportPending) return "";
  return s.r180 ? "&screenRotation=180" : "&screenRotation=0";
}

bool screenRotFromSync(ScreenRot &s, bool reported, bool has, bool r180) {
  if (reported) s.reportPending = false;
  else if (s.reportPending) return false;   // made after the request left: keep, report next time
  if (!has || s.r180 == r180) return false;
  s.r180 = r180;
  return true;
}
