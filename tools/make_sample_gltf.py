#!/usr/bin/env python3
"""Generates samples/assets/checker_cubes.gltf: two cubes (a textured opaque parent, a half-transparent child) with an
embedded 64x64 PNG checker, embedded geometry, a node hierarchy and a camera. Run: python3 tools/make_sample_gltf.py"""
import base64, json, struct, zlib, sys, os

def png(w, h, pix):
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    raw = b''.join(b'\x00' + bytes(pix[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

W = H = 64
pix = []
for y in range(H):
    for x in range(W):
        on = ((x // 8) + (y // 8)) % 2 == 0
        pix += [250, 200, 60, 255] if on else [40, 60, 160, 255]
tex = png(W, H, pix)

faces = [((1, 0, 0), (0, 0, -1), (0, 1, 0)), ((-1, 0, 0), (0, 0, 1), (0, 1, 0)), ((0, 1, 0), (1, 0, 0), (0, 0, -1)),
         ((0, -1, 0), (1, 0, 0), (0, 0, 1)), ((0, 0, 1), (1, 0, 0), (0, 1, 0)), ((0, 0, -1), (-1, 0, 0), (0, 1, 0))]
pos, nrm, uv, idx = [], [], [], []
for n, u, v in faces:
    base = len(pos) // 3
    for cx, cy in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
        pos += [(n[i] + u[i] * cx + v[i] * cy) * 0.5 for i in range(3)]
        nrm += list(n)
        uv += [cx * 0.5 + 0.5, 0.5 - cy * 0.5]
    idx += [base, base + 1, base + 2, base, base + 2, base + 3]
buf = struct.pack('<%df' % len(pos), *pos) + struct.pack('<%df' % len(nrm), *nrm) + struct.pack('<%df' % len(uv), *uv) + struct.pack('<%dH' % len(idx), *idx)
o_n, o_uv, o_i = len(pos) * 4, (len(pos) + len(nrm)) * 4, (len(pos) + len(nrm) + len(uv)) * 4
doc = {
  "asset": {"version": "2.0", "generator": "tools/make_sample_gltf.py"},
  "scene": 0, "scenes": [{"nodes": [0, 2]}],
  "nodes": [
    {"name": "parent_cube", "mesh": 0, "translation": [-1.2, 0.5, 0], "rotation": [0, 0.2588190, 0, 0.9659258], "children": [1]},
    {"name": "glass_child", "mesh": 0, "translation": [2.4, 0, 0], "scale": [0.8, 0.8, 0.8]},
    {"name": "camera", "camera": 0, "translation": [0, 2.2, 5], "rotation": [-0.1873, 0, 0, 0.9823]}],
  "cameras": [{"type": "perspective", "perspective": {"yfov": 0.9, "znear": 0.1, "zfar": 100}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
  "materials": [{"name": "checker", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0}}],
  "textures": [{"source": 0, "sampler": 0}], "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
  "images": [{"mimeType": "image/png", "uri": "data:image/png;base64," + base64.b64encode(tex).decode()}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3", "min": [-0.5, -0.5, -0.5], "max": [0.5, 0.5, 0.5]},
    {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": 24, "type": "VEC2"},
    {"bufferView": 3, "componentType": 5123, "count": 36, "type": "SCALAR"}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": len(pos) * 4}, {"buffer": 0, "byteOffset": o_n, "byteLength": len(nrm) * 4},
    {"buffer": 0, "byteOffset": o_uv, "byteLength": len(uv) * 4}, {"buffer": 0, "byteOffset": o_i, "byteLength": len(idx) * 2}],
  "buffers": [{"byteLength": len(buf), "uri": "data:application/octet-stream;base64," + base64.b64encode(buf).decode()}],
}
# the child gets its own (blended) material by using a second mesh
doc["meshes"].append({"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 1}]})
doc["materials"].append({"name": "glass", "alphaMode": "BLEND", "doubleSided": True,
                         "pbrMetallicRoughness": {"baseColorFactor": [1.0, 0.3, 0.3, 0.45], "baseColorTexture": {"index": 0}, "metallicFactor": 0}})
doc["nodes"][1]["mesh"] = 1
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'samples', 'assets', 'checker_cubes.gltf')
with open(out, 'w') as f:
    json.dump(doc, f, indent=1)
print('wrote', os.path.normpath(out), os.path.getsize(out), 'bytes')
