// Brushes: convex solids made of planes, for blocking out levels (docs/BRUSHES.md). A brush adds solid space or subtracts it (carves a room out of
// earlier brushes); the CSG here turns an ordered list of brushes into the visible faces of the result, so internal faces disappear and a subtracted
// brush leaves walls where it cut. Plain geometry, no ECS (brush_scene.h puts it into the scene).
//
// A brush is at most kMaxBrushFaces planes in its local space, each with an outward unit normal n and a distance d (points p on the plane: dot(n, p) == d;
// inside the brush: dot(n, p) < d for every plane). Each face has a material (an index into SceneAssets::materials, kNoAsset = the default grid
// material) and texture alignment: texture coordinates are projected from the face's dominant axis in the brush's local space ("world aligned" while the
// brush is not rotated; the texture moves with the brush), rotated, scaled (metres per repeat) and shifted (in repeats).
#pragma once
#include <cstdint>
#include <vector>

#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis::brush {

inline constexpr uint32_t kMaxBrushFaces = 32;
enum class BrushOp : uint32_t { Add = 0, Subtract = 1 };

// The component (brush_scene.h registers it): flat arrays so it is plain data with a fixed scene schema.
struct Brush {
  uint32_t face_count = 0;
  uint32_t op = 0;          // BrushOp
  uint32_t order = 0;       // CSG order: lower first (ties: entity index); a subtraction carves only brushes before it
  uint32_t collide = 1;     // 1: its visible faces get a static mesh collider
  float planes[kMaxBrushFaces * 4] = {};       // per face: nx, ny, nz, d (local space, outward unit normal)
  uint32_t materials[kMaxBrushFaces] = {};     // per face: SceneAssets material index (kNoAsset: the default grid material)
  float uv[kMaxBrushFaces * 5] = {};           // per face: shift u, shift v (repeats), scale u, scale v (metres per repeat; 0 = 1), rotation (degrees)
};

struct FaceUV {
  float shift[2] = {0.f, 0.f};
  float scale[2] = {1.f, 1.f};
  float rotation = 0.f;
};

struct Vec3d { double x = 0, y = 0, z = 0; };

// ---- building brushes (all centred on the local origin unless noted; `material` for every face) ----
// Appends a face; false when the brush is full or the normal is zero (the normal is normalised).
bool add_face(Brush& b, const float n[3], float d, uint32_t material = kNoAsset, const FaceUV& uv = {});
Brush make_box(const float half[3], uint32_t material = kNoAsset);
// A ramp: the box's bottom and back (-x) faces, rising from the front-bottom edge (+x, -y) to the back-top edge (-x, +y).
Brush make_wedge(const float half[3], uint32_t material = kNoAsset);
// Axis +y, `sides` 3..(kMaxBrushFaces - 2), radius to the corners.
Brush make_cylinder(float radius, float half_height, uint32_t sides, uint32_t material = kNoAsset);
// A cone / pyramid: base at -half_height, apex at +half_height; `sides` 3..(kMaxBrushFaces - 1).
Brush make_cone(float radius, float half_height, uint32_t sides, uint32_t material = kNoAsset);
// Stairs are not convex: one box per step, going up along +x from the origin (each `width` along z, the whole flight `length` x `height`).
std::vector<Brush> make_stairs(float length, float height, float width, uint32_t steps, uint32_t material = kNoAsset);

// ---- reading them ----
FaceUV face_uv(const Brush& b, uint32_t face);
void set_face_uv(Brush& b, uint32_t face, const FaceUV& uv);
// The convex polygon of a face (local space, counter-clockwise seen from outside); empty when the plane does not touch the solid (a redundant plane).
std::vector<Vec3d> face_polygon(const Brush& b, uint32_t face);
// A usable brush: finite planes, at least four faces with a polygon, a volume.
bool brush_valid(const Brush& b);
// Local-space bounds of its corners; false for an invalid brush.
bool brush_bounds(const Brush& b, float mn[3], float mx[3]);
// Strictly inside (by more than eps on every plane).
bool point_inside(const Brush& b, const float p[3], float eps = 0.f);
// Texture coordinates of a local point on a face of normal n with the face's alignment.
void face_texcoord(const float n[3], const FaceUV& uv, const float p[3], float out[2]);

// ---- CSG ----
struct CsgBrush {
  const Brush* brush = nullptr;
  Mat4 world;            // brush local -> world
  bool want = true;      // build its faces (false: it only takes part, as a neighbour of the ones wanted)
};
struct CsgPolygon {
  uint32_t face = 0;               // the brush face it comes from
  std::vector<Vec3d> world;        // convex, counter-clockwise seen from the side it faces
  float normal[3] = {0, 1, 0};     // world, the way it faces (a subtraction's faces face into the hole)
};
struct CsgStats {
  uint32_t brushes = 0, built = 0, fragments = 0, visible = 0;
};
// `in` in CSG order (sort by Brush::order before). Returns, for every brush, its visible polygons in world space (empty for those not wanted or
// fully hidden). A face fragment is visible when the result is solid just behind it and empty just in front; of two coincident faces facing the
// same way the later brush keeps it.
std::vector<std::vector<CsgPolygon>> csg(const std::vector<CsgBrush>& in, CsgStats* stats = nullptr);

// Triangulates the polygons of one brush into a mesh in the brush's local space: one submesh per material (face materials past `material_count`, and kNoAsset, use
// `default_material`), flat normals, texture coordinates from the local position (`world_to_local` is the inverse of the brush's world matrix).
MeshData brush_mesh(const Brush& b, const std::vector<CsgPolygon>& polys, const Mat4& world_to_local, uint32_t material_count, uint32_t default_material);

}  // namespace ignis::brush
