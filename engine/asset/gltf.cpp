#include "asset/gltf.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

#include "scene/json.h"

namespace ignis::gltf {
namespace {

using json::Value;

[[noreturn]] void fail(const std::string& m) { throw GltfError("gltf: " + m); }

// ---- JSON access helpers (typed, with context for error messages) --------------------------------------------------------

const Value* get(const Value& o, const char* key) { return o.find(key); }

const Value& need(const Value& o, const char* key, const char* ctx) {
  const Value* v = get(o, key);
  if (!v) fail(std::string(ctx) + ": missing '" + key + "'");
  return *v;
}

double number(const Value& v, const char* ctx) {
  if (!v.is_number()) fail(std::string(ctx) + ": expected a number");
  return v.as_number();
}

int64_t integer(const Value& v, const char* ctx) {
  double d = number(v, ctx);
  if (d != std::floor(d) || std::fabs(d) > 9007199254740992.0) fail(std::string(ctx) + ": expected an integer");
  return int64_t(d);
}

int64_t int_or(const Value& o, const char* key, int64_t def, const char* ctx) {
  const Value* v = get(o, key);
  return v ? integer(*v, ctx) : def;
}

double num_or(const Value& o, const char* key, double def, const char* ctx) {
  const Value* v = get(o, key);
  return v ? number(*v, ctx) : def;
}

std::string str_or(const Value& o, const char* key, const std::string& def = {}) {
  const Value* v = get(o, key);
  return v && v->is_string() ? v->as_string() : def;
}

bool bool_or(const Value& o, const char* key, bool def) {
  const Value* v = get(o, key);
  return v && v->is_bool() ? v->as_bool() : def;
}

const Value::Array& array(const Value& v, const char* ctx) {
  if (!v.is_array()) fail(std::string(ctx) + ": expected an array");
  return v.as_array();
}

void floats(const Value& v, float* out, size_t n, const char* ctx) {
  const auto& a = array(v, ctx);
  if (a.size() != n) fail(std::string(ctx) + ": expected " + std::to_string(n) + " numbers");
  for (size_t i = 0; i < n; ++i) out[i] = float(number(a[i], ctx));
}

// index into a top-level array, bounds-checked
size_t index_in(int64_t i, size_t count, const char* ctx) {
  if (i < 0 || size_t(i) >= count) fail(std::string(ctx) + ": index " + std::to_string(i) + " out of range (" + std::to_string(count) + ")");
  return size_t(i);
}

// ---- URIs ----------------------------------------------------------------------------------------------------------------------

std::vector<uint8_t> base64_decode(const std::string& s, size_t max_bytes) {
  static int8_t tab[256];
  static bool init = false;
  if (!init) {
    std::fill(std::begin(tab), std::end(tab), int8_t(-1));
    const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) tab[uint8_t(a[i])] = int8_t(i);
    init = true;
  }
  std::vector<uint8_t> out;
  out.reserve(s.size() / 4 * 3);
  uint32_t acc = 0;
  int bits = 0;
  for (char c : s) {
    if (c == '=' || c == '\n' || c == '\r' || c == ' ') continue;
    int8_t v = tab[uint8_t(c)];
    if (v < 0) fail("invalid base64 data");
    acc = (acc << 6) | uint32_t(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(uint8_t((acc >> bits) & 0xFF));
      if (out.size() > max_bytes) fail("data URI exceeds the size limit");
    }
  }
  return out;
}

std::string percent_decode(const std::string& s) {
  std::string r;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() + 0 && std::isxdigit(uint8_t(s[i + 1])) && std::isxdigit(uint8_t(s[i + 2]))) {
      r += char(std::stoi(s.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      r += s[i];
    }
  }
  return r;
}

// Resolve a relative path under base_dir, refusing anything that could escape it.
std::string safe_join(const std::string& base, const std::string& rel_raw) {
  std::string rel = percent_decode(rel_raw);
  if (rel.empty()) fail("empty uri");
  if (rel.find('\0') != std::string::npos) fail("uri contains NUL");
  if (rel.find(':') != std::string::npos) fail("uri '" + rel_raw + "' has a scheme or drive letter; only relative paths are allowed");
  if (rel[0] == '/' || rel[0] == '\\') fail("uri '" + rel_raw + "' is absolute");
  if (rel.find('\\') != std::string::npos) fail("uri '" + rel_raw + "' contains a backslash");
  size_t i = 0;
  while (i <= rel.size()) {
    size_t j = rel.find('/', i);
    if (j == std::string::npos) j = rel.size();
    if (rel.compare(i, j - i, "..") == 0) fail("uri '" + rel_raw + "' escapes the model directory");
    i = j + 1;
  }
  if (base.empty()) return rel;
  return base.back() == '/' || base.back() == '\\' ? base + rel : base + "/" + rel;
}

std::vector<uint8_t> read_file(const std::string& path, size_t max_bytes) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) fail("cannot open '" + path + "'");
  std::streamoff n = f.tellg();
  if (n < 0 || size_t(n) > max_bytes) fail("'" + path + "' exceeds the size limit");
  std::vector<uint8_t> d(static_cast<size_t>(n));
  f.seekg(0);
  if (n > 0 && !f.read(reinterpret_cast<char*>(d.data()), n)) fail("cannot read '" + path + "'");
  return d;
}

std::vector<uint8_t> load_uri(const std::string& uri, const LoadOptions& opt, std::string* mime_out = nullptr, std::vector<std::string>* files = nullptr) {
  if (uri.compare(0, 5, "data:") == 0) {
    size_t comma = uri.find(',');
    if (comma == std::string::npos) fail("malformed data URI");
    std::string head = uri.substr(5, comma - 5);
    const std::string tag = ";base64";
    if (head.size() < tag.size() || head.compare(head.size() - tag.size(), tag.size(), tag) != 0) fail("only base64 data URIs are supported");
    if (mime_out) *mime_out = head.substr(0, head.size() - tag.size());
    return base64_decode(uri.substr(comma + 1), opt.max_bytes);
  }
  if (!opt.allow_external_files) fail("external file '" + uri + "' is not allowed by the load options");
  const std::string path = safe_join(opt.base_dir, uri);
  std::vector<uint8_t> bytes = read_file(path, opt.max_bytes);
  if (files) files->push_back(path);
  return bytes;
}

// ---- matrices ------------------------------------------------------------------------------------------------------------------

void mat_mul(const float* a, const float* b, float* out) {  // out = a * b, column-major
  float r[16];
  for (int c = 0; c < 4; ++c)
    for (int rr = 0; rr < 4; ++rr) {
      float s = 0;
      for (int k = 0; k < 4; ++k) s += a[k * 4 + rr] * b[c * 4 + k];
      r[c * 4 + rr] = s;
    }
  std::memcpy(out, r, sizeof r);
}

void compose_trs(const float* t, const float* q_in, const float* s, float* m) {
  float q[4] = {q_in[0], q_in[1], q_in[2], q_in[3]};
  float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (len > 0) for (float& c : q) c /= len; else { q[0] = q[1] = q[2] = 0; q[3] = 1; }
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),   // column 0
                      2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),   // column 1
                      2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};  // column 2
  for (int c = 0; c < 3; ++c) {
    for (int rr = 0; rr < 3; ++rr) m[c * 4 + rr] = r[c * 3 + rr] * s[c];
    m[c * 4 + 3] = 0;
  }
  m[12] = t[0]; m[13] = t[1]; m[14] = t[2]; m[15] = 1;
}

// ---- document loader -------------------------------------------------------------------------------------------------------------

struct BufferView { size_t buffer, offset, length, stride; };

struct Loader {
  const LoadOptions& opt;
  Value doc;
  std::vector<std::vector<uint8_t>> buffers;
  std::vector<BufferView> views;
  std::vector<uint8_t> glb_bin;
  bool have_glb_bin = false;
  Asset out;

  explicit Loader(const LoadOptions& o) : opt(o) {}

  // ---- accessors ----
  struct Acc {
    int view = -1;
    size_t offset = 0, count = 0;
    uint32_t ctype = 0;
    bool normalized = false;
    int ncomp = 0;
    const Value* sparse = nullptr;
  };

  static size_t csize(uint32_t ct) {
    switch (ct) {
      case 5120: case 5121: return 1;
      case 5122: case 5123: return 2;
      case 5125: case 5126: return 4;
      default: fail("invalid accessor componentType " + std::to_string(ct));
    }
  }

  static int ncomp_of(const std::string& t) {
    if (t == "SCALAR") return 1;
    if (t == "VEC2") return 2;
    if (t == "VEC3") return 3;
    if (t == "VEC4") return 4;
    if (t == "MAT4") return 16;  // only skin inverse bind matrices read this (float32, tightly packed)
    fail("unsupported accessor type '" + t + "' for mesh data");
  }

  Acc accessor(int64_t index) {
    const auto& arr = array(need(doc, "accessors", "document"), "accessors");
    const Value& a = arr[index_in(index, arr.size(), "accessor")];
    Acc r;
    r.view = int(int_or(a, "bufferView", -1, "accessor.bufferView"));
    r.offset = size_t(std::max<int64_t>(0, int_or(a, "byteOffset", 0, "accessor.byteOffset")));
    r.ctype = uint32_t(integer(need(a, "componentType", "accessor"), "accessor.componentType"));
    r.normalized = bool_or(a, "normalized", false);
    int64_t cnt = integer(need(a, "count", "accessor"), "accessor.count");
    if (cnt < 0 || cnt > int64_t(std::numeric_limits<int32_t>::max())) fail("accessor.count out of range");
    r.count = size_t(cnt);
    r.ncomp = ncomp_of(need(a, "type", "accessor").is_string() ? need(a, "type", "accessor").as_string() : "");
    csize(r.ctype);
    if (r.normalized && (r.ctype == 5125 || r.ctype == 5126)) fail("accessor: 'normalized' is invalid for this componentType");
    r.sparse = get(a, "sparse");
    return r;
  }

  static float conv(const uint8_t* p, uint32_t ct, bool norm) {
    switch (ct) {
      case 5120: { int8_t v; std::memcpy(&v, p, 1); return norm ? std::max(float(v) / 127.f, -1.f) : float(v); }
      case 5121: { uint8_t v = *p; return norm ? float(v) / 255.f : float(v); }
      case 5122: { int16_t v; std::memcpy(&v, p, 2); return norm ? std::max(float(v) / 32767.f, -1.f) : float(v); }
      case 5123: { uint16_t v; std::memcpy(&v, p, 2); return norm ? float(v) / 65535.f : float(v); }
      case 5125: { uint32_t v; std::memcpy(&v, p, 4); return float(v); }
      default: { float v; std::memcpy(&v, p, 4); return v; }
    }
  }

  static uint32_t conv_u32(const uint8_t* p, uint32_t ct) {
    switch (ct) {
      case 5121: return *p;
      case 5123: { uint16_t v; std::memcpy(&v, p, 2); return v; }
      default: { uint32_t v; std::memcpy(&v, p, 4); return v; }
    }
  }

  // Pointer to element 0 and the stride, after validating that count elements fit in the view.
  const uint8_t* locate(int view, size_t acc_offset, size_t count, size_t elem_bytes, size_t* stride_out, const char* ctx) {
    const BufferView& v = views[index_in(view, views.size(), ctx)];
    size_t stride = v.stride ? v.stride : elem_bytes;
    if (stride < elem_bytes) fail(std::string(ctx) + ": byteStride smaller than the element");
    if (count > 0) {
      // acc_offset + (count-1)*stride + elem_bytes <= v.length, computed without overflow
      const size_t kMax = ~size_t(0);
      const size_t n1 = count - 1;
      bool bad = (stride != 0 && n1 > kMax / stride);
      size_t span = bad ? 0 : n1 * stride;
      bad = bad || span > kMax - elem_bytes;
      if (!bad) span += elem_bytes;
      bad = bad || span > kMax - acc_offset;
      if (!bad) span += acc_offset;
      if (bad || span > v.length)
        fail(std::string(ctx) + ": accessor reads past the end of its bufferView");
    }
    *stride_out = stride;
    return buffers[v.buffer].data() + v.offset + acc_offset;
  }

  // Float data with ncomp components per element, sparse substitution applied.
  std::vector<float> read_float(const Acc& a, int expect_comp, const char* ctx) {
    if (a.ncomp != expect_comp) fail(std::string(ctx) + ": expected a VEC" + std::to_string(expect_comp) + " accessor");
    std::vector<float> out(a.count * size_t(a.ncomp), 0.f);
    const size_t esz = csize(a.ctype);
    if (a.view >= 0) {
      size_t stride;
      // elements of 1/2-byte components inside VEC3 are padded to 4 bytes only for matrices; vectors are tightly packed
      const uint8_t* base = locate(a.view, a.offset, a.count, esz * size_t(a.ncomp), &stride, ctx);
      for (size_t i = 0; i < a.count; ++i)
        for (int c = 0; c < a.ncomp; ++c) out[i * size_t(a.ncomp) + size_t(c)] = conv(base + i * stride + size_t(c) * esz, a.ctype, a.normalized);
    }
    if (a.sparse) apply_sparse_float(*a.sparse, a, out, ctx);
    return out;
  }

  void apply_sparse_float(const Value& sp, const Acc& a, std::vector<float>& out, const char* ctx) {
    size_t n = size_t(integer(need(sp, "count", ctx), ctx));
    if (n > a.count) fail(std::string(ctx) + ": sparse count exceeds accessor count");
    const Value& si = need(sp, "indices", ctx);
    const Value& sv = need(sp, "values", ctx);
    uint32_t ict = uint32_t(integer(need(si, "componentType", ctx), ctx));
    if (ict != 5121 && ict != 5123 && ict != 5125) fail(std::string(ctx) + ": invalid sparse index type");
    size_t st1, st2;
    const size_t esz = csize(a.ctype);
    const uint8_t* ip = locate(int(integer(need(si, "bufferView", ctx), ctx)), size_t(int_or(si, "byteOffset", 0, ctx)), n, csize(ict), &st1, ctx);
    const uint8_t* vp = locate(int(integer(need(sv, "bufferView", ctx), ctx)), size_t(int_or(sv, "byteOffset", 0, ctx)), n, esz * size_t(a.ncomp), &st2, ctx);
    for (size_t k = 0; k < n; ++k) {
      uint32_t idx = conv_u32(ip + k * st1, ict);
      if (idx >= a.count) fail(std::string(ctx) + ": sparse index out of range");
      for (int c = 0; c < a.ncomp; ++c) out[size_t(idx) * size_t(a.ncomp) + size_t(c)] = conv(vp + k * st2 + size_t(c) * esz, a.ctype, a.normalized);
    }
  }

  std::vector<uint32_t> read_indices(const Acc& a) {
    if (a.ncomp != 1) fail("indices: expected a SCALAR accessor");
    if (a.ctype != 5121 && a.ctype != 5123 && a.ctype != 5125) fail("indices: componentType must be unsigned byte/short/int");
    std::vector<uint32_t> out(a.count, 0);
    if (a.view >= 0) {
      size_t stride;
      const uint8_t* base = locate(a.view, a.offset, a.count, csize(a.ctype), &stride, "indices");
      for (size_t i = 0; i < a.count; ++i) out[i] = conv_u32(base + i * stride, a.ctype);
    }
    return out;
  }

  // ---- stages ----
  void load_buffers() {
    const Value* bs = get(doc, "buffers");
    if (!bs) return;
    const auto& arr = array(*bs, "buffers");
    for (size_t i = 0; i < arr.size(); ++i) {
      const Value& b = arr[i];
      size_t len = size_t(std::max<int64_t>(0, integer(need(b, "byteLength", "buffer"), "buffer.byteLength")));
      if (len > opt.max_bytes) fail("buffer " + std::to_string(i) + " exceeds the size limit");
      std::vector<uint8_t> data;
      if (const Value* u = get(b, "uri")) {
        if (!u->is_string()) fail("buffer.uri must be a string");
        data = load_uri(u->as_string(), opt, nullptr, &out.files_read);
      } else if (i == 0 && have_glb_bin) {
        data = glb_bin;
      } else {
        fail("buffer " + std::to_string(i) + " has no uri and no GLB chunk");
      }
      if (data.size() < len) fail("buffer " + std::to_string(i) + " is smaller than its declared byteLength");
      buffers.push_back(std::move(data));
    }
  }

  void load_views() {
    const Value* vs = get(doc, "bufferViews");
    if (!vs) return;
    for (const Value& v : array(*vs, "bufferViews")) {
      BufferView bv;
      bv.buffer = index_in(integer(need(v, "buffer", "bufferView"), "bufferView.buffer"), buffers.size(), "bufferView.buffer");
      int64_t off = int_or(v, "byteOffset", 0, "bufferView.byteOffset");
      int64_t len = integer(need(v, "byteLength", "bufferView"), "bufferView.byteLength");
      int64_t stride = int_or(v, "byteStride", 0, "bufferView.byteStride");
      if (off < 0 || len < 0 || size_t(off) > buffers[bv.buffer].size() || size_t(len) > buffers[bv.buffer].size() - size_t(off))
        fail("bufferView exceeds its buffer");
      if (stride != 0 && (stride < 4 || stride > 252 || stride % 4)) fail("bufferView.byteStride must be 4..252 and a multiple of 4");
      bv.offset = size_t(off);
      bv.length = size_t(len);
      bv.stride = size_t(stride);
      views.push_back(bv);
    }
  }

  void load_images_and_textures() {
    if (const Value* is = get(doc, "images")) {
      for (const Value& i : array(*is, "images")) {
        Image img;
        img.name = str_or(i, "name");
        img.mime = str_or(i, "mimeType");
        if (const Value* u = get(i, "uri")) {
          if (!u->is_string()) fail("image.uri must be a string");
          std::string m;
          img.data = load_uri(u->as_string(), opt, &m, &out.files_read);
          if (img.mime.empty()) img.mime = m;
        } else if (const Value* bv = get(i, "bufferView")) {
          const BufferView& v = views[index_in(integer(*bv, "image.bufferView"), views.size(), "image.bufferView")];
          const uint8_t* p = buffers[v.buffer].data() + v.offset;
          img.data.assign(p, p + v.length);
        } else {
          fail("image has neither uri nor bufferView");
        }
        out.images.push_back(std::move(img));
      }
    }
    if (const Value* ss = get(doc, "samplers")) {
      for (const Value& s : array(*ss, "samplers")) {
        Sampler sm;
        sm.mag_filter = uint32_t(int_or(s, "magFilter", 0, "sampler"));
        sm.min_filter = uint32_t(int_or(s, "minFilter", 0, "sampler"));
        sm.wrap_s = uint32_t(int_or(s, "wrapS", 10497, "sampler"));
        sm.wrap_t = uint32_t(int_or(s, "wrapT", 10497, "sampler"));
        out.samplers.push_back(sm);
      }
    }
    if (const Value* ts = get(doc, "textures")) {
      for (const Value& t : array(*ts, "textures")) {
        Texture tx;
        int64_t src = int_or(t, "source", -1, "texture.source");
        if (const Value* ext = get(t, "extensions"))   // MSFT_texture_dds: a DDS version of the image, preferred when present
          if (const Value* dds = get(*ext, "MSFT_texture_dds")) {
            const int64_t s2 = int_or(*dds, "source", -1, "MSFT_texture_dds.source");
            if (s2 >= 0) src = s2;
          }
        if (src < 0) {
          out.warnings.push_back("texture without a source image (extension-provided formats are not supported)");
        } else {
          tx.image = int(index_in(src, out.images.size(), "texture.source"));
        }
        int64_t smp = int_or(t, "sampler", -1, "texture.sampler");
        if (smp >= 0) tx.sampler = int(index_in(smp, out.samplers.size(), "texture.sampler"));
        out.textures.push_back(tx);
      }
    }
  }

  TextureRef tex_ref(const Value* v, const char* ctx, const char* scale_key = nullptr) {
    TextureRef r;
    if (!v) return r;
    int64_t idx = integer(need(*v, "index", ctx), ctx);
    r.texture = int(index_in(idx, out.textures.size(), ctx));
    r.texcoord = int(int_or(*v, "texCoord", 0, ctx));
    if (r.texcoord < 0 || r.texcoord > 1) fail(std::string(ctx) + ": only TEXCOORD_0 and TEXCOORD_1 are supported");
    if (scale_key) r.scale = float(num_or(*v, scale_key, 1.0, ctx));
    if (const Value* ext = get(*v, "extensions"))
      if (const Value* tt = get(*ext, "KHR_texture_transform")) {
        r.transform.present = true;
        if (const Value* o = get(*tt, "offset")) floats(*o, r.transform.offset, 2, ctx);
        if (const Value* s = get(*tt, "scale")) floats(*s, r.transform.scale, 2, ctx);
        r.transform.rotation = float(num_or(*tt, "rotation", 0.0, ctx));
        if (const Value* tc = get(*tt, "texCoord")) r.texcoord = int(integer(*tc, ctx));
        if (r.texcoord < 0 || r.texcoord > 1) fail(std::string(ctx) + ": only TEXCOORD_0 and TEXCOORD_1 are supported");
      }
    return r;
  }

  void load_materials() {
    const Value* ms = get(doc, "materials");
    if (!ms) return;
    for (const Value& m : array(*ms, "materials")) {
      Material mat;
      mat.name = str_or(m, "name");
      if (const Value* pbr = get(m, "pbrMetallicRoughness")) {
        if (const Value* c = get(*pbr, "baseColorFactor")) floats(*c, mat.base_color, 4, "baseColorFactor");
        mat.metallic = float(num_or(*pbr, "metallicFactor", 1.0, "metallicFactor"));
        mat.roughness = float(num_or(*pbr, "roughnessFactor", 1.0, "roughnessFactor"));
        mat.base_color_tex = tex_ref(get(*pbr, "baseColorTexture"), "baseColorTexture");
        mat.metal_rough_tex = tex_ref(get(*pbr, "metallicRoughnessTexture"), "metallicRoughnessTexture");
      }
      mat.normal_tex = tex_ref(get(m, "normalTexture"), "normalTexture", "scale");
      mat.occlusion_tex = tex_ref(get(m, "occlusionTexture"), "occlusionTexture", "strength");
      mat.emissive_tex = tex_ref(get(m, "emissiveTexture"), "emissiveTexture");
      if (const Value* e = get(m, "emissiveFactor")) floats(*e, mat.emissive, 3, "emissiveFactor");
      std::string am = str_or(m, "alphaMode", "OPAQUE");
      if (am == "OPAQUE") mat.alpha_mode = AlphaMode::Opaque;
      else if (am == "MASK") mat.alpha_mode = AlphaMode::Mask;
      else if (am == "BLEND") mat.alpha_mode = AlphaMode::Blend;
      else fail("unknown alphaMode '" + am + "'");
      mat.alpha_cutoff = float(num_or(m, "alphaCutoff", 0.5, "alphaCutoff"));
      mat.double_sided = bool_or(m, "doubleSided", false);
      if (const Value* ext = get(m, "extensions")) {
        if (const Value* es = get(*ext, "KHR_materials_emissive_strength")) {
          float k = float(num_or(*es, "emissiveStrength", 1.0, "emissiveStrength"));
          for (float& c : mat.emissive) c *= k;
        }
        if (get(*ext, "KHR_materials_unlit")) mat.unlit = true;
      }
      out.materials.push_back(std::move(mat));
    }
  }

  void generate_normals(Primitive& p) {
    p.normals.assign(p.positions.size(), 0.f);
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
      const uint32_t i0 = p.indices[t], i1 = p.indices[t + 1], i2 = p.indices[t + 2];
      const float* a = &p.positions[size_t(i0) * 3];
      const float* b = &p.positions[size_t(i1) * 3];
      const float* c = &p.positions[size_t(i2) * 3];
      const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
      const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
      const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};  // area-weighted
      for (uint32_t i : {i0, i1, i2})
        for (int k = 0; k < 3; ++k) p.normals[size_t(i) * 3 + size_t(k)] += n[k];
    }
    for (size_t v = 0; v < p.normals.size(); v += 3) {
      float* n = &p.normals[v];
      float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (l > 0) { n[0] /= l; n[1] /= l; n[2] /= l; } else { n[0] = 0; n[1] = 1; n[2] = 0; }
    }
    p.normals_generated = true;
  }

  void load_meshes() {
    const Value* ms = get(doc, "meshes");
    if (!ms) return;
    size_t mi = 0;
    for (const Value& m : array(*ms, "meshes")) {
      Mesh mesh;
      mesh.name = str_or(m, "name");
      const auto& prims = array(need(m, "primitives", "mesh"), "mesh.primitives");
      for (const Value& pv : prims) {
        const int64_t mode = int_or(pv, "mode", 4, "primitive.mode");
        if (mode < 4 || mode > 6) {
          out.warnings.push_back("mesh " + std::to_string(mi) + ": skipped a points/lines primitive");
          continue;
        }
        const Value& attrs = need(pv, "attributes", "primitive");
        if (!attrs.is_object()) fail("primitive.attributes must be an object");
        Primitive p;
        const Value* pos = get(attrs, "POSITION");
        if (!pos) fail("primitive without POSITION");
        Acc pa = accessor(integer(*pos, "POSITION"));
        p.positions = read_float(pa, 3, "POSITION");
        const size_t vc = pa.count;
        auto optional_attr = [&](const char* name, int comps, std::vector<float>& dst) {
          const Value* v = get(attrs, name);
          if (!v) return;
          Acc a = accessor(integer(*v, name));
          if (a.count != vc) fail(std::string(name) + " count differs from POSITION");
          dst = read_float(a, comps, name);
        };
        optional_attr("NORMAL", 3, p.normals);
        optional_attr("TANGENT", 4, p.tangents);
        optional_attr("TEXCOORD_0", 2, p.uv0);
        optional_attr("TEXCOORD_1", 2, p.uv1);
        if (get(attrs, "JOINTS_1")) out.warnings.push_back("mesh " + std::to_string(mi) + ": only the first 4 joint influences per vertex are used");
        if (const Value* jv = get(attrs, "JOINTS_0")) {
          Acc ja = accessor(integer(*jv, "JOINTS_0"));
          if (ja.count != vc) fail("JOINTS_0 count differs from POSITION");
          if (ja.normalized || (ja.ctype != 5121 && ja.ctype != 5123)) fail("JOINTS_0 must be unsigned byte or unsigned short");
          if (ja.ncomp != 4) fail("JOINTS_0 must be a VEC4 accessor");
          const std::vector<float> jf = read_float(ja, 4, "JOINTS_0");  // exact for 16-bit values
          const Value* wv = get(attrs, "WEIGHTS_0");
          if (!wv) fail("JOINTS_0 without WEIGHTS_0");
          Acc wa = accessor(integer(*wv, "WEIGHTS_0"));
          if (wa.count != vc) fail("WEIGHTS_0 count differs from POSITION");
          p.weights = read_float(wa, 4, "WEIGHTS_0");
          p.joints.resize(vc * 4);
          for (size_t i = 0; i < vc; ++i) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) {
              p.joints[i * 4 + size_t(k)] = uint16_t(jf[i * 4 + size_t(k)]);
              float& w = p.weights[i * 4 + size_t(k)];
              if (!(w > 0.f)) w = 0.f;  // also rejects NaN
              sum += w;
            }
            if (sum > 1e-8f) for (int k = 0; k < 4; ++k) p.weights[i * 4 + size_t(k)] /= sum;
            else { p.weights[i * 4] = 1.f; p.joints[i * 4] = 0; }
          }
        }
        if (const Value* c = get(attrs, "COLOR_0")) {
          Acc a = accessor(integer(*c, "COLOR_0"));
          if (a.count != vc) fail("COLOR_0 count differs from POSITION");
          if (a.ncomp == 4) p.colors = read_float(a, 4, "COLOR_0");
          else {
            std::vector<float> rgb = read_float(a, 3, "COLOR_0");
            p.colors.resize(vc * 4);
            for (size_t i = 0; i < vc; ++i) {
              for (int k = 0; k < 3; ++k) p.colors[i * 4 + size_t(k)] = rgb[i * 3 + size_t(k)];
              p.colors[i * 4 + 3] = 1.f;
            }
          }
        }
        if (const Value* tv = get(pv, "targets")) {
          for (const Value& t : array(*tv, "primitive.targets")) {
            if (!t.is_object()) fail("primitive.targets entries must be objects");
            MorphTarget mt;
            auto delta = [&](const char* name, std::vector<float>& dst) {
              const Value* v = get(t, name);
              if (!v) return;
              Acc a = accessor(integer(*v, name));
              if (a.count != vc) fail(std::string("morph target ") + name + " count differs from POSITION");
              dst = read_float(a, 3, name);
              for (float f : dst) if (!std::isfinite(f)) fail(std::string("morph target ") + name + ": non-finite value");
            };
            delta("POSITION", mt.positions);
            delta("NORMAL", mt.normals);
            if (get(t, "TANGENT")) out.warnings.push_back("mesh " + std::to_string(mi) + ": morph target tangents are ignored");
            p.targets.push_back(std::move(mt));
          }
          if (!mesh.primitives.empty() && mesh.primitives[0].targets.size() != p.targets.size()) fail("primitives of one mesh have different morph target counts");
          if (p.targets.size() > 64) fail("too many morph targets (limit 64)");
        } else if (!mesh.primitives.empty() && !mesh.primitives[0].targets.empty()) {
          fail("primitives of one mesh have different morph target counts");
        }
        // indices -> triangle list
        std::vector<uint32_t> idx;
        if (const Value* iv = get(pv, "indices")) idx = read_indices(accessor(integer(*iv, "indices")));
        else { idx.resize(vc); for (size_t i = 0; i < vc; ++i) idx[i] = uint32_t(i); }
        for (uint32_t i : idx) if (i >= vc) fail("index " + std::to_string(i) + " out of range for " + std::to_string(vc) + " vertices");
        if (mode == 4) {
          if (idx.size() % 3) fail("triangle index count is not a multiple of 3");
          p.indices = std::move(idx);
        } else if (mode == 5) {  // strip: alternate winding
          for (size_t i = 0; i + 2 < idx.size(); ++i) {
            if (i & 1) { p.indices.push_back(idx[i + 1]); p.indices.push_back(idx[i]); }
            else { p.indices.push_back(idx[i]); p.indices.push_back(idx[i + 1]); }
            p.indices.push_back(idx[i + 2]);
          }
        } else {  // fan
          for (size_t i = 1; i + 1 < idx.size(); ++i) { p.indices.push_back(idx[0]); p.indices.push_back(idx[i]); p.indices.push_back(idx[i + 1]); }
        }
        if (p.normals.empty()) generate_normals(p);
        int64_t mat = int_or(pv, "material", -1, "primitive.material");
        p.material = mat < 0 ? -1 : int(index_in(mat, out.materials.size(), "primitive.material"));
        mesh.primitives.push_back(std::move(p));
      }
      if (const Value* wv = get(m, "weights")) {
        for (const Value& w : array(*wv, "mesh.weights")) mesh.weights.push_back(float(number(w, "mesh.weights")));
        if (mesh.weights.size() > mesh.target_count()) fail("mesh.weights has more entries than the mesh has morph targets");
        mesh.weights.resize(mesh.target_count(), 0.f);
      }
      out.meshes.push_back(std::move(mesh));
      ++mi;
    }
  }

  void load_nodes_and_scenes() {
    if (const Value* cs = get(doc, "cameras")) {
      for (const Value& c : array(*cs, "cameras")) {
        Camera cam;
        cam.name = str_or(c, "name");
        std::string type = str_or(c, "type");
        if (type == "perspective") {
          const Value& p = need(c, "perspective", "camera");
          cam.perspective = true;
          cam.yfov = float(number(need(p, "yfov", "camera"), "yfov"));
          cam.aspect = float(num_or(p, "aspectRatio", 0.0, "aspectRatio"));
          cam.znear = float(number(need(p, "znear", "camera"), "znear"));
          cam.zfar = float(num_or(p, "zfar", 0.0, "zfar"));
        } else if (type == "orthographic") {
          const Value& o = need(c, "orthographic", "camera");
          cam.perspective = false;
          cam.xmag = float(number(need(o, "xmag", "camera"), "xmag"));
          cam.ymag = float(number(need(o, "ymag", "camera"), "ymag"));
          cam.znear = float(num_or(o, "znear", 0.1, "znear"));
          cam.zfar = float(number(need(o, "zfar", "camera"), "zfar"));
        } else {
          fail("unknown camera type '" + type + "'");
        }
        out.cameras.push_back(cam);
      }
    }
    if (const Value* ext = get(doc, "extensions"))
      if (const Value* kl = get(*ext, "KHR_lights_punctual"))
        if (const Value* ls = get(*kl, "lights"))
          for (const Value& l : array(*ls, "lights")) {
            Light light;
            light.name = str_or(l, "name");
            const std::string type = str_or(l, "type");
            if (type == "directional") light.type = 0;
            else if (type == "point") light.type = 1;
            else if (type == "spot") light.type = 2;
            else fail("unknown light type '" + type + "'");
            if (const Value* c = get(l, "color")) floats(*c, light.color, 3, "light.color");
            light.intensity = float(num_or(l, "intensity", 1.0, "light.intensity"));
            light.range = float(num_or(l, "range", 0.0, "light.range"));
            if (const Value* sp = get(l, "spot")) {
              light.inner_cone = float(num_or(*sp, "innerConeAngle", 0.0, "innerConeAngle"));
              light.outer_cone = float(num_or(*sp, "outerConeAngle", 0.7853982, "outerConeAngle"));
            }
            out.lights.push_back(light);
          }
    if (const Value* ns = get(doc, "nodes")) {
      const auto& arr = array(*ns, "nodes");
      for (const Value& n : arr) {
        Node node;
        node.name = str_or(n, "name");
        int64_t mesh = int_or(n, "mesh", -1, "node.mesh");
        if (mesh >= 0) node.mesh = int(index_in(mesh, out.meshes.size(), "node.mesh"));
        int64_t cam = int_or(n, "camera", -1, "node.camera");
        if (cam >= 0) node.camera = int(index_in(cam, out.cameras.size(), "node.camera"));
        if (const Value* ext = get(n, "extensions"))
          if (const Value* kl = get(*ext, "KHR_lights_punctual")) {
            int64_t li = int_or(*kl, "light", -1, "node.light");
            if (li >= 0) node.light = int(index_in(li, out.lights.size(), "node.light"));
          }
        if (const Value* wv = get(n, "weights")) {
          for (const Value& w : array(*wv, "node.weights")) node.weights.push_back(float(number(w, "node.weights")));
        }
        node.skin = int(int_or(n, "skin", -1, "node.skin"));  // validated against the skin list once that is loaded
        if (const Value* m = get(n, "matrix")) {
          floats(*m, node.local, 16, "node.matrix");
          node.has_matrix = true;
        } else {
          if (const Value* t = get(n, "translation")) floats(*t, node.translation, 3, "node.translation");
          if (const Value* r = get(n, "rotation")) floats(*r, node.rotation, 4, "node.rotation");
          if (const Value* s = get(n, "scale")) floats(*s, node.scale, 3, "node.scale");
          compose_trs(node.translation, node.rotation, node.scale, node.local);
        }
        if (const Value* ch = get(n, "children"))
          for (const Value& c : array(*ch, "node.children")) node.children.push_back(int(index_in(integer(c, "node.children"), arr.size(), "node.children")));
        out.nodes.push_back(std::move(node));
      }
      for (size_t i = 0; i < out.nodes.size(); ++i)
        for (int c : out.nodes[i].children) {
          if (size_t(c) == i) fail("node is its own child");
          if (out.nodes[size_t(c)].parent >= 0) fail("node " + std::to_string(c) + " has more than one parent");
          out.nodes[size_t(c)].parent = int(i);
        }
    }
    if (const Value* ss = get(doc, "scenes")) {
      for (const Value& s : array(*ss, "scenes")) {
        Scene sc;
        sc.name = str_or(s, "name");
        if (const Value* nv = get(s, "nodes"))
          for (const Value& n : array(*nv, "scene.nodes")) {
            size_t idx = index_in(integer(n, "scene.nodes"), out.nodes.size(), "scene.nodes");
            if (out.nodes[idx].parent >= 0) fail("scene root node " + std::to_string(idx) + " has a parent");
            sc.roots.push_back(int(idx));
          }
        out.scenes.push_back(std::move(sc));
      }
    }
    int64_t ds = int_or(doc, "scene", 0, "scene");
    if (!out.scenes.empty()) out.default_scene = int(index_in(ds, out.scenes.size(), "scene"));
  }

  void load_skins() {
    for (Node& n : out.nodes)
      if (n.skin >= 0) {
        const Value* ss = get(doc, "skins");
        if (!ss || size_t(n.skin) >= array(*ss, "skins").size()) fail("node.skin index out of range");
        if (n.mesh < 0) { out.warnings.push_back("node '" + n.name + "': a skin on a node without a mesh is ignored"); n.skin = -1; }
      }
    const Value* ss = get(doc, "skins");
    if (!ss) return;
    for (const Value& sv : array(*ss, "skins")) {
      Skin sk;
      sk.name = str_or(sv, "name");
      for (const Value& j : array(need(sv, "joints", "skin"), "skin.joints"))
        sk.joints.push_back(int(index_in(integer(j, "skin.joints"), out.nodes.size(), "skin.joints")));
      if (sk.joints.empty()) fail("skin without joints");
      if (sk.joints.size() > 65535) fail("skin has too many joints");
      int64_t sel = int_or(sv, "skeleton", -1, "skin.skeleton");
      if (sel >= 0) sk.skeleton = int(index_in(sel, out.nodes.size(), "skin.skeleton"));
      sk.inverse_bind.assign(sk.joints.size() * 16, 0.f);
      for (size_t j = 0; j < sk.joints.size(); ++j) sk.inverse_bind[j * 16] = sk.inverse_bind[j * 16 + 5] = sk.inverse_bind[j * 16 + 10] = sk.inverse_bind[j * 16 + 15] = 1.f;
      int64_t ib = int_or(sv, "inverseBindMatrices", -1, "skin.inverseBindMatrices");
      if (ib >= 0) {
        Acc a = accessor(ib);
        if (a.count < sk.joints.size()) fail("skin.inverseBindMatrices has fewer entries than joints");
        if (a.ctype != 5126 || a.ncomp != 16) fail("skin.inverseBindMatrices must be a float MAT4 accessor");
        const std::vector<float> m = read_float(a, 16, "inverseBindMatrices");
        for (float v : m) if (!std::isfinite(v)) fail("skin.inverseBindMatrices: non-finite value");
        std::copy(m.begin(), m.begin() + std::ptrdiff_t(sk.joints.size() * 16), sk.inverse_bind.begin());
      }
      out.skins.push_back(std::move(sk));
    }
  }

  void load_animations() {
    const Value* as = get(doc, "animations");
    if (!as) return;
    size_t ai = 0;
    for (const Value& av : array(*as, "animations")) {
      Animation an;
      an.name = str_or(av, "name");
      struct RawSampler { int in, out; AnimInterp interp; };
      std::vector<RawSampler> rs;
      for (const Value& sv : array(need(av, "samplers", "animation"), "animation.samplers")) {
        RawSampler r;
        r.in = int(integer(need(sv, "input", "animation.sampler"), "sampler.input"));
        r.out = int(integer(need(sv, "output", "animation.sampler"), "sampler.output"));
        const std::string mode = str_or(sv, "interpolation", "LINEAR");
        if (mode == "LINEAR") r.interp = AnimInterp::Linear;
        else if (mode == "STEP") r.interp = AnimInterp::Step;
        else if (mode == "CUBICSPLINE") r.interp = AnimInterp::CubicSpline;
        else fail("animation sampler: unknown interpolation '" + mode + "'");
        rs.push_back(r);
      }
      std::vector<int> sampler_slot(rs.size(), -1);  // raw sampler -> an.samplers index (decoded on first use, per component count)
      for (const Value& cv : array(need(av, "channels", "animation"), "animation.channels")) {
        const size_t si = index_in(integer(need(cv, "sampler", "animation.channel"), "channel.sampler"), rs.size(), "channel.sampler");
        const Value& target = need(cv, "target", "animation.channel");
        const int64_t node = int_or(target, "node", -1, "target.node");
        const std::string path = str_or(target, "path");
        if (node < 0) continue;  // extension-defined target: nothing to animate
        AnimChannel ch;
        ch.node = int(index_in(node, out.nodes.size(), "target.node"));
        if (path == "translation") ch.path = AnimPath::Translation;
        else if (path == "rotation") ch.path = AnimPath::Rotation;
        else if (path == "scale") ch.path = AnimPath::Scale;
        else if (path == "weights") ch.path = AnimPath::Weights;
        else {
          out.warnings.push_back("animation " + std::to_string(ai) + ": '" + path + "' channels are not supported (ignored)");
          continue;
        }
        int comps = ch.path == AnimPath::Rotation ? 4 : 3;
        if (ch.path == AnimPath::Weights) {
          const Node& tn = out.nodes[size_t(ch.node)];
          const size_t nt = tn.mesh >= 0 ? out.meshes[size_t(tn.mesh)].target_count() : 0;
          if (nt == 0) { out.warnings.push_back("animation " + std::to_string(ai) + ": a weights channel on a node without morph targets is ignored"); continue; }
          comps = int(nt);
        }
        const bool wsamp = ch.path == AnimPath::Weights;
        if (sampler_slot[si] >= 0 && (an.samplers[size_t(sampler_slot[si])].comps != comps || an.samplers[size_t(sampler_slot[si])].weights != wsamp)) sampler_slot[si] = -1;  // shared across path kinds: decode again
        if (sampler_slot[si] < 0) {
          AnimSampler s;
          s.interp = rs[si].interp;
          s.comps = comps;
          s.weights = wsamp;
          Acc ia = accessor(rs[si].in);
          s.times = read_float(ia, 1, "animation input");
          Acc oa = accessor(rs[si].out);
          s.values = read_float(oa, wsamp ? 1 : comps, "animation output");
          const size_t per_key = s.interp == AnimInterp::CubicSpline ? 3 : 1;
          if (s.times.empty()) fail("animation sampler without keyframes");
          if (s.values.size() != s.times.size() * per_key * size_t(comps)) fail("animation sampler: output count does not match the keyframes");
          for (size_t k = 0; k < s.times.size(); ++k) {
            if (!std::isfinite(s.times[k]) || s.times[k] < 0.f) fail("animation sampler: invalid time");
            if (k && !(s.times[k] > s.times[k - 1])) fail("animation sampler: times must be strictly increasing");
          }
          for (float v : s.values) if (!std::isfinite(v)) fail("animation sampler: non-finite value");
          an.duration = std::max(an.duration, s.times.back());
          an.samplers.push_back(std::move(s));
          sampler_slot[si] = int(an.samplers.size()) - 1;
        }
        ch.sampler = sampler_slot[si];
        an.channels.push_back(ch);
      }
      out.animations.push_back(std::move(an));
      ++ai;
    }
  }

  void check_extensions() {
    static const char* supported[] = {"KHR_materials_emissive_strength", "KHR_materials_unlit", "KHR_texture_transform", "KHR_mesh_quantization", "KHR_lights_punctual", "MSFT_texture_dds"};
    auto known = [&](const std::string& e) { for (auto* s : supported) if (e == s) return true; return false; };
    if (const Value* req = get(doc, "extensionsRequired"))
      for (const Value& e : array(*req, "extensionsRequired"))
        if (!e.is_string() || !known(e.as_string())) fail("the model requires the unsupported extension '" + (e.is_string() ? e.as_string() : std::string("?")) + "'");
    if (const Value* used = get(doc, "extensionsUsed"))
      for (const Value& e : array(*used, "extensionsUsed"))
        if (e.is_string() && !known(e.as_string())) out.warnings.push_back("extension '" + e.as_string() + "' is used but not supported; ignored");
  }

  Asset run() {
    const Value* asset = get(doc, "asset");
    if (!doc.is_object() || !asset || !asset->is_object()) fail("missing 'asset' object");
    std::string ver = str_or(*asset, "version");
    if (ver.empty() || ver[0] != '2') fail("unsupported glTF version '" + ver + "' (need 2.x)");
    check_extensions();
    load_buffers();
    load_views();
    load_images_and_textures();
    load_materials();
    load_meshes();
    load_nodes_and_scenes();
    for (Node& n : out.nodes) {
      for (float w : n.weights) if (!std::isfinite(w)) fail("node.weights: non-finite value");
      if (n.weights.empty()) continue;
      const size_t nt = n.mesh >= 0 ? out.meshes[size_t(n.mesh)].target_count() : 0;
      if (n.weights.size() != nt) fail("node.weights must have one entry per morph target of the node's mesh");
    }
    load_skins();
    load_animations();
    return std::move(out);
  }
};

uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }  // GLB is little-endian

}  // namespace

std::vector<float> Asset::world_matrices(int scene) const {
  std::vector<float> w(nodes.size() * 16, 0.f);
  for (size_t i = 0; i < nodes.size(); ++i) { w[i * 16] = w[i * 16 + 5] = w[i * 16 + 10] = w[i * 16 + 15] = 1.f; }
  if (scene < 0 || size_t(scene) >= scenes.size()) return w;
  std::vector<std::pair<int, int>> stack;  // (node, parent)
  for (int r : scenes[size_t(scene)].roots) stack.push_back({r, -1});
  while (!stack.empty()) {
    auto [n, p] = stack.back();
    stack.pop_back();
    const Node& node = nodes[size_t(n)];
    if (p < 0) std::memcpy(&w[size_t(n) * 16], node.local, sizeof node.local);
    else mat_mul(&w[size_t(p) * 16], node.local, &w[size_t(n) * 16]);
    for (int c : node.children) stack.push_back({c, n});
  }
  return w;
}

Asset load_memory(const void* data, size_t size, const LoadOptions& opt) {
  const uint8_t* d = static_cast<const uint8_t*>(data);
  if (!d || size == 0) throw GltfError("gltf: empty input");
  Loader L(opt);
  try {
    std::string json_text;
    if (size >= 12 && rd32(d) == 0x46546C67u) {  // "glTF"
      if (rd32(d + 4) != 2) fail("unsupported GLB version");
      const uint32_t total = rd32(d + 8);
      if (total > size || total < 12) fail("GLB length field is inconsistent with the file size");
      size_t pos = 12;
      bool have_json = false;
      while (pos + 8 <= total) {
        const uint32_t len = rd32(d + pos), type = rd32(d + pos + 4);
        pos += 8;
        if (len > total - pos) fail("GLB chunk exceeds the file");
        if (type == 0x4E4F534Au && !have_json) { json_text.assign(reinterpret_cast<const char*>(d + pos), len); have_json = true; }
        else if (type == 0x004E4942u && !L.have_glb_bin) { L.glb_bin.assign(d + pos, d + pos + len); L.have_glb_bin = true; }
        pos += (size_t(len) + 3) & ~size_t(3);
      }
      if (!have_json) fail("GLB has no JSON chunk");
    } else {
      json_text.assign(reinterpret_cast<const char*>(d), size);
    }
    L.doc = json::Value::parse(json_text);
    return L.run();
  } catch (const json::ParseError& e) {
    throw GltfError(std::string("gltf: ") + e.what());
  }
}

Asset load_file(const std::string& path, LoadOptions opt) {
  std::vector<uint8_t> bytes = read_file(path, opt.max_bytes);
  if (opt.base_dir.empty()) {
    size_t s = path.find_last_of("/\\");
    opt.base_dir = s == std::string::npos ? std::string() : path.substr(0, s);
  }
  Asset a = load_memory(bytes.data(), bytes.size(), opt);
  a.files_read.insert(a.files_read.begin(), path);
  return a;
}

}  // namespace ignis::gltf
