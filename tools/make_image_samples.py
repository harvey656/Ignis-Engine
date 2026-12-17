#!/usr/bin/env python3
"""Writes samples/assets/import/formats/: one small image per container / pixel format the importer reads beyond PNG and JPEG.

Every file is written by hand here (no image libraries), so the tests know exactly which pixels each one holds:

  checker.tga          16x16 RGBA, uncompressed, bottom-up rows (the TGA default)
  checker.psd          16x16 RGB, uncompressed composite (no layers)
  checker_bc1.dds      16x16 BC1 (FourCC DXT1)
  checker_bc7.dds      16x16 BC7 mode 6 (DX10 header, BC7_UNORM_SRGB)
  checker_rgba.ktx2    16x16 R8G8B8A8_SRGB, with a data format descriptor
  checker_bc7.ktx2     16x16 BC7_SRGB_BLOCK
  checker_zlib.ktx2    16x16 R8G8B8A8_SRGB, zlib supercompression
  glow_bc6h.dds        8x4 BC6H_UF16 (DX10 header): two single-colour blocks, HDR values above 1
  sky.exr              32x16 OpenEXR, uncompressed FLOAT scanlines: a sky gradient with a bright sun, usable as an environment map
  wall.obj / wall.mtl  a quad textured with checker_bc7.dds, to see a DDS texture on a model

The checker is 4x4-pixel cells of A = (201, 41, 41) and B = (41, 61, 201), alpha 255, A in the top-left cell. The odd values are what BC7 mode 6
stores exactly (7-bit endpoints plus a shared low bit, which alpha 255 sets to 1); BC1 stores them as 5:6:5, so its pixels are within a few levels.
"""
import os, struct, zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "samples", "assets", "import", "formats")
W = H = 16
A = (201, 41, 41, 255)
B = (41, 61, 201, 255)


def checker(x, y):
    return A if ((x // 4) + (y // 4)) % 2 == 0 else B


def write(name, data):
    with open(os.path.join(OUT, name), "wb") as f:
        f.write(data)


# ---- TGA, PSD ---------------------------------------------------------------------------------------------------------------------------------

def tga():
    hdr = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, W, H, 32, 8)   # type 2 = true colour, 32 bpp, 8 alpha bits, origin bottom-left
    px = bytearray()
    for y in reversed(range(H)):
        for x in range(W):
            r, g, b, a = checker(x, y)
            px += bytes((b, g, r, a))
    return hdr + bytes(px)


def psd():
    out = b"8BPS" + struct.pack(">H6xHIIHH", 1, 3, H, W, 8, 3)   # version 1, 3 channels, 8 bits, RGB mode
    out += struct.pack(">III", 0, 0, 0)                            # colour mode data, image resources, layer and mask info: none
    out += struct.pack(">H", 0)                                    # raw image data, planar
    for c in range(3):
        out += bytes(checker(x, y)[c] for y in range(H) for x in range(W))
    return out


# ---- block compression ------------------------------------------------------------------------------------------------------------------------

def bits_to_bytes(fields):
    """[(value, nbits), ...] LSB-first into 16 bytes."""
    v, pos = 0, 0
    for val, n in fields:
        v |= (val & ((1 << n) - 1)) << pos
        pos += n
    assert pos == 128, pos
    return v.to_bytes(16, "little")


def bc1_block(c):
    r, g, b, _ = c
    v = ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)
    return struct.pack("<HHI", v, v, 0)   # c0 == c1: every index 0 is c0


def bc7_mode6_block(c):
    f = [(1 << 6, 7)]                       # mode 6: six zero bits then a one
    for ch in range(4):
        e = c[ch] >> 1
        f += [(e, 7), (e, 7)]               # both endpoints the same
    f += [(1, 1), (1, 1)]                   # p-bits: the low bit of every channel (all odd values)
    f += [(0, 3)] + [(0, 4)] * 15           # indices: all endpoint 0
    return bits_to_bytes(f)


def blocks(w, h, enc):
    return b"".join(enc(checker(bx * 4, by * 4)) for by in range(h // 4) for bx in range(w // 4))


def bc6h_mode11_block(e):
    """BC6H mode 11 (10-bit endpoints, no deltas, one region): both endpoints = e (r, g, b), all indices 0."""
    f = [(0b00011, 5)]
    f += [(e[0], 10), (e[1], 10), (e[2], 10)]   # endpoint 0
    f += [(e[0], 10), (e[1], 10), (e[2], 10)]   # endpoint 1
    f += [(0, 3)] + [(0, 4)] * 15
    return bits_to_bytes(f)


# ---- DDS --------------------------------------------------------------------------------------------------------------------------------------

def dds(w, h, data, fourcc=b"DX10", dxgi=None):
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x80000            # caps, height, width, pixel format, linear size
    pf = struct.pack("<II4sIIIII", 32, 0x4, fourcc, 0, 0, 0, 0, 0)   # DDPF_FOURCC
    hdr = struct.pack("<IIIIIII", 124, flags, h, w, len(data), 0, 1) + b"\0" * 44 + pf + struct.pack("<IIIII", 0x1000, 0, 0, 0, 0)
    assert len(hdr) == 124
    out = b"DDS " + hdr
    if fourcc == b"DX10":
        out += struct.pack("<IIIII", dxgi, 3, 0, 1, 0)        # format, TEXTURE2D, misc, array size 1, misc2
    return out + data


# ---- KTX2 -------------------------------------------------------------------------------------------------------------------------------------

KTX2_ID = b"\xabKTX 20\xbb\r\n\x1a\n"


def dfd_rgba8_srgb():
    samples = b""
    for i, ch in enumerate((0, 1, 2, 15)):
        qual = 0x40 if ch == 15 else 0                       # alpha is linear in an sRGB format
        samples += struct.pack("<HBB4sII", i * 8, 7, ch | qual, b"\0\0\0\0", 0, 255)
    return basic_dfd(1, 2, bytes((0, 0, 0, 0)), bytes((4, 0, 0, 0, 0, 0, 0, 0)), samples)


def dfd_bc7_srgb():
    sample = struct.pack("<HBB4sII", 0, 127, 0, b"\0\0\0\0", 0, 0xFFFFFFFF)
    return basic_dfd(136, 2, bytes((3, 3, 0, 0)), bytes((16, 0, 0, 0, 0, 0, 0, 0)), sample)


def basic_dfd(model, transfer, dims, planes, samples):
    block = struct.pack("<IHHBBBB", 0, 2, 24 + len(samples), model, 1, transfer, 0) + dims + planes + samples
    return struct.pack("<I", 4 + len(block)) + block


def ktx2(w, h, vkformat, level, dfd, scheme=0, raw_len=None):
    raw_len = len(level) if raw_len is None else raw_len
    head = KTX2_ID + struct.pack("<IIIIIIIII", vkformat, 1, w, h, 0, 0, 1, 1, scheme)
    index_len = 4 * 4 + 2 * 8
    level_index_len = 24
    dfd_off = len(head) + index_len + level_index_len
    data_off = (dfd_off + len(dfd) + 15) // 16 * 16
    out = head + struct.pack("<IIIIQQ", dfd_off, len(dfd), 0, 0, 0, 0)
    out += struct.pack("<QQQ", data_off, len(level), raw_len)
    out += dfd
    out += b"\0" * (data_off - len(out))
    return out + level


def rgba8():
    return bytes(v for y in range(H) for x in range(W) for v in checker(x, y))


# ---- OpenEXR ----------------------------------------------------------------------------------------------------------------------------------

def attr(name, typ, value):
    return name.encode() + b"\0" + typ.encode() + b"\0" + struct.pack("<i", len(value)) + value


def sky_pixel(x, y, w, h):
    """Equirectangular: row 0 is straight up. Blue overhead, warm at the horizon, dark ground, a small sun."""
    v = (y + 0.5) / h                      # 0 top .. 1 bottom
    if v < 0.5:
        t = v / 0.5                        # 0 zenith .. 1 horizon
        top, hor = (0.25, 0.45, 1.0), (1.0, 0.85, 0.7)
        c = tuple(top[i] + (hor[i] - top[i]) * t * t for i in range(3))
        c = tuple(2.0 * ch for ch in c)
    else:
        c = (0.25, 0.22, 0.18)
    if (x, y) in ((w // 4, h // 4 - 1), (w // 4, h // 4)):
        c = (60.0, 55.0, 45.0)             # the sun: far brighter than 1, as an environment's sun is
    return c


def exr(w, h):
    chl = b""
    for name in ("B", "G", "R"):          # channels are stored sorted by name
        chl += name.encode() + b"\0" + struct.pack("<iB3xii", 2, 0, 1, 1)   # FLOAT, not linear, sampling 1x1
    chl += b"\0"
    head = b"\x76\x2f\x31\x01" + struct.pack("<I", 2)
    head += attr("channels", "chlist", chl)
    head += attr("compression", "compression", bytes((0,)))
    head += attr("dataWindow", "box2i", struct.pack("<iiii", 0, 0, w - 1, h - 1))
    head += attr("displayWindow", "box2i", struct.pack("<iiii", 0, 0, w - 1, h - 1))
    head += attr("lineOrder", "lineOrder", bytes((0,)))
    head += attr("pixelAspectRatio", "float", struct.pack("<f", 1.0))
    head += attr("screenWindowCenter", "v2f", struct.pack("<ff", 0.0, 0.0))
    head += attr("screenWindowWidth", "float", struct.pack("<f", 1.0))
    head += b"\0"
    chunks = []
    for y in range(h):
        px = [sky_pixel(x, y, w, h) for x in range(w)]
        data = b"".join(struct.pack("<%df" % w, *[p[c] for p in px]) for c in (2, 1, 0))   # B, G, R planes
        chunks.append(struct.pack("<ii", y, len(data)) + data)
    table_end = len(head) + 8 * h
    offsets, at = [], table_end
    for c in chunks:
        offsets.append(at)
        at += len(c)
    return head + struct.pack("<%dQ" % h, *offsets) + b"".join(chunks)


# ---- a model to show a DDS texture on ---------------------------------------------------------------------------------------------------------

WALL_OBJ = """# a 2 m square wall, textured with a BC7 DDS
mtllib wall.mtl
v -1 0 0
v 1 0 0
v 1 2 0
v -1 2 0
vt 0 0
vt 1 0
vt 1 1
vt 0 1
vn 0 0 1
usemtl checker
f 1/1/1 2/2/1 3/3/1 4/4/1
"""

WALL_MTL = """newmtl checker
Kd 1 1 1
map_Kd checker_bc7.dds
"""


def main():
    os.makedirs(OUT, exist_ok=True)
    write("checker.tga", tga())
    write("checker.psd", psd())
    write("checker_bc1.dds", dds(W, H, blocks(W, H, bc1_block), fourcc=b"DXT1"))
    write("checker_bc7.dds", dds(W, H, blocks(W, H, bc7_mode6_block), dxgi=99))
    write("glow_bc6h.dds", dds(8, 4, bc6h_mode11_block((512, 512, 512)) + bc6h_mode11_block((1023, 512, 0)), dxgi=95))
    write("checker_rgba.ktx2", ktx2(W, H, 43, rgba8(), dfd_rgba8_srgb()))
    write("checker_bc7.ktx2", ktx2(W, H, 146, blocks(W, H, bc7_mode6_block), dfd_bc7_srgb()))
    raw = rgba8()
    write("checker_zlib.ktx2", ktx2(W, H, 43, zlib.compress(raw, 9), dfd_rgba8_srgb(), scheme=3, raw_len=len(raw)))
    write("sky.exr", exr(32, 16))
    with open(os.path.join(OUT, "wall.obj"), "w", newline="\n") as f:
        f.write(WALL_OBJ)
    with open(os.path.join(OUT, "wall.mtl"), "w", newline="\n") as f:
        f.write(WALL_MTL)


if __name__ == "__main__":
    main()
