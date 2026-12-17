#!/usr/bin/env python3
"""Generates the FBX and OBJ import samples in samples/assets/import/:

  tentacle.fbx       ASCII FBX 7.4, Z-up, centimetres: a 2 m tube skinned to a three-bone chain, one blend shape ("Bulge"),
                     a Phong material with a texture (tentacle_skin.png, found by its relative name), a point light, a camera and
                     one animation stack ("Bend", 2 s) that bends the upper bones sideways (about the bones' Y).
  tentacle_skin.png  64x64 striped texture
  crate.obj/.mtl     a 1 m cube (Y-up metres, as OBJ has no units) with two materials: "wood" (crate_wood.png) on the sides
                     and "metal" (plain colour) on the top and bottom
  crate_wood.png     64x64 plank texture
  crate_bc.obj/.mtl  the crate again with a plank normal map (crate_normal.png); its sidecar compresses the textures (BC7 colour,
                     BC5 normals)
  lod_sphere.obj     a 1 m radius UV sphere, 48x24 segments with a UV seam, smooth normals; its sidecar (lod_sphere.obj.import.json)
                     turns on three generated levels of detail and a convex-hull collider (docs/IMPORTING.md)

Run: python3 tools/make_import_samples.py"""
import math, os, struct, zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "samples", "assets", "import")
os.makedirs(OUT, exist_ok=True)


def png(path, w, h, pixel):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw += bytes(pixel(x, y))
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(data)


def fmt(v):
    s = ("%.6f" % v).rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def arr(name, values, indent="\t\t"):
    return "%s%s: *%d {\n%s\ta: %s\n%s}\n" % (indent, name, len(values), indent, ",".join(fmt(v) if isinstance(v, float) else str(v) for v in values), indent)


# ---------------- textures ----------------
png(os.path.join(OUT, "tentacle_skin.png"), 64, 64,
    lambda x, y: (150, 60, 170) if (y // 8) % 2 == 0 else (230, 150, 200))
png(os.path.join(OUT, "crate_wood.png"), 64, 64,
    lambda x, y: (0x5a, 0x3a, 0x1e) if (y % 16) in (0, 15) or x in (0, 63) else
    (0x9c + (x * 7 + y * 3) % 12, 0x6a + (x * 5) % 9, 0x38))
def plank_normal(x, y):   # grooves between the planks (every 16 rows) and down the sides: tangent-space normals
    ny = -0.7 if y % 16 == 0 else 0.7 if y % 16 == 15 else 0.0
    nx = -0.7 if x == 0 else 0.7 if x == 63 else 0.0
    l = math.sqrt(nx * nx + ny * ny + 1.0)
    return tuple(int(round((c / l * 0.5 + 0.5) * 255)) for c in (nx, ny, 1.0))
png(os.path.join(OUT, "crate_normal.png"), 64, 64, plank_normal)

# ---------------- tentacle.fbx ----------------
H, R, SIDES, RINGS, BONES = 200.0, 15.0, 8, 9, 3   # centimetres; Z is up
SEG = H / BONES
ctrl, uvs, normals = [], [], []
for r in range(RINGS):
    z = H * r / (RINGS - 1)
    rad = R * (1.0 - 0.6 * r / (RINGS - 1))          # tapers towards the tip
    for s in range(SIDES + 1):                        # one extra column for the UV seam
        a = 2 * math.pi * s / SIDES
        ctrl += [rad * math.cos(a), rad * math.sin(a), z]
        normals += [math.cos(a), math.sin(a), 0.0]
        uvs += [s / SIDES, r / (RINGS - 1)]
poly = []
for r in range(RINGS - 1):
    for s in range(SIDES):
        a, b = r * (SIDES + 1) + s, r * (SIDES + 1) + s + 1
        c, d = a + SIDES + 1, b + SIDES + 1
        poly += [a, b, d, -(c + 1)]                   # counter-clockwise seen from outside; last index is ~index
nverts = len(ctrl) // 3

# skin: blend linearly between the centres of neighbouring bones
weights = [[] for _ in range(BONES)]
for v in range(nverts):
    t = ctrl[v * 3 + 2] / SEG - 0.5
    i = min(max(int(math.floor(t)), 0), BONES - 2)
    f = min(max(t - i, 0.0), 1.0)
    for bone, w in ((i, 1 - f), (i + 1, f)):
        if w > 1e-4:
            weights[bone].append((v, w))

# blend shape "Bulge": the middle rings push outwards by up to 10 cm
bulge_idx, bulge_off = [], []
for v in range(nverts):
    x, y, z = ctrl[v * 3:v * 3 + 3]
    k = max(0.0, 1.0 - abs(z - H / 2) / (H / 4))
    if k > 0:
        l = math.hypot(x, y)
        bulge_idx.append(v)
        bulge_off += [10.0 * k * x / l, 10.0 * k * y / l, 0.0]

KT = 46186158000                                       # FBX time units per second
ids = {n: 1000 + i for i, n in enumerate([
    "geo", "mesh", "mat", "tex", "bone0", "bone1", "bone2", "attr0", "attr1", "attr2", "skin", "cl0", "cl1", "cl2",
    "light", "lightattr", "cam", "camattr", "stack", "layer", "cn1", "cn2", "cv1", "cv2", "morpher", "chan", "shape", "video"])}

o = []
o.append("; FBX 7.4.0 project file\n; Ignis Engine import sample (tools/make_import_samples.py)\n\n")
o.append("FBXHeaderExtension:  {\n\tFBXHeaderVersion: 1003\n\tFBXVersion: 7400\n\tCreator: \"Ignis sample generator\"\n}\n")
o.append("GlobalSettings:  {\n\tVersion: 1000\n\tProperties70:  {\n"
         "\t\tP: \"UpAxis\", \"int\", \"Integer\", \"\",2\n\t\tP: \"UpAxisSign\", \"int\", \"Integer\", \"\",1\n"
         "\t\tP: \"FrontAxis\", \"int\", \"Integer\", \"\",1\n\t\tP: \"FrontAxisSign\", \"int\", \"Integer\", \"\",-1\n"
         "\t\tP: \"CoordAxis\", \"int\", \"Integer\", \"\",0\n\t\tP: \"CoordAxisSign\", \"int\", \"Integer\", \"\",1\n"
         "\t\tP: \"UnitScaleFactor\", \"double\", \"Number\", \"\",1\n"
         "\t\tP: \"TimeMode\", \"enum\", \"\", \"\",6\n"
         "\t\tP: \"TimeSpanStart\", \"KTime\", \"Time\", \"\",0\n\t\tP: \"TimeSpanStop\", \"KTime\", \"Time\", \"\",%d\n"
         "\t}\n}\n" % (2 * KT))
o.append("Objects:  {\n")
# geometry
o.append("\tGeometry: %d, \"Geometry::Tentacle\", \"Mesh\" {\n" % ids["geo"])
o.append(arr("Vertices", ctrl))
o.append(arr("PolygonVertexIndex", poly))
o.append("\t\tGeometryVersion: 124\n")
o.append("\t\tLayerElementNormal: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"\"\n\t\t\tMappingInformationType: \"ByVertice\"\n"
         "\t\t\tReferenceInformationType: \"Direct\"\n" + arr("Normals", normals, "\t\t\t") + "\t\t}\n")
o.append("\t\tLayerElementUV: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"UVMap\"\n\t\t\tMappingInformationType: \"ByVertice\"\n"
         "\t\t\tReferenceInformationType: \"Direct\"\n" + arr("UV", uvs, "\t\t\t") + "\t\t}\n")
o.append("\t\tLayerElementMaterial: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"\"\n\t\t\tMappingInformationType: \"AllSame\"\n"
         "\t\t\tReferenceInformationType: \"IndexToDirect\"\n" + arr("Materials", [0], "\t\t\t") + "\t\t}\n")
o.append("\t\tLayer: 0 {\n\t\t\tVersion: 100\n")
for t in ("LayerElementNormal", "LayerElementUV", "LayerElementMaterial"):
    o.append("\t\t\tLayerElement:  {\n\t\t\t\tType: \"%s\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n" % t)
o.append("\t\t}\n\t}\n")
o.append("\tGeometry: %d, \"Geometry::Bulge\", \"Shape\" {\n\t\tVersion: 100\n" % ids["shape"])
o.append(arr("Indexes", bulge_idx))
o.append(arr("Vertices", bulge_off))
o.append("\t}\n")


def model(key, name, kind, t=(0, 0, 0), r=(0, 0, 0)):
    o.append("\tModel: %d, \"Model::%s\", \"%s\" {\n\t\tVersion: 232\n\t\tProperties70:  {\n" % (ids[key], name, kind))
    o.append("\t\t\tP: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",%s\n" % ",".join(fmt(float(v)) for v in t))
    o.append("\t\t\tP: \"Lcl Rotation\", \"Lcl Rotation\", \"\", \"A\",%s\n" % ",".join(fmt(float(v)) for v in r))
    o.append("\t\t}\n\t\tShading: T\n\t\tCulling: \"CullingOff\"\n\t}\n")


model("mesh", "Tentacle", "Mesh")
model("bone0", "Root", "LimbNode")
model("bone1", "Middle", "LimbNode", (0, 0, SEG))
model("bone2", "Tip", "LimbNode", (0, 0, SEG))
model("light", "Lamp", "Light", (100, -50, 150))
model("cam", "View", "Camera", (0, -400, 100), (90, 0, 90))   # FBX cameras look down +X: turn to look along +Y with Z up
for i in range(BONES):
    o.append("\tNodeAttribute: %d, \"NodeAttribute::\", \"LimbNode\" {\n\t\tProperties70:  {\n"
             "\t\t\tP: \"Size\", \"double\", \"Number\", \"\",%s\n\t\t}\n\t\tTypeFlags: \"Skeleton\"\n\t}\n" % (ids["attr%d" % i], fmt(SEG)))
o.append("\tNodeAttribute: %d, \"NodeAttribute::Lamp\", \"Light\" {\n\t\tProperties70:  {\n"
         "\t\t\tP: \"LightType\", \"enum\", \"\", \"\",0\n\t\t\tP: \"Color\", \"Color\", \"\", \"A\",1,0.85,0.7\n"
         "\t\t\tP: \"Intensity\", \"Number\", \"\", \"A\",250\n\t\t}\n\t\tTypeFlags: \"Light\"\n\t}\n" % ids["lightattr"])
o.append("\tNodeAttribute: %d, \"NodeAttribute::View\", \"Camera\" {\n\t\tProperties70:  {\n"
         "\t\t\tP: \"AspectWidth\", \"double\", \"Number\", \"\",16\n\t\t\tP: \"AspectHeight\", \"double\", \"Number\", \"\",9\n"
         "\t\t\tP: \"ApertureMode\", \"enum\", \"\", \"\",2\n\t\t\tP: \"FieldOfView\", \"FieldOfView\", \"\", \"A\",50\n"
         "\t\t\tP: \"NearPlane\", \"double\", \"Number\", \"\",10\n\t\t\tP: \"FarPlane\", \"double\", \"Number\", \"\",10000\n"
         "\t\t}\n\t\tTypeFlags: \"Camera\"\n\t}\n" % ids["camattr"])
o.append("\tMaterial: %d, \"Material::TentacleSkin\", \"\" {\n\t\tVersion: 102\n\t\tShadingModel: \"phong\"\n\t\tMultiLayer: 0\n"
         "\t\tProperties70:  {\n\t\t\tP: \"DiffuseColor\", \"Color\", \"\", \"A\",0.5,0.5,0.5\n"
         "\t\t\tP: \"DiffuseFactor\", \"Number\", \"\", \"A\",1\n\t\t\tP: \"SpecularColor\", \"Color\", \"\", \"A\",0.2,0.2,0.2\n"
         "\t\t\tP: \"Shininess\", \"Number\", \"\", \"A\",20\n\t\t}\n\t}\n" % ids["mat"])
o.append("\tVideo: %d, \"Video::tentacle_skin\", \"Clip\" {\n\t\tType: \"Clip\"\n\t\tFileName: \"C:/nowhere/textures/tentacle_skin.png\"\n"
         "\t\tRelativeFilename: \"tentacle_skin.png\"\n\t}\n" % ids["video"])
o.append("\tTexture: %d, \"Texture::tentacle_skin\", \"\" {\n\t\tType: \"TextureVideoClip\"\n\t\tVersion: 202\n"
         "\t\tTextureName: \"Texture::tentacle_skin\"\n\t\tMedia: \"Video::tentacle_skin\"\n"
         "\t\tFileName: \"C:/nowhere/textures/tentacle_skin.png\"\n\t\tRelativeFilename: \"tentacle_skin.png\"\n\t}\n" % ids["tex"])
# skin
o.append("\tDeformer: %d, \"Deformer::\", \"Skin\" {\n\t\tVersion: 101\n\t\tLink_DeformAcuracy: 50\n\t}\n" % ids["skin"])
for i in range(BONES):
    vi = [v for v, _ in weights[i]]
    vw = [float(w) for _, w in weights[i]]
    link = [1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, SEG * i, 1.0]   # bone's global bind matrix (column-major rows of 4)
    link = [float(x) for x in link]
    o.append("\tDeformer: %d, \"SubDeformer::\", \"Cluster\" {\n\t\tVersion: 100\n\t\tUserData: \"\", \"\"\n" % ids["cl%d" % i])
    o.append(arr("Indexes", vi) + arr("Weights", vw))
    mesh_to_bone = [1.0, 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., -SEG * i + 0.0, 1.]   # Transform: mesh -> bone at bind time
    o.append(arr("Transform", mesh_to_bone) + arr("TransformLink", link))
    o.append("\t}\n")
# blend shape
o.append("\tDeformer: %d, \"Deformer::Morpher\", \"BlendShape\" {\n\t\tVersion: 100\n\t}\n" % ids["morpher"])
o.append("\tDeformer: %d, \"SubDeformer::Bulge\", \"BlendShapeChannel\" {\n\t\tVersion: 100\n\t\tDeformPercent: 0\n"
         "\t\tFullWeights: *1 {\n\t\t\ta: 100\n\t\t}\n\t}\n" % ids["chan"])
# animation: bend Middle and Tip about Y (sideways): 0 -> 35 deg at 1 s -> 0 at 2 s
o.append("\tAnimationStack: %d, \"AnimStack::Bend\", \"\" {\n\t\tProperties70:  {\n"
         "\t\t\tP: \"LocalStop\", \"KTime\", \"Time\", \"\",%d\n\t\t\tP: \"ReferenceStop\", \"KTime\", \"Time\", \"\",%d\n"
         "\t\t}\n\t}\n" % (ids["stack"], 2 * KT, 2 * KT))
o.append("\tAnimationLayer: %d, \"AnimLayer::Base Layer\", \"\" {\n\t}\n" % ids["layer"])
for cn in ("cn1", "cn2"):
    o.append("\tAnimationCurveNode: %d, \"AnimCurveNode::R\", \"\" {\n\t\tProperties70:  {\n"
             "\t\t\tP: \"d|X\", \"Number\", \"\", \"A\",0\n\t\t\tP: \"d|Y\", \"Number\", \"\", \"A\",0\n"
             "\t\t\tP: \"d|Z\", \"Number\", \"\", \"A\",0\n\t\t}\n\t}\n" % ids[cn])
for cv in ("cv1", "cv2"):
    o.append("\tAnimationCurve: %d, \"AnimCurve::\", \"\" {\n\t\tDefault: 0\n\t\tKeyVer: 4009\n" % ids[cv])
    o.append(arr("KeyTime", [0, KT, 2 * KT]) + arr("KeyValueFloat", [0.0, 35.0, 0.0]))
    o.append(arr("KeyAttrFlags", [4]) + arr("KeyAttrDataFloat", [0, 0, 0, 0]) + arr("KeyAttrRefCount", [3]))
    o.append("\t}\n")
o.append("}\n")
# connections
c = ["Connections:  {\n"]
def oo(a, b): c.append("\tC: \"OO\",%d,%d\n" % (ids[a] if isinstance(a, str) else a, ids[b] if isinstance(b, str) else b))
def op(a, b, p): c.append("\tC: \"OP\",%d,%d, \"%s\"\n" % (ids[a], ids[b], p))
for m in ("mesh", "bone0", "light", "cam"):
    oo(m, 0)
oo("bone1", "bone0"); oo("bone2", "bone1")
oo("geo", "mesh"); oo("mat", "mesh")
for i in range(BONES):
    oo("attr%d" % i, "bone%d" % i)
oo("lightattr", "light"); oo("camattr", "cam")
op("tex", "mat", "DiffuseColor"); oo("video", "tex")
oo("skin", "geo")
for i in range(BONES):
    oo("cl%d" % i, "skin"); oo("bone%d" % i, "cl%d" % i)
oo("morpher", "geo"); oo("chan", "morpher"); oo("shape", "chan")
oo("layer", "stack")
for cn, cv, bone in (("cn1", "cv1", "bone1"), ("cn2", "cv2", "bone2")):
    oo(cn, "layer"); op(cn, bone, "Lcl Rotation"); op(cv, cn, "d|Y")
c.append("}\n")
with open(os.path.join(OUT, "tentacle.fbx"), "w", newline="\n") as f:
    f.write("".join(o) + "".join(c))

# ---------------- crate.obj / crate.mtl ----------------
with open(os.path.join(OUT, "crate.mtl"), "w", newline="\n") as f:
    f.write("# Ignis Engine import sample (tools/make_import_samples.py)\n"
            "newmtl wood\nKd 1 1 1\nKs 0.1 0.1 0.1\nNs 10\nmap_Kd crate_wood.png\n\n"
            "newmtl metal\nKd 0.35 0.37 0.4\nKs 0.8 0.8 0.8\nNs 200\nPm 1\nPr 0.3\n")
P = [(-0.5, 0, -0.5), (0.5, 0, -0.5), (0.5, 0, 0.5), (-0.5, 0, 0.5), (-0.5, 1, -0.5), (0.5, 1, -0.5), (0.5, 1, 0.5), (-0.5, 1, 0.5)]
lines = ["# Ignis Engine import sample (tools/make_import_samples.py): a 1 m crate standing on the origin\n",
         "mtllib crate.mtl\no Crate\n"]
lines += ["v %s %s %s\n" % tuple(fmt(float(x)) for x in p) for p in P]
lines += ["vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"]
lines += ["vn 0 0 1\nvn 1 0 0\nvn 0 0 -1\nvn -1 0 0\nvn 0 1 0\nvn 0 -1 0\n"]
lines.append("usemtl wood\n")
for vs, n in (((4, 3, 7, 8), 1), ((3, 2, 6, 7), 2), ((2, 1, 5, 6), 3), ((1, 4, 8, 5), 4)):   # counter-clockwise from outside
    lines.append("f " + " ".join("%d/%d/%d" % (v, t + 1, n) for t, v in enumerate(vs)) + "\n")
lines.append("usemtl metal\n")
lines.append("f " + " ".join("%d/%d/5" % (v, t + 1) for t, v in enumerate((8, 7, 6, 5))) + "\n")
lines.append("f " + " ".join("%d/%d/6" % (v, t + 1) for t, v in enumerate((1, 2, 3, 4))) + "\n")
with open(os.path.join(OUT, "crate.obj"), "w", newline="\n") as f:
    f.write("".join(lines))
# crate_bc: the same cube with a normal map, imported with block compression
with open(os.path.join(OUT, "crate_bc.mtl"), "w", newline="\n") as f:
    f.write("# Ignis Engine import sample (tools/make_import_samples.py)\n"
            "newmtl wood\nKd 1 1 1\nKs 0.1 0.1 0.1\nNs 10\nmap_Kd crate_wood.png\nnorm crate_normal.png\n\n"
            "newmtl metal\nKd 0.35 0.37 0.4\nKs 0.8 0.8 0.8\nNs 200\nPm 1\nPr 0.3\n")
with open(os.path.join(OUT, "crate_bc.obj"), "w", newline="\n") as f:
    f.write("".join(lines).replace("mtllib crate.mtl", "mtllib crate_bc.mtl").replace("a 1 m crate", "a 1 m crate with compressed textures"))
with open(os.path.join(OUT, "crate_bc.obj.import.json"), "w", newline="\n") as f:
    f.write('{\n  "format": "ignis-import",\n  "version": 1,\n  "texture_compression": "high"\n}\n')
print("wrote", os.path.normpath(OUT))


# ---------------- lod_sphere.obj (+ import sidecar with LODs) ----------------
SEG, RINGS = 48, 24
lines = ["# Ignis LOD sample: UV sphere %dx%d (tools/make_import_samples.py)\n" % (SEG, RINGS)]
for r in range(RINGS + 1):
    for sg in range(SEG + 1):
        th, ph = math.pi * r / RINGS, 2 * math.pi * (sg % SEG) / SEG
        x, y, z = math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph)
        if r == 0 or r == RINGS: x, z = 0.0, 0.0
        lines.append("v %s %s %s\n" % (fmt(x), fmt(y), fmt(z)))
for r in range(RINGS + 1):
    for sg in range(SEG + 1):
        lines.append("vt %s %s\n" % (fmt(sg / SEG), fmt(1 - r / RINGS)))
for r in range(RINGS + 1):
    for sg in range(SEG + 1):
        th, ph = math.pi * r / RINGS, 2 * math.pi * (sg % SEG) / SEG
        lines.append("vn %s %s %s\n" % (fmt(math.sin(th) * math.cos(ph)), fmt(math.cos(th)), fmt(math.sin(th) * math.sin(ph))))
for r in range(RINGS):
    for sg in range(SEG):
        a = r * (SEG + 1) + sg + 1
        b, c_, d = a + 1, a + SEG + 1, a + SEG + 2
        if r > 0: lines.append("f %d/%d/%d %d/%d/%d %d/%d/%d\n" % (a, a, a, b, b, b, c_, c_, c_))
        if r < RINGS - 1: lines.append("f %d/%d/%d %d/%d/%d %d/%d/%d\n" % (b, b, b, d, d, d, c_, c_, c_))
with open(os.path.join(OUT, "lod_sphere.obj"), "w", newline="\n") as f:
    f.write("".join(lines))
with open(os.path.join(OUT, "lod_sphere.obj.import.json"), "w", newline="\n") as f:
    f.write('{\n  "format": "ignis-import",\n  "version": 1,\n  "collision": "hull",\n  "lods": 3,\n  "lod_reduction": 0.5,\n  "lod_screen_size": 0.4\n}\n')
