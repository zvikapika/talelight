#pragma once
// FW 3.7.55: per-device AMPLIFIER GAIN setting (admin console), for the
// AudioApp 4.4 board (soundapp PCB v4.4, exmachina-pcb 874ea2e), whose
// PAM8403 gain was lowered from 20 dB to 13 dB (R17/R18 10K -> 47K). The
// firmware cannot detect the board, so the admin tells it. Pure (no Arduino):
// the gain math and the clipping guard are unit-tested on the host
// (pio test -e native -f test_amp_gain).
//
// Field:  ampGainDb  20 (DEFAULT: boards up to v4.3) | 13 (AudioApp 4.4+)
//         (server config, deviceState config, /config/device.json)
// NVS:    "tl"/"amp13"  0 | 1 (1 = 13 dB) -- read in setup(); the SD card file
//         is the source once read (same precedence as the screen rotation,
//         minus the on-device change: this one is set in the admin console only)
//
// Math (soundapp-v4.4-timing-and-calcs.txt, section 5):
//   PAM8403 gain = 2 x RF / (RI_int + R_ext), RF 142K, RI_int 18K
//   v4.3: 2 x 142 / (18 + 10) = 10.14x = 20.1 dB
//   v4.4: 2 x 142 / (18 + 47) =  4.37x = 12.8 dB
//   ratio = 65 / 28 = 2.321 = +7.32 dB  -> kAmpGain13Comp
// On a 13 dB board the digital gain ceiling (AudioTaskConfig::maxGainTask,
// the PCM scale at 100 % UI volume) is multiplied by 2.321, so every volume
// step drives the speaker exactly as hard as on a 20 dB board.
//
// Clipping guard: the PCM scale is a pure attenuation in common_audio_util
// (Q12 factor, 4096 = unity = digital full scale). The ceiling is clamped to
// kDigitalFullScale (1.0): a boosted ceiling can never amplify a decoded
// sample past full scale. With AUDIO_MAX_GAIN 0.1066:
//   20 dB: 0.1066 -> -19.44 dBFS peak at 100 % (19.4 dB headroom)
//   13 dB: 0.2474 -> -12.13 dBFS peak at 100 % (12.1 dB headroom left)
// so the +7.3 dB comes entirely out of existing digital headroom (a
// static_assert in constants.h keeps it that way if AUDIO_MAX_GAIN changes).
#include <stdint.h>

static const uint8_t kAmpGainDb20 = 20;   // boards up to v4.3 (default)
static const uint8_t kAmpGainDb13 = 13;   // AudioApp 4.4+
static const float   kAmpGain13Comp = 65.0f / 28.0f;   // 2.3214 = +7.32 dB
static const float   kDigitalFullScale = 1.0f;          // Q12 4096 = unity

// 20 -> false, 13 -> true; anything else -> false (20 dB) and *ok = false.
bool ampGainFromDb(long db, bool *ok);
inline uint8_t ampGainDb(bool amp13) { return amp13 ? kAmpGainDb13 : kAmpGainDb20; }

// The digital gain ceiling for the board's amp gain: base x 2.321 on a 13 dB
// board, clamped to digital full scale (never > 1.0, never < 0).
float ampGainCeiling(float base, bool amp13);

// The Q12 PCM scale common_audio_util (v2.2.4+) uses for `pct` under
// `ceiling` -- the same formula as audioTaskSetVolumePct(), for the tests.
uint16_t ampGainVolQ12(uint8_t pct, float ceiling);

// Peak level of a full-scale decoded sample at 100 % volume, in dBFS
// (<= 0 = no digital clipping). For logs / the tests.
float ampGainPeakDbfs(float ceiling);

// NVS byte -> amp13 (only exactly 1 means 13 dB; garbage = default 20 dB).
inline bool ampGainFromNvs(uint8_t v) { return v == 1; }
