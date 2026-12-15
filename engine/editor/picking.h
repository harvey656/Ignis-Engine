// CPU picking against the editor document: ray from a pixel, then the nearest entity hit.
#pragma once
#include <functional>
#include <cstdint>

#include "editor/document.h"

namespace ignis::editor {

struct Ray {
  float origin[3] = {0, 0, 0};
  float dir[3] = {0, 0, -1};  // unit length
};

// Ray through normalized viewport coordinates (x,y in [0,1], y down) for a view/projection pair.
// Returns false if the matrices are not invertible.
bool ray_from_viewport(const Mat4& view, const Mat4& proj, float x, float y, Ray* out);

struct PickHit {
  uint64_t uid = 0;
  float distance = 0;  // along the ray (world units)
};

// Needs up-to-date WorldMatrix components (Document::update()). Meshes are tested triangle-exact (after an AABB
// test per submesh); entities without a mesh (cameras, empties) are picked by a small sphere whose size scales with
// distance so it stays clickable. Returns uid 0 when nothing is hit. Entities for which `skip` returns true are ignored (hidden / locked ones).
PickHit pick(Document& doc, const Ray& ray, const std::function<bool(uint64_t uid)>& skip = {});

// Ray vs triangle (Moller-Trumbore, double sided); returns false on miss, t >= 0 on hit.
bool ray_triangle(const float o[3], const float d[3], const float a[3], const float b[3], const float c[3], float* t);

}  // namespace ignis::editor
