// ignis_hwcheck: hardware validation in one command. Runs the render / async-compute / resize / device-removal checks on a real GPU (or a
// software rasteriser, where it validates the tool itself), prints a report and writes it to a file you can paste back.
//   ignis_hwcheck [--api vulkan|d3d12|all] [--report FILE] [--quick] [--no-window] [--report-only] [--update-golden]
//   --quick         fewer frames / one resolution (CI)
//   --no-window     skip the resize / minimise stress (needs a display)
//   --report-only   never fail on image comparison (software vs hardware differences are expected); crashes and validation errors still fail
//   --update-golden rewrite tests/golden/*.png from this run (only on the reference rasteriser: Mesa lavapipe)
// Exit: 0 all PASS/WARN/SKIP, 1 any FAIL, 77 nothing could run (no device).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "asset/gltf.h"
#include "asset/image.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#include "asset/sprite.h"
#include "demo_scene.h"
#include "platform/window.h"
#include "png_write.h"
#include "scene_app.h"
#include "ui_demo.h"
#include "ui_widgets_demo.h"
#include "scene/fly_camera.h"
#include "terrain/terrain_scene.h"
#include "ui/ui_scene.h"
#include "ui/widgets.h"
#include "vfx/vfx_render.h"
#ifdef IGNIS_WITH_VULKAN_BACKEND
#include "demo_renderer.h"
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
#include "demo_d3d12.h"
#endif

using namespace ignis;
using Clock = std::chrono::steady_clock;

namespace {

// ---- report ---------------------------------------------------------------------------------------------------------------------------
struct Row { std::string status, name, detail; };
struct Report {
  std::vector<Row> rows;
  std::vector<std::string> notes;
  bool failed = false;
  void add(const std::string& status, const std::string& name, const std::string& detail) {
    rows.push_back({status, name, detail});
    if (status == "FAIL") failed = true;
    std::printf("[%s] %s: %s\n", status.c_str(), name.c_str(), detail.c_str());
    std::fflush(stdout);
  }
  void note(const std::string& s) { notes.push_back(s); std::printf("      %s\n", s.c_str()); }
};

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
std::string fmt(const char* f, ...) {
  char b[512];
  va_list a;
  va_start(a, f);
  std::vsnprintf(b, sizeof b, f, a);
  va_end(a);
  return b;
}

struct Options {
  std::string api = "all", report = "ignis_hwcheck_report.txt", golden = IGNIS_GOLDEN_DIR;
  bool quick = false, window = true, report_only = false, update_golden = false;
};

bool is_software(const std::string& name) {
  std::string l;
  for (char c : name) l += char(std::tolower(static_cast<unsigned char>(c)));
  for (const char* k : {"llvmpipe", "lavapipe", "swiftshader", "warp", "basic render", "software", "softpipe"})
    if (l.find(k) != std::string::npos) return true;
  return false;
}

// ---- images ---------------------------------------------------------------------------------------------------------------------------
// 4x4 box downscale: compares structure and colour, not per-pixel rounding noise.
std::vector<uint8_t> downscale4(const std::vector<uint8_t>& px, uint32_t w, uint32_t h, uint32_t& ow, uint32_t& oh) {
  ow = w / 4;
  oh = h / 4;
  std::vector<uint8_t> out(size_t(ow) * oh * 4);
  for (uint32_t y = 0; y < oh; ++y)
    for (uint32_t x = 0; x < ow; ++x)
      for (int c = 0; c < 4; ++c) {
        uint32_t s = 0;
        for (uint32_t j = 0; j < 4; ++j)
          for (uint32_t i = 0; i < 4; ++i) s += px[(size_t(y * 4 + j) * w + (x * 4 + i)) * 4 + size_t(c)];
        out[(size_t(y) * ow + x) * 4 + size_t(c)] = uint8_t((s + 8) / 16);
      }
  return out;
}

struct Diff { double mean = 0, bad_pct = 0; int max = 0; };
Diff compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  Diff d;
  const size_t n = std::min(a.size(), b.size()) / 4;
  size_t bad = 0;
  double sum = 0;
  for (size_t i = 0; i < n; ++i) {
    int m = 0;
    for (int c = 0; c < 3; ++c) {
      const int v = std::abs(int(a[i * 4 + size_t(c)]) - int(b[i * 4 + size_t(c)]));
      sum += v;
      m = std::max(m, v);
    }
    d.max = std::max(d.max, m);
    if (m > 32) ++bad;
  }
  d.mean = n ? sum / double(n * 3) : 0;
  d.bad_pct = n ? 100.0 * double(bad) / double(n) : 0;
  return d;
}

bool non_flat(const std::vector<uint8_t>& px, size_t divisor = 8) {
  size_t differing = 0;
  for (size_t i = 4; i + 3 < px.size(); i += 4)
    if (std::memcmp(&px[i], &px[0], 3) != 0) ++differing;
  return differing > px.size() / 4 / divisor;
}

// ---- scenes ---------------------------------------------------------------------------------------------------------------------------
struct Scene {
  std::string name;
  World world;
  SceneAssets assets;
  Entity camera;
  SceneRenderOptions opt;
  bool morph = false;
  int frames = 6;
  // particles ("vfx" scene): the effect runs in lock step with the frames (1/60 s each)
  SceneSchema schema;
  vfx::VfxLibrary library;
  std::unique_ptr<vfx::VfxSystem> vfx;
  ParticleFrame pframe;
  std::map<std::string, uint32_t> sprites;
  vfx::TrailStore trails;
  void step_particles() {
    if (!vfx) return;
    vfx->update(1.f / 60.f);
    vfx::ParticleBuildOptions bo;
    bo.trails = &trails;
    bo.dt = 1.f / 60.f;
    bo.material = [&](const std::string& path) {
      auto it = sprites.find(path);
      if (it != sprites.end()) return it->second;
      std::string e;
      const uint32_t m = add_sprite_material(assets, path, &e);
      sprites[path] = m;
      return m;
    };
    vfx::build_particle_frame(*vfx, view_matrix(*world.get<WorldMatrix>(camera)), bo, &pframe);
    opt.particles = &pframe;
  }
};

std::unique_ptr<Scene> make_scene(const std::string& name) {
  auto s = std::make_unique<Scene>();
  s->name = name;
  if (name == "demo" || name == "demo-fx") {
    DemoScene d = make_demo_scene(s->world);
    s->assets = std::move(d.assets);
    s->camera = d.camera;
    if (name == "demo-fx") {
      s->opt.shadows = true;
      s->opt.shadow_softness = 2.f;
      s->opt.ssao = true;
      s->opt.bloom = true;
      s->opt.bloom_threshold = 0.8f;
    }
  } else if (name == "gltf") {
    gltf::Asset a = gltf::load_file(std::string(IGNIS_SAMPLE_ASSETS) + "/checker_cubes.gltf");
    append_gltf(s->assets, a);
    std::vector<Entity> nodes = instantiate(s->world, a);
    if (nodes.size() < 3 || !nodes[2].valid()) throw std::runtime_error("checker_cubes.gltf has no camera node");
    s->camera = nodes[2];
  } else if (name == "vfx") {  // the checker cubes with a campfire (flame, smoke flipbook, stretched sparks) beside them
    gltf::Asset a = gltf::load_file(std::string(IGNIS_SAMPLE_ASSETS) + "/checker_cubes.gltf");
    append_gltf(s->assets, a);
    std::vector<Entity> nodes = instantiate(s->world, a);
    if (nodes.size() < 3 || !nodes[2].valid()) throw std::runtime_error("checker_cubes.gltf has no camera node");
    s->camera = nodes[2];
    vfx::register_vfx_components(s->world, s->schema);
    Transform t;
    t.position[0] = 0.6f;
    t.position[1] = 0.02f;
    t.position[2] = 0.5f;
    vfx::ParticleEmitter pe;
    std::snprintf(pe.effect, sizeof pe.effect, "%s/fx/campfire.vfx", IGNIS_SAMPLE_ASSETS);
    s->world.create(t, pe);
    s->vfx = std::make_unique<vfx::VfxSystem>(s->world, s->library);
    s->frames = 150;
    propagate_transforms(s->world);
    s->step_particles();  // loads the sprite texture into the assets before the renderer is created
    return s;
  } else if (name == "morph") {
    gltf::Asset a = gltf::load_file(std::string(IGNIS_SAMPLE_ASSETS) + "/morph_sheet.gltf");
    GltfAppend ap = append_gltf(s->assets, a, nullptr);
    InstantiateOptions io;
    io.assets = &s->assets;
    io.mesh_base = ap.mesh_base;
    instantiate(s->world, a, -1, io);
    Transform ct;
    ct.position[1] = 1.f;
    ct.position[2] = 4.f;
    s->camera = s->world.create(ct, Camera{});
    s->world.create(Transform{}, Light{});
    s->morph = true;
  } else {
    throw std::runtime_error("unknown scene " + name);
  }
  propagate_transforms(s->world);
  return s;
}

// Renders `frames` frames of a scene (the last one read back) on a fresh app; returns the pixels.
template <class App>
bool render_scene(Scene& s, uint32_t w, uint32_t h, bool validation, bool cpu_morph, std::vector<uint8_t>& px, uint32_t& ow, uint32_t& oh,
                  uint32_t* validation_msgs, std::string* adapter, std::string* err) {
  App app;
  app.width = w;
  app.height = h;
  if (!app.init(nullptr, validation, s.assets, err)) return false;
  if (adapter) *adapter = app.adapter();
  if (s.morph) {
    update_morphs(s.world, s.assets, cpu_morph ? 0u : app.gpu_morph_targets());
    app.sync();
  }
  for (int i = 0; i < s.frames; ++i) {
    if (s.vfx && i > 0) {
      propagate_transforms(s.world);
      s.step_particles();
    }
    if (!app.acquire()) { *err = "acquire failed"; return false; }
    if (i == s.frames - 1) app.request_readback();
    app.render(s.world, s.camera, s.opt);
  }
  if (!app.read_back(px, ow, oh)) { *err = "readback failed"; return false; }
  if (validation_msgs) *validation_msgs += app.validation_messages();
  return true;
}

// Compares a frame against tests/golden/<name>.png (downscaled 4x): flat frames and validation messages fail, mean / outlier differences grade the rest.
void golden_check(Report& rep, const Options& opt, const std::string& label, const std::string& name, const std::vector<uint8_t>& px, uint32_t w, uint32_t h,
                  uint32_t vm) {
  uint32_t dw, dh;
  std::vector<uint8_t> thumb = downscale4(px, w, h, dw, dh);
  const std::string gp = opt.golden + "/" + name + ".png";
  if (opt.update_golden) {
    write_png_rgba(gp, thumb.data(), dw, dh);
    rep.add("INFO", label, "golden written: " + gp);
    return;
  }
  std::string status = "PASS", detail;
  if (!non_flat(px, 50)) { rep.add("FAIL", label, "the frame is (almost) flat"); return; }
  if (vm) { rep.add("FAIL", label, fmt("%u validation messages", vm)); return; }
  std::ifstream f(gp, std::ios::binary);
  if (!f) { rep.add("SKIP", label, "no golden image " + gp); return; }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  DecodedImage g = decode_image(bytes.data(), bytes.size());
  if (g.width != dw || g.height != dh) { rep.add("FAIL", label, "golden has another size"); return; }
  const Diff d = compare(thumb, g.rgba);
  detail = fmt("mean abs diff %.2f/255, %.2f%% of pixels differ by more than 32 (max %d)", d.mean, d.bad_pct, d.max);
  if (d.mean > 6.0 || d.bad_pct > 5.0) status = "FAIL";
  else if (d.mean > 2.0 || d.bad_pct > 1.0) status = "WARN";
  if (status == "FAIL" && opt.report_only) status = "WARN";
  rep.add(status, label, detail);
}

// ---- checks (generic over the backend) -----------------------------------------------------------------------------------------------
template <class App>
void check_render(Report& rep, const Options& opt, const std::string& api) {
  const uint32_t W = 960, H = 540;
  for (const char* name : {"demo", "demo-fx", "gltf", "vfx"}) {
    const std::string label = api + " render " + name;
    try {
      auto sc = make_scene(name);
      std::vector<uint8_t> px;
      uint32_t w = 0, h = 0, vm = 0;
      std::string err;
      if (!render_scene<App>(*sc, W, H, true, false, px, w, h, &vm, nullptr, &err)) { rep.add("FAIL", label, err); continue; }
      golden_check(rep, opt, label, name, px, w, h, vm);
    } catch (const std::exception& e) {
      rep.add("FAIL", label, std::string("exception: ") + e.what());
    }
  }
  // morph targets: the GPU compute blend must render what the CPU blend renders (same device, so a tight tolerance)
  try {
    auto a = make_scene("morph"), b = make_scene("morph");
    std::vector<uint8_t> pa, pb;
    uint32_t w = 0, h = 0, vm = 0;
    std::string err;
    if (!render_scene<App>(*a, 480, 270, true, true, pa, w, h, &vm, nullptr, &err) || !render_scene<App>(*b, 480, 270, true, false, pb, w, h, &vm, nullptr, &err)) {
      rep.add("FAIL", api + " morph gpu vs cpu", err);
    } else {
      const Diff d = compare(pa, pb);
      const std::string det = fmt("mean abs diff %.3f, %.2f%% pixels differ by more than 32, %u validation messages", d.mean, d.bad_pct, vm);
      rep.add(vm == 0 && non_flat(pa, 100) && d.mean < 1.0 && d.bad_pct < 0.5 ? "PASS" : "FAIL", api + " morph gpu vs cpu", det);
    }
  } catch (const std::exception& e) {
    rep.add("FAIL", api + " morph gpu vs cpu", std::string("exception: ") + e.what());
  }
}

// The runtime UI over a cleared target (no scene) at scale 1.5, compared with tests/golden/ui.png (layout demo) and ui-widgets.png (widget showcase).
template <class App>
void check_ui(Report& rep, const Options& opt, const std::string& api, bool widgets) {
  const std::string name = widgets ? "ui-widgets" : "ui";
  const std::string label = api + " render " + name;
  try {
    std::string err;
    auto regular = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans.ttf", &err);
    auto bold = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans-Bold.ttf", &err);
    if (!regular || !bold) { rep.add("FAIL", label, "fonts: " + err); return; }
    SceneAssets assets;
    App app;
    app.width = 960;
    app.height = 540;
    if (!app.init(nullptr, true, assets, &err)) { rep.add("FAIL", label, err); return; }
    ui::Tree demo_tree;
    ui::Context ctx(ui::Theme::dark(regular, bold));
    if (widgets) build_widget_demo(ctx, 640.f, 360.f);
    else build_ui_demo(demo_tree, regular, bold), demo_tree.layout(640.f, 360.f);
    ui::Tree& tree = widgets ? ctx.tree : demo_tree;
    ui::GlyphAtlas atlas;
    ui::UiFrame frame;
    ui::build_draw(tree, atlas, 1.5f, &frame);
    const float clear[4] = {0, 0, 0, 1};
    for (int i = 0; i < 3; ++i) {
      if (!app.acquire()) { rep.add("FAIL", label, "acquire failed"); return; }
      if (i == 2) app.request_readback();
      app.ui_renderer().render(*app.be, frame, atlas, clear);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h)) { rep.add("FAIL", label, "readback failed"); return; }
    golden_check(rep, opt, label, name, px, w, h, app.validation_messages());
  } catch (const std::exception& e) {
    rep.add("FAIL", label, std::string("exception: ") + e.what());
  }
}

// A screen canvas (the menu) and a world canvas (the reactor panel, yawed 28 degrees and 2 m in front of the camera) through UiSystem on a cleared target:
// the projected (perspective-correct) path, filtered world-space glyphs and the screen path on both backends, compared with tests/golden/ui-world.png.
template <class App>
void check_ui_world(Report& rep, const Options& opt, const std::string& api) {
  const std::string label = api + " render ui-world";
  try {
    std::string err;
    auto regular = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans.ttf", &err);
    auto bold = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans-Bold.ttf", &err);
    if (!regular || !bold) { rep.add("FAIL", label, "fonts: " + err); return; }
    SceneAssets assets;
    App app;
    app.width = 960;
    app.height = 540;
    if (!app.init(nullptr, true, assets, &err)) { rep.add("FAIL", label, err); return; }
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    ui::register_ui_components(world, schema);
    ui::GlyphAtlas atlas;
    ui::UiSystem sys(world);
    sys.theme = ui::Theme::dark(regular, bold);
    sys.atlas = &atlas;
    ui::UiCanvas screen;
    std::snprintf(screen.asset, sizeof screen.asset, "%s/ui/menu.ui", IGNIS_SAMPLE_ASSETS);
    screen.ref_height = 540.f;
    world.create(screen);
    Transform t;
    t.position[0] = 0.55f;
    t.position[2] = -2.f;
    const float yaw = 28.f * 3.14159265f / 180.f;
    t.rotation[1] = std::sin(yaw * 0.5f);
    t.rotation[3] = std::cos(yaw * 0.5f);
    ui::UiCanvas panel;
    std::snprintf(panel.asset, sizeof panel.asset, "%s/ui/hud.ui", IGNIS_SAMPLE_ASSETS);
    panel.world_space = 1;
    panel.width = 360.f;
    panel.height = 300.f;
    panel.pixels_per_meter = 240.f;
    panel.quality = 2.f;
    world.create(t, panel);
    propagate_transforms(world);
    sys.update(0.016f);
    if (!sys.last_error().empty()) { rep.add("FAIL", label, sys.last_error()); return; }
    const Mat4 view{}, proj = perspective(1.0471976f, 960.f / 540.f, 0.1f, 100.f);
    sys.build(960, 540, &view, &proj);
    const float clear[4] = {0.05f, 0.06f, 0.09f, 1.f};
    for (int i = 0; i < 3; ++i) {
      if (!app.acquire()) { rep.add("FAIL", label, "acquire failed"); return; }
      if (i == 2) app.request_readback();
      app.ui_renderer().render(*app.be, sys.frame, atlas, clear);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h)) { rep.add("FAIL", label, "readback failed"); return; }
    golden_check(rep, opt, label, "ui-world", px, w, h, app.validation_messages());
  } catch (const std::exception& e) {
    rep.add("FAIL", label, std::string("exception: ") + e.what());
  }
}

// Procedural terrain (chunk meshes at several LODs, skirts, the baked splat albedo, cascaded shadows) from a high vantage point, compared with
// tests/golden/terrain.png; also asserts that the camera got a mix of detail levels and that the sky and the ground are both in the frame.
template <class App>
void check_terrain(Report& rep, const Options& opt, const std::string& api) {
  const std::string label = api + " render terrain";
  try {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    terrain::register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    terrain::Terrain tp;
    tp.samples_x = tp.samples_z = 257;
    tp.cell = 1.5f;
    tp.seed = 11; tp.frequency = 0.006f; tp.octaves = 6; tp.amplitude = 75.f; tp.offset = 32.f;
    tp.texture_size = 1024; tp.snow_height = 78.f; tp.sand_height = 8.f;
    world.create(Transform{}, tp);
    Transform sun;
    sun.rotation[0] = -0.25508f; sun.rotation[1] = -0.33001f; sun.rotation[2] = -0.09311f; sun.rotation[3] = 0.90408f;
    Light light;
    light.color[2] = 0.85f; light.color[1] = 0.95f; light.intensity = 3.2f;
    world.create(sun, light);
    FlyCamera fly;
    fly.position[0] = 190.f; fly.position[1] = 100.f; fly.position[2] = 430.f;
    const float target[3] = {190.f, 35.f, 150.f};
    fly.look_at(target);
    Camera cam;
    cam.far_plane = 3000.f;
    const Entity camera = world.create(fly.transform(), cam);
    propagate_transforms(world);
    terrain::TerrainSystem sys;
    terrain::TerrainView tv;
    std::memcpy(tv.position, fly.position, sizeof tv.position);
    tv.viewport_height = 540.f;
    sys.update(world, assets, tv);
    propagate_transforms(world);
    const terrain::TerrainStats ts = sys.stats();
    uint32_t levels = 0;
    for (uint32_t c : ts.lod_counts) levels += c > 0;
    if (ts.chunks != 64 || levels < 2) { rep.add("FAIL", label, fmt("%u chunks at %u distinct levels (expected 64 chunks, at least 2 levels)", ts.chunks, levels)); return; }
    App app;
    app.width = 960;
    app.height = 540;
    std::string err;
    if (!app.init(nullptr, true, assets, &err)) { rep.add("FAIL", label, err); return; }
    SceneRenderOptions ro;
    ro.env.draw_background = true;
    ro.shadows = true;
    SceneRenderStats stats{};
    for (int i = 0; i < 3; ++i) {
      if (!app.acquire()) { rep.add("FAIL", label, "acquire failed"); return; }
      if (i == 2) app.request_readback();
      stats = app.render(world, camera, ro);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h)) { rep.add("FAIL", label, "readback failed"); return; }
    if (stats.draws == 0 || !stats.shadow) { rep.add("FAIL", label, fmt("%u draws, shadow %d", stats.draws, int(stats.shadow))); return; }
    // the top rows are sky (bright, bluish-grey), the bottom rows ground (greener than the sky is)
    auto row_mean = [&](uint32_t y, int c) { double sum = 0; for (uint32_t x = 0; x < w; ++x) sum += px[(size_t(y) * w + x) * 4 + size_t(c)]; return sum / w; };
    const double sky_r = row_mean(10, 0), gnd_r = row_mean(h - 10, 0), gnd_g = row_mean(h - 10, 1), gnd_b = row_mean(h - 10, 2);
    if (!(sky_r > 140.0 && gnd_r < 190.0 && gnd_g > gnd_b)) { rep.add("FAIL", label, fmt("unexpected sky / ground colours: sky r %.0f, ground rgb %.0f %.0f %.0f", sky_r, gnd_r, gnd_g, gnd_b)); return; }
    golden_check(rep, opt, label, "terrain", px, w, h, app.validation_messages());
  } catch (const std::exception& e) {
    rep.add("FAIL", label, std::string("exception: ") + e.what());
  }
}

template <class App>
void check_perf(Report& rep, const Options& opt, const std::string& api) {
  struct Res { uint32_t w, h; };
  std::vector<Res> sizes = {{960, 540}};
  if (!opt.quick) sizes.push_back({1920, 1080});
  for (const char* name : {"demo-fx", "gltf"}) {
    for (Res r : sizes) {
      const std::string label = fmt("%s perf %s %ux%u", api.c_str(), name, r.w, r.h);
      try {
        auto sc = make_scene(name);
        App app;
        app.width = r.w;
        app.height = r.h;
        std::string err;
        if (!app.init(nullptr, false, sc->assets, &err)) { rep.add("FAIL", label, err); continue; }
        const int warm = 8, n = opt.quick ? 20 : 120;
        auto frame = [&]() {
          if (!app.acquire()) throw std::runtime_error("acquire failed");
          app.render(sc->world, sc->camera, sc->opt);
        };
        for (int i = 0; i < warm; ++i) frame();
        app.be->wait_idle();
        std::vector<double> cpu;
        const auto t0 = Clock::now();
        for (int i = 0; i < n; ++i) {
          const auto a = Clock::now();
          frame();
          cpu.push_back(std::chrono::duration<double, std::milli>(Clock::now() - a).count());
        }
        app.be->wait_idle();
        const double total = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        std::sort(cpu.begin(), cpu.end());
        rep.add("INFO", label, fmt("%.2f ms/frame (%.0f fps) over %d frames; per-frame submit p50 %.2f ms, p95 %.2f ms, max %.2f ms", total / n, 1000.0 * n / total, n,
                                   cpu[cpu.size() / 2], cpu[size_t(double(cpu.size()) * 0.95)], cpu.back()));
      } catch (const std::exception& e) {
        rep.add("FAIL", label, std::string("exception: ") + e.what());
      }
    }
  }
}

// Resize / minimise stress: a window that changes size every few frames, including tiny sizes, and iconifies. Never throws, never validates badly,
// and ends at the size that was last requested.
template <class App>
void check_resize(Report& rep, const Options& opt, const std::string& api) {
  const std::string label = api + " window resize/minimise stress";
  std::string err;
  auto window = Window::create("ignis_hwcheck", 640, 360, &err, App::kWindowApi);
  if (!window) { rep.add("SKIP", label, "no window system: " + err); return; }
  try {
    auto sc = make_scene("demo-fx");
    App app;
    if (!app.init(window.get(), true, sc->assets, &err)) { rep.add("SKIP", label, "cannot create a windowed device: " + err); return; }
    std::mt19937 rng(1234);
    const int total = opt.quick ? 150 : 600;
    uint32_t presented = 0, skipped = 0, min_honoured = 0, size_changes = 0, last_w = 0, last_h = 0;
    bool minimised = false;
    for (int i = 0; i < total; ++i) {
      window->pump();
      if (i % 7 == 3) {
        const uint32_t cls = rng() % 5;
        const uint32_t rw = cls == 0 ? 1 + rng() % 8 : cls == 1 ? 2000 + rng() % 600 : 64 + rng() % 900;
        const uint32_t rh = cls == 0 ? 1 + rng() % 8 : cls == 1 ? 1200 + rng() % 400 : 64 + rng() % 600;
        window->resize(rw, rh);
      }
      if (i % 53 == 20 && !minimised) { window->minimize(); minimised = true; }
      else if (minimised && i % 53 == 30) { window->restore(); minimised = false; }
      uint32_t pw = 0, ph = 0;
      window->pixel_size(pw, ph);
      if (minimised && (pw == 0 || ph == 0)) ++min_honoured;
      if (!app.acquire()) { ++skipped; continue; }
      app.render(sc->world, sc->camera, sc->opt);
      ++presented;
      if (app.be->width() != last_w || app.be->height() != last_h) ++size_changes;
      last_w = app.be->width();
      last_h = app.be->height();
    }
    if (minimised) window->restore();
    window->resize(777, 444);
    for (int i = 0; i < 20; ++i) {  // settle
      window->pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      if (!app.acquire()) continue;
      app.render(sc->world, sc->camera, sc->opt);
    }
    app.be->wait_idle();
    uint32_t pw = 0, ph = 0;
    window->pixel_size(pw, ph);
    const bool follows = app.be->width() == pw && app.be->height() == ph;
    const std::string det = fmt("%u presented, %u skipped, %u backbuffer size changes, final %ux%u (window %ux%u), minimise honoured by the window system %u times, %u validation messages",
                                presented, skipped, size_changes, app.be->width(), app.be->height(), pw, ph, min_honoured, app.validation_messages());
    rep.add(presented > 20 && follows && app.validation_messages() == 0 ? "PASS" : "FAIL", label, det);
  } catch (const std::exception& e) {
    rep.add("FAIL", label, std::string("exception: ") + e.what());
  }
}

// ---- backend specific: async compute, device removal ---------------------------------------------------------------------------------
struct Timed { std::vector<uint8_t> px; double ms = 0; };

#ifdef IGNIS_WITH_VULKAN_BACKEND
struct VkApi {
  using App = VulkanApp;
  static const char* name() { return "vulkan"; }
  static void async_compute(Report& rep, const Options& opt) {
    const std::string label = "vulkan async compute";
    try {
      VulkanBackendDesc d;
      d.validation = true;
      d.width = 960;
      d.height = 540;
      std::string err;
      auto be = VulkanBackend::create(d, &err);
      if (!be) { rep.add("SKIP", label, err); return; }
      const char* modes[] = {"dedicated compute queue family", "second queue in the graphics family", "shared single queue"};
      const int mode = int(be->compute_mode());
      rep.note(fmt("compute mode: %s (%s)", modes[mode], mode == 0 ? "true async compute, CONCURRENT sharing" : mode == 1 ? "separate queue, same family" : "compute is ordered by semaphores on one queue"));
      auto run = [&](bool async, Timed& out) {
        DemoRenderer demo(*be, DemoOptions{true, async});
        const int n = opt.quick ? 30 : 300;
        for (int i = 0; i < 6; ++i) { if (be->acquire()) demo.render(*be, 7); }
        be->wait_idle();
        const auto t0 = Clock::now();
        for (int i = 0; i < n; ++i) { if (be->acquire()) demo.render(*be, uint32_t(i)); }
        be->wait_idle();
        out.ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count() / n;
        for (int i = 0; i < 4; ++i) {
          if (!be->acquire()) continue;
          if (i == 3) be->request_readback();
          demo.render(*be, 7);  // same animation time both runs
        }
        uint32_t w, h;
        be->read_back(out.px, w, h);
      };
      Timed a, g;
      run(true, a);
      run(false, g);
      const Diff df = compare(a.px, g.px);
      const bool same = !a.px.empty() && a.px.size() == g.px.size() && df.mean < 0.5 && df.bad_pct < 0.1 && non_flat(a.px);
      rep.add(same && be->validation_messages() == 0 ? "PASS" : "FAIL", label,
              fmt("async vs graphics-only image: mean diff %.3f, %.3f%% pixels differ; %.3f ms/frame async, %.3f ms/frame graphics-only (%.2fx); %u cross-queue waits, %u validation messages",
                  df.mean, df.bad_pct, a.ms, g.ms, g.ms / std::max(a.ms, 1e-6), be->stats().cross_queue_waits, be->validation_messages()));
      if (mode == 2) rep.note("shared mode: no overlap is possible on this device, so the timings only show scheduling overhead");
    } catch (const std::exception& e) {
      rep.add("FAIL", label, std::string("exception: ") + e.what());
    }
  }
  static void device_lost(Report& rep, const Options&) {
    rep.add("SKIP", "vulkan device lost", "Vulkan has no portable way to inject a lost device; see docs/HARDWARE.md for the manual procedure (the engine reports the failure and stops, it does not recover)");
  }
};
#endif

#ifdef IGNIS_WITH_D3D12_BACKEND
struct D3Api {
  using App = D3D12App;
  static const char* name() { return "d3d12"; }
  static void async_compute(Report& rep, const Options& opt) {
    const std::string label = "d3d12 async compute";
    try {
      D3D12BackendDesc d;
      d.validation = true;
      d.width = 960;
      d.height = 540;
      std::string err;
      auto be = D3D12Backend::create(d, &err);
      if (!be) { rep.add("SKIP", label, err); return; }
      auto run = [&](bool async, Timed& out) {
        D3D12Demo demo(*be, D3D12DemoOptions{true, async});
        const int n = opt.quick ? 30 : 300;
        for (int i = 0; i < 6; ++i) { if (be->acquire()) demo.render(*be, 7); }
        be->wait_idle();
        const auto t0 = Clock::now();
        for (int i = 0; i < n; ++i) { if (be->acquire()) demo.render(*be, uint32_t(i)); }
        be->wait_idle();
        out.ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count() / n;
        for (int i = 0; i < 4; ++i) {
          if (!be->acquire()) continue;
          if (i == 3) be->request_readback();
          demo.render(*be, 7);
        }
        uint32_t w, h;
        be->read_back(out.px, w, h);
      };
      Timed a, g;
      run(true, a);
      run(false, g);
      const Diff df = compare(a.px, g.px);
      const bool same = !a.px.empty() && a.px.size() == g.px.size() && df.mean < 0.5 && df.bad_pct < 0.1 && non_flat(a.px);
      rep.add(same && be->validation_messages() == 0 ? "PASS" : "FAIL", label,
              fmt("async vs graphics-only image: mean diff %.3f, %.3f%% pixels differ; %.3f ms/frame on the compute queue, %.3f ms/frame on the graphics queue (%.2fx); %u validation messages",
                  df.mean, df.bad_pct, a.ms, g.ms, g.ms / std::max(a.ms, 1e-6), be->validation_messages()));
    } catch (const std::exception& e) {
      rep.add("FAIL", label, std::string("exception: ") + e.what());
    }
  }
  // Removes the device under a running renderer: every later call must fail with an error (not hang, not crash), and teardown must survive.
  static void device_lost(Report& rep, const Options&) {
    const std::string label = "d3d12 device removed";
    try {
      auto sc = make_scene("demo");
      auto app = std::make_unique<D3D12App>();
      std::string err;
      if (!app->init(nullptr, false, sc->assets, &err)) { rep.add("SKIP", label, err); return; }
      for (int i = 0; i < 4; ++i) { if (app->acquire()) app->render(sc->world, sc->camera, sc->opt); }
      app->be->wait_idle();
      ComPtr<ID3D12Device5> d5;
      if (FAILED(app->be->device()->QueryInterface(IID_PPV_ARGS(&d5)))) { rep.add("SKIP", label, "ID3D12Device5::RemoveDevice is not available"); return; }
      d5->RemoveDevice();
      const auto t0 = Clock::now();
      int threw = 0, frames = 0;
      std::string first;
      for (int i = 0; i < 20 && std::chrono::duration<double>(Clock::now() - t0).count() < 20.0; ++i) {
        try {
          if (app->acquire()) app->render(sc->world, sc->camera, sc->opt);
          ++frames;
        } catch (const std::exception& e) {
          if (!threw) first = e.what();
          ++threw;
        }
      }
      const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
      app.reset();  // teardown after removal must not crash
      rep.add(threw > 0 && secs < 20.0 ? "PASS" : "FAIL", label,
              fmt("after RemoveDevice: %d of 20 frames raised an error within %.2f s (first: \"%s\"); teardown survived. The engine does not recover from a lost device: it stops with this error.",
                  threw, secs, first.c_str()));
    } catch (const std::exception& e) {
      rep.add("PASS", label, std::string("removal surfaced as an exception: ") + e.what());
    }
  }
};
#endif

template <class Api>
bool run_api(Report& rep, const Options& opt) {
  const std::string api = Api::name();
  std::string adapter, err;
  {  // device + the adapter's name, and a verdict on how much the run means
    auto sc = make_scene("demo");
    std::vector<uint8_t> px;
    uint32_t w, h;
    if (!render_scene<typename Api::App>(*sc, 64, 64, false, false, px, w, h, nullptr, &adapter, &err)) {
      rep.add("SKIP", api, "no usable device: " + err);
      return false;
    }
  }
  rep.add("INFO", api + " adapter", adapter + (is_software(adapter) ? "  (SOFTWARE RASTERISER: this run validates the tool, not a GPU)" : ""));
  check_render<typename Api::App>(rep, opt, api);
  check_ui<typename Api::App>(rep, opt, api, false);
  check_ui<typename Api::App>(rep, opt, api, true);
  check_ui_world<typename Api::App>(rep, opt, api);
  check_terrain<typename Api::App>(rep, opt, api);
  Api::async_compute(rep, opt);
  check_perf<typename Api::App>(rep, opt, api);
  if (opt.window) check_resize<typename Api::App>(rep, opt, api);
  else rep.add("SKIP", api + " window resize/minimise stress", "--no-window");
  Api::device_lost(rep, opt);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--api" && i + 1 < argc) opt.api = argv[++i];
    else if (a == "--report" && i + 1 < argc) opt.report = argv[++i];
    else if (a == "--golden" && i + 1 < argc) opt.golden = argv[++i];
    else if (a == "--quick") opt.quick = true;
    else if (a == "--no-window") opt.window = false;
    else if (a == "--report-only") opt.report_only = true;
    else if (a == "--update-golden") opt.update_golden = true;
    else { std::fprintf(stderr, "unknown argument %s (see the header of tools/hwcheck/main.cpp)\n", a.c_str()); return 1; }
  }
  Report rep;
  bool ran = false;
#ifdef IGNIS_WITH_VULKAN_BACKEND
  if (opt.api == "all" || opt.api == "vulkan") ran |= run_api<VkApi>(rep, opt);
#endif
#ifdef IGNIS_WITH_D3D12_BACKEND
  if (opt.api == "all" || opt.api == "d3d12") ran |= run_api<D3Api>(rep, opt);
#endif
  size_t pass = 0, warn = 0, fail = 0, skip = 0;
  for (const Row& r : rep.rows) {
    pass += r.status == "PASS";
    warn += r.status == "WARN";
    fail += r.status == "FAIL";
    skip += r.status == "SKIP";
  }
  std::ostringstream out;
  out << "# Ignis hardware check\n\n";
  for (const Row& r : rep.rows) out << "[" << r.status << "] " << r.name << ": " << r.detail << "\n";
  for (const std::string& n : rep.notes) out << "note: " << n << "\n";
  out << "\n" << pass << " pass, " << warn << " warn, " << fail << " fail, " << skip << " skip\n";
  std::printf("\n%zu pass, %zu warn, %zu fail, %zu skip\n", pass, warn, fail, skip);
  std::ofstream f(opt.report);
  if (f) { f << out.str(); std::printf("report written to %s\n", opt.report.c_str()); }
  if (!ran) return 77;
  return rep.failed ? 1 : 0;
}
