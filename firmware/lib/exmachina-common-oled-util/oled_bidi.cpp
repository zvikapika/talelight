#include "oled_bidi.h"
#include "oled_text.h"

#include <string.h>

// ── Classes ────────────────────────────────────────────────────────────────
static bool _in(uint32_t c, uint32_t a, uint32_t b) { return c >= a && c <= b; }

static bool _hebrewMark(uint32_t c) {
  return _in(c, 0x0591, 0x05BD) || c == 0x05BF || _in(c, 0x05C1, 0x05C2) ||
         _in(c, 0x05C4, 0x05C5) || c == 0x05C7;
}

static bool _arabicMark(uint32_t c) {
  return _in(c, 0x0610, 0x061A) || _in(c, 0x064B, 0x065F) || c == 0x0670 ||
         _in(c, 0x06D6, 0x06DC) || _in(c, 0x06DF, 0x06E4) || _in(c, 0x06E7, 0x06E8) ||
         _in(c, 0x06EA, 0x06ED) || _in(c, 0x08D3, 0x08FF);
}

OledBidiClass oledBidiClass(uint32_t c) {
  if (c < 0x80) {
    if (_in(c, '0', '9')) return OBC_EN;
    if (_in(c, 'A', 'Z') || _in(c, 'a', 'z')) return OBC_L;
    switch (c) {
      case ' ': case 0x0C: return OBC_WS;
      case '+': case '-': return OBC_ES;
      case '#': case '$': case '%': return OBC_ET;
      case ',': case '.': case '/': case ':': return OBC_CS;
      default: return OBC_ON;
    }
  }
  if (c <= 0xFF) {
    if (c == 0xA0) return OBC_CS;
    if (_in(c, 0xA2, 0xA5) || c == 0xB0 || c == 0xB1) return OBC_ET;
    if (c == 0xB2 || c == 0xB3 || c == 0xB9) return OBC_EN;
    if (c == 0xAA || c == 0xB5 || c == 0xBA || (c >= 0xC0 && c != 0xD7 && c != 0xF7)) return OBC_L;
    return OBC_ON;
  }
  // combining marks (Latin / Greek / Cyrillic / generic)
  if (_in(c, 0x0300, 0x036F) || _in(c, 0x0483, 0x0489) || _in(c, 0x1AB0, 0x1AFF) ||
      _in(c, 0x1DC0, 0x1DFF) || _in(c, 0x20D0, 0x20F0) || _in(c, 0xFE20, 0xFE2F)) return OBC_NSM;
  if (c < 0x0370) return _in(c, 0x02B9, 0x02FF) && c != 0x02BC ? OBC_ON : OBC_L;
  if (c < 0x0590) {   // Greek, Cyrillic, Armenian
    if (c == 0x0375 || c == 0x037E || c == 0x0384 || c == 0x0385 || c == 0x0387) return OBC_ON;
    return OBC_L;
  }
  if (c <= 0x05FF) return _hebrewMark(c) ? OBC_NSM : OBC_R;
  if (c <= 0x06FF) {   // Arabic
    if (_in(c, 0x0600, 0x0605) || _in(c, 0x0660, 0x0669) || c == 0x066B || c == 0x066C) return OBC_AN;
    if (_in(c, 0x06F0, 0x06F9)) return OBC_EN;
    if (c == 0x060C) return OBC_CS;
    if (_arabicMark(c)) return OBC_NSM;
    return OBC_AL;
  }
  if (c <= 0x07BF) return OBC_AL;                         // Syriac, Arabic Suppl., Thaana
  if (c <= 0x085F) return OBC_R;                          // NKo, Samaritan, Mandaic
  if (c <= 0x08FF) return _arabicMark(c) ? OBC_NSM : OBC_AL;
  if (_in(c, 0x2000, 0x2BFF)) {
    if (_in(c, 0x2000, 0x200A) || c == 0x2028 || c == 0x205F) return OBC_WS;
    if (c == 0x200E) return OBC_L;     // LRM
    if (c == 0x200F) return OBC_R;     // RLM
    if (c == 0x2066) return OBC_LRI;
    if (c == 0x2067) return OBC_RLI;
    if (c == 0x2068) return OBC_FSI;
    if (c == 0x2069) return OBC_PDI;
    if (c == 0x202F || c == 0x2044) return OBC_CS;
    if (_in(c, 0x2030, 0x2034) || _in(c, 0x20A0, 0x20CF) || c == 0x2052) return OBC_ET;
    if (c == 0x2070 || _in(c, 0x2074, 0x2079) || _in(c, 0x2080, 0x2089)) return OBC_EN;
    if (c == 0x207A || c == 0x207B || c == 0x208A || c == 0x208B || c == 0x2212) return OBC_ES;
    if (c == 0x2213) return OBC_ET;
    if (_in(c, 0x2071, 0x207F) || _in(c, 0x2090, 0x209C)) return OBC_L;   // super/subscript letters
    return OBC_ON;
  }
  if (c == 0x3000) return OBC_WS;
  if (_in(c, 0x3001, 0x3004) || _in(c, 0x3008, 0x3020)) return OBC_ON;
  if (c == 0x061C) return OBC_AL;
  if (_in(c, 0xFB1D, 0xFB4F)) return c == 0xFB1E ? OBC_NSM : OBC_R;
  if (_in(c, 0xFB50, 0xFDFF) || _in(c, 0xFE70, 0xFEFE)) return OBC_AL;
  if (_in(c, 0xFE50, 0xFE6F)) {
    if (c == 0xFE50 || c == 0xFE52 || c == 0xFE55) return OBC_CS;
    if (c == 0xFE62 || c == 0xFE63) return OBC_ES;
    if (c == 0xFE5F || c == 0xFE69 || c == 0xFE6A) return OBC_ET;
    return OBC_ON;
  }
  if (_in(c, 0xFF01, 0xFF20) || _in(c, 0xFF3B, 0xFF40) || _in(c, 0xFF5B, 0xFF65)) {
    if (_in(c, 0xFF10, 0xFF19)) return OBC_EN;
    if (c == 0xFF0B || c == 0xFF0D) return OBC_ES;
    if (c == 0xFF0C || c == 0xFF0E || c == 0xFF0F || c == 0xFF1A) return OBC_CS;
    if (_in(c, 0xFF03, 0xFF05)) return OBC_ET;
    return OBC_ON;
  }
  if (_in(c, 0xFFF0, 0xFFFF) || c >= 0x1F000) return OBC_ON;   // U+FFFD, emoji, symbols
  if (_in(c, 0x10800, 0x10FFF) || _in(c, 0x1E800, 0x1EFFF)) return OBC_R;
  return OBC_L;
}

bool oledBidiIsControl(uint32_t c) {
  return c == 0x200E || c == 0x200F || c == 0x061C || _in(c, 0x202A, 0x202E) ||
         _in(c, 0x2066, 0x2069);
}

uint32_t oledBidiMirror(uint32_t c) {
  switch (c) {
    case '(': return ')';   case ')': return '(';
    case '[': return ']';   case ']': return '[';
    case '{': return '}';   case '}': return '{';
    case '<': return '>';   case '>': return '<';
    case 0xAB: return 0xBB; case 0xBB: return 0xAB;
    case 0x2039: return 0x203A; case 0x203A: return 0x2039;
    default: return c;
  }
}

static bool _isRtlClass(OledBidiClass k) { return k == OBC_R || k == OBC_AL || k == OBC_AN; }

bool oledBidiHasRtl(const char *s) {
  if (!s) return false;
  for (const uint8_t *p = (const uint8_t *)s; *p; p++) {
    // every R / AL / AN codepoint is >= U+0590: lead bytes 0xD6.., 0xE0.., 0xEF.., 0xF0..
    if (*p >= 0xD6 && *p != 0xE2 && *p != 0xE3) goto slow;   // E2/E3: U+2000-3FFF (no RTL)
  }
  return false;
slow:
  uint32_t cp;
  while ((cp = oledUtf8Next(&s)) != 0) if (_isRtlClass(oledBidiClass(cp))) return true;
  return false;
}

// ── Resolution ─────────────────────────────────────────────────────────────
// Static scratch (one OLED drawing task): 9 B per codepoint, ~1.4 KB.
static uint16_t _cp[OLED_BIDI_MAX];   // BMP only: astral (emoji) -> U+FFFD, both ON + the box
static uint8_t  _oc[OLED_BIDI_MAX];    // original class
static uint8_t  _lv[OLED_BIDI_MAX];    // resolved level
static int16_t  _match[OLED_BIDI_MAX]; // isolate initiator -> its PDI (or n); -1 = not an isolate
static uint8_t  _seq[OLED_BIDI_MAX];   // positions of the isolating run sequence being resolved
static uint8_t  _cls[OLED_BIDI_MAX];   // working classes, by sequence index
static uint8_t  _ord[OLED_BIDI_MAX];   // visual order
static int      _n;

static bool _isInit(int i) {
  return (_oc[i] == OBC_LRI || _oc[i] == OBC_RLI || _oc[i] == OBC_FSI) && _match[i] >= 0;
}

// First strong direction in [a, b), skipping isolate contents: 0 = L, 1 = R, -1 = none.
static int _firstStrong(int a, int b) {
  for (int i = a; i < b; i++) {
    if (_isInit(i)) { i = _match[i]; continue; }
    uint8_t k = _oc[i];
    if (k == OBC_L) return 0;
    if (k == OBC_R || k == OBC_AL) return 1;
  }
  return -1;
}

static void _matchIsolates() {
  int stack[OLED_BIDI_MAX_DEPTH];
  int depth = 0, overflow = 0;
  for (int i = 0; i < _n; i++) {
    _match[i] = -1;
    uint8_t k = _oc[i];
    if (k == OBC_LRI || k == OBC_RLI || k == OBC_FSI) {
      if (depth < OLED_BIDI_MAX_DEPTH) { stack[depth++] = i; _match[i] = (int16_t)_n; }
      else overflow++;
    } else if (k == OBC_PDI) {
      if (overflow > 0) overflow--;
      else if (depth > 0) _match[stack[--depth]] = (int16_t)i;
    }
  }
}

static inline uint8_t _strongOf(uint8_t k) { return k == OBC_L ? OBC_L : OBC_R; }   // EN / AN count as R (N1)

// Resolves positions [a, b) at embedding level `level` (W1-W7, N1-N2, I1-I2),
// then each isolate inside it at its own level.
static void _resolve(int a, int b, uint8_t level) {
  const uint8_t e = (level & 1) ? OBC_R : OBC_L;   // sos = eos = embedding direction
  int m = 0;
  for (int i = a; i < b; i++) {
    _seq[m++] = (uint8_t)i;
    if (_isInit(i)) {
      int p = _match[i];
      if (p < b) _seq[m++] = (uint8_t)p;   // its PDI continues this sequence
      i = p;
    }
  }
  for (int k = 0; k < m; k++) {
    uint8_t c = _oc[_seq[k]];
    _cls[k] = (c >= OBC_LRI) ? OBC_ON : c;   // isolate initiators / PDI are neutrals
  }
  // W1
  uint8_t prev = e;
  bool prevIso = false;
  for (int k = 0; k < m; k++) {
    if (_cls[k] == OBC_NSM) _cls[k] = prevIso ? OBC_ON : prev;
    prevIso = _oc[_seq[k]] >= OBC_LRI;
    prev = _cls[k];
  }
  // W2 + W3
  uint8_t strong = e;
  for (int k = 0; k < m; k++) {
    uint8_t c = _cls[k];
    if (c == OBC_L || c == OBC_R || c == OBC_AL) strong = c;
    else if (c == OBC_EN && strong == OBC_AL) _cls[k] = OBC_AN;
  }
  for (int k = 0; k < m; k++) if (_cls[k] == OBC_AL) _cls[k] = OBC_R;
  // W4
  for (int k = 1; k + 1 < m; k++) {
    uint8_t l = _cls[k - 1], r = _cls[k + 1];
    if (_cls[k] == OBC_ES && l == OBC_EN && r == OBC_EN) _cls[k] = OBC_EN;
    else if (_cls[k] == OBC_CS && l == r && (l == OBC_EN || l == OBC_AN)) _cls[k] = l;
  }
  // W5
  for (int k = 0; k < m;) {
    if (_cls[k] != OBC_ET) { k++; continue; }
    int j = k;
    while (j < m && _cls[j] == OBC_ET) j++;
    if ((k > 0 && _cls[k - 1] == OBC_EN) || (j < m && _cls[j] == OBC_EN))
      for (int t = k; t < j; t++) _cls[t] = OBC_EN;
    k = j;
  }
  // W6
  for (int k = 0; k < m; k++)
    if (_cls[k] == OBC_ES || _cls[k] == OBC_ET || _cls[k] == OBC_CS) _cls[k] = OBC_ON;
  // W7
  strong = e;
  for (int k = 0; k < m; k++) {
    uint8_t c = _cls[k];
    if (c == OBC_L || c == OBC_R) strong = c;
    else if (c == OBC_EN && strong == OBC_L) _cls[k] = OBC_L;
  }
  // N1 / N2 (neutrals: ON, WS; NSM already resolved)
  for (int k = 0; k < m;) {
    if (_cls[k] != OBC_ON && _cls[k] != OBC_WS) { k++; continue; }
    int j = k;
    while (j < m && (_cls[j] == OBC_ON || _cls[j] == OBC_WS)) j++;
    uint8_t before = k > 0 ? _strongOf(_cls[k - 1]) : e;
    uint8_t after  = j < m ? _strongOf(_cls[j]) : e;
    uint8_t d = before == after ? before : e;
    for (int t = k; t < j; t++) _cls[t] = d;
    k = j;
  }
  // I1 / I2
  for (int k = 0; k < m; k++) {
    uint8_t c = _cls[k], l = level;
    if (!(level & 1)) { if (c == OBC_R) l += 1; else if (c == OBC_EN || c == OBC_AN) l += 2; }
    else if (c == OBC_L || c == OBC_EN || c == OBC_AN) l += 1;
    _lv[_seq[k]] = l;
  }
  // the isolates' contents (after this sequence: _seq/_cls get reused)
  for (int i = a; i < b; i++) {
    if (!_isInit(i)) continue;
    int p = _match[i];
    bool rtl = _oc[i] == OBC_RLI || (_oc[i] == OBC_FSI && _firstStrong(i + 1, p) == 1);
    uint8_t in = rtl ? ((level & 1) ? level + 2 : level + 1) : ((level & 1) ? level + 1 : level + 2);
    _resolve(i + 1, p, in);
    i = p;
  }
}

static int _decode(const char *s) {
  int n = 0;
  uint32_t cp;
  while (n < OLED_BIDI_MAX && (cp = oledUtf8Next(&s)) != 0) {
    if (cp > 0xFFFF) cp = OLED_CP_REPLACEMENT;
    _cp[n] = (uint16_t)cp;
    _oc[n] = oledBidiClass(cp);
    n++;
  }
  return n;
}

bool oledBidiIsRtl(const char *s) {
  _n = _decode(s ? s : "");
  _matchIsolates();
  return _firstStrong(0, _n) == 1;
}

size_t oledBidiCloseIsolates(char *dst, size_t dstSize, size_t len) {
  if (!dst || dstSize == 0) return 0;
  int open = 0;
  const char *p = dst;
  uint32_t cp;
  while ((cp = oledUtf8Next(&p)) != 0) {
    if (cp >= 0x2066 && cp <= 0x2068) open++;
    else if (cp == 0x2069 && open > 0) open--;
  }
  while (open-- > 0 && len + 3 <= dstSize - 1) {
    memcpy(dst + len, "\xE2\x81\xA9", 3);
    len += 3;
  }
  dst[len] = '\0';
  return len;
}

size_t oledBidiVisual(char *dst, size_t dstSize, const char *logical, bool *rtl) {
  if (!dst || dstSize == 0) return 0;
  _n = _decode(logical ? logical : "");
  _matchIsolates();
  const uint8_t para = _firstStrong(0, _n) == 1 ? 1 : 0;
  if (rtl) *rtl = para == 1;
  _resolve(0, _n, para);
  // L1: trailing whitespace (and isolate / bidi controls among it) -> paragraph level
  for (int i = _n - 1; i >= 0; i--) {
    if (_oc[i] == OBC_WS || _oc[i] >= OBC_LRI || oledBidiIsControl(_cp[i])) _lv[i] = para;
    else break;
  }
  // visual order without the zero-width controls
  int m = 0;
  uint8_t maxL = 0, minOdd = 255;
  for (int i = 0; i < _n; i++) {
    if (oledBidiIsControl(_cp[i])) continue;
    _ord[m++] = (uint8_t)i;
    if (_lv[i] > maxL) maxL = _lv[i];
    if ((_lv[i] & 1) && _lv[i] < minOdd) minOdd = _lv[i];
  }
  for (int level = maxL; level >= (int)minOdd && level > 0; level--) {   // L2
    for (int k = 0; k < m;) {
      if (_lv[_ord[k]] < level) { k++; continue; }
      int j = k;
      while (j < m && _lv[_ord[j]] >= level) j++;
      for (int x = k, y = j - 1; x < y; x++, y--) { uint8_t t = _ord[x]; _ord[x] = _ord[y]; _ord[y] = t; }
      k = j;
    }
  }
  size_t o = 0;
  for (int k = 0; k < m; k++) {
    int i = _ord[k];
    uint32_t cp = (_lv[i] & 1) ? oledBidiMirror(_cp[i]) : _cp[i];   // L4
    char enc[4];
    int len = oledUtf8Encode(cp, enc);
    if (o + len > dstSize - 1) break;
    memcpy(dst + o, enc, len);
    o += len;
  }
  dst[o] = '\0';
  return o;
}
