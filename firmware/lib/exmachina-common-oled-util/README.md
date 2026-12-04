> **Vendored copy** of `exmachina-common-oled-util` 1.8.0 (the version TaleLight FW 3.7.57 pins). In this repo PlatformIO finds it in `firmware/lib/`; the upstream repository and the `git@github.com:...` lines below are private, you don't need them. Licence: PolyForm Noncommercial 1.0.0 (see ../../../LICENSES.md).

# exmachina-common-oled-util

Generic, screen-agnostic OLED display library for Exmachina products, built
on **Adafruit_SH110X** (SH1106 controller) + **Adafruit_GFX**. Extracted from
TaleLight's original `oled_util.cpp`, but redesigned around generic display
primitives instead of TaleLight-shaped screens ("track browser", specific
scroll-timing constants, etc.) — everything sizing/timing-related is passed
in via `OledConfig` so a different product's UI (e.g. MyFirstJukebox, an RFID
music player) can reuse this without forking the source.

## Design

The original TaleLight file mixed two very different kinds of code:

1. **Hardware drawing** — SH1106 init, Adafruit_GFX calls, QR rendering. Not
   unit-testable without real hardware.
2. **Pure math** — list windowing (which rows are visible given a selection),
   marquee scroll timing (when/how far the selected row's text has scrolled),
   and title truncation-with-ellipsis. All genuinely pure functions of their
   inputs, with zero hardware dependency.

This library keeps that split explicit:

- `oled_logic.h` / `oled_logic.cpp` — the pure math, unit tested under
  `test/test_oled_logic` via PlatformIO's native env (`pio test -e native`).
- `common_oled_util.h` / `.cpp` — the hardware-facing API, built on top of
  the pure logic functions above.

## API

```cpp
#include "common_oled_util.h"

OledConfig cfg;
cfg.sdaPin = I2C_SDA_PIN;
cfg.sclPin = I2C_SCL_PIN;
cfg.visibleRows = 4;
cfg.scrollLingerMs = 1000;
setupOled(cfg);

// Power state
oledOn(); oledOff(); oledIsOn();

// v1.3.0: 180-degree rotation (upside-down panels). cfg.rotate180 = true
// before setupOled() applies it before the first draw; at runtime:
oledSetRotate180(true);   // next draw is rotated -- redraw the current screen
oledRotate180();          // -> true

// Generic scrollable/selectable list (was TaleLight's track browser)
OledListRow rows[3] = {
  { "First item",  "12:00", /*bold=*/true },
  { "Second item", "13:30", false },
  { "Third item",  nullptr, false },
};
drawList(rows, 3, /*selected=*/0, /*progress01=*/0.4f);
oledTick(0.4f);   // call every loop iteration while the list is showing

// v1.4.0: a stack of lines, each in its own font, centered or left; the
// spare height is spread evenly (oledStackLines()). false = a line clipped.
OledTextLine lines[] = {
  { "Activate this",     OLED_FONT_SMALL,      true },
  { "Use Code: 7KQ2-M9", OLED_FONT_SMALL_BOLD, true },   // 6x8 struck twice, 7 px pitch
};
bool fits = drawLines(lines, 2);
int w = oledTextWidthPx("Use Code: 7KQ2-M9", OLED_FONT_SANS_BOLD);   // 133 px: too wide

// Status / progress
drawText("Connecting", "to WiFi...");
drawProgress("Downloading", "My Very Long Track Title.mp3", 47);
drawKeyValueScreen("WiFi setup needed", "Join hotspot:", "MyDeviceAP-abc123",
                    "Password:", "12345678");

// QR + modal menu
drawQR("https://example.com/d/abc123");
const char* items[] = { "Mark as played", "Pin", "Show QR", "Return" };
drawMenu("My Track", items, 4, /*selected=*/0);
```

See `common_oled_util.h` for the full API and per-function comments on what
generic capability each one provides.

## Not carried over from TaleLight

- "Track"/"story" naming — genericized to `OledListRow` (label/subtext/bold).
- Hardcoded `SCROLL_LINGER_MS`/`SCROLL_STEP_MS`/`SCROLL_STEP_PX` — now
  `OledConfig` fields, since a different product's UI may want different
  scroll feel (or none at all).
- Hardcoded `VISIBLE_ROWS` / row-pitch pixel constants — now `OledConfig`
  fields (`visibleRows`, `rowCapPx`, `rowPadPx`).
- `QR_VERSION` constant — now a `drawQR()` parameter (default 3, same as
  TaleLight used, but callers with a shorter payload can use 1-2 instead).

## Testing

```
pio test -e native
```

Runs the pure-logic unit tests (test_oled_logic: 19, test_oled_text: 11 -- v1.6.0 UTF-8 decode / clean / boundary-safe copy and truncation; test_oled_bidi: 8 -- v1.7.0 bidi corpus, classes, isolates, Hebrew clean; test_oled_arabic: 7 -- v1.8.0 shaping corpus vs arabic-reshaper + python-bidi, joining types, lam-alef, ZWNJ/ZWJ/tatweel, capacity, Arabic clean) -- originally 14 covering list-windowing edge cases (selection
at either edge, list shorter than the visible window, empty list), scroll
timing (linger, per-step advance, wrap-around, zero-step no-op), and
width-based truncation (fits as-is, needs an ellipsis, tiny destination
buffer).

Hardware-drawing code itself is not unit tested (requires real SH1106
hardware) — verified instead via a real consumer's `esp32dev` build (see
exmachina-talelight-nextgen).

## Versioning

Tagged releases (`vX.Y.Z`), consumed by other repos via PlatformIO's
git-based `lib_deps` pinned to a tag:

```ini
lib_deps =
    git@github.com:zvikapika/exmachina-common-oled-util.git#v1.0.0
```

- v1.1.0: drawPixelGrid(), drawLevelMeter()
- v1.2.0: drawTimeMeter()
- v1.3.0: OledConfig::rotate180, oledSetRotate180() / oledRotate180()
  (Adafruit_GFX setRotation(2)); drawMenu() scrolls when given > 4 items
- v1.3.1: library.json lists Adafruit GFX ^1.11.9 BEFORE Adafruit SH110X. SH110X
  declares GFX with no version, so a fresh resolve that installs SH110X first
  also pulls GFX 2.0.0 next to 1.13.0 (two copies, the build may pick 2.0.0).
  GFX first = SH110X's "any version" is satisfied by the 1.x copy.
- v1.4.0: drawLines() (OledTextLine: text + OledFont + center; up to
  OLED_MAX_LINES), OLED_FONT_SMALL_BOLD, oledTextWidthPx(), and the pure
  oledStackLines() vertical layout (native-tested). Additive.
- v1.5.0: OLED_FONT_LARGE (built-in 6x8 at text size 2: 12x16 cells, 10
  chars per 128 px) for drawLines()/oledTextWidthPx(); drawLines() leaves the
  text size at 1. Additive.
- v1.6.0: UTF-8 text. drawList() rows (and the marquee), the drawMenu() title,
  drawText() and drawProgress() decode UTF-8 and draw ASCII + Latin-1 (the
  shipped glyphs, pixel-identical), Latin Extended-A, Romanian Ș ș Ț ț,
  Greek, Cyrillic (+ Ґ ґ) and typographic punctuation (‘ ’ ‚ “ ” „ – — … •
  € ™ ‹ › † ‡ ‰) in the 7pt faces; any other codepoint (Hebrew, Arabic, CJK,
  emoji, malformed bytes) draws as a hollow 5x10 box. Widths, the marquee and
  truncation work per character and never split a multi-byte sequence. The
  glyphs above U+00FF live in `fonts/*Ext.h` (`OledExtFont`: GFXglyph array +
  codepoint range table, `oled_font_ext.h`), generated by
  `tools/gen_utf8_fonts.py` from GNU FreeFont 20120503 FreeSans / FreeSansBold
  at 7pt / 141 dpi (an Adafruit fontconvert port; same source as the 0x20-0xFF
  glyphs). New pure helpers in `oled_text.h` (native-tested,
  test/test_oled_text): `oledUtf8Next/Encode/Length/Floor/Copy` and
  `oledUtf8Clean()` (composes base + combining mark from the font set, drops
  invisible/control characters, malformed -> U+FFFD). New:
  `oledUtf8WidthPx()`, `oledUtf8MissingGlyphs()`, `oledUtf8TruncateToWidth()`;
  `oledTruncateToWidth()` now cuts at character boundaries. Behaviour
  changes: callers must pass UTF-8 (a raw Latin-1 byte >= 0x80 now draws as
  the box); the drawMenu() title uses the 7pt regular face (baseline 12,
  truncated with "...", rule moved from row 15 to 16) instead of the CP437
  6x8 font. common_oled_util.cpp compiles to nothing off Arduino, so a
  native test env can take the library for oled_logic/oled_text. Flash:
  ~10.9 KB fonts + ~1.2 KB composition table.
- v1.7.0: Hebrew, right to left. The 7pt faces gain the 22 letters + 5 final
  forms (U+05D0-05EA), maqaf, paseq, sof pasuq, the Yiddish digraphs and
  geresh / gershayim (regenerated with the same tool; every v1.6.0 glyph is
  byte-identical). `oledUtf8Clean()` strips niqqud / cantillation
  (U+0591-05C7 except maqaf/paseq/sof pasuq/nun hafukha) and maps Hebrew
  presentation forms (U+FB1D-FB4E) to the plain letter. New pure
  `oled_bidi.h` (native-tested, test/test_oled_bidi: a 55-string corpus
  checked against python-bidi 0.6.12 for order and 0.4.2 for mirroring): a
  minimal UAX #9 -- paragraph direction from the first strong character,
  isolates LRI/RLI/FSI..PDI, W1-W7, N1-N2, I1-I2, L1, L2, L4 mirroring; no
  explicit embeddings, no shaping. drawList() rows, the marquee, the
  drawMenu() title, drawText() and drawProgress() draw each line in visual
  order: a right-to-left line is right-aligned (list rows: to the 10 px
  gutter, now on the right), the marquee moves it to the right, and a
  truncation's "..." lands on its left (`oledBidiCloseIsolates()` keeps it
  outside an LTR isolate the cut opened). Bidi controls (LRM/RLM/ALM,
  LRE..RLO, LRI..PDI) are zero-width and drawn as nothing. Text with no
  right-to-left character takes the v1.6.0 path unchanged (TaleLight's
  render harness: 77/77 LTR frames byte-identical). Arabic letters are
  classified (AL/AN) but still draw as boxes. Costs (TaleLight esp32dev):
  +5.4 KB app image (text +4.1 KB, fonts/rodata +1.2 KB), +1.9 KB static RAM
  (bidi scratch 1.4 KB + two 192 B line
  buffers + the consumer's longer row labels).
- v1.8.0: Arabic. New pure `oled_arabic.h` (native-tested, test/test_oled_arabic:
  a 40-string corpus matching arabic-reshaper for the shaping and python-bidi
  0.4.2 for the visual order): on-device shaping to Unicode Presentation Forms
  -- isolated / final / initial / medial per the joining types of Unicode
  ArabicShaping.txt (R / D / U; marks transparent), the four lam-alef
  ligatures, harakat and Quranic marks dropped, tatweel ignored, ZWNJ breaks
  and ZWJ forces a join. Covered: U+0621-063A, U+0641-064A, the Persian
  letters peh, tcheh, jeh, keheh, gaf, Farsi yeh; Arabic-Indic and Persian
  digits, Arabic comma / semicolon / question mark, percent and decimal /
  thousands separators. Glyphs: Noto Sans Arabic (OFL 1.1) regular + bold at
  7.5pt / 141 dpi, FreeType mono (as the 7pt faces), every contextual form
  taken from the font's own OpenType shaping (HarfBuzz) and keyed by its
  presentation-form codepoint, the joining stroke on the baseline row run to
  the pen edges so glyphs at integer advances always connect
  (`tools/gen_arabic_font.py` -> `fonts/OledArabic*7p5ptExt.h`,
  `oled_arabic_table.h`; 175 glyphs per face, ~3.1 / 3.6 KB). 7.5pt is the
  largest size whose tallest glyphs (alef + hamza above, yeh's tail: 13 rows
  above the baseline row, 6 below) fit a 20 px row; at 8pt they span 23 rows.
  Lines are shaped before the bidi; widths, truncation and the marquee use the
  shaped text. drawList() with any Arabic row draws the whole list in tall rows
  (`OledConfig::tallRowPitchPx` 20 / `tallRowBaselinePx` 13 /
  `tallVisibleRows` 3, a 3 px progress bar); drawMenu() with an Arabic title
  uses a taller title band (baseline 14, rule on row 21) and 3 item rows.
  `oledUtf8Clean()` keeps ZWNJ / ZWJ (zero-width, drawn as nothing), composes
  alef / waw / yeh + madda / hamza (NFD), drops the other Arabic marks.
  Without Arabic every screen draws exactly as v1.7.0 (TaleLight's render
  harness: 152/152 non-Arabic frames byte-identical). Costs (TaleLight
  esp32dev, vs v1.7.0): +9.3 KB app image (fonts + tables +7.7 KB rodata,
  code +1.5 KB), +1.2 KB static RAM (shaping scratch + 320 B line buffers).
