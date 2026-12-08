// Runtime UI tree and layout (docs/UI.md). A Tree is a hierarchy of Nodes; every node has a rectangle that layout() computes in logical pixels
// (device pixels = logical * scale). How a child is placed depends on its parent's `layout`:
//   Free   anchors: the child sits in the parent's content box between anchor_min / anchor_max (0..1 fractions) with `margin` as insets (Fill size) or at
//          the anchor_min point plus `offset` with a fixed / percent / auto size (pivot = which point of the child sits on that point).
//   Row / Column   children follow each other along the main axis (Fill children share the leftover space by `grow`), optional wrapping onto more lines;
//          `justify` places them when nothing grows, `align` (or the child's own `self_align`) places them across.
//   Grid   `columns` equal columns, rows as tall as their tallest cell (or `cell_height`).
// Every axis of a node has a size mode: Fill (stretch / grow), Fixed (pixels), Percent (of the parent's content box) or Auto (fit the content: text, image,
// children). min / max size clamp the result.
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ui/text.h"

namespace ignis::ui {

using NodeId = uint32_t;
constexpr NodeId kNoNode = ~0u;
constexpr uint32_t kNoTexture = ~0u;

struct Color {
  float r = 1.f, g = 1.f, b = 1.f, a = 1.f;
};
struct Rect {
  float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
  bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
  Rect intersect(const Rect& o) const;
};

enum class SizeMode : uint8_t { Fill = 0, Fixed = 1, Percent = 2, Auto = 3 };
struct Size {
  SizeMode mode = SizeMode::Fill;
  float value = 0.f;   // pixels (Fixed) or a fraction (Percent: 0.5 = half the parent's content box)
  static Size fill() { return {SizeMode::Fill, 0.f}; }
  static Size px(float v) { return {SizeMode::Fixed, v}; }
  static Size percent(float f) { return {SizeMode::Percent, f}; }
  static Size fit() { return {SizeMode::Auto, 0.f}; }
};

enum class LayoutKind : uint8_t { Free = 0, Row = 1, Column = 2, Grid = 3 };
enum class Justify : uint8_t { Start = 0, Center = 1, End = 2, SpaceBetween = 3, SpaceAround = 4 };
enum class CrossAlign : uint8_t { Start = 0, Center = 1, End = 2 };
enum class ImageMode : uint8_t { Stretch = 0, Slice = 1, Fit = 2, Cover = 3 };
enum class Pointer : uint8_t { Auto = 0, Block = 1, Pass = 2 };   // Auto: blocks when the node draws something or is interactive

struct Node {
  std::string name;
  bool alive = false, visible = true;
  NodeId parent = kNoNode;
  std::vector<NodeId> children;   // drawn in order: later children are on top

  // ---- placement (relative to the parent) ----
  Size width, height;                                       // default: Fill
  float anchor_min[2] = {0.f, 0.f}, anchor_max[2] = {1.f, 1.f};
  float pivot[2] = {0.f, 0.f};
  float offset[2] = {0.f, 0.f};                             // Free layout, non-Fill sizes
  float margin[4] = {0.f, 0.f, 0.f, 0.f};                   // left, top, right, bottom
  float min_size[2] = {0.f, 0.f}, max_size[2] = {1e9f, 1e9f};
  float grow = 1.f;                                         // share of the leftover main-axis space (Fill children of a Row / Column)
  int8_t self_align = -1;                                   // -1: the parent's `align`; else a CrossAlign value

  // ---- how it arranges its own children ----
  LayoutKind layout = LayoutKind::Free;
  float padding[4] = {0.f, 0.f, 0.f, 0.f};
  float spacing = 0.f;
  Justify justify = Justify::Start;
  CrossAlign align = CrossAlign::Start;
  bool wrap = false, reverse = false;
  uint32_t columns = 1;
  float cell_height = 0.f;                                  // Grid: fixed row height (0 = tallest cell)
  float scroll[2] = {0.f, 0.f};                             // children are shifted by -scroll (scroll views)

  // ---- look ----
  Color color{0.f, 0.f, 0.f, 0.f};                          // background fill
  Color border_color{1.f, 1.f, 1.f, 1.f};
  float border = 0.f, radius = 0.f;
  float opacity = 1.f;                                      // multiplies the node's and its children's alpha
  bool clip = false;                                        // children are clipped to this node's rectangle
  Pointer pointer = Pointer::Auto;
  // image
  std::string image;                                        // path (the host resolves it to `texture`)
  uint32_t texture = kNoTexture;
  float image_size[2] = {0.f, 0.f};                         // natural size in pixels (the host fills it in; Auto size and Fit / Cover use it)
  Color tint{1.f, 1.f, 1.f, 1.f};
  ImageMode image_mode = ImageMode::Stretch;
  float slice[4] = {0.f, 0.f, 0.f, 0.f};                    // 9-slice borders in source pixels: left, top, right, bottom
  float uv_rect[4] = {0.f, 0.f, 1.f, 1.f};                  // region of the texture (u0, v0, u1, v1)
  // text
  std::string text;
  TextStyle text_style;
  Color text_color{1.f, 1.f, 1.f, 1.f};

  // ---- computed by Tree::layout ----
  Rect rect;                                                // absolute, logical pixels
  float content_extent[2] = {0.f, 0.f};                     // size of the children's bounding box (scrolling)
  Rect content_rect() const { return {rect.x + padding[0], rect.y + padding[1], std::max(rect.w - padding[0] - padding[2], 0.f), std::max(rect.h - padding[1] - padding[3], 0.f)}; }
  bool draws() const;   // background, border, image or text
};

class Tree {
public:
  Tree();
  NodeId root() const { return 0; }
  NodeId add(NodeId parent, const std::string& name = {});
  void remove(NodeId id);                                   // the node and its subtree (the root cannot be removed)
  void reparent(NodeId id, NodeId parent, size_t index = SIZE_MAX);
  bool valid(NodeId id) const { return id < nodes_.size() && nodes_[id].alive; }
  Node& operator[](NodeId id) { return nodes_[id]; }
  const Node& operator[](NodeId id) const { return nodes_[id]; }
  size_t node_count() const { return alive_; }
  NodeId find(const std::string& name, NodeId from = 0) const;   // depth-first, first match
  std::string path_of(NodeId id) const;                          // "root/panel/button"

  // Computes every rectangle: the root fills (0, 0, width, height) logical pixels.
  void layout(float width, float height);
  float layout_width() const { return w_; }
  float layout_height() const { return h_; }
  // The topmost node under a point (logical pixels) that takes pointer input, or kNoNode. Honours visibility, clipping and `pointer`.
  NodeId hit_test(float x, float y) const;
  // Clip rectangle in effect for a node's own drawing (its ancestors' clips), logical pixels.
  Rect clip_of(NodeId id) const;

private:
  struct V2 { float x, y; };
  V2 measure(NodeId id, float avail_w);
  void place(NodeId id, const Rect& r);
  void place_free(NodeId id);
  void place_stack(NodeId id);
  void place_grid(NodeId id);
  NodeId hit(NodeId id, float x, float y, Rect clip) const;
  std::vector<Node> nodes_;
  std::vector<NodeId> free_;
  size_t alive_ = 0;
  float w_ = 0.f, h_ = 0.f;
};

}  // namespace ignis::ui
