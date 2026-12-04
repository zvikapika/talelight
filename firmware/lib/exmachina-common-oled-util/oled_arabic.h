#pragma once

// v1.8.0 oled_arabic -- Arabic shaping for the OLED (pure, no Arduino: unit
// tested on the native env, test/test_oled_arabic).
//
// Arabic letters change shape with their neighbours: each letter has an
// isolated, final (joined on its right), initial (joined on its left) and
// medial form, and lam + alef becomes one ligature. The renderer draws one
// glyph per codepoint, so a logical string is SHAPED first: every letter is
// replaced by the Unicode Arabic Presentation Form (U+FB50-FDFF,
// U+FE70-FEFF) for its context; the Arabic faces (fonts/OledArabic*Ext.h)
// are keyed by those codepoints. Shaping runs on the LOGICAL order, before
// the bidi (oled_bidi.h) turns the line into visual order; presentation
// forms are bidi class AL, so a shaped line is still right to left.
//
// Covered (oled_arabic_table.h, generated from Unicode ArabicShaping.txt by
// tools/gen_arabic_font.py): U+0621-063A, U+0641-064A and the Persian
// letters peh, tcheh, jeh, keheh, gaf, Farsi yeh (U+067E 0686 0698 06A9 06AF
// 06CC); lam-alef ligatures with alef, alef madda, alef hamza above / below.
// Joining follows ArabicShaping: R letters (alef, dal, ra, waw, ...) join
// only on their right, D letters on both sides, hamza U+0621 never.
//  - harakat and the other Arabic combining marks (U+0610-061A, 064B-065F,
//    0670, 06D6-06ED) are transparent: skipped when finding a letter's
//    neighbours and dropped (not drawn: no mark positioning at this size;
//    oledUtf8Clean() already drops the ones it can't compose)
//  - tatweel U+0640 is ignored (dropped; the letters around it join as if
//    it was not there)
//  - ZWJ U+200D joins, ZWNJ U+200C breaks a join (Persian); both dropped
//  - presentation forms already in the input are kept as they are
// Letters outside the table (Urdu, Pashto, Kurdish, ... extensions) are kept
// as is and draw as the missing-glyph box.

#include <stdint.h>
#include <stddef.h>

// True if `s` (UTF-8) has a codepoint the shaper changes or drops (an Arabic
// letter, mark or tatweel, ZWJ / ZWNJ). Without one oledArabicShape() would
// return the string unchanged, so callers skip it.
bool oledArabicNeedsShaping(const char *s);

// True if `s` has any Arabic-script codepoint (U+0600-06FF, 0750-077F,
// 08A0-08FF, FB50-FDFF, FE70-FEFF): its glyphs are taller than Latin /
// Hebrew, so lists use the tall row layout (OledConfig::tallRow*).
bool oledArabicHas(const char *s);

// Writes the shaped form of UTF-8 `src` to dst (at most dstSize - 1 bytes,
// never a partial character; a shaped letter takes 3 bytes instead of 2,
// so size dst at 1.5x) and returns the byte count. At most OLED_BIDI_MAX
// codepoints are shaped (oled_bidi.h); the rest is left out, as in the bidi.
// Not reentrant: static scratch (~0.5 KB; the OLED is drawn from one task).
size_t oledArabicShape(char *dst, size_t dstSize, const char *src);

// Isolated presentation form of a covered base letter (U+0621 -> U+FE80,
// ...), 0 if `cp` is not one.
uint16_t oledArabicIsolated(uint32_t cp);

// Decomposed (NFD) input: alef + madda U+0653 / hamza above U+0654 / below
// U+0655, waw / yeh + hamza above -> the precomposed letter; 0 = no pair.
// Used by oledUtf8Clean().
uint16_t oledArabicCompose(uint32_t base, uint32_t mark);
