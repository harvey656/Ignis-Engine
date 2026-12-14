#include "nav/nav_scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

#include "terrain/terrain.h"
#include "terrain/scatter.h"
#include "terrain/terrain_scene.h"
#include "terrain/voxel.h"
#include "terrain/water.h"

namespace ignis::nav {

namespace {

inline uint64_t key_of(Entity e) { return (uint64_t(e.index) << 32) | e.generation; }

void xform(const Mat4& m, const float p[3], float out[3]) {
  for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2] + m.m[12 + r];
}
float col_len(const Mat4& m, int c) { return std::sqrt(m.m[c * 4] * m.m[c * 4] + m.m[c * 4 + 1] * m.m[c * 4 + 1] + m.m[c * 4 + 2] * m.m[c * 4 + 2]); }

// Rotation quaternion (xyzw) of a matrix with scale removed.
void quat_of(const Mat4& m, float q[4]) {
  float r[3][3];
  for (int c = 0; c < 3; ++c) {
    const float l = std::max(col_len(m, c), 1e-9f);
    for (int k = 0; k < 3; ++k) r[k][c] = m.m[c * 4 + k] / l;
  }
  const float tr = r[0][0] + r[1][1] + r[2][2];
  if (tr > 0) {
    const float s = std::sqrt(tr + 1.f) * 2.f;
    q[3] = 0.25f * s; q[0] = (r[2][1] - r[1][2]) / s; q[1] = (r[0][2] - r[2][0]) / s; q[2] = (r[1][0] - r[0][1]) / s;
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    const float s = std::sqrt(1.f + r[0][0] - r[1][1] - r[2][2]) * 2.f;
    q[3] = (r[2][1] - r[1][2]) / s; q[0] = 0.25f * s; q[1] = (r[0][1] + r[1][0]) / s; q[2] = (r[0][2] + r[2][0]) / s;
  } else if (r[1][1] > r[2][2]) {
    const float s = std::sqrt(1.f + r[1][1] - r[0][0] - r[2][2]) * 2.f;
    q[3] = (r[0][2] - r[2][0]) / s; q[0] = (r[0][1] + r[1][0]) / s; q[1] = 0.25f * s; q[2] = (r[1][2] + r[2][1]) / s;
  } else {
    const float s = std::sqrt(1.f + r[2][2] - r[0][0] - r[1][1]) * 2.f;
    q[3] = (r[1][0] - r[0][1]) / s; q[0] = (r[0][2] + r[2][0]) / s; q[1] = (r[1][2] + r[2][1]) / s; q[2] = 0.25f * s;
  }
  const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (l > 1e-9f) for (int k = 0; k < 4; ++k) q[k] /= l;
}

bool same_volume(const Volume& a, const Volume& b) {
  if (a.shape != b.shape || a.area != b.area) return false;
  for (int k = 0; k < 3; ++k) if (std::fabs(a.centre[k] - b.centre[k]) > 1e-3f || std::fabs(a.half[k] - b.half[k]) > 1e-3f) return false;
  for (int k = 0; k < 4; ++k) if (std::fabs(a.rot[k] - b.rot[k]) > 1e-4f) return false;
  return true;
}

Volume volume_of(const WorldMatrix& wm, uint32_t shape, const float size[3], uint32_t area) {
  Volume v;
  v.shape = shape == 1 ? VolumeShape::Cylinder : VolumeShape::Box;
  const float sx = col_len(wm.m, 0), sy = col_len(wm.m, 1), sz = col_len(wm.m, 2);
  v.centre[0] = wm.m.m[12]; v.centre[1] = wm.m.m[13]; v.centre[2] = wm.m.m[14];
  if (v.shape == VolumeShape::Cylinder) { v.half[0] = size[0] * std::max(sx, sz); v.half[1] = size[1] * sy; v.half[2] = v.half[0]; }
  else { v.half[0] = size[0] * sx; v.half[1] = size[1] * sy; v.half[2] = size[2] * sz; }
  quat_of(wm.m, v.rot);
  v.area = uint8_t(std::min<uint32_t>(area, kMaxAreas - 1));
  return v;
}

}  // namespace

// Static collider triangles in world space, binned on a coarse xz grid so each tile reads only what is near it.
struct NavSystem::GeoCache {
  std::vector<float> v;                 // 9 floats per triangle
  std::map<std::pair<int, int>, std::vector<uint32_t>> bins;
  std::vector<uint32_t> big;            // triangles too large (or too far out) to bin: every query looks at them
  static constexpr float kBin = 16.f;
  void add_tri(const float a[3], const float b[3], const float c[3]) {
    for (const float* p : {a, b, c}) if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return;   // a broken collider adds nothing
    const uint32_t id = uint32_t(v.size() / 9);
    for (const float* p : {a, b, c}) v.insert(v.end(), p, p + 3);
    const float lox = std::min({a[0], b[0], c[0]}), hix = std::max({a[0], b[0], c[0]}), loz = std::min({a[2], b[2], c[2]}), hiz = std::max({a[2], b[2], c[2]});
    const double x0 = std::floor(lox / kBin), x1 = std::floor(hix / kBin), z0 = std::floor(loz / kBin), z1 = std::floor(hiz / kBin);
    if (std::max({std::fabs(x0), std::fabs(x1), std::fabs(z0), std::fabs(z1)}) > 1e8 || (x1 - x0 + 1) * (z1 - z0 + 1) > 4096) { big.push_back(id); return; }
    for (int z = int(z0); z <= int(z1); ++z)
      for (int x = int(x0); x <= int(x1); ++x) bins[{x, z}].push_back(id);
  }
  void add_box(const float c[3], const float h[3], const float q[4]) {
    Geometry g;
    g.add_box(c, h, q);
    for (size_t t = 0; t < g.triangle_count(); ++t) add_tri(&g.vertices[g.indices[t * 3] * 3], &g.vertices[g.indices[t * 3 + 1] * 3], &g.vertices[g.indices[t * 3 + 2] * 3]);
  }
  void query(const float lo[3], const float hi[3], Geometry* out) const {
    std::vector<uint32_t> ids = big;
    for (int z = int(std::floor(lo[2] / kBin)); z <= int(std::floor(hi[2] / kBin)); ++z)
      for (int x = int(std::floor(lo[0] / kBin)); x <= int(std::floor(hi[0] / kBin)); ++x) {
        auto it = bins.find({x, z});
        if (it != bins.end()) ids.insert(ids.end(), it->second.begin(), it->second.end());
      }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (uint32_t id : ids) {
      const float* t = &v[size_t(id) * 9];
      if (std::max({t[0], t[3], t[6]}) < lo[0] || std::min({t[0], t[3], t[6]}) > hi[0] || std::max({t[2], t[5], t[8]}) < lo[2] || std::min({t[2], t[5], t[8]}) > hi[2]) continue;
      out->add_triangle(t, t + 3, t + 6);
    }
  }
};

NavComponents register_nav_components(World& world, SceneSchema& schema) {
  NavComponents c{};
#define F(T, name, type) {#name, FieldType::type, uint32_t(offsetof(T, name)), 1}
#define FA(T, name, type, n) {#name, FieldType::type, uint32_t(offsetof(T, name)), n}
  c.mesh = schema.add<NavMeshVolume>(world, "NavMesh",
      {FA(NavMeshVolume, size, F32, 3), F(NavMeshVolume, agent_radius, F32), F(NavMeshVolume, agent_height, F32), F(NavMeshVolume, max_climb, F32), F(NavMeshVolume, max_slope, F32),
       F(NavMeshVolume, cell_size, F32), F(NavMeshVolume, cell_height, F32), F(NavMeshVolume, tile_cells, U32), F(NavMeshVolume, use_terrain, U32), F(NavMeshVolume, use_colliders, U32), F(NavMeshVolume, use_render_meshes, U32),
       F(NavMeshVolume, collider_mask, U32), FA(NavMeshVolume, area_cost, F32, kNamedAreas), {"file", FieldType::String, uint32_t(offsetof(NavMeshVolume, file)), uint32_t(sizeof(NavMeshVolume::file))},
       F(NavMeshVolume, enabled, U32), F(NavMeshVolume, rebuild, U32), F(NavMeshVolume, ready, U32), F(NavMeshVolume, polygons, U32), F(NavMeshVolume, tiles, U32)});
  c.agent = schema.add<NavAgent>(world, "NavAgent",
      {F(NavAgent, radius, F32), F(NavAgent, height, F32), F(NavAgent, speed, F32), F(NavAgent, accel, F32), F(NavAgent, stopping_distance, F32), F(NavAgent, avoid, U32), F(NavAgent, priority, F32),
       F(NavAgent, area_include, U32), F(NavAgent, area_exclude, U32), F(NavAgent, face_velocity, U32), F(NavAgent, turn_speed, F32), F(NavAgent, move, U32), FA(NavAgent, destination, F32, 3),
       F(NavAgent, state, U32), FA(NavAgent, velocity, F32, 3), F(NavAgent, remaining, F32), F(NavAgent, partial, U32)});
  c.obstacle = schema.add<NavObstacle>(world, "NavObstacle", {F(NavObstacle, shape, U32), FA(NavObstacle, size, F32, 3), F(NavObstacle, carve, U32), F(NavObstacle, area, U32)});
  c.area = schema.add<NavArea>(world, "NavArea", {FA(NavArea, size, F32, 3), F(NavArea, area, U32)});
  c.link = schema.add<NavLink>(world, "NavLink", {FA(NavLink, end, F32, 3), F(NavLink, radius, F32), F(NavLink, bidirectional, U32), F(NavLink, area, U32), F(NavLink, cost, F32)});
#undef F
#undef FA
  return c;
}

namespace {

Settings settings_of(const NavMeshVolume& v, const WorldMatrix* wm) {
  Settings s;
  s.agent_radius = v.agent_radius; s.agent_height = v.agent_height; s.max_climb = v.max_climb; s.max_slope_deg = v.max_slope;
  s.cell_size = v.cell_size; s.cell_height = v.cell_height; s.tile_cells = int(v.tile_cells);
  const float c[3] = {wm ? wm->m.m[12] : 0.f, wm ? wm->m.m[13] : 0.f, wm ? wm->m.m[14] : 0.f};
  for (int k = 0; k < 3; ++k) { s.bmin[k] = c[k] - v.size[k] * 0.5f; s.bmax[k] = c[k] + v.size[k] * 0.5f; }
  return s;
}

void gather_terrain(World& world, terrain::TerrainSystem* ts, const float lo[3], const float hi[3], Geometry* out) {
  if (!ts) return;
  world.each<terrain::Terrain, WorldMatrix>([&](Entity e, terrain::Terrain&, WorldMatrix& wm) {
    const terrain::TerrainData* d = ts->data(e);
    if (!d || !d->hf.valid()) return;
    const terrain::Heightfield& hf = d->hf;
    const Mat4 inv = affine_inverse(wm.m);
    float llo[3] = {1e30f, 1e30f, 1e30f}, lhi[3] = {-1e30f, -1e30f, -1e30f};
    for (int i = 0; i < 8; ++i) {
      const float c[3] = {i & 1 ? hi[0] : lo[0], i & 2 ? hi[1] : lo[1], i & 4 ? hi[2] : lo[2]};
      float l[3];
      xform(inv, c, l);
      for (int k = 0; k < 3; ++k) { llo[k] = std::min(llo[k], l[k]); lhi[k] = std::max(lhi[k], l[k]); }
    }
    if (lhi[0] < 0 || lhi[2] < 0 || llo[0] > hf.extent_x() || llo[2] > hf.extent_z()) return;
    const float inv_cell = 1.f / hf.cell();
    const int i0 = std::max(0, int(std::floor(llo[0] * inv_cell))), i1 = std::min(int(hf.width()) - 2, int(std::floor(lhi[0] * inv_cell)));
    const int j0 = std::max(0, int(std::floor(llo[2] * inv_cell))), j1 = std::min(int(hf.height()) - 2, int(std::floor(lhi[2] * inv_cell)));
    for (int j = j0; j <= j1; ++j)
      for (int i = i0; i <= i1; ++i) {
        const float x0 = float(i) * hf.cell(), x1 = x0 + hf.cell(), z0 = float(j) * hf.cell(), z1 = z0 + hf.cell();
        const float p00[3] = {x0, hf.at(uint32_t(i), uint32_t(j)), z0}, p10[3] = {x1, hf.at(uint32_t(i + 1), uint32_t(j)), z0};
        const float p01[3] = {x0, hf.at(uint32_t(i), uint32_t(j + 1)), z1}, p11[3] = {x1, hf.at(uint32_t(i + 1), uint32_t(j + 1)), z1};
        float w00[3], w10[3], w01[3], w11[3];
        xform(wm.m, p00, w00); xform(wm.m, p10, w10); xform(wm.m, p01, w01); xform(wm.m, p11, w11);
        out->add_triangle(w00, w01, w11);
        out->add_triangle(w00, w11, w10);
      }
  });
}

}  // namespace

void NavSystem::bind_source(World& world, const NavMeshVolume& cfg, const NavInputs& in) {
  World* w = &world;
  const NavInputs inputs = in;
  const bool use_terrain = cfg.use_terrain != 0;
  std::shared_ptr<GeoCache> cache = cache_;
  mesh.set_source([w, inputs, use_terrain, cache](const float lo[3], const float hi[3], Geometry* out) {
    if (use_terrain) gather_terrain(*w, inputs.terrain, lo, hi, out);
    if (cache) cache->query(lo, hi, out);
  });
}

bool NavSystem::bake(World& world, const NavInputs& in, bool use_file, std::string* error) {
  auto fail = [&](const std::string& m) { error_ = m; if (error) *error = m; bake_failed_ = true; return false; };
  Entity ve;
  NavMeshVolume cfg;
  const WorldMatrix* wm = nullptr;
  bool found = false;
  world.each<NavMeshVolume>([&](Entity e, NavMeshVolume& v) {
    if (found || !v.enabled) return;
    found = true; ve = e; cfg = v;
  });
  if (!found) { mesh = NavMesh(); volume_ = Entity{}; return fail("no enabled NavMesh volume in the scene"); }
  wm = world.get<WorldMatrix>(ve);
  inputs_ = in;
  volume_ = ve;
  baked_cfg_ = cfg;
  const Settings s = settings_of(cfg, wm);
  // static collider geometry
  cache_ = std::make_shared<GeoCache>();
  if (cfg.use_colliders) {
    world.each<Collider, WorldMatrix>([&](Entity e, Collider& c, WorldMatrix& m) {
      if (c.trigger || !(c.layer & cfg.collider_mask)) return;
      if (world.has<terrain::Terrain>(e) || world.has<NavAgent>(e)) return;   // heightfield colliders come from the terrain; agents are not ground
      if (const RigidBody* rb = world.get<RigidBody>(e)) if (rb->type != uint32_t(BodyType::Static)) return;
      const float sx = col_len(m.m, 0), sy = col_len(m.m, 1), sz = col_len(m.m, 2);
      float centre[3], q[4];
      xform(m.m, c.offset, centre);
      quat_of(m.m, q);
      switch (ColliderShape(c.shape)) {
        case ColliderShape::Box: { const float h[3] = {c.size[0] * sx, c.size[1] * sy, c.size[2] * sz}; cache_->add_box(centre, h, q); break; }
        case ColliderShape::Sphere: { const float r = c.size[0] * std::max({sx, sy, sz}); const float h[3] = {r, r, r}; cache_->add_box(centre, h, q); break; }
        case ColliderShape::Capsule: {
          const float r = c.size[0] * std::max(sx, sz);
          const float h[3] = {r, c.size[1] * sy + r, r};
          cache_->add_box(centre, h, q);
          break;
        }
        case ColliderShape::Mesh: {
          std::vector<float> v;
          std::vector<uint32_t> idx;
          if (!in.physics || !in.physics->mesh_triangles(c.mesh, &v, &idx)) break;
          std::vector<float> wv(v.size());
          for (size_t i = 0; i + 2 < v.size(); i += 3) {
            const float l[3] = {v[i] + c.offset[0], v[i + 1] + c.offset[1], v[i + 2] + c.offset[2]};
            xform(m.m, l, &wv[i]);
          }
          for (size_t t = 0; t + 2 < idx.size(); t += 3)
            if (size_t(std::max({idx[t], idx[t + 1], idx[t + 2]})) * 3 + 2 < wv.size()) cache_->add_tri(&wv[idx[t] * 3], &wv[idx[t + 1] * 3], &wv[idx[t + 2] * 3]);
          break;
        }
        default: break;   // hulls and compounds are left out
      }
    });
  }
  if (cfg.use_render_meshes && in.assets) {
    world.each<MeshRenderer, WorldMatrix>([&](Entity e, MeshRenderer& mr, WorldMatrix& m) {
      if (mr.mesh >= in.assets->meshes.size()) return;
      if (world.has<terrain::TerrainChunk>(e) || world.has<terrain::VoxelChunk>(e) || world.has<terrain::ScatterCell>(e) || world.has<terrain::WaterSurface>(e) || world.has<NavAgent>(e)) return;
      const MeshData& md = in.assets->meshes[mr.mesh];
      for (const SubMesh& sm : md.submeshes) {
        if (sm.skinned || uint64_t(sm.first_index) + sm.index_count > md.indices.size()) continue;
        for (uint32_t i = 0; i + 2 < sm.index_count; i += 3) {
          float w[3][3];
          bool ok = true;
          for (int k = 0; k < 3; ++k) {
            const int64_t vi = int64_t(sm.base_vertex) + int64_t(md.indices[sm.first_index + i + uint32_t(k)]);
            if (vi < 0 || size_t(vi) >= md.vertices.size()) { ok = false; break; }
            xform(m.m, md.vertices[size_t(vi)].pos, w[k]);
          }
          if (ok) cache_->add_tri(w[0], w[1], w[2]);
        }
      }
    });
  }
  bind_source(world, cfg, in);
  std::string err;
  bool loaded = false;
  if (use_file && cfg.file[0]) {
    std::ifstream f(cfg.file, std::ios::binary);
    if (f) {
      std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      loaded = mesh.load(bytes.data(), bytes.size(), &err);
      if (!loaded) std::fprintf(stderr, "nav: cannot use %s (%s); baking from the scene\n", cfg.file, err.c_str());
    }
  }
  if (!loaded) {
    if (!mesh.build(s, [&](const float* lo, const float* hi, Geometry* g) {
          if (cfg.use_terrain) gather_terrain(world, in.terrain, lo, hi, g);
          if (cache_) cache_->query(lo, hi, g);
        }, &err)) return fail(err.empty() ? "nothing walkable in the bake volume" : err);
    bind_source(world, cfg, in);
  }
  edits_->rects.clear();   // the bake saw the current heights
  bake_failed_ = false;
  error_.clear();
  ++baked_;
  if (NavMeshVolume* v = world.get<NavMeshVolume>(ve)) {
    v->ready = 1; v->rebuild = 0;
    const Stats st = mesh.stats();
    v->polygons = st.polygons; v->tiles = st.tiles;
  }
  return true;
}

bool NavSystem::save(World& world, const std::string& path, std::string* error) const {
  (void)world;
  auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
  std::vector<uint8_t> bytes;
  if (!mesh.save(&bytes)) return fail("no navmesh to save");
  const std::string target = path.empty() ? std::string(baked_cfg_.file) : path;
  if (target.empty()) return fail("no file name (set NavMesh.file)");
  std::ofstream f(target + ".tmp", std::ios::binary | std::ios::trunc);
  if (!f) return fail("cannot write " + target);
  f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  f.close();
  if (!f) return fail("write failed: " + target);
  std::remove(target.c_str());
  if (std::rename((target + ".tmp").c_str(), target.c_str()) != 0) return fail("cannot replace " + target);
  return true;
}

void NavSystem::reset() {
  mesh = NavMesh();
  crowd = Crowd();
  crowd.set_mesh(&mesh);
  volume_ = Entity{};
  obstacles_.clear(); areas_.clear(); links_.clear();
  agent_rt_.clear();
  edits_->rects.clear();
  cache_.reset();
  bake_failed_ = false;
  error_.clear();
}

Filter NavSystem::default_filter() const {
  Filter f;
  for (uint32_t i = 1; i < kNamedAreas; ++i) f.cost[i] = std::max(0.01f, baked_cfg_.area_cost[i]);
  return f;
}

void NavSystem::forget_entities() {
  for (auto& kv : obstacles_) if (kv.second.handle) mesh.remove_obstacle(kv.second.handle);
  for (auto& kv : areas_) if (kv.second.handle) mesh.remove_area_volume(kv.second.handle);
  for (auto& kv : links_) if (kv.second.handle) mesh.remove_link(kv.second.handle);
  obstacles_.clear(); areas_.clear(); links_.clear();
  for (auto& kv : agent_rt_) crowd.remove_agent(kv.second.id);
  agent_rt_.clear();
  if (mesh.valid()) mesh.update(0);
}

uint32_t NavSystem::agent_of(Entity e) const {
  auto it = agent_rt_.find(key_of(e));
  return it == agent_rt_.end() ? 0 : it->second.id;
}

void NavSystem::sync_volumes(World& world) {
  const uint32_t frame = frame_;
  world.each<NavObstacle, WorldMatrix>([&](Entity e, NavObstacle& o, WorldMatrix& wm) {
    if (!o.carve) return;
    Tracked& t = obstacles_[key_of(e)];
    const Volume v = volume_of(wm, o.shape, o.size, o.area);
    if (!t.handle) { t.handle = mesh.add_obstacle(v); t.v = v; }
    else if (!same_volume(t.v, v)) { mesh.move_obstacle(t.handle, v); t.v = v; }
    t.seen = frame;
  });
  for (auto it = obstacles_.begin(); it != obstacles_.end();) {
    if (it->second.seen != frame) { if (it->second.handle) mesh.remove_obstacle(it->second.handle); it = obstacles_.erase(it); } else ++it;
  }
  world.each<NavArea, WorldMatrix>([&](Entity e, NavArea& a, WorldMatrix& wm) {
    Tracked& t = areas_[key_of(e)];
    const Volume v = volume_of(wm, 0, a.size, a.area);
    if (!t.handle) { t.handle = mesh.add_area_volume(v); t.v = v; }
    else if (!same_volume(t.v, v)) { mesh.remove_area_volume(t.handle); t.handle = mesh.add_area_volume(v); t.v = v; }
    t.seen = frame;
  });
  for (auto it = areas_.begin(); it != areas_.end();) {
    if (it->second.seen != frame) { if (it->second.handle) mesh.remove_area_volume(it->second.handle); it = areas_.erase(it); } else ++it;
  }
  world.each<NavLink, WorldMatrix>([&](Entity e, NavLink& l, WorldMatrix& wm) {
    Tracked& t = links_[key_of(e)];
    OffMeshLink o;
    o.a[0] = wm.m.m[12]; o.a[1] = wm.m.m[13]; o.a[2] = wm.m.m[14];
    std::memcpy(o.b, l.end, sizeof(o.b));
    o.radius = l.radius; o.bidirectional = l.bidirectional != 0; o.area = uint8_t(std::min<uint32_t>(l.area, kMaxAreas - 1)); o.cost = l.cost;
    const bool same = t.handle && std::memcmp(t.l.a, o.a, sizeof(o.a)) == 0 && std::memcmp(t.l.b, o.b, sizeof(o.b)) == 0 && t.l.radius == o.radius && t.l.bidirectional == o.bidirectional &&
                      t.l.area == o.area && t.l.cost == o.cost;
    if (!same) {
      if (t.handle) mesh.remove_link(t.handle);
      t.handle = mesh.add_link(o);
      t.l = o;
    }
    t.seen = frame;
  });
  for (auto it = links_.begin(); it != links_.end();) {
    if (it->second.seen != frame) { if (it->second.handle) mesh.remove_link(it->second.handle); it = links_.erase(it); } else ++it;
  }
}

void NavSystem::sync_agents(World& world, float dt) {
  const uint32_t frame = frame_;
  Filter base;
  for (uint32_t i = 1; i < kNamedAreas; ++i) base.cost[i] = std::max(0.01f, baked_cfg_.area_cost[i]);
  world.each<NavAgent, Transform>([&](Entity e, NavAgent& a, Transform& t) {
    AgentRt& rt = agent_rt_[key_of(e)];
    rt.seen = frame;
    if (!rt.id) {
      AgentParams p;
      rt.id = crowd.add_agent(t.position, p);
      std::memcpy(rt.written, t.position, sizeof(rt.written));
    } else {
      const float dx = t.position[0] - rt.written[0], dy = t.position[1] - rt.written[1], dz = t.position[2] - rt.written[2];
      if (dx * dx + dy * dy + dz * dz > 0.05f * 0.05f) crowd.warp(rt.id, t.position);   // somebody moved it
    }
    AgentParams* p = crowd.params(rt.id);
    if (!p) return;
    p->radius = a.radius; p->height = a.height; p->max_speed = a.speed; p->max_accel = a.accel; p->stopping_distance = a.stopping_distance;
    p->avoid = a.avoid != 0; p->priority = std::max(0.01f, a.priority);
    p->filter = base;
    p->filter.include = a.area_include; p->filter.exclude = a.area_exclude;
    if (a.move) {
      const bool changed = !rt.applied || std::fabs(rt.dest[0] - a.destination[0]) > 1e-3f || std::fabs(rt.dest[1] - a.destination[1]) > 1e-3f || std::fabs(rt.dest[2] - a.destination[2]) > 1e-3f;
      if (changed) { crowd.set_destination(rt.id, a.destination); std::memcpy(rt.dest, a.destination, sizeof(rt.dest)); rt.applied = true; }
    } else if (rt.applied) {
      crowd.stop(rt.id);
      rt.applied = false;
    }
  });
  for (auto it = agent_rt_.begin(); it != agent_rt_.end();) {
    if (it->second.seen != frame) { crowd.remove_agent(it->second.id); it = agent_rt_.erase(it); } else ++it;
  }
  crowd.update(dt);
  world.each<NavAgent, Transform>([&](Entity e, NavAgent& a, Transform& t) {
    auto it = agent_rt_.find(key_of(e));
    if (it == agent_rt_.end()) return;
    AgentRt& rt = it->second;
    const AgentInfo* info = crowd.info(rt.id);
    if (!info) return;
    a.state = uint32_t(info->state);
    std::memcpy(a.velocity, info->velocity, sizeof(a.velocity));
    a.remaining = info->remaining;
    a.partial = info->partial ? 1u : 0u;
    if (info->state == AgentState::Lost) return;
    std::memcpy(t.position, info->position, sizeof(t.position));
    std::memcpy(rt.written, t.position, sizeof(rt.written));
    if (a.face_velocity) {
      const float vx = info->velocity[0], vz = info->velocity[2];
      if (vx * vx + vz * vz > 0.04f) {
        const float target = std::atan2(-vx, -vz);
        float d = target - rt.yaw;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        const float step = a.turn_speed * 3.14159265f / 180.f * dt;
        rt.yaw += std::max(-step, std::min(step, d));
        t.rotation[0] = 0; t.rotation[1] = std::sin(rt.yaw * 0.5f); t.rotation[2] = 0; t.rotation[3] = std::cos(rt.yaw * 0.5f);
      }
    }
  });
}

void NavSystem::update(World& world, float dt, const NavInputs& in) {
  ++frame_;
  inputs_ = in;
  // the bake volume
  Entity ve;
  const NavMeshVolume* vol = nullptr;
  world.each<NavMeshVolume>([&](Entity e, NavMeshVolume& v) { if (!vol && v.enabled) { ve = e; vol = &v; } });
  if (!vol) {
    if (mesh.valid()) { mesh = NavMesh(); crowd.set_mesh(&mesh); }
    obstacles_.clear(); areas_.clear(); links_.clear();
    volume_ = Entity{};
    bake_failed_ = false;
    for (auto& kv : agent_rt_) crowd.remove_agent(kv.second.id);
    agent_rt_.clear();
    return;
  }
  const bool entity_changed = !(ve == volume_);
  const bool cfg_changed = std::memcmp(&baked_cfg_, vol, offsetof(NavMeshVolume, rebuild)) != 0;   // everything before the flags
  // wait (a little) for the volume's matrix and for terrains to finish building: the first frames of a scene have neither
  bool scene_ready = world.get<WorldMatrix>(ve) != nullptr;
  if (scene_ready && vol->use_terrain && in.terrain) world.each<terrain::Terrain>([&](Entity, terrain::Terrain& t) { if (!t.ready) scene_ready = false; });
  if (!scene_ready && !mesh.valid() && wait_frames_ < 120) { ++wait_frames_; return; }
  if (vol->rebuild || entity_changed || (!mesh.valid() && !bake_failed_) || (bake_failed_ && cfg_changed)) {
    const bool use_file = !vol->rebuild;   // an explicit rebuild always rasterises the scene
    std::string err;
    if (!bake(world, in, use_file, &err)) std::fprintf(stderr, "nav: %s\n", err.c_str());
    // handles of obstacles etc. survive a rebuild (the mesh keeps its volumes); a fresh mesh object (no volume) re-adds them below
    if (!mesh.valid()) return;
  }
  bind_source(world, baked_cfg_, in);
  // terrain edits dirty the tiles beneath them (the terrain system tells us which samples changed)
  if (in.terrain) {
    std::shared_ptr<EditQueue> q = edits_;
    in.terrain->on_height_edit = [q](Entity e, const terrain::DirtyRect& r) { q->rects[key_of(e)].merge(r); };
    if (!edits_->rects.empty()) {
      world.each<terrain::Terrain, WorldMatrix>([&](Entity e, terrain::Terrain&, WorldMatrix& wm) {
        auto it = edits_->rects.find(key_of(e));
        const terrain::TerrainData* d = in.terrain->data(e);
        if (it == edits_->rects.end() || !d) return;
        const terrain::DirtyRect& r = it->second;
        const float c = d->hf.cell();
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (int i = 0; i < 8; ++i) {
          const float lp[3] = {(i & 1 ? float(r.i1 + 1) : float(r.i0) - 1.f) * c, i & 2 ? 1e4f : -1e4f, (i & 4 ? float(r.j1 + 1) : float(r.j0) - 1.f) * c};
          float w[3];
          xform(wm.m, lp, w);
          for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], w[k]); hi[k] = std::max(hi[k], w[k]); }
        }
        mesh.mark_dirty(lo, hi);
      });
      edits_->rects.clear();
    }
  }
  sync_volumes(world);
  mesh.update(4);
  sync_agents(world, dt);
}

}  // namespace ignis::nav
