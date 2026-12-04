#pragma once

// v1.6.0 oled_text -- pure UTF-8 helpers for the text renderer (no Arduino /
// Adafruit includes: unit tested on the native env, test/test_oled_text).
//
// Titles reach the screen as UTF-8. Before drawing, a caller runs them
// through oledUtf8Clean() once (not per frame): it validates and re-encodes
// the string so the renderer, the width measurement and every truncation only
// ever see whole, drawable characters.

#include <stdint.h>
#include <stddef.h>

static const uint32_t OLED_CP_REPLACEMENT = 0xFFFD;   // drawn as the missing-glyph box

// Decodes the codepoint at *p and advances *p past it. Returns 0 at the end
// of the string (*p is not moved). A malformed sequence (stray continuation
// byte, bad/missing continuation, overlong form, surrogate, > U+10FFFF)
// returns OLED_CP_REPLACEMENT and advances by ONE byte, so decoding always
// makes progress and resynchronises on the next lead byte.
uint32_t oledUtf8Next(const char **p);

// Encodes `cp` into out (>= 4 bytes); returns the byte count (1-4), 0 for an
// invalid codepoint (a surrogate or > U+10FFFF).
int oledUtf8Encode(uint32_t cp, char *out);

// Length of `s` in characters (codepoints as oledUtf8Next() sees them).
size_t oledUtf8Length(const char *s);

// The largest byte count <= maxBytes at which `s` (strlen(s) >= maxBytes)
// can be cut without splitting a UTF-8 sequence. Steps back over
// continuation bytes only, so malformed input still terminates.
size_t oledUtf8Floor(const char *s, size_t maxBytes);

// strlcpy() that never splits a UTF-8 character: copies at most dstSize - 1
// bytes of `src`, cut at a character boundary. Returns the bytes copied.
size_t oledUtf8Copy(char *dst, size_t dstSize, const char *src);

// Cleans a title for display, writing at most dstSize - 1 bytes of valid
// UTF-8 to dst (never a partial character) and returning the byte count:
//  - malformed bytes -> U+FFFD (box)
//  - a base letter followed by a combining mark (decomposed / NFD input such
//    as "Cafe" + U+0301) -> the precomposed letter, when one exists in the
//    font set (oled_compose_table.h; applied repeatedly, so "i" + diaeresis +
//    acute -> U+0390)
//  - combining marks that did not compose, zero-width / invisible
//    characters (ZWSP, LRM/RLM, word joiner, BOM, soft hyphen,
//    variation selectors, emoji skin-tone modifiers) -> dropped
//    (v1.8.0: ZWNJ / ZWJ are KEPT: they steer Arabic joining
//    (oled_arabic.h) and draw as nothing; Arabic madda / hamza marks
//    compose with alef / waw / yeh, the other Arabic marks are dropped)
//  - tab, CR, LF, other whitespace controls -> a single space; other C0/C1
//    controls and DEL -> dropped
// Everything else is kept as is; the renderer draws a box for any codepoint
// its fonts don't have.
size_t oledUtf8Clean(char *dst, size_t dstSize, const char *src);
