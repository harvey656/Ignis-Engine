// Brushes (raise / lower / smooth / flatten / paint), stroke undo / redo, saving and loading the edited maps, and the system's partial refresh after edits.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

static TerrainData make_data(uint32_t n, float cell, float height) {
  TerrainData d;
  d.hf = Heightfield(n, n, cell, height);
  Terrain t;
  generate_splat(t, &d);  // flat mid-height: all ground
  return d;
}

int main() {
  // ---- falloff ----
  {
    Brush b;
    b.radius = 10.f; b.hardness = 0.5f;
    CHECK(brush_weight(b, 0.f) == 1.f && brush_weight(b, 5.f) == 1.f && brush_weight(b, 10.f) == 0.f && brush_weight(b, 20.f) == 0.f);
    float prev = 1.f;
    for (float d = 5.f; d <= 10.f; d += 0.5f) { const float w = brush_weight(b, d); CHECK(w <= prev + 1e-6f); prev = w; }
    CHECK(near(brush_weight(b, 7.5f), 0.5f, 1e-3f));  // smoothstep midpoint
    b.hardness = 0.f;
    CHECK(brush_weight(b, 0.f) == 1.f && brush_weight(b, 2.f) < 1.f);
    b.radius = 0.f;
    CHECK(brush_weight(b, 0.f) == 0.f);
  }

  // ---- raise / lower ----
  {
    TerrainData d = make_data(65, 1.f, 10.f);
    Brush b;
    b.mode = BrushMode::Raise; b.radius = 6.f; b.strength = 2.f; b.hardness = 0.f;
    const uint32_t rev = d.hf.revision;
    BrushResult r = apply_brush(&d, b, 32.f, 32.f, 0.5f);
    CHECK(d.hf.revision == rev + 1 && !r.heights.empty() && r.splat.empty());
    CHECK(near(d.hf.at(32, 32), 11.f));                  // 2 m/s * 0.5 s at full weight
    CHECK(d.hf.at(32, 40) == 10.f && d.hf.at(10, 10) == 10.f);   // beyond the radius
    CHECK(r.heights.i0 >= 26 && r.heights.i1 <= 38 && r.heights.j0 >= 26 && r.heights.j1 <= 38);
    CHECK(d.hf.at(32, 35) > 10.f && d.hf.at(32, 35) < 11.f);
    b.mode = BrushMode::Lower;
    apply_brush(&d, b, 32.f, 32.f, 0.5f);
    CHECK(near(d.hf.at(32, 32), 10.f) && near(d.hf.at(32, 35), 10.f));
    // outside the grid, zero dt: nothing happens, nothing bumps
    const uint32_t rev2 = d.hf.revision;
    CHECK(apply_brush(&d, b, 500.f, 500.f, 0.5f).heights.empty() && apply_brush(&d, b, 32.f, 32.f, 0.f).heights.empty() && d.hf.revision == rev2);
    // at the corner and the far edge the rectangle is clipped, not wrapped
    b.mode = BrushMode::Raise;
    BrushResult c0 = apply_brush(&d, b, 0.f, 0.f, 0.1f), c1 = apply_brush(&d, b, 64.f, 64.f, 0.1f);
    CHECK(c0.heights.i0 == 0 && c0.heights.j0 == 0 && c1.heights.i1 == 64 && c1.heights.j1 == 64);
    CHECK(d.hf.at(0, 0) > 10.f && d.hf.at(64, 64) > 10.f && d.hf.at(64, 0) == 10.f);
  }

  // ---- smooth / flatten ----
  {
    TerrainData d = make_data(65, 1.f, 10.f);
    d.hf.set(32, 32, 20.f);  // a spike
    Brush b;
    b.mode = BrushMode::Smooth; b.radius = 4.f; b.strength = 1.f; b.hardness = 1.f;
    const float before = d.hf.at(32, 32);
    for (int i = 0; i < 30; ++i) apply_brush(&d, b, 32.f, 32.f, 1.f / 60.f);
    CHECK(d.hf.at(32, 32) < before - 3.f && d.hf.at(33, 32) > 10.f);   // the spike spreads out
    float lo, hi;
    d.hf.range(20, 20, 44, 44, &lo, &hi);
    CHECK(lo >= 9.99f && hi <= 20.f);
    // smoothing a flat area changes nothing
    TerrainData flat = make_data(33, 1.f, 5.f);
    CHECK(apply_brush(&flat, b, 16.f, 16.f, 0.1f).heights.empty());
    // smoothing next to the grid's edge works (no wrap-around reads)
    TerrainData edge = make_data(33, 1.f, 5.f);
    edge.hf.set(0, 0, 9.f);
    apply_brush(&edge, b, 0.f, 0.f, 0.2f);
    CHECK(edge.hf.at(0, 0) < 9.f && edge.hf.at(32, 32) == 5.f && edge.hf.at(32, 0) == 5.f);

    Brush f;
    f.mode = BrushMode::Flatten; f.radius = 8.f; f.strength = 1.f; f.hardness = 1.f; f.flatten_height = 15.f;
    TerrainData h = make_data(65, 1.f, 10.f);
    for (int i = 0; i < 120; ++i) apply_brush(&h, f, 32.f, 32.f, 1.f / 60.f);
    CHECK(near(h.hf.at(32, 32), 15.f, 0.01f) && near(h.hf.at(36, 32), 15.f, 0.01f) && h.hf.at(32, 45) == 10.f);
  }

  // ---- paint ----
  {
    TerrainData d = make_data(65, 1.f, 30.f);
    Brush b;
    b.mode = BrushMode::Paint; b.layer = 1; b.radius = 6.f; b.strength = 1.f; b.hardness = 1.f;
    const uint32_t rev = d.splat_revision, hrev = d.hf.revision;
    BrushResult r = apply_brush(&d, b, 32.f, 32.f, 0.1f);
    CHECK(d.splat_revision == rev + 1 && d.hf.revision == hrev && !r.splat.empty() && r.heights.empty());
    auto px = [&](uint32_t i, uint32_t j, int c) { return int(d.splat[(size_t(j) * 65 + i) * 4 + size_t(c)]); };
    CHECK(px(32, 32, 1) > 20 && px(32, 32, 0) < 255 - 20);
    for (int k = 0; k < 40; ++k) apply_brush(&d, b, 32.f, 32.f, 0.1f);
    CHECK(px(32, 32, 1) == 255 && px(32, 32, 0) == 0 && px(50, 50, 0) == 255);  // saturates; untouched far away
    for (uint32_t p = 0; p < d.splat.size(); p += 4) CHECK(d.splat[p] + d.splat[p + 1] + d.splat[p + 2] + d.splat[p + 3] == 255);
    // painting another layer takes from the others proportionally and keeps the sum
    b.layer = 3;
    apply_brush(&d, b, 32.f, 32.f, 0.1f);
    CHECK(px(32, 32, 3) > 0 && px(32, 32, 1) < 255);
    for (uint32_t p = 0; p < d.splat.size(); p += 4) CHECK(d.splat[p] + d.splat[p + 1] + d.splat[p + 2] + d.splat[p + 3] == 255);
    // very slow painting still accumulates (dithered rounding)
    TerrainData s = make_data(65, 1.f, 30.f);
    Brush slow = b;
    slow.layer = 2; slow.strength = 0.05f;
    for (int k = 0; k < 600; ++k) apply_brush(&s, slow, 32.f, 32.f, 1.f / 60.f);
    int total = 0;
    for (uint32_t j = 28; j <= 36; ++j) for (uint32_t i = 28; i <= 36; ++i) total += int(s.splat[(size_t(j) * 65 + i) * 4 + 2]);
    CHECK(total > 81 * 40);
    // a layer index past the end clamps; a terrain without a splat map ignores paint
    slow.layer = 9;
    apply_brush(&s, slow, 32.f, 32.f, 0.5f);
    TerrainData none;
    none.hf = Heightfield(33, 33, 1.f);
    CHECK(apply_brush(&none, b, 16.f, 16.f, 0.5f).splat.empty());
  }

  // ---- history ----
  {
    TerrainData d = make_data(65, 1.f, 10.f);
    const std::vector<float> h0 = d.hf.heights;
    const std::vector<uint8_t> s0 = d.splat;
    TerrainHistory hist;
    CHECK(!hist.can_undo() && !hist.can_redo() && hist.undo(&d).heights.empty());
    Brush up;
    up.mode = BrushMode::Raise; up.radius = 5.f; up.strength = 3.f;
    hist.begin_stroke();
    for (int k = 0; k < 10; ++k) apply_brush(&d, up, 20.f + float(k), 30.f, 1.f / 30.f, &hist);   // a dragged stroke
    CHECK(hist.end_stroke(d) && hist.can_undo() && hist.depth() == 1);
    const std::vector<float> h1 = d.hf.heights;
    CHECK(h1 != h0);
    Brush paint;
    paint.mode = BrushMode::Paint; paint.layer = 2; paint.radius = 5.f; paint.strength = 2.f;
    hist.begin_stroke();
    for (int k = 0; k < 5; ++k) apply_brush(&d, paint, 40.f, 40.f, 0.1f, &hist);
    CHECK(hist.end_stroke(d) && hist.depth() == 2);
    const std::vector<uint8_t> s1 = d.splat;
    CHECK(s1 != s0);
    BrushResult u = hist.undo(&d);
    CHECK(!u.splat.empty() && u.heights.empty() && d.splat == s0 && d.hf.heights == h1);
    u = hist.undo(&d);
    CHECK(!u.heights.empty() && d.hf.heights == h0 && d.splat == s0 && !hist.can_undo() && hist.can_redo());
    CHECK(u.heights.i0 >= 14 && u.heights.i1 <= 34 && u.heights.j0 >= 24 && u.heights.j1 <= 36);  // the patch is as big as the stroke, not the terrain
    hist.redo(&d);
    CHECK(d.hf.heights == h1 && d.splat == s0);
    hist.redo(&d);
    CHECK(d.splat == s1 && !hist.can_redo());
    // a new stroke after an undo drops the redo branch
    hist.undo(&d);
    hist.begin_stroke();
    apply_brush(&d, up, 10.f, 10.f, 0.1f, &hist);
    CHECK(hist.end_stroke(d) && !hist.can_redo());
    // an empty stroke records nothing
    const size_t depth = hist.depth();
    hist.begin_stroke();
    apply_brush(&d, up, 500.f, 500.f, 0.1f, &hist);
    CHECK(!hist.end_stroke(d) && hist.depth() == depth);
    // a stroke that changes and restores nothing net
    hist.begin_stroke();
    Brush down = up;
    down.mode = BrushMode::Lower;
    apply_brush(&d, up, 50.f, 10.f, 0.1f, &hist);
    apply_brush(&d, down, 50.f, 10.f, 0.1f, &hist);
    CHECK(!hist.end_stroke(d));
    // depth limit
    hist.clear();
    hist.max_depth = 3;
    for (int k = 0; k < 6; ++k) { hist.begin_stroke(); apply_brush(&d, up, 30.f, 30.f, 0.1f, &hist); hist.end_stroke(d); }
    CHECK(hist.depth() == 3);
  }

  // ---- saving and loading ----
  {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "ignis_terrain_test";
    fs::create_directories(dir);
    Terrain t;
    t.samples_x = t.samples_z = 65; t.cell = 2.f; t.amplitude = 15.f; t.offset = 20.f; t.frequency = 0.02f;
    TerrainData d;
    std::string err;
    CHECK(build_terrain_data(t, &d, &err));
    Brush paint; paint.mode = BrushMode::Paint; paint.layer = 3; paint.radius = 20.f; paint.strength = 2.f;
    apply_brush(&d, paint, 60.f, 60.f, 0.5f);
    Brush up; up.mode = BrushMode::Raise; up.radius = 15.f; up.strength = 4.f;
    apply_brush(&d, up, 60.f, 60.f, 1.f);
    const std::string hp = (dir / "h.r16").string(), sp = (dir / "s.rgba").string();
    float lo = 0, hi = 0;
    CHECK(save_terrain_files(d, hp, sp, &lo, &hi, &err) && hi > lo);
    CHECK(fs::file_size(hp) == 65 * 65 * 2 && fs::file_size(sp) == 65 * 65 * 4 && !fs::exists(hp + ".tmp"));
    Terrain t2 = t;
    std::snprintf(t2.heightmap, sizeof t2.heightmap, "%s", hp.c_str());
    std::snprintf(t2.splatmap, sizeof t2.splatmap, "%s", sp.c_str());
    t2.height_base = lo; t2.height_scale = hi - lo;
    TerrainData back;
    CHECK(build_terrain_data(t2, &back, &err));
    const float step = (hi - lo) / 65535.f;
    for (size_t k = 0; k < d.hf.heights.size(); ++k) CHECK(std::fabs(d.hf.heights[k] - back.hf.heights[k]) <= step);
    CHECK(back.splat == d.splat);                       // the painted weights survive exactly
    // a splat file of the wrong size falls back to the rules (and says so); a missing path in `save` is skipped
    { std::ofstream f(sp, std::ios::binary | std::ios::trunc); f << "xyz"; }
    TerrainData fallback;
    CHECK(build_terrain_data(t2, &fallback, &err) && fallback.splat.size() == 65 * 65 * 4 && fallback.splat != d.splat);
    CHECK(save_terrain_files(d, hp, "", nullptr, nullptr, &err));
    CHECK(!save_terrain_files(d, (dir / "nope" / "h.r16").string(), "", nullptr, nullptr, &err) && !err.empty());
    // weights that do not sum to 255 are renormalised
    { std::vector<uint8_t> raw(65 * 65 * 4, 0); for (size_t p = 0; p < raw.size(); p += 4) { raw[p + 1] = 40; raw[p + 2] = 40; } std::ofstream f(sp, std::ios::binary | std::ios::trunc); f.write(reinterpret_cast<const char*>(raw.data()), std::streamsize(raw.size())); }
    TerrainData norm;
    norm.hf = d.hf;
    CHECK(load_splat_file(sp, &norm, &err));
    for (size_t p = 0; p < norm.splat.size(); p += 4) CHECK(norm.splat[p] + norm.splat[p + 1] + norm.splat[p + 2] + norm.splat[p + 3] == 255 && norm.splat[p + 1] >= 127);
    fs::remove_all(dir);
  }

  // ---- the system refreshes only what an edit touches ----
  {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    Terrain t;
    t.samples_x = t.samples_z = 129; t.cell = 1.f;
    t.chunk_cells = 16; t.max_lod = 2; t.texture_size = 128;
    t.amplitude = 4.f; t.offset = 30.f; t.frequency = 0.02f;
    const Entity te = world.create(Transform{}, t);
    PhysicsWorld pw;
    TerrainSystem sys;
    TerrainView view;
    view.position[0] = 64.f; view.position[1] = 40.f; view.position[2] = 64.f;
    sys.update(world, assets, view, &pw);
    propagate_transforms(world);
    CHECK(!sys.edited(te));
    std::vector<uint32_t> revs;
    for (const MeshData& m : assets.meshes) revs.push_back(m.revision);
    const size_t meshes_before = assets.meshes.size();
    const size_t tex_idx = size_t(assets.materials[1].texture);
    const uint32_t tex_rev = assets.textures[tex_idx].revision;
    const uint32_t splat_rev = assets.textures[size_t(assets.materials[1].splat_texture)].revision;
    const std::vector<uint8_t> tex_before = assets.textures[tex_idx].mips[0];

    TerrainData* td = sys.data(te);
    Brush paint; paint.mode = BrushMode::Paint; paint.layer = 1; paint.radius = 6.f; paint.strength = 4.f; paint.hardness = 1.f;
    Brush up; up.mode = BrushMode::Raise; up.radius = 6.f; up.strength = 10.f;
    TerrainHistory hist;
    hist.begin_stroke();
    BrushResult a = apply_brush(td, up, 20.f, 20.f, 0.3f, &hist), b = apply_brush(td, paint, 20.f, 20.f, 0.3f, &hist);
    hist.end_stroke(*td);
    sys.mark_dirty(te, a);
    sys.mark_dirty(te, b);
    CHECK(sys.edited(te));
    CHECK(sys.update(world, assets, view, &pw));
    CHECK(assets.meshes.size() == meshes_before || assets.meshes.size() > meshes_before);
    size_t touched = 0, total = 0;
    for (size_t i = 0; i < revs.size(); ++i) { if (assets.meshes[i].vertices.empty()) continue; ++total; if (assets.meshes[i].revision != revs[i]) ++touched; }
    CHECK(touched >= 1 && touched < total / 4);             // only the chunks around (20, 20)
    CHECK(assets.textures[tex_idx].revision == tex_rev + 1 && assets.textures.size() == 3);  // albedo, detail, splat
    CHECK(assets.textures[size_t(assets.materials[1].splat_texture)].revision == splat_rev + 1);  // the shader's detail weights follow the paint
    // the bake changed near the edit and nowhere else (compare the texel at the brush with one far away)
    auto texel = [&](const std::vector<uint8_t>& px, uint32_t x, uint32_t y) { return std::vector<uint8_t>(px.begin() + long((size_t(y) * 128 + x) * 4), px.begin() + long((size_t(y) * 128 + x) * 4) + 3); };
    CHECK(texel(assets.textures[tex_idx].mips[0], 20, 20) != texel(tex_before, 20, 20) && texel(assets.textures[tex_idx].mips[0], 100, 100) == texel(tex_before, 100, 100));
    // the collider follows
    const float o[3] = {20.f, 100.f, 20.f}, dn[3] = {0, -1, 0};
    RayHit rh;
    CHECK(pw.raycast(world, o, dn, 200.f, &rh) && near(rh.point[1], td->hf.height_at(20.f, 20.f), 1e-2f));
    // undo through the history + mark_dirty brings the old surface back
    const BrushResult u = hist.undo(td);
    sys.mark_dirty(te, u);
    sys.update(world, assets, view, &pw);
    CHECK(pw.raycast(world, o, dn, 200.f, &rh) && near(rh.point[1], td->hf.height_at(20.f, 20.f), 1e-2f) && near(td->hf.height_at(20.f, 20.f), 30.f, 8.f));

    // colours changed: heights (and the sculpt) stay, the albedo is re-baked, no chunk is rebuilt
    hist.redo(td);
    sys.mark_dirty(te, BrushResult{a.heights, b.splat});
    sys.update(world, assets, view, &pw);
    const float edited_h = td->hf.at(20, 20);
    size_t chunk_count = 0;
    world.each<TerrainChunk>([&](Entity, TerrainChunk&) { ++chunk_count; });
    const uint32_t rev_look = assets.textures[tex_idx].revision;
    world.get<Terrain>(te)->layer_color[0] = 1.f;
    world.get<Terrain>(te)->roughness = 0.5f;
    sys.update(world, assets, view, &pw);
    CHECK(td == sys.data(te) && near(sys.data(te)->hf.at(20, 20), edited_h, 1e-6f) && sys.edited(te));
    CHECK(assets.textures[tex_idx].revision == rev_look + 1 && assets.textures.size() == 3 && near(assets.materials[1].roughness, 0.5f));
    size_t chunk_count2 = 0;
    world.each<TerrainChunk>([&](Entity, TerrainChunk&) { ++chunk_count2; });
    CHECK(chunk_count2 == chunk_count);
    // toggling collide does not rebuild either
    world.get<Terrain>(te)->collide = 0;
    sys.update(world, assets, view, &pw);
    CHECK(sys.edited(te) && near(sys.data(te)->hf.at(20, 20), edited_h, 1e-6f));
    world.get<Terrain>(te)->collide = 1;
    sys.update(world, assets, view, &pw);

    // the unsaved edits are dropped when the source changes
    world.get<Terrain>(te)->amplitude = 9.f;
    sys.update(world, assets, view, &pw);
    CHECK(!sys.edited(te) && !near(sys.data(te)->hf.at(20, 20), edited_h, 1e-3f));
  }

  // ---- adopting saved files, relative paths ----
  {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "ignis_terrain_test2";
    fs::create_directories(dir);
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    Terrain t;
    t.samples_x = t.samples_z = 33; t.cell = 1.f; t.chunk_cells = 16; t.max_lod = 1; t.texture_size = 64;
    const Entity te = world.create(Transform{}, t);
    TerrainSystem sys;
    sys.set_base_dir(dir.string());
    sys.update(world, assets, TerrainView{});
    TerrainData* td = sys.data(te);
    Brush up; up.mode = BrushMode::Raise; up.radius = 5.f; up.strength = 5.f;
    sys.mark_dirty(te, apply_brush(td, up, 16.f, 16.f, 1.f));
    CHECK(sys.edited(te));
    float lo, hi;
    std::string err;
    CHECK(save_terrain_files(*td, (dir / "ground.r16").string(), (dir / "ground.rgba").string(), &lo, &hi, &err));
    Terrain* live = world.get<Terrain>(te);
    std::snprintf(live->heightmap, sizeof live->heightmap, "ground.r16");   // relative: resolved against the base dir
    std::snprintf(live->splatmap, sizeof live->splatmap, "ground.rgba");
    live->height_base = lo; live->height_scale = hi - lo;
    const float h_edit = td->hf.at(16, 16);
    sys.adopt_params(world, te);
    sys.update(world, assets, TerrainView{});
    CHECK(!sys.edited(te) && sys.data(te) == td && near(td->hf.at(16, 16), h_edit, 1e-6f));   // no rebuild: the data object is the same
    // a fresh system reads the files back through the relative paths
    World w2;
    SceneSchema sch2;
    register_core_components(w2, sch2);
    register_terrain_components(w2, sch2);
    SceneAssets assets2;
    assets2.materials.push_back(MaterialData{});
    const Entity t2 = w2.create(Transform{}, *live);
    TerrainSystem sys2;
    sys2.update(w2, assets2, TerrainView{});
    CHECK(sys2.data(t2) == nullptr);            // without the base directory the relative path does not resolve
    TerrainSystem sys3;
    sys3.set_base_dir(dir.string());
    World w3;
    SceneSchema sch3;
    register_core_components(w3, sch3);
    register_terrain_components(w3, sch3);
    SceneAssets assets3;
    assets3.materials.push_back(MaterialData{});
    const Entity t3 = w3.create(Transform{}, *live);
    sys3.update(w3, assets3, TerrainView{});
    CHECK(sys3.data(t3) && near(sys3.data(t3)->hf.at(16, 16), h_edit, (hi - lo) / 65535.f * 1.01f));
    fs::remove_all(dir);
  }


  // ---- eight layers: painting 4..7 fills splat2, undo, save / load, the TerrainLayers component ----
  {
    namespace fs = std::filesystem;
    TerrainData d = make_data(65, 1.f, 10.f);
    CHECK(d.splat2.empty());
    auto sum8 = [&](size_t key) { uint8_t w[kMaxTerrainLayers]; d.weights8(key, w); int s = 0; for (uint8_t v : w) s += v; return s; };
    TerrainHistory hist;
    hist.begin_stroke();
    Brush paint; paint.mode = BrushMode::Paint; paint.layer = 5; paint.radius = 6.f; paint.strength = 4.f; paint.hardness = 1.f;
    const BrushResult r = apply_brush(&d, paint, 32.f, 32.f, 0.5f, &hist);
    CHECK(hist.end_stroke(d) && !r.splat.empty() && d.splat2.size() == d.splat.size());
    uint8_t w[kMaxTerrainLayers];
    d.weights8(32 * 65 + 32, w);
    CHECK(w[5] > 200 && w[0] < 55);
    d.weights8(5 * 65 + 5, w);
    CHECK(w[5] == 0);
    for (size_t k = 0; k < 65 * 65; ++k) CHECK(sum8(k) == 255);
    // painting layer 0 back takes from layer 5
    Brush back = paint; back.layer = 0;
    apply_brush(&d, back, 32.f, 32.f, 0.5f);
    d.weights8(32 * 65 + 32, w);
    CHECK(w[0] > 200 && w[5] < 55 && sum8(32 * 65 + 32) == 255);
    // undo puts the painted layer 5 back, a second undo clears it
    hist.undo(&d);
    d.weights8(32 * 65 + 32, w);
    CHECK(w[5] == 0 && sum8(32 * 65 + 32) == 255);
    hist.redo(&d);
    d.weights8(32 * 65 + 32, w);
    CHECK(w[5] > 200);
    // set_weights8 renormalised by callers; it allocates splat2 only when needed
    TerrainData e = make_data(9, 1.f, 1.f);
    const uint8_t only0[kMaxTerrainLayers] = {255, 0, 0, 0, 0, 0, 0, 0};
    e.set_weights8(0, only0);
    CHECK(e.splat2.empty());
    const uint8_t mix[kMaxTerrainLayers] = {100, 0, 0, 0, 0, 0, 0, 155};
    e.set_weights8(4, mix);
    CHECK(e.splat2.size() == e.splat.size() && e.splat2[4 * 4 + 3] == 155 && e.splat[4 * 4] == 100);
    CHECK(make_splat_texture2(e).width == 9 && make_splat_texture2(make_data(9, 1.f, 1.f)).width == 1);
    // the second plane is saved next to the splat map and comes back exactly
    const fs::path dir = fs::temp_directory_path() / "ignis_terrain_layers_test";
    fs::create_directories(dir);
    const std::string hp = (dir / "h.r16").string(), sp = (dir / "s.rgba").string();
    std::string err;
    CHECK(save_terrain_files(d, hp, sp, nullptr, nullptr, &err) && fs::exists(sp + ".layers2"));
    TerrainData loaded;
    loaded.hf = d.hf;
    CHECK(load_splat_file(sp, &loaded, &err) && loaded.splat == d.splat && loaded.splat2 == d.splat2);
    fs::remove_all(dir);
    // generated layer textures
    const float c[3] = {0.5f, 0.4f, 0.3f};
    const TextureData alb = make_layer_albedo(c, 1, 64), nrm = make_layer_normal(1, 64);
    CHECK(alb.width == 64 && alb.mips[0].size() == 64 * 64 * 4 && nrm.width == 64 && nrm.mips[0].size() == 64 * 64 * 4);
    CHECK(nrm.mips[0][2] > 128);   // normals point mostly out of the surface

    // the component gives the material its layers; changing it rebuilds without losing edits
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    Terrain t;
    t.samples_x = t.samples_z = 33; t.cell = 1.f; t.chunk_cells = 16; t.max_lod = 1; t.texture_size = 64;
    TerrainLayers layers;
    layers.count = 6;
    const Entity te = world.create(Transform{}, t, layers);
    TerrainSystem sys;
    sys.update(world, assets, TerrainView{});
    const MaterialData& m = assets.materials[1];
    CHECK(m.layer_count == 6 && m.splat_texture2 >= 0 && m.splat_texture >= 0);
    for (uint32_t l = 0; l < 6; ++l) CHECK(m.layers[l].albedo >= 0 && m.layers[l].normal >= 0 && near(m.layers[l].tile, layers.tile[l]));
    TerrainData* td = sys.data(te);
    Brush p5 = paint; p5.radius = 4.f;
    sys.mark_dirty(te, apply_brush(td, p5, 16.f, 16.f, 0.5f));
    sys.update(world, assets, TerrainView{});
    CHECK(sys.edited(te) && !td->splat2.empty());
    world.get<TerrainLayers>(te)->tile[0] = 9.f;
    sys.update(world, assets, TerrainView{});
    CHECK(sys.edited(te)); CHECK(near(assets.materials.back().layers[0].tile, 9.f)); CHECK(!sys.data(te)->splat2.empty());
    sys.data(te)->weights8(16 * 33 + 16, w);
    CHECK(w[5] > 100);
    // removing the component turns layers off
    world.remove<TerrainLayers>(te);
    sys.update(world, assets, TerrainView{});
    CHECK(assets.materials.back().layer_count == 0);
  }

  std::printf("terrain brush: ok\n");
  return 0;
}
