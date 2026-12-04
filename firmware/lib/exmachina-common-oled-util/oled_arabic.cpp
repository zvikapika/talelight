#include "oled_arabic.h"
#include "oled_arabic_table.h"
#include "oled_bidi.h"   // OLED_BIDI_MAX
#include "oled_text.h"

#include <string.h>

static const uint32_t ZWNJ = 0x200C, ZWJ = 0x200D, TATWEEL = 0x0640, LAM = 0x0644;

static bool _in(uint32_t c, uint32_t a, uint32_t b) { return c >= a && c <= b; }

// Joining type T (transparent): the Arabic combining marks. Tatweel is
// treated the same way (ignored).
static bool _transparent(uint32_t c) {
  return _in(c, 0x0610, 0x061A) || _in(c, 0x064B, 0x065F) || c == 0x0670 ||
         _in(c, 0x06D6, 0x06DC) || _in(c, 0x06DF, 0x06E4) || _in(c, 0x06E7, 0x06E8) ||
         _in(c, 0x06EA, 0x06ED) || c == TATWEEL;
}

static const OledArabicLetter *_letter(uint32_t c) {
  if (c < 0x0621 || c > 0x06FF) return nullptr;
  int lo = 0, hi = OLED_ARABIC_LETTER_COUNT - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint16_t b = OLED_ARABIC_LETTERS[mid].base;
    if (c == b) return &OLED_ARABIC_LETTERS[mid];
    if (c < b) hi = mid - 1; else lo = mid + 1;
  }
  return nullptr;
}

static const OledLamAlef *_lamAlef(uint32_t alef) {
  for (int i = 0; i < OLED_LAM_ALEF_COUNT; i++)
    if (OLED_LAM_ALEF[i].alef == alef) return &OLED_LAM_ALEF[i];
  return nullptr;
}

uint16_t oledArabicIsolated(uint32_t cp) {
  const OledArabicLetter *l = _letter(cp);
  return l ? l->iso : 0;
}

uint16_t oledArabicCompose(uint32_t base, uint32_t mark) {
  for (int i = 0; i < OLED_ARABIC_COMPOSE_COUNT; i++)
    if (OLED_ARABIC_COMPOSE[i].base == base && OLED_ARABIC_COMPOSE[i].mark == mark)
      return OLED_ARABIC_COMPOSE[i].composed;
  return 0;
}

bool oledArabicNeedsShaping(const char *s) {
  if (!s) return false;
  for (const uint8_t *p = (const uint8_t *)s; *p; p++) {
    if (*p >= 0xD8 && *p <= 0xDB) return true;                  // U+0600-06FF
    if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x8C || p[2] == 0x8D)) return true;   // ZWNJ / ZWJ
  }
  return false;
}

bool oledArabicHas(const char *s) {
  if (!s) return false;
  const char *p = s;
  uint32_t c;
  while ((c = oledUtf8Next(&p)) != 0)
    if (_in(c, 0x0600, 0x06FF) || _in(c, 0x0750, 0x077F) || _in(c, 0x08A0, 0x08FF) ||
        _in(c, 0xFB50, 0xFDFF) || _in(c, 0xFE70, 0xFEFF)) return true;
  return false;
}

static uint16_t _cp[OLED_BIDI_MAX];   // BMP only: astral (emoji) -> U+FFFD, as in the bidi
static int      _n;

// The nearest non-transparent codepoint before / after i (0 = none).
static uint32_t _prev(int i) {
  while (--i >= 0) if (!_transparent(_cp[i])) return _cp[i];
  return 0;
}
static int _nextIdx(int i) {
  while (++i < _n) if (!_transparent(_cp[i])) return i;
  return _n;
}

// Does the letter before (on the right) connect to us? It must join on its
// left: a dual-joining letter (has an initial form) or ZWJ.
static bool _joinsFromRight(uint32_t p) {
  if (p == ZWJ) return true;
  const OledArabicLetter *l = _letter(p);
  return l && l->ini;
}
// Does the letter after (on the left) accept a join? It must join on its
// right: R or D (has a final form), or ZWJ.
static bool _joinsToLeft(uint32_t q) {
  if (q == ZWJ) return true;
  const OledArabicLetter *l = _letter(q);
  return l && l->fin;
}

size_t oledArabicShape(char *dst, size_t dstSize, const char *src) {
  if (!dst || dstSize == 0) return 0;
  _n = 0;
  const char *p = src ? src : "";
  uint32_t c;
  while (_n < OLED_BIDI_MAX && (c = oledUtf8Next(&p)) != 0) _cp[_n++] = (uint16_t)(c > 0xFFFF ? OLED_CP_REPLACEMENT : c);

  size_t o = 0;
  for (int i = 0; i < _n; i++) {
    c = _cp[i];
    uint32_t out = c;
    if (_transparent(c) || c == ZWJ || c == ZWNJ) continue;   // dropped
    if (const OledArabicLetter *l = _letter(c)) {
      const bool pj = _joinsFromRight(_prev(i));
      int k = _nextIdx(i);
      const OledLamAlef *la = (c == LAM && k < _n) ? _lamAlef(_cp[k]) : nullptr;
      if (la) {
        out = pj ? la->fin : la->iso;
        i = k;   // the alef is part of the ligature (marks between: dropped)
      } else {
        const bool nj = k < _n && _joinsToLeft(_cp[k]);
        if (pj && nj && l->med) out = l->med;
        else if (pj && l->fin)  out = l->fin;
        else if (nj && l->ini)  out = l->ini;
        else                    out = l->iso;
      }
    }
    char enc[4];
    int len = oledUtf8Encode(out, enc);
    if (o + len > dstSize - 1) break;
    memcpy(dst + o, enc, len);
    o += len;
  }
  dst[o] = '\0';
  return o;
}
