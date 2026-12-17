#include "asset/import_settings.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <sstream>
#include <type_traits>
#include <unordered_map>

#include "asset/fbx_obj.h"
#include "asset/asset_cache.h"
#include "asset/lightmap_uv.h"
#include "asset/mesh_lod.h"
#include "scene/json.h"

namespace ignis {

bool ImportSettings::operator==(const ImportSettings& o) const {
  return scale == o.scale && up_axis == o.up_axis && flip_v == o.flip_v && normals == o.normals && materials == o.materials &&
         animations == o.animations && cameras_lights == o.cameras_lights && lods == o.lods && lod_reduction == o.lod_reduction &&
         lod_screen_size == o.lod_screen_size && lightmap_uvs == o.lightmap_uvs && lightmap_resolution == o.lightmap_resolution && collision == o.collision &&
         collision_hulls == o.collision_hulls && texture_compression == o.texture_compression && max_texture_size == o.max_texture_size &&
         normal_renormalize == o.normal_renormalize;
}

std::string import_settings_path(const std::string& source) { return source + ".import.json"; }

std::string import_settings_to_json(const ImportSettings& s) {
  json::Value v = json::Value::object();
  v.set("format", "ignis-import");
  v.set("version", 1);
  v.set("scale", double(s.scale));
  v.set("up_axis", s.up_axis == ImportSettings::Up::Z ? "z" : "y");
  v.set("flip_v", s.flip_v);
  v.set("normals", s.normals == ImportSettings::Normals::Smooth ? "smooth" : s.normals == ImportSettings::Normals::Flat ? "flat" : "import");
  v.set("materials", s.materials);
  v.set("animations", s.animations);
  v.set("cameras_lights", s.cameras_lights);
  static const char* const kCollision[] = {"none", "box", "hull", "decomposed", "mesh"};
  if (s.collision != ImportSettings::Collision::None) {
    v.set("collision", kCollision[uint32_t(s.collision)]);
    if (s.collision == ImportSettings::Collision::Decomposed) v.set("collision_hulls", int(s.collision_hulls));
  }
  if (s.lightmap_uvs) {
    v.set("lightmap_uvs", true);
    v.set("lightmap_resolution", int(s.lightmap_resolution));
  }
  if (s.lods > 0) {
    v.set("lods", int(s.lods));
    v.set("lod_reduction", double(s.lod_reduction));
    v.set("lod_screen_size", double(s.lod_screen_size));
  }
  static const char* const kCompression[] = {"none", "fast", "high"};
  if (s.texture_compression != ImportSettings::Compression::None) v.set("texture_compression", kCompression[uint32_t(s.texture_compression)]);
  if (s.max_texture_size > 0) v.set("max_texture_size", int(s.max_texture_size));
  if (s.normal_renormalize) v.set("normal_renormalize", true);
  return v.dump(2) + "\n";
}

bool import_settings_from_json(const std::string& text, ImportSettings* out, std::string* error) {
  *out = ImportSettings{};
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    *out = ImportSettings{};
    return false;
  };
  json::Value v;
  try {
    v = json::Value::parse(text);
  } catch (const std::exception& e) {
    return fail(e.what());
  }
  if (!v.is_object()) return fail("not a JSON object");
  if (const json::Value* f = v.find("format"); !f || !f->is_string() || f->as_string() != "ignis-import") return fail("format must be \"ignis-import\"");
  if (const json::Value* f = v.find("version"); !f || !f->is_number() || f->as_number() != 1) return fail("unsupported version");
  ImportSettings s;
  if (const json::Value* f = v.find("scale")) {
    if (!f->is_number() || !(f->as_number() > 0) || !std::isfinite(f->as_number())) return fail("scale must be a positive number");
    s.scale = float(f->as_number());
  }
  if (const json::Value* f = v.find("up_axis")) {
    if (!f->is_string() || (f->as_string() != "y" && f->as_string() != "z")) return fail("up_axis must be \"y\" or \"z\"");
    s.up_axis = f->as_string() == "z" ? ImportSettings::Up::Z : ImportSettings::Up::Y;
  }
  if (const json::Value* f = v.find("normals")) {
    if (!f->is_string()) return fail("normals must be \"import\", \"smooth\" or \"flat\"");
    const std::string& n = f->as_string();
    if (n == "import") s.normals = ImportSettings::Normals::Import;
    else if (n == "smooth") s.normals = ImportSettings::Normals::Smooth;
    else if (n == "flat") s.normals = ImportSettings::Normals::Flat;
    else return fail("normals must be \"import\", \"smooth\" or \"flat\"");
  }
  auto flag = [&](const char* key, bool* dst) {
    const json::Value* f = v.find(key);
    if (!f) return true;
    if (!f->is_bool()) return false;
    *dst = f->as_bool();
    return true;
  };
  if (!flag("flip_v", &s.flip_v)) return fail("flip_v must be true or false");
  if (!flag("materials", &s.materials)) return fail("materials must be true or false");
  if (!flag("animations", &s.animations)) return fail("animations must be true or false");
  if (!flag("cameras_lights", &s.cameras_lights)) return fail("cameras_lights must be true or false");
  if (const json::Value* f = v.find("collision")) {
    static const char* const kCollision[] = {"none", "box", "hull", "decomposed", "mesh"};
    bool ok = false;
    if (f->is_string())
      for (uint32_t i = 0; i < 5; ++i)
        if (f->as_string() == kCollision[i]) { s.collision = ImportSettings::Collision(i); ok = true; }
    if (!ok) return fail("collision must be \"none\", \"box\", \"hull\", \"decomposed\" or \"mesh\"");
  }
  if (const json::Value* f = v.find("collision_hulls")) {
    if (!f->is_number() || f->as_number() < 1 || f->as_number() > 32 || f->as_number() != std::floor(f->as_number())) return fail("collision_hulls must be a whole number 1..32");
    s.collision_hulls = uint32_t(f->as_number());
  }
  if (!flag("lightmap_uvs", &s.lightmap_uvs)) return fail("lightmap_uvs must be true or false");
  if (const json::Value* f = v.find("lightmap_resolution")) {
    if (!f->is_number() || f->as_number() < 32 || f->as_number() > 4096 || f->as_number() != std::floor(f->as_number())) return fail("lightmap_resolution must be a whole number 32..4096");
    s.lightmap_resolution = uint32_t(f->as_number());
  }
  if (const json::Value* f = v.find("lods")) {
    if (!f->is_number() || f->as_number() < 0 || f->as_number() > 8 || f->as_number() != std::floor(f->as_number())) return fail("lods must be a whole number 0..8");
    s.lods = uint32_t(f->as_number());
  }
  if (const json::Value* f = v.find("lod_reduction")) {
    if (!f->is_number() || !(f->as_number() >= 0.05 && f->as_number() <= 0.95)) return fail("lod_reduction must be 0.05..0.95");
    s.lod_reduction = float(f->as_number());
  }
  if (const json::Value* f = v.find("lod_screen_size")) {
    if (!f->is_number() || !(f->as_number() > 0 && f->as_number() <= 4)) return fail("lod_screen_size must be in (0, 4]");
    s.lod_screen_size = float(f->as_number());
  }
  if (const json::Value* f = v.find("texture_compression")) {
    static const char* const kCompression[] = {"none", "fast", "high"};
    bool ok = false;
    if (f->is_string())
      for (uint32_t i = 0; i < 3; ++i)
        if (f->as_string() == kCompression[i]) { s.texture_compression = ImportSettings::Compression(i); ok = true; }
    if (!ok) return fail("texture_compression must be \"none\", \"fast\" or \"high\"");
  }
  if (const json::Value* f = v.find("max_texture_size")) {
    if (!f->is_number() || f->as_number() != std::floor(f->as_number()) || !(f->as_number() == 0 || (f->as_number() >= 32 && f->as_number() <= 8192)))
      return fail("max_texture_size must be 0 or a whole number 32..8192");
    s.max_texture_size = uint32_t(f->as_number());
  }
  if (!flag("normal_renormalize", &s.normal_renormalize)) return fail("normal_renormalize must be true or false");
  *out = s;
  return true;
}

bool load_import_settings(const std::string& source, ImportSettings* out, std::string* error) {
  *out = ImportSettings{};
  std::ifstream in(import_settings_path(source), std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  std::string err;
  if (!import_settings_from_json(ss.str(), out, &err)) {
    if (error) *error = import_settings_path(source) + ": " + err;
    return false;
  }
  return true;
}

bool save_import_settings(const std::string& source, const ImportSettings& s, std::string* error) {
  std::ofstream out(import_settings_path(source), std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write " + import_settings_path(source);
    return false;
  }
  out << import_settings_to_json(s);
  if (!out) {
    if (error) *error = "cannot write " + import_settings_path(source);
    return false;
  }
  return true;
}

namespace {

void quat_mul(const float a[4], const float b[4], float out[4]) {   // xyzw
  const float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                      a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
  for (int i = 0; i < 4; ++i) out[i] = r[i];
}

// Z-up to Y-up: a -90 degree turn about X, (x, y, z) -> (x, z, -y).
void zup(float* v) {
  const float y = v[1], z = v[2];
  v[1] = z;
  v[2] = -y;
}
constexpr float kZupQuat[4] = {-0.70710678f, 0.f, 0.f, 0.70710678f};

void recompute_normals(gltf::Primitive& p, bool flat) {
  const size_t n = p.vertex_count();
  if (n == 0 || p.indices.size() < 3) return;
  if (flat) {   // one vertex per corner
    const std::vector<uint32_t> idx = p.indices;
    auto expand = [&](auto& arr, size_t comps) {
      if (arr.empty() || arr.size() != n * comps) return;
      std::remove_reference_t<decltype(arr)> out(idx.size() * comps);
      for (size_t i = 0; i < idx.size(); ++i)
        for (size_t c = 0; c < comps; ++c) out[i * comps + c] = arr[size_t(idx[i]) * comps + c];
      arr = std::move(out);
    };
    expand(p.positions, 3);
    expand(p.uv0, 2);
    expand(p.uv1, 2);
    expand(p.colors, 4);
    expand(p.joints, 4);
    expand(p.weights, 4);
    for (gltf::MorphTarget& t : p.targets) {
      expand(t.positions, 3);
      t.normals.clear();
    }
    p.indices.resize(idx.size());
    for (size_t i = 0; i < idx.size(); ++i) p.indices[i] = uint32_t(i);
    p.normals.assign(p.positions.size(), 0.f);
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
      const float* a = &p.positions[t * 3];
      const float* b = &p.positions[(t + 1) * 3];
      const float* c = &p.positions[(t + 2) * 3];
      const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
      float nn[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
      if (l > 0) for (float& x : nn) x /= l;
      else { nn[0] = 0; nn[1] = 1; nn[2] = 0; }
      for (int k = 0; k < 3; ++k)
        for (int r = 0; r < 3; ++r) p.normals[(t + size_t(k)) * 3 + size_t(r)] = nn[r];
    }
  } else {   // weighted by each corner's angle (a cube's corners come out symmetric however its faces are split), welded by position so UV seams stay smooth
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < n; ++i)
      for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], p.positions[i * 3 + size_t(a)]); mx[a] = std::max(mx[a], p.positions[i * 3 + size_t(a)]); }
    const float ext = std::max({mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], 1e-6f});
    const double q = 1e5 / double(ext);
    struct Key { int64_t x, y, z; bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; } };
    struct H { size_t operator()(const Key& k) const { return size_t(k.x * 73856093) ^ size_t(k.y * 19349663) ^ size_t(k.z * 83492791); } };
    std::unordered_map<Key, uint32_t, H> group;
    std::vector<uint32_t> g(n);
    for (size_t i = 0; i < n; ++i) {
      const Key k{int64_t(std::llround(p.positions[i * 3] * q)), int64_t(std::llround(p.positions[i * 3 + 1] * q)), int64_t(std::llround(p.positions[i * 3 + 2] * q))};
      g[i] = group.emplace(k, uint32_t(group.size())).first->second;
    }
    std::vector<double> acc(group.size() * 3, 0.0);
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
      const float* a = &p.positions[size_t(p.indices[t]) * 3];
      const float* b = &p.positions[size_t(p.indices[t + 1]) * 3];
      const float* c = &p.positions[size_t(p.indices[t + 2]) * 3];
      const double e1[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]}, e2[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
      double nn[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      const double nl = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
      if (!(nl > 0)) continue;
      for (double& x : nn) x /= nl;
      const float* corner[3] = {a, b, c};
      for (int k = 0; k < 3; ++k) {
        const float* o0 = corner[k];
        const float* o1 = corner[(k + 1) % 3];
        const float* o2 = corner[(k + 2) % 3];
        const double u[3] = {double(o1[0]) - o0[0], double(o1[1]) - o0[1], double(o1[2]) - o0[2]}, w[3] = {double(o2[0]) - o0[0], double(o2[1]) - o0[1], double(o2[2]) - o0[2]};
        const double lu = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]), lw = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (!(lu > 0 && lw > 0)) continue;
        const double ang = std::acos(std::clamp((u[0] * w[0] + u[1] * w[1] + u[2] * w[2]) / (lu * lw), -1.0, 1.0));
        for (int r = 0; r < 3; ++r) acc[size_t(g[p.indices[t + size_t(k)]]) * 3 + size_t(r)] += nn[r] * ang;
      }
    }
    p.normals.assign(n * 3, 0.f);
    for (size_t i = 0; i < n; ++i) {
      const double* s = &acc[size_t(g[i]) * 3];
      const double l = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
      if (l > 0) for (int r = 0; r < 3; ++r) p.normals[i * 3 + size_t(r)] = float(s[r] / l);
      else p.normals[i * 3 + 1] = 1.f;
    }
    for (gltf::MorphTarget& t : p.targets) t.normals.clear();
  }
  p.tangents.clear();
  p.normals_generated = true;
}

}  // namespace

void apply_import_settings(gltf::Asset& a, const ImportSettings& s) {
  // scale: positions, morph deltas, node translations, translation keys, skin bind translations
  if (s.scale != 1.f) {
    const float k = s.scale;
    for (gltf::Mesh& m : a.meshes)
      for (gltf::Primitive& p : m.primitives) {
        for (float& x : p.positions) x *= k;
        for (gltf::MorphTarget& t : p.targets) for (float& x : t.positions) x *= k;
      }
    for (gltf::Node& n : a.nodes) {
      for (float& x : n.translation) x *= k;
      for (int i = 12; i < 15; ++i) n.local[i] *= k;
    }
    for (gltf::Animation& an : a.animations) {
      std::set<int> done;
      for (const gltf::AnimChannel& c : an.channels)
        if (c.path == gltf::AnimPath::Translation && c.sampler >= 0 && size_t(c.sampler) < an.samplers.size() && done.insert(c.sampler).second)
          for (float& x : an.samplers[size_t(c.sampler)].values) x *= k;
    }
    for (gltf::Skin& sk : a.skins)
      for (size_t j = 0; j + 16 <= sk.inverse_bind.size(); j += 16)
        for (int i = 12; i < 15; ++i) sk.inverse_bind[j + size_t(i)] *= k;
    for (gltf::Camera& c : a.cameras) {
      c.znear *= k; c.zfar *= k; c.xmag *= k; c.ymag *= k;
    }
    for (gltf::Light& l : a.lights) l.range *= k;
  }
  // up axis: turn the roots (and their animation)
  if (s.up_axis == ImportSettings::Up::Z) {
    std::set<int> roots;
    for (size_t i = 0; i < a.nodes.size(); ++i)
      if (a.nodes[i].parent < 0) roots.insert(int(i));
    for (int r : roots) {
      gltf::Node& n = a.nodes[size_t(r)];
      zup(n.translation);
      quat_mul(kZupQuat, n.rotation, n.rotation);
      // local = R * local: each column's xyz turns (the translation column too)
      for (int c = 0; c < 4; ++c) zup(&n.local[c * 4]);
    }
    for (gltf::Animation& an : a.animations) {
      std::set<int> done;
      for (const gltf::AnimChannel& c : an.channels) {
        if (!roots.count(c.node) || c.sampler < 0 || size_t(c.sampler) >= an.samplers.size() || !done.insert(c.sampler).second) continue;
        gltf::AnimSampler& sm = an.samplers[size_t(c.sampler)];
        if (c.path == gltf::AnimPath::Translation)
          for (size_t i = 0; i + 3 <= sm.values.size(); i += 3) zup(&sm.values[i]);
        else if (c.path == gltf::AnimPath::Rotation)
          for (size_t i = 0; i + 4 <= sm.values.size(); i += 4) quat_mul(kZupQuat, &sm.values[i], &sm.values[i]);
      }
    }
  }
  if (s.flip_v)
    for (gltf::Mesh& m : a.meshes)
      for (gltf::Primitive& p : m.primitives) {
        for (size_t i = 1; i < p.uv0.size(); i += 2) p.uv0[i] = 1.f - p.uv0[i];
        for (size_t i = 1; i < p.uv1.size(); i += 2) p.uv1[i] = 1.f - p.uv1[i];
      }
  if (s.normals != ImportSettings::Normals::Import)
    for (gltf::Mesh& m : a.meshes)
      for (gltf::Primitive& p : m.primitives) recompute_normals(p, s.normals == ImportSettings::Normals::Flat);
  if (!s.materials) {
    for (gltf::Mesh& m : a.meshes)
      for (gltf::Primitive& p : m.primitives) p.material = -1;
    a.materials.clear();
    a.textures.clear();
    a.images.clear();
    a.samplers.clear();
  }
  if (!s.animations) a.animations.clear();
  if (!s.cameras_lights) {
    for (gltf::Node& n : a.nodes) { n.camera = -1; n.light = -1; }
    a.cameras.clear();
    a.lights.clear();
  }
  if (s.lightmap_uvs) {  // before the LODs: it splits vertices along chart borders
    LightmapUvOptions o;
    o.resolution = s.lightmap_resolution;
    generate_lightmap_uvs(a, o);
  }
  a.texture_compression = uint8_t(s.texture_compression);  // used by append_gltf when the images become textures
  a.max_texture_size = s.max_texture_size;
  a.normal_renormalize = s.normal_renormalize;
  if (s.lods > 0) {  // last: over the final vertices (after normals were recomputed and seams split)
    LodOptions o;
    o.levels = s.lods;
    o.reduction = s.lod_reduction;
    o.screen_size = s.lod_screen_size;
    generate_lods(a, o);
  }
}

gltf::Asset load_model(const std::string& path, ImportSettings* used, std::string* warning) {
  ImportSettings s;
  std::string err;
  if (!load_import_settings(path, &s, &err) && !err.empty() && warning) *warning = err + " (defaults used)";
  std::string used_json;
  gltf::Asset a = load_model_cached(path, s, &used_json);   // a packaged game's manifest, the cache, or the source (asset/asset_cache.h)
  if (used) {
    ImportSettings u;
    *used = import_settings_from_json(used_json, &u) ? u : s;   // a cooked file carries the settings it was made with
  }
  return a;
}

}  // namespace ignis
