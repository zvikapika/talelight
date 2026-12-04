#pragma once
// FW 3.7.40: per-device 180-degree screen rotation (some OLED modules come
// mounted upside down from the factory). Pure rules (no Arduino), so the
// boot / card / sync / local-menu precedence is unit-tested on the host
// (pio test -e native -f test_screen_rot).
//
// Field:   screenRotation  0 | 180  (server config, deviceState config,
//                                    /config/device.json); default 0
// NVS:     "tl"/"srot"    0 | 1   (1 = 180) -- read in setup() BEFORE the OLED
//                                    comes up (the card is not mounted yet then)
//          "tl"/"srotRep" 0 | 1   a change made on the light (track menu
//                                    "Rotate screen") not yet reported
// Panel:   common_oled_util v1.3.0 OledConfig::rotate180 / oledSetRotate180()
//          (Adafruit_GFX setRotation(2); every screen is drawn through it).
//
// Precedence (one rule: the LAST change wins, wherever it was made):
//  - boot: NVS value; the SD card file, once read, is the source (same as the
//    touch input) -- a different card value is applied and NVS rewritten.
//  - admin change: arrives in the deviceState config of the next sync and is
//    applied at once (no reboot).
//  - local change on the light: applied at once, stored (NVS + card) and
//    marked pending; the next deviceState request carries
//    "&screenRotation=<deg>" (signed with the rest of the query), the server
//    stores it as the device's setting and answers with it. While the change
//    is pending (not yet sent), a sync's config value does not undo it.
#include <stdint.h>

struct ScreenRot {
  bool r180 = false;           // what the panel shows
  bool reportPending = false;  // local change not yet sent to the server
};

inline int  screenRotDeg(bool r180) { return r180 ? 180 : 0; }
// 0 -> false, 180 -> true; anything else -> false and *ok = false.
bool screenRotFromDeg(long deg, bool *ok);

// setup(): the NVS bytes (srot, srotRep) -> the state the panel starts in.
ScreenRot screenRotBoot(uint8_t nvsRot, uint8_t nvsRep);

// The card's /config/device.json was read: has = it carries a valid
// screenRotation. Returns true when the shown rotation changed.
bool screenRotFromCard(ScreenRot &s, bool has, bool r180);

// "Rotate screen" in the light's menu: flip + mark the report pending.
void screenRotToggleLocal(ScreenRot &s);

// The deviceState query suffix while a report is pending, else "".
const char *screenRotReportParam(const ScreenRot &s);

// A complete deviceState config arrived (200). reported = the request carried
// screenRotReportParam() (snapshot taken when the URL was built); has/r180 =
// the config's screenRotation. Returns true when the shown rotation changed.
//  - reported: the server stored it and echoes it (an old / unverified server
//    ignores it: its value applies). The pending flag is cleared.
//  - not reported but pending (the change was made after the request left):
//    the local value stays, the report goes with the next sync.
//  - otherwise the server value applies (missing key = keep).
bool screenRotFromSync(ScreenRot &s, bool reported, bool has, bool r180);
