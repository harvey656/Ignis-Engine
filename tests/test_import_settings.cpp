// Import settings (engine/asset/import_settings.h) and reimporting in the editor document (Document::reimport, docs/IMPORTING.md).
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "asset/import_settings.h"
#include "editor/document.h"

using namespace ignis;
using namespace ignis::editor;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

const std::string kCubes = std::string(IGNIS_SAMPLE_ASSETS) + "/checker_cubes.gltf";
const std::string kWave = std::string(IGNIS_SAMPLE_ASSETS) + "/wave_column.gltf";

float extent(const gltf::Asset& a, int axis) {
  float lo = 1e30f, hi = -1e30f;
  for (const auto& m : a.meshes)
    for (const auto& p : m.primitives)
      for (size_t i = 0; i + 2 < p.positions.size(); i += 3) {
        lo = std::min(lo, p.positions[i + size_t(axis)]);
        hi = std::max(hi, p.positions[i + size_t(axis)]);
      }
  return hi - lo;
}
size_t vertex_count(const gltf::Asset& a) {
  size_t n = 0;
  for (const auto& m : a.meshes)
    for (const auto& p : m.primitives) n += p.positions.size() / 3;
  return n;
}
std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
void write_file(const fs::path& p, const std::string& s) {
  std::ofstream f(p, std::ios::binary);
  f << s;
}

}  // namespace

int main() {
  const fs::path tmp = fs::temp_directory_path() / "ignis_import_settings_test";
  fs::remove_all(tmp);
  fs::create_directories(tmp);

  // ---- JSON ----
  {
    ImportSettings s;
    CHECK(s.is_default());
    s.scale = 0.01f;
    s.up_axis = ImportSettings::Up::Z;
    s.flip_v = true;
    s.normals = ImportSettings::Normals::Flat;
    s.materials = false;
    s.animations = false;
    s.cameras_lights = false;
    ImportSettings r;
    std::string err;
    CHECK(import_settings_from_json(import_settings_to_json(s), &r, &err));
    CHECK(r == s);
    CHECK(!r.is_default());
    // missing keys keep their defaults
    CHECK(import_settings_from_json(R"({"format":"ignis-import","version":1,"scale":2})", &r, &err));
    CHECK(r.scale == 2.f && r.up_axis == ImportSettings::Up::Y && r.materials);
    // malformed: an error, and the defaults
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"scale":"big"})", &r, &err));
    CHECK(!err.empty());
    CHECK(!import_settings_from_json("not json", &r, &err));
    CHECK(import_settings_path("a/b.glb") == "a/b.glb.import.json");
  }

  // ---- applying them ----
  {
    const gltf::Asset base = gltf::load_file(kCubes);
    const float h = extent(base, 1);
    CHECK(h > 0.f);

    gltf::Asset a = base;
    ImportSettings s;
    s.scale = 2.f;
    apply_import_settings(a, s);
    CHECK(std::fabs(extent(a, 1) - 2.f * h) < 1e-4f);
    for (size_t i = 0; i < a.nodes.size(); ++i)
      for (int k = 0; k < 3; ++k) CHECK(std::fabs(a.nodes[i].translation[k] - 2.f * base.nodes[i].translation[k]) < 1e-5f);

    a = base;
    s = {};
    s.up_axis = ImportSettings::Up::Z;   // the roots turn -90 degrees about X: +Z becomes +Y
    apply_import_settings(a, s);
    bool any_root = false;
    for (const auto& n : a.nodes)
      if (n.parent < 0) {
        any_root = true;
        CHECK(std::fabs(n.rotation[0] + std::sqrt(0.5f)) < 1e-4f || std::fabs(std::fabs(n.rotation[3]) - 1.f) > 1e-4f);
      }
    CHECK(any_root);
    CHECK(vertex_count(a) == vertex_count(base));   // geometry untouched: the turn is on the nodes

    a = base;
    s = {};
    s.flip_v = true;
    apply_import_settings(a, s);
    const auto& p0 = base.meshes[0].primitives[0];
    const auto& p1 = a.meshes[0].primitives[0];
    CHECK(!p0.uv0.empty() && p0.uv0.size() == p1.uv0.size());
    if (!p0.uv0.empty()) CHECK(std::fabs(p1.uv0[1] - (1.f - p0.uv0[1])) < 1e-6f && p1.uv0[0] == p0.uv0[0]);

    a = base;
    s = {};
    s.normals = ImportSettings::Normals::Flat;   // every triangle gets its own corners
    apply_import_settings(a, s);
    size_t tris = 0;
    for (const auto& m : a.meshes)
      for (const auto& p : m.primitives) {
        tris += p.indices.size() / 3;
        CHECK(p.normals.size() == p.positions.size());
        CHECK(p.tangents.empty());
        for (size_t i = 0; i + 2 < p.normals.size(); i += 3) {
          const float l = std::sqrt(p.normals[i] * p.normals[i] + p.normals[i + 1] * p.normals[i + 1] + p.normals[i + 2] * p.normals[i + 2]);
          CHECK(std::fabs(l - 1.f) < 1e-3f);
        }
      }
    CHECK(vertex_count(a) == tris * 3);

    a = base;
    s = {};
    s.normals = ImportSettings::Normals::Smooth;   // a cube's corners are shared by three faces: welded, their normals point out of the corner
    apply_import_settings(a, s);
    const auto& sp = a.meshes[0].primitives[0];
    CHECK(sp.normals.size() == sp.positions.size());
    if (!sp.normals.empty()) {
      const float nx = std::fabs(sp.normals[0]), ny = std::fabs(sp.normals[1]), nz = std::fabs(sp.normals[2]);
      CHECK(nx > 0.4f && ny > 0.4f && nz > 0.4f);
    }

    a = base;
    s = {};
    s.materials = false;
    s.animations = false;
    s.cameras_lights = false;
    apply_import_settings(a, s);
    CHECK(a.materials.empty() && a.textures.empty() && a.images.empty());
    for (const auto& m : a.meshes)
      for (const auto& p : m.primitives) CHECK(p.material == -1);
    CHECK(a.animations.empty() && a.cameras.empty() && a.lights.empty());
  }

  // ---- load_model reads the sidecar ----
  const fs::path cubes = tmp / "cubes.gltf";
  fs::copy_file(kCubes, cubes);
  {
    ImportSettings s;
    s.scale = 3.f;
    std::string err;
    CHECK(save_import_settings(cubes.string(), s, &err));
    ImportSettings used;
    std::string warn;
    const gltf::Asset a = load_model(cubes.string(), &used, &warn);
    CHECK(used.scale == 3.f && warn.empty());
    CHECK(std::fabs(extent(a, 1) - 3.f * extent(gltf::load_file(kCubes), 1)) < 1e-4f);
    write_file(import_settings_path(cubes.string()), "{ broken");
    const gltf::Asset b = load_model(cubes.string(), &used, &warn);
    CHECK(used.is_default() && !warn.empty());
    fs::remove(import_settings_path(cubes.string()));
  }

  // ---- reimport in a document ----
  {
    Document d;
    std::string err;
    const uint64_t root = d.import_gltf(cubes.string(), 0, &err);
    CHECK(root != 0);
    CHECK(d.imported().size() == 1);
    const Document::ImportedAsset r0 = d.imported()[0];
    CHECK(r0.meshes == 2 && r0.materials == 3 && r0.textures == 1);
    CHECK(d.find_import(cubes.string()) == 0);
    const uint32_t mb = r0.mesh_base, matb = r0.material_base;
    const float h = [&] {
      float lo = 1e30f, hi = -1e30f;
      for (const Vertex& v : d.assets.meshes[mb].vertices) { lo = std::min(lo, v.pos[1]); hi = std::max(hi, v.pos[1]); }
      return hi - lo;
    }();
    const uint32_t mesh_rev = d.assets.meshes[mb].revision;
    // an edit to a material's roughness; the file's colour is what the file says
    MaterialLook look = look_of(d.assets.materials[matb]);
    const float file_rough = look.roughness;
    look.roughness = file_rough < 0.5f ? 0.9f : 0.1f;
    CHECK(d.set_material_look(matb, look));
    const uint64_t rev = d.assets_revision();

    ImportSettings s;
    s.scale = 2.f;
    CHECK(save_import_settings(cubes.string(), s, &err));
    std::string report;
    CHECK(d.reimport(0, &err, &report));
    CHECK(report.find("2 meshes") != std::string::npos);
    CHECK(d.assets_revision() != rev);
    CHECK(d.assets.meshes[mb].revision != mesh_rev);
    CHECK(d.imported()[0].settings.scale == 2.f);
    float lo = 1e30f, hi = -1e30f;
    for (const Vertex& v : d.assets.meshes[mb].vertices) { lo = std::min(lo, v.pos[1]); hi = std::max(hi, v.pos[1]); }
    CHECK(std::fabs((hi - lo) - 2.f * h) < 1e-4f);
    CHECK(look_of(d.assets.materials[matb]).roughness == look.roughness);   // the edit survived
    CHECK(d.world.get<Transform>(d.find(root)) != nullptr);                  // the entities stay

    // materials off: the file has none now; the slots are kept (default material, white texel) so nothing that points at them breaks
    s.materials = false;
    CHECK(save_import_settings(cubes.string(), s, &err));
    CHECK(d.reimport(0, &err, &report));
    CHECK(d.imported()[0].materials == 3 && d.imported()[0].textures == 1);
    CHECK(d.assets.materials.size() >= size_t(matb) + 3);
    CHECK(d.assets.textures[r0.texture_base].width == 1);

    // save and load: the slot counts travel with the project
    s.materials = true;
    CHECK(save_import_settings(cubes.string(), s, &err));
    CHECK(d.reimport(0, &err, &report));
    const fs::path proj = tmp / "p.ignis";
    CHECK(d.save_project(proj.string(), &err));
    const std::string text = read_file(proj);
    CHECK(text.find("\"mesh_slots\"") != std::string::npos);
    Document e;
    CHECK(e.load_project(proj.string(), &err));
    CHECK(e.imported().size() == 1 && e.imported()[0].meshes == 2 && e.imported()[0].settings.scale == 2.f);
    CHECK(look_of(e.assets.materials[matb]).roughness == look.roughness);
  }

  // ---- a file that grew, followed by another import: cut to its slots, with a warning ----
  {
    const fs::path wave = tmp / "wave.gltf";
    fs::copy_file(kWave, wave);
    Document d;
    std::string err;
    CHECK(d.import_gltf(cubes.string(), 0, &err) != 0);
    CHECK(d.import_gltf(wave.string(), 0, &err) != 0);
    const uint32_t wave_mesh_base = d.imported()[1].mesh_base;
    const fs::path proj = tmp / "two.ignis";
    CHECK(d.save_project(proj.string(), &err));
    // pretend the project was saved when cubes.gltf had a single mesh
    std::string text = read_file(proj);
    const size_t at = text.find("\"mesh_slots\"");
    CHECK(at != std::string::npos);
    const size_t colon = text.find(':', at), end = text.find_first_of(",\n}", colon);
    text = text.substr(0, colon + 1) + " 1" + text.substr(end);
    write_file(proj, text);
    Document e;
    CHECK(e.load_project(proj.string(), &err));
    CHECK(e.imported().size() == 2 && e.imported()[0].meshes == 1);
    CHECK(e.imported()[1].mesh_base == wave_mesh_base - 1);   // the next file's meshes follow the cut run
    bool warned = false;
    for (const auto& w : e.warnings()) warned |= w.find("more meshes") != std::string::npos;
    CHECK(warned);
    // a reimport of the first one keeps it to its slot
    CHECK(e.reimport(0, &err));
    CHECK(e.imported()[0].meshes == 1 && e.imported()[1].mesh_base == wave_mesh_base - 1);
  }

  fs::remove_all(tmp);
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("import settings: ok\n");
  return 0;
}
