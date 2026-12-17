// Cooked models and the asset cache (asset/asset_cache.h): round trips, cache hits and staleness, pruning, the packaged-game manifest, damaged
// files.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>

#include "asset/asset_cache.h"
#include "asset/import_settings.h"
#include "asset/scene_assets_gltf.h"
#include "render/scene_assets.h"

using namespace ignis;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

const std::string kSamples = IGNIS_SAMPLE_ASSETS;

// What the renderer would get: the appended SceneAssets.
SceneAssets appended(const gltf::Asset& a) {
  SceneAssets s;
  append_gltf(s, a);
  return s;
}

bool same_assets(const SceneAssets& a, const SceneAssets& b) {
  if (a.meshes.size() != b.meshes.size() || a.materials.size() != b.materials.size() || a.textures.size() != b.textures.size()) return false;
  for (size_t i = 0; i < a.meshes.size(); ++i) {
    const MeshData &x = a.meshes[i], &y = b.meshes[i];
    if (x.indices != y.indices || x.vertices.size() != y.vertices.size() || x.lods.size() != y.lods.size() || x.uv1 != y.uv1) return false;
    for (size_t v = 0; v < x.vertices.size(); ++v)
      if (std::memcmp(&x.vertices[v], &y.vertices[v], sizeof(Vertex)) != 0) return false;
  }
  for (size_t i = 0; i < a.textures.size(); ++i) {
    const TextureData &x = a.textures[i], &y = b.textures[i];
    if (x.width != y.width || x.height != y.height || x.format != y.format || x.srgb != y.srgb || x.mips != y.mips) return false;
  }
  for (size_t i = 0; i < a.materials.size(); ++i)
    if (a.materials[i].texture != b.materials[i].texture || a.materials[i].normal_texture != b.materials[i].normal_texture) return false;
  return true;
}

void write_text(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }
std::string read_text(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }

void test_round_trip() {
  for (const char* name : {"import/crate_bc.obj", "import/tentacle.fbx", "import/lod_sphere.obj", "morph_sheet.gltf", "checker_cubes.gltf"}) {
    const std::string path = kSamples + "/" + name;
    ImportSettings s;
    std::string err;
    load_import_settings(path, &s, &err);
    CookedModel m;
    m.asset = cook_model(path, s);
    m.settings_json = import_settings_to_json(s);
    m.engine_version = "test";
    m.dependencies = stamp_dependencies(m.asset.files_read);
    CHECK(!m.dependencies.empty() && m.dependencies[0].path == path);
    for (const gltf::Image& im : m.asset.images) CHECK(im.data.empty());   // encoded images dropped
    const std::vector<uint8_t> bytes = write_cooked_model(m);
    CookedModel back;
    CHECK(read_cooked_model(bytes.data(), bytes.size(), &back, &err));
    CHECK(back.settings_json == m.settings_json && back.engine_version == "test" && back.dependencies.size() == m.dependencies.size());
    CHECK(back.asset.nodes.size() == m.asset.nodes.size() && back.asset.animations.size() == m.asset.animations.size() &&
          back.asset.skins.size() == m.asset.skins.size() && back.asset.prepared_textures.size() == m.asset.prepared_textures.size());
    // the cooked asset appends to exactly what loading the source does
    gltf::Asset src = load_model(path);
    CHECK(same_assets(appended(back.asset), appended(src)));
    CHECK(write_cooked_model(back) == bytes);   // stable
    std::printf("  %s: %zu bytes cooked, %zu textures, %zu deps\n", name, bytes.size(), back.asset.prepared_textures.size(), back.dependencies.size());
  }
  // OBJ dependencies include the material library and the textures
  const gltf::Asset crate = cook_model(kSamples + "/import/crate_bc.obj", ImportSettings{});
  auto has = [&](const char* f) { return std::any_of(crate.files_read.begin(), crate.files_read.end(), [&](const std::string& p) { return p.find(f) != std::string::npos; }); };
  CHECK(has("crate_bc.mtl") && has("crate_wood.png") && has("crate_normal.png"));
}

void test_damaged() {
  CookedModel m;
  m.asset = cook_model(kSamples + "/import/crate_bc.obj", ImportSettings{});
  m.dependencies = stamp_dependencies(m.asset.files_read);
  const std::vector<uint8_t> good = write_cooked_model(m);
  CookedModel out;
  std::string err;
  size_t rejected = 0;
  for (size_t n = 0; n < good.size(); n += std::max<size_t>(1, good.size() / 997)) {   // every truncation fails cleanly
    rejected += read_cooked_model(good.data(), n, &out, &err) ? 0 : 1;
  }
  CHECK(rejected > 0);
  CHECK(!read_cooked_model(good.data(), good.size() - 1, &out, &err));
  std::mt19937 rng(7);
  int ok = 0;
  for (int i = 0; i < 400; ++i) {   // flipped bytes: never a crash; the checksum catches payload damage
    std::vector<uint8_t> b = good;
    const int flips = 1 + int(rng() % 4);
    for (int f = 0; f < flips; ++f) b[rng() % b.size()] ^= uint8_t(1u << (rng() % 8));
    ok += read_cooked_model(b.data(), b.size(), &out, &err) ? 1 : 0;
  }
  std::printf("  damaged: %zu truncations rejected, %d of 400 flipped files still read (header strings only)\n", rejected, ok);
  // a payload that passes the checksum but breaks an index is refused by validation
  CookedModel bad = m;
  bad.asset.meshes[0].primitives[0].indices[0] = 1u << 30;
  const std::vector<uint8_t> bb = write_cooked_model(bad);
  CHECK(!read_cooked_model(bb.data(), bb.size(), &out, &err) && err.find("index") != std::string::npos);
  bad = m;
  bad.asset.nodes.push_back(gltf::Node{});
  bad.asset.nodes.back().parent = int(bad.asset.nodes.size()) - 1;   // its own parent
  const std::vector<uint8_t> bc = write_cooked_model(bad);
  CHECK(!read_cooked_model(bc.data(), bc.size(), &out, &err));
  bad = m;
  if (!bad.asset.prepared_textures.empty()) bad.asset.prepared_textures[0].mips[0].pop_back();
  const std::vector<uint8_t> bt = write_cooked_model(bad);
  CHECK(!read_cooked_model(bt.data(), bt.size(), &out, &err));
}

void test_cache(const fs::path& tmp) {
  const fs::path src = tmp / "src", cache = tmp / "cache";
  fs::create_directories(src);
  for (const char* f : {"crate.obj", "crate.mtl", "crate_wood.png"}) fs::copy_file(kSamples + "/import/" + f, src / f, fs::copy_options::overwrite_existing);
  const std::string model = (src / "crate.obj").string();
  set_asset_cache_dir(cache.string());
  reset_asset_cache_stats();
  const SceneAssets first = appended(load_model(model));
  CHECK(asset_cache_stats().cooked == 1 && asset_cache_stats().hits == 0);
  size_t files = 0;
  CHECK(asset_cache_size(&files) > 0 && files == 1);
  const SceneAssets second = appended(load_model(model));
  CHECK(asset_cache_stats().hits == 1 && asset_cache_stats().cooked == 1);
  CHECK(same_assets(first, second));
  // touched but unchanged: still a hit
  fs::last_write_time(src / "crate_wood.png", fs::file_time_type::clock::now() + std::chrono::seconds(5));
  load_model(model);
  CHECK(asset_cache_stats().hits == 2 && asset_cache_stats().stale == 0);
  // a dependency's content changed: cooked again
  std::string mtl = read_text(src / "crate.mtl");
  const size_t at = mtl.find("Kd 0.35 0.37 0.4");
  CHECK(at != std::string::npos);
  mtl.replace(at, 16, "Kd 0.90 0.10 0.1");
  write_text(src / "crate.mtl", mtl);
  const gltf::Asset changed = load_model(model);
  CHECK(asset_cache_stats().stale == 1 && asset_cache_stats().cooked == 2);
  CHECK(std::any_of(changed.materials.begin(), changed.materials.end(), [](const gltf::Material& m) { return m.base_color[0] > 0.85f; }));
  // other settings: another cache file
  ImportSettings s;
  s.texture_compression = ImportSettings::Compression::Fast;
  std::string err;
  CHECK(save_import_settings(model, s, &err));
  ImportSettings used;
  const SceneAssets fast = appended(load_model(model, &used));
  CHECK(used == s && asset_cache_stats().cooked == 3);
  CHECK(!fast.textures.empty() && fast.textures[0].format == TextureFormat::BC1);
  CHECK(asset_cache_size(&files) > 0 && files == 2);
  load_model(model, &used);
  CHECK(asset_cache_stats().hits == 3);
  // a damaged cache file is made again
  const std::string cf = asset_cache_file(model, import_settings_to_json(s));
  CHECK(fs::exists(cf));
  std::string bytes = read_text(cf);
  bytes.resize(bytes.size() / 2);
  write_text(cf, bytes);
  load_model(model);
  CHECK(asset_cache_stats().stale == 2 && asset_cache_stats().cooked == 4);
  // pruning keeps the most recent
  CHECK(prune_asset_cache(1) >= 1);
  CHECK(asset_cache_size(&files) == 0 || files <= 1);
  load_model(model);
  CHECK(clear_asset_cache() >= 1 && asset_cache_size() == 0);
  // without a cache folder nothing is written
  set_asset_cache_dir("");
  reset_asset_cache_stats();
  load_model(model);
  CHECK(asset_cache_stats().cooked == 0 && asset_cache_stats().hits == 0);
  CHECK(asset_cache_file(model, "{}").empty());
}

void test_manifest(const fs::path& tmp) {
  const fs::path game = tmp / "game";
  fs::create_directories(game / "assets" / "models");
  fs::create_directories(game / "cooked");
  for (const char* f : {"crate_bc.obj", "crate_bc.mtl", "crate_wood.png", "crate_normal.png", "crate_bc.obj.import.json"})
    fs::copy_file(kSamples + "/import/" + f, game / "assets" / "models" / f, fs::copy_options::overwrite_existing);
  const std::string model = (game / "assets" / "models" / "crate_bc.obj").string();
  ImportSettings s;
  load_import_settings(model, &s);
  CHECK(s.texture_compression == ImportSettings::Compression::High);
  const SceneAssets want = appended(load_model(model));
  CookedModel m;
  m.asset = cook_model(model, s);
  m.settings_json = import_settings_to_json(s);
  CHECK(write_cooked_model_file((game / "cooked" / "crate.icm").string(), m));
  write_text(game / "cooked" / "manifest.json", R"({"format": "ignis-cooked", "version": 1, "models": {"assets/models/crate_bc.obj": "crate.icm", "bad": "../x.icm"}})");
  // the sources go, as in a package
  for (const char* f : {"crate_bc.obj", "crate_bc.mtl", "crate_wood.png", "crate_normal.png", "crate_bc.obj.import.json"}) fs::remove(game / "assets" / "models" / f);
  std::string err;
  CHECK(set_cooked_manifest((game / "cooked" / "manifest.json").string(), game.string(), &err));
  CHECK(manifest_cooked_file(model) == (game / "cooked" / "crate.icm").string());
  CHECK(manifest_cooked_file((game / "assets" / "models" / ".." / "models" / "crate_bc.obj").string()) == manifest_cooked_file(model));
  CHECK(manifest_cooked_file((game / "bad").string()).empty());
  reset_asset_cache_stats();
  ImportSettings used;
  const SceneAssets got = appended(load_model(model, &used));
  CHECK(asset_cache_stats().manifest_hits == 1);
  CHECK(used == s);   // the settings come from the cooked file: the sidecar is gone
  CHECK(same_assets(got, want));
  // relative paths against the root, as ignis_run (whose working folder is the project) passes them
  const fs::path cwd = fs::current_path();
  fs::current_path(game);
  CHECK(set_cooked_manifest("cooked/manifest.json", "", &err));
  CHECK(!manifest_cooked_file("assets/models/crate_bc.obj").empty());
  CHECK(appended(load_model("assets/models/crate_bc.obj")).textures.size() == want.textures.size());
  fs::current_path(cwd);
  CHECK(!set_cooked_manifest((tmp / "missing.json").string(), "", &err) && !err.empty());
  write_text(tmp / "wrong.json", R"({"format": "something"})");
  CHECK(!set_cooked_manifest((tmp / "wrong.json").string(), "", &err));
  CHECK(set_cooked_manifest(""));
  CHECK(manifest_cooked_file(model).empty());
  bool threw = false;
  try { load_model(model); } catch (const std::exception&) { threw = true; }
  CHECK(threw);   // no manifest and no source
}

}  // namespace

int main() {
  const fs::path tmp = fs::canonical(fs::temp_directory_path()) / ("ignis_asset_cache_test_" + std::to_string(std::random_device{}()));
  fs::create_directories(tmp);
  test_round_trip();
  test_damaged();
  test_cache(tmp);
  test_manifest(tmp);
  std::error_code ec;
  fs::remove_all(tmp, ec);
  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("asset_cache: all passed\n");
  return 0;
}
