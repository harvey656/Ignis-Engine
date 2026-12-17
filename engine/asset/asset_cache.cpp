#include "asset/asset_cache.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <type_traits>
#include <unordered_map>

#include "asset/fbx_obj.h"
#include "asset/import_settings.h"
#include "asset/scene_assets_gltf.h"
#include "miniz.h"
#include "scene/json.h"

#ifndef IGNIS_VERSION
#define IGNIS_VERSION "0.0.0"
#endif

namespace ignis {

namespace fs = std::filesystem;

namespace {

constexpr char kMagic[4] = {'I', 'C', 'M', 'D'};
constexpr uint64_t kMaxPayload = uint64_t(4) << 30;   // 4 GiB uncompressed: larger is refused as damaged

// ---- binary writer / reader ----
struct Writer {
  std::vector<uint8_t> b;
  template <class T> void pod(const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
  }
  void u32(uint32_t v) { pod(v); }
  void u64(uint64_t v) { pod(v); }
  void str(const std::string& s) { u64(s.size()); b.insert(b.end(), s.begin(), s.end()); }
  template <class T> void vec(const std::vector<T>& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    u64(v.size());
    if (!v.empty()) { const auto* p = reinterpret_cast<const uint8_t*>(v.data()); b.insert(b.end(), p, p + v.size() * sizeof(T)); }
  }
};

struct Reader {
  const uint8_t* p;
  size_t n, at = 0;
  bool ok = true;
  std::string err;
  bool fail(const std::string& m) { if (ok) { ok = false; err = m; } return false; }
  size_t left() const { return n - at; }
  template <class T> bool pod(T* v) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!ok || left() < sizeof(T)) return fail("truncated");
    std::memcpy(v, p + at, sizeof(T));
    at += sizeof(T);
    return true;
  }
  template <class T> T get() { T v{}; pod(&v); return v; }
  // A count of items each at least `min_bytes` long: no more than the bytes left can hold.
  bool count(uint64_t* c, size_t min_bytes = 1) {
    if (!pod(c)) return false;
    if (*c > left() / std::max<size_t>(min_bytes, 1)) return fail("count out of range");
    return true;
  }
  bool str(std::string* s) {
    uint64_t c = 0;
    if (!count(&c)) return false;
    s->assign(reinterpret_cast<const char*>(p + at), size_t(c));
    at += size_t(c);
    return true;
  }
  template <class T> bool vec(std::vector<T>* v) {
    static_assert(std::is_trivially_copyable_v<T>);
    uint64_t c = 0;
    if (!count(&c, sizeof(T))) return false;
    v->resize(size_t(c));
    if (c) std::memcpy(v->data(), p + at, size_t(c) * sizeof(T));
    at += size_t(c) * sizeof(T);
    return true;
  }
};

// ---- gltf::Asset ----
void put_ref(Writer& w, const gltf::TextureRef& r) {
  w.pod(int32_t(r.texture)); w.pod(int32_t(r.texcoord)); w.pod(r.scale);
  w.pod(r.transform.offset[0]); w.pod(r.transform.offset[1]); w.pod(r.transform.rotation);
  w.pod(r.transform.scale[0]); w.pod(r.transform.scale[1]); w.pod(uint8_t(r.transform.present));
}
void get_ref(Reader& r, gltf::TextureRef* t) {
  t->texture = r.get<int32_t>(); t->texcoord = r.get<int32_t>(); t->scale = r.get<float>();
  t->transform.offset[0] = r.get<float>(); t->transform.offset[1] = r.get<float>(); t->transform.rotation = r.get<float>();
  t->transform.scale[0] = r.get<float>(); t->transform.scale[1] = r.get<float>(); t->transform.present = r.get<uint8_t>() != 0;
}

void put_asset(Writer& w, const gltf::Asset& a) {
  w.u64(a.meshes.size());
  for (const gltf::Mesh& m : a.meshes) {
    w.str(m.name);
    w.vec(m.weights);
    w.u64(m.primitives.size());
    for (const gltf::Primitive& p : m.primitives) {
      w.vec(p.positions); w.vec(p.normals); w.vec(p.tangents); w.vec(p.uv0); w.vec(p.uv1); w.vec(p.colors);
      w.vec(p.joints); w.vec(p.weights); w.vec(p.indices);
      w.u64(p.targets.size());
      for (const gltf::MorphTarget& t : p.targets) { w.vec(t.positions); w.vec(t.normals); }
      w.pod(int32_t(p.material)); w.pod(uint8_t(p.normals_generated));
      w.u64(p.lods.size());
      for (const auto& l : p.lods) { w.vec(l.indices); w.pod(l.screen_size); w.pod(l.error); }
    }
  }
  w.u64(a.materials.size());
  for (const gltf::Material& m : a.materials) {
    w.str(m.name);
    for (float f : m.base_color) w.pod(f);
    w.pod(m.metallic); w.pod(m.roughness);
    for (float f : m.emissive) w.pod(f);
    w.pod(uint8_t(m.alpha_mode)); w.pod(m.alpha_cutoff); w.pod(uint8_t(m.double_sided)); w.pod(uint8_t(m.unlit));
    for (const gltf::TextureRef* r : {&m.base_color_tex, &m.metal_rough_tex, &m.normal_tex, &m.occlusion_tex, &m.emissive_tex}) put_ref(w, *r);
  }
  w.u64(a.textures.size());
  for (const gltf::Texture& t : a.textures) { w.pod(int32_t(t.image)); w.pod(int32_t(t.sampler)); }
  w.u64(a.images.size());
  for (const gltf::Image& i : a.images) { w.str(i.name); w.str(i.mime); w.vec(i.data); }
  w.u64(a.samplers.size());
  for (const gltf::Sampler& s : a.samplers) { w.u32(s.mag_filter); w.u32(s.min_filter); w.u32(s.wrap_s); w.u32(s.wrap_t); }
  w.u64(a.cameras.size());
  for (const gltf::Camera& c : a.cameras) {
    w.str(c.name); w.pod(uint8_t(c.perspective)); w.pod(c.yfov); w.pod(c.aspect); w.pod(c.znear); w.pod(c.zfar); w.pod(c.xmag); w.pod(c.ymag);
  }
  w.u64(a.lights.size());
  for (const gltf::Light& l : a.lights) {
    w.str(l.name); w.pod(int32_t(l.type));
    for (float f : l.color) w.pod(f);
    w.pod(l.intensity); w.pod(l.range); w.pod(l.inner_cone); w.pod(l.outer_cone);
  }
  w.u64(a.nodes.size());
  for (const gltf::Node& n : a.nodes) {
    w.str(n.name); w.pod(int32_t(n.mesh)); w.pod(int32_t(n.skin)); w.vec(n.weights); w.pod(int32_t(n.camera)); w.pod(int32_t(n.light));
    w.pod(int32_t(n.parent));
    std::vector<int32_t> ch(n.children.begin(), n.children.end());
    w.vec(ch);
    for (float f : n.translation) w.pod(f);
    for (float f : n.rotation) w.pod(f);
    for (float f : n.scale) w.pod(f);
    w.pod(uint8_t(n.has_matrix));
    for (float f : n.local) w.pod(f);
  }
  w.u64(a.skins.size());
  for (const gltf::Skin& s : a.skins) {
    w.str(s.name);
    std::vector<int32_t> j(s.joints.begin(), s.joints.end());
    w.vec(j); w.vec(s.inverse_bind); w.pod(int32_t(s.skeleton));
  }
  w.u64(a.animations.size());
  for (const gltf::Animation& an : a.animations) {
    w.str(an.name); w.pod(an.duration);
    w.u64(an.samplers.size());
    for (const gltf::AnimSampler& s : an.samplers) { w.pod(uint8_t(s.interp)); w.pod(int32_t(s.comps)); w.pod(uint8_t(s.weights)); w.vec(s.times); w.vec(s.values); }
    w.u64(an.channels.size());
    for (const gltf::AnimChannel& c : an.channels) { w.pod(int32_t(c.node)); w.pod(uint8_t(c.path)); w.pod(int32_t(c.sampler)); }
  }
  w.u64(a.scenes.size());
  for (const gltf::Scene& s : a.scenes) {
    w.str(s.name);
    std::vector<int32_t> r(s.roots.begin(), s.roots.end());
    w.vec(r);
  }
  w.pod(int32_t(a.default_scene));
  w.pod(a.texture_compression); w.u32(a.max_texture_size); w.pod(uint8_t(a.normal_renormalize));
  w.u64(a.warnings.size());
  for (const std::string& s : a.warnings) w.str(s);
  w.u64(a.prepared_textures.size());
  for (const auto& t : a.prepared_textures) {
    w.pod(int32_t(t.image)); w.pod(t.use); w.u32(t.width); w.u32(t.height); w.pod(t.format); w.pod(uint8_t(t.srgb)); w.pod(uint8_t(t.half_float));
    w.u64(t.mips.size());
    for (const auto& m : t.mips) w.vec(m);
  }
}

bool get_asset(Reader& r, gltf::Asset* a) {
  uint64_t c = 0;
  if (!r.count(&c, 8)) return false;
  a->meshes.resize(size_t(c));
  for (gltf::Mesh& m : a->meshes) {
    r.str(&m.name);
    r.vec(&m.weights);
    if (!r.count(&c, 8)) return false;
    m.primitives.resize(size_t(c));
    for (gltf::Primitive& p : m.primitives) {
      r.vec(&p.positions); r.vec(&p.normals); r.vec(&p.tangents); r.vec(&p.uv0); r.vec(&p.uv1); r.vec(&p.colors);
      r.vec(&p.joints); r.vec(&p.weights); r.vec(&p.indices);
      if (!r.count(&c, 16)) return false;
      p.targets.resize(size_t(c));
      for (gltf::MorphTarget& t : p.targets) { r.vec(&t.positions); r.vec(&t.normals); }
      p.material = r.get<int32_t>(); p.normals_generated = r.get<uint8_t>() != 0;
      if (!r.count(&c, 16)) return false;
      p.lods.resize(size_t(c));
      for (auto& l : p.lods) { r.vec(&l.indices); l.screen_size = r.get<float>(); l.error = r.get<float>(); }
      if (!r.ok) return false;
    }
  }
  if (!r.count(&c, 8)) return false;
  a->materials.resize(size_t(c));
  for (gltf::Material& m : a->materials) {
    r.str(&m.name);
    for (float& f : m.base_color) f = r.get<float>();
    m.metallic = r.get<float>(); m.roughness = r.get<float>();
    for (float& f : m.emissive) f = r.get<float>();
    const uint8_t am = r.get<uint8_t>();
    if (am > 2) return r.fail("bad alpha mode");
    m.alpha_mode = gltf::AlphaMode(am);
    m.alpha_cutoff = r.get<float>(); m.double_sided = r.get<uint8_t>() != 0; m.unlit = r.get<uint8_t>() != 0;
    for (gltf::TextureRef* t : {&m.base_color_tex, &m.metal_rough_tex, &m.normal_tex, &m.occlusion_tex, &m.emissive_tex}) get_ref(r, t);
    if (!r.ok) return false;
  }
  if (!r.count(&c, 8)) return false;
  a->textures.resize(size_t(c));
  for (gltf::Texture& t : a->textures) { t.image = r.get<int32_t>(); t.sampler = r.get<int32_t>(); }
  if (!r.count(&c, 24)) return false;
  a->images.resize(size_t(c));
  for (gltf::Image& i : a->images) { r.str(&i.name); r.str(&i.mime); r.vec(&i.data); }
  if (!r.count(&c, 16)) return false;
  a->samplers.resize(size_t(c));
  for (gltf::Sampler& s : a->samplers) { s.mag_filter = r.get<uint32_t>(); s.min_filter = r.get<uint32_t>(); s.wrap_s = r.get<uint32_t>(); s.wrap_t = r.get<uint32_t>(); }
  if (!r.count(&c, 8)) return false;
  a->cameras.resize(size_t(c));
  for (gltf::Camera& cm : a->cameras) {
    r.str(&cm.name); cm.perspective = r.get<uint8_t>() != 0; cm.yfov = r.get<float>(); cm.aspect = r.get<float>(); cm.znear = r.get<float>();
    cm.zfar = r.get<float>(); cm.xmag = r.get<float>(); cm.ymag = r.get<float>();
  }
  if (!r.count(&c, 8)) return false;
  a->lights.resize(size_t(c));
  for (gltf::Light& l : a->lights) {
    r.str(&l.name); l.type = r.get<int32_t>();
    for (float& f : l.color) f = r.get<float>();
    l.intensity = r.get<float>(); l.range = r.get<float>(); l.inner_cone = r.get<float>(); l.outer_cone = r.get<float>();
  }
  if (!r.count(&c, 8)) return false;
  a->nodes.resize(size_t(c));
  for (gltf::Node& n : a->nodes) {
    r.str(&n.name); n.mesh = r.get<int32_t>(); n.skin = r.get<int32_t>(); r.vec(&n.weights); n.camera = r.get<int32_t>(); n.light = r.get<int32_t>();
    n.parent = r.get<int32_t>();
    std::vector<int32_t> ch;
    r.vec(&ch);
    n.children.assign(ch.begin(), ch.end());
    for (float& f : n.translation) f = r.get<float>();
    for (float& f : n.rotation) f = r.get<float>();
    for (float& f : n.scale) f = r.get<float>();
    n.has_matrix = r.get<uint8_t>() != 0;
    for (float& f : n.local) f = r.get<float>();
    if (!r.ok) return false;
  }
  if (!r.count(&c, 8)) return false;
  a->skins.resize(size_t(c));
  for (gltf::Skin& s : a->skins) {
    r.str(&s.name);
    std::vector<int32_t> j;
    r.vec(&j);
    s.joints.assign(j.begin(), j.end());
    r.vec(&s.inverse_bind); s.skeleton = r.get<int32_t>();
  }
  if (!r.count(&c, 8)) return false;
  a->animations.resize(size_t(c));
  for (gltf::Animation& an : a->animations) {
    r.str(&an.name); an.duration = r.get<float>();
    if (!r.count(&c, 8)) return false;
    an.samplers.resize(size_t(c));
    for (gltf::AnimSampler& s : an.samplers) {
      const uint8_t in = r.get<uint8_t>();
      if (in > 2) return r.fail("bad interpolation");
      s.interp = gltf::AnimInterp(in); s.comps = r.get<int32_t>(); s.weights = r.get<uint8_t>() != 0; r.vec(&s.times); r.vec(&s.values);
    }
    if (!r.count(&c, 9)) return false;
    an.channels.resize(size_t(c));
    for (gltf::AnimChannel& ch : an.channels) {
      ch.node = r.get<int32_t>();
      const uint8_t pth = r.get<uint8_t>();
      if (pth > 3) return r.fail("bad animation path");
      ch.path = gltf::AnimPath(pth); ch.sampler = r.get<int32_t>();
    }
    if (!r.ok) return false;
  }
  if (!r.count(&c, 16)) return false;
  a->scenes.resize(size_t(c));
  for (gltf::Scene& s : a->scenes) {
    r.str(&s.name);
    std::vector<int32_t> roots;
    r.vec(&roots);
    s.roots.assign(roots.begin(), roots.end());
  }
  a->default_scene = r.get<int32_t>();
  a->texture_compression = r.get<uint8_t>(); a->max_texture_size = r.get<uint32_t>(); a->normal_renormalize = r.get<uint8_t>() != 0;
  if (!r.count(&c, 8)) return false;
  a->warnings.resize(size_t(c));
  for (std::string& s : a->warnings) r.str(&s);
  if (!r.count(&c, 24)) return false;
  a->prepared_textures.resize(size_t(c));
  for (auto& t : a->prepared_textures) {
    t.image = r.get<int32_t>(); t.use = r.get<uint8_t>(); t.width = r.get<uint32_t>(); t.height = r.get<uint32_t>(); t.format = r.get<uint8_t>();
    t.srgb = r.get<uint8_t>() != 0; t.half_float = r.get<uint8_t>() != 0;
    if (!r.count(&c, 8) || c > 32) return r.fail("bad mip count");
    t.mips.resize(size_t(c));
    for (auto& m : t.mips) r.vec(&m);
    if (!r.ok) return false;
  }
  return r.ok;
}

// Index checks: what the rest of the engine assumes about a loaded asset (the glTF loader guarantees these for files).
bool validate(const gltf::Asset& a, std::string* err) {
  auto bad = [&](const std::string& m) { if (err) *err = m; return false; };
  auto in = [](int i, size_t n, bool allow_none) { return (allow_none && i == -1) || (i >= 0 && size_t(i) < n); };
  for (const gltf::Mesh& m : a.meshes)
    for (const gltf::Primitive& p : m.primitives) {
      const size_t nv = p.vertex_count();
      if (p.positions.size() % 3 || (!p.normals.empty() && p.normals.size() != nv * 3) || (!p.tangents.empty() && p.tangents.size() != nv * 4) ||
          (!p.uv0.empty() && p.uv0.size() != nv * 2) || (!p.uv1.empty() && p.uv1.size() != nv * 2) || (!p.colors.empty() && p.colors.size() != nv * 4) ||
          (!p.joints.empty() && p.joints.size() != nv * 4) || p.weights.size() != p.joints.size() || p.indices.size() % 3)
        return bad("primitive attribute sizes do not match");
      for (uint32_t i : p.indices) if (i >= nv) return bad("index out of range");
      for (const auto& l : p.lods) {
        if (l.indices.size() % 3) return bad("lod index count");
        for (uint32_t i : l.indices) if (i >= nv) return bad("lod index out of range");
      }
      for (const gltf::MorphTarget& t : p.targets)
        if ((!t.positions.empty() && t.positions.size() != nv * 3) || (!t.normals.empty() && t.normals.size() != nv * 3)) return bad("morph target size");
      if (p.targets.size() != m.target_count()) return bad("morph target count differs between primitives");
      if (!in(p.material, a.materials.size(), true)) return bad("material index");
    }
  for (const gltf::Material& m : a.materials)
    for (const gltf::TextureRef* r : {&m.base_color_tex, &m.metal_rough_tex, &m.normal_tex, &m.occlusion_tex, &m.emissive_tex})
      if (!in(r->texture, a.textures.size(), true)) return bad("texture index");
  for (const gltf::Texture& t : a.textures)
    if (!in(t.image, a.images.size(), true) || !in(t.sampler, a.samplers.size(), true)) return bad("image / sampler index");
  const size_t nn = a.nodes.size();
  for (const gltf::Node& n : a.nodes) {
    if (!in(n.mesh, a.meshes.size(), true) || !in(n.skin, a.skins.size(), true) || !in(n.camera, a.cameras.size(), true) ||
        !in(n.light, a.lights.size(), true) || !in(n.parent, nn, true))
      return bad("node index");
    for (int c : n.children) if (!in(c, nn, false) || a.nodes[size_t(c)].parent < 0) return bad("node child");
  }
  for (size_t i = 0; i < nn; ++i) {   // parents form a forest (no cycles)
    size_t steps = 0;
    for (int p = a.nodes[i].parent; p >= 0; p = a.nodes[size_t(p)].parent)
      if (++steps > nn) return bad("node parent cycle");
  }
  for (const gltf::Skin& s : a.skins) {
    for (int j : s.joints) if (!in(j, nn, false)) return bad("skin joint");
    if (s.inverse_bind.size() != s.joints.size() * 16 || !in(s.skeleton, nn, true)) return bad("skin");
  }
  for (const gltf::Animation& an : a.animations) {
    for (const gltf::AnimSampler& s : an.samplers) {
      if (s.comps <= 0 || s.comps > 1024) return bad("animation sampler width");
      const size_t per = size_t(s.comps) * (s.interp == gltf::AnimInterp::CubicSpline ? 3 : 1);
      if (s.values.size() != s.times.size() * per) return bad("animation sampler size");
    }
    for (const gltf::AnimChannel& c : an.channels)
      if (!in(c.node, nn, false) || !in(c.sampler, an.samplers.size(), false)) return bad("animation channel");
  }
  for (const gltf::Scene& s : a.scenes)
    for (int r : s.roots) if (!in(r, nn, false)) return bad("scene root");
  if (!a.scenes.empty() && !in(a.default_scene, a.scenes.size(), false)) return bad("default scene");
  for (const auto& t : a.prepared_textures) {
    if (!in(t.image, a.images.size(), false) || t.use > 3 || t.format > 5 || t.width == 0 || t.height == 0 || t.width > 65536 || t.height > 65536 ||
        t.mips.empty())
      return bad("prepared texture");
    TextureData shape;
    shape.width = t.width; shape.height = t.height; shape.format = TextureFormat(t.format); shape.half_float = t.half_float;
    if (t.half_float && t.format != 0) return bad("prepared texture format");
    for (size_t l = 0; l < t.mips.size(); ++l)
      if (t.mips[l].size() != shape.level_bytes(l)) return bad("prepared texture level size");
  }
  return true;
}

int64_t file_mtime(const fs::path& p, std::error_code& ec) {
  return int64_t(fs::last_write_time(p, ec).time_since_epoch().count());
}

// ---- global state ----
std::mutex g_mutex;
std::string g_dir;
uint64_t g_limit = uint64_t(4) << 30;
std::string g_manifest_path;
fs::path g_manifest_root;
std::unordered_map<std::string, std::string> g_manifest;   // normalised model path -> cooked file
std::atomic<uint32_t> s_hits{0}, s_cooked{0}, s_stale{0}, s_manifest{0}, s_fail{0};
std::atomic<uint32_t> g_writes_since_prune{0};

std::string normalise(const fs::path& p) {
  std::error_code ec;
  fs::path a = fs::absolute(p, ec);
  if (ec) a = p;
  return a.lexically_normal().generic_string();
}

std::string relative_key(const std::string& model, const fs::path& root) {
  const fs::path rel = fs::path(normalise(model)).lexically_relative(fs::path(normalise(root)));
  return rel.lexically_normal().generic_string();
}

}  // namespace

uint64_t fnv1a64(const void* data, size_t size, uint64_t h) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) { h ^= p[i]; h *= 1099511628211ull; }
  return h;
}

bool hash_file(const std::string& path, uint64_t* hash, uint64_t* size) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  uint64_t h = 1469598103934665603ull, n = 0;
  std::vector<char> buf(1 << 20);
  while (f) {
    f.read(buf.data(), std::streamsize(buf.size()));
    const std::streamsize got = f.gcount();
    if (got <= 0) break;
    h = fnv1a64(buf.data(), size_t(got), h);
    n += uint64_t(got);
  }
  if (f.bad()) return false;
  *hash = h;
  if (size) *size = n;
  return true;
}

std::vector<CookedDependency> stamp_dependencies(const std::vector<std::string>& files) {
  std::vector<CookedDependency> out;
  for (const std::string& f : files) {
    if (std::any_of(out.begin(), out.end(), [&](const CookedDependency& d) { return d.path == f; })) continue;
    CookedDependency d;
    d.path = f;
    std::error_code ec;
    d.mtime = file_mtime(f, ec);
    if (ec || !hash_file(f, &d.hash, &d.size)) continue;
    out.push_back(std::move(d));
  }
  return out;
}

bool dependencies_current(const std::vector<CookedDependency>& deps) {
  if (deps.empty()) return false;
  for (const CookedDependency& d : deps) {
    std::error_code ec;
    const uint64_t size = fs::file_size(d.path, ec);
    if (ec) return false;
    const int64_t mt = file_mtime(d.path, ec);
    if (!ec && size == d.size && mt == d.mtime) continue;
    uint64_t h = 0, n = 0;
    if (!hash_file(d.path, &h, &n) || h != d.hash || n != d.size) return false;   // touched but the same content is still current
  }
  return true;
}

gltf::Asset cook_model(const std::string& path, const ImportSettings& settings) {
  gltf::Asset a = is_ufbx_model(path) ? load_fbx_obj_file(path) : gltf::load_file(path);
  apply_import_settings(a, settings);
  prepare_textures(a, true);
  return a;
}

std::vector<uint8_t> write_cooked_model(const CookedModel& m) {
  Writer payload;
  put_asset(payload, m.asset);
  mz_ulong clen = mz_compressBound(mz_ulong(payload.b.size()));
  std::vector<uint8_t> comp(static_cast<size_t>(clen));
  if (mz_compress2(comp.data(), &clen, payload.b.data(), mz_ulong(payload.b.size()), 3) != MZ_OK) clen = 0;
  Writer w;
  w.b.insert(w.b.end(), kMagic, kMagic + 4);
  w.u32(kCookedModelVersion);
  w.str(m.engine_version);
  w.str(m.settings_json);
  w.u64(m.dependencies.size());
  for (const CookedDependency& d : m.dependencies) { w.str(d.path); w.u64(d.size); w.pod(d.mtime); w.u64(d.hash); }
  w.u64(payload.b.size());
  if (clen > 0 && clen < payload.b.size()) {
    w.pod(uint8_t(1));
    w.u64(clen);
    w.b.insert(w.b.end(), comp.begin(), comp.begin() + std::ptrdiff_t(clen));
  } else {
    w.pod(uint8_t(0));
    w.u64(payload.b.size());
    w.b.insert(w.b.end(), payload.b.begin(), payload.b.end());
  }
  w.u64(fnv1a64(payload.b.data(), payload.b.size()));
  return std::move(w.b);
}

bool read_cooked_model(const uint8_t* data, size_t size, CookedModel* out, std::string* error) {
  *out = CookedModel{};
  auto fail = [&](const std::string& m) { if (error) *error = "cooked model: " + m; *out = CookedModel{}; return false; };
  if (size < 8 || std::memcmp(data, kMagic, 4) != 0) return fail("not a cooked model");
  Reader r{data, size, 4, true, {}};
  const uint32_t version = r.get<uint32_t>();
  if (version != kCookedModelVersion) return fail("version " + std::to_string(version) + " (this engine reads " + std::to_string(kCookedModelVersion) + ")");
  r.str(&out->engine_version);
  r.str(&out->settings_json);
  uint64_t c = 0;
  if (!r.count(&c, 32)) return fail(r.err);
  out->dependencies.resize(size_t(c));
  for (CookedDependency& d : out->dependencies) { r.str(&d.path); d.size = r.get<uint64_t>(); d.mtime = r.get<int64_t>(); d.hash = r.get<uint64_t>(); }
  const uint64_t raw = r.get<uint64_t>();
  const uint8_t compressed = r.get<uint8_t>();
  uint64_t stored = 0;
  if (!r.count(&stored)) return fail(r.err.empty() ? "truncated" : r.err);
  if (raw > kMaxPayload || compressed > 1 || (!compressed && stored != raw)) return fail("bad payload header");
  const uint8_t* body = data + r.at;
  r.at += size_t(stored);
  const uint64_t check = r.get<uint64_t>();
  if (!r.ok) return fail(r.err);
  std::vector<uint8_t> plain;
  const uint8_t* pp = body;
  if (compressed) {
    plain.resize(size_t(raw));
    mz_ulong len = mz_ulong(raw);
    if (mz_uncompress(plain.data(), &len, body, mz_ulong(stored)) != MZ_OK || len != raw) return fail("damaged (inflate)");
    pp = plain.data();
  }
  if (fnv1a64(pp, size_t(raw)) != check) return fail("damaged (checksum)");
  Reader pr{pp, size_t(raw), 0, true, {}};
  if (!get_asset(pr, &out->asset)) return fail(pr.err.empty() ? "damaged" : pr.err);
  if (pr.left() != 0) return fail("trailing bytes");
  std::string verr;
  if (!validate(out->asset, &verr)) return fail(verr);
  return true;
}

bool write_cooked_model_file(const std::string& path, const CookedModel& m, std::string* error) {
  const std::vector<uint8_t> bytes = write_cooked_model(m);
  std::error_code ec;
  const fs::path dst(path);
  if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
  // a unique temporary name: several processes or threads may cook the same model at once; the last rename wins with a complete file
  static std::atomic<uint32_t> counter{0};
  const fs::path tmp = fs::path(path + ".tmp" + std::to_string(std::random_device{}()) + "_" + std::to_string(counter++));
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) { if (error) *error = "cannot write " + tmp.string(); return false; }
    f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!f) { f.close(); fs::remove(tmp, ec); if (error) *error = "cannot write " + tmp.string(); return false; }
  }
  fs::rename(tmp, dst, ec);
  if (ec) {
    fs::remove(dst, ec);   // Windows: rename does not replace an existing file in every case
    ec.clear();
    fs::rename(tmp, dst, ec);
  }
  if (ec) { fs::remove(tmp, ec); if (error) *error = "cannot replace " + path; return false; }
  return true;
}

bool read_cooked_model_file(const std::string& path, CookedModel* out, std::string* error) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) { if (error) *error = "cannot open " + path; return false; }
  const std::streamoff n = f.tellg();
  if (n < 0 || uint64_t(n) > kMaxPayload) { if (error) *error = "cannot read " + path; return false; }
  std::vector<uint8_t> bytes(static_cast<size_t>(n));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(bytes.data()), n);
  if (!f) { if (error) *error = "cannot read " + path; return false; }
  return read_cooked_model(bytes.data(), bytes.size(), out, error);
}

// ---- cache ----
void set_asset_cache_dir(const std::string& dir) { std::lock_guard<std::mutex> l(g_mutex); g_dir = dir; }
std::string asset_cache_dir() { std::lock_guard<std::mutex> l(g_mutex); return g_dir; }
void set_asset_cache_limit(uint64_t bytes) { std::lock_guard<std::mutex> l(g_mutex); g_limit = bytes; }
uint64_t asset_cache_limit() { std::lock_guard<std::mutex> l(g_mutex); return g_limit; }

std::string asset_cache_file(const std::string& model_path, const std::string& settings_json) {
  const std::string dir = asset_cache_dir();
  if (dir.empty()) return {};
  std::string key = std::to_string(kCookedModelVersion) + "\n" IGNIS_VERSION "\n" + normalise(model_path) + "\n" + settings_json;
  char name[32];
  std::snprintf(name, sizeof name, "%016llx.icm", static_cast<unsigned long long>(fnv1a64(key.data(), key.size())));
  return (fs::path(dir) / name).string();
}

bool set_cooked_manifest(const std::string& manifest, const std::string& root, std::string* error) {
  std::unordered_map<std::string, std::string> entries;
  fs::path root_dir = root.empty() ? fs::current_path() : fs::path(root);
  if (!manifest.empty()) {
    std::ifstream f(manifest, std::ios::binary);
    if (!f) { if (error) *error = "cannot open " + manifest; return false; }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    try {
      const json::Value v = json::Value::parse(text);
      const json::Value* fmt = v.find("format");
      const json::Value* models = v.find("models");
      if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-cooked" || !models || !models->is_object()) {
        if (error) *error = manifest + ": not an ignis-cooked manifest";
        return false;
      }
      const fs::path base = fs::path(manifest).parent_path();
      for (const auto& [k, val] : models->as_object()) {
        if (!val.is_string()) continue;
        const std::string& file = val.as_string();
        if (file.empty() || file.find("..") != std::string::npos || fs::path(file).is_absolute()) continue;   // stays inside the cooked folder
        entries[fs::path(k).lexically_normal().generic_string()] = (base / file).string();
      }
    } catch (const std::exception& e) {
      if (error) *error = manifest + ": " + e.what();
      return false;
    }
  }
  std::lock_guard<std::mutex> l(g_mutex);
  g_manifest = std::move(entries);
  g_manifest_path = manifest;
  g_manifest_root = root_dir;
  return true;
}

std::string cooked_manifest_path() { std::lock_guard<std::mutex> l(g_mutex); return g_manifest_path; }

std::string manifest_cooked_file(const std::string& model_path) {
  std::lock_guard<std::mutex> l(g_mutex);
  if (g_manifest.empty()) return {};
  const auto it = g_manifest.find(relative_key(model_path, g_manifest_root));
  return it == g_manifest.end() ? std::string() : it->second;
}

AssetCacheStats asset_cache_stats() {
  AssetCacheStats s;
  s.hits = s_hits; s.cooked = s_cooked; s.stale = s_stale; s.manifest_hits = s_manifest; s.failures = s_fail;
  return s;
}
void reset_asset_cache_stats() { s_hits = 0; s_cooked = 0; s_stale = 0; s_manifest = 0; s_fail = 0; }

namespace {
struct CacheFile { fs::path path; uint64_t size; fs::file_time_type time; };
std::vector<CacheFile> list_cache(const std::string& dir) {
  std::vector<CacheFile> out;
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec)) return out;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec) || it->path().extension() != ".icm") continue;
    out.push_back({it->path(), uint64_t(it->file_size(ec)), it->last_write_time(ec)});
  }
  return out;
}
}  // namespace

uint64_t asset_cache_size(size_t* files) {
  const auto list = list_cache(asset_cache_dir());
  uint64_t total = 0;
  for (const CacheFile& f : list) total += f.size;
  if (files) *files = list.size();
  return total;
}

size_t clear_asset_cache() {
  size_t n = 0;
  std::error_code ec;
  for (const CacheFile& f : list_cache(asset_cache_dir())) n += fs::remove(f.path, ec) ? 1 : 0;
  return n;
}

size_t prune_asset_cache(uint64_t bytes) {
  auto list = list_cache(asset_cache_dir());
  uint64_t total = 0;
  for (const CacheFile& f : list) total += f.size;
  std::sort(list.begin(), list.end(), [](const CacheFile& a, const CacheFile& b) { return a.time < b.time; });
  size_t n = 0;
  std::error_code ec;
  for (const CacheFile& f : list) {
    if (total <= bytes) break;
    if (fs::remove(f.path, ec)) { total -= f.size; ++n; }
  }
  return n;
}

gltf::Asset load_model_cached(const std::string& path, const ImportSettings& settings, std::string* used_json) {
  // a packaged game: the manifest names the cooked file and the sources are gone
  if (const std::string cooked = manifest_cooked_file(path); !cooked.empty()) {
    CookedModel m;
    std::string err;
    if (read_cooked_model_file(cooked, &m, &err)) {
      ++s_manifest;
      if (used_json) *used_json = m.settings_json;
      m.asset.files_read.clear();
      return std::move(m.asset);
    }
    ++s_fail;
    std::fprintf(stderr, "asset cache: %s (loading %s from its source)\n", err.c_str(), path.c_str());
  }
  const std::string settings_json = import_settings_to_json(settings);
  if (used_json) *used_json = settings_json;
  const std::string file = asset_cache_file(path, settings_json);
  if (file.empty()) {   // no cache: load as before (textures are processed when the asset is appended)
    gltf::Asset a = is_ufbx_model(path) ? load_fbx_obj_file(path) : gltf::load_file(path);
    apply_import_settings(a, settings);
    return a;
  }
  std::error_code ec;
  if (fs::exists(file, ec)) {
    CookedModel m;
    std::string err;
    if (read_cooked_model_file(file, &m, &err) && m.settings_json == settings_json && dependencies_current(m.dependencies)) {
      ++s_hits;
      fs::last_write_time(file, fs::file_time_type::clock::now(), ec);   // recently used: pruned last
      m.asset.files_read.clear();
      for (const CookedDependency& d : m.dependencies) m.asset.files_read.push_back(d.path);
      return std::move(m.asset);
    }
    ++s_stale;
  }
  CookedModel m;
  m.asset = cook_model(path, settings);
  m.settings_json = settings_json;
  m.engine_version = IGNIS_VERSION;
  m.dependencies = stamp_dependencies(m.asset.files_read);
  ++s_cooked;
  std::string err;
  if (m.dependencies.empty() || !write_cooked_model_file(file, m, &err)) {
    ++s_fail;
    if (!err.empty()) std::fprintf(stderr, "asset cache: %s\n", err.c_str());
  } else if (++g_writes_since_prune >= 16) {   // keep the folder within its limit now and then
    g_writes_since_prune = 0;
    if (const uint64_t lim = asset_cache_limit(); lim > 0) prune_asset_cache(lim);
  }
  return std::move(m.asset);
}

}  // namespace ignis
