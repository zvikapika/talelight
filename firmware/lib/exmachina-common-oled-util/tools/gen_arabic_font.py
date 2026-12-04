#!/usr/bin/env python3
"""Generate the v1.8.0 Arabic glyph tables + the shaping table.

    uv run --with freetype-py --with uharfbuzz python tools/gen_arabic_font.py \
        <dir with NotoSansArabic-Regular.ttf + NotoSansArabic-Bold.ttf + ArabicShaping.txt> [pt]

Writes
    fonts/OledArabic7p5ptExt.h, fonts/OledArabicBold7p5ptExt.h   (OledExtFont, see oled_font_ext.h)
    oled_arabic_table.h                                       (joining types + contextual forms)

The device shapes Arabic itself (oled_arabic.cpp): every letter is replaced by
its contextual form -- isolated / final / initial / medial -- and lam + alef
by the lam-alef ligature, all as Unicode Arabic Presentation Forms
(U+FB50-FDFF, U+FE70-FEFF). The glyph table is keyed by those presentation
form codepoints. A font need not map them in its cmap: each form's glyph is
taken from the font's own OpenType shaping (HarfBuzz, with a ZWJ on the
joining side(s): ZWJ+b = final, b+ZWJ = initial, ZWJ+b+ZWJ = medial) and
rasterized by FreeType exactly like the 7pt faces (Adafruit fontconvert:
FT_LOAD_TARGET_MONO, mono render, 141 dpi, yOffset = 1 - bitmap_top).

Joining types come from the Unicode Character Database ArabicShaping.txt
(R = joins on its right side only, D = both sides, U = none); the form
codepoints from the presentation forms' <isolated>/<final>/<initial>/<medial>
compatibility decompositions (Python unicodedata).

Font: Noto Sans Arabic (hinted TTF, notofonts.github.io), SIL Open Font
License 1.1.
"""
import os
import sys
import unicodedata

import freetype
import uharfbuzz as hb

DPI = 141
# 7.5 pt: the tallest glyphs (alef + hamza above, yeh's tail) span 20 rows
# (13 above the baseline row, 6 below), exactly one 20 px tall list row; at
# 8 pt they span 23 and three rows no longer fit the 64 px panel.
PT = float(sys.argv[2]) if len(sys.argv) > 2 else 7.5
# Exploration knobs (the shipped tables use the defaults): FreeType mono
# (as the 7pt faces) or a thresholded grey render; the join fix below.
MODE = os.environ.get("AR_MODE", "mono")            # mono | gray
THRESHOLD = int(os.environ.get("AR_THRESHOLD", "96"))   # gray: coverage >= this (0-255) is lit
FIXJOIN = os.environ.get("AR_FIXJOIN", "1") == "1"
JOIN_ROW = 0   # the connecting stroke's row: the one on the baseline (GFX cursor y)

# Base letters: Arabic U+0621-063A, U+0641-064A (U+063B-063F are not Arabic
# letters; U+0640 tatweel is dropped by the shaper), plus the six Persian
# letters peh, tcheh, jeh, keheh, gaf, Farsi yeh.
LETTERS = (list(range(0x0621, 0x063B)) + list(range(0x0641, 0x064B))
           + [0x067E, 0x0686, 0x0698, 0x06A9, 0x06AF, 0x06CC])
# Non-joining: Arabic-Indic digits, Arabic percent / decimal / thousands
# separators, Extended (Persian) digits, Arabic comma, semicolon, question mark.
SYMBOLS = (list(range(0x0660, 0x066D)) + list(range(0x06F0, 0x06FA))
           + [0x060C, 0x061B, 0x061F])
ZWJ = 0x200D
LAM = 0x0644
ALEFS = (0x0622, 0x0623, 0x0625, 0x0627)   # alef madda / hamza above / hamza below / plain
FORMS = ("isolated", "final", "initial", "medial")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def joining_types(path):
    jt = {}
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if not line:
            continue
        f = [x.strip() for x in line.split(";")]
        jt[int(f[0], 16)] = f[2]
    return jt


def presentation_forms():
    """(base,) or (lam, alef) -> {form tag: presentation form codepoint}."""
    out = {}
    for cp in list(range(0xFB50, 0xFE00)) + list(range(0xFE70, 0xFF00)):
        d = unicodedata.decomposition(chr(cp))
        if not d.startswith("<"):
            continue
        tag, *parts = d.split()
        tag = tag.strip("<>")
        if tag not in FORMS:
            continue
        key = tuple(int(p, 16) for p in parts)
        out.setdefault(key, {}).setdefault(tag, cp)
    return out


class Raster:
    def __init__(self, ttf):
        self.ft = freetype.Face(ttf)
        self.ft.set_char_size(int(PT * 64), 0, DPI, 0)
        blob = hb.Blob.from_file_path(ttf)
        self.hbface = hb.Face(blob)
        self.hbfont = hb.Font(self.hbface)
        self.upem = self.hbface.upem
        self.ppem = PT * DPI / 72.0

    def shape(self, cps):
        buf = hb.Buffer()
        buf.add_codepoints(cps)
        buf.direction = "rtl"
        buf.script = "Arab"
        buf.language = "ar"
        hb.shape(self.hbfont, buf, {})
        return buf.glyph_infos, buf.glyph_positions

    def _raster(self, gid):
        """(set of lit (x, y) with y = 0 the row on the baseline, y < 0 above;
        pen-relative x), integer advance."""
        if MODE == "mono":
            self.ft.load_glyph(gid, freetype.FT_LOAD_TARGET_MONO)
            self.ft.glyph.render(freetype.FT_RENDER_MODE_MONO)
        else:
            self.ft.load_glyph(gid, freetype.FT_LOAD_TARGET_LIGHT)
            self.ft.glyph.render(freetype.FT_RENDER_MODE_NORMAL)
        g = self.ft.glyph
        bm = g.bitmap
        pix = set()
        for y in range(bm.rows):
            for x in range(bm.width):
                if MODE == "mono":
                    on = (bm.buffer[y * bm.pitch + (x >> 3)] >> (7 - (x & 7))) & 1
                else:
                    on = bm.buffer[y * bm.pitch + x] >= THRESHOLD
                if on:
                    pix.add((g.bitmap_left + x, 1 - g.bitmap_top + y))
        return pix, round(g.advance.x / 64)

    def glyph(self, cps, targets):
        """Bitmap of the glyph(s) of the clusters `targets` (indices into cps)
        when `cps` is shaped right to left, composed into ONE GFX glyph (the
        dots are separate mark glyphs in Noto Sans Arabic; lam-alef is two
        contextual glyphs). Pen advance = the sum of the base glyphs' own
        (rounded) advances; marks sit at HarfBuzz's offsets."""
        infos, pos = self.shape(cps)
        sel = [(i, p) for i, p in zip(infos, pos) if i.cluster in targets]
        if not sel or any(i.codepoint == 0 for i, _ in sel):
            return None
        k = self.ppem / self.upem
        pen = 0
        pix = set()
        for i, p in sel:
            gp, adv = self._raster(i.codepoint)
            dx, dy = round(p.x_offset * k), -round(p.y_offset * k)
            pix |= {(pen + dx + x, dy + y) for x, y in gp}
            if p.x_advance:
                pen += adv
        return dict(pix=pix, adv=pen, gids=[i.codepoint for i, _ in sel])


def context(base, form):
    if form == "isolated":
        return [base], {0}
    if form == "final":
        return [ZWJ, base], {1}
    if form == "initial":
        return [base, ZWJ], {0}
    return [ZWJ, base, ZWJ], {1}


def build(r, jt, pf):
    """codepoint -> glyph dict, plus the shaping table rows."""
    glyphs = {}
    table = []   # (base, joining type, iso, fin, ini, med)
    for b in LETTERS:
        t = jt.get(b, "U")
        forms = pf.get((b,), {})
        want = ["isolated"] + (["final"] if t in "RD" else []) + (["initial", "medial"] if t == "D" else [])
        row = [b, t, 0, 0, 0, 0]
        for f in want:
            cp = forms.get(f)
            if cp is None:
                raise SystemExit(f"no {f} presentation form for U+{b:04X}")
            cps, ti = context(b, f)
            g = r.glyph(cps, ti)
            if g is None:
                raise SystemExit(f"font has no glyph for U+{b:04X} {f}")
            g["joins"] = (f in ("final", "medial"), f in ("initial", "medial"))   # (right, left)
            glyphs[cp] = g
            row[2 + FORMS.index(f)] = cp
        table.append(row)
    lamalef = []
    for a in ALEFS:
        forms = pf[(LAM, a)]
        iso, fin = forms["isolated"], forms["final"]
        glyphs[iso] = r.glyph([LAM, a], {0, 1})
        glyphs[iso]["joins"] = (False, False)
        glyphs[fin] = r.glyph([ZWJ, LAM, a], {1, 2})
        glyphs[fin]["joins"] = (True, False)
        lamalef.append((a, iso, fin))
    for s in SYMBOLS:
        g = r.glyph([s], {0})
        if g is None:
            raise SystemExit(f"font has no glyph for U+{s:04X}")
        g["joins"] = (False, False)
        glyphs[s] = g
    if FIXJOIN:
        for g in glyphs.values():
            fix_joins(g)
    return glyphs, table, lamalef


def fix_joins(g):
    """Make a joining form's connecting stroke reach its pen edges, so that
    glyphs drawn side by side at integer advances always touch: the stroke
    sits on the baseline (row JOIN_ROW); the left join must reach x = 0 (the
    next letter, drawn to the left, ends there), the right join x = adv - 1."""
    pix = g["pix"]
    right, left = g["joins"]
    for side, want in ((left, 0), (right, g["adv"] - 1)):
        if not side:
            continue
        row = sorted(x for x, y in pix if y == JOIN_ROW)
        if not row:
            continue
        if want == 0:
            for x in range(want, row[0]):
                pix.add((x, JOIN_ROW))
            # ink left of the pen origin on the join row would overlap the next letter: drop it
            for x in [x for x, y in pix if y == JOIN_ROW and x < 0]:
                pix.discard((x, JOIN_ROW))
        else:
            for x in range(row[-1] + 1, want + 1):
                pix.add((x, JOIN_ROW))
            for x in [x for x, y in pix if y == JOIN_ROW and x > want]:
                pix.discard((x, JOIN_ROW))


def pack(rows):
    by, acc, n = [], 0, 0
    for row in rows:
        for b in row:
            acc = (acc << 1) | b
            n += 1
            if n == 8:
                by.append(acc)
                acc = n = 0
    if n:
        by.append(acc << (8 - n))
    return by


def ranges_of(cps):
    out = []
    for cp in cps:
        if out and out[-1][1] == cp - 1:
            out[-1][1] = cp
        else:
            out.append([cp, cp])
    return out


def write_font(glyphs, name, ttf_name):
    cps = sorted(glyphs)
    bitmap, entries = [], []
    for cp in cps:
        g = glyphs[cp]
        pix = g["pix"]
        if pix:
            x0 = min(x for x, _ in pix); x1 = max(x for x, _ in pix)
            y0 = min(y for _, y in pix); y1 = max(y for _, y in pix)
            rows = [[1 if (x, y) in pix else 0 for x in range(x0, x1 + 1)] for y in range(y0, y1 + 1)]
        else:
            x0 = y0 = 0
            rows = []
        h = len(rows)
        w = len(rows[0]) if h else 0
        entries.append((len(bitmap), w, h, g["adv"], x0, y0, cp))
        bitmap += pack(rows)
    rngs = ranges_of(cps)
    pts = f"{PT:g}"
    lines = [
        "#pragma once",
        "// GENERATED by tools/gen_arabic_font.py -- do not edit.",
        f"// {ttf_name} {pts}pt @ {DPI} dpi (FreeType mono, as Adafruit fontconvert), Arabic:",
        "// contextual forms keyed by their Presentation Form codepoints (oled_arabic.cpp",
        "// shapes to them), lam-alef ligatures, Arabic-Indic / Persian digits, punctuation.",
        "// Noto Sans Arabic: SIL Open Font License 1.1.",
        f"// {len(cps)} glyphs, {len(rngs)} ranges, {len(bitmap)} bitmap bytes.",
        '#include "../oled_font_ext.h"',
        "",
        f"const uint8_t {name}Bitmaps[] PROGMEM = {{",
    ]
    for i in range(0, len(bitmap), 12):
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in bitmap[i:i + 12]) + ",")
    lines += ["};", "", f"const GFXglyph {name}Glyphs[] PROGMEM = {{"]
    for off, w, h, adv, xo, yo, cp in entries:
        lines.append(f"  {{ {off:5d}, {w:3d}, {h:3d}, {adv:3d}, {xo:4d}, {yo:4d} }},   // U+{cp:04X} {unicodedata.name(chr(cp), '?')}")
    lines += ["};", "", f"const OledFontRange {name}Ranges[] PROGMEM = {{"]
    gi = 0
    for a, b in rngs:
        lines.append(f"  {{ 0x{a:04X}, 0x{b:04X}, {gi:4d} }},")
        gi += b - a + 1
    lines += ["};", "", f"const OledExtFont {name} PROGMEM = {{",
              f"  {name}Bitmaps, {name}Glyphs, {name}Ranges, {len(rngs)} }};", ""]
    size = len(bitmap) + 7 * len(cps) + 6 * len(rngs)
    lines.append(f"// Approx. {size} bytes")
    with open(os.path.join(ROOT, "fonts", name + ".h"), "w") as f:
        f.write("\n".join(lines) + "\n")
    asc = -min(y for g in glyphs.values() for _, y in g["pix"])
    desc = max(y for g in glyphs.values() for _, y in g["pix"])
    return len(cps), size, asc, desc


def write_table(table, lamalef):
    lines = [
        "#pragma once",
        "// GENERATED by tools/gen_arabic_font.py -- do not edit.",
        "// Arabic shaping table (v1.8.0): joining type (Unicode ArabicShaping.txt) and",
        "// the isolated / final / initial / medial presentation form of every letter the",
        "// Arabic faces draw; 0 = the letter has no such form (does not join that side).",
        "#include <stdint.h>",
        "",
        "struct OledArabicLetter { uint16_t base, iso, fin, ini, med; };",
        "static const OledArabicLetter OLED_ARABIC_LETTERS[] = {",
    ]
    for b, t, iso, fin, ini, med in table:
        lines.append(f"  {{ 0x{b:04X}, 0x{iso:04X}, 0x{fin:04X}, 0x{ini:04X}, 0x{med:04X} }},   // {t} {unicodedata.name(chr(b))}")
    lines += ["};", f"static const uint16_t OLED_ARABIC_LETTER_COUNT = {len(table)};", "",
              "// lam + alef -> ligature (isolated = lam not joined to its right, final = joined)",
              "struct OledLamAlef { uint16_t alef, iso, fin; };",
              "static const OledLamAlef OLED_LAM_ALEF[] = {"]
    for a, iso, fin in lamalef:
        lines.append(f"  {{ 0x{a:04X}, 0x{iso:04X}, 0x{fin:04X} }},   // {unicodedata.name(chr(a))}")
    lines += ["};", f"static const uint16_t OLED_LAM_ALEF_COUNT = {len(lamalef)};", ""]
    # decomposed (NFD) input: alef + U+0653 madda / U+0654 hamza above /
    # U+0655 hamza below, waw / yeh + hamza -> the precomposed letter
    covered = {row[0] for row in table}
    pairs = []
    for cp in sorted(covered):
        d = unicodedata.decomposition(chr(cp))
        if d and not d.startswith("<") and len(d.split()) == 2:
            b, m = (int(x, 16) for x in d.split())
            if unicodedata.normalize("NFC", chr(b) + chr(m)) == chr(cp):
                pairs.append((b, m, cp))
    pairs.sort(key=lambda p: (p[0] << 16) | p[1])
    lines += ["// canonical pairs (base, combining mark) -> precomposed letter, sorted by (base << 16 | mark)",
              "struct OledArabicCompose { uint16_t base, mark, composed; };",
              "static const OledArabicCompose OLED_ARABIC_COMPOSE[] = {"]
    for b, m, c in pairs:
        lines.append(f"  {{ 0x{b:04X}, 0x{m:04X}, 0x{c:04X} }},   // {unicodedata.name(chr(c))}")
    lines += ["};", f"static const uint16_t OLED_ARABIC_COMPOSE_COUNT = {len(pairs)};"]
    with open(os.path.join(ROOT, "oled_arabic_table.h"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "."
    jt = joining_types(os.path.join(src, "ArabicShaping.txt"))
    pf = presentation_forms()
    res = []
    size = f"{PT:g}".replace(".", "p")
    for ttf, name in (("NotoSansArabic-Regular.ttf", f"OledArabic{size}ptExt"),
                      ("NotoSansArabic-Bold.ttf", f"OledArabicBold{size}ptExt")):
        r = Raster(os.path.join(src, ttf))
        glyphs, table, lamalef = build(r, jt, pf)
        res.append((name,) + write_font(glyphs, name, ttf))
    write_table(table, lamalef)
    for name, n, size, asc, desc in res:
        print(f"{name}: {n} glyphs ~{size} B, ink {asc} rows above the baseline, {desc} below")


if __name__ == "__main__":
    main()
