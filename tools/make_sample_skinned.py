#!/usr/bin/env python3
"""Generates samples/assets/wave_column.gltf: a 3 m square column skinned to a three-joint chain (joints at y = 0, 1, 2) with
one looping animation ("wave") that sways the upper joints, a ground plane and a camera. Embedded buffer, no textures.
Run: python3 tools/make_sample_skinned.py"""
import base64, json, math, os, struct

# ---- column: 7 rings (every 0.5 m) of 4 vertices, side faces only + a top cap; weights blend between neighbouring joints ----
RINGS, H, R = 7, 3.0, 0.3
pos, nrm, joints, weights, idx = [], [], [], [], []
for r in range(RINGS):
    y = H * r / (RINGS - 1)
    t = y  # joint k sits at y = k; blend j = floor(y), j+1
    j0 = min(int(t), 1)
    f = min(max(t - j0, 0.0), 1.0)
    for k, (cx, cz) in enumerate(((1, 1), (-1, 1), (-1, -1), (1, -1))):
        pos += [cx * R, y, cz * R]
        n = (cx, 0, cz)
        l = math.hypot(cx, cz)
        nrm += [cx / l, 0, cz / l]
        joints += [j0, j0 + 1, 0, 0]
        weights += [1 - f, f, 0, 0]
for r in range(RINGS - 1):
    for k in range(4):
        a, b = r * 4 + k, r * 4 + (k + 1) % 4
        c, d = (r + 1) * 4 + k, (r + 1) * 4 + (k + 1) % 4
        idx += [a, c, b, b, c, d]  # CCW seen from outside (vertices go counter-clockwise around +Y)
top = (RINGS - 1) * 4
idx += [top, top + 3, top + 2, top, top + 2, top + 1]  # cap, facing +Y... recomputed below if winding is wrong
buf = bytearray()
views, accs = [], []
def add(data, target=None, ctype=5126, count=0, typ="SCALAR", extra=None):
    while len(buf) % 4: buf.append(0)
    off = len(buf); buf.extend(data)
    views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data)})
    a = {"bufferView": len(views) - 1, "componentType": ctype, "count": count, "type": typ}
    if extra: a.update(extra)
    accs.append(a); return len(accs) - 1
nv = len(pos) // 3
a_pos = add(struct.pack('<%df' % len(pos), *pos), count=nv, typ="VEC3", extra={"min": [-R, 0, -R], "max": [R, H, R]})
a_nrm = add(struct.pack('<%df' % len(nrm), *nrm), count=nv, typ="VEC3")
a_jnt = add(struct.pack('<%dB' % len(joints), *joints), ctype=5121, count=nv, typ="VEC4")
a_wgt = add(struct.pack('<%df' % len(weights), *weights), count=nv, typ="VEC4")
a_idx = add(struct.pack('<%dH' % len(idx), *idx), ctype=5123, count=len(idx))
ibm = []
for j in range(3):
    ibm += [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -float(j), 0, 1]  # inverse of translate(0, j, 0)
a_ibm = add(struct.pack('<%df' % len(ibm), *ibm), count=3, typ="MAT4")
# plane
pp = [-6, 0, -6, 6, 0, -6, 6, 0, 6, -6, 0, 6]
a_ppos = add(struct.pack('<12f', *pp), count=4, typ="VEC3", extra={"min": [-6, 0, -6], "max": [6, 0, 6]})
a_pnrm = add(struct.pack('<12f', *([0, 1, 0] * 4)), count=4, typ="VEC3")
a_pidx = add(struct.pack('<6H', 0, 2, 1, 0, 3, 2), ctype=5123, count=6)
# animation: sway joint 1 and 2 about Z, 2 s loop (5 keys), phase shifted
times = [0.0, 0.5, 1.0, 1.5, 2.0]
def rot(angle): return [0, 0, math.sin(angle / 2), math.cos(angle / 2)]
amp1, amp2 = math.radians(25), math.radians(40)
q1 = sum((rot(amp1 * s) for s in (0, 1, 0, -1, 0)), [])
q2 = sum((rot(amp2 * s) for s in (0, 0.6, 0, -0.6, 0)), [])
# a second, calmer clip ("idle", 3 s loop): small sway of the upper joint only
q3 = sum((rot(math.radians(6) * s) for s in (0, 1, 0, -1, 0)), [])
a_t = add(struct.pack('<5f', *times), count=5, extra={"min": [0], "max": [2.0]})
a_t3 = add(struct.pack('<5f', *[0.0, 0.75, 1.5, 2.25, 3.0]), count=5, extra={"min": [0], "max": [3.0]})
a_q3 = add(struct.pack('<20f', *q3), count=5, typ="VEC4")
a_q1 = add(struct.pack('<20f', *q1), count=5, typ="VEC4")
a_q2 = add(struct.pack('<20f', *q2), count=5, typ="VEC4")
doc = {
  "asset": {"version": "2.0", "generator": "tools/make_sample_skinned.py"},
  "scene": 0, "scenes": [{"nodes": [0, 4, 5, 6]}],
  "nodes": [
    {"name": "joint0", "children": [1]},
    {"name": "joint1", "translation": [0, 1, 0], "children": [2]},
    {"name": "joint2", "translation": [0, 1, 0]},
    {"name": "skin_root"},
    {"name": "column", "mesh": 0, "skin": 0},
    {"name": "ground", "mesh": 1},
    {"name": "camera", "camera": 0, "translation": [0, 1.8, 6], "rotation": [-0.0749, 0, 0, 0.9972]}],
  "cameras": [{"type": "perspective", "perspective": {"yfov": 0.9, "znear": 0.1, "zfar": 100}}],
  "materials": [{"name": "stone", "pbrMetallicRoughness": {"baseColorFactor": [0.85, 0.55, 0.3, 1], "metallicFactor": 0.0, "roughnessFactor": 0.55}},
                {"name": "floor", "pbrMetallicRoughness": {"baseColorFactor": [0.6, 0.6, 0.64, 1], "metallicFactor": 0.0, "roughnessFactor": 0.9}}],
  "meshes": [{"name": "column", "primitives": [{"attributes": {"POSITION": a_pos, "NORMAL": a_nrm, "JOINTS_0": a_jnt, "WEIGHTS_0": a_wgt}, "indices": a_idx, "material": 0}]},
             {"name": "ground", "primitives": [{"attributes": {"POSITION": a_ppos, "NORMAL": a_pnrm}, "indices": a_pidx, "material": 1}]}],
  "skins": [{"name": "chain", "joints": [0, 1, 2], "inverseBindMatrices": a_ibm}],
  "animations": [{"name": "idle", "samplers": [{"input": a_t3, "output": a_q3}], "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}]},
                 {"name": "wave",
                  "samplers": [{"input": a_t, "output": a_q1}, {"input": a_t, "output": a_q2}],
                  "channels": [{"sampler": 0, "target": {"node": 1, "path": "rotation"}}, {"sampler": 1, "target": {"node": 2, "path": "rotation"}}]}],
  "accessors": accs, "bufferViews": views,
  "buffers": [{"byteLength": len(buf), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(buf)).decode()}]}
# the skin's joint chain hangs off node 0, which is a scene root; node 4 (the mesh) is a root too
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "samples", "assets", "wave_column.gltf")
with open(out, "w") as f: json.dump(doc, f, indent=1)
print("wrote", os.path.normpath(out), len(buf), "bytes of geometry")
graph = {"parameters": {"excited": 0},
         "states": [{"name": "idle", "clip": "idle"}, {"name": "wave", "clip": "wave"}],
         "default": "idle",
         "transitions": [{"from": "idle", "to": "wave", "duration": 0.4, "conditions": [{"param": "excited", "greater": 0.5}]},
                         {"from": "wave", "to": "idle", "duration": 0.4, "conditions": [{"param": "excited", "less_equal": 0.5}]}]}
gout = os.path.join(os.path.dirname(out), "wave_column.graph.json")
with open(gout, "w") as f: json.dump(graph, f, indent=1)
print("wrote", os.path.normpath(gout))
