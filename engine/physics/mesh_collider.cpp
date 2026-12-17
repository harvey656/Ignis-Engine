#include "physics/mesh_collider.h"

#include <algorithm>
#include <vector>

#include "physics/hull.h"

namespace ignis {

namespace {

uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }

// The full-detail triangles of every submesh (LOD ranges are not part of the shape), in the mesh's own space.
void gather(const MeshData& m, std::vector<float>* xyz, std::vector<uint32_t>* idx) {
  xyz->reserve(m.vertices.size() * 3);
  for (const Vertex& v : m.vertices) xyz->insert(xyz->end(), {v.pos[0], v.pos[1], v.pos[2]});
  for (const SubMesh& sm : m.submeshes) {
    if (uint64_t(sm.first_index) + sm.index_count > m.indices.size()) continue;
    for (uint32_t i = 0; i + 2 < sm.index_count; i += 3) {
      uint32_t t[3];
      bool ok = true;
      for (int k = 0; k < 3; ++k) {
        const int64_t v = int64_t(m.indices[sm.first_index + i + uint32_t(k)]) + sm.base_vertex;
        ok = ok && v >= 0 && v < int64_t(m.vertices.size());
        t[k] = uint32_t(v);
      }
      if (ok) idx->insert(idx->end(), {t[0], t[1], t[2]});
    }
  }
}

}  // namespace

const MeshColliderSystem::Shape* MeshColliderSystem::shape_for(const MeshData& mesh, uint32_t index, MeshColliderKind kind, uint32_t parts,
                                                              PhysicsWorld& physics) {
  if (kind != MeshColliderKind::Decomposed) parts = 0;
  Shape& s = shapes_[{index, uint32_t(kind), parts}];
  const uint64_t rev = (uint64_t(mesh.layout_revision) << 32) ^ mesh.vertices.size();
  if (s.built && s.revision == rev) return &s;
  s = Shape{};
  s.built = true;
  s.gen = next_gen_++;
  s.revision = rev;
  std::vector<float> xyz;
  std::vector<uint32_t> idx;
  gather(mesh, &xyz, &idx);
  if (idx.empty()) return &s;
  // only the vertices the triangles use (meshes can carry unused ones)
  std::vector<float> used;
  {
    std::vector<char> mark(xyz.size() / 3, 0);
    for (uint32_t i : idx) mark[i] = 1;
    for (size_t v = 0; v < mark.size(); ++v)
      if (mark[v]) used.insert(used.end(), {xyz[v * 3], xyz[v * 3 + 1], xyz[v * 3 + 2]});
  }
  switch (kind) {
    case MeshColliderKind::Box: {
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (size_t i = 0; i < used.size(); i += 3)
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], used[i + size_t(a)]); hi[a] = std::max(hi[a], used[i + size_t(a)]); }
      s.collider.shape = uint32_t(ColliderShape::Box);
      for (int a = 0; a < 3; ++a) {
        s.collider.size[a] = std::max((hi[a] - lo[a]) * 0.5f, 1e-3f);   // flat meshes still get a thin box
        s.collider.offset[a] = (hi[a] + lo[a]) * 0.5f;
      }
      s.ok = true;
      break;
    }
    case MeshColliderKind::Hull: {
      const uint32_t id = physics.add_hull(used.data(), used.size() / 3);
      if (id != UINT32_MAX) { s.collider.shape = uint32_t(ColliderShape::Hull); s.collider.mesh = id; s.ok = true; ++stats_.shapes; }
      break;
    }
    case MeshColliderKind::Decomposed: {
      DecomposeSettings ds;
      ds.max_hulls = int(std::clamp(parts, 1u, 32u));
      size_t n = 0;
      const uint32_t id = physics.add_convex_decomposition(xyz.data(), xyz.size() / 3, idx.data(), idx.size() / 3, ds, &n);
      if (id != UINT32_MAX) {
        s.collider.shape = uint32_t(ColliderShape::Compound);
        s.collider.mesh = id;
        s.ok = true;
        ++stats_.shapes;
        stats_.hull_parts += uint32_t(n);
      } else {   // not closed enough to voxelise: one hull is the next best thing that can move
        const uint32_t h = physics.add_hull(used.data(), used.size() / 3);
        if (h != UINT32_MAX) { s.collider.shape = uint32_t(ColliderShape::Hull); s.collider.mesh = h; s.ok = true; ++stats_.shapes; }
      }
      break;
    }
    case MeshColliderKind::Mesh: {
      s.collider.shape = uint32_t(ColliderShape::Mesh);
      s.collider.mesh = physics.add_mesh(xyz.data(), xyz.size() / 3, idx.data(), idx.size() / 3);
      s.ok = true;
      ++stats_.shapes;
      break;
    }
  }
  return &s;
}

void MeshColliderSystem::reset(World* world) {
  if (world)
    for (auto& [k, in] : inst_)
      if (in.proxy.valid() && world->alive(in.proxy)) world->destroy(in.proxy);
  shapes_.clear();
  inst_.clear();
  physics_ = nullptr;
  stats_ = Stats{};
}

void MeshColliderSystem::update(World& world, const SceneAssets& assets, PhysicsWorld& physics) {
  if (physics_ != &physics) {   // shapes belong to one physics world
    shapes_.clear();
    for (auto& [k, in] : inst_)
      if (in.proxy.valid() && world.alive(in.proxy)) world.destroy(in.proxy);
    inst_.clear();
    physics_ = &physics;
    stats_ = Stats{};
  }
  struct Job { Entity e; MeshCollider mc; uint32_t mesh; };
  std::vector<Job> jobs;
  world.each<MeshCollider>([&](Entity e, MeshCollider& mc) {
    uint32_t mesh = mc.mesh;
    if (mesh == kNoAsset)
      if (const MeshRenderer* mr = world.get<MeshRenderer>(e)) mesh = mr->mesh;
    jobs.push_back({e, mc, mesh});
  });
  std::unordered_map<uint64_t, Inst> next;
  uint32_t colliders = 0, proxies = 0, failed = 0;
  for (const Job& j : jobs) {
    const uint64_t key = key_of(j.e);
    Inst in;
    if (auto it = inst_.find(key); it != inst_.end()) { in = it->second; inst_.erase(it); }
    const RigidBody* rb = world.get<RigidBody>(j.e);
    const bool moving = rb && rb->type != uint32_t(BodyType::Static);
    MeshColliderKind kind = MeshColliderKind(std::min(j.mc.kind, 3u));
    if (moving && kind == MeshColliderKind::Mesh) kind = MeshColliderKind::Decomposed;   // triangle meshes cannot move
    const Shape* shape = j.mesh < assets.meshes.size() ? shape_for(assets.meshes[j.mesh], j.mesh, kind, j.mc.max_hulls, physics) : nullptr;
    if (!shape || !shape->ok) {
      ++failed;
      if (in.proxy.valid() && world.alive(in.proxy)) world.destroy(in.proxy);
      continue;
    }
    Collider c = shape->collider;
    c.layer = j.mc.layer;
    c.mask = j.mc.mask;
    c.trigger = j.mc.trigger;
    ++colliders;
    if (moving || !world.get<Parent>(j.e)) {   // on the entity itself
      if (in.proxy.valid() && world.alive(in.proxy)) world.destroy(in.proxy);
      in.proxy = Entity{};
      const Collider* have = world.get<Collider>(j.e);
      if (!have || in.gen != shape->gen || have->mesh != c.mesh || have->shape != c.shape || have->layer != c.layer || have->mask != c.mask ||
          have->trigger != c.trigger)
        world.add(j.e, c);
    } else {   // a static child node: a top-level proxy at its world matrix
      const WorldMatrix* wm = world.get<WorldMatrix>(j.e);
      const Transform t = wm ? decompose(wm->m) : (world.get<Transform>(j.e) ? *world.get<Transform>(j.e) : Transform{});
      if (!in.proxy.valid() || !world.alive(in.proxy)) {
        in.proxy = world.create(t, c, MeshColliderProxy{j.e});
      } else {
        Transform* pt = world.get<Transform>(in.proxy);
        bool moved = !pt;
        if (pt)
          for (int a = 0; a < 3 && !moved; ++a) moved = pt->position[a] != t.position[a] || pt->scale[a] != t.scale[a];
        if (pt)
          for (int a = 0; a < 4 && !moved; ++a) moved = pt->rotation[a] != t.rotation[a];
        if (moved) world.add(in.proxy, t);
        if (in.gen != shape->gen) world.add(in.proxy, c);
      }
      ++proxies;
    }
    in.gen = shape->gen;
    next.emplace(key, in);
  }
  for (auto& [k, in] : inst_)   // MeshCollider removed or entity gone: drop its proxy
    if (in.proxy.valid() && world.alive(in.proxy)) world.destroy(in.proxy);
  inst_ = std::move(next);
  stats_.colliders = colliders;
  stats_.proxies = proxies;
  stats_.failed = failed;
}

}  // namespace ignis
