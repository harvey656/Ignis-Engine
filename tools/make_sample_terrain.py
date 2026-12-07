#!/usr/bin/env python3
"""Writes samples/assets/valley.gltf: a 36 x 36 m bumpy bowl (one mesh, one node) used to try triangle-mesh colliders:
   ignis_run --gltf samples/assets/valley.gltf --collide --script <plugin>"""
import base64, json, math, os, struct

N = 48
SIZE = 36.0

def height(x, z):
    r2 = x * x + z * z
    bowl = 0.04 * r2
    bumps = 0.45 * math.sin(0.55 * x + 0.4) * math.cos(0.5 * z) * min(1.0, r2 / 30.0)
    return min(bowl, 5.5) + bumps

pos, nrm, idx = [], [], []
for j in range(N + 1):
    for i in range(N + 1):
        x = (i / N - 0.5) * SIZE
        z = (j / N - 0.5) * SIZE
        h = height(x, z)
        e = 0.05
        dx = (height(x + e, z) - height(x - e, z)) / (2 * e)
        dz = (height(x, z + e) - height(x, z - e)) / (2 * e)
        n = (-dx, 1.0, -dz)
        l = math.sqrt(sum(c * c for c in n))
        pos.append((x, h, z))
        nrm.append(tuple(c / l for c in n))
for j in range(N):
    for i in range(N):
        a = j * (N + 1) + i
        b, c, d = a + 1, a + N + 1, a + N + 2
        idx += [a, c, b, b, c, d]  # CCW seen from above (+Y)

buf = b"".join(struct.pack("<3f", *p) for p in pos) + b"".join(struct.pack("<3f", *n) for n in nrm) + struct.pack("<%dI" % len(idx), *idx)
pmin = [min(p[k] for p in pos) for k in range(3)]
pmax = [max(p[k] for p in pos) for k in range(3)]
nv = len(pos)
doc = {
    "asset": {"version": "2.0", "generator": "tools/make_sample_terrain.py"},
    "scene": 0, "scenes": [{"nodes": [0]}],
    "nodes": [{"name": "valley", "mesh": 0}],
    "materials": [{"name": "grass", "pbrMetallicRoughness": {"baseColorFactor": [0.32, 0.45, 0.25, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.95}}],
    "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0}]}],
    "accessors": [
        {"bufferView": 0, "componentType": 5126, "count": nv, "type": "VEC3", "min": pmin, "max": pmax},
        {"bufferView": 1, "componentType": 5126, "count": nv, "type": "VEC3"},
        {"bufferView": 2, "componentType": 5125, "count": len(idx), "type": "SCALAR"},
    ],
    "bufferViews": [
        {"buffer": 0, "byteOffset": 0, "byteLength": nv * 12, "target": 34962},
        {"buffer": 0, "byteOffset": nv * 12, "byteLength": nv * 12, "target": 34962},
        {"buffer": 0, "byteOffset": nv * 24, "byteLength": len(idx) * 4, "target": 34963},
    ],
    "buffers": [{"byteLength": len(buf), "uri": "data:application/octet-stream;base64," + base64.b64encode(buf).decode()}],
}
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "samples", "assets", "valley.gltf")
with open(out, "w") as f:
    json.dump(doc, f)
print("wrote", os.path.normpath(out), len(buf), "bytes of geometry")
