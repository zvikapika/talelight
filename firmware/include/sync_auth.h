#pragma once
// FW 3.7.49 (t_fb2187b2): what an interactive sync does when deviceState
// answers 401. Pure logic (no Arduino), native-tested in test/test_sync_auth.
//
// Bug (Zvika 2026-12-02): a light deleted in the admin console and erased
// came back, was provisioned, and its FIRST sync showed "Not authorised /
// code 401" instead of the activation code. The first deviceState was
// signed with an unset clock (X-TL-Ts = seconds since boot); the server
// answered 401 X-TL-Auth: invalid with no code (functions <= 3.7.48), and
// the sync drew the raw status. The rules now -- the user never sees a raw
// 401:
//  - 401 + X-TL-Auth activate + a showable code -> the activation text view
//    (Use Code: XXXX-XX) at once; the session polls after the sync.
//  - 401 without a showable code (invalid / unsigned / activate without a
//    code) -> "Not activated / yet - connecting..." and ONE more deviceState
//    request (signed with the clock the first answer set). Then:
//      200 -> the sync just carries on;
//      401 + code -> the activation text view;
//      still no code -> the activation session's "Not activated / no code
//      yet / click to retry" screen (a click joins + asks activationState).
// Never for a background sync (no screen): it only records the state.
#include <stdint.h>

#define SYNC_AUTH_RETRY_WAIT_MS 1200UL   // "Not activated yet - connecting..." before the retry

enum SyncAuthStep : uint8_t {
  SAS_NONE = 0,     // not a 401: the existing handling (200 / "Server error")
  SAS_ACTIVATION,   // the activation view with the code
  SAS_RETRY,        // "Not activated yet - connecting..." + one more request
  SAS_NO_CODE,      // the session's "click to retry" screen
};

// dsCode: deviceState's HTTP code (after the transport retries).
// needsActivation: deviceAuthNeedsActivation() (X-TL-Auth activate seen).
// codeShowable: deviceAuthCode()[0] != 0.
// retried: the SAS_RETRY request already ran.
SyncAuthStep syncAuthStep(int dsCode, bool needsActivation, bool codeShowable, bool retried);
