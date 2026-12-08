#pragma once
// FW 3.7.63: the per-device admin setting "Board revision" (config.boardRev),
// the ONE setting the per-board defaults come from (Zvika 2026-12-08). Pure
// (no Arduino): native-tested (pio test -e native -f test_board_rev).
//
//   boardRev  "le43" (DEFAULT) up to v4.3 (soundapp v3, v4.1, v4.2, v4.3):
//                    amp 20 dB, no digital boost, charge sense OFF
//             "v44"  AudioApp 4.4: amp 13 dB (+7.3 dB digital, amp_gain.h),
//                    charge sense OFF
//             "v45"  AudioApp 4.5: amp 13 dB (+7.3 dB digital), charge sense
//                    ON (GPIO15 = USB sense) -- and therefore touch input
//                    DIGITAL (GPIO34): GPIO15 can't be the capacitive pad there.
//
// The firmware derives ampGainDb (3.7.55) and chargeSense (3.7.62) from it.
// The server keeps sending the derived ampGainDb / chargeSense keys too, for
// 3.7.55 - 3.7.62 (they don't know boardRev). A deviceState without boardRev
// (a server before 3.7.63) keeps the old per-key behaviour.
// NVS "tl"/"brev" (0 = le43, 1 = v44, 2 = v45; missing = derived from the
// stored amp13 / chgs at boot, boardRevFromLegacy()).
#include <stdint.h>

enum BoardRev : uint8_t { BREV_LE43 = 0, BREV_V44 = 1, BREV_V45 = 2 };
static const BoardRev kBoardRevDefault = BREV_LE43;

// "le43" / "v44" / "v45" -> true + *out; anything else (null too) -> false.
bool boardRevParse(const char *s, BoardRev *out);
const char *boardRevName(uint8_t rev);    // "le43" / "v44" / "v45" ("?" for junk)
const char *boardRevLabel(uint8_t rev);   // "up to v4.3" / "v4.4" / "v4.5"
// NVS byte -> rev (false for anything but 0..2).
bool boardRevFromNvs(uint8_t v, BoardRev *out);

inline bool boardRevAmp13(BoardRev r) { return r == BREV_V44 || r == BREV_V45; }
inline bool boardRevChargeSense(BoardRev r) { return r == BREV_V45; }
// v4.5: GPIO15 is the USB sense, so the touch input must be the GPIO34 module.
inline bool boardRevForcesDigitalTouch(BoardRev r) { return r == BREV_V45; }

// The 3.7.55 / 3.7.62 settings -> the revision they describe (a light updated
// from 3.7.62 with no boardRev stored yet): charge sense -> v45, else 13 dB ->
// v44, else le43.
BoardRev boardRevFromLegacy(bool amp13, bool chargeSense);
