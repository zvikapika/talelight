#pragma once

// v1.7.0 oled_bidi -- minimal single-line Unicode bidi (a UAX #9 subset) for
// right-to-left text on the OLED (Hebrew; Arabic letters are classified too
// but have no glyphs). Pure, no Arduino: unit tested on the native env
// (test/test_oled_bidi).
//
// The renderer always draws glyphs left to right. A logical string (as
// typed / stored) is turned into its VISUAL order once, and the paragraph
// direction tells the caller whether to right-align it, where the marquee
// goes and on which side the ellipsis lands.
//
// Implemented (one line = one paragraph, no line breaking):
//   P2/P3  paragraph direction = the first strong character (L / R / AL),
//          skipping isolate contents; none -> LTR
//   X5a-c  isolates LRI / RLI / FSI ... PDI (U+2066-2069): the content is
//          resolved on its own and counts as ONE neutral in the outside text
//          (nested up to OLED_BIDI_MAX_DEPTH). LRM / RLM (U+200E / 200F) are
//          strong L / R. All of these are dropped from the visual output.
//   W1-W7  NSM, EN after AL -> AN, AL -> R, single separators between
//          numbers, terminators next to numbers, the rest -> ON, EN after L
//   N1/N2  neutrals between same-direction strong text take it (numbers
//          count as R), otherwise the embedding direction
//   I1/I2  implicit levels
//   L1     trailing whitespace -> paragraph level
//   L2     reverse runs from the highest level down
//   L4     mirrored glyphs at odd levels: ( ) [ ] { } < > << >> < > (guillemets)
// Not implemented: explicit embeddings / overrides (LRE RLE LRO RLO PDF are
// ignored -- oledUtf8Clean() drops them), BN, segment separators, and
// combining-mark reordering (L3): oledUtf8Clean() already strips the Hebrew
// points and any mark it can't compose.

#include <stdint.h>
#include <stddef.h>

// Codepoints per string the bidi handles; the rest of a longer string is
// left out of the visual result (titles are <= ~80 characters).
static const int OLED_BIDI_MAX = 160;
static const int OLED_BIDI_MAX_DEPTH = 4;

// Bidi class of a codepoint (the subset above).
enum OledBidiClass : uint8_t {
  OBC_L = 0, OBC_R, OBC_AL, OBC_EN, OBC_AN, OBC_ES, OBC_ET, OBC_CS,
  OBC_NSM, OBC_WS, OBC_ON,
  OBC_LRI, OBC_RLI, OBC_FSI, OBC_PDI,
};
OledBidiClass oledBidiClass(uint32_t cp);

// True if `s` (UTF-8) has any right-to-left character (R / AL / AN). Without
// one, the visual order of a string is its logical order (only the
// zero-width bidi controls would drop out), so callers skip the bidi pass.
bool oledBidiHasRtl(const char *s);

// Mirrored glyph of `cp` (L4), or cp itself.
uint32_t oledBidiMirror(uint32_t cp);

// True for the zero-width bidi controls dropped from the visual output and
// drawn as nothing: LRM, RLM, ALM, LRE..RLO, LRI..PDI.
bool oledBidiIsControl(uint32_t cp);

// Writes the visual order of UTF-8 `logical` to dst (at most dstSize - 1
// bytes, never a partial character) and returns the byte count. *rtl
// (optional) = paragraph direction is right-to-left (right-align the line).
// Astral characters (emoji) come out as U+FFFD (drawn as the same box).
// Not reentrant: uses static scratch buffers (~1.4 KB; the OLED is drawn
// from one task).
size_t oledBidiVisual(char *dst, size_t dstSize, const char *logical, bool *rtl);

// Paragraph direction of `s` only (P2/P3): true = RTL.
bool oledBidiIsRtl(const char *s);

// Appends one PDI (U+2069) to dst (length len, capacity dstSize) for every
// isolate (LRI / RLI / FSI) left open in it -- after a truncation cut inside
// an isolate, so a following ellipsis sits outside it (at the end of the
// line in the paragraph's direction). Returns the new length; stops when
// full.
size_t oledBidiCloseIsolates(char *dst, size_t dstSize, size_t len);
