// Cluster geometry (the "virtualized geometry" core): a mesh is split into small clusters (at most kMaxClusterTris triangles) and a hierarchy of simplified
// clusters is built above them (groups of ~4 clusters are merged, simplified by about half with their border locked, and split again), so any camera can draw a
// *cut* through the hierarchy: coarse clusters far away, the original triangles close up, with no cracks between clusters of different detail and a
// bounded screen-space error. The cut is chosen per cluster with no traversal: a cluster is drawn when its own error is below the threshold on screen and its
// parent's is not. That makes the selection a data-parallel test (CPU reference here, compute shader in the renderers).
//
// Every cluster stores its own error and bounding sphere and its parent group's; the sphere / error of a group are shared by all clusters made from it and by all
// its children, which is what makes neighbouring decisions agree (the border vertices stay put, so the surfaces still meet).
#pragma once
#include <cstdint>
#include <limits>
#include <vector>

#include "render/scene_assets.h"

namespace ignis::cluster {

constexpr uint32_t kMaxClusterTris = 124;

struct Cluster {
  uint32_t first_index = 0, index_count = 0;   // into ClusterMesh::indices (whole triangles)
  float center[3] = {}, radius = 0.f;          // bounding sphere (of the group it was simplified in; own bounds for leaves)
  float error = 0.f;                           // object-space geometric error of this cluster vs the original surface (0 for leaves)
  float parent_center[3] = {}, parent_radius = 0.f;
  float parent_error = std::numeric_limits<float>::max();  // error of the cluster level above (max for roots: nothing coarser exists)
  uint32_t level = 0;                          // 0 = original triangles
  uint32_t material = 0;                       // SubMesh material of the source triangles
};

struct ClusterMesh {
  std::vector<Vertex> vertices;                // the source mesh's vertices, unchanged: simplification only re-points triangles
  std::vector<uint32_t> indices;               // all clusters' triangles, cluster after cluster
  std::vector<Cluster> clusters;               // level 0 first, then level 1, ...
  uint32_t levels = 0;
  uint32_t leaf_clusters = 0;
  float bmin[3] = {}, bmax[3] = {};
  size_t triangle_count() const { return indices.size() / 3; }
};

struct BuildOptions {
  uint32_t group_size = 4;                     // clusters merged per group
  float simplify_ratio = 0.5f;                 // triangles kept per group
};

// Builds from every submesh of `mesh` (all triangles; a cluster never spans two materials).
ClusterMesh build_cluster_mesh(const MeshData& mesh, const BuildOptions& opt = {});

// Screen-space error of an object-space error at a bounding sphere, in pixels: error / distance * scale, `scale` = viewport height / (2 tan(fov / 2)).
// The distance is to the nearest point of the sphere (never below a small epsilon), so a camera inside a sphere sees the full error.
float projected_error(float error, const float center[3], float radius, const float camera[3], float scale);

// The cut for a camera (object space, i.e. already transformed into the mesh's space): clusters whose own error is within `max_pixels` and whose parent's is not.
void select_clusters(const ClusterMesh& m, const float camera[3], float scale, float max_pixels, std::vector<uint32_t>* out);

// Replaces `mesh`'s triangles by the cluster hierarchy of every submesh (SubMesh::cluster_first / cluster_count, MeshData::clusters; indices then hold all levels,
// base_vertex becomes 0, and each submesh's first_index / index_count cover just its full-detail level so a renderer that cannot cull on the GPU still draws the
// original surface). Does nothing (returns false) for skinned or morphing meshes and meshes without triangles; bumps nothing else. Call before the mesh is uploaded.
bool clusterize(MeshData* mesh, const BuildOptions& opt = {});

// clusterize() for every mesh of `assets` with at least `min_triangles` triangles that is not skinned or morphing (small meshes cost more to cull than to draw).
// Returns how many were converted. Call before the renderer's first sync() of those meshes.
size_t clusterize_assets(SceneAssets* assets, uint32_t min_triangles = 2048, const BuildOptions& opt = {});

}  // namespace ignis::cluster
