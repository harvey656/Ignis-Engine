#include "ui/ui_scene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>

namespace ignis::ui {
namespace {

constexpr float kFar = -1e5f;   // a pointer position far outside every canvas (clears hover)

long long file_time(const std::string& p) {
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(p, ec);
  return ec ? 0ll : (long long)t.time_since_epoch().count();
}

// column-major 4x4 times (x, y, z, 1)
void mul_point(const Mat4& m, float x, float y, float z, float out[4]) {
  for (int r = 0; r < 4; ++r) out[r] = m.at(r, 0) * x + m.at(r, 1) * y + m.at(r, 2) * z + m.at(r, 3);
}

void append(UiFrame& dst, const UiFrame& src, size_t first_vertex_hint = 0) {
  (void)first_vertex_hint;
  const uint32_t vbase = uint32_t(dst.vertices.size()), ibase = uint32_t(dst.indices.size());
  dst.vertices.insert(dst.vertices.end(), src.vertices.begin(), src.vertices.end());
  for (uint32_t i : src.indices) dst.indices.push_back(i + vbase);
  for (UiBatch b : src.batches) {
    b.first_index += ibase;
    dst.batches.push_back(b);
  }
}

}  // namespace

UiComponents register_ui_components(World& world, SceneSchema& schema) {
  UiComponents c{};
  c.canvas = schema.add<UiCanvas>(world, "UiCanvas",
                                  {{"asset", FieldType::String, offsetof(UiCanvas, asset), uint32_t(sizeof(UiCanvas::asset))},
                                   {"world_space", FieldType::U32, offsetof(UiCanvas, world_space)},
                                   {"enabled", FieldType::U32, offsetof(UiCanvas, enabled)},
                                   {"order", FieldType::I32, offsetof(UiCanvas, order)},
                                   {"scale", FieldType::F32, offsetof(UiCanvas, scale)},
                                   {"ref_height", FieldType::F32, offsetof(UiCanvas, ref_height)},
                                   {"width", FieldType::F32, offsetof(UiCanvas, width)},
                                   {"height", FieldType::F32, offsetof(UiCanvas, height)},
                                   {"pixels_per_meter", FieldType::F32, offsetof(UiCanvas, pixels_per_meter)},
                                   {"quality", FieldType::F32, offsetof(UiCanvas, quality)},
                                   {"interactive", FieldType::U32, offsetof(UiCanvas, interactive)}});
  return c;
}

UiSystem::~UiSystem() = default;

UiSystem::Canvas* UiSystem::find(Entity e) {
  auto it = canvases_.find(key_of(e));
  return it == canvases_.end() ? nullptr : it->second.get();
}
const UiSystem::Canvas* UiSystem::find(Entity e) const {
  auto it = canvases_.find(key_of(e));
  return it == canvases_.end() ? nullptr : it->second.get();
}
Context* UiSystem::context(Entity e) {
  Canvas* c = find(e);
  return c && c->ctx ? c->ctx.get() : nullptr;
}
const UiDocument* UiSystem::document(Entity e) const {
  const Canvas* c = find(e);
  return c && c->loaded ? &c->doc : nullptr;
}
Entity UiSystem::first_canvas() const {
  Entity best{};
  for (const auto& [k, c] : canvases_)
    if (c->loaded && (!best.valid() || c->entity.index < best.index)) best = c->entity;
  return best;
}
Entity UiSystem::find_canvas(const std::string& asset) const {
  for (const auto& [k, c] : canvases_)
    if (c->path == asset) return c->entity;
  return Entity{};
}

bool UiSystem::load(Canvas& c, bool keep_state) {
  if (!env.regular) env.regular = theme.font;
  if (!env.bold) env.bold = theme.bold;
  auto nc = std::make_unique<Context>(theme);
  const Entity ent = c.entity;
  Context* raw = nc.get();
  nc->on_event = [this, ent, raw](const UiEvent& e) {
    UiSystemEvent se{ent, e, {}};
    if (raw->tree.valid(e.node)) se.name = raw->tree[e.node].name;
    events_.push_back(se);
    if (on_event) on_event(se);
  };
  UiDocument doc;
  std::string err;
  if (!load_ui_file(*nc, 0, c.path, env, &doc, &err)) {
    error_ = c.path + ": " + err;
    c.failed = true;
    c.mtime = file_time(c.path);   // do not retry until the file changes again
    return false;
  }
  if (keep_state && c.loaded && c.ctx) restore_ui_state(*nc, doc, capture_ui_state(*c.ctx, c.doc));
  c.ctx = std::move(nc);
  c.doc = std::move(doc);
  c.mtime = file_time(c.path);
  c.loaded = true;
  c.failed = false;
  error_.clear();
  warnings_ = c.doc.warnings;
  ++reloads_;
  return true;
}

void UiSystem::sync_canvases() {
  std::vector<uint64_t> seen;
  world_.each<UiCanvas>([&](Entity e, UiCanvas& uc) {
    if (!uc.enabled || uc.asset[0] == 0) return;
    const uint64_t key = key_of(e);
    seen.push_back(key);
    auto& slot = canvases_[key];
    if (!slot) { slot = std::make_unique<Canvas>(); slot->entity = e; }
    Canvas& c = *slot;
    if (c.path != uc.asset) {
      c.path = uc.asset;
      c.loaded = c.failed = false;
      c.ctx.reset();
    }
    c.world = uc.world_space != 0;
    c.interactive = uc.interactive != 0;
    c.order = uc.order;
    c.ppm = std::max(uc.pixels_per_meter, 1e-3f);
    c.quality = std::max(uc.quality, 0.05f);
    if (c.world) { c.width = std::max(uc.width, 1.f); c.height = std::max(uc.height, 1.f); c.scale = c.quality; }
    else c.scale = std::max(uc.scale, 0.05f) * (uc.ref_height > 0.f && target_h_ ? float(target_h_) / uc.ref_height : 1.f);
    if (const WorldMatrix* wm = world_.get<WorldMatrix>(e)) c.world_matrix = wm->m;
    else c.world_matrix = Mat4{};
    // screen canvases store their own scale; keep the component's raw values for the layout size computed in build()
  });
  for (auto it = canvases_.begin(); it != canvases_.end();) {
    if (std::find(seen.begin(), seen.end(), it->first) == seen.end()) {
      if (has_owner_ && key_of(pointer_owner_) == it->first) has_owner_ = false;
      it = canvases_.erase(it);
    } else {
      ++it;
    }
  }
}

void UiSystem::update(float dt) {
  sync_canvases();
  for (auto& [k, cp] : canvases_) {
    Canvas& c = *cp;
    if (!c.loaded && !c.failed) load(c, false);
    else if (reload_interval > 0.0) {
      c.time_since_poll += dt;
      if (c.time_since_poll >= float(reload_interval)) {
        c.time_since_poll = 0.f;
        const long long t = file_time(c.path);
        if (t != 0 && t != c.mtime) load(c, true);
      }
    }
    if (c.loaded && c.ctx) c.ctx->update(dt);
  }
}

void UiSystem::reload() {
  for (auto& [k, cp] : canvases_) load(*cp, true);
}

std::vector<UiSystem::Canvas*> UiSystem::ordered(bool world_first) {
  std::vector<Canvas*> v;
  for (auto& [k, c] : canvases_)
    if (c->loaded && c->ctx) v.push_back(c.get());
  std::sort(v.begin(), v.end(), [&](Canvas* a, Canvas* b) {
    if (a->world != b->world) return world_first ? a->world : b->world;
    if (a->order != b->order) return a->order < b->order;
    return key_of(a->entity) < key_of(b->entity);
  });
  return v;
}

void UiSystem::build(uint32_t target_w, uint32_t target_h, const Mat4* view, const Mat4* proj) {
  target_w_ = target_w;
  target_h_ = target_h;
  have_view_ = view && proj;
  if (have_view_) { view_ = *view; proj_ = *proj; }
  if (!atlas) return;
  const Mat4 vp = have_view_ ? proj_ * view_ : Mat4{};
  std::vector<Canvas*> list = ordered(true);   // world panels first (below), then screen canvases by order
  // refresh screen scales now that the target height is known
  world_.each<UiCanvas>([&](Entity e, UiCanvas& uc) {
    if (Canvas* c = find(e); c && !c->world)
      c->scale = std::max(uc.scale, 0.05f) * (uc.ref_height > 0.f && target_h ? float(target_h) / uc.ref_height : 1.f);
  });
  for (int attempt = 0; attempt < 3; ++attempt) {
    const uint64_t gen = atlas->generation();
    const uint32_t aw = atlas->width();
    frame.clear();
    frame.width = target_w;
    frame.height = target_h;
    frame.scale = 1.f;
    for (Canvas* c : list) {
      UiFrame tmp;
      if (c->world) {
        if (!have_view_) continue;
        c->ctx->tree.layout(c->width, c->height);
        // device pixels of the panel -> clip space: P = VP * M * L, L maps panel pixels (y down, origin top-left) to metres in the panel plane
        Mat4 L;
        const float q = c->scale, inv = 1.f / (q * c->ppm);
        L.at(0, 0) = inv;  L.at(0, 3) = -c->width * 0.5f / c->ppm;
        L.at(1, 1) = -inv; L.at(1, 3) = c->height * 0.5f / c->ppm;
        L.at(2, 2) = 0.f;
        const Mat4 P = vp * c->world_matrix * L;
        // skip panels with a corner behind the camera (no near-plane clipping of the draw list)
        bool behind = false;
        const float fw = c->width * q, fh = c->height * q;
        const float cx[4][2] = {{0, 0}, {fw, 0}, {0, fh}, {fw, fh}};
        for (const auto& k : cx) {
          float o[4];
          mul_point(P, k[0], k[1], 0.f, o);
          if (o[3] <= 1e-4f) behind = true;
        }
        if (behind) continue;
        build_draw(c->ctx->tree, *atlas, q, &tmp);
        auto project = [&](float x, float y, float* sx, float* sy, float* sw) {
          float o[4];
          mul_point(P, x, y, 0.f, o);
          *sw = o[3];
          *sx = (o[0] / o[3] * 0.5f + 0.5f) * float(target_w);
          *sy = (0.5f - o[1] / o[3] * 0.5f) * float(target_h);
        };
        for (UiVertex& v : tmp.vertices) {
          project(v.x, v.y, &v.sx, &v.sy, &v.sw);
          if (v.mode == float(DrawMode::Glyph)) v.mode = float(DrawMode::GlyphFiltered);
        }
        for (UiBatch& b : tmp.batches) {
          // the clip rectangle becomes the bounding box of its projection
          float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
          const float rx[4][2] = {{float(b.clip[0]), float(b.clip[1])}, {float(b.clip[0] + b.clip[2]), float(b.clip[1])},
                                  {float(b.clip[0]), float(b.clip[1] + b.clip[3])}, {float(b.clip[0] + b.clip[2]), float(b.clip[1] + b.clip[3])}};
          for (const auto& r : rx) {
            float sx, sy, sw;
            project(r[0], r[1], &sx, &sy, &sw);
            x0 = std::min(x0, sx); y0 = std::min(y0, sy); x1 = std::max(x1, sx); y1 = std::max(y1, sy);
          }
          const int32_t ix0 = std::max(int32_t(std::floor(x0)), 0), iy0 = std::max(int32_t(std::floor(y0)), 0);
          const int32_t ix1 = std::min(int32_t(std::ceil(x1)), int32_t(target_w)), iy1 = std::min(int32_t(std::ceil(y1)), int32_t(target_h));
          b.clip[0] = ix0; b.clip[1] = iy0; b.clip[2] = std::max(ix1 - ix0, 0); b.clip[3] = std::max(iy1 - iy0, 0);
        }
      } else {
        const float s = c->scale;
        c->width = float(target_w) / s;
        c->height = float(target_h) / s;
        c->ctx->tree.layout(c->width, c->height);
        build_draw(c->ctx->tree, *atlas, s, &tmp);
      }
      append(frame, tmp);
    }
    if (atlas->generation() == gen && atlas->width() == aw) break;
  }
}

bool UiSystem::world_hit(Entity e, float x, float y, float* px, float* py) const {
  const Canvas* c = find(e);
  if (!c || !c->world || !have_view_ || !target_w_ || !target_h_) return false;
  Mat4 inv_vp, inv_m;
  if (!invert(proj_ * view_, &inv_vp) || !invert(c->world_matrix, &inv_m)) return false;
  const float nx = x / float(target_w_) * 2.f - 1.f, ny = 1.f - y / float(target_h_) * 2.f;
  float a[4], b[4];
  mul_point(inv_vp, nx, ny, 0.f, a);
  mul_point(inv_vp, nx, ny, 1.f, b);
  if (std::fabs(a[3]) < 1e-12f || std::fabs(b[3]) < 1e-12f) return false;
  for (int i = 0; i < 3; ++i) { a[i] /= a[3]; b[i] /= b[3]; }
  float la[4], lb[4];
  mul_point(inv_m, a[0], a[1], a[2], la);
  mul_point(inv_m, b[0], b[1], b[2], lb);
  const float dz = lb[2] - la[2];
  if (std::fabs(dz) < 1e-12f) return false;
  const float t = -la[2] / dz;
  if (t < 0.f) return false;
  const float lx = la[0] + t * (lb[0] - la[0]), ly = la[1] + t * (lb[1] - la[1]);
  *px = lx * c->ppm + c->width * 0.5f;
  *py = c->height * 0.5f - ly * c->ppm;
  return true;
}

// Which canvas is under the pointer, with the point in its logical coordinates.
static bool logical_of(const UiSystem& sys, Entity e, bool world, float scale, float x, float y, float* lx, float* ly) {
  if (world) return sys.world_hit(e, x, y, lx, ly);
  *lx = x / scale;
  *ly = y / scale;
  return true;
}

bool UiSystem::route_pointer(float x, float y, int button, bool down, bool scroll_mode, float dx, float dy, bool* hit_any) {
  // Which canvas takes this pointer? A held button keeps its canvas; otherwise the topmost screen canvas with a node under the pointer, then the world
  // panels (nearest first along the ray: approximated by the hit order of the panels' distance to the camera).
  Canvas* target = nullptr;
  float tx = 0.f, ty = 0.f;
  if (has_owner_) {
    if (Canvas* c = find(pointer_owner_); c && c->ctx) { target = c; logical_of(*this, c->entity, c->world, c->scale, x, y, &tx, &ty); }
    else has_owner_ = false;
  }
  if (!target) {
    std::vector<Canvas*> list = ordered(false);   // screen first, then world
    std::reverse(list.begin(), list.end());       // topmost screen canvas first; world panels after
    // list is now [world (desc order)..., screen (desc order)...]: test screen canvases before world ones
    std::stable_sort(list.begin(), list.end(), [](Canvas* a, Canvas* b) { return !a->world && b->world; });
    float best_depth = 1e30f;
    for (Canvas* c : list) {
      if (!c->interactive) continue;
      float lx, ly;
      if (!logical_of(*this, c->entity, c->world, c->scale, x, y, &lx, &ly)) continue;
      if (c->ctx->tree.hit_test(lx, ly) == kNoNode) continue;
      if (!c->world) { target = c; tx = lx; ty = ly; break; }
      // world panels: nearest to the camera wins
      float d = 0.f;
      if (have_view_) {
        const Mat4 vm = view_ * c->world_matrix;
        d = -vm.at(2, 3);
      }
      if (d < best_depth) { best_depth = d; target = c; tx = lx; ty = ly; }
    }
  }
  bool consumed = false;
  for (Canvas* c : ordered(false)) {
    if (!c->interactive) continue;
    if (c == target) {
      if (scroll_mode) consumed |= c->ctx->on_scroll(tx, ty, dx, dy);
      else if (button >= 0) {
        consumed |= c->ctx->on_pointer_button(tx, ty, button, down);
        if (down) { pointer_owner_ = c->entity; has_owner_ = true; }
      } else {
        consumed |= c->ctx->on_pointer_move(tx, ty);
      }
    } else if (button < 0 && !scroll_mode) {
      c->ctx->on_pointer_move(kFar, kFar);   // not over this canvas: clears its hover
    }
  }
  if (button >= 0 && !down) has_owner_ = false;
  *hit_any = target != nullptr;
  return consumed;
}

bool UiSystem::pointer_move(float x, float y) {
  bool hit = false;
  const bool c = route_pointer(x, y, -1, false, false, 0, 0, &hit);
  over_ui_ = false;
  for (auto& [k, cp] : canvases_)
    if (cp->loaded && cp->ctx && cp->interactive) over_ui_ |= cp->ctx->pointer_over_ui();
  return c || hit;
}

bool UiSystem::pointer_button(float x, float y, int button, bool down) {
  bool hit = false;
  // the move first, so hover / over-UI state matches the click position
  route_pointer(x, y, -1, false, false, 0, 0, &hit);
  const bool c = route_pointer(x, y, button, down, false, 0, 0, &hit);
  over_ui_ = false;
  for (auto& [k, cp] : canvases_)
    if (cp->loaded && cp->ctx && cp->interactive) over_ui_ |= cp->ctx->pointer_over_ui();
  return c || hit;
}

bool UiSystem::scroll(float x, float y, float dx, float dy) {
  bool hit = false;
  return route_pointer(x, y, -1, false, true, dx, dy, &hit);
}

// Keyboard / text / navigation: the canvas that has a focused widget, else the topmost interactive screen canvas.
bool UiSystem::key(Key k, bool down, uint8_t mods) {
  std::vector<Canvas*> list = ordered(false);
  for (Canvas* c : list)
    if (c->interactive && c->ctx->focused() != kNoNode) return c->ctx->on_key(k, down, mods);
  for (auto it = list.rbegin(); it != list.rend(); ++it)
    if ((*it)->interactive && !(*it)->world) return (*it)->ctx->on_key(k, down, mods);
  return false;
}

bool UiSystem::text(std::string_view utf8) {
  for (Canvas* c : ordered(false))
    if (c->interactive && c->ctx->focused() != kNoNode) return c->ctx->on_text(utf8);
  return false;
}

bool UiSystem::nav(Nav n) {
  std::vector<Canvas*> list = ordered(false);
  for (Canvas* c : list)
    if (c->interactive && c->ctx->focused() != kNoNode) return c->ctx->on_nav(n);
  for (auto it = list.rbegin(); it != list.rend(); ++it)
    if ((*it)->interactive && !(*it)->world) return (*it)->ctx->on_nav(n);
  return false;
}

bool UiSystem::wants_text_input() const {
  for (const auto& [k, c] : canvases_)
    if (c->loaded && c->ctx && c->interactive && c->ctx->wants_text_input()) return true;
  return false;
}

std::vector<UiSystemEvent> UiSystem::take_events() {
  std::vector<UiSystemEvent> v;
  v.swap(events_);
  return v;
}

}  // namespace ignis::ui
