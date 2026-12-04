// v1.6.0: Arduino-only (the display driver). Off Arduino this file compiles to
// nothing, so a consumer's native test env can take this library for its pure
// oled_logic.cpp / oled_text.cpp (lib_ignore the Adafruit/QRCode deps there).
#if defined(ARDUINO) || defined(OLED_RENDER_HARNESS)
#include "common_oled_util.h"
#include "oled_logic.h"

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <qrcode.h>
#include <string.h>
#include <stdio.h>

// The two font sizes any product typically needs on this class of display:
// a compact 7pt proportional font for list/status text (regular + bold), plus
// the library's built-in 6x8 fixed font for dense menu/key-value screens.
// Callers who need different faces can still reach the underlying
// Adafruit_GFX display object in a future version; v1.0.0 keeps the same two
// fonts TaleLight already used, since that's what has been tested on real
// hardware.
#include "fonts/OledSans7pt7b.h"
#include "fonts/OledSansBold7pt7b.h"
// v1.6.0: glyphs above U+00FF (Latin Extended-A, Romanian, Greek, Cyrillic,
// typographic punctuation) for the same two faces -- see oled_font_ext.h.
#include "fonts/OledSans7ptExt.h"
#include "fonts/OledSansBold7ptExt.h"
// v1.8.0: Arabic (Noto Sans Arabic 7.5pt, contextual forms keyed by their
// presentation-form codepoints -- oled_arabic.h shapes to them).
#include "fonts/OledArabic7p5ptExt.h"
#include "fonts/OledArabicBold7p5ptExt.h"
#include "oled_text.h"
#include "oled_bidi.h"
#include "oled_arabic.h"

// SH1106 controller (not SSD1306) — matches TaleLight's tested hardware.
// A future version could template this on the controller class if a
// different product needs SSD1306; v1.0.0 keeps the one proven path.
static Adafruit_SH1106G *_display = nullptr;
static OledConfig       _cfg;
static bool             _present = false;
static bool             _on      = false;

// ── List state (kept for scroll animation re-renders) ──────────────────────
static const OledListRow *_rows     = nullptr;
static int   _count    = 0;
static int   _selected = 0;
static int   _top      = 0;
static float _progress = -1;

static uint32_t _selectedSinceMs = 0;
// v1.6.0: 128 -> 192 (UTF-8 titles are longer in bytes); v1.8.0: 320 -- a
// shaped Arabic letter takes 3 bytes (presentation form) instead of 2.
static char     _scrollText[320];
static int      _scrollTextW     = 0;
static bool     _scrollRtl       = false;   // v1.7.0: _scrollText is a right-to-left line
static bool     _statusMode      = false;   // a non-list screen is displayed
static bool     _tall            = false;   // v1.8.0: the list uses the tall (Arabic) rows

// v1.8.0: a list with an Arabic row uses the tall row layout (taller glyphs).
static bool tallOn()       { return _tall && _cfg.tallRowPitchPx > 0; }
static int visibleRows()   { return tallOn() ? _cfg.tallVisibleRows : _cfg.visibleRows; }
static int rowPitch()      { return tallOn() ? _cfg.tallRowPitchPx : _cfg.rowCapPx + _cfg.rowPadPx; }
static int rowTop(int visIdx) { return visIdx * rowPitch(); }
static int rowBaseline(int visIdx) {
  if (tallOn()) return rowTop(visIdx) + _cfg.tallRowBaselinePx;
  return _cfg.rowCapPx + _cfg.rowPadPx / 2 + visIdx * rowPitch();
}
static int textX() { return 10; }   // room for a future selection marker

// ── v1.6.0: UTF-8 text in the 7pt faces ────────────────────────────────────
// Adafruit GFX print() draws one glyph per BYTE (8-bit font index), so it
// can't show anything past U+00FF and garbles UTF-8. Every proportional-font
// text the library draws now goes through _drawUtf8(): it decodes UTF-8 and
// looks each codepoint up in the face's GFXfont (0x20-0x7E, 0xA0-0xFF:
// exactly the glyphs that shipped before, so ASCII / Latin-1 text renders
// pixel-identically) or its OledExtFont (above U+00FF). A codepoint neither
// has (CJK, emoji, U+FFFD for malformed bytes; Hebrew until v1.7.0, Arabic until v1.8.0) is drawn as a
// hollow box. Width and truncation use the same lookup, glyph by glyph.
struct _Face { const GFXfont *base; const OledExtFont *ext; const OledExtFont *arabic; };
static const _Face FACE_REGULAR = {&OledSans7pt7b, &OledSans7ptExt, &OledArabic7p5ptExt};
static const _Face FACE_BOLD    = {&OledSansBold7pt7b, &OledSansBold7ptExt, &OledArabicBold7p5ptExt};
static const _Face &_face(bool bold) { return bold ? FACE_BOLD : FACE_REGULAR; }

// Missing-glyph box: a 5 x 10 outline sitting on the baseline (cap height of
// the 7pt faces is 10 rows incl. the baseline row), 7 px advance.
static const int BOX_ADVANCE = 7;

static const GFXglyph *_extGlyph(const OledExtFont *ext, uint32_t cp, const uint8_t **bitmap) {
  const OledFontRange *r = (const OledFontRange *)pgm_read_ptr(&ext->ranges);
  int lo = 0, hi = (int)pgm_read_word(&ext->rangeCount) - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint16_t a = pgm_read_word(&r[mid].first), b = pgm_read_word(&r[mid].last);
    if (cp < a) hi = mid - 1;
    else if (cp > b) lo = mid + 1;
    else {
      *bitmap = (const uint8_t *)pgm_read_ptr(&ext->bitmap);
      const GFXglyph *g = (const GFXglyph *)pgm_read_ptr(&ext->glyph);
      return &g[pgm_read_word(&r[mid].glyph0) + (cp - a)];
    }
  }
  return nullptr;
}

static bool _arabicFontCp(uint32_t cp) {
  return (cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0xFB50 && cp <= 0xFEFF);
}

static const GFXglyph *_glyphFor(const _Face &f, uint32_t cp, const uint8_t **bitmap) {
  if ((cp >= 0x20 && cp <= 0x7E) || (cp >= 0xA0 && cp <= 0xFF)) {
    uint8_t first = pgm_read_byte(&f.base->first);
    uint8_t last  = pgm_read_byte(&f.base->last);
    if (cp < first || cp > last) return nullptr;
    *bitmap = (const uint8_t *)pgm_read_ptr(&f.base->bitmap);
    return &(((const GFXglyph *)pgm_read_ptr(&f.base->glyph))[cp - first]);
  }
  if (cp <= 0xFF || cp > 0xFFFF) return nullptr;
  if (_arabicFontCp(cp)) {   // v1.8.0
    if (uint16_t iso = oledArabicIsolated(cp)) cp = iso;   // an unshaped letter: its isolated form
    return _extGlyph(f.arabic, cp, bitmap);
  }
  return _extGlyph(f.ext, cp, bitmap);
}

// v1.8.0: drawn as nothing, no advance: the bidi controls (v1.7.0) and
// ZWNJ / ZWJ (kept by oledUtf8Clean() for the Arabic shaper).
static bool _zeroWidth(uint32_t cp) { return oledBidiIsControl(cp) || cp == 0x200C || cp == 0x200D; }

// v1.8.0: `s` shaped (oled_arabic.h) into buf when it has Arabic letters,
// else `s` itself.
static const char *_shaped(const char *s, char *buf, size_t n) {
  if (!s || !oledArabicNeedsShaping(s)) return s;
  oledArabicShape(buf, n, s);
  return buf;
}

static int _cpAdvance(const _Face &f, uint32_t cp) {
  if (_zeroWidth(cp)) return 0;   // v1.7.0: zero-width bidi controls
  const uint8_t *bm;
  const GFXglyph *g = _glyphFor(f, cp, &bm);
  return g ? (uint8_t)pgm_read_byte(&g->xAdvance) : BOX_ADVANCE;
}

// Pen ADVANCE of the string (not ink width) — see oled_logic.h's rationale
// in the original TaleLight file: proportional glyphs advance past their
// ink, so the marquee's repeated copy must be placed using the advance, not
// getTextBounds(). v1.6.0: per UTF-8 character. v1.8.0: of the SHAPED text
// (an Arabic letter's width depends on its form; lam + alef is one glyph).
static char _shapeTmp[320];   // v1.8.0: _textAdvance() / oledUtf8MissingGlyphs() (never nested)
static int _textAdvance(const char *s, const _Face &f) {
  int adv = 0;
  if (!s) return 0;
  s = _shaped(s, _shapeTmp, sizeof(_shapeTmp));
  uint32_t cp;
  while ((cp = oledUtf8Next(&s)) != 0) adv += _cpAdvance(f, cp);
  return adv;
}

// Same blit as Adafruit_GFX::drawChar()'s custom-font path (textsize 1).
static void _blitGlyph(int x, int y, const GFXglyph *g, const uint8_t *bitmap, uint16_t color) {
  uint16_t bo = pgm_read_word(&g->bitmapOffset);
  uint8_t  w  = pgm_read_byte(&g->width), h = pgm_read_byte(&g->height);
  int8_t   xo = pgm_read_byte(&g->xOffset), yo = pgm_read_byte(&g->yOffset);
  uint8_t  bits = 0, bit = 0;
  _display->startWrite();
  for (uint8_t yy = 0; yy < h; yy++) {
    for (uint8_t xx = 0; xx < w; xx++) {
      if (!(bit++ & 7)) bits = pgm_read_byte(&bitmap[bo++]);
      if (bits & 0x80) _display->writePixel(x + xo + xx, y + yo + yy, color);
      bits <<= 1;
    }
  }
  _display->endWrite();
}

// Draws UTF-8 `s` with its baseline at y, starting at pen x; returns the pen
// x after the text. Glyphs entirely left of the screen are skipped (marquee),
// drawing stops past the right edge.
static int _drawUtf8(int x, int y, const char *s, const _Face &f, uint16_t color) {
  if (!s) return x;
  uint32_t cp;
  while ((cp = oledUtf8Next(&s)) != 0) {
    if (x >= _cfg.widthPx) break;
    if (_zeroWidth(cp)) continue;   // v1.7.0: drawn as nothing (v1.8.0: + ZWNJ / ZWJ)
    const uint8_t *bm;
    const GFXglyph *g = _glyphFor(f, cp, &bm);
    int adv = g ? (uint8_t)pgm_read_byte(&g->xAdvance) : BOX_ADVANCE;
    if (x + adv + 2 > 0) {   // +2: a glyph's ink may overhang its advance
      if (g) _blitGlyph(x, y, g, bm, color);
      else   _display->drawRect(x + 1, y - 9, BOX_ADVANCE - 2, 10, color);
    }
    x += adv;
  }
  return x;
}

struct _MeasureCtx { const _Face *face; };
static int _measureAdapter(const char *text, void *ctxV) {
  auto *ctx = (_MeasureCtx *)ctxV;
  return _textAdvance(text, *ctx->face);
}

int oledUtf8WidthPx(const char *text, bool bold) {
  return _textAdvance(text, _face(bold));
}

int oledUtf8MissingGlyphs(const char *text, bool bold) {
  int n = 0;
  if (!text) return 0;
  text = _shaped(text, _shapeTmp, sizeof(_shapeTmp));   // v1.8.0: what is drawn
  uint32_t cp;
  const uint8_t *bm;
  while ((cp = oledUtf8Next(&text)) != 0)
    if (!_zeroWidth(cp) && !_glyphFor(_face(bold), cp, &bm)) n++;
  return n;
}

// v1.7.0: oledTruncateToWidth() + "close any isolate the cut left open"
// before the ellipsis (oledBidiCloseIsolates()), so in a right-to-left line
// the ellipsis lands at the line's end (its left), not inside an embedded
// left-to-right date. Without an open isolate the result is exactly what
// v1.6.0 produced.
static size_t _truncate(char *dst, size_t dstSize, const char *src, int maxWidthPx,
                        const _Face &face, const char *ellipsis) {
  _MeasureCtx ctx{&face};
  if (!dst || dstSize == 0) return 0;
  if (!src) src = "";
  if (!ellipsis || _textAdvance(src, face) <= maxWidthPx || !strstr(src, "\xE2\x81"))
    return oledTruncateToWidth(dst, dstSize, src, maxWidthPx, ellipsis, _measureAdapter, &ctx);
  size_t el = strlen(ellipsis);
  if (dstSize <= el + 1) return oledTruncateToWidth(dst, dstSize, src, maxWidthPx, ellipsis, _measureAdapter, &ctx);
  // cut to the width left for the ellipsis, keep room for its bytes + PDIs
  size_t len = oledTruncateToWidth(dst, dstSize - el, src, maxWidthPx - _textAdvance(ellipsis, face),
                                   nullptr, _measureAdapter, &ctx);
  len = oledBidiCloseIsolates(dst, dstSize - el, len);
  memcpy(dst + len, ellipsis, el + 1);
  return len + el;
}

size_t oledUtf8TruncateToWidth(char *dst, size_t dstSize, const char *src, int maxWidthPx,
                               bool bold, const char *ellipsis) {
  return _truncate(dst, dstSize, src, maxWidthPx, _face(bold), ellipsis);
}

// v1.7.0: the visual (left-to-right drawing) order of a logical UTF-8 line.
// Text without a right-to-left character is returned as is (its visual order
// is its logical order; bidi controls draw as nothing), so every LTR screen
// draws exactly as in v1.6.0. Otherwise oledBidiVisual() into buf.
// v1.8.0: Arabic is shaped first (in logical order), then reordered.
static const char *_visual(const char *s, char *buf, size_t n, bool *rtl) {
  static char shaped[320];
  *rtl = false;
  if (!s) return s;
  s = _shaped(s, shaped, sizeof(shaped));
  if (!oledBidiHasRtl(s)) return s;
  oledBidiVisual(buf, n, s, rtl);
  return buf;
}

// One line of UTF-8 text in reading order: LTR from pen x = left, RTL
// right-aligned to `right` (exclusive). Returns true if it was RTL.
static bool _drawLine(int left, int right, int y, const char *logical, const _Face &f, uint16_t color) {
  static char vis[320];   // v1.8.0: 192 -> 320 (shaped Arabic)
  bool rtl;
  const char *v = _visual(logical, vis, sizeof(vis), &rtl);
  _drawUtf8(rtl ? right - _textAdvance(v, f) : left, y, v, f, color);
  return rtl;
}

void setupOled(const OledConfig &cfg) {
  _cfg = cfg;
  if (cfg.sdaPin >= 0 && cfg.sclPin >= 0) {
    Wire.begin(cfg.sdaPin, cfg.sclPin);   // idempotent if the caller already began Wire
  }
  static Adafruit_SH1106G display(cfg.widthPx, cfg.heightPx, &Wire, cfg.resetPin);
  _display = &display;
  _present = _display->begin(cfg.i2cAddr, true);
  if (!_present) return;
  _display->setRotation(cfg.rotate180 ? 2 : 0);   // v1.3.0: before the first draw
  _display->clearDisplay();
  _display->display();
  _on = true;
}

void oledOn() {
  if (!_present || _on) return;
  _display->oled_command(SH110X_DISPLAYON);
  _on = true;
}

void oledOff() {
  if (!_present || !_on) return;
  _display->oled_command(SH110X_DISPLAYOFF);
  _on = false;
}

bool oledIsOn() { return _present && _on; }

void oledSetRotate180(bool on) {
  _cfg.rotate180 = on;
  if (_display) _display->setRotation(on ? 2 : 0);
}

bool oledRotate180() { return _cfg.rotate180; }

static void _drawRow(int visIdx, const OledListRow &row, bool isSelected, int scrollPx) {
  const _Face &face = _face(row.bold);
  int y = rowBaseline(visIdx);
  uint16_t color = SH110X_WHITE;

  if (isSelected) {
    _display->fillRect(0, rowTop(visIdx), _cfg.widthPx, rowPitch(), SH110X_WHITE);
    color = SH110X_BLACK;
  }

  // v1.7.0: a right-to-left row (Hebrew title) mirrors the layout: the
  // 10 px gutter is on the right, the text is right-aligned to it (a long
  // one is cut at the LEFT edge -- its end), and the marquee moves the
  // text to the right, in its reading direction.
  const int right = _cfg.widthPx - textX();
  if (isSelected && scrollPx > 0) {
    if (_scrollRtl) {
      int x = right - _scrollTextW + scrollPx;
      _drawUtf8(x, y, _scrollText, face, color);
      if (x > 0) _drawUtf8(x - _cfg.scrollGapPx - _scrollTextW, y, _scrollText, face, color);
    } else {
      int x = textX() - scrollPx;
      _drawUtf8(x, y, _scrollText, face, color);
      if (x + _scrollTextW < _cfg.widthPx) {
        _drawUtf8(x + _scrollTextW + _cfg.scrollGapPx, y, _scrollText, face, color);
      }
    }
  } else {
    _drawLine(textX(), right, y, row.label, face, color);
  }
}

static void _renderList() {
  if (!_present) return;
  _display->clearDisplay();

  uint32_t now = millis();
  int scrollPx = oledScrollOffset(now - _selectedSinceMs, _cfg.scrollLingerMs,
                                   _cfg.scrollStepMs, _cfg.scrollStepPx,
                                   _scrollTextW, _cfg.widthPx - textX(),
                                   _cfg.scrollGapPx);

  for (int i = 0; i < visibleRows(); i++) {
    int idx = _top + i;
    if (idx >= _count) break;
    _drawRow(i, _rows[idx], idx == _selected, scrollPx);
  }

  if (_count == 0) {
    _display->setFont(&OledSans7pt7b);
    _display->setTextColor(SH110X_WHITE);
    _display->setCursor(0, 30);
    _display->print("(empty)");
  } else if (_progress >= 0) {
    // v1.8.0: the tall rows leave the bottom 4 px: a 3 px bar (1 px fill)
    int barH = tallOn() ? 3 : 6, barY = _cfg.heightPx - barH;
    _display->drawRect(0, barY, _cfg.widthPx, barH, SH110X_WHITE);
    int fill = (int)(_progress * (_cfg.widthPx - 2));
    if (fill > 0) _display->fillRect(1, barY + 1, fill, barH - 2, SH110X_WHITE);
  }

  _display->display();
}

void drawList(const OledListRow *rows, int count, int selected, float progress01) {
  if (!_present) return;
  _statusMode = false;

  bool selectionChanged = (rows != _rows) || (selected != _selected);
  _rows     = rows;
  _count    = count;
  _selected = selected;
  _progress = (progress01 < 0) ? -1 : constrain(progress01, 0.0f, 1.0f);

  // v1.8.0: any Arabic row (the caller's whole window, shown or not) -> the
  // tall layout for the list: Arabic glyphs need 20 rows, a 14 px row can't
  // hold them. Without Arabic the list is exactly as in v1.7.0.
  _tall = false;
  for (int i = 0; i < count && !_tall; i++)
    _tall = oledArabicHas(rows[i].label) || oledArabicHas(rows[i].subtext);

  _top = oledListWindowTop(_top, _selected, visibleRows(), _count);

  if (selectionChanged) {
    _selectedSinceMs = millis();
    if (count > 0) {
      const OledListRow &sel = rows[selected];
      // v1.6.0: UTF-8 safe -- the marquee text never ends in a partial character.
      // v1.7.0: built in logical order, then stored in visual order (bidi).
      static char logical[192];
      size_t n = oledUtf8Copy(logical, sizeof(logical), sel.label);
      if (sel.subtext && n + 3 < sizeof(logical) - 1) {
        memcpy(logical + n, " - ", 4);
        oledUtf8Copy(logical + n + 3, sizeof(logical) - n - 3, sel.subtext);
      }
      const char *v = _visual(logical, _scrollText, sizeof(_scrollText), &_scrollRtl);
      if (v != _scrollText) oledUtf8Copy(_scrollText, sizeof(_scrollText), v);
      _scrollTextW = _textAdvance(_scrollText, _face(sel.bold));
    }
  }

  _renderList();
}

void oledTick(float progress01) {
  if (!_present || !_on || _statusMode || _rows == nullptr || _count == 0) return;

  bool dirty = false;
  if (progress01 >= 0) {
    float p = constrain(progress01, 0.0f, 1.0f);
    if ((int)(p * (_cfg.widthPx - 2)) != (int)(_progress * (_cfg.widthPx - 2))) {
      _progress = p;
      dirty = true;
    }
  }

  // Recompute the marquee offset every tick; _renderList() only actually
  // redraws when dirty, but the scroll position itself is a pure function of
  // elapsed time (oledScrollOffset), so just checking whether it moved by at
  // least a pixel is enough to decide whether to redraw.
  static int _lastScrollPx = 0;
  uint32_t now = millis();
  int scrollPx = oledScrollOffset(now - _selectedSinceMs, _cfg.scrollLingerMs,
                                   _cfg.scrollStepMs, _cfg.scrollStepPx,
                                   _scrollTextW, _cfg.widthPx - textX(),
                                   _cfg.scrollGapPx);
  if (scrollPx != _lastScrollPx) { _lastScrollPx = scrollPx; dirty = true; }

  if (dirty) _renderList();
}

void drawMenu(const char *title, const char *const *items, int count, int selected) {
  if (!_present) return;
  _statusMode = true;

  _display->clearDisplay();

  // v1.6.0: the title (a tale title -- any language) is drawn in the 7pt
  // proportional UTF-8 face, truncated with "..." to the screen width. The
  // built-in 6x8 font it used before is CP437: accented Latin-1 bytes came
  // out as other glyphs ("Café" -> "CafΩ"). The items stay in the 6x8 font.
  // Baseline 12: accented capitals reach 12 rows above the baseline (row 0;
  // only Å and Ů have a 13th row, clipped, as in the list's first row);
  // descenders end on row 15, so the rule moved from row 15 to 16 (the first
  // item band starts at row 17). Comma-below / cedilla letters (Ș ț ŗ) touch
  // the rule with their last row.
  // v1.8.0: an Arabic title (ink 13 rows above its baseline, 6 below) gets
  // a taller title band -- baseline 14, rule on row 21 -- and the items 3
  // rows instead of 4 (band 23-58; more items scroll, as before).
  const bool ar = _cfg.tallRowPitchPx > 0 && oledArabicHas(title);
  const int MENU_TITLE_BASELINE = ar ? 14 : 12, MENU_RULE_Y = ar ? 21 : 16;
  char tbuf[192];
  oledUtf8TruncateToWidth(tbuf, sizeof(tbuf), title ? title : "", _cfg.widthPx, false, "...");
  _drawLine(0, _cfg.widthPx, MENU_TITLE_BASELINE, tbuf, FACE_REGULAR, SH110X_WHITE);   // v1.7.0: RTL right-aligned
  _display->setFont(nullptr);
  _display->setTextSize(1);
  _display->setTextColor(SH110X_WHITE);
  _display->setTextWrap(false);
  _display->drawFastHLine(0, MENU_RULE_Y, _cfg.widthPx, SH110X_WHITE);

  const int MENU_TOP = ar ? 33 : 27, MENU_PITCH = 12, MENU_ROWS = ar ? 3 : 4;
  // v1.3.0: > 4 items scroll; the window keeps its place while the selection
  // stays inside it (same rule as drawList()).
  static int _menuTop = 0;
  _menuTop = count > MENU_ROWS ? oledListWindowTop(_menuTop, selected, MENU_ROWS, count) : 0;
  const bool scrolls = count > MENU_ROWS;
  const int bandW = scrolls ? _cfg.widthPx - 3 : _cfg.widthPx;
  for (int vi = 0; vi < MENU_ROWS && _menuTop + vi < count; vi++) {
    const int i = _menuTop + vi;
    const int bandTop = MENU_TOP - _cfg.rowCapPx + vi * MENU_PITCH;
    if (i == selected) {
      _display->fillRect(0, bandTop, bandW, MENU_PITCH, SH110X_WHITE);
      _display->setTextColor(SH110X_BLACK);
    } else {
      _display->setTextColor(SH110X_WHITE);
    }
    _display->setCursor(3, bandTop + (MENU_PITCH - _cfg.smallFontHPx) / 2);
    _display->print(items[i]);
  }
  if (scrolls) {
    // Scroll bar: 1 px track, 2 px thumb, right edge of the item area.
    const int trackTop = MENU_TOP - _cfg.rowCapPx, trackH = MENU_ROWS * MENU_PITCH;
    const int thumbH = trackH * MENU_ROWS / count;
    const int thumbY = trackTop + (trackH - thumbH) * _menuTop / (count - MENU_ROWS);
    _display->drawFastVLine(_cfg.widthPx - 1, trackTop, trackH, SH110X_WHITE);
    _display->fillRect(_cfg.widthPx - 2, thumbY, 2, thumbH, SH110X_WHITE);
  }
  _display->setTextColor(SH110X_WHITE);
  _display->display();
}

void drawPixelGrid(const uint8_t *grid, int cols, int rows, int cellPx) {
  if (!_present || !grid || cols <= 0 || rows <= 0 || cellPx <= 0) return;
  _statusMode = true;

  _display->clearDisplay();
  for (int y = 0; y < rows; y++) {
    for (int x = 0; x < cols; x++) {
      if (grid[y * cols + x]) {
        _display->fillRect(x * cellPx, y * cellPx, cellPx - 1, cellPx - 1, SH110X_WHITE);
      }
    }
  }
  _display->display();
}

void drawLevelMeter(const char *label, uint8_t pct) {
  if (!_present) return;
  _statusMode = true;
  if (pct > 100) pct = 100;

  _display->clearDisplay();
  _display->setFont(&OledSans7pt7b);
  _display->setTextColor(SH110X_WHITE);
  _display->setTextWrap(false);

  _display->setCursor(0, 16);
  _display->print(label);

  char pctBuf[8];
  snprintf(pctBuf, sizeof(pctBuf), "%u%%", pct);
  _display->setFont(&OledSansBold7pt7b);
  _display->setCursor(0, 40);
  _display->print(pctBuf);

  const int barY = 52, barH = 10;
  _display->drawRect(0, barY, _cfg.widthPx, barH, SH110X_WHITE);
  int fill = (int)((uint32_t)pct * (_cfg.widthPx - 2) / 100);
  if (fill > 0) _display->fillRect(1, barY + 1, fill, barH - 2, SH110X_WHITE);

  _display->display();
}

static void _fmtMmSs(char *buf, size_t bufSize, uint32_t totalSec) {
  snprintf(buf, bufSize, "%lu:%02lu", (unsigned long)(totalSec / 60), (unsigned long)(totalSec % 60));
}

void drawTimeMeter(const char *label, uint32_t posSec, uint32_t durationSec) {
  if (!_present) return;
  _statusMode = true;
  if (durationSec > 0 && posSec > durationSec) posSec = durationSec;

  _display->clearDisplay();
  _display->setFont(&OledSans7pt7b);
  _display->setTextColor(SH110X_WHITE);
  _display->setTextWrap(false);

  _display->setCursor(0, 16);
  _display->print(label);

  char posBuf[16], durBuf[16], line[40];
  _fmtMmSs(posBuf, sizeof(posBuf), posSec);
  _fmtMmSs(durBuf, sizeof(durBuf), durationSec);
  snprintf(line, sizeof(line), "%s / %s", posBuf, durBuf);
  _display->setFont(&OledSansBold7pt7b);
  _display->setCursor(0, 40);
  _display->print(line);

  const int barY2 = 52, barH2 = 10;
  _display->drawRect(0, barY2, _cfg.widthPx, barH2, SH110X_WHITE);
  if (durationSec > 0) {
    int fill = (int)((uint64_t)posSec * (_cfg.widthPx - 2) / durationSec);
    if (fill > 0) _display->fillRect(1, barY2 + 1, fill, barH2 - 2, SH110X_WHITE);
  }

  _display->display();
}

void drawText(const char *line1, const char *line2) {
  if (!_present) return;
  _statusMode = true;

  // v1.6.0: UTF-8 (ASCII renders exactly as before)
  _display->clearDisplay();
  _drawLine(0, _cfg.widthPx, 22, line1, FACE_REGULAR, SH110X_WHITE);   // v1.7.0: RTL right-aligned
  if (line2) _drawLine(0, _cfg.widthPx, 46, line2, FACE_REGULAR, SH110X_WHITE);
  _display->display();
}

void drawProgress(const char *verb, const char *title, int pct) {
  if (!_present) return;
  _statusMode = true;

  // v1.6.0: UTF-8; the title is cut at a character boundary before "..."
  _display->clearDisplay();
  _drawLine(0, _cfg.widthPx, 14, verb, FACE_REGULAR, SH110X_WHITE);

  char buf[192];
  oledUtf8TruncateToWidth(buf, sizeof(buf), title ? title : "", _cfg.widthPx, false, "...");
  _drawLine(0, _cfg.widthPx, 36, buf, FACE_REGULAR, SH110X_WHITE);   // v1.7.0: RTL right-aligned

  char pctBuf[8];
  snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct < 0 ? 0 : pct);
  _drawUtf8(0, 58, pctBuf, FACE_REGULAR, SH110X_WHITE);

  _display->display();
}

static void _smallLine(int y, const char *text) {
  if (!text) return;
  _display->setCursor(0, y);
  _display->print(text);
}

void drawKeyValueScreen(const char *line1, const char *label1, const char *value1,
                         const char *label2, const char *value2) {
  if (!_present) return;
  _statusMode = true;

  _display->clearDisplay();
  _display->setFont(nullptr);
  _display->setTextSize(1);
  _display->setTextColor(SH110X_WHITE);
  _display->setTextWrap(false);

  _smallLine(0,  line1);
  _smallLine(16, label1);
  _smallLine(26, value1);
  _smallLine(42, label2);
  _smallLine(52, value2);

  _display->display();
}

// ── v1.4.0: drawLines ───────────────────────────────────────────────────────
static const GFXfont *_gfxFont(OledFont f) {
  switch (f) {
    case OLED_FONT_SANS:      return &OledSans7pt7b;
    case OLED_FONT_SANS_BOLD: return &OledSansBold7pt7b;
    default:                  return nullptr;   // built-in 6x8
  }
}

static const int SMALL_BOLD_PITCH = 7;

// v1.5.0: OLED_FONT_LARGE is the built-in font scaled 2x.
static uint8_t _textSize(OledFont f) { return f == OLED_FONT_LARGE ? 2 : 1; }

// Bounding box of `text` in `font` relative to a cursor at (0, 0): x1/y1 is
// its top-left (y1 < 0 for GFX fonts, whose cursor is the baseline).
static void _lineBounds(const char *text, OledFont font, int16_t *x1, int16_t *y1,
                        uint16_t *w, uint16_t *h) {
  *x1 = *y1 = 0; *w = *h = 0;
  if (!text || !*text) return;
  if (font == OLED_FONT_SMALL_BOLD) {   // 7 px pitch, 6 px ink per glyph
    *w = (uint16_t)(strlen(text) * SMALL_BOLD_PITCH - 1);
    *h = 8;
    return;
  }
  _display->setFont(_gfxFont(font));
  _display->setTextSize(_textSize(font));
  _display->setTextWrap(false);
  _display->getTextBounds(text, 0, 0, x1, y1, w, h);
}

int oledTextWidthPx(const char *text, OledFont font) {
  if (!_present) return -1;
  int16_t x1, y1; uint16_t w, h;
  _lineBounds(text, font, &x1, &y1, &w, &h);
  return (int)w;
}

bool drawLines(const OledTextLine *lines, int count) {
  if (!_present || !lines) return false;
  if (count > OLED_MAX_LINES) count = OLED_MAX_LINES;
  _statusMode = true;

  int16_t x1[OLED_MAX_LINES], y1[OLED_MAX_LINES];
  uint16_t w[OLED_MAX_LINES];
  int heights[OLED_MAX_LINES], tops[OLED_MAX_LINES];
  bool fits = true;
  for (int i = 0; i < count; i++) {
    uint16_t h;
    _lineBounds(lines[i].text, lines[i].font, &x1[i], &y1[i], &w[i], &h);
    heights[i] = h;
    if ((int)w[i] > _cfg.widthPx) fits = false;
  }
  if (!oledStackLines(heights, count, _cfg.heightPx, tops)) fits = false;

  _display->clearDisplay();
  _display->setTextColor(SH110X_WHITE);
  for (int i = 0; i < count; i++) {
    if (!lines[i].text || !*lines[i].text) continue;
    _display->setFont(_gfxFont(lines[i].font));
    _display->setTextSize(_textSize(lines[i].font));
    _display->setTextWrap(false);
    int x = lines[i].center ? (_cfg.widthPx - (int)w[i]) / 2 : 0;
    if (x < 0) x = 0;
    // cursor so that the bounding box lands at (x, tops[i])
    if (lines[i].font == OLED_FONT_SMALL_BOLD) {
      for (const char *p = lines[i].text; *p; p++, x += SMALL_BOLD_PITCH) {
        _display->drawChar(x,     tops[i], *p, SH110X_WHITE, SH110X_WHITE, 1);
        _display->drawChar(x + 1, tops[i], *p, SH110X_WHITE, SH110X_WHITE, 1);
      }
      continue;
    }
    _display->setCursor(x - x1[i], tops[i] - y1[i]);
    _display->print(lines[i].text);
  }
  _display->setFont(nullptr);
  _display->setTextSize(1);   // v1.5.0: OLED_FONT_LARGE must not leak into later screens
  _display->display();
  return fits;
}

// The QRCode library never checks capacity — qrcode_initText returns 0 even
// when the payload overflows, silently emitting an undecodable code. Verify
// up front (same table/logic as the original TaleLight implementation).
static bool _qrFits(const char *text, uint8_t version) {
  static const uint16_t RAW_MODULES[] = {208, 359, 567, 807};   // V1..V4
  static const uint8_t  ECC_LOW_CW[]  = {  7,  10,  15,  20};
  if (version < 1 || version > 4) return false;

  const char *ALNUM = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
  size_t n = strlen(text);
  bool alnum = true;
  for (size_t i = 0; i < n; i++) if (!strchr(ALNUM, text[i])) { alnum = false; break; }

  uint32_t bits = alnum ? 4 + 9 + (n / 2) * 11 + ((n % 2) ? 6 : 0)
                        : 4 + 8 + n * 8;
  uint32_t cap  = (RAW_MODULES[version - 1] / 8 - ECC_LOW_CW[version - 1]) * 8;
  return bits <= cap;
}

bool drawQR(const char *text, uint8_t qrVersion) {
  if (!_present) return false;

  if (!_qrFits(text, qrVersion)) return false;

  QRCode qr;
  uint8_t qrData[qrcode_getBufferSize(qrVersion)];
  if (qrcode_initText(&qr, qrData, qrVersion, ECC_LOW, text) != 0) return false;
  _statusMode = true;

  _display->clearDisplay();
  _display->fillRect(0, 0, _cfg.widthPx, _cfg.heightPx, SH110X_WHITE);

  const int scale = 2;
  int ox = (_cfg.widthPx  - qr.size * scale) / 2;
  int oy = (_cfg.heightPx - qr.size * scale) / 2;
  for (int y = 0; y < qr.size; y++) {
    for (int x = 0; x < qr.size; x++) {
      if (qrcode_getModule(&qr, x, y)) {
        _display->fillRect(ox + x * scale, oy + y * scale, scale, scale, SH110X_BLACK);
      }
    }
  }
  _display->display();
  return true;
}

#endif  // ARDUINO || OLED_RENDER_HARNESS
