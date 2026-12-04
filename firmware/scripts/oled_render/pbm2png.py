#!/usr/bin/env python3
"""PBM (P1, from render_main.cpp) -> PNG, scaled, OLED look (lit = white on
black) with a thin grey frame so the panel edge is visible. Stdlib only.

    pbm2png.py in.pbm out.png [scale]
"""
import struct
import sys
import zlib


def read_pbm(path):
    tok = open(path).read().split()
    assert tok[0] == "P1", "not a P1 PBM"
    w, h = int(tok[1]), int(tok[2])
    bits = "".join(tok[3:])
    assert len(bits) == w * h, "short PBM"
    return w, h, [[bits[y * w + x] == "1" for x in range(w)] for y in range(h)]


def write_png(path, rows):
    h, w = len(rows), len(rows[0])
    raw = b"".join(b"\x00" + bytes(v for px in r for v in px) for r in rows)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")
    open(path, "wb").write(png)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    s = int(sys.argv[3]) if len(sys.argv) > 3 else 4
    w, h, px = read_pbm(src)
    border = 2 * s
    on, off, frame = (235, 245, 255), (0, 0, 0), (90, 90, 90)
    out = []
    for Y in range(h * s + 2 * border):
        row = []
        for X in range(w * s + 2 * border):
            x, y = (X - border) // s, (Y - border) // s
            if X < border or Y < border or x >= w or y >= h:
                row.append(frame)
            else:
                row.append(on if px[y][x] else off)
        out.append(row)
    write_png(dst, out)


if __name__ == "__main__":
    main()
