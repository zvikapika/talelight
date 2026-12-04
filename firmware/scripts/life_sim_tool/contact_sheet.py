#!/usr/bin/env python3
"""Contact sheet of the FW 3.7.37 playback-screen patterns.

Reads `life_sim_tool dump <gens>` output (stdin or a file) and writes a PNG:
one row per pattern, its first <gens> frames as 128 x 64 OLED renders
(4 px cells, 3 px lit squares, like drawPixelGrid), labelled with the
pattern name, rule and how its full run ended.

  ./life_sim_tool dump 8 | python3 contact_sheet.py out.png
"""
import sys
from PIL import Image, ImageDraw

W, H, CELL = 32, 16, 4
SCALE = 2           # 128x64 -> 256x128 per frame
PAD = 8
LABEL_W = 230


def parse(lines):
    pats, cur, rows, gen = [], None, None, None
    for ln in lines:
        ln = ln.rstrip("\n")
        if ln.startswith("P "):
            _, idx, name, rule = ln.split(" ", 3)
            cur = {"name": name, "rule": rule, "frames": [], "summary": ""}
            pats.append(cur)
        elif ln.startswith("G "):
            gen = int(ln[2:])
            rows = []
            cur["frames"].append((gen, rows))
        elif ln.startswith("S "):
            cur["summary"] = ln[2:].split(" ", 1)[1]
        elif rows is not None and len(ln) == W and len(rows) < H:
            rows.append(ln)
    return pats


def frame_img(rows):
    im = Image.new("L", (W * CELL, H * CELL), 0)
    d = ImageDraw.Draw(im)
    for y, r in enumerate(rows):
        for x, c in enumerate(r):
            if c == "O":
                d.rectangle([x * CELL, y * CELL, x * CELL + CELL - 2, y * CELL + CELL - 2], fill=255)
    return im.resize((W * CELL * SCALE, H * CELL * SCALE), Image.NEAREST)


def main():
    src = open(sys.argv[2]) if len(sys.argv) > 2 else sys.stdin
    out = sys.argv[1] if len(sys.argv) > 1 else "life_contact_sheet.png"
    pats = parse(src)
    n = max(len(p["frames"]) for p in pats)
    fw, fh = W * CELL * SCALE, H * CELL * SCALE
    sheet = Image.new("RGB", (LABEL_W + n * (fw + PAD) + PAD, len(pats) * (fh + 2 * PAD + 12) + PAD), (40, 40, 48))
    d = ImageDraw.Draw(sheet)
    for i, p in enumerate(pats):
        y0 = PAD + i * (fh + 2 * PAD + 12)
        d.text((PAD, y0 + 4), p["name"], fill=(255, 255, 255))
        d.text((PAD, y0 + 20), p["rule"], fill=(200, 200, 120))
        for k, part in enumerate(p["summary"].split(" ")):
            d.text((PAD, y0 + 40 + 14 * k), part, fill=(160, 160, 160))
        for j, (gen, rows) in enumerate(p["frames"]):
            x0 = LABEL_W + j * (fw + PAD)
            sheet.paste(frame_img(rows).convert("RGB"), (x0, y0 + 12))
            d.text((x0, y0), "gen %d" % gen, fill=(180, 180, 180))
    sheet.save(out)
    print("wrote", out, sheet.size)


if __name__ == "__main__":
    main()
