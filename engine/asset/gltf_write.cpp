#include "asset/gltf_write.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <vector>

#include "asset/image.h"
#include "render/texture_bc.h"
#include "scene/json.h"

namespace ignis::gltf {

namespace {

std::string base64(const uint8_t* p, size_t n) {
  static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t a = p[i], b = i + 1 < n ? p[i + 1] : 0u, c = i + 2 < n ? p[i + 2] : 0u;
    const uint32_t v = (a << 16) | (b << 8) | c;
    out.push_back(k[(v >> 18) & 63]);
    out.push_back(k[(v >> 12) & 63]);
    out.push_back(i + 1 < n ? k[(v >> 6) & 63] : '=');
    out.push_back(i + 2 < n ? k[v & 63] : '=');
  }
  return out;
}

json::Value numbers(std::initializer_list<double> v) {
  json::Value a = json::Value::array();
  for (double x : v) a.push(json::Value(x));
  return a;
}

int wrap_code(WrapMode w) { return w == WrapMode::Clamp ? 33071 : w == WrapMode::Mirror ? 33648 : 10497; }

}  // namespace

bool write_mesh_gltf(const std::string& path, const MeshData& mesh, const SceneAssets& assets, const std::string& name, std::string* error) {
  auto fail = [&](const std::string& e) { if (error) *error = e; return false; };
  if (mesh.vertices.empty() || mesh.indices.empty() || mesh.submeshes.empty()) return fail("nothing to write: the mesh is empty");

  // the buffer: positions, normals, uvs (one block each), then the indices of every submesh
  const size_t nv = mesh.vertices.size();
  const bool has_uv1 = mesh.uv1.size() == nv * 2;   // lightmap UVs (TEXCOORD_1) after the indices
  std::vector<uint8_t> buf(nv * 32 + mesh.indices.size() * 4 + (has_uv1 ? nv * 8 : 0));
  float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
  for (size_t i = 0; i < nv; ++i) {
    const Vertex& v = mesh.vertices[i];
    std::memcpy(buf.data() + i * 12, v.pos, 12);
    std::memcpy(buf.data() + nv * 12 + i * 12, v.normal, 12);
    std::memcpy(buf.data() + nv * 24 + i * 8, v.uv, 8);
    for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], v.pos[a]); mx[a] = std::max(mx[a], v.pos[a]); }
  }
  std::memcpy(buf.data() + nv * 32, mesh.indices.data(), mesh.indices.size() * 4);
  if (has_uv1) std::memcpy(buf.data() + nv * 32 + mesh.indices.size() * 4, mesh.uv1.data(), nv * 8);

  json::Value doc = json::Value::object();
  json::Value asset = json::Value::object();
  asset.set("version", "2.0");
  asset.set("generator", "Ignis Engine");
  doc.set("asset", std::move(asset));
  doc.set("scene", 0);
  json::Value scene = json::Value::object(), scenes = json::Value::array(), roots = json::Value::array();
  roots.push(0);
  scene.set("nodes", std::move(roots));
  scenes.push(std::move(scene));
  doc.set("scenes", std::move(scenes));
  json::Value node = json::Value::object(), nodes = json::Value::array();
  node.set("name", name);
  node.set("mesh", 0);
  nodes.push(std::move(node));
  doc.set("nodes", std::move(nodes));

  json::Value buffers = json::Value::array(), b0 = json::Value::object();
  b0.set("byteLength", double(buf.size()));
  b0.set("uri", "data:application/octet-stream;base64," + base64(buf.data(), buf.size()));
  buffers.push(std::move(b0));
  json::Value views = json::Value::array(), accessors = json::Value::array();
  auto view = [&](size_t offset, size_t length, int target) {
    json::Value v = json::Value::object();
    v.set("buffer", 0);
    v.set("byteOffset", double(offset));
    v.set("byteLength", double(length));
    v.set("target", target);
    views.push(std::move(v));
    return int(views.as_array().size() - 1);
  };
  auto accessor = [&](int bv, size_t offset, size_t count, int comp, const char* type) {
    json::Value a = json::Value::object();
    a.set("bufferView", bv);
    if (offset) a.set("byteOffset", double(offset));
    a.set("componentType", comp);
    a.set("count", double(count));
    a.set("type", type);
    accessors.push(std::move(a));
    return int(accessors.as_array().size() - 1);
  };
  const int pos_acc = accessor(view(0, nv * 12, 34962), 0, nv, 5126, "VEC3");
  accessors.as_array().back().set("min", numbers({mn[0], mn[1], mn[2]}));
  accessors.as_array().back().set("max", numbers({mx[0], mx[1], mx[2]}));
  const int nrm_acc = accessor(view(nv * 12, nv * 12, 34962), 0, nv, 5126, "VEC3");
  const int uv_acc = accessor(view(nv * 24, nv * 8, 34962), 0, nv, 5126, "VEC2");
  const int uv1_acc = has_uv1 ? accessor(view(nv * 32 + mesh.indices.size() * 4, nv * 8, 34962), 0, nv, 5126, "VEC2") : -1;
  const int idx_view = view(nv * 32, mesh.indices.size() * 4, 34963);

  // materials (and their base colour textures) in the order the submeshes first use them
  std::map<uint32_t, int> mat_index, tex_index;
  json::Value materials = json::Value::array(), textures = json::Value::array(), images = json::Value::array(), samplers = json::Value::array();
  auto texture_of = [&](int t, WrapMode wrap) -> int {
    if (t < 0 || size_t(t) >= assets.textures.size()) return -1;
    const TextureData& td = assets.textures[size_t(t)];
    if (td.half_float || td.mips.empty()) return -1;
    const uint32_t key = uint32_t(t) * 4u + uint32_t(wrap);
    if (auto it = tex_index.find(key); it != tex_index.end()) return it->second;
    const std::vector<uint8_t> top = is_block_compressed(td.format) ? decode_bc_level(td, 0) : td.mips[0];  // PNG holds the decoded pixels
    if (top.size() < size_t(td.width) * td.height * 4) return -1;
    const std::vector<uint8_t> png = encode_png(top.data(), td.width, td.height);
    if (png.empty()) return -1;
    json::Value img = json::Value::object();
    img.set("uri", "data:image/png;base64," + base64(png.data(), png.size()));
    images.push(std::move(img));
    json::Value smp = json::Value::object();
    smp.set("wrapS", wrap_code(wrap));
    smp.set("wrapT", wrap_code(wrap));
    smp.set("magFilter", 9729);
    smp.set("minFilter", 9987);
    samplers.push(std::move(smp));
    json::Value tex = json::Value::object();
    tex.set("source", int(images.as_array().size() - 1));
    tex.set("sampler", int(samplers.as_array().size() - 1));
    textures.push(std::move(tex));
    return tex_index[key] = int(textures.as_array().size() - 1);
  };
  auto material_of = [&](uint32_t m) -> int {
    if (m >= assets.materials.size()) return -1;
    if (auto it = mat_index.find(m); it != mat_index.end()) return it->second;
    const MaterialData& md = assets.materials[m];
    json::Value mat = json::Value::object(), pbr = json::Value::object();
    mat.set("name", "material " + std::to_string(m));
    pbr.set("baseColorFactor", numbers({md.base_color[0], md.base_color[1], md.base_color[2], md.base_color[3]}));
    pbr.set("metallicFactor", double(md.metallic));
    pbr.set("roughnessFactor", double(md.roughness));
    if (const int t = texture_of(md.texture, md.wrap); t >= 0) {
      json::Value ti = json::Value::object();
      ti.set("index", t);
      pbr.set("baseColorTexture", std::move(ti));
    }
    mat.set("pbrMetallicRoughness", std::move(pbr));
    if (md.emissive[0] > 0.f || md.emissive[1] > 0.f || md.emissive[2] > 0.f) {
      const float e = std::max({md.emissive[0], md.emissive[1], md.emissive[2], 1.f});
      mat.set("emissiveFactor", numbers({md.emissive[0] / e, md.emissive[1] / e, md.emissive[2] / e}));
      if (e > 1.f) {
        json::Value ext = json::Value::object(), es = json::Value::object();
        es.set("emissiveStrength", double(e));
        ext.set("KHR_materials_emissive_strength", std::move(es));
        mat.set("extensions", std::move(ext));
      }
    }
    if (md.alpha != MaterialAlpha::Opaque) mat.set("alphaMode", md.alpha == MaterialAlpha::Mask ? "MASK" : "BLEND");
    if (md.alpha == MaterialAlpha::Mask) mat.set("alphaCutoff", double(md.alpha_cutoff));
    if (md.double_sided) mat.set("doubleSided", true);
    if (md.unlit) {
      json::Value ext = mat.find("extensions") ? *mat.find("extensions") : json::Value::object();
      ext.set("KHR_materials_unlit", json::Value::object());
      mat.set("extensions", std::move(ext));
    }
    materials.push(std::move(mat));
    return mat_index[m] = int(materials.as_array().size() - 1);
  };

  json::Value prims = json::Value::array();
  for (const SubMesh& sm : mesh.submeshes) {
    if (sm.index_count == 0 || size_t(sm.first_index) + sm.index_count > mesh.indices.size()) continue;
    json::Value p = json::Value::object(), attrs = json::Value::object();
    attrs.set("POSITION", pos_acc);
    attrs.set("NORMAL", nrm_acc);
    attrs.set("TEXCOORD_0", uv_acc);
    if (uv1_acc >= 0) attrs.set("TEXCOORD_1", uv1_acc);
    p.set("attributes", std::move(attrs));
    p.set("indices", accessor(idx_view, size_t(sm.first_index) * 4, sm.index_count, 5125, "SCALAR"));
    if (const int m = material_of(sm.material); m >= 0) p.set("material", m);
    prims.push(std::move(p));
  }
  if (prims.as_array().empty()) return fail("nothing to write: no triangles");
  json::Value m0 = json::Value::object(), meshes = json::Value::array();
  m0.set("name", name);
  m0.set("primitives", std::move(prims));
  meshes.push(std::move(m0));
  doc.set("meshes", std::move(meshes));
  if (!materials.as_array().empty()) doc.set("materials", std::move(materials));
  if (!textures.as_array().empty()) {
    doc.set("textures", std::move(textures));
    doc.set("images", std::move(images));
    doc.set("samplers", std::move(samplers));
  }
  // only declare extensions some material uses
  json::Value used = json::Value::array();
  const std::string text0 = doc.dump(0);
  for (const char* e : {"KHR_materials_emissive_strength", "KHR_materials_unlit"})
    if (text0.find(e) != std::string::npos) used.push(e);
  if (!used.as_array().empty()) doc.set("extensionsUsed", std::move(used));
  doc.set("buffers", std::move(buffers));
  doc.set("bufferViews", std::move(views));
  doc.set("accessors", std::move(accessors));

  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return fail("cannot write " + path);
  const std::string text = doc.dump(1);
  f.write(text.data(), std::streamsize(text.size()));
  if (!f) return fail("cannot write " + path);
  return true;
}

}  // namespace ignis::gltf
