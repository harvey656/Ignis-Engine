#include "ui/ui.h"

#include <algorithm>
#include <cmath>

namespace ignis::ui {

Rect Rect::intersect(const Rect& o) const {
  const float x0 = std::max(x, o.x), y0 = std::max(y, o.y), x1 = std::min(x + w, o.x + o.w), y1 = std::min(y + h, o.y + o.h);
  return {x0, y0, std::max(x1 - x0, 0.f), std::max(y1 - y0, 0.f)};
}

bool Node::draws() const {
  return color.a > 0.f || (border > 0.f && border_color.a > 0.f) || texture != kNoTexture || !image.empty() || (!text.empty() && text_style.font);
}

Tree::Tree() {
  nodes_.emplace_back();
  nodes_[0].alive = true;
  nodes_[0].name = "root";
  alive_ = 1;
}

NodeId Tree::add(NodeId parent, const std::string& name) {
  if (!valid(parent)) parent = 0;
  NodeId id;
  if (!free_.empty()) { id = free_.back(); free_.pop_back(); nodes_[id] = Node{}; }
  else { id = NodeId(nodes_.size()); nodes_.emplace_back(); }
  Node& n = nodes_[id];
  n.alive = true;
  n.name = name;
  n.parent = parent;
  nodes_[parent].children.push_back(id);
  ++alive_;
  return id;
}

void Tree::remove(NodeId id) {
  if (id == 0 || !valid(id)) return;
  const std::vector<NodeId> kids = nodes_[id].children;
  for (NodeId c : kids) remove(c);
  auto& sib = nodes_[nodes_[id].parent].children;
  sib.erase(std::remove(sib.begin(), sib.end(), id), sib.end());
  nodes_[id] = Node{};
  free_.push_back(id);
  --alive_;
}

void Tree::reparent(NodeId id, NodeId parent, size_t index) {
  if (id == 0 || !valid(id) || !valid(parent)) return;
  for (NodeId p = parent; p != kNoNode; p = nodes_[p].parent)  // not into its own subtree
    if (p == id) return;
  auto& old = nodes_[nodes_[id].parent].children;
  old.erase(std::remove(old.begin(), old.end(), id), old.end());
  auto& kids = nodes_[parent].children;
  kids.insert(kids.begin() + long(std::min(index, kids.size())), id);
  nodes_[id].parent = parent;
}

NodeId Tree::find(const std::string& name, NodeId from) const {
  if (!valid(from)) return kNoNode;
  if (nodes_[from].name == name) return from;
  for (NodeId c : nodes_[from].children)
    if (NodeId r = find(name, c); r != kNoNode) return r;
  return kNoNode;
}

std::string Tree::path_of(NodeId id) const {
  std::string s;
  for (NodeId p = id; p != kNoNode && valid(p); p = nodes_[p].parent) s = nodes_[p].name + (s.empty() ? "" : "/" + s);
  return s;
}

namespace {
float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
}

// ---- measuring ------------------------------------------------------------------------------------------------------------------------
// The preferred size of a node (padding included, margin not). `avail_w` > 0 lets text wrap and grids / wrapping rows pick a column / line count.
Tree::V2 Tree::measure(NodeId id, float avail_w) {
  const Node& n = nodes_[id];
  const float pad_w = n.padding[0] + n.padding[2], pad_h = n.padding[1] + n.padding[3];
  const float inner_w = avail_w > 0.f ? std::max(avail_w - pad_w, 0.f) : 0.f;
  V2 c{0.f, 0.f};
  if (!n.text.empty() && n.text_style.font) {
    const TextLayout l = layout_text(nullptr, n.text_style, n.text, n.text_style.wrap ? inner_w : 0.f);
    c = {l.width, l.height};
  } else if (n.texture != kNoTexture || !n.image.empty()) {
    c = {n.image_size[0], n.image_size[1]};
  }
  // a child's preferred outer size (margins included)
  auto pref = [&](NodeId k, float aw) -> V2 {
    const Node& kn = nodes_[k];
    const float mw = kn.margin[0] + kn.margin[2], mh = kn.margin[1] + kn.margin[3];
    V2 m{0.f, 0.f};
    const bool need = kn.width.mode != SizeMode::Fixed || kn.height.mode != SizeMode::Fixed;
    if (need) m = measure(k, aw > 0.f ? std::max(aw - mw, 0.f) : 0.f);
    float w = kn.width.mode == SizeMode::Fixed ? kn.width.value : kn.width.mode == SizeMode::Percent ? kn.width.value * aw : m.x;
    float h = kn.height.mode == SizeMode::Fixed ? kn.height.value : m.y;
    w = clampf(w, kn.min_size[0], kn.max_size[0]);
    h = clampf(h, kn.min_size[1], kn.max_size[1]);
    return {w + mw, h + mh};
  };
  std::vector<NodeId> kids;
  for (NodeId k : n.children)
    if (nodes_[k].visible) kids.push_back(k);
  V2 ch{0.f, 0.f};
  switch (n.layout) {
    case LayoutKind::Free:
      for (NodeId k : kids) { const V2 p = pref(k, inner_w); ch.x = std::max(ch.x, p.x); ch.y = std::max(ch.y, p.y); }
      break;
    case LayoutKind::Row:
    case LayoutKind::Column: {
      const bool col = n.layout == LayoutKind::Column;
      float line_main = 0.f, line_cross = 0.f;
      float total_main = 0.f, total_cross = 0.f;
      size_t in_line = 0;
      auto flush = [&] {
        if (!in_line) return;
        total_main = std::max(total_main, line_main);
        total_cross += line_cross + (total_cross > 0.f || false ? 0.f : 0.f);
        line_main = line_cross = 0.f;
        in_line = 0;
      };
      bool first_line = true;
      for (NodeId k : kids) {
        const V2 p = pref(k, col ? inner_w : 0.f);
        const float mainv = col ? p.y : p.x, crossv = col ? p.x : p.y;
        if (n.wrap && !col && inner_w > 0.f && in_line > 0 && line_main + n.spacing + mainv > inner_w) {
          flush();
          total_cross += n.spacing;
          first_line = false;
        }
        line_main += (in_line ? n.spacing : 0.f) + mainv;
        line_cross = std::max(line_cross, crossv);
        ++in_line;
      }
      (void)first_line;
      flush();
      ch = col ? V2{total_cross, total_main} : V2{total_main, total_cross};
      break;
    }
    case LayoutKind::Grid: {
      const uint32_t cols = std::max(n.columns, 1u);
      float colw = 0.f;
      if (inner_w > 0.f) colw = (inner_w - n.spacing * float(cols - 1)) / float(cols);
      else for (NodeId k : kids) colw = std::max(colw, pref(k, 0.f).x);
      float rows_h = 0.f;
      size_t i = 0;
      while (i < kids.size()) {
        float rh = n.cell_height;
        for (uint32_t c2 = 0; c2 < cols && i < kids.size(); ++c2, ++i)
          if (n.cell_height <= 0.f) rh = std::max(rh, pref(kids[i], colw).y);
        rows_h += rh + (rows_h > 0.f ? n.spacing : 0.f);
      }
      ch = {colw * float(cols) + n.spacing * float(cols - 1), rows_h};
      break;
    }
  }
  return {std::max(c.x, ch.x) + pad_w, std::max(c.y, ch.y) + pad_h};
}

// ---- placing --------------------------------------------------------------------------------------------------------------------------
void Tree::place(NodeId id, const Rect& r) {
  Node& n = nodes_[id];
  n.rect = r;
  n.content_extent[0] = n.content_extent[1] = 0.f;
  if (n.children.empty()) return;
  switch (n.layout) {
    case LayoutKind::Free: place_free(id); break;
    case LayoutKind::Row:
    case LayoutKind::Column: place_stack(id); break;
    case LayoutKind::Grid: place_grid(id); break;
  }
}

void Tree::place_free(NodeId id) {
  const Rect P = nodes_[id].content_rect();
  const float sx = nodes_[id].scroll[0], sy = nodes_[id].scroll[1];
  float ext_x = 0.f, ext_y = 0.f;
  const std::vector<NodeId> kids = nodes_[id].children;
  for (NodeId k : kids) {
    const Node& kn = nodes_[k];
    if (!kn.visible) continue;
    float pos[2], len[2];
    const float pl[2] = {P.w, P.h};
    const float po[2] = {P.x, P.y};
    const Size sz[2] = {kn.width, kn.height};
    V2 m{-1.f, -1.f};
    for (int a = 0; a < 2; ++a) {
      const float amin = po[a] + kn.anchor_min[a] * pl[a], amax = po[a] + kn.anchor_max[a] * pl[a];
      const float mlo = kn.margin[a], mhi = kn.margin[a + 2];
      float size = 0.f;
      switch (sz[a].mode) {
        case SizeMode::Fill: size = std::max(amax - mhi - (amin + mlo), 0.f); break;
        case SizeMode::Fixed: size = sz[a].value; break;
        case SizeMode::Percent: size = sz[a].value * pl[a]; break;
        case SizeMode::Auto:
          if (m.x < 0.f) m = measure(k, a == 0 ? std::max(pl[0] - kn.margin[0] - kn.margin[2], 0.f) : std::max(len[0], 0.f));
          size = a == 0 ? m.x : m.y;
          break;
      }
      size = clampf(size, kn.min_size[a], kn.max_size[a]);
      len[a] = size;
      pos[a] = sz[a].mode == SizeMode::Fill ? amin + mlo : amin + kn.offset[a] - kn.pivot[a] * size;
    }
    const float shift[2] = {sx, sy};
    place(k, {pos[0] - shift[0], pos[1] - shift[1], len[0], len[1]});
    ext_x = std::max(ext_x, pos[0] + len[0] + kn.margin[2] - P.x);
    ext_y = std::max(ext_y, pos[1] + len[1] + kn.margin[3] - P.y);
  }
  nodes_[id].content_extent[0] = ext_x;
  nodes_[id].content_extent[1] = ext_y;
}

void Tree::place_stack(NodeId id) {
  const Node self = nodes_[id];  // copy: place() of a child may not touch it, but the vector can be read while children are placed
  const bool col = self.layout == LayoutKind::Column;
  const Rect inner = self.content_rect();
  const float main_len = col ? inner.h : inner.w, cross_len = col ? inner.w : inner.h;
  const float main0 = col ? inner.y : inner.x, cross0 = col ? inner.x : inner.y;
  std::vector<NodeId> kids;
  for (NodeId k : self.children)
    if (nodes_[k].visible) kids.push_back(k);
  if (self.reverse) std::reverse(kids.begin(), kids.end());

  struct Item { NodeId id; float base, grow, cross_pref, mm, mc; bool fill_main; };
  std::vector<Item> items;
  items.reserve(kids.size());
  for (NodeId k : kids) {
    const Node& kn = nodes_[k];
    Item it{};
    it.id = k;
    it.mm = col ? kn.margin[1] + kn.margin[3] : kn.margin[0] + kn.margin[2];
    it.mc = col ? kn.margin[0] + kn.margin[2] : kn.margin[1] + kn.margin[3];
    const Size ms = col ? kn.height : kn.width, cs = col ? kn.width : kn.height;
    const int ma = col ? 1 : 0;
    // cross size first: a Column child's Auto height depends on its width
    float aw = 0.f;
    if (col) aw = cs.mode == SizeMode::Fixed ? cs.value : cs.mode == SizeMode::Percent ? cs.value * cross_len : std::max(cross_len - it.mc, 0.f);
    V2 m{-1.f, -1.f};
    auto measured = [&]() { if (m.x < 0.f) m = measure(k, aw); return m; };
    float cross = cs.mode == SizeMode::Fixed ? cs.value : cs.mode == SizeMode::Percent ? cs.value * cross_len : cs.mode == SizeMode::Auto ? (col ? measured().x : measured().y) : 0.f;
    it.cross_pref = clampf(cross, kn.min_size[1 - ma], kn.max_size[1 - ma]);
    it.fill_main = ms.mode == SizeMode::Fill && !(self.wrap && !col);
    it.grow = it.fill_main ? std::max(kn.grow, 0.f) : 0.f;
    float base = ms.mode == SizeMode::Fixed ? ms.value : ms.mode == SizeMode::Percent ? ms.value * main_len : (ms.mode == SizeMode::Auto || !it.fill_main) ? (col ? measured().y : measured().x) : 0.f;
    it.base = it.fill_main ? 0.f : clampf(base, kn.min_size[ma], kn.max_size[ma]);
    if (cs.mode == SizeMode::Fill) it.cross_pref = -1.f;  // stretches to the line
    items.push_back(it);
  }

  // lines
  std::vector<std::pair<size_t, size_t>> lines;
  if (self.wrap) {
    size_t b = 0;
    float used = 0.f;
    for (size_t i = 0; i < items.size(); ++i) {
      const float need = items[i].base + items[i].mm;
      if (i > b && used + self.spacing + need > main_len + 1e-3f) { lines.push_back({b, i}); b = i; used = 0.f; }
      used += (i > b ? self.spacing : 0.f) + need;
    }
    lines.push_back({b, items.size()});
  } else {
    lines.push_back({0, items.size()});
  }

  float cross_cursor = 0.f, ext_main = 0.f;
  for (size_t li = 0; li < lines.size(); ++li) {
    const auto [b, e] = lines[li];
    if (b == e && !items.empty()) continue;
    float line_cross = cross_len;
    if (self.wrap) {
      line_cross = 0.f;
      for (size_t i = b; i < e; ++i) line_cross = std::max(line_cross, (items[i].cross_pref < 0.f ? 0.f : items[i].cross_pref) + items[i].mc);
    }
    float used = 0.f, grow_total = 0.f;
    for (size_t i = b; i < e; ++i) { used += items[i].base + items[i].mm; grow_total += items[i].grow; }
    used += self.spacing * float(e - b > 0 ? e - b - 1 : 0);
    const float freev = main_len - used;
    float lead = 0.f, gap = self.spacing;
    if (grow_total <= 0.f && freev > 0.f) {
      const size_t cnt = e - b;
      switch (self.justify) {
        case Justify::Start: break;
        case Justify::Center: lead = freev * 0.5f; break;
        case Justify::End: lead = freev; break;
        case Justify::SpaceBetween: if (cnt > 1) gap += freev / float(cnt - 1); break;
        case Justify::SpaceAround: gap += freev / float(cnt); lead = freev / float(cnt) * 0.5f; break;
      }
    }
    float cursor = lead;
    for (size_t i = b; i < e; ++i) {
      const Item& it = items[i];
      const Node& kn = nodes_[it.id];
      const int ma = col ? 1 : 0;
      float msize = it.base;
      if (it.fill_main) msize = std::max(freev > 0.f && grow_total > 0.f ? freev * it.grow / grow_total : 0.f, 0.f);
      msize = clampf(msize, kn.min_size[ma], kn.max_size[ma]);
      float csize = it.cross_pref < 0.f ? std::max(line_cross - it.mc, 0.f) : it.cross_pref;
      csize = clampf(csize, kn.min_size[1 - ma], kn.max_size[1 - ma]);
      const int al = kn.self_align >= 0 ? kn.self_align : int(self.align);
      float coff = 0.f;
      if (al == int(CrossAlign::Center)) coff = (line_cross - it.mc - csize) * 0.5f;
      else if (al == int(CrossAlign::End)) coff = line_cross - it.mc - csize;
      const float mlo = col ? kn.margin[1] : kn.margin[0], clo = col ? kn.margin[0] : kn.margin[1];
      const float mpos = main0 + cursor + mlo - (col ? self.scroll[1] : self.scroll[0]);
      const float cpos = cross0 + cross_cursor + coff + clo - (col ? self.scroll[0] : self.scroll[1]);
      place(it.id, col ? Rect{cpos, mpos, csize, msize} : Rect{mpos, cpos, msize, csize});
      cursor += msize + it.mm + gap;
      ext_main = std::max(ext_main, cursor - gap);
    }
    cross_cursor += line_cross + self.spacing;
  }
  const float ext_cross = std::max(cross_cursor - self.spacing, 0.f);
  nodes_[id].content_extent[0] = col ? ext_cross : ext_main;
  nodes_[id].content_extent[1] = col ? ext_main : ext_cross;
}

void Tree::place_grid(NodeId id) {
  const Node self = nodes_[id];
  const Rect inner = self.content_rect();
  const uint32_t cols = std::max(self.columns, 1u);
  const float colw = std::max((inner.w - self.spacing * float(cols - 1)) / float(cols), 0.f);
  std::vector<NodeId> kids;
  for (NodeId k : self.children)
    if (nodes_[k].visible) kids.push_back(k);
  float y = inner.y - self.scroll[1];
  float ext_y = 0.f;
  for (size_t i = 0; i < kids.size();) {
    const size_t row_b = i;
    float rh = self.cell_height;
    if (rh <= 0.f)
      for (uint32_t c = 0; c < cols && row_b + c < kids.size(); ++c) {
        const Node& kn = nodes_[kids[row_b + c]];
        const float mw = kn.margin[0] + kn.margin[2], mh = kn.margin[1] + kn.margin[3];
        float h = kn.height.mode == SizeMode::Fixed ? kn.height.value : measure(kids[row_b + c], std::max(colw - mw, 0.f)).y;
        rh = std::max(rh, clampf(h, kn.min_size[1], kn.max_size[1]) + mh);
      }
    for (uint32_t c = 0; c < cols && i < kids.size(); ++c, ++i) {
      const Node& kn = nodes_[kids[i]];
      const float mw = kn.margin[0] + kn.margin[2], mh = kn.margin[1] + kn.margin[3];
      float w = kn.width.mode == SizeMode::Fixed ? kn.width.value : kn.width.mode == SizeMode::Auto ? measure(kids[i], std::max(colw - mw, 0.f)).x : std::max(colw - mw, 0.f);
      if (kn.width.mode == SizeMode::Percent) w = kn.width.value * colw;
      float h = kn.height.mode == SizeMode::Fixed ? kn.height.value : kn.height.mode == SizeMode::Auto ? measure(kids[i], w).y : std::max(rh - mh, 0.f);
      if (kn.height.mode == SizeMode::Percent) h = kn.height.value * rh;
      w = clampf(w, kn.min_size[0], kn.max_size[0]);
      h = clampf(h, kn.min_size[1], kn.max_size[1]);
      place(kids[i], {inner.x + float(c) * (colw + self.spacing) + kn.margin[0] - self.scroll[0], y + kn.margin[1], w, h});
    }
    y += rh + self.spacing;
    ext_y = y - self.spacing - inner.y + self.scroll[1];
  }
  nodes_[id].content_extent[0] = colw * float(cols) + self.spacing * float(cols - 1);
  nodes_[id].content_extent[1] = ext_y;
}

void Tree::layout(float width, float height) {
  w_ = width;
  h_ = height;
  place(0, {0.f, 0.f, width, height});
}

// ---- hit testing ----------------------------------------------------------------------------------------------------------------------
NodeId Tree::hit(NodeId id, float x, float y, Rect clip) const {
  const Node& n = nodes_[id];
  if (!n.visible) return kNoNode;
  const Rect own = n.rect.intersect(clip);
  const Rect child_clip = n.clip ? own : clip;
  for (size_t i = n.children.size(); i-- > 0;)
    if (NodeId r = hit(n.children[i], x, y, child_clip); r != kNoNode) return r;
  const bool blocks = n.pointer == Pointer::Block || (n.pointer == Pointer::Auto && n.draws());
  return blocks && own.contains(x, y) ? id : kNoNode;
}

NodeId Tree::hit_test(float x, float y) const { return hit(0, x, y, {-1e9f, -1e9f, 2e9f, 2e9f}); }

Rect Tree::clip_of(NodeId id) const {
  Rect c{-1e9f, -1e9f, 2e9f, 2e9f};
  if (!valid(id)) return c;
  for (NodeId p = nodes_[id].parent; p != kNoNode; p = nodes_[p].parent)
    if (nodes_[p].clip) c = c.intersect(nodes_[p].rect);
  return c;
}

}  // namespace ignis::ui
