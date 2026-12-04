// FW 3.7.45: activation state persistence + screen decisions -- see activation_state.h.
#include "activation_state.h"

#include <string.h>

DevAuthState actRestoreState(DevAuthState rtc, const ActPersist &p, bool keyStored) {
  if (rtc != DA_UNKNOWN) return rtc;           // deep-sleep wake: the RTC copy is current
  if (!keyStored) return DA_ACTIVATE;          // no key = no key anybody could have activated
  if (p.state == ACTS_NEEDS) return DA_ACTIVATE;
  if (p.state == ACTS_ACTIVATED) return DA_OK;
  return DA_UNKNOWN;
}

bool actRestoreCode(DevAuthState restored, const char *rtcCode, const ActPersist &p) {
  return restored == DA_ACTIVATE && (!rtcCode || !rtcCode[0]) && p.state == ACTS_NEEDS && p.code[0];
}

bool actPersistAfterVerdict(ActPersist &p, DevAuthState newState, const char *code, uint32_t now,
                            uint32_t codeExp) {
  if (newState == DA_OK) {
    const bool changed = p.state != ACTS_ACTIVATED || p.code[0];
    p.state = ACTS_ACTIVATED;
    p.code[0] = 0;
    p.codeAt = p.codeExp = 0;
    return changed;
  }
  if (newState != DA_ACTIVATE) return false;
  bool changed = p.state != ACTS_NEEDS;
  p.state = ACTS_NEEDS;
  if (code && code[0] && strlen(code) < ACT_CODE_BUF) {
    if (strcmp(code, p.code) != 0) {
      memcpy(p.code, code, strlen(code) + 1);
      p.codeAt = now;
      p.codeExp = codeExp;
      changed = true;
    } else if ((p.codeExp > codeExp ? p.codeExp - codeExp : codeExp - p.codeExp) > ACT_EXP_TOLERANCE_S) {
      p.codeExp = codeExp;   // the server extended it (3.7.39 CODE_MIN_LEFT_MS)
      changed = true;
    }
  }
  return changed;
}

ActPersist actPersistAfterWipe() {
  ActPersist p;
  p.state = ACTS_NEEDS;
  return p;
}

bool actPostOtaBootSyncs(bool keyStored, const ActPersist &p) {
  return !keyStored || p.state == ACTS_UNKNOWN;
}

ActScreen actHomeScreen(bool needsActivation, int viewCount, bool preferQr) {
  if (needsActivation) return ASCR_ACT_QR;           // 3.7.50: always the QR first (was text unless preferQr)
  if (preferQr || viewCount == 0) return ASCR_DEVICE_QR;
  return ASCR_LIST;
}

ActClick actClickWhileBrowsing(ActScreen cur, bool needsActivation, int viewCount) {
  switch (cur) {
    case ASCR_ACT_TEXT: return ACLK_SHOW_ACT_QR;      // 3.7.51: a press on the code view -> straight back to the QR
    case ASCR_ACT_QR:   return ACLK_SHOW_ACT_TEXT;    // the code view for ACT_CODE_VIEW_MS (3.7.50)
    case ASCR_DEVICE_QR:
    case ASCR_GUIDE:
      if (needsActivation) return ACLK_SHOW_ACT_TEXT;
      if (viewCount > 0) return ACLK_SHOW_LIST;
      return ACLK_SHOW_GUIDE;                         // 3.7.48: no tales -> the guide (again)
    case ASCR_LIST:
    default:
      return viewCount == 0 ? ACLK_SHOW_DEVICE_QR : ACLK_START_TALE;   // (as before 3.7.45)
  }
}

bool actTapShowsGuide(ActScreen cur, bool needsActivation, int viewCount) {
  return (cur == ASCR_DEVICE_QR || cur == ASCR_GUIDE) && !needsActivation && viewCount == 0;
}

bool actTapIgnoredOn(ActScreen cur) {
  return cur == ASCR_ACT_TEXT || cur == ASCR_ACT_QR;
}
