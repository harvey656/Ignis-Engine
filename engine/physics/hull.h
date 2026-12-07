// Convex hulls for the physics engine: a point cloud becomes a convex polyhedron (planar faces, unique edges, mass properties).
// Vertices are stored relative to the hull's centre of mass; `centroid` is where that centre lies in the original coordinates.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ignis {

struct HullGeom {
  struct Edge { uint32_t a, b; int32_t f0, f1; };  // f0: the face whose loop runs a->b, f1: the one running b->a (-1 if unknown)
  std::vector<float> v;         // xyz per vertex, relative to the centre of mass
  std::vector<uint32_t> fidx;   // vertex loops of all faces, counter-clockwise seen from outside
  std::vector<uint32_t> fstart; // faces + 1 entries into fidx
  std::vector<float> fn;        // outward unit normal per face (xyz)
  std::vector<float> fd;        // plane offset per face: dot(n, p) = d (positive: the centre of mass is inside)
  std::vector<Edge> edges;
  float centroid[3] = {0, 0, 0};  // centre of mass in the original coordinates
  float volume = 0;
  float principal[3] = {1, 1, 1};  // principal moments of inertia for unit density
  float axes[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // principal axes (columns), in the hull's frame
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};   // bounds
  float radius = 0;    // farthest vertex from the centre of mass
  float inradius = 0;  // smallest face distance from the centre of mass
  size_t vertex_count() const { return v.size() / 3; }
  size_t face_count() const { return fstart.empty() ? 0 : fstart.size() - 1; }
};

// Convex hull of a point cloud. Returns false if the points are (nearly) flat or collinear. Near-duplicate and interior points are dropped;
// coplanar triangles merge into polygon faces.
bool build_convex_hull(const float* xyz, size_t count, HullGeom& out);
// Recomputes everything derived from v / fidx / fstart (normals, planes, edges, bounds, mass properties). v must be centred on the COM.
void finish_hull(HullGeom& h);
// The same hull with its (COM-relative) vertices scaled per axis; centroid scales along.
HullGeom scale_hull(const HullGeom& h, const float s[3]);
// Eigen decomposition of a symmetric 3x3 matrix (row-major): eigenvalues and eigenvectors (columns of `axes`, row-major 3x3).
void principal_axes(const float m[9], float vals[3], float axes[9]);

struct DecomposeSettings {
  int resolution = 26;       // voxels along the longest side of the bounding box
  int max_hulls = 12;        // at most this many convex parts
  float concavity = 0.06f;   // a part is split further while its hull wastes more than this fraction of its volume
};
struct HullPart { HullGeom hull; float weight; };  // weight: the part's (voxel) volume, which sets its share of the mass
// Approximate convex decomposition of a closed triangle mesh: voxelise, fill, then split the worst part until every part is nearly convex or
// max_hulls is reached. Parts are in the mesh's coordinates (hull.centroid places each one). Accuracy is about one voxel.
bool decompose_mesh(const float* xyz, size_t vertex_count, const uint32_t* indices, size_t triangle_count, const DecomposeSettings& settings,
                    std::vector<HullPart>& out);

// Unit cube hull (corners at +-1) with faces ordered +x,-x,+y,-y,+z,-z.
const HullGeom& unit_box_hull();

}  // namespace ignis
