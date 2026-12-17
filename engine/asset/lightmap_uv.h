// Lightmap UVs for imported meshes: a second UV set (glTF TEXCOORD_1, gltf::Primitive::uv1) in which no two triangles overlap, every chart
// keeps `padding` texels of space around it at the target resolution, and texel density is nearly even (charts are laid out in
// object units, then the whole layout is scaled into 0..1; faces slanted against their chart axis shrink by up to 1/sqrt(3)).
//
// Charts: triangles are grouped by the axis their face normal points along most (6 directions) and then by connectivity (shared welded
// edges); each chart is projected along its axis (no triangle flips), turned so its principal axis is horizontal, and shelf-packed largest
// first. Vertices used by several charts are split (all their attributes, morph deltas and skin data are copied), so the vertex count grows;
// index lists keep their order. A planar projection can fold over itself on a chart that winds around (a spiral): such triangles still
// overlap. The engine has no lightmap baker yet: the UVs are stored for one (MeshData::uv1) and exported with the model.
#pragma once
#include <cstddef>
#include <cstdint>

#include "asset/gltf.h"

namespace ignis {

struct LightmapUvOptions {
  uint32_t resolution = 256;   // the lightmap size the padding is measured for (texels along a side)
  float padding = 2.f;         // texels between charts (and to the border)
};

struct LightmapUvStats {
  uint32_t charts = 0;
  uint32_t split_vertices = 0;   // vertices added by splitting along chart borders
  float utilization = 0.f;       // chart area / atlas area (0..1)
};

// Replaces p.uv1. False (p untouched) for a primitive without triangles or with zero area.
bool generate_lightmap_uvs(gltf::Primitive& p, const LightmapUvOptions& opt = {}, LightmapUvStats* stats = nullptr);
// Every primitive of the asset; returns how many got UVs. Run it before LOD generation (LODs index the split vertices).
size_t generate_lightmap_uvs(gltf::Asset& asset, const LightmapUvOptions& opt = {});

}  // namespace ignis
