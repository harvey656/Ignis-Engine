// Heightfield colliders: bodies come to rest on the surface, ray casts agree with both Heightfield::raycast and an equivalent triangle mesh, scale /
// rotation / translation of the terrain entity are honoured, edits move the ground, and TerrainSystem keeps the Collider and the ground queries in step.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

static Heightfield hills() {
  NoiseParams p;
  p.seed = 9; p.frequency = 0.03f; p.amplitude = 5.f; p.offset = 10.f; p.octaves = 4;
  return make_noise_heightfield(65, 65, 1.f, p);
}

// The same surface as a triangle mesh (same triangulation).
static uint32_t add_as_mesh(PhysicsWorld& pw, const Heightfield& hf) {
  std::vector<float> v;
  std::vector<uint32_t> idx;
  for (uint32_t j = 0; j < hf.height(); ++j)
    for (uint32_t i = 0; i < hf.width(); ++i) { v.push_back(float(i) * hf.cell()); v.push_back(hf.at(i, j)); v.push_back(float(j) * hf.cell()); }
  for (uint32_t j = 0; j + 1 < hf.height(); ++j)
    for (uint32_t i = 0; i + 1 < hf.width(); ++i) {
      const uint32_t v00 = j * hf.width() + i, v10 = v00 + 1, v01 = v00 + hf.width(), v11 = v01 + 1;
      for (uint32_t k : {v00, v01, v11, v00, v11, v10}) idx.push_back(k);
    }
  return pw.add_mesh(v.data(), v.size() / 3, idx.data(), idx.size() / 3);
}

int main() {
  const Heightfield hf = hills();

  // ---- registration ----
  {
    PhysicsWorld pw;
    CHECK(pw.add_heightfield(Heightfield()) == UINT32_MAX);
    const uint32_t id = pw.add_heightfield(hf);
    CHECK(id == 0 && pw.mesh_count() == 1);
    CHECK(pw.update_heightfield(id, hf) && !pw.update_heightfield(5, hf) && !pw.update_heightfield(id, Heightfield()));
    const float tri[9] = {0, 0, 0, 1, 0, 0, 0, 0, 1};
    const uint32_t tri_idx[3] = {0, 1, 2};
    const uint32_t mesh_id = pw.add_mesh(tri, 3, tri_idx, 1);
    CHECK(!pw.update_heightfield(mesh_id, hf));  // a plain mesh is not a heightfield
  }

  // ---- ray casts agree with the heightfield and with a triangle mesh of the same surface ----
  {
    PhysicsWorld pw_hf, pw_mesh;
    World w_hf, w_mesh;
    const uint32_t a = pw_hf.add_heightfield(hf), b = add_as_mesh(pw_mesh, hf);
    Transform t;
    t.position[0] = 20.f; t.position[1] = -3.f; t.position[2] = 7.f;
    const float yaw = 0.6f;
    t.rotation[1] = std::sin(yaw * 0.5f); t.rotation[3] = std::cos(yaw * 0.5f);
    t.scale[0] = 1.5f; t.scale[1] = 2.f; t.scale[2] = 0.75f;
    Collider ca, cb;
    ca.shape = cb.shape = uint32_t(ColliderShape::Mesh);
    ca.mesh = a; cb.mesh = b;
    w_hf.create(t, ca);
    w_mesh.create(t, cb);
    uint32_t state = 777u;
    auto rnd = [&state]() { state = state * 1664525u + 1013904223u; return float(state >> 8) / float(1u << 24); };
    int hits = 0;
    for (int k = 0; k < 300; ++k) {
      const float o[3] = {rnd() * 70.f + 20.f, rnd() * 40.f + 10.f, rnd() * 50.f - 5.f};
      float d[3] = {rnd() * 1.2f - 0.6f, -rnd() - 0.2f, rnd() * 1.2f - 0.6f};
      RayHit h1, h2;
      const bool r1 = pw_hf.raycast(w_hf, o, d, 200.f, &h1), r2 = pw_mesh.raycast(w_mesh, o, d, 200.f, &h2);
      if (r1 != r2) { CHECK(r1 ? std::fabs(h1.distance - 200.f) < 0.5f : std::fabs(h2.distance - 200.f) < 0.5f); continue; }  // grazing the footprint's edge
      if (!r1) continue;
      ++hits;
      CHECK(near(h1.distance, h2.distance, 2e-3f));
      for (int c = 0; c < 3; ++c) CHECK(near(h1.point[c], h2.point[c], 2e-3f) && near(h1.normal[c], h2.normal[c], 2e-3f));
      CHECK(h1.normal[0] * d[0] + h1.normal[1] * d[1] + h1.normal[2] * d[2] < 0.f);  // faces the ray origin
    }
    CHECK(hits > 100);
  }

  // ---- bodies rest on it, like they rest on the mesh ----
  {
    auto settle = [&](bool use_hf, int shape, float* y_out, float* x_out) {
      PhysicsWorld pw;
      World world;
      Collider ground;
      ground.shape = uint32_t(ColliderShape::Mesh);
      ground.mesh = use_hf ? pw.add_heightfield(hf) : add_as_mesh(pw, hf);
      Transform gt;
      gt.position[0] = -5.f; gt.position[2] = -5.f;
      world.create(gt, ground);
      Transform bt;
      bt.position[0] = 25.f; bt.position[1] = 22.f; bt.position[2] = 30.f;
      Collider c;
      c.shape = uint32_t(shape);
      c.size[0] = shape == 0 ? 0.5f : 0.6f; c.size[1] = shape == 0 ? 0.5f : 0.5f; c.size[2] = 0.5f;
      RigidBody rb;
      rb.friction = 0.9f; rb.restitution = 0.f;
      const Entity e = world.create(bt, c, rb);
      for (int i = 0; i < 600; ++i) pw.step(world, 1.f / 120.f);
      *y_out = world.get<Transform>(e)->position[1];
      *x_out = world.get<Transform>(e)->position[0];
      return world.get<RigidBody>(e);
    };
    for (int shape : {int(ColliderShape::Sphere), int(ColliderShape::Box), int(ColliderShape::Capsule)}) {
      float y_hf, x_hf, y_mesh, x_mesh;
      settle(true, shape, &y_hf, &x_hf);
      settle(false, shape, &y_mesh, &x_mesh);
      CHECK(y_hf > 5.f && y_hf < 22.f);                       // it landed on the ground, did not fall through
      CHECK(near(y_hf, y_mesh, 0.05f) && near(x_hf, x_mesh, 0.15f));  // and ends where the triangle mesh puts it
    }
    // a sphere at rest on gentle ground sits one radius above the surface
    PhysicsWorld pw;
    World world;
    Heightfield flat(33, 33, 1.f, 4.f);
    Collider ground;
    ground.shape = uint32_t(ColliderShape::Mesh);
    ground.mesh = pw.add_heightfield(flat);
    world.create(Transform{}, ground);
    Transform st;
    st.position[0] = 16.f; st.position[1] = 9.f; st.position[2] = 16.f;
    Collider sc;
    sc.shape = uint32_t(ColliderShape::Sphere);
    sc.size[0] = 0.5f;
    const Entity ball = world.create(st, sc, RigidBody{});
    for (int i = 0; i < 400; ++i) pw.step(world, 1.f / 120.f);
    CHECK(near(world.get<Transform>(ball)->position[1], 4.5f, 0.03f));
    // sculpting: raise the ground by 0.3 m under it (a body buried deeper than half its size is a tunnelled sheet case, see PHYSICS.md)
    Heightfield raised = flat;
    for (float& v : raised.heights) v += 0.3f;
    CHECK(pw.update_heightfield(ground.mesh, raised));
    for (int i = 0; i < 400; ++i) pw.step(world, 1.f / 120.f);
    CHECK(near(world.get<Transform>(ball)->position[1], 4.8f, 0.05f));
  }

  // ---- TerrainSystem: Collider, queries ----
  {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    Terrain t;
    t.samples_x = t.samples_z = 65;
    t.cell = 2.f;
    t.chunk_cells = 16; t.max_lod = 2; t.texture_size = 64;
    t.amplitude = 6.f; t.offset = 20.f; t.frequency = 0.02f;
    Transform tt;
    tt.position[0] = 100.f; tt.position[1] = 5.f; tt.position[2] = -40.f;
    tt.scale[0] = tt.scale[1] = tt.scale[2] = 2.f;  // 256 m wide
    const Entity te = world.create(tt, t);
    PhysicsWorld pw;
    TerrainSystem sys;
    TerrainView view;
    sys.update(world, assets, view);  // no physics: no collider
    CHECK(!world.has<Collider>(te) && pw.mesh_count() == 0);
    sys.update(world, assets, view, &pw);
    CHECK(world.has<Collider>(te) && pw.mesh_count() == 1);
    const Collider* col = world.get<Collider>(te);
    CHECK(col->shape == uint32_t(ColliderShape::Mesh) && col->mesh == 0);
    sys.update(world, assets, view, &pw);
    CHECK(pw.mesh_count() == 1);  // not registered again

    propagate_transforms(world);
    const TerrainData* td = sys.data(te);
    CHECK(td != nullptr);
    // ground queries agree with the grid, transformed by the entity's Transform
    for (float lx : {10.f, 63.3f, 120.f}) {
      for (float lz : {4.f, 70.7f, 125.f}) {
        const float wx = 100.f + lx * 2.f, wz = -40.f + lz * 2.f;
        float y, n[3];
        CHECK(sys.height_at(world, wx, wz, &y, n));
        CHECK(near(y, 5.f + 2.f * td->hf.height_at(lx, lz), 1e-2f) && n[1] > 0.f && near(n[0] * n[0] + n[1] * n[1] + n[2] * n[2], 1.f, 1e-3f));
        // the physics ray cast down onto the collider finds the same height
        const float o[3] = {wx, 200.f, wz}, d[3] = {0, -1, 0};
        RayHit rh;
        CHECK(pw.raycast(world, o, d, 400.f, &rh) && near(rh.point[1], y, 2e-2f));
        TerrainHit th;
        CHECK(sys.raycast(world, o, d, 400.f, &th) && near(th.point[1], y, 2e-2f) && near(th.t, 200.f - y, 2e-2f) && th.terrain == te);
      }
    }
    float y;
    CHECK(!sys.height_at(world, 5000.f, 0.f, &y));  // outside the footprint
    const float o[3] = {100.f, 300.f, -40.f}, up[3] = {0, 1, 0};
    TerrainHit th;
    CHECK(!sys.raycast(world, o, up, 1000.f, &th));
    const float short_d[3] = {0, -1, 0};
    CHECK(!sys.raycast(world, o, short_d, 5.f, &th));
    // a non-unit direction gives the same world distance
    const float o2[3] = {200.f, 200.f, 20.f}, d3[3] = {0, -3, 0};
    TerrainHit a, b;
    const float d1[3] = {0, -1, 0};
    CHECK(sys.raycast(world, o2, d1, 400.f, &a) && sys.raycast(world, o2, d3, 400.f, &b) && near(a.t, b.t, 1e-2f));

    // editing the grid reaches the collider on the next update
    TerrainData* edit = sys.data(te);
    for (float& h : edit->hf.heights) h += 3.f;
    sys.mark_modified(te);
    sys.update(world, assets, view, &pw);
    propagate_transforms(world);
    const float o3[3] = {200.f, 200.f, 20.f};
    RayHit rh;
    float y2;
    CHECK(sys.height_at(world, 200.f, 20.f, &y2) && pw.raycast(world, o3, d1, 400.f, &rh) && near(rh.point[1], y2, 2e-2f) && near(y2, a.point[1] + 6.f, 2e-2f));

    // collide = 0 removes the collider
    world.get<Terrain>(te)->collide = 0;
    sys.update(world, assets, view, &pw);
    CHECK(!world.has<Collider>(te));
    world.get<Terrain>(te)->collide = 1;
    sys.update(world, assets, view, &pw);
    CHECK(world.has<Collider>(te));

    // a hand-made Collider keeps its filtering
    Collider mine;
    mine.layer = 4; mine.mask = 0xFFFFFFF7u;
    world.add(te, mine);
    world.get<Terrain>(te)->rebuild = 1;
    sys.update(world, assets, view, &pw);
    const Collider* kept = world.get<Collider>(te);
    CHECK(kept->layer == 4 && kept->mask == 0xFFFFFFF7u && kept->shape == uint32_t(ColliderShape::Mesh));

    // a ball dropped on the terrain stays on it
    Transform bt;
    bt.position[0] = 150.f; bt.position[1] = 80.f; bt.position[2] = 0.f;
    Collider bc;
    bc.shape = uint32_t(ColliderShape::Sphere);
    bc.size[0] = 0.5f;
    const Entity ball = world.create(bt, bc, RigidBody{});
    for (int i = 0; i < 1500; ++i) pw.step(world, 1.f / 120.f);
    propagate_transforms(world);
    float ground_y;
    const float bx = world.get<Transform>(ball)->position[0], bz = world.get<Transform>(ball)->position[2];
    CHECK(sys.height_at(world, bx, bz, &ground_y));
    CHECK(world.get<Transform>(ball)->position[1] > ground_y - 0.1f && world.get<Transform>(ball)->position[1] < ground_y + 3.f);
  }

  std::printf("terrain physics: ok\n");
  return 0;
}
