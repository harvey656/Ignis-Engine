// Levels of detail for imported meshes: quadric edge-collapse simplification that only re-points triangles at existing vertices, so every LOD
// is an index list over the original vertex buffer (no new vertices, skins and morph targets keep working, one draw is just a different range).
//
// Collapses work on welded positions, so UV and normal seams do not stop the simplification: a vertex at the collapsing position takes the vertex
// at the target that it shares a triangle on the collapsing edge with (its side of the seam). A collapse that would move a vertex with no such
// partner (a seam vertex leaving its seam), or merge two seam copies into one, is refused: seams keep their place. Flat-shaded meshes (every
// triangle its own vertices) therefore cannot be simplified. Open borders only slide along themselves; non-manifold edges stay put; no triangle may flip.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "asset/gltf.h"

namespace ignis {

struct LodOptions {
  uint32_t levels = 3;        // LODs to make (beyond the full mesh), at most 8
  float reduction = 0.5f;     // triangles kept per level (0.05..0.95): LOD l targets full * reduction^l
  float screen_size = 0.4f;   // LOD 1 is drawn below this screen size (bounding-sphere diameter / viewport height); each further level halves it
  uint32_t min_triangles = 8; // a level is not made below this many triangles
};

struct LodLevel {
  std::vector<uint32_t> indices;   // triangle list over the same vertices
  float error = 0.f;               // largest distance (object units, approximate) a collapse moved the surface
};

// Simplifies one triangle list. `normals` and `uvs` may be null; seams come from the vertex split, so they are not read today (kept for later
// attribute-aware costs). Fewer levels come back when a level
// would not drop at least 15% of the triangles of the one before (the mesh is already as simple as the rules allow).
std::vector<LodLevel> simplify_lods(const float* positions, const float* normals, const float* uvs, size_t vertex_count, const std::vector<uint32_t>& indices,
                                    const LodOptions& opt);

// Fills gltf::Primitive::lods for every primitive of the asset (screen sizes from `opt`). Returns the number of LOD levels made in total.
size_t generate_lods(gltf::Asset& asset, const LodOptions& opt);

}  // namespace ignis
