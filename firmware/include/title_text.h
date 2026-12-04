#pragma once
// title_text -- the on-screen form of a tale title (FW 3.7.52).
//
// Titles arrive as UTF-8 (the web app stores what was typed; deviceState
// sends it as JSON). Up to 3.7.51 sanitizeLabel() squeezed them into one
// Latin-1 byte per character ('?' for anything else), which also garbled
// the track-menu title (drawn in the CP437 6x8 font). From 3.7.52 the title
// stays UTF-8 end to end and common-oled-util v1.6.0 draws it (Latin-1,
// Latin Extended-A, Romanian, Greek, Cyrillic, typographic punctuation; a
// box for anything else). Platform-neutral, unit tested (test_title_text).
// 3.7.54: Hebrew (bidi in the renderer); 3.7.56: Arabic (shaped + bidi in
// the renderer, common-oled-util v1.8.0) -- labels stay logical / unshaped.
#include <stddef.h>
#include <stdbool.h>

// Display form of a stored label: oledUtf8Clean() (decomposed accents
// composed, invisible / control characters dropped, malformed bytes -> box)
// cut at a character boundary to fit `n`; "(untitled)" when nothing is left.
size_t titleClean(char *dst, size_t n, const char *label);

// Browse-row text: "[* ]<title> - <LRI><dateStr><PDI>" (pinned tales get
// "* "; 3.7.54: the date is a left-to-right isolate so it reads as one unit
// in a Hebrew row). The date is always kept: the title part is shortened (at
// a character boundary) when the whole doesn't fit in `n`.
void titleRowLabel(char *out, size_t n, const char *label, bool pinned, const char *dateStr);

// Bytes titleRowLabel() adds around the title: "* " + " - " + LRI + date + PDI.
static const size_t TITLE_ROW_EXTRA_BYTES = 2 + 3 + 3 + 14 + 3;
