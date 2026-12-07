#!/usr/bin/env python3
"""Writes samples/assets/sky.hdr: a small procedural Radiance (RGBE) sky -- horizon haze, blue zenith, warm ground,
a bright low sun and a soft glow around it. Equirectangular: row 0 = up, u = 0.5 is -Z, u = 0.75 is +X."""
import math, struct, sys

W, H = 512, 256
out = sys.argv[1] if len(sys.argv) > 1 else "samples/assets/sky.hdr"
sun = (0.55, 0.28, -0.78)
l = math.sqrt(sum(c * c for c in sun)); sun = tuple(c / l for c in sun)

def rgbe(r, g, b):
    m = max(r, g, b)
    if m < 1e-32:
        return bytes((0, 0, 0, 0))
    f, e = math.frexp(m)
    s = f * 256.0 / m
    return bytes((int(r * s), int(g * s), int(b * s), e + 128))

with open(out, "wb") as f:
    f.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % (H, W))
    for y in range(H):
        v = (y + 0.5) / H
        theta = v * math.pi
        for x in range(W):
            phi = ((x + 0.5) / W - 0.5) * 2 * math.pi
            d = (math.sin(theta) * math.sin(phi), math.cos(theta), -math.sin(theta) * math.cos(phi))
            t = d[1]
            if t >= 0:
                k = math.sqrt(t)
                c = [0.62 + (0.20 - 0.62) * k, 0.68 + (0.34 - 0.68) * k, 0.76 + (0.62 - 0.76) * k]
            else:
                k = math.sqrt(-t)
                c = [0.62 + (0.16 - 0.62) * k, 0.68 + (0.14 - 0.68) * k, 0.76 + (0.12 - 0.76) * k]
            cs = d[0] * sun[0] + d[1] * sun[1] + d[2] * sun[2]
            glow = max(cs, 0.0) ** 24
            c = [c[0] + 1.6 * glow, c[1] + 1.2 * glow, c[2] + 0.7 * glow]
            if cs > 0.9985:
                c = [c[0] + 60.0, c[1] + 54.0, c[2] + 44.0]
            f.write(rgbe(*c))
