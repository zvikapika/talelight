#include "oled_text.h"
#include "oled_compose_table.h"
#include "oled_arabic.h"   // v1.8.0: oledArabicCompose()

#include <string.h>

uint32_t oledUtf8Next(const char **pp) {
  const uint8_t *p = (const uint8_t *)*pp;
  uint8_t b = p[0];
  if (b == 0) return 0;
  if (b < 0x80) { *pp += 1; return b; }
  int len;
  uint32_t cp, min;
  if      ((b & 0xE0) == 0xC0) { len = 2; cp = b & 0x1F; min = 0x80; }
  else if ((b & 0xF0) == 0xE0) { len = 3; cp = b & 0x0F; min = 0x800; }
  else if ((b & 0xF8) == 0xF0) { len = 4; cp = b & 0x07; min = 0x10000; }
  else { *pp += 1; return OLED_CP_REPLACEMENT; }   // continuation / 0xF8+ lead
  for (int i = 1; i < len; i++) {
    if ((p[i] & 0xC0) != 0x80) { *pp += 1; return OLED_CP_REPLACEMENT; }   // incl. NUL
    cp = (cp << 6) | (p[i] & 0x3F);
  }
  if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    *pp += 1;
    return OLED_CP_REPLACEMENT;
  }
  *pp += len;
  return cp;
}

int oledUtf8Encode(uint32_t cp, char *out) {
  uint8_t *o = (uint8_t *)out;
  if (cp < 0x80) { o[0] = (uint8_t)cp; return 1; }
  if (cp < 0x800) { o[0] = 0xC0 | (cp >> 6); o[1] = 0x80 | (cp & 0x3F); return 2; }
  if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
  if (cp < 0x10000) {
    o[0] = 0xE0 | (cp >> 12); o[1] = 0x80 | ((cp >> 6) & 0x3F); o[2] = 0x80 | (cp & 0x3F);
    return 3;
  }
  if (cp > 0x10FFFF) return 0;
  o[0] = 0xF0 | (cp >> 18); o[1] = 0x80 | ((cp >> 12) & 0x3F);
  o[2] = 0x80 | ((cp >> 6) & 0x3F); o[3] = 0x80 | (cp & 0x3F);
  return 4;
}

size_t oledUtf8Length(const char *s) {
  size_t n = 0;
  if (!s) return 0;
  while (oledUtf8Next(&s)) n++;
  return n;
}

size_t oledUtf8Floor(const char *s, size_t maxBytes) {
  size_t n = maxBytes;
  // s[n] is the first byte left out: if it continues a sequence, the
  // character that started before it would be split -> cut before its lead.
  while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  return n;
}

size_t oledUtf8Copy(char *dst, size_t dstSize, const char *src) {
  if (!dst || dstSize == 0) return 0;
  if (!src) { dst[0] = '\0'; return 0; }
  size_t n = strnlen(src, dstSize);
  if (n >= dstSize) n = oledUtf8Floor(src, dstSize - 1);
  memcpy(dst, src, n);
  dst[n] = '\0';
  return n;
}

static bool _isCombining(uint32_t cp) {
  return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
         (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
         (cp >= 0xFE20 && cp <= 0xFE2F) ||
         // v1.7.0: Hebrew niqqud / cantillation (not drawn: dropped) -- but
         // not maqaf U+05BE, paseq U+05C0, sof pasuq U+05C3, nun hafukha U+05C6
         (cp >= 0x0591 && cp <= 0x05BD) || cp == 0x05BF || cp == 0x05C1 || cp == 0x05C2 ||
         cp == 0x05C4 || cp == 0x05C5 || cp == 0x05C7 ||
         // Arabic harakat and other Arabic marks (no mark positioning on the
         // OLED: dropped; v1.8.0: madda / hamza above / below first compose
         // with alef, waw, yeh -- oledArabicCompose())
         (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670 ||
         (cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x06D6 && cp <= 0x06DC) ||
         (cp >= 0x06DF && cp <= 0x06E4) || cp == 0x06E7 || cp == 0x06E8 ||
         (cp >= 0x06EA && cp <= 0x06ED);
}

// v1.7.0: Hebrew presentation forms (letter + dagesh / shin dot / holam,
// wide letters, U+FB1D-FB4E) -> the plain letter; 0 = keep.
static uint32_t _hebrewPresBase(uint32_t cp) {
  if (cp < OLED_HEB_PRES_FIRST || cp >= (uint32_t)OLED_HEB_PRES_FIRST + OLED_HEB_PRES_COUNT) return 0;
  uint8_t v = OLED_HEB_PRES[cp - OLED_HEB_PRES_FIRST];
  return v ? 0x05D0 + v - 1 : 0;
}

static bool _isInvisible(uint32_t cp) {
  return cp == 0x00AD ||                        // soft hyphen
         cp == 0x200B ||                        // ZWSP (v1.8.0: ZWNJ / ZWJ are kept -- they
         (cp >= 0x200E && cp <= 0x200F) ||      //   steer Arabic joining; zero-width) LRM RLM
         (cp >= 0x202A && cp <= 0x202E) ||      // bidi embeddings / overrides
         (cp >= 0x2060 && cp <= 0x2064) ||      // word joiner, invisible operators
         (cp >= 0x2066 && cp <= 0x2069) ||      // bidi isolates
         cp == 0xFEFF ||                        // BOM / ZWNBSP
         (cp >= 0xFE00 && cp <= 0xFE0F) ||      // variation selectors
         (cp >= 0xE0100 && cp <= 0xE01EF) ||    // variation selectors supplement
         (cp >= 0x1F3FB && cp <= 0x1F3FF) ||    // emoji skin-tone modifiers
         (cp >= 0xE0020 && cp <= 0xE007F);      // emoji tag characters
}

static uint32_t _compose(uint32_t base, uint32_t mark) {
  if (base > 0xFFFF || mark > 0xFFFF) return 0;
  if (uint16_t a = oledArabicCompose(base, mark)) return a;   // v1.8.0
  uint32_t key = (base << 16) | mark;
  int lo = 0, hi = OLED_COMPOSE_COUNT - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint32_t k = ((uint32_t)OLED_COMPOSE[mid].base << 16) | OLED_COMPOSE[mid].mark;
    if (k == key) return OLED_COMPOSE[mid].composed;
    if (k < key) lo = mid + 1; else hi = mid - 1;
  }
  return 0;
}

// Appends `cp` to dst (UTF-8) if it fits in dstSize - 1; else sets *full.
static void _emit(char *dst, size_t dstSize, size_t *o, bool *full, uint32_t cp) {
  if (!cp || *full) return;
  char enc[4];
  int n = oledUtf8Encode(cp, enc);
  if (*o + n > dstSize - 1) { *full = true; return; }
  memcpy(dst + *o, enc, n);
  *o += n;
}

size_t oledUtf8Clean(char *dst, size_t dstSize, const char *src) {
  if (!dst || dstSize == 0) return 0;
  size_t o = 0;
  bool full = false;
  uint32_t pend = 0;   // last kept character, still open for composition
  const char *p = src ? src : "";
  uint32_t cp;
  while (!full && (cp = oledUtf8Next(&p)) != 0) {
    if (_isCombining(cp)) {
      uint32_t c = pend ? _compose(pend, cp) : 0;
      if (c) pend = c;          // else: a mark with nothing to sit on -> dropped
      continue;
    }
    if (_isInvisible(cp)) continue;
    if (uint32_t hb = _hebrewPresBase(cp)) cp = hb;
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x0B || cp == 0x0C || cp == 0x85) {
      cp = ' ';
    } else if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) {
      continue;
    }
    _emit(dst, dstSize, &o, &full, pend);
    pend = cp;
  }
  _emit(dst, dstSize, &o, &full, pend);
  dst[o] = '\0';
  return o;
}
