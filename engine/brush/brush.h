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

// The shapes the editor draws, fitted into a local box from mn to mx (stairs: several brushes, rising along +x). `sides` for cylinders and cones.
enum class BrushShape : uint32_t { Box = 0, Wedge = 1, Cylinder = 2, Cone = 3, Stairs = 4, Count = 5 };
const char* shape_name(BrushShape s);
std::vector<Brush> make_shape(BrushShape s, const float mn[3], const float mx[3], uint32_t sides = 12, uint32_t steps = 8, uint32_t material = kNoAsset);

// ---- editing ----
// Moves face `face` along its normal by `delta` (positive: outward, the brush grows). False, and the brush unchanged, when the result would not be a
// valid solid (it would turn inside out or lose a face) or `face` is out of range.
bool move_face(Brush& b, uint32_t face, float delta);
// Shifts every plane so the brush moves by `offset` in its local space (to re-centre a brush on its entity origin).
void translate_brush(Brush& b, const float offset[3]);
// Alignment that fits the texture once across the face (scale = the face's extent along u / v), its corner at the face's corner.
FaceUV fit_face_uv(const Brush& b, uint32_t face);

// ---- vertex editing (stage 2) ----
// A brush is its planes, but it can be edited by its corners: these give the corners and edges, and rebuild a brush as the convex hull of points.
// The unique corners of a valid brush (local space), in a fixed order (by face, then around each face); empty when it is not valid.
std::vector<Vec3d> brush_vertices(const Brush& b);
struct BrushEdge { uint32_t a = 0, b = 0; };   // indices into brush_vertices()
std::vector<BrushEdge> brush_edges(const Brush& b, const std::vector<Vec3d>& verts);
// Indices into `verts` of a face's corners, around the face (empty when the face has no polygon).
std::vector<uint32_t> face_vertices(const Brush& b, uint32_t face, const std::vector<Vec3d>& verts);
// The convex hull of `pts` as a brush (planes in local space). Each face takes the material and alignment of the face of `like` that faces most nearly
// the same way (faces lying on a plane of `like` keep its index order first); op, order and collide come from `like`. False when the points span no
// volume or the hull needs more than kMaxBrushFaces faces.
bool brush_from_points(const std::vector<Vec3d>& pts, const Brush& like, Brush* out);
// Moves the corners `which` (indices into brush_vertices(b)) by `delta` (local) and rebuilds the brush around all corners. False, and b unchanged, when
// the result is not a valid solid, needs too many faces, or a corner would end up inside it (the shape would no longer be convex there).
bool move_vertices(Brush& b, const std::vector<uint32_t>& which, const float delta[3]);
// A new brush pulled out of face `face`: the face's polygon swept `distance` along its outward normal (a prism on top of the face). The faces copy the
// brush's materials and alignment (the cap and base copy the face's own). False for a face without a polygon or a distance under 1 mm.
bool extrude_face(const Brush& b, uint32_t face, float distance, Brush* out);
// Cuts a brush by the plane dot(n, p) == d (local): `back` is the part with dot(n, p) < d, `front` the rest. Each new face copies the face that faces
// most nearly the same way. Returns a mask: 1 when `back` holds part of the brush, 2 when `front` does (3: the plane really cuts it; a plane that
// misses gives the whole brush on one side).
uint32_t clip_brush(const Brush& b, const float n[3], float d, Brush* back, Brush* front);
// Drops faces whose plane does not touch the solid (after cuts) and repeated planes, keeping the order of the rest.
void compact_brush(Brush& b);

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
// Ray against a brush placed by `world` (o, d in world space; d need not be unit length: t is in units of d). Enter / exit distances along the ray and
// the faces there; a ray that starts inside has t_enter 0 and face_enter ~0u. False when it misses, the brush is behind, or the brush is not valid.
struct BrushRayHit { float t_enter = 0, t_exit = 0; uint32_t face_enter = ~0u, face_exit = ~0u; };
bool ray_brush(const Brush& b, const Mat4& world, const float o[3], const float d[3], BrushRayHit* hit);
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
