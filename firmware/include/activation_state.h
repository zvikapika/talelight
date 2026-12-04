#pragma once
// FW 3.7.45 (t_6d2ac9fa): the activation state survives every reset, and the
// screen decisions around it. Pure logic (no Arduino), native-tested in
// test/test_activation_state.
//
// The bug (Zvika 2026-12-02, an admin-deleted -> wiped -> unactivated unit):
// a knob wake showed ONLY the light-page QR and a click did not go to the
// code view. Up to 3.7.44 "this key is not activated" (DA_ACTIVATE) and the
// code lived in RTC memory only. RTC memory survives deep sleep, but every
// RESET reloads it (OTA reboot, brownout, power loss, ESP.restart()). The
// post-OTA boot skips its sync (the update's own sync ran seconds before), so
// after the unit's 06:07 interactive sync found 3.7.43 and rebooted into it,
// nothing told the light again that it was unactivated: deviceAuthState()
// stayed DA_UNKNOWN, showHome() fell through to the empty-light QR
// (SETUP_QR), and a click on SETUP_QR without "needs activation" just redrew
// the same QR. The unit then made no further request (server logs).
//
// 3.7.45:
//  - NVS "tlact" keeps the last verdict that matters (needs activation /
//    activated) plus the last code with its arrival + expiry time. Written
//    only when it changes (a code is re-sent on every request until it
//    expires). Activated (X-TL-Auth ok) clears it; the 3.7.42 wipe sets it.
//  - A boot after any reset restores the state from NVS. No device key in
//    NVS at all (factory-fresh, or just wiped) = never activated.
//  - The first boot after an OTA syncs when the stored state is unknown
//    (the first boot of 3.7.45 on every light, once), so an unactivated light
//    learns it at once instead of at its next sync.
#include <stddef.h>
#include <stdint.h>

// (moved here from device_auth.h in 3.7.45 so the pure logic can use it)
enum DevAuthState : uint8_t {
  DA_UNKNOWN = 0,   // no API answer seen yet and nothing stored
  DA_OK,            // signed by the key the owner activated
  DA_ACTIVATE,      // key not activated: show the code
  DA_UNSIGNED,      // server saw no signature (no key yet)
  DA_INVALID,       // signature rejected (clock, corrupt key...)
  DA_DELETED,       // 3.7.42: the admin deleted this device (key tombstoned); deleted_reset.h
};

// The NVS record ("tlact"). state: what the server last said that matters.
enum ActStored : int8_t { ACTS_UNKNOWN = -1, ACTS_ACTIVATED = 0, ACTS_NEEDS = 1 };
static const size_t ACT_CODE_BUF = 8;   // "XXXX-XX" + NUL
struct ActPersist {
  int8_t   state = ACTS_UNKNOWN;
  char     code[ACT_CODE_BUF] = {0};    // "" = none
  uint32_t codeAt = 0;                  // time() when this code first arrived
  uint32_t codeExp = 0;                 // time() when the server lets it expire
};

// Which state the light runs with at boot. rtc = the RTC copy (kept across
// deep sleep, DA_UNKNOWN after any reset); it wins when set (it is at least
// as new as NVS). Otherwise NVS; no device key at all = never activated.
DevAuthState actRestoreState(DevAuthState rtc, const ActPersist &p, bool keyStored);
// Whether the stored code should replace the (empty) RTC code at boot.
bool actRestoreCode(DevAuthState restored, const char *rtcCode, const ActPersist &p);

// After an X-TL-Auth answer (newState) with an optional code (nullptr / ""
// = none in this answer): updates p and returns true if NVS must be written.
// ok -> activated, code dropped; activate -> needs (+ the code when sent:
// codeAt kept while it is the same code, the expiry follows the server
// once it moves by more than ACT_EXP_TOLERANCE_S -- each answer's expiry is
// device clock + whole seconds left, so it jitters by a second or two);
// unsigned / invalid / deleted / unknown -> nothing stored changes.
static const uint32_t ACT_EXP_TOLERANCE_S = 10;
bool actPersistAfterVerdict(ActPersist &p, DevAuthState newState, const char *code, uint32_t now,
                            uint32_t codeExp);
// What the 3.7.42 wipe leaves: needs activation, no code.
ActPersist actPersistAfterWipe();
// The first boot after an OTA skips its sync unless the light doesn't know
// whether it is activated (no key yet, or nothing stored).
bool actPostOtaBootSyncs(bool keyStored, const ActPersist &p);

// ── screens ──────────────────────────────────────────────────────────────
enum ActScreen : uint8_t {
  ASCR_LIST = 0,      // the tale list (SETUP_NONE)
  ASCR_DEVICE_QR,     // an empty, activated light: its page QR (SETUP_QR)
  ASCR_ACT_TEXT,      // activation text view (SETUP_ACTIVATE)
  ASCR_ACT_QR,        // activation QR view (SETUP_ACTIVATE_QR)
  ASCR_GUIDE,         // 3.7.48: the no-tales guidance screen (SETUP_GUIDE, guide_screen.h)
};
// What a wake / interactive sync shows (showHome()). preferQr: right after
// Wi-Fi setup. 3.7.50: an unactivated light always gets the activation QR.
ActScreen actHomeScreen(bool needsActivation, int viewCount, bool preferQr);

enum ActClick : uint8_t { ACLK_SHOW_LIST = 0, ACLK_SHOW_DEVICE_QR, ACLK_SHOW_ACT_TEXT, ACLK_SHOW_ACT_QR, ACLK_START_TALE,
                          ACLK_SHOW_GUIDE };
// A knob click (release) while browsing with the screen on.
// 3.7.50: on the activation QR it shows the code view (ACLK_SHOW_ACT_TEXT,
// for ACT_CODE_VIEW_MS). 3.7.51: on the code view it goes straight back to the
// QR (ACLK_SHOW_ACT_QR; 3.7.50 restarted the 3 s instead).
// 3.7.48: on the QR of an activated light with no tales (and on the guide
// itself) a click shows the guidance screen for GUIDE_SCREEN_MS.
ActClick actClickWhileBrowsing(ActScreen cur, bool needsActivation, int viewCount);

// 3.7.48 (Zvika 2026-12-02): a synced light with NO tales shows its QR; a
// short press -- knob click or touch tap -- shows "Scan QR to / record new
// Tale / - / Hold touch / for 5 seconds to / download tales" for
// GUIDE_SCREEN_MS, then the QR again (showHome(): the list if tales came
// meanwhile). The hold-to-sync works on both screens unchanged.
static const uint32_t GUIDE_SCREEN_MS = 2500;
// A touch tap (press edge) on the screen `cur` shows the guide.
bool actTapShowsGuide(ActScreen cur, bool needsActivation, int viewCount);
// 3.7.50: a touch tap on the activation screen (QR or code view) changes
// nothing there -- only the knob press shows the code (activation_screen.h).
// The tap still cycles the lamp; the 5 s hold-to-sync is unaffected.
bool actTapIgnoredOn(ActScreen cur);
// The guide shown at shownAt has had its time.
inline bool guideExpired(uint32_t shownAt, uint32_t now) { return (uint32_t)(now - shownAt) >= GUIDE_SCREEN_MS; }

// The press that woke the light (or a press made during a silent sync) must
// not count as a click: if it is still down when the input comes up, its
// release is swallowed. Any release that happened before that moment was
// already drained (drainStartupInputs()).
struct KnobWakeGate {
  bool swallow = false;
  // At input bring-up, after draining the start-up events: held now?
  void onInputUp(bool heldNow) { if (heldNow) swallow = true; }
  void arm() { swallow = true; }
  // One loop pass: returns true if this pass's release is a real click.
  bool click(bool released, bool heldNow) {
    if (swallow) {
      if (released || !heldNow) swallow = false;
      return false;
    }
    return released;
  }
};
