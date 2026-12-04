#!/usr/bin/env python3
"""OLED render harness (3.7.50): a P1 PBM (1 = lit) -> one SVG path `d` of
the lit pixels (horizontal runs merged), in OLED pixel units (128 x 64).

    python3 pbm2svgpath.py out/activation_qr.pbm

The web app's activation animation (firebase/public/index.html, #act-anim)
embeds the paths of activation_qr.pbm and activation_code_placeholder.pbm,
so the animation shows exactly what the light's screen shows.
"""
import sys


def read_p1(path):
    toks = []
    with open(path) as f:
        for line in f:
            line = line.split('#', 1)[0]
            toks.extend(line.split())
    assert toks[0] == 'P1', 'P1 PBM only'
    w, h = int(toks[1]), int(toks[2])
    bits = ''.join(toks[3:])
    assert len(bits) == w * h, (len(bits), w, h)
    return w, h, [bits[y * w:(y + 1) * w] for y in range(h)]


def runs_path(w, h, rows):
    out = []
    for y, row in enumerate(rows):
        x = 0
        while x < w:
            if row[x] == '1':
                s = x
                while x < w and row[x] == '1':
                    x += 1
                out.append('M%d %dh%dv1h-%dz' % (s, y, x - s, x - s))
            else:
                x += 1
    return ''.join(out)


if __name__ == '__main__':
    w, h, rows = read_p1(sys.argv[1])
    print(runs_path(w, h, rows))
