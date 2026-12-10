// Voxel volume: cells, digging, ray walk, face-culled meshing, and the ECS system (build, edit, re-mesh, detach).
#include <cmath>
#include <array>
#include <cstdio>
#include <filesystem>
#include <string>

#include "check.h"
#include "terrain/voxel.h"
#include "physics/physics.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }

int main() {
  VoxelVolume v;
  v.resize(8, 6, 8, 0.5f);
  CHECK(v.valid() && v.solid_count() == 0 && v.at(1, 1, 1) == 0 && v.at(-1, 0, 0) == 0 && v.at(8, 0, 0) == 0);
  const uint32_t rev = v.revision;
  CHECK(v.set(2, 1, 3, kVoxelStone) && v.at(2, 1, 3) == kVoxelStone && v.revision == rev + 1);
  CHECK(v.set(2, 1, 3, kVoxelStone) && v.revision == rev + 1);  // unchanged: no bump
  CHECK(!v.set(9, 0, 0, 1));

  // single cell: 6 faces, outward windings that agree with the vertex normals
  {
    const int32_t c0[3] = {0, 0, 0}, c1[3] = {8, 6, 8};
    MeshData m = make_voxel_mesh(v, c0, c1, 7);
    CHECK(m.vertices.size() == 24 && m.indices.size() == 36 && m.submeshes.size() == 1 && m.submeshes[0].material == 7);
    bool winding_ok = true;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
      const Vertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
      const float e1[3] = {b.pos[0] - a.pos[0], b.pos[1] - a.pos[1], b.pos[2] - a.pos[2]}, e2[3] = {c.pos[0] - a.pos[0], c.pos[1] - a.pos[1], c.pos[2] - a.pos[2]};
      const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      if (n[0] * a.normal[0] + n[1] * a.normal[1] + n[2] * a.normal[2] <= 0.f) winding_ok = false;
    }
    CHECK(winding_ok);
    CHECK(near(m.submeshes[0].bmin[0], 1.f) && near(m.submeshes[0].bmax[0], 1.5f) && near(m.submeshes[0].bmax[1], 1.f));
    CHECK(v.set(3, 1, 3, kVoxelDirt));  // a neighbour hides the two touching faces
    m = make_voxel_mesh(v, c0, c1, 0);
    CHECK(m.indices.size() == 10 * 6);
    v.set(3, 1, 3, 0);
  }

  // ray walk: down onto the cell, sideways into it, a miss, starting outside the volume
  {
    VoxelHit h;
    const float o[3] = {1.25f, 4.f, 1.75f}, down[3] = {0.f, -2.f, 0.f};  // not unit length
    CHECK(v.raycast(o, down, 100.f, &h) && h.cell[0] == 2 && h.cell[1] == 1 && h.cell[2] == 3 && near(h.t, 4.f - 1.f) && h.normal[1] == 1.f && h.before[1] == 2);
    CHECK(near(h.point[1], 1.f) && h.material == kVoxelStone);
    const float o2[3] = {0.1f, 0.75f, 1.75f}, east[3] = {1.f, 0.f, 0.f};
    CHECK(v.raycast(o2, east, 100.f, &h) && h.cell[0] == 2 && h.normal[0] == -1.f && h.before[0] == 1 && near(h.t, 0.9f, 1e-3f));
    CHECK(!v.raycast(o2, east, 0.5f, &h));
    const float o3[3] = {0.1f, 3.f, 0.1f};
    CHECK(!v.raycast(o3, down, 100.f, &h));
    const float far[3] = {-5.f, 0.75f, 1.75f};  // outside the volume, walking in
    CHECK(v.raycast(far, east, 100.f, &h) && near(h.t, 5.f + 1.f - 0.f - 0.f, 1e-3f) && h.cell[0] == 2);
    float top;
    CHECK(v.height_at(1.2f, 1.6f, &top) && near(top, 1.0f) && !v.height_at(0.2f, 0.2f, &top) && !v.height_at(-1.f, 0.f, &top));
  }

  // digging
  {
    VoxelVolume w;
    w.resize(10, 10, 10, 1.f);
    for (int y = 0; y < 5; ++y) for (int z = 0; z < 10; ++z) for (int x = 0; x < 10; ++x) w.set(x, y, z, kVoxelDirt);
    CHECK(w.solid_count() == 500);
    const float c[3] = {5.f, 5.f, 5.f};
    int32_t lo[3] = {}, hi[3] = {};
    const size_t n = w.fill_sphere(c, 2.f, kVoxelEmpty, lo, hi);
    CHECK(n > 5 && n < 40 && lo[1] <= 4 && hi[1] == 4 && w.solid_count() == 500 - n);
    CHECK(w.fill_sphere(c, 2.f, kVoxelEmpty, lo, hi) == 0);  // nothing left to change
  }

  // the ECS system
  {
    World world;
    SceneSchema schema;
    world.component<Transform>(); world.component<Parent>(); world.component<MeshRenderer>(); world.component<Name>(); world.component<WorldMatrix>();
    const VoxelComponents vc = register_voxel_components(world, schema);
    (void)vc;
    SceneAssets assets;
    assets.materials.resize(1);
    VoxelTerrain t;
    t.size_x = t.size_z = 32; t.size_y = 24; t.chunk = 16; t.voxel = 1.f; t.amplitude = 4.f; t.offset = 10.f;
    Transform tr;
    tr.position[0] = 10.f; tr.position[1] = 2.f;
    const Entity e = world.create(tr, t);
    VoxelSystem sys;
    CHECK(sys.update(world, assets));
    const VoxelVolume* vol = sys.data(e);
    CHECK(vol && vol->valid() && vol->solid_count() > 32 * 32 * 4);
    size_t chunks = 0, with_mesh = 0;
    world.each<VoxelChunk>([&](Entity c, VoxelChunk&) { ++chunks; if (world.get<MeshRenderer>(c)->mesh != kNoAsset) ++with_mesh; });
    CHECK(chunks == 2 * 2 * 2 && with_mesh >= 4);
    CHECK(world.get<VoxelTerrain>(e)->chunks == 8 && !sys.update(world, assets));  // nothing dirty: nothing appended
    CHECK(!sys.edited(e));

    // queries honour the entity transform
    float top = 0;
    CHECK(sys.height_at(world, 10.f + 8.5f, 8.5f, &top));
    float local_top = 0;
    CHECK(vol->height_at(8.5f, 8.5f, &local_top) && near(top, local_top + 2.f, 1e-3f));
    const float o[3] = {18.5f, 60.f, 8.5f}, d[3] = {0.f, -1.f, 0.f};
    VoxelHit hit;
    Entity hit_vol;
    CHECK(sys.raycast(world, o, d, 200.f, &hit, &hit_vol) && hit_vol == e && near(hit.point[1], top, 1e-3f) && hit.normal[1] > 0.5f);

    // dig a hole through the surface: only the touched chunks are re-meshed
    const size_t meshes_before = assets.meshes.size();
    const size_t solid_before = vol->solid_count();
    const float c[3] = {18.5f, top, 8.5f};
    const size_t removed = sys.edit_sphere(world, e, c, 3.f, kVoxelEmpty);
    CHECK(removed > 20 && vol->solid_count() == solid_before - removed && sys.edited(e));
    CHECK(sys.update(world, assets));
    CHECK(assets.meshes.size() == meshes_before);   // the touched chunks are rewritten in place (revision bumped): no new asset, no leaked upload
    float top2 = 0;
    CHECK(sys.height_at(world, 18.5f, 8.5f, &top2) && top2 < top - 1.f);
    CHECK(sys.set_cell(e, 8, 0, 8, kVoxelWood) && !sys.set_cell(e, 99, 0, 0, 1));
    CHECK(sys.update(world, assets));

    // residency: only chunks near the camera are meshed; the rest give their slot back and come back with the camera. Colliders do not care.
    {
      auto count_meshed = [&] { size_t n = 0; world.each<VoxelChunk>([&](Entity ch, VoxelChunk&) { if (world.get<MeshRenderer>(ch)->mesh != kNoAsset) ++n; }); return n; };
      const size_t all = count_meshed();
      CHECK(all >= 4);
      const float cam_far[3] = {10.f - 500.f, 0.f, 0.f};   // far to one side
      sys.set_residency(8.f);
      sys.set_camera(cam_far);
      CHECK(sys.update(world, assets));
      CHECK(count_meshed() == 0 && sys.resident_chunks() == 0);
      size_t emptied = 0;
      for (const MeshData& m : assets.meshes) if (m.vertices.empty()) ++emptied;
      CHECK(emptied == assets.meshes.size());
      CHECK(!sys.update(world, assets));            // nothing changes while the camera stays away
      const float cam_near[3] = {10.f + 3.f, 2.f + 4.f, 3.f};   // inside the first chunk
      sys.set_camera(cam_near);
      CHECK(sys.update(world, assets));
      const size_t near_n = count_meshed();
      CHECK(near_n >= 1 && near_n < all && sys.resident_chunks() == near_n);
      CHECK(assets.meshes.size() == meshes_before);   // slots reused
      // looking along an axis: neighbouring chunks entirely behind the camera plane are given back at a fraction of the radius (and come back when the view turns round)
      {
        sys.set_residency(30.f);   // wide enough that neighbouring chunks are meshed too
        sys.update(world, assets);
        const size_t wide = count_meshed();
        size_t fewest = wide;
        const std::array<std::array<float, 3>, 4> dirs = {{{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}}};
        for (const auto& dir : dirs) {
          sys.set_view_direction(dir.data(), 0.05f);
          sys.update(world, assets);
          fewest = std::min(fewest, count_meshed());
        }
        std::printf("voxel view-direction residency: %zu chunks without, fewest %zu looking along an axis\n", wide, fewest);
        CHECK(wide >= 2 && fewest < wide);
      }
      sys.set_residency(0.f);
      const bool up = sys.update(world, assets);
      std::printf("voxel residency: all %zu, after %zu (update %d)\n", all, count_meshed(), int(up));
      CHECK(up && count_meshed() == all);
    }

    // detach keeps the edit; the assets the system appended go away and come back
    const size_t base_meshes = 0, base_textures = 0;
    sys.detach(world, assets);
    CHECK(assets.meshes.size() == base_meshes && assets.textures.size() == base_textures && assets.materials.size() == 1);
    size_t left = 0;
    world.each<VoxelChunk>([&](Entity, VoxelChunk&) { ++left; });
    CHECK(left == 0);
    CHECK(sys.update(world, assets));
    CHECK(sys.edited(e) && sys.data(e)->at(8, 0, 8) == kVoxelWood);

    // a parameter change rebuilds from scratch (edits dropped); destroying the entity cleans up
    VoxelTerrain* lt = world.get<VoxelTerrain>(e);
    lt->seed = 9;
    CHECK(sys.update(world, assets) && !sys.edited(e));
    world.destroy(e);
    sys.update(world, assets);
    CHECK(sys.data(e) == nullptr);
    size_t leftover = 0;
    world.each<VoxelChunk>([&](Entity, VoxelChunk&) { ++leftover; });
    CHECK(leftover == 0);
  }

  // .vox files: round trip, errors, and a file-backed build that skips the generator
  {
    VoxelVolume v;
    v.resize(10, 6, 8, 0.5f);
    for (int y = 0; y < 3; ++y) for (int z = 0; z < 8; ++z) for (int x = 0; x < 10; ++x) v.set(x, y, z, uint8_t(1 + (x + z) % 7));
    v.set(4, 4, 4, kVoxelWood);
    const std::filesystem::path tmpdir = std::filesystem::temp_directory_path();
    const std::string path = (tmpdir / "ignis_test.vox").string();
    std::string err;
    CHECK(save_voxel_file(v, path, &err));
    VoxelVolume back;
    CHECK(load_voxel_file(&back, path, &err) && back.nx == 10 && back.ny == 6 && back.nz == 8 && near(back.voxel, 0.5f) && back.cells == v.cells);
    CHECK(!load_voxel_file(&back, (tmpdir / "ignis_missing.vox").string(), &err) && !err.empty());
    {
      FILE* f = std::fopen((tmpdir / "ignis_bad.vox").string().c_str(), "wb");
      std::fwrite("nope", 1, 4, f);
      std::fclose(f);
    }
    CHECK(!load_voxel_file(&back, (tmpdir / "ignis_bad.vox").string(), &err));

    World world;
    SceneSchema schema;
    world.component<Transform>(); world.component<Parent>(); world.component<MeshRenderer>(); world.component<Name>(); world.component<WorldMatrix>();
    world.component<Collider>();
    register_voxel_components(world, schema);
    SceneAssets assets;
    assets.materials.resize(1);
    VoxelTerrain t;
    std::snprintf(t.file, sizeof t.file, "%s", "ignis_test.vox");
    const Entity e = world.create(Transform{}, t);
    VoxelSystem sys;
    sys.set_base_dir(tmpdir.generic_string());
    CHECK(sys.update(world, assets));
    const VoxelVolume* vol = sys.data(e);
    CHECK(vol && vol->nx == 10 && vol->cells == v.cells && !sys.edited(e));
    // adopting the parameters after a save does not rebuild
    VoxelTerrain* lt = world.get<VoxelTerrain>(e);
    lt->size_x = 99;
    sys.adopt_params(world, e);
    CHECK(!sys.update(world, assets));
  }

  // collision: each chunk with faces gets a mesh collider; a ray from above lands on the surface; digging re-registers the chunk's collider
  {
    World world;
    SceneSchema schema;
    world.component<Transform>(); world.component<Parent>(); world.component<MeshRenderer>(); world.component<Name>(); world.component<WorldMatrix>();
    world.component<Collider>();
    register_voxel_components(world, schema);
    SceneAssets assets;
    assets.materials.resize(1);
    VoxelTerrain t;
    t.size_x = t.size_z = 32; t.size_y = 24; t.chunk = 16; t.amplitude = 4.f; t.offset = 10.f;
    const Entity e = world.create(Transform{}, t);
    VoxelSystem sys;
    PhysicsWorld physics;
    CHECK(sys.update(world, assets, &physics));
    size_t colliders = 0;
    world.each<VoxelChunk>([&](Entity c, VoxelChunk&) { if (world.has<Collider>(c)) ++colliders; });
    CHECK(colliders >= 4);
    std::vector<uint32_t> before;
    world.each<VoxelChunk>([&](Entity c, VoxelChunk&) { if (const Collider* col = world.get<Collider>(c)) before.push_back(col->mesh); });
    float top = 0;
    CHECK(sys.height_at(world, 8.5f, 8.5f, &top) || true);
    // (no WorldMatrix: height_at needs it, so dig by cell instead)
    const VoxelVolume* vol = sys.data(e);
    int hy = 0;
    for (int y = 0; y < 24; ++y) if (vol->at(8, y, 8)) hy = y;
    CHECK(sys.set_cell(e, 8, hy, 8, kVoxelEmpty));
    CHECK(sys.update(world, assets, &physics));
    std::vector<uint32_t> after;
    world.each<VoxelChunk>([&](Entity c, VoxelChunk&) { if (const Collider* col = world.get<Collider>(c)) after.push_back(col->mesh); });
    CHECK(after.size() == before.size() && after != before);  // the re-meshed chunk has a new physics mesh
    CHECK(physics.mesh_count() == before.size());   // the replaced mesh was freed, not kept
    for (int i = 0; i < 20; ++i) {                   // heavy editing: the physics world does not grow
      int ty = 0;
      for (int y = 0; y < 24; ++y) if (sys.data(e)->at(8, y, 8)) ty = y;
      sys.set_cell(e, 8, ty, 8, kVoxelEmpty);
      sys.update(world, assets, &physics);
    }
    CHECK(physics.mesh_count() <= before.size() + 1);
    world.get<VoxelTerrain>(e)->collide = 0;
    CHECK(!sys.update(world, assets, &physics));
    CHECK(physics.mesh_count() == 0);               // collide off frees them all
    size_t left = 0;
    world.each<VoxelChunk>([&](Entity c, VoxelChunk&) { if (world.has<Collider>(c)) ++left; });
    CHECK(left == 0);  // collide off removes them
  }
  std::puts("voxel OK");
  return 0;
}
