#include "brush/brush_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "physics/physics.h"
#include "scene/transform.h"

namespace ignis::brush {

BrushComponents register_brush_components(World& world, SceneSchema& schema) {
  BrushComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Brush, name)), 1}
#define FN(name, type, n) {#name, FieldType::type, uint32_t(offsetof(Brush, name)), n}
  c.brush = schema.add<Brush>(world, "Brush",
                              {F(face_count, U32), F(op, U32), F(order, U32), F(collide, U32), FN(planes, F32, kMaxBrushFaces * 4), FN(materials, U32, kMaxBrushFaces),
                               FN(uv, F32, kMaxBrushFaces * 5)});
#undef F
#undef FN
  c.surface = world.component<BrushSurface>();
  return c;
}

std::vector<Entity> spawn_brushes(World& world, const std::vector<Brush>& shape, const float position[3], const char* name) {
  std::vector<Entity> out;
  for (const Brush& b : shape) {
    Transform t;
    for (int a = 0; a < 3; ++a) t.position[a] = position[a];
    Name nm;
    std::snprintf(nm.text, sizeof nm.text, "%s", name ? name : "brush");
    out.push_back(world.create(t, nm, b));
  }
  return out;
}

namespace {

uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }

Mat4 world_of(World& world, Entity e) {
  if (const WorldMatrix* w = world.get<WorldMatrix>(e)) return w->m;
  if (const Transform* t = world.get<Transform>(e)) return compose(*t);
  return Mat4{};
}

bool world_bounds(const Brush& b, const Mat4& m, float mn[3], float mx[3]) {
  float lo[3], hi[3];
  if (!brush_bounds(b, lo, hi)) return false;
  for (int a = 0; a < 3; ++a) { mn[a] = 1e30f; mx[a] = -1e30f; }
  for (int k = 0; k < 8; ++k) {
    const float p[3] = {(k & 1) ? hi[0] : lo[0], (k & 2) ? hi[1] : lo[1], (k & 4) ? hi[2] : lo[2]};
    for (int r = 0; r < 3; ++r) {
      const float v = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2] + m.m[12 + r];
      mn[r] = std::min(mn[r], v);
      mx[r] = std::max(mx[r], v);
    }
  }
  return true;
}

bool boxes_touch(const float amn[3], const float amx[3], const float bmn[3], const float bmx[3]) {
  constexpr float e = 0.01f;
  for (int a = 0; a < 3; ++a)
    if (amx[a] < bmn[a] - e || bmx[a] < amn[a] - e) return false;
  return true;
}

// The default brush look: a light grey 1 m grid with a darker line every metre and a faint one every 25 cm (sRGB, 256 texels per repeat).
TextureData dev_grid() {
  const uint32_t n = 256;
  std::vector<uint8_t> px(size_t(n) * n * 4);
  for (uint32_t y = 0; y < n; ++y)
    for (uint32_t x = 0; x < n; ++x) {
      uint8_t v = 168;
      const bool major = x < 3 || y < 3 || x >= n - 3 || y >= n - 3;
      const bool minor = (x % 64) < 1 || (y % 64) < 1;
      if (major) v = 92;
      else if (minor) v = 140;
      uint8_t* p = &px[(size_t(y) * n + x) * 4];
      p[0] = v; p[1] = v; p[2] = uint8_t(std::min(255, v + 6)); p[3] = 255;
    }
  return make_texture(px.data(), n, n, true);
}

}  // namespace

bool build_world_bsp(World& world, BspTree* tree, const BspOptions& opt) {
  struct Live { Entity e; const Brush* b; Mat4 m; };
  std::vector<Live> live;
  world.each<Brush>([&](Entity e, Brush& b) { live.push_back({e, &b, world_of(world, e)}); });
  std::sort(live.begin(), live.end(), [](const Live& a, const Live& b) { return a.b->order != b.b->order ? a.b->order < b.b->order : a.e.index < b.e.index; });
  std::vector<CsgBrush> in;
  for (const Live& l : live) in.push_back({l.b, l.m, true});
  return tree->build(in, opt);
}

uint64_t brushes_signature(World& world) {
  // FNV-1a over each brush's entity, data and world matrix, combined without regard to order
  uint64_t sum = 0, x = 0;
  uint32_t count = 0;
  world.each<Brush>([&](Entity e, Brush& b) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) {
      const unsigned char* c = static_cast<const unsigned char*>(p);
      for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; }
    };
    const Mat4 m = world_of(world, e);
    mix(&e, sizeof(e));
    mix(&b, sizeof(b));
    mix(m.m, sizeof(m.m));
    sum += h;
    x ^= h * 0x9E3779B97F4A7C15ull;
    ++count;
  });
  return sum ^ (x << 1) ^ count;
}

MeshData bake_brushes(World& world, const std::vector<Entity>& which, const Mat4& world_to_mesh, uint32_t material_count, uint32_t default_material) {
  struct Live { Entity e; const Brush* b; Mat4 m; bool want; };
  std::vector<Live> live;
  world.each<Brush>([&](Entity e, Brush& b) { live.push_back({e, &b, world_of(world, e), std::find(which.begin(), which.end(), e) != which.end()}); });
  std::sort(live.begin(), live.end(), [](const Live& a, const Live& b) { return a.b->order != b.b->order ? a.b->order < b.b->order : a.e.index < b.e.index; });
  std::vector<CsgBrush> in;
  for (const Live& l : live) in.push_back({l.b, l.m, l.want});
  const std::vector<std::vector<CsgPolygon>> polys = csg(in);
  // each brush's mesh in its own space (normals and texture coordinates as the brush shows them), then moved into the mesh space
  std::map<uint32_t, std::pair<std::vector<Vertex>, std::vector<uint32_t>>> by_mat;
  for (size_t i = 0; i < live.size(); ++i) {
    if (!live[i].want || polys[i].empty()) continue;
    Mat4 inv;
    if (!invert(live[i].m, &inv)) continue;
    const MeshData part = brush_mesh(*live[i].b, polys[i], inv, material_count, default_material);
    const Mat4 to = world_to_mesh * live[i].m;
    // normals: the inverse transpose of the 3x3 part
    Mat4 nt;
    const bool have_nt = invert(to, &nt);
    for (const SubMesh& sm : part.submeshes) {
      auto& [verts, idx] = by_mat[sm.material];
      std::map<uint32_t, uint32_t> remap;
      for (uint32_t k = 0; k < sm.index_count; ++k) {
        const uint32_t src = part.indices[sm.first_index + k];
        auto it = remap.find(src);
        if (it == remap.end()) {
          Vertex v = part.vertices[src];
          const float p[3] = {v.pos[0], v.pos[1], v.pos[2]}, n[3] = {v.normal[0], v.normal[1], v.normal[2]};
          for (int r = 0; r < 3; ++r) v.pos[r] = to.m[r] * p[0] + to.m[4 + r] * p[1] + to.m[8 + r] * p[2] + to.m[12 + r];
          float nn[3];
          for (int r = 0; r < 3; ++r)
            nn[r] = have_nt ? nt.m[r * 4] * n[0] + nt.m[r * 4 + 1] * n[1] + nt.m[r * 4 + 2] * n[2] : to.m[r] * n[0] + to.m[4 + r] * n[1] + to.m[8 + r] * n[2];
          const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
          for (int r = 0; r < 3; ++r) v.normal[r] = l > 0.f ? nn[r] / l : n[r];
          it = remap.emplace(src, uint32_t(verts.size())).first;
          verts.push_back(v);
        }
        idx.push_back(it->second);
      }
    }
  }
  MeshData out;
  for (auto& [mat, vi] : by_mat) {
    auto& [verts, idx] = vi;
    if (idx.empty()) continue;
    SubMesh sm;
    sm.material = mat;
    sm.first_index = uint32_t(out.indices.size());
    sm.index_count = uint32_t(idx.size());
    const uint32_t base = uint32_t(out.vertices.size());
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (const Vertex& v : verts)
      for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], v.pos[a]); mx[a] = std::max(mx[a], v.pos[a]); }
    out.vertices.insert(out.vertices.end(), verts.begin(), verts.end());
    for (uint32_t k : idx) out.indices.push_back(base + k);
    for (int a = 0; a < 3; ++a) { sm.bmin[a] = mn[a]; sm.bmax[a] = mx[a]; }
    out.submeshes.push_back(sm);
  }
  return out;
}

void BrushSystem::ensure_material(SceneAssets& assets) {
  if (material_ != kNoAsset && material_ < assets.materials.size()) return;
  if (base_material_ == ~size_t(0)) base_material_ = assets.materials.size();
  if (base_texture_ == ~size_t(0)) base_texture_ = assets.textures.size();
  assets.textures.push_back(dev_grid());
  texture_ = uint32_t(assets.textures.size() - 1);
  MaterialData m;
  m.texture = int(texture_);
  m.roughness = 0.85f;
  assets.materials.push_back(m);
  material_ = uint32_t(assets.materials.size() - 1);
}

bool BrushSystem::update(World& world, SceneAssets& assets, PhysicsWorld* physics) {
  bool changed = false;
  stats_.rebuilt = 0;
  // brushes in CSG order
  struct Live { Entity e; const Brush* b; Mat4 m; };
  std::vector<Live> live;
  world.each<Brush>([&](Entity e, Brush& b) { if (world.has<WorldMatrix>(e)) live.push_back({e, &b, Mat4{}}); });
  for (Live& l : live) l.m = world_of(world, l.e);
  std::sort(live.begin(), live.end(), [](const Live& a, const Live& b) { return a.b->order != b.b->order ? a.b->order < b.b->order : a.e.index < b.e.index; });

  // what changed: the old and new bounds of every changed brush
  std::vector<std::array<float, 6>> dirty;
  auto mark = [&](const float mn[3], const float mx[3]) { dirty.push_back({mn[0], mn[1], mn[2], mx[0], mx[1], mx[2]}); };
  bool everything = false;
  for (auto it = inst_.begin(); it != inst_.end();) {
    Instance& in = it->second;
    if (!world.alive(in.entity) || !world.has<Brush>(in.entity)) {
      if (in.have_bounds) mark(in.mn, in.mx);
      if (world.alive(in.surface)) world.destroy(in.surface);
      if (in.mesh < assets.meshes.size()) { MeshData& md = assets.meshes[in.mesh]; const uint32_t r = md.revision + 1, lr = md.layout_revision + 1; md = MeshData{}; md.revision = r; md.layout_revision = lr; }
      if (in.collider != ~0u && in.collider_for == physics && physics) physics->remove_mesh(in.collider);
      if (world.alive(in.entity) && in.collider != ~0u)
        if (Collider* c = world.get<Collider>(in.entity); c && c->shape == uint32_t(ColliderShape::Mesh) && c->mesh == in.collider) world.remove<Collider>(in.entity);
      changed = true;
      it = inst_.erase(it);
    } else ++it;
  }
  const bool materials_moved = assets.materials.size() != material_count_ && material_count_ != 0;
  if (materials_moved) everything = true;  // a face material that fell back to the default (or back) may resolve differently now
  for (const Live& l : live) {
    Instance& in = inst_[key_of(l.e)];
    const bool fresh = !in.built;
    const bool moved = std::memcmp(in.world.m, l.m.m, sizeof l.m.m) != 0;
    const bool edited = std::memcmp(&in.snapshot, l.b, sizeof(Brush)) != 0;
    const bool lost_surface = in.built && in.mesh != kNoAsset && (in.mesh >= assets.meshes.size() || (in.surface.valid() && !world.alive(in.surface)));
    const bool new_physics = physics && l.b->collide && in.collider_for != physics;   // e.g. a simulation started: its world needs the colliders
    if (!(fresh || moved || edited || lost_surface || new_physics)) continue;
    if (in.have_bounds) mark(in.mn, in.mx);
    in.entity = l.e;
    in.snapshot = *l.b;
    in.world = l.m;
    in.have_bounds = world_bounds(*l.b, l.m, in.mn, in.mx);
    if (in.have_bounds) mark(in.mn, in.mx);
    in.built = false;  // rebuilt below whatever it touches
    if (in.mesh != kNoAsset && in.mesh >= assets.meshes.size()) in.mesh = kNoAsset;  // the assets were cut back under it
  }
  stats_.brushes = uint32_t(live.size());
  if (dirty.empty() && !everything) {
    bool any = false;
    for (const Live& l : live) any |= !inst_[key_of(l.e)].built;
    if (!any) return changed;
  }

  // the brushes to rebuild: the changed ones and every brush whose bounds touch a changed region
  std::vector<CsgBrush> in_csg;
  std::vector<Instance*> owners;
  bool want_any = false;
  for (const Live& l : live) {
    Instance& in = inst_[key_of(l.e)];
    bool want = everything || !in.built;
    if (!want && in.have_bounds)
      for (const auto& d : dirty)
        if (boxes_touch(in.mn, in.mx, d.data(), d.data() + 3)) { want = true; break; }
    CsgBrush cb;
    cb.brush = &in.snapshot;
    cb.world = in.world;
    cb.want = want;
    want_any |= want;
    in_csg.push_back(cb);
    owners.push_back(&in);
  }
  if (!want_any) return changed;
  ensure_material(assets);
  material_count_ = assets.materials.size();
  if (base_mesh_ == ~size_t(0)) base_mesh_ = assets.meshes.size();
  const std::vector<std::vector<CsgPolygon>> polys = csg(in_csg, &stats_.csg);
  for (size_t i = 0; i < in_csg.size(); ++i) {
    if (!in_csg[i].want) continue;
    Instance& in = *owners[i];
    ++stats_.rebuilt;
    Mat4 to_local;
    MeshData md;
    if (!polys[i].empty() && invert(in.world, &to_local))
      md = brush_mesh(in.snapshot, polys[i], to_local, uint32_t(material_count_), material_);
    const bool empty = md.submeshes.empty();
    in.triangles = uint32_t(md.indices.size() / 3);
    // collider (before the mesh moves into the assets)
    if (physics) {
      if (in.collider != ~0u && in.collider_for == physics) physics->remove_mesh(in.collider);
      const uint32_t old = in.collider;
      in.collider = ~0u;
      in.collider_for = physics;
      if (!empty && in.snapshot.collide) {
        std::vector<float> xyz(md.vertices.size() * 3);
        for (size_t v = 0; v < md.vertices.size(); ++v) std::memcpy(&xyz[v * 3], md.vertices[v].pos, sizeof(float) * 3);
        in.collider = physics->add_mesh(xyz.data(), md.vertices.size(), md.indices.data(), md.indices.size() / 3);
      }
      Collider* c = world.get<Collider>(in.entity);
      if (in.collider != ~0u) {
        if (c) { c->shape = uint32_t(ColliderShape::Mesh); c->mesh = in.collider; }  // a collider set up by hand keeps its layer / mask / trigger
        else { Collider nc; nc.shape = uint32_t(ColliderShape::Mesh); nc.mesh = in.collider; world.add(in.entity, nc); }
      } else if (c && old != ~0u && c->shape == uint32_t(ColliderShape::Mesh) && c->mesh == old) {
        world.remove<Collider>(in.entity);
      }
    }
    // mesh slot
    if (in.mesh == kNoAsset || in.mesh >= assets.meshes.size()) {
      if (!empty) { assets.meshes.push_back(MeshData{}); in.mesh = uint32_t(assets.meshes.size() - 1); }
    }
    if (in.mesh != kNoAsset) {
      MeshData& slot = assets.meshes[in.mesh];
      md.revision = slot.revision + 1;
      md.layout_revision = slot.layout_revision + 1;
      slot = std::move(md);
    }
    changed = true;
    // surface entity
    if (!world.alive(in.surface)) {
      Name nm;
      std::snprintf(nm.text, sizeof nm.text, "brush surface");
      in.surface = world.create(Transform{}, Parent{in.entity}, MeshRenderer{}, nm, BrushSurface{in.entity});
    }
    if (MeshRenderer* mr = world.get<MeshRenderer>(in.surface)) {
      mr->mesh = empty ? kNoAsset : in.mesh;
      mr->material = kNoAsset;  // per-submesh materials
    }
    in.built = true;
  }
  for (const Live& l : live) inst_[key_of(l.e)].built = true;  // brushes that were not touched keep what they had
  stats_.surfaces = stats_.triangles = stats_.colliders = 0;
  for (const auto& kv : inst_) {
    if (kv.second.triangles) ++stats_.surfaces;
    stats_.triangles += kv.second.triangles;
    if (kv.second.collider != ~0u) ++stats_.colliders;
  }
  return changed;
}

void BrushSystem::reset() {
  inst_.clear();   // collider ids belong to PhysicsWorlds that may be gone: forgotten, not removed
  material_ = texture_ = kNoAsset;
  base_mesh_ = base_material_ = base_texture_ = ~size_t(0);
  material_count_ = 0;
  stats_ = Stats{};
}

void BrushSystem::detach(World& world, SceneAssets& assets) {
  for (auto& kv : inst_) {
    Instance& in = kv.second;
    if (world.alive(in.surface)) world.destroy(in.surface);
    in.surface = Entity{};
    in.mesh = kNoAsset;
    in.built = false;
    in.triangles = 0;
    in.collider = ~0u;          // the world was restored (or the assets cut back): its colliders and their PhysicsWorld are not ours to free any more
    in.collider_for = nullptr;
  }
  if (base_mesh_ != ~size_t(0) && base_mesh_ <= assets.meshes.size()) assets.meshes.resize(base_mesh_);
  if (base_material_ != ~size_t(0) && base_material_ <= assets.materials.size()) assets.materials.resize(base_material_);
  if (base_texture_ != ~size_t(0) && base_texture_ <= assets.textures.size()) assets.textures.resize(base_texture_);
  material_ = texture_ = kNoAsset;
  base_mesh_ = base_material_ = base_texture_ = ~size_t(0);
  material_count_ = 0;
}

}  // namespace ignis::brush
