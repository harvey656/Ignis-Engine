// BSP visibility for brush levels (docs/BRUSHES.md#visibility-bsp-portals-pvs). The visible faces of the brushes (after CSG) split space into a BSP
// tree whose leaves are convex cells, each wholly solid or wholly empty. Neighbouring empty cells meet at portals (convex polygons on the splitting
// planes), and a portal-flow pass works out, for every empty cell, which other cells can be seen from anywhere in it: the potentially visible set
// (PVS). At render time PvsCulling looks up the camera's cell and drops every draw item that touches no cell of its PVS.
//
// The answer is conservative: an item is only dropped when no line of sight from the camera's cell reaches it through the portals. Cells that connect
// to the space round the level (a "leak", as in a level whose door opens to the outside) cannot be judged by portals, so every cell of such an area sees
// the whole area; separate sealed areas still hide each other. Nothing here knows about the ECS (brush_scene.h has build_world_bsp()).
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "brush/brush.h"
#include "render/occlusion.h"

namespace ignis::brush {

struct BspOptions {
  float margin = 1.f;                 // empty space added round the brushes' bounds (the tree covers that box; anything outside it is always visible)
  uint32_t max_candidates = 48;       // splitting planes scored per node (the most common planes of the node's faces)
  uint64_t vis_budget = 4'000'000;    // portal-flow steps per leaf; past it that leaf falls back to seeing its whole area
  bool vis = true;                    // false: only the tree and the portals (every empty leaf sees its whole area)
};

struct BspLeaf {
  bool solid = false;
  bool outside = false;              // touches the space beyond the tree's box (its area is "leaked")
  uint32_t area = ~0u;               // connected group of empty leaves (index into BspTree::areas()); ~0u for solid leaves
  float mn[3] = {}, mx[3] = {};      // bounds of the cell
  float centre[3] = {};              // a point inside the cell
  std::vector<uint32_t> portals;     // into BspTree::portals()
};

struct BspPortal {
  uint32_t leaf[2] = {0, 0};         // leaf[0] lies in front of the plane, leaf[1] behind (both empty)
  float plane[4] = {0, 1, 0, 0};     // nx, ny, nz, d (world)
  std::vector<Vec3d> winding;        // convex polygon on the plane (world)
};

struct BspArea {
  bool leaked = false;               // some leaf of it touches the outside
  uint32_t leaves = 0;
};

struct BspStats {
  uint32_t polygons = 0;             // brush face polygons fed in (after CSG)
  uint32_t nodes = 0, leaves = 0, empty_leaves = 0, solid_leaves = 0;
  uint32_t portals = 0;              // between two empty leaves
  uint32_t areas = 0, leaked_areas = 0;
  uint32_t budget_fallbacks = 0;     // leaves whose portal flow ran out of budget
  uint64_t flow_steps = 0;
  double tree_ms = 0, vis_ms = 0;
  double average_visible = 0;        // mean number of leaves each empty leaf sees (itself included)
};

class BspTree {
 public:
  // `brushes` in CSG order (as for csg()); every brush takes part whatever its `want`. False, and an empty tree, when no brush has a visible face.
  bool build(const std::vector<CsgBrush>& brushes, const BspOptions& opt = {});
  void clear();
  bool empty() const { return leaves_.empty(); }

  // The leaf holding a world point; -1 outside the tree's box.
  int32_t leaf_at(const float p[3]) const;
  // Whether leaf `from` can see leaf `to` (symmetric; a solid leaf sees nothing and is seen by nothing).
  bool leaf_sees(uint32_t from, uint32_t to) const;
  uint32_t visible_count(uint32_t leaf) const;
  // True when something in the world box could be seen from leaf `from`: it pokes out of the tree's box, or it touches an empty leaf `from` sees.
  bool box_visible(uint32_t from, const float mn[3], const float mx[3]) const;
  // The leaves a world box touches; `outside` is set when it pokes out of the tree's box.
  void leaves_in_box(const float mn[3], const float mx[3], std::vector<uint32_t>* out, bool* outside = nullptr) const;

  const std::vector<BspLeaf>& leaves() const { return leaves_; }
  const std::vector<BspPortal>& portals() const { return portals_; }
  const std::vector<BspArea>& areas() const { return areas_; }
  const BspStats& stats() const { return stats_; }
  void bounds(float mn[3], float mx[3]) const;

 private:
  struct Node {
    double n[3] = {0, 1, 0}, d = 0;
    int32_t child[2] = {0, 0};       // front, back: >= 0 a node, < 0 the leaf ~child
  };
  int32_t leaf_of(const double p[3]) const;
  bool box_visible_at(int32_t node, uint32_t from, const float mn[3], const float mx[3]) const;
  void leaves_at(int32_t node, const float mn[3], const float mx[3], std::vector<uint32_t>* out) const;

  std::vector<Node> nodes_;
  int32_t root_ = -1;                // like Node::child
  std::vector<BspLeaf> leaves_;
  std::vector<BspPortal> portals_;
  std::vector<BspArea> areas_;
  std::vector<uint64_t> pvs_;        // leaves_.size() rows of words_ words
  size_t words_ = 0;
  double mn_[3] = {}, mx_[3] = {};
  BspStats stats_;
};

// Culls draw items with a BspTree's PVS: an OcclusionCuller (render/occlusion.h) for SceneRenderOptions::occlusion, alone or first in an
// OcclusionPipeline. Opaque and (with cull_blended) blended items whose world bounds touch no leaf the camera's leaf sees are removed; skinned items
// are kept. With no tree, no camera, or the camera outside the tree's box or inside solid space, nothing is culled.
class PvsCulling : public OcclusionCuller {
 public:
  explicit PvsCulling(std::shared_ptr<const BspTree> tree = nullptr) : tree_(std::move(tree)) {}
  void set_tree(std::shared_ptr<const BspTree> tree) { tree_ = std::move(tree); }
  const std::shared_ptr<const BspTree>& tree() const { return tree_; }
  void cull(DrawList* list, const SceneAssets& assets, uint32_t width, uint32_t height) override;
  OcclusionStats stats() const override { return stats_; }
  int32_t camera_leaf() const { return camera_leaf_; }     // of the last cull(); -1 when nothing was culled for want of a leaf
  bool cull_blended = true;

 private:
  std::shared_ptr<const BspTree> tree_;
  OcclusionStats stats_;
  int32_t camera_leaf_ = -1;
};

}  // namespace ignis::brush
