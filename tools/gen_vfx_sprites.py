#!/usr/bin/env python3
"""Generates samples/assets/fx/smoke_sheet.png: a 4x4 flipbook of a puff of smoke dissolving (white, alpha = density).
Deterministic (fixed seed). Needs Pillow: python3 tools/gen_vfx_sprites.py samples/assets/fx/smoke_sheet.png"""
import math, random, sys
from PIL import Image

CELL, GRID = 64, 4

def lattice(seed, n):
    r = random.Random(seed)
    return [[r.random() for _ in range(n + 1)] for _ in range(n + 1)]

def noise(grid, x, y, n):
    fx, fy = x * n, y * n
    ix, iy = int(fx), int(fy)
    tx, ty = fx - ix, fy - iy
    tx, ty = tx * tx * (3 - 2 * tx), ty * ty * (3 - 2 * ty)
    a = grid[iy][ix] + (grid[iy][ix + 1] - grid[iy][ix]) * tx
    b = grid[iy + 1][ix] + (grid[iy + 1][ix + 1] - grid[iy + 1][ix]) * tx
    return a + (b - a) * ty

def fbm(grids, x, y):
    return sum(noise(g, x, y, 4 << i) * (0.5 ** i) for i, g in enumerate(grids)) / 1.75

def main(out):
    img = Image.new("RGBA", (CELL * GRID, CELL * GRID))
    px = img.load()
    grids = [lattice(100 + i, 4 << i) for i in range(3)]
    for f in range(GRID * GRID):
        t = f / (GRID * GRID - 1)
        ox, oy = (f % GRID) * CELL, (f // GRID) * CELL
        for j in range(CELL):
            for i in range(CELL):
                u, v = (i + 0.5) / CELL, (j + 0.5) / CELL
                dx, dy = u * 2 - 1, v * 2 - 1
                r = math.hypot(dx, dy)
                body = max(0.0, 1.0 - r * (0.95 + 0.25 * t)) ** 1.5
                n = fbm(grids, (u + t * 0.35) % 0.999, (v + t * 0.2) % 0.999)
                dens = max(0.0, body * (0.55 + 0.9 * n) - 0.55 * t * (1.0 - n)) * (1.0 - 0.35 * t)
                a = int(max(0.0, min(1.0, dens * 1.6)) * 255)
                shade = int(200 + 55 * n)
                px[ox + i, oy + j] = (shade, shade, shade, a)
    img.save(out)

if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "smoke_sheet.png")
