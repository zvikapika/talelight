#!/usr/bin/env python3
"""Lamp colour math for TaleLight-nextgen (WS2812B, GRB, no white channel).

Channel model (WS2812B datasheet, Worldsemi, as hosted by Adafruit):
  red   620-625 nm, 390-420 mcd
  green 522-525 nm, 660-720 mcd
  blue  465-467 nm, 180-200 mcd
Mid values; chromaticity = CIE 1931 spectral locus at the mid dominant
wavelength (purity 1 assumed -> real LEDs are a bit less saturated, so the
CCT estimate is +-~300 K). PWM duty is linear in light output.
Current: each channel sinks the same constant current at full duty, so the
strip current scales with R+G+B (sum of the 8-bit channel values).
"""
import sys

PRIM = {  # x, y, Y (mcd)
    'R': (0.6950, 0.3050, 405.0),   # 622.5 nm
    'G': (0.1020, 0.8290, 690.0),   # 523.5 nm
    'B': (0.1333, 0.0435, 190.0),   # 466 nm
}
import os
if os.environ.get('DESAT'):   # sensitivity check: less saturated green/blue (typical real InGaN LEDs)
    PRIM['G'] = (0.170, 0.720, 690.0)
    PRIM['B'] = (0.135, 0.065, 190.0)

def xyz(c):
    x, y, Y = c
    return (x / y * Y, Y, (1 - x - y) / y * Y)

def mix(r, g, b):
    X = Y = Z = 0.0
    for k, w in (('R', r), ('G', g), ('B', b)):
        cx, cy, cz = xyz(PRIM[k])
        X += cx * w; Y += cy * w; Z += cz * w
    s = X + Y + Z
    return X / s, Y / s, Y

def mccamy(x, y):
    n = (x - 0.3320) / (0.1858 - y)
    return 449 * n**3 + 3525 * n**2 + 6823.3 * n + 5520.33

def planck(T):
    x = -0.2661239e9 / T**3 - 0.2343589e6 / T**2 + 0.8776956e3 / T + 0.179910
    if T >= 2222:
        y = -0.9549476 * x**3 - 1.37418593 * x**2 + 2.09137015 * x - 0.16748867
    else:
        y = -1.1063814 * x**3 - 1.34811020 * x**2 + 2.18555832 * x - 0.20219683
    return x, y

def duv(x, y):
    # distance from the Planckian locus in CIE 1960 uv
    u = 4 * x / (-2 * x + 12 * y + 3); v = 6 * y / (-2 * x + 12 * y + 3)
    best = None
    for T in range(1670, 8000, 5):
        px, py = planck(T)
        pu = 4 * px / (-2 * px + 12 * py + 3); pv = 6 * py / (-2 * px + 12 * py + 3)
        d = ((u - pu) ** 2 + (v - pv) ** 2) ** 0.5
        if best is None or d < best[2]:
            best = (d * (1 if v > pv else -1), T, d)
    return best[0], best[1]

def solve(T):
    """r = 1, find g, b so the mix sits on the Planckian locus at T."""
    tx, ty = planck(T)
    best = None
    for gi in range(0, 256):
        for bi in range(0, 256):
            x, y, _ = mix(1.0, gi / 255, bi / 255)
            e = (x - tx) ** 2 + (y - ty) ** 2
            if best is None or e < best[0]:
                best = (e, gi, bi)
    return best[1], best[2]

def describe(name, r, g, b):
    x, y, Y = mix(r / 255, g / 255, b / 255)
    d, T = duv(x, y)
    print(f"{name:14s} {r:3d},{g:3d},{b:3d}  sum={r+g+b:3d}  x={x:.4f} y={y:.4f}  CCT~{T} K (McCamy {mccamy(x, y):.0f})  Duv={d:+.4f}  Y={Y:.0f}")

if __name__ == '__main__':
    describe('3.7.28 FFFF00', 255, 255, 0)
    for T in (2200, 2400, 2500, 2700, 3000, 3300):
        g, b = solve(T)
        describe(f'locus {T}K', 255, g, b)
    for arg in sys.argv[1:]:
        r, g, b = (int(v) for v in arg.split(','))
        describe(arg, r, g, b)
