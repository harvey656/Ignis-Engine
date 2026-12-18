// Hardening for the JSON content formats: scenes (every component the runtime registers, then the systems that build from them: terrain, voxels, water,
// scatter, wind, nav, AI, transforms), `.ui` assets (built and laid out), `.vfx`, `.sound`, AI documents, prefabs and project manifests. Each sample file
// is mutated as text (bytes, structure) and as a JSON tree (values swapped for extreme numbers, NaN, wrong types, empty or huge containers), then loaded.
// Errors must come back as errors, never as crashes, hangs or runaway allocations. Deterministic; run it under ASan/UBSan for the real value.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "ai/ai.h"
#include "ai/ai_scene.h"
#include "audio/audio_scene.h"
#include "brush/brush_scene.h"
#include "brush/bsp.h"
#include "audio/sound.h"
#include "check.h"
#include "nav/nav_scene.h"
#include "net/replication.h"
#include "physics/physics.h"
#include "sky/sky.h"
#include "render/scene_assets.h"
#include "scene/prefab_spawn.h"
#include "scene/project_manifest.h"
#include "scene/scene.h"
#include "scene/transform.h"
#include "terrain/scatter.h"
#include "terrain/terrain_scene.h"
#include "terrain/voxel.h"
#include "terrain/water.h"
#include "terrain/wind.h"
#include "ui/draw.h"
#include "ui/ui_asset.h"
#include "ui/ui_scene.h"
#include "vfx/vfx.h"
#include "vfx/vfx_scene.h"

using namespace ignis;
namespace fs = std::filesystem;

namespace {

std::string read_text(const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }

int g_iter = 40;   // per sample file and kind of mutation; CI-sized. Longer local runs: IGNIS_FUZZ_ITER=500 (IGNIS_FUZZ_ONLY=name, IGNIS_FUZZ_SLOW_MS, IGNIS_FUZZ_DUMP, IGNIS_FUZZ_REPLAY help with what they find)

// ---- text mutations: bytes, and edits that keep it nearly JSON ----
std::string mutate_text(const std::string& src, std::mt19937& rng) {
  std::string s = src;
  auto r = [&](size_t n) { return n ? size_t(rng() % n) : size_t(0); };
  const char* tokens[] = {"{", "}", "[", "]", ",", ":", "\"", "null", "true", "-1", "1e308", "-1e308", "4294967296", "0", "\\u0000", "\\ud800", "1e-320", "99999999999"};
  for (int k = 0, n = 1 + int(rng() % 3); k < n; ++k) {
    switch (rng() % 6) {
      case 0: if (!s.empty()) s[r(s.size())] ^= char(1u << (rng() % 8)); break;
      case 1: s.resize(r(s.size() + 1)); break;
      case 2: if (!s.empty()) { const size_t a = r(s.size()); s.erase(a, r(std::min<size_t>(40, s.size() - a) + 1)); } break;
      case 3: s.insert(r(s.size() + 1), tokens[rng() % (sizeof tokens / sizeof *tokens)]); break;
      case 4: if (!s.empty()) { const size_t a = r(s.size()), n = r(std::min<size_t>(80, s.size() - a) + 1); s.insert(r(s.size() + 1), s.substr(a, n)); } break;
      default: {   // a number in the text replaced by an extreme one
        const size_t at = s.find_first_of("0123456789", r(s.size()));
        if (at == std::string::npos) break;
        size_t end = at;
        while (end < s.size() && (std::isdigit(uint8_t(s[end])) || s[end] == '.' || s[end] == 'e' || s[end] == '-')) ++end;
        s.replace(at, end - at, tokens[9 + rng() % 9]);
      }
    }
  }
  return s;
}

// ---- tree mutations: what a hand-edited or generated file could contain ----
json::Value extreme(std::mt19937& rng) {
  const double nums[] = {0, -1, -0.0, 0.5, 1, 3, 255, 256, 65535, 65536, 1e5, 1e6, 1e9, 4294967295.0, 4294967296.0, -2147483649.0, 1e18, 1e300, -1e300,
                         std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::denorm_min()};
  switch (rng() % 8) {
    case 0: return json::Value();
    case 1: return json::Value(bool(rng() & 1));
    case 2: return json::Value(std::string(rng() % 3 ? "" : "../../../../etc/passwd"));
    case 3: return json::Value(std::string(size_t(rng() % 4000), 'x'));
    case 4: return json::Value::array();
    case 5: return json::Value::object();
    case 6: { json::Value a = json::Value::array(); for (int i = int(rng() % 40); i; --i) a.push(json::Value(nums[rng() % (sizeof nums / sizeof *nums)])); return a; }
    default: return json::Value(nums[rng() % (sizeof nums / sizeof *nums)]);
  }
}

void collect(json::Value& v, std::vector<json::Value*>& out) {
  out.push_back(&v);
  if (v.is_array()) for (auto& c : v.as_array()) collect(c, out);
  else if (v.is_object()) for (auto& [k, c] : v.as_object()) collect(c, out);
}

json::Value mutate_tree(const json::Value& src, std::mt19937& rng) {
  json::Value doc = src;
  for (int k = 0, n = 1 + int(rng() % 4); k < n; ++k) {
    std::vector<json::Value*> all;
    collect(doc, all);
    if (rng() % 2) {   // half the time a number stays a number (the loaders accept it, and the systems get to build from it)
      std::vector<json::Value*> nums;
      for (auto* v : all) if (v->is_number()) nums.push_back(v);
      if (!nums.empty()) {
        json::Value x;
        do x = extreme(rng); while (!x.is_number());
        *nums[rng() % nums.size()] = x;
        continue;
      }
    }
    json::Value& v = *all[rng() % all.size()];
    switch (rng() % 6) {
      case 0: case 1: case 2: v = extreme(rng); break;
      case 3: if (v.is_number()) v = json::Value(v.as_number() * (rng() % 2 ? 1e6 : -1.0)); else v = extreme(rng); break;
      case 4:   // drop an element
        if (v.is_array() && !v.as_array().empty()) { auto& a = v.as_array(); a.erase(a.begin() + long(rng() % a.size())); }
        else if (v.is_object() && !v.as_object().empty()) { auto& o = v.as_object(); o.erase(o.begin() + long(rng() % o.size())); }
        break;
      default:  // repeat elements (and duplicate keys)
        if (v.is_array() && !v.as_array().empty()) { auto& a = v.as_array(); for (int i = int(rng() % 50); i; --i) { json::Value c = a[rng() % a.size()]; a.push_back(std::move(c)); } }
        else if (v.is_object() && !v.as_object().empty()) { auto& o = v.as_object(); auto c = o[rng() % o.size()]; o.push_back(std::move(c)); }
        break;
    }
  }
  return doc;
}

// Runs `load` on mutated variants of `text`; `load` returns true when the input was accepted. Every input must finish quickly.
struct Tally { int accepted = 0, rejected = 0; double worst_ms = 0; };
Tally fuzz(const std::string& name, const std::string& text, const std::function<bool(const json::Value&)>& load, uint32_t seed) {
  std::mt19937 rng(seed);
  Tally t;
  if (const char* only = std::getenv("IGNIS_FUZZ_ONLY"); only && name.find(only) == std::string::npos) return t;
  json::Value base;
  try { base = json::Value::parse(text); } catch (const std::exception& e) { std::fprintf(stderr, "%s: the sample does not parse: %s\n", name.c_str(), e.what()); CHECK(false); }
  CHECK(load(base));   // the unmodified sample loads
  auto run = [&](const std::function<json::Value()>& make) {
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    json::Value doc;
    try {
      doc = make();
      if (const char* dump = std::getenv("IGNIS_FUZZ_DUMP")) { std::ofstream(dump, std::ios::trunc) << name << "\n" << doc.dump(); }   // the input a crash happened on
      ok = load(doc);
    } catch (const std::exception&) { ok = false; }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (const char* slow = std::getenv("IGNIS_FUZZ_SLOW_MS"); slow && ms > std::atof(slow)) {   // keep slow inputs for a look (replay with IGNIS_FUZZ_REPLAY)
      static int n = 0;
      const std::string f = "fuzz_json_slow_" + std::to_string(n++) + ".json";
      std::ofstream(f, std::ios::trunc) << name << "\n" << doc.dump();
      std::printf("  slow input (%.0f ms) written to %s\n", ms, f.c_str());
    }
    t.worst_ms = std::max(t.worst_ms, ms);
    (ok ? t.accepted : t.rejected)++;
  };
  for (int i = 0; i < g_iter; ++i) {
    run([&] { return json::Value::parse(mutate_text(text, rng)); });
    run([&] { return mutate_tree(base, rng); });
  }
  std::printf("  %-48s %4d accepted, %4d rejected, slowest %.0f ms\n", name.c_str(), t.accepted, t.rejected, t.worst_ms);
  std::fflush(stdout);
  return t;
}

std::vector<fs::path> sample_files(const std::vector<std::string>& exts) {
  std::vector<fs::path> out;
  for (auto& e : fs::recursive_directory_iterator(IGNIS_SAMPLES)) {
    if (!e.is_regular_file()) continue;
    const std::string ext = e.path().extension().string(), fname = e.path().filename().string();
    for (auto& x : exts) if (ext == x || fname == x) out.push_back(e.path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

// Big worlds (the Open World sample: a 1025^2 terrain, a quarter of a million scatter candidates) are shrunk before fuzzing: the mutations test the
// parsing and the systems' handling of every field, not their speed on a full-size world (which would take hours under the sanitizers).
json::Value* find_mut(json::Value* o, const char* key) {
  return (o && o->is_object()) ? const_cast<json::Value*>(static_cast<const json::Value*>(o)->find(key)) : nullptr;
}
std::string shrink_scene(const std::string& text) {
  json::Value doc = json::Value::parse(text);
  json::Value* ents = find_mut(&doc, "entities");
  if (!ents || !ents->is_array()) return text;
  auto clamp = [](json::Value* o, const char* key, double most) {
    if (json::Value* v = find_mut(o, key); v && v->is_number() && v->as_number() > most) *v = json::Value(most);
  };
  for (json::Value& e : ents->as_array()) {
    json::Value* c = find_mut(&e, "components");
    if (!c || !c->is_object()) continue;
    json::Value* t = find_mut(c, "Terrain");
    clamp(t, "samples_x", 257); clamp(t, "samples_z", 257); clamp(t, "texture_size", 1024);
    clamp(find_mut(c, "Scatter"), "count", 6000);
  }
  return doc.dump();
}

// A scene loaded the way ignis_run loads it, then built by the systems for two frames.
bool load_scene(const json::Value& doc, const std::string& base_dir) {
  World world;
  SceneSchema schema;
  register_core_components(world, schema);
  terrain::register_terrain_components(world, schema);
  terrain::register_voxel_components(world, schema);
  terrain::register_water_components(world, schema);
  terrain::register_scatter_components(world, schema);
  terrain::register_wind_components(world, schema);
  sky::register_sky_components(world, schema);   // parsed only: the system builds tables (slow) and is tested in test_sky
  nav::NavSystem nav_sys(nav::register_nav_components(world, schema));
  ai::AISystem ai_sys(ai::register_ai_components(world, schema));
  ai_sys.set_base_dir(base_dir);
  ui::register_ui_components(world, schema);
  vfx::register_vfx_components(world, schema);
  audio::register_audio_components(world, schema);
  net::register_net_components(world, schema);
  brush::register_brush_components(world, schema);
  RenderSettings rs;
  scene_from_json(world, schema, doc, &rs);   // throws on a bad scene
  SceneAssets assets;
  PhysicsWorld physics;
  terrain::TerrainSystem terrain_sys;
  terrain::VoxelSystem voxel_sys;
  terrain::WaterSystem water_sys;
  terrain::ScatterSystem scatter_sys;
  terrain::WindSystem wind_sys;
  brush::BrushSystem brush_sys;
  for (int f = 0; f < 2; ++f) {
    propagate_transforms(world);
    terrain_sys.update(world, assets, terrain::TerrainView{}, &physics);
    voxel_sys.update(world, assets, &physics);
    water_sys.update(world, assets, &terrain_sys, 1.f / 60);
    scatter_sys.update(world, assets, &terrain_sys, 1.f / 60);
    wind_sys.update(world, &terrain_sys, 1.f / 60);
    ai_sys.update(world, 1.f / 60, ai::AIInputs{&nav_sys, &physics});
    nav_sys.update(world, 1.f / 60, nav::NavInputs{&terrain_sys, &physics, &assets});
    brush_sys.update(world, assets, &physics);
  }
  brush::BspTree bsp;   // what ignis_run builds for the PVS
  brush::build_world_bsp(world, &bsp);
  return true;
}

}  // namespace

int main() {
  if (const char* it = std::getenv("IGNIS_FUZZ_ITER")) g_iter = std::max(1, std::atoi(it));
  if (const char* replay = std::getenv("IGNIS_FUZZ_REPLAY")) {   // a scene case written by IGNIS_FUZZ_DUMP (first line: its name), run alone
    std::string text = read_text(replay);
    text.erase(0, text.find('\n') + 1);
    bool ok = false;
    try { ok = load_scene(json::Value::parse(text), std::string(IGNIS_SAMPLES) + "/assets"); } catch (const std::exception& e) { std::printf("replay: %s\n", e.what()); }
    std::printf("replay: %s\n", ok ? "accepted" : "rejected");
    return 0;
  }

  // ---- the parser itself: deep nesting, long strings, garbage ----
  {
    for (const std::string& t : {std::string(100000, '['), std::string(100000, '{'), "[" + std::string(50000, '"'), std::string("{\"a\":") + std::string(3000, '[')}) {
      try { json::Value::parse(t); CHECK(false); } catch (const json::ParseError&) {}
    }
    std::mt19937 rng(7);
    for (int i = 0; i < 20000; ++i) {
      std::string s(rng() % 64, ' ');
      for (auto& c : s) c = "{}[]\",:0123456789.eE-+truefalsnul\\u \n"[rng() % 37];
      try { json::Value v = json::Value::parse(s); (void)v.dump(); } catch (const json::ParseError&) {}
    }
    std::puts("  parser: deep nesting refused, 20000 random token strings");
  }

  // ---- scenes: loaded into a world with every component the runtime registers, then built by the systems ----
  for (auto& path : sample_files({".json"})) {
    std::string text = read_text(path);
    if (text.find("\"entities\"") == std::string::npos) continue;   // graph and net settings files are not scenes
    text = shrink_scene(text);
    const std::string base_dir = path.parent_path().string();
    fuzz(fs::relative(path, IGNIS_SAMPLES).string(), text, [&](const json::Value& doc) { return load_scene(doc, base_dir); }, 11);
  }

  // ---- .ui assets: built with their theme, laid out and drawn ----
  {
    std::string err;
    auto regular = ui::Font::from_file(std::string(IGNIS_SAMPLES) + "/assets/fonts/DejaVuSans.ttf", &err);
    CHECK(regular);
    for (auto& path : sample_files({".ui"})) {
      fuzz(fs::relative(path, IGNIS_SAMPLES).string(), read_text(path), [&](const json::Value& doc) {
        ui::Context ctx(ui::Theme::dark(regular, regular));
        ui::UiAssetEnv env;
        env.regular = env.bold = regular;
        ui::UiDocument out;
        std::string e;
        if (!ui::apply_ui_theme(ctx, doc, env, &e)) return false;
        if (!ui::build_ui(ctx, 0, doc, env, &out, &e)) return false;
        ui::GlyphAtlas atlas;
        ui::UiFrame frame;
        for (const float wh : {1280.f, 17.f}) {
          ctx.tree.layout(wh, wh * 0.5625f);
          ui::build_draw(ctx.tree, atlas, 1.f, &frame);
        }
        return true;
      }, 21);
    }
  }

  // ---- effects, sounds, AI documents, project manifests ----
  for (auto& path : sample_files({".vfx"}))
    fuzz(fs::relative(path, IGNIS_SAMPLES).string(), read_text(path), [](const json::Value& doc) { vfx::EffectDef d = vfx::effect_from_json(doc); (void)d; return true; }, 31);
  for (auto& path : sample_files({".sound"}))
    fuzz(fs::relative(path, IGNIS_SAMPLES).string(), read_text(path), [](const json::Value& doc) { audio::SoundDef d = audio::sound_from_json(doc); (void)d; return true; }, 41);
  for (auto& path : sample_files({".ignisai"}))
    fuzz(fs::relative(path, IGNIS_SAMPLES).string(), read_text(path), [](const json::Value& doc) { ai::Document d; std::string e; return d.load(doc, &e); }, 51);
  for (auto& path : sample_files({".ignisproject"}))
    fuzz(fs::relative(path, IGNIS_SAMPLES).string(), read_text(path), [](const json::Value& doc) {
      ProjectManifest m; std::string e; return parse_project_manifest(doc.dump(), &m, &e); }, 61);

  // ---- prefabs (as the editor writes them: components as hex bytes, entity fields as prefab ids) ----
  {
    World w0;
    SceneSchema s0;
    register_core_components(w0, s0);
    auto hex = [&](const char* comp, const void* data) {
      const ComponentId c = s0.find(comp);
      CHECK(c != kInvalidComponent);
      std::string h;
      for (size_t i = 0; i < w0.info(c).size; ++i) { char b[3]; std::snprintf(b, 3, "%02x", unsigned(static_cast<const uint8_t*>(data)[i])); h += b; }
      return h;
    };
    Transform t;
    MeshRenderer mr;
    Light light;
    std::string text = "{\"format\": \"ignis-prefab\", \"entities\": [";
    for (int i = 1; i <= 4; ++i) {
      text += std::string(i > 1 ? "," : "") + "{\"pid\": " + std::to_string(i) + (i > 1 ? ", \"parent\": " + std::to_string(i / 2) : std::string()) +
              ", \"mesh_name\": \"m" + std::to_string(i) + "\", \"components\": {\"Transform\": \"" + hex("Transform", &t) + "\", \"MeshRenderer\": \"" +
              hex("MeshRenderer", &mr) + "\"" + (i == 3 ? ", \"Light\": \"" + hex("Light", &light) + "\"" : std::string()) + "}}";
    }
    text += "]}";
    fuzz("generated prefab", text, [](const json::Value& doc) {
      World world;
      SceneSchema schema;
      const CoreComponents core = register_core_components(world, schema);
      std::vector<Entity> made;
      std::string e;
      PrefabSpawnOptions opt;
      opt.material_count = 2;
      opt.meshes = [](uint32_t builtin, const std::string&) { return builtin; };
      if (!spawn_prefab_text(world, schema, core, doc.dump(), opt, &made, &e)) return false;
      propagate_transforms(world);
      return true;
    }, 71);
  }

  std::puts("test_fuzz_json: ok");
  return 0;
}
