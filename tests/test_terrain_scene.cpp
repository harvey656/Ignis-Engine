// Terrain content: chunk grids, per-level error, chunk meshes (winding, skirts, LOD fidelity), LOD selection, splat rules, the baked albedo, and the
// ECS system (build, LOD switching, rebuild on edits, removal, scene round trip, the real draw list).
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "render/scene_view.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

static Heightfield bumpy(uint32_t n, float cell) {
  NoiseParams p;
  p.seed = 5; p.frequency = 0.05f; p.amplitude = 8.f; p.octaves = 4;
  return make_noise_heightfield(n, n, cell, p);
}

int main() {
  // ---- chunk grid ----
  {
    Heightfield hf = bumpy(65, 1.f);
    ChunkGrid g = make_chunk_grid(hf, 16);
    CHECK(g.chunks_x == 4 && g.chunks_z == 4 && g.count() == 16);
    Heightfield odd(50, 40, 1.f);  // 49 x 39 cells
    ChunkGrid go = make_chunk_grid(odd, 16);
    CHECK(go.chunks_x == 4 && go.chunks_z == 3);
    uint32_t nx, nz;
    chunk_cells_of(odd, go, 3, 2, &nx, &nz);
    CHECK(nx == 1 && nz == 7);
    chunk_cells_of(odd, go, 0, 0, &nx, &nz);
    CHECK(nx == 16 && nz == 16);
    CHECK(chunk_max_lod(16, 16, 4) == 4 && chunk_max_lod(16, 16, 2) == 2 && chunk_max_lod(16, 8, 4) == 3 && chunk_max_lod(7, 16, 4) == 0 && chunk_max_lod(1, 1, 4) == 0);
    CHECK(make_chunk_grid(Heightfield(), 16).count() == 0);
  }

  // ---- per-level error ----
  {
    Heightfield flat(33, 33, 1.f, 4.f);
    ChunkGrid g = make_chunk_grid(flat, 16);
    ChunkInfo fi = analyze_chunk(flat, g, 1, 0, 4);
    CHECK(fi.lods == 5 && fi.error[1] == 0 && fi.error[4] == 0 && near(fi.bmin[0], 16) && near(fi.bmax[0], 32) && near(fi.bmin[1], 4));
    Heightfield ramp(33, 33, 1.f);
    for (uint32_t j = 0; j < 33; ++j) for (uint32_t i = 0; i < 33; ++i) ramp.set(i, j, 0.3f * i - 0.1f * j);
    ChunkInfo ri = analyze_chunk(ramp, g, 0, 1, 4);
    CHECK(ri.error[4] < 1e-3f);  // planes are represented exactly at every level
    Heightfield b = bumpy(65, 1.f);
    ChunkGrid gb = make_chunk_grid(b, 16);
    ChunkInfo bi = analyze_chunk(b, gb, 2, 1, 4);
    CHECK(bi.lods == 5 && bi.error[1] > 0 && bi.error[2] >= bi.error[1] && bi.error[3] >= bi.error[2] && bi.error[4] >= bi.error[3]);
    ChunkInfo capped = analyze_chunk(b, gb, 2, 1, 2);
    CHECK(capped.lods == 3 && near(capped.error[2], bi.error[2], 1e-5f));
  }

  // ---- meshes ----
  {
    Heightfield hf = bumpy(65, 2.f);
    ChunkGrid g = make_chunk_grid(hf, 16);
    for (uint32_t lod = 0; lod <= 4; ++lod) {
      const ChunkInfo info = analyze_chunk(hf, g, 1, 2, 4);
      const float skirt = 3.f;
      MeshData m = make_chunk_mesh(hf, g, 1, 2, lod, skirt, 7);
      const uint32_t cols = (16u >> lod) + 1;
      const uint32_t grid_verts = cols * cols;
      CHECK(m.submeshes.size() == 1 && m.submeshes[0].material == 7 && m.submeshes[0].index_count == m.indices.size());
      CHECK(m.vertices.size() == grid_verts + 4 * cols);          // grid + a skirt strip per edge
      CHECK(m.indices.size() == (cols - 1) * (cols - 1) * 6 + 4 * (cols - 1) * 6);
      for (uint32_t idx : m.indices) CHECK(idx < m.vertices.size());
      // grid vertices sit on the surface (vertex positions are chunk-relative); UVs span the terrain
      const float ox = 16 * 2.f * 1, oz = 16 * 2.f * 2;
      for (uint32_t b = 0; b < cols; ++b)
        for (uint32_t a = 0; a < cols; ++a) {
          const Vertex& v = m.vertices[b * cols + a];
          const uint32_t si = 16 + a * (1u << lod), sj = 32 + b * (1u << lod);
          CHECK(near(v.pos[0], a * (1u << lod) * 2.f) && near(v.pos[2], b * (1u << lod) * 2.f) && near(v.pos[1], hf.at(si, sj)));
          CHECK(near(v.uv[0], (ox + v.pos[0]) / hf.extent_x()) && near(v.uv[1], (oz + v.pos[2]) / hf.extent_z()));
          CHECK(v.normal[1] > 0.f && near(std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]), 1.f));
        }
      // winding: grid triangles face up, skirt triangles face outward and are vertical
      const float cx = 16.f, cz = 16.f;  // chunk centre, chunk-relative (32 x 32 m)
      const uint32_t grid_tris = (cols - 1) * (cols - 1) * 2;
      for (size_t t = 0; t < m.indices.size() / 3; ++t) {
        const Vertex &a = m.vertices[m.indices[t * 3]], &b = m.vertices[m.indices[t * 3 + 1]], &c = m.vertices[m.indices[t * 3 + 2]];
        const float e1[3] = {b.pos[0] - a.pos[0], b.pos[1] - a.pos[1], b.pos[2] - a.pos[2]}, e2[3] = {c.pos[0] - a.pos[0], c.pos[1] - a.pos[1], c.pos[2] - a.pos[2]};
        const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        if (t < grid_tris) CHECK(n[1] > 0.f);
        else {
          CHECK(std::fabs(n[1]) < 1e-3f * (std::fabs(n[0]) + std::fabs(n[2]) + 1.f));
          const float mx = (a.pos[0] + b.pos[0] + c.pos[0]) / 3.f - cx, mz = (a.pos[2] + b.pos[2] + c.pos[2]) / 3.f - cz;
          CHECK(n[0] * mx + n[2] * mz > 0.f);
        }
      }
      // bounds contain everything, including the skirts
      const SubMesh& sm = m.submeshes[0];
      for (const Vertex& v : m.vertices) for (int k = 0; k < 3; ++k) CHECK(v.pos[k] >= sm.bmin[k] - 1e-4f && v.pos[k] <= sm.bmax[k] + 1e-4f);
      for (uint32_t b = 0; b < cols; ++b) CHECK(near(m.vertices[grid_verts + b].pos[1], m.vertices[b * cols].pos[1] - skirt) && near(m.vertices[grid_verts + b].pos[0], 0.f));  // the x = 0 skirt hangs `skirt` below the edge
      (void)info;
      // fidelity: the level's surface differs from LOD 0 by exactly the analysed error
      Heightfield coarse(cols, cols, 2.f * float(1u << lod));
      for (uint32_t b = 0; b < cols; ++b) for (uint32_t a = 0; a < cols; ++a) coarse.set(a, b, m.vertices[b * cols + a].pos[1]);
      float worst = 0.f;
      for (uint32_t j = 0; j <= 16; ++j)
        for (uint32_t i = 0; i <= 16; ++i) worst = std::fmax(worst, std::fabs(hf.at(16 + i, 32 + j) - coarse.height_at(i * 2.f, j * 2.f)));
      CHECK(near(worst, info.error[lod], 1e-3f));
    }
    // neighbouring chunks at the same level share their border exactly
    MeshData left = make_chunk_mesh(hf, g, 0, 1, 2, 1.f, 0), right = make_chunk_mesh(hf, g, 1, 1, 2, 1.f, 0);
    const uint32_t cols = 5;
    for (uint32_t b = 0; b < cols; ++b) CHECK(near(left.vertices[b * cols + (cols - 1)].pos[1], right.vertices[b * cols].pos[1]));
    // a partial chunk at the edge of an odd-sized grid
    Heightfield odd = bumpy(35, 1.f);  // 34 cells = 2 x 16 + 2
    ChunkGrid go = make_chunk_grid(odd, 16);
    MeshData tail = make_chunk_mesh(odd, go, 2, 2, 3, 1.f, 0);  // 2 x 2 cells: capped at level 1
    CHECK(tail.vertices.size() == 2 * 2 + 4 * 2 && tail.indices.size() == 6 + 4 * 6);
  }

  // ---- LOD selection ----
  {
    Heightfield hf = bumpy(65, 2.f);
    ChunkGrid g = make_chunk_grid(hf, 16);
    ChunkInfo info = analyze_chunk(hf, g, 1, 1, 4);
    const float k = 1080.f / (2.f * std::tan(0.5f * 1.0471976f));
    CHECK(select_lod(info, 0.5f, k, 2.5f, ~0u) == 0);                       // on top of it: full resolution
    CHECK(select_lod(info, 1e6f, k, 2.5f, ~0u) == info.lods - 1);           // far away: coarsest
    uint32_t prev = 0;
    for (float d = 2.f; d < 5000.f; d *= 1.5f) {
      const uint32_t l = select_lod(info, d, k, 2.5f, ~0u);
      CHECK(l >= prev);  // never finer with distance
      prev = l;
      CHECK(info.error[l] * k / d <= 2.5f || l == 0);
    }
    // hysteresis: sitting right at a switch distance does not flip every frame
    uint32_t cur = 0;
    float flips_d = 0;
    for (float d = 5.f; d < 3000.f; d *= 1.01f) { const uint32_t l = select_lod(info, d, k, 2.5f, cur); if (l != cur) { cur = l; flips_d = d; } }
    CHECK(cur == info.lods - 1 && flips_d > 0);
    const uint32_t l = select_lod(info, flips_d, k, 2.5f, cur);
    CHECK(l == cur);
    ChunkInfo flat;
    flat.lods = 5;
    CHECK(select_lod(flat, 0.5f, k, 2.5f, ~0u) == 4);  // zero error everywhere: always coarsest
  }

  // ---- splat rules ----
  {
    Terrain t;
    t.samples_x = t.samples_z = 65;
    t.cell = 1.f;
    TerrainData d;
    d.hf = Heightfield(65, 65, 1.f, 30.f);  // flat, mid height: ground
    generate_splat(t, &d);
    CHECK(d.splat.size() == 65 * 65 * 4);
    for (size_t p = 0; p < d.splat.size(); p += 4) CHECK(int(d.splat[p]) + d.splat[p + 1] + d.splat[p + 2] + d.splat[p + 3] == 255);
    float w[4];
    d.splat_at(30.f, 30.f, w);
    CHECK(near(w[0], 1.f) && near(w[1], 0.f));
    d.hf.set(10, 10, 5.f);  // below sand height, flat neighbours around: sand-dominated at the spike? use a whole low plateau instead
    Heightfield low(65, 65, 1.f, 1.f);
    d.hf = low;
    generate_splat(t, &d);
    d.splat_at(30.f, 30.f, w);
    CHECK(w[2] > 0.9f);
    d.hf = Heightfield(65, 65, 1.f, 120.f);
    generate_splat(t, &d);
    d.splat_at(30.f, 30.f, w);
    CHECK(w[3] > 0.9f);
    for (uint32_t j = 0; j < 65; ++j) for (uint32_t i = 0; i < 65; ++i) d.hf.set(i, j, 30.f + 2.f * i);  // ~63 degrees
    generate_splat(t, &d);
    d.splat_at(30.f, 30.f, w);
    CHECK(w[1] > 0.9f);
    d.splat_at(-100.f, 1000.f, w);  // clamped outside
    CHECK(near(w[0] + w[1] + w[2] + w[3], 1.f));
    d.splat.clear();
    d.splat_at(1, 1, w);
    CHECK(w[0] == 1.f);  // no splat map: all ground
  }

  // ---- baked albedo ----
  {
    Terrain t;
    t.samples_x = t.samples_z = 33;
    t.cell = 2.f;
    t.layer_detail[0] = 0.f;
    t.offset = 30.f; t.amplitude = 0.f;  // dead flat at 30 m: layer 0
    TerrainData d;
    std::string err;
    CHECK(build_terrain_data(t, &d, &err) && d.hf.valid());
    TextureData tex = bake_albedo(t, d, 64);
    CHECK(tex.width == 64 && tex.height == 64 && tex.srgb && tex.mips.size() == 7 && tex.mips[0].size() == 64 * 64 * 4);
    CHECK(tex.mips[0][3] == 255 && std::abs(int(tex.mips[0][0]) - int(std::lround(0.27f * 255.f))) <= 1 && std::abs(int(tex.mips[0][1]) - int(std::lround(0.40f * 255.f))) <= 1);
    t.layer_detail[0] = 0.5f;  // variation: not all texels equal
    TextureData v = bake_albedo(t, d, 64);
    bool varied = false;
    for (size_t p = 4; p < v.mips[0].size(); p += 4) if (v.mips[0][p] != v.mips[0][0]) varied = true;
    CHECK(varied);
    CHECK(bake_albedo(t, d, 64).mips[0] == v.mips[0]);  // deterministic
  }

  // ---- build errors ----
  {
    Terrain t;
    TerrainData d;
    std::string err;
    t.samples_x = 1;
    CHECK(!build_terrain_data(t, &d, &err) && !err.empty());
    t = Terrain{};
    t.cell = 0.f;
    CHECK(!build_terrain_data(t, &d, &err));
    t = Terrain{};
    std::strcpy(t.heightmap, "/nonexistent/heights.r16");
    CHECK(!build_terrain_data(t, &d, &err) && err.find("cannot open") != std::string::npos);
  }

  // ---- the ECS system ----
  {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    const TerrainComponents tc = register_terrain_components(world, schema);
    CHECK(schema.find("Terrain") == tc.terrain);

    // scene round trip: omitted fields take the C++ defaults
    const std::string text = R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Transform":{"position":[0,0,0]},
      "Terrain":{"samples_x":65,"samples_z":65,"cell":2,"chunk_cells":16,"max_lod":3,"amplitude":12,"texture_size":128,"layer_color":[1,0,0, 0,1,0, 0,0,1, 1,1,1]}}}]})";
    std::vector<Entity> es = scene_from_string(world, schema, text);
    CHECK(es.size() == 1);
    const Terrain* loaded = world.get<Terrain>(es[0]);
    CHECK(loaded && loaded->samples_x == 65 && loaded->chunk_cells == 16 && near(loaded->amplitude, 12.f) && near(loaded->roughness, 0.92f) && near(loaded->layer_color[4], 1.f));
    const std::string saved = scene_to_string(world, schema, 2, SaveOptions{false, {tc.chunk}});
    CHECK(saved.find("\"Terrain\"") != std::string::npos && saved.find("layer_color") != std::string::npos);

    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    const Entity terrain = es[0];
    Transform ct; ct.position[0] = 64.f; ct.position[1] = 30.f; ct.position[2] = 64.f;  // above the middle (128 m terrain)
    Camera cam; cam.far_plane = 2000.f;
    const Entity camera = world.create(ct, cam);
    TerrainSystem sys;
    TerrainView view;
    view.position[0] = 64.f; view.position[1] = 30.f; view.position[2] = 64.f;
    CHECK(sys.update(world, assets, view));
    CHECK(sys.stats().terrains == 1 && sys.stats().chunks == 16 && world.get<Terrain>(terrain)->chunks == 16 && world.get<Terrain>(terrain)->ready == 1);
    CHECK(assets.textures.size() == 3 && assets.materials.size() == 2 && assets.materials[1].texture == 0);  // albedo, detail pattern, splat weights
    CHECK(assets.materials[1].detail_texture == 1 && assets.materials[1].splat_texture == 2 && assets.materials[1].detail_strength > 0.f && assets.textures[1].width == 256);
    CHECK(sys.data(terrain) && sys.data(terrain)->hf.width() == 65);
    size_t chunk_entities = 0;
    world.each<TerrainChunk>([&](Entity, TerrainChunk& c) { ++chunk_entities; CHECK(c.terrain == terrain && c.lod != ~0u); });
    CHECK(chunk_entities == 16);
    const uint32_t built_near = sys.stats().meshes_built;
    CHECK(built_near >= 16 && assets.meshes.size() == built_near);
    // nothing changed: nothing appended
    CHECK(!sys.update(world, assets, view) && sys.stats().meshes_built == built_near);

    // the real draw list draws them; frustum culling removes the chunks behind the camera
    propagate_transforms(world);
    DrawList dl = build_draw_list(world, assets, camera, 16.f / 9.f);
    CHECK(dl.has_camera && !dl.opaque.empty() && dl.opaque.size() + dl.culled == 16);
    for (const DrawItem& it : dl.opaque) CHECK(it.material == 1 && it.mesh < assets.meshes.size());

    // far away: coarser levels, and flying there builds new meshes
    TerrainView far_view = view;
    far_view.position[1] = 5000.f;
    CHECK(sys.update(world, assets, far_view));
    uint32_t coarse = 0;
    for (uint32_t l = 1; l < 16; ++l) coarse += sys.stats().lod_counts[l];
    CHECK(coarse == 16 && sys.stats().lod_counts[0] == 0);
    // coming back reuses the meshes it already has
    const uint32_t built_far = sys.stats().meshes_built;
    CHECK(sys.update(world, assets, view) == (sys.stats().meshes_built != built_far) && sys.stats().meshes_built <= built_far + 16);
    CHECK(sys.stats().lod_counts[0] > 0);

    // residency limits: the meshes nobody shows go back (slots emptied, revision bumped so renderers free their buffers); coming back rebuilds them into the same slots
    {
      const size_t slots = assets.meshes.size();
      const uint32_t evicted0 = sys.stats().meshes_evicted;
      sys.update(world, assets, view);                       // near again (every chunk shows its near level)
      uint64_t shown_bytes = sys.stats().mesh_bytes;
      CHECK(shown_bytes > 0 && sys.stats().meshes_evicted == evicted0);   // limits are off by default
      std::vector<uint32_t> revs_before;
      for (const MeshData& m : assets.meshes) revs_before.push_back(m.revision);
      sys.set_mesh_residency(1, 0);                          // a budget nothing can meet: everything unshown goes
      CHECK(sys.update(world, assets, view));
      CHECK(sys.stats().meshes_evicted > evicted0);
      size_t emptied = 0;
      for (size_t i = 0; i < assets.meshes.size(); ++i)
        if (assets.meshes[i].vertices.empty()) { ++emptied; CHECK(assets.meshes[i].revision > revs_before[i]); }
      CHECK(emptied == sys.stats().meshes_evicted - evicted0);
      CHECK(sys.stats().chunks == 16 && sys.stats().mesh_bytes > 0 && sys.stats().mesh_bytes <= shown_bytes);
      for (const MeshData& m : assets.meshes) (void)m;
      world.each<MeshRenderer>([&](Entity, MeshRenderer& mr) { if (mr.mesh != kNoAsset) CHECK(!assets.meshes[mr.mesh].vertices.empty()); });  // what is shown is never taken
      // fly away and back: the far levels get built into the freed slots, the near ones again afterwards
      TerrainView far2 = view;
      far2.position[1] = 5000.f;
      CHECK(sys.update(world, assets, far2));
      CHECK(assets.meshes.size() <= slots + 16);
      CHECK(sys.update(world, assets, view));
      world.each<MeshRenderer>([&](Entity, MeshRenderer& mr) { if (mr.mesh != kNoAsset) CHECK(!assets.meshes[mr.mesh].vertices.empty()); });
      CHECK(sys.stats().lod_counts[0] > 0);
      // the idle rule alone
      sys.set_mesh_residency(0, 3);
      for (int i = 0; i < 6; ++i) sys.update(world, assets, view);
      size_t resident = 0;
      for (const MeshData& m : assets.meshes) if (!m.vertices.empty()) ++resident;
      CHECK(resident == 16);   // only what the chunks show now
      sys.set_mesh_residency(0, 0);
    }

    // editing the component rebuilds from scratch (chunks replaced, no stale entities)
    world.get<Terrain>(terrain)->amplitude = 3.f;
    CHECK(sys.update(world, assets, view));
    chunk_entities = 0;
    world.each<TerrainChunk>([&](Entity, TerrainChunk&) { ++chunk_entities; });
    CHECK(chunk_entities == 16 && sys.stats().chunks == 16);
    CHECK(near(sys.data(terrain)->hf.height_at(10, 10), 20.f, 4.f));  // offset 20, amplitude 3
    world.get<Terrain>(terrain)->rebuild = 1;
    CHECK(sys.update(world, assets, view) && world.get<Terrain>(terrain)->rebuild == 0);

    // sculpting in place: meshes keep their vertex counts but follow the new heights (the renderer re-uploads them by revision)
    TerrainData* td = sys.data(terrain);
    const size_t meshes_before = assets.meshes.size();
    std::vector<size_t> counts;
    std::vector<float> first_y;
    std::vector<uint32_t> revs;
    for (const MeshData& m : assets.meshes) { counts.push_back(m.vertices.size()); first_y.push_back(m.vertices.empty() ? 0.f : m.vertices[0].pos[1]); revs.push_back(m.revision); }
    const size_t textures_before = assets.textures.size();
    const uint32_t tex_rev = assets.textures[size_t(assets.materials[1].texture)].revision;
    for (float& h : td->hf.heights) h += 10.f;
    sys.mark_modified(terrain);
    sys.update(world, assets, view);
    CHECK(assets.meshes.size() >= meshes_before && assets.textures.size() == textures_before);  // the albedo was re-baked in place
    size_t updated = 0, freed = 0;  // (meshes of the earlier builds were emptied: GPU uploads are append-only, so slots are never reused)
    for (size_t i = 0; i < meshes_before; ++i) {
      CHECK(assets.meshes[i].vertices.size() == counts[i]);
      if (counts[i] == 0) { ++freed; continue; }
      if (assets.meshes[i].revision == revs[i]) { CHECK(near(assets.meshes[i].vertices[0].pos[1], first_y[i], 1e-5f)); continue; }
      CHECK(assets.meshes[i].revision == revs[i] + 1 && near(assets.meshes[i].vertices[0].pos[1], first_y[i] + 10.f, 1e-3f));
      ++updated;
    }
    CHECK(updated >= 16 && freed >= 32);
    CHECK(assets.textures[size_t(assets.materials[1].texture)].revision == tex_rev + 1);  // and flagged for re-upload

    // removing the Terrain component removes its chunks
    world.remove<Terrain>(terrain);
    sys.update(world, assets, view);
    chunk_entities = 0;
    world.each<TerrainChunk>([&](Entity, TerrainChunk&) { ++chunk_entities; });
    CHECK(chunk_entities == 0 && sys.data(terrain) == nullptr && sys.stats().terrains == 0);
  }

  // ---- a broken terrain does not take the system down ----
  {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    Terrain t;
    std::strcpy(t.heightmap, "/nonexistent/heights.r16");
    Entity e = world.create(Transform{}, t);
    TerrainSystem sys;
    sys.update(world, assets, TerrainView{});
    CHECK(sys.data(e) == nullptr && sys.stats().terrains == 0 && assets.meshes.empty());
    sys.update(world, assets, TerrainView{});  // not retried every frame
    std::strcpy(world.get<Terrain>(e)->heightmap, "");
    world.get<Terrain>(e)->samples_x = world.get<Terrain>(e)->samples_z = 33;
    world.get<Terrain>(e)->texture_size = 64;
    CHECK(sys.update(world, assets, TerrainView{}) && sys.data(e) != nullptr);  // fixing the parameters recovers
  }

  std::printf("terrain scene: ok\n");
  return 0;
}
