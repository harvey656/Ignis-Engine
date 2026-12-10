#!/usr/bin/env python3
"""Generates samples/assets/stream_sample.gltf: a 1024x1024 procedural texture on a large ground plane and on two dense UV spheres (one near, one far), for the streaming
tests (ignis_run --stream). Run: python3 tools/make_stream_sample.py"""
import base64, json, math, os, struct, zlib

def png(w, h, pix):
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    raw = b''.join(b'\x00' + bytes(pix[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')

W = H = 1024
pix = bytearray(W * H * 4)
for y in range(H):
    for x in range(W):
        # coarse colour blocks with fine stripes and rings, so every mip level looks different
        cx, cy = (x // 128) % 2, (y // 128) % 2
        base = (200, 90, 60) if cx ^ cy else (50, 110, 190)
        fine = 40 if ((x // 4) + (y // 4)) % 2 else 0
        ring = 30 if int(math.hypot(x % 128 - 64, y % 128 - 64)) % 8 < 3 else 0
        o = (y * W + x) * 4
        pix[o:o + 4] = bytes([min(255, base[0] + fine - ring), min(255, base[1] + fine), min(255, base[2] + ring), 255])
tex = png(W, H, pix)

def sphere(seg, rings, r):
    pos, nrm, uv, idx = [], [], [], []
    for j in range(rings + 1):
        v = j / rings
        th = v * math.pi
        for i in range(seg + 1):
            u = i / seg
            ph = u * 2 * math.pi
            n = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
            pos += [n[0] * r, n[1] * r, n[2] * r]; nrm += list(n); uv += [u * 4, v * 2]
    for j in range(rings):
        for i in range(seg):
            a = j * (seg + 1) + i; b = a + seg + 1
            idx += [a, b, a + 1, a + 1, b, b + 1]
    return pos, nrm, uv, idx

def plane(size, rep):
    h = size / 2
    return ([-h, 0, -h, h, 0, -h, h, 0, h, -h, 0, h], [0, 1, 0] * 4, [0, 0, rep, 0, rep, rep, 0, rep], [0, 2, 1, 0, 3, 2])

meshes = [plane(80, 16), sphere(96, 48, 1.5)]
buf = b''
views, accs, prims = [], [], []
for pos, nrm, uv, idx in meshes:
    a0 = len(accs)
    for data, comp, typ, cnt, extra in ((struct.pack('<%df' % len(pos), *pos), 5126, 'VEC3', len(pos) // 3, {"min": [min(pos[k::3]) for k in range(3)], "max": [max(pos[k::3]) for k in range(3)]}),
                                        (struct.pack('<%df' % len(nrm), *nrm), 5126, 'VEC3', len(nrm) // 3, {}),
                                        (struct.pack('<%df' % len(uv), *uv), 5126, 'VEC2', len(uv) // 2, {}),
                                        (struct.pack('<%dI' % len(idx), *idx), 5125, 'SCALAR', len(idx), {})):
        views.append({"buffer": 0, "byteOffset": len(buf), "byteLength": len(data)})
        accs.append(dict({"bufferView": len(views) - 1, "componentType": comp, "count": cnt, "type": typ}, **extra))
        buf += data
    prims.append({"primitives": [{"attributes": {"POSITION": a0, "NORMAL": a0 + 1, "TEXCOORD_0": a0 + 2}, "indices": a0 + 3, "material": 0}]})

doc = {
  "asset": {"version": "2.0", "generator": "tools/make_stream_sample.py"},
  "scene": 0, "scenes": [{"nodes": [0, 1, 2, 3]}],
  "nodes": [
    {"name": "ground", "mesh": 0},
    {"name": "near_ball", "mesh": 1, "translation": [0, 1.5, -4]},
    {"name": "far_ball", "mesh": 1, "translation": [0, 1.5, -70], "scale": [4, 4, 4]},
    {"name": "camera", "camera": 0, "translation": [0, 2.5, 3], "rotation": [-0.0872, 0, 0, 0.9962]}],
  "cameras": [{"type": "perspective", "perspective": {"yfov": 0.9, "znear": 0.1, "zfar": 400}}],
  "meshes": prims,
  "materials": [{"name": "striped", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.9}}],
  "textures": [{"source": 0, "sampler": 0}], "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}],
  "images": [{"mimeType": "image/png", "uri": "data:image/png;base64," + base64.b64encode(tex).decode()}],
  "accessors": accs, "bufferViews": views,
  "buffers": [{"byteLength": len(buf), "uri": "data:application/octet-stream;base64," + base64.b64encode(buf).decode()}],
}
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'samples', 'assets', 'stream_sample.gltf')
with open(out, 'w') as f:
    json.dump(doc, f)
print('wrote', os.path.normpath(out), os.path.getsize(out), 'bytes')
