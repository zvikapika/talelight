#pragma once

// common_oled_util — generic, screen-agnostic OLED display library, built on
// Adafruit_SH110X + Adafruit_GFX. Extracted from TaleLight's TaleLight-shaped
// oled_util.cpp: same underlying capabilities (scrolling overflow text, list
// windowing/highlighting, QR rendering, modal menus), redesigned around
// GENERIC primitives instead of "track"/"story"-shaped screens, so a
// different product (e.g. MyFirstJukebox) can reuse it for its own UI without
// forking the source.
//
// Every size/timing/pin tunable arrives through OledConfig, passed once to
// setupOled() — mirrors the AudioConfig/DebugConsoleConfig pattern used by
// common_audio_util / common_debug_util. No product constants.h assumptions.
//
// Pure windowing/scroll/truncation math (the parts that don't need real
// hardware) lives in oled_logic.h/.cpp and is unit tested under
// test/test_oled_logic via the native PlatformIO env.

#include <Arduino.h>
#include <stdint.h>

// ── Setup configuration ─────────────────────────────────────────────────────
struct OledConfig {
  // I2C bus (uses the default TwoWire unless wireInstance is set)
  int      sdaPin       = -1;    // -1 = don't call Wire.begin() with pins (caller already did)
  int      sclPin       = -1;
  uint8_t  i2cAddr      = 0x3C;
  int      resetPin     = -1;    // -1 = no dedicated reset pin (most SH110x boards)

  int      widthPx      = 128;
  int      heightPx     = 64;

  // Row geometry for list/menu rendering (7pt-class font metrics). Callers
  // porting from TaleLight's fixed OLED_ROW_CAP_PX/OLED_ROW_PAD_PX pass the
  // same numbers here instead of relying on a #define.
  int      rowCapPx     = 10;    // font cap height
  int      rowPadPx     = 4;     // vertical padding per row (pitch = cap+pad)
  int      smallFontHPx = 8;     // built-in 6x8 font cell height (menu items)

  // Scroll/marquee timing for drawList()'s selected-row text. Caller-supplied
  // instead of TaleLight's SCROLL_LINGER_MS/STEP_MS/STEP_PX #defines, so a
  // different product can tune (or disable, via lingerMs=UINT32_MAX) its own
  // feel without touching library source.
  uint32_t scrollLingerMs = 1000;
  uint32_t scrollStepMs   = 40;
  int      scrollStepPx   = 2;
  int      scrollGapPx    = 24;  // gap before the marquee's repeated copy

  int      visibleRows    = 4;   // rows shown at once in drawList()

  // v1.8.0: tall rows for Arabic. A drawList() whose rows include Arabic
  // text (oledArabicHas()) draws ALL its rows tallRowPitchPx high (the
  // 7.5pt Arabic glyphs span 20 rows: 13 above the baseline row, 6 below),
  // tallVisibleRows at a time, baseline tallRowBaselinePx below the row's
  // top; the progress bar shrinks to 3 px. The caller can keep passing its
  // usual window (e.g. 4 rows): the list shows the selected row's part of
  // it. 0 = off (Arabic in the normal rows, clipped).
  int      tallRowPitchPx    = 20;
  int      tallRowBaselinePx = 13;
  int      tallVisibleRows   = 3;

  // v1.3.0: draw everything rotated 180 degrees (some panels are mounted /
  // shipped upside down). Applied inside setupOled() right after the panel
  // init, before anything is drawn; change it later with oledSetRotate180().
  bool     rotate180      = false;
};

void setupOled(const OledConfig &cfg);

// v1.3.0: 180-degree rotation (Adafruit_GFX setRotation(2): every primitive
// below goes through GFX drawPixel, so lists, menus, QR codes, meters and
// pixel grids are all rotated; the width/height do not change). Takes effect
// for the NEXT draw -- the caller redraws its current screen. Before
// setupOled() (or with no panel) it only records the value, which
// setupOled() then ignores in favour of its cfg.rotate180.
void oledSetRotate180(bool on);
bool oledRotate180();

// ── Power state ──────────────────────────────────────────────────────────────
void oledOn();
void oledOff();
bool oledIsOn();

// ── Generic list view ────────────────────────────────────────────────────────
// One row of a generic selectable/scrollable list. `bold` replaces
// TaleLight's track-specific "unplayed" flag with a neutral emphasis flag —
// callers decide what bold means (unplayed track, unread message, whatever).
struct OledListRow {
  const char *label;      // primary text
  const char *subtext;    // secondary text appended as "label - subtext" when
                           // the selected row scrolls (nullptr = label only);
                           // TaleLight used this for its dateStr.
  bool        bold;       // true -> emphasis font
};

// Generic scrollable/selectable list — TaleLight's oledShowList() with
// "track" genericized to "row". Windowing to OledConfig::visibleRows and the
// selected row's marquee-on-overflow behaviour are handled internally (see
// oled_logic.h for the extracted pure math). `progress01` draws an optional
// bottom progress bar (0..1); pass a negative value to omit it entirely
// (TaleLight always drew one — MyFirstJukebox's list screens may not need it).
void drawList(const OledListRow *rows, int count, int selected, float progress01);

// Re-render for scroll animation / live progress bar updates. Call every
// loop iteration while a list is showing.
void oledTick(float progress01);

// ── Status / text screens ────────────────────────────────────────────────────
// Free-form 1-2 line status message (TaleLight's oledStatus).
void drawText(const char *line1, const char *line2 = nullptr);

// 3-line progress screen: title (truncated with an ellipsis to fit) + a
// caller-labelled second line + percent. TaleLight's oledDownload()
// genericized: `verb` replaces the hardcoded "Downloading" so callers can
// reuse this for e.g. "Erasing", "Updating", etc.
void drawProgress(const char *verb, const char *title, int pct);

// Small-font key/value screen (TaleLight's oledShowSetup, genericized past
// "WiFi setup" wording -- callers supply their own line1/label/value/label2).
// Renders up to 4 lines with the built-in 6x8 font.
void drawKeyValueScreen(const char *line1, const char *label1, const char *value1,
                         const char *label2 = nullptr, const char *value2 = nullptr);

// v1.4.0: full-screen stack of text lines, each in its own font and either
// left-aligned or centered. Vertically the lines' bounding boxes (the actual
// text in that font: built-in 6x8 cells, or the GFX glyph extents) are
// stacked with the spare height spread evenly above, between and below them
// (oledStackLines()). Returns false -- and still draws -- when a line is
// wider than the screen or the lines don't fit vertically, so a caller (or a
// render test) can tell the screen clipped. At most OLED_MAX_LINES lines.
enum OledFont : uint8_t {
  OLED_FONT_SMALL     = 0,   // built-in fixed 6x8 (drawMenu/drawKeyValueScreen)
  OLED_FONT_SANS      = 1,   // 7pt proportional (lists, drawText)
  OLED_FONT_SANS_BOLD = 2,   // 7pt proportional bold (meters, unplayed rows)
  OLED_FONT_SMALL_BOLD = 3,  // built-in 6x8 struck twice (1 px apart) on a 7 px
                             // pitch: bold, and narrower than the 7pt fonts
  OLED_FONT_LARGE     = 4,   // v1.5.0: built-in 6x8 at text size 2 (12x16
                             // cells, 2 px strokes): 10 chars per 128 px
};
struct OledTextLine {
  const char *text;          // nullptr / "" = an empty line of height 0
  OledFont    font;
  bool        center;
};
static const int OLED_MAX_LINES = 8;
bool drawLines(const OledTextLine *lines, int count);

// v1.4.0: width in pixels of `text` in `font` (its bounding box, as used by
// drawLines()); -1 without a panel.
int oledTextWidthPx(const char *text, OledFont font);

// ── v1.6.0: UTF-8 text ──────────────────────────────────────────────────────
// drawList() rows, the drawMenu() title, drawText() and drawProgress() take
// UTF-8 and draw it in the 7pt faces: ASCII + Latin-1 (the glyphs that
// shipped before, pixel-identical), Latin Extended-A, Romanian S/T comma,
// Greek, Cyrillic and typographic punctuation (‘ ’ ‚ “ ” „ – — … • € ™ ...).
// Any other codepoint (v1.6.0: Hebrew -- drawn since v1.7.0; Arabic, CJK, emoji, malformed bytes) draws as
// a hollow 5x10 box. Widths, the marquee and truncation work per character
// and never split a multi-byte sequence. drawLines(), the menu ITEMS,
// drawKeyValueScreen() and the meters still take ASCII (built-in / GFX
// print). Callers should pass titles through oledUtf8Clean() (oled_text.h)
// once, when they load them.
#include "oled_text.h"

// Pen advance in pixels of UTF-8 `text` in the 7pt regular / bold face
// (missing glyphs count as the box). Works without a panel.
int oledUtf8WidthPx(const char *text, bool bold);

// How many characters of UTF-8 `text` the 7pt face has no glyph for (they
// draw as the box). Works without a panel.
int oledUtf8MissingGlyphs(const char *text, bool bold);

// oledTruncateToWidth() measured with that face: copies `src` to dst, cut
// at a character boundary + `ellipsis` if it is wider than maxWidthPx.
size_t oledUtf8TruncateToWidth(char *dst, size_t dstSize, const char *src, int maxWidthPx,
                               bool bold, const char *ellipsis);

// ── v1.7.0: Hebrew / right-to-left ──────────────────────────────────────────
// The 7pt faces draw the Hebrew letters (incl. final forms), maqaf, geresh
// and gershayim; oledUtf8Clean() strips niqqud. drawList() rows, the
// marquee, the drawMenu() title, drawText() and drawProgress() run each line
// through the minimal bidi in oled_bidi.h: a line whose first strong
// character is right-to-left is drawn right-aligned in visual order (Latin
// words and numbers inside it keep their order, brackets mirror), its
// marquee moves to the right, and oledUtf8TruncateToWidth()'s ellipsis ends
// up on its left. Lines without a right-to-left character draw exactly as
// in v1.6.0. Bidi controls (LRM/RLM, LRI/RLI/FSI/PDI ...) are zero-width;
// a caller can wrap a part that must read left to right as one unit (e.g. a
// date after a Hebrew title) in LRI ... PDI. Menu items, drawLines() and the
// meters stay ASCII / left-to-right.
#include "oled_bidi.h"

// ── v1.8.0: Arabic ──────────────────────────────────────────────────────────
// The same draw paths take Arabic: each line is SHAPED on the device
// (oled_arabic.h: isolated / final / initial / medial forms per Unicode
// ArabicShaping, lam-alef ligatures, harakat and tatweel dropped, ZWNJ /
// ZWJ honoured), then reordered by the bidi (Arabic is right to left; Latin
// and digits inside keep their order) and drawn from Noto Sans Arabic 7.5pt
// glyphs (fonts/OledArabic*7p5ptExt.h, regular + bold): U+0621-064A, the
// Persian letters پ چ ژ ک گ ی, Arabic-Indic and Persian digits, ، ؛ ؟ ٪ ٫ ٬.
// A list with an Arabic row uses the tall rows (OledConfig::tallRow*), a
// menu with an Arabic title a taller title band and 3 item rows. Text
// without Arabic draws exactly as in v1.7.0.
#include "oled_arabic.h"

// ── QR ────────────────────────────────────────────────────────────────────────
// QR code of `text` (dark modules on a lit background, centered). `qrVersion`
// (1-4 supported, matching the original's _qrFits table) replaces the
// hardcoded QR_VERSION constant. Returns false if the text doesn't fit.
bool drawQR(const char *text, uint8_t qrVersion = 3);

// ── Generic modal menu ───────────────────────────────────────────────────────
// Small-font title + up to 4 selectable items, inverse-highlighted selection
// — TaleLight's oledShowMenu() with "track menu" genericized to any modal
// menu (a caller-supplied title + item labels, no track-specific semantics
// baked in). v1.3.0: more than 4 items scroll (a 4-row window that follows
// the selection, oledListWindowTop(), plus a thin scroll bar at the right
// edge); 4 or fewer draw exactly as before.
void drawMenu(const char *title, const char *const *items, int count, int selected);

// ── Generic pixel grid (cellular automaton / bitmap) ────────────────────────
// Renders a `cols` x `rows` binary grid, each cell a `cellPx`-sized filled
// square (with a 1px gap so cells stay visually distinct), scaled to fit
// the screen. `grid` is row-major, one byte per cell (nonzero = lit).
// No caller-specific semantics -- suitable for Conway's Game of Life, a
// bitmap sprite, a VU-meter grid, etc. Full-screen: sets _statusMode like
// every other non-list screen here, so drawList()'s selection state isn't
// clobbered when this stops being drawn.
void drawPixelGrid(const uint8_t *grid, int cols, int rows, int cellPx);

// ── Generic level meter (volume / brightness / any 0-100% readout) ─────────
// Full-screen: a label, a large numeric percent readout, and a filled
// horizontal bar underneath. Caller decides when to show this vs. whatever
// else occupies the screen (e.g. only while a knob is actively being
// turned) -- this just draws unconditionally on every call.
void drawLevelMeter(const char *label, uint8_t pct);

// ── Generic time-based meter (seek position / playback duration, etc.) ─────
// Full-screen: a label, a bold "MM:SS / MM:SS" readout, and a filled
// horizontal bar underneath (posSec/durationSec). durationSec == 0 draws an
// empty bar rather than dividing by zero. Caller decides when to show this
// (e.g. only while jogging/seeking is active) -- draws unconditionally.
void drawTimeMeter(const char *label, uint32_t posSec, uint32_t durationSec);
