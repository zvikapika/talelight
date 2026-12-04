// FW 3.7.49: the interactive sync's 401 handling -- see sync_auth.h.
#include "sync_auth.h"

SyncAuthStep syncAuthStep(int dsCode, bool needsActivation, bool codeShowable, bool retried) {
  if (dsCode != 401) return SAS_NONE;
  if (needsActivation && codeShowable) return SAS_ACTIVATION;
  return retried ? SAS_NO_CODE : SAS_RETRY;
}
