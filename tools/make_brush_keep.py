#!/usr/bin/env python3
"""Writes samples/projects/brush-keep/scenes/main.json: a small keep carved out of one solid block with brushes.

A hall with pillars, stairs up to a gallery, a corridor west to a chamber with a ramp, a corridor east to a crypt with two tombs and a brazier,
lamps in every room and three named watchers (empty entities the script gives a look). Every room is a subtractive brush; the rest adds solid.
The planes follow engine/brush/brush.cpp (make_aabb, make_wedge, make_cone, make_stairs): n.p <= d inside, in the entity's
local space, with the entity at the brush's centre.

    python3 tools/make_brush_keep.py
"""
import json
import math
import os

MAX_FACES = 32
NO_MATERIAL = 4294967295

entities = []
order = 0


def brush(name, planes, centre, op=0, collide=1):
    """planes: list of (nx, ny, nz, d) in world space; stored relative to `centre`."""
    global order
    assert 4 <= len(planes) <= MAX_FACES
    flat, uv = [], []
    for nx, ny, nz, d in planes:
        l = math.sqrt(nx * nx + ny * ny + nz * nz)
        nx, ny, nz, d = nx / l, ny / l, nz / l, d / l
        d -= nx * centre[0] + ny * centre[1] + nz * centre[2]
        flat += [round(nx, 6), round(ny, 6), round(nz, 6), round(d, 5)]
        uv += [0, 0, 1, 1, 0]
    n = len(planes)
    entities.append({"components": {
        "Name": {"text": name},
        "Transform": {"position": [round(c, 4) for c in centre]},
        "Brush": {"face_count": n, "op": op, "order": order, "collide": collide,
                  "planes": flat + [0] * (MAX_FACES * 4 - len(flat)),
                  "materials": [NO_MATERIAL] * n + [0] * (MAX_FACES - n),
                  "uv": uv + [0] * (MAX_FACES * 5 - len(uv))}}})
    order += 1


def centre_of(mn, mx):
    return [(a + b) * 0.5 for a, b in zip(mn, mx)]


def box(name, mn, mx, op=0):
    brush(name, [(1, 0, 0, mx[0]), (-1, 0, 0, -mn[0]), (0, 1, 0, mx[1]), (0, -1, 0, -mn[1]), (0, 0, 1, mx[2]), (0, 0, -1, -mn[2])],
          centre_of(mn, mx), op)


def wedge(name, mn, mx):
    """High at -x, low at +x (make_wedge)."""
    c = centre_of(mn, mx)
    hx, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
    slope = (hy, hx, 0, hy * c[0] + hx * c[1])
    brush(name, [(0, -1, 0, -mn[1]), (-1, 0, 0, -mn[0]), (0, 0, 1, mx[2]), (0, 0, -1, -mn[2]), slope], c)


def cone(name, mn, mx, sides=8):
    c = centre_of(mn, mx)
    hx, hy, hz = [(b - a) * 0.5 for a, b in zip(mn, mx)]
    planes = [(0, -1, 0, -mn[1])]
    a0, h = math.cos(math.pi / sides), 1.0
    for k in range(sides):
        t = (k + 0.5) * 2 * math.pi / sides
        n = (2 * h * math.cos(t) / hx, a0 / hy, 2 * h * math.sin(t) / hz)   # make_cone's plane, stretched
        planes.append((n[0], n[1], n[2], a0 * h + n[0] * c[0] + n[1] * c[1] + n[2] * c[2]))
    brush(name, planes, c)


def stairs(name, mn, mx, steps=8):
    """Up along +x (make_stairs)."""
    run, rise = (mx[0] - mn[0]) / steps, (mx[1] - mn[1]) / steps
    for k in range(steps):
        box(f"{name} {k + 1}", [mn[0] + run * k, mn[1], mn[2]], [mn[0] + run * (k + 1), mn[1] + rise * (k + 1), mx[2]])


def light(name, pos, colour, intensity, rng):
    entities.append({"components": {"Name": {"text": name}, "Transform": {"position": pos},
                                    "Light": {"type": 1, "color": colour, "intensity": intensity, "range": rng, "cast_shadows": 0}}})


def marker(name, pos):
    entities.append({"components": {"Name": {"text": name}, "Transform": {"position": pos}}})


# the solid the keep is carved from
box("Keep", [-32, -1, -12], [32, 11, 12])
# rooms (subtract)
box("Hall", [-10, 0, -8], [10, 9, 8], op=1)
box("West corridor", [-18, 0, -2], [-10, 4, 2], op=1)
box("West chamber", [-30, 0, -7], [-18, 6, 7], op=1)
box("East corridor", [10, 0, -2], [18, 4, 2], op=1)
box("Crypt", [18, 0, -7], [30, 7, 7], op=1)
# the hall: stairs up to a gallery along the north wall, four pillars (square: round ones would split the open hall into many more leaves and
# portals, and the PVS would take several times longer to build)
stairs("Stairs", [-6, 0, 5], [2, 3, 8])
box("Gallery", [2, 0, 5], [10, 3, 8])
for i, (x, z) in enumerate([(-5, -4), (5, -4), (-5, 1), (5, 1)]):
    box(f"Pillar {i + 1}", [x - 0.7, 0, z - 0.7], [x + 0.7, 9, z + 0.7])
# the west chamber: a ramp in one corner
wedge("Ramp", [-30, 0, -7], [-26, 2, -3])
# the crypt: two tombs and a brazier
box("Tomb north", [22, 0, 2.5], [26, 1.2, 4.5])
box("Tomb south", [22, 0, -4.5], [26, 1.2, -2.5])
cone("Brazier", [27, 0, -1], [29, 1.6, 1])

light("Hall lamp west", [-4, 7, -2], [1, 0.88, 0.7], 45, 16)
light("Hall lamp east", [4, 7, -2], [1, 0.88, 0.7], 45, 16)
light("Gallery lamp", [6, 5.5, 6.5], [1, 0.8, 0.6], 18, 8)
light("West corridor lamp", [-14, 3.2, 0], [0.75, 0.82, 1], 14, 8)
light("West chamber lamp", [-24, 4.5, 0], [1, 0.85, 0.65], 35, 14)
light("East corridor lamp", [14, 3.2, 0], [0.75, 0.82, 1], 14, 8)
light("Crypt lamp", [24, 5, 0], [0.6, 1, 0.7], 35, 14)
light("Brazier glow", [28, 2.2, 0], [1, 0.5, 0.2], 20, 7)

marker("Watcher hall", [-8, 1.6, -7])
marker("Watcher west", [-29, 1.6, 6])
marker("Watcher crypt", [29, 1.6, -6])

scene = {"format": "ignis-scene", "version": 1,
         "render": {"shadows": False, "ssao": True, "bloom": True, "sky_top": [0.04, 0.045, 0.06], "sky_horizon": [0.05, 0.05, 0.06],
                    "ground": [0.03, 0.03, 0.03], "env_intensity": 0.25, "implicit_sun": False},
         "entities": entities}
out = os.path.join(os.path.dirname(__file__), "..", "samples", "projects", "brush-keep", "scenes", "main.json")
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, "w") as f:
    json.dump(scene, f, indent=1)
    f.write("\n")
print(f"{os.path.normpath(out)}: {order} brushes, {len(entities)} entities")
