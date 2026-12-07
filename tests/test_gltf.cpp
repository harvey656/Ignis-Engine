#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "asset/gltf.h"
#include "asset/image.h"
#include "check.h"
using namespace ignis;
using namespace ignis::gltf;

static const uint8_t kPng[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xb6, 0x0d, 0x24, 0x00, 0x00, 0x00, 0x13, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x0c, 0x81, 0x34, 0x08, 0x34, 0x00, 0x00, 0x49, 0x49, 0x09, 0x78, 0x28, 0xa0, 0xdb, 0x77, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

static std::string b64(const std::vector<uint8_t>& d) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < d.size(); i += 3) {
    uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < d.size() ? uint32_t(d[i + 1]) << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    o += t[v >> 18 & 63];
    o += t[v >> 12 & 63];
    o += i + 1 < d.size() ? t[v >> 6 & 63] : '=';
    o += i + 2 < d.size() ? t[v & 63] : '=';
  }
  return o;
}
template <class T>
static void put(std::vector<uint8_t>& b, T v) { const uint8_t* p = reinterpret_cast<const uint8_t*>(&v); b.insert(b.end(), p, p + sizeof v); }
static void pad4(std::vector<uint8_t>& b) { while (b.size() % 4) b.push_back(0); }

static bool throws(const std::string& json, const LoadOptions& o = {}) {
  try { load_memory(json.data(), json.size(), o); } catch (const GltfError&) { return true; }
  return false;
}

// One CCW triangle in the XY plane, uint16 indices; returns {json prefix pieces} via parameters.
static std::vector<uint8_t> tri_buffer() {
  std::vector<uint8_t> b;
  for (float f : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f}) put(b, f);  // 36 bytes of positions
  for (uint16_t i : {0, 1, 2}) put(b, i);                                  // 6 bytes of indices
  pad4(b);
  return b;
}
static std::string tri_doc(const std::string& uri_buf, const std::string& extra_top = "", const std::string& mesh_extra = "",
                           const std::string& prim_extra = "") {
  return R"({"asset":{"version":"2.0"},)" + extra_top + R"("scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1)" + prim_extra + R"(}])" + mesh_extra + R"(}],
    "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
                 {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],
    "bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],
    "buffers":[{"byteLength":44)" + uri_buf + R"(}]})";
}

int main() {
  const auto tri = tri_buffer();
  const std::string tri_uri = R"(,"uri":"data:application/octet-stream;base64,)" + b64(tri) + "\"";

  // ---- basic triangle: embedded buffer, generated normals ----
  {
    Asset a = load_memory(tri_doc(tri_uri).data(), tri_doc(tri_uri).size());
    CHECK(a.meshes.size() == 1 && a.meshes[0].primitives.size() == 1 && a.nodes.size() == 1);
    const Primitive& p = a.meshes[0].primitives[0];
    CHECK(p.vertex_count() == 3 && p.indices.size() == 3 && p.positions[3] == 1.f && p.positions[7] == 1.f);
    CHECK(p.normals_generated && p.normals.size() == 9);
    for (int v = 0; v < 3; ++v) CHECK(std::fabs(p.normals[size_t(v) * 3 + 2] - 1.f) < 1e-6f);  // CCW in XY => +Z
    CHECK(a.scenes.size() == 1 && a.scenes[0].roots.size() == 1 && a.warnings.empty());
  }

  // ---- interleaved + normalized + sparse + strip/fan + vertex colours ----
  {
    std::vector<uint8_t> b;
    // 4 vertices interleaved: pos(float3) + uv(u8 normalized x2) + 2 pad = 16 bytes stride
    const float pos[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
    const uint8_t uv[4][2] = {{0, 0}, {255, 0}, {0, 255}, {255, 255}};
    for (int i = 0; i < 4; ++i) {
      for (float f : pos[i]) put(b, f);
      b.push_back(uv[i][0]); b.push_back(uv[i][1]); b.push_back(0); b.push_back(0);
    }
    const size_t idx_off = b.size();
    for (uint8_t i : {0, 1, 2, 3}) b.push_back(i);  // strip indices (u8)
    pad4(b);
    const size_t sp_idx_off = b.size();
    put<uint8_t>(b, 2); pad4(b);                    // sparse index: vertex 2
    const size_t sp_val_off = b.size();
    for (float f : {5.f, 6.f, 7.f}) put(b, f);      // sparse value for vertex 2
    const size_t total = b.size();
    std::string doc = R"({"asset":{"version":"2.0"},"meshes":[
      {"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"mode":5}]},
      {"primitives":[{"attributes":{"POSITION":3},"indices":2,"mode":6}]}],
      "accessors":[
        {"bufferView":0,"componentType":5126,"count":4,"type":"VEC3"},
        {"bufferView":0,"byteOffset":12,"componentType":5121,"normalized":true,"count":4,"type":"VEC2"},
        {"bufferView":1,"componentType":5121,"count":4,"type":"SCALAR"},
        {"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",
         "sparse":{"count":1,"indices":{"bufferView":2,"componentType":5121},"values":{"bufferView":3}}}],
      "bufferViews":[{"buffer":0,"byteLength":64,"byteStride":16},
                     {"buffer":0,"byteOffset":)" + std::to_string(idx_off) + R"(,"byteLength":4},
                     {"buffer":0,"byteOffset":)" + std::to_string(sp_idx_off) + R"(,"byteLength":1},
                     {"buffer":0,"byteOffset":)" + std::to_string(sp_val_off) + R"(,"byteLength":12}],
      "buffers":[{"byteLength":)" + std::to_string(total) + R"(,"uri":"data:;base64,)" + b64(b) + R"("}]})";
    Asset a = load_memory(doc.data(), doc.size());
    const Primitive& s = a.meshes[0].primitives[0];
    CHECK(s.uv0.size() == 8 && s.uv0[2] == 1.f && s.uv0[3] == 0.f && s.uv0[5] == 1.f);
    CHECK(s.indices.size() == 6);
    const uint32_t strip[6] = {0, 1, 2, 2, 1, 3};  // second triangle has flipped order
    for (int i = 0; i < 6; ++i) CHECK(s.indices[size_t(i)] == strip[i]);
    const Primitive& f = a.meshes[1].primitives[0];
    const uint32_t fan[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; ++i) CHECK(f.indices[size_t(i)] == fan[i]);
    CHECK(f.positions[6] == 5.f && f.positions[7] == 6.f && f.positions[8] == 7.f);  // sparse substitution
    CHECK(f.positions[3] == 1.f);                                                   // untouched vertex keeps base data
  }

  // ---- materials, textures, samplers, KHR extensions, PNG decoding ----
  {
    std::vector<uint8_t> png(kPng, kPng + sizeof kPng);
    std::string doc = R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_materials_emissive_strength","KHR_texture_transform"],
      "extensionsRequired":["KHR_texture_transform"],
      "images":[{"uri":"data:image/png;base64,)" + b64(png) + R"("}],
      "samplers":[{"magFilter":9729,"minFilter":9987,"wrapS":33071}],
      "textures":[{"source":0,"sampler":0}],
      "materials":[{"name":"m","pbrMetallicRoughness":{"baseColorFactor":[1,0.5,0.25,1],"metallicFactor":0.2,"roughnessFactor":0.8,
          "baseColorTexture":{"index":0,"texCoord":1,"extensions":{"KHR_texture_transform":{"offset":[0.5,0],"scale":[2,2],"rotation":0.1}}}},
        "normalTexture":{"index":0,"scale":0.7},"emissiveFactor":[1,1,0],"alphaMode":"MASK","alphaCutoff":0.3,"doubleSided":true,
        "extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":3},"KHR_materials_unlit":{}}}]})";
    Asset a = load_memory(doc.data(), doc.size());
    CHECK(a.materials.size() == 1 && a.images.size() == 1 && a.images[0].mime == "image/png");
    const Material& m = a.materials[0];
    CHECK(m.base_color[1] == 0.5f && m.metallic == 0.2f && m.roughness == 0.8f && m.alpha_mode == AlphaMode::Mask);
    CHECK(m.alpha_cutoff == 0.3f && m.double_sided && m.unlit && m.emissive[0] == 3.f && m.emissive[2] == 0.f);
    CHECK(m.base_color_tex.texcoord == 1 && m.base_color_tex.transform.present && m.base_color_tex.transform.scale[0] == 2.f);
    CHECK(m.normal_tex.scale == 0.7f && a.samplers[0].wrap_s == 33071 && a.textures[0].sampler == 0);
    DecodedImage img = decode_image(a.images[0]);
    CHECK(img.width == 2 && img.height == 2 && img.rgba.size() == 16);
    CHECK(img.rgba[0] == 255 && img.rgba[1] == 0 && img.rgba[4] == 0 && img.rgba[5] == 255 && img.rgba[11] == 255 && img.rgba[15] == 128);
    bool bad_img = false;
    try { decode_image(reinterpret_cast<const uint8_t*>("not an image"), 12); } catch (const GltfError&) { bad_img = true; }
    CHECK(bad_img);
  }

  // ---- node hierarchy and world matrices ----
  {
    std::string doc = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
      "nodes":[{"translation":[1,2,3],"children":[1]},
               {"rotation":[0,0,0.7071068,0.7071068],"scale":[2,2,2],"translation":[0,0,5],"children":[2]},
               {"translation":[1,0,0]},
               {"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,9,9,9,1]}]})";
    Asset a = load_memory(doc.data(), doc.size());
    auto w = a.world_matrices(0);
    CHECK(std::fabs(w[12] - 1) < 1e-5f && std::fabs(w[13] - 2) < 1e-5f && std::fabs(w[14] - 3) < 1e-5f);              // node 0
    CHECK(std::fabs(w[16 + 12] - 1) < 1e-5f && std::fabs(w[16 + 14] - 8) < 1e-5f);                                      // node 1: (1,2,3)+(0,0,5)
    // node 2: child of 1 (rotated 90deg about Z, scale 2): local (1,0,0) -> (0,2,0) in the parent frame, then + (1,2,8)
    CHECK(std::fabs(w[32 + 12] - 1) < 1e-4f && std::fabs(w[32 + 13] - 4) < 1e-4f && std::fabs(w[32 + 14] - 8) < 1e-4f);
    CHECK(a.nodes[3].has_matrix && w[48 + 12] == 0.f);  // unreachable node: identity
    CHECK(a.nodes[2].parent == 1 && a.nodes[0].parent == -1);
  }

  // ---- KHR_lights_punctual ----
  {
    std::string doc = R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_lights_punctual"],
      "extensions":{"KHR_lights_punctual":{"lights":[
        {"type":"spot","color":[1,0.5,0.25],"intensity":7,"range":12,"spot":{"innerConeAngle":0.1,"outerConeAngle":0.5}},
        {"type":"directional","name":"Sun"},{"type":"point","intensity":3}]}},
      "scene":0,"scenes":[{"nodes":[0,1]}],
      "nodes":[{"extensions":{"KHR_lights_punctual":{"light":0}}},{"extensions":{"KHR_lights_punctual":{"light":2}}}]})";
    Asset a = load_memory(doc.data(), doc.size());
    CHECK(a.lights.size() == 3 && a.lights[0].type == 2 && a.lights[1].type == 0 && a.lights[2].type == 1);
    CHECK(a.lights[0].intensity == 7.f && a.lights[0].range == 12.f && a.lights[0].color[1] == 0.5f);
    CHECK(std::fabs(a.lights[0].inner_cone - 0.1f) < 1e-6f && std::fabs(a.lights[0].outer_cone - 0.5f) < 1e-6f && a.lights[1].name == "Sun");
    CHECK(a.nodes[0].light == 0 && a.nodes[1].light == 2);
  }

  // ---- GLB ----
  std::vector<uint8_t> glb;
  {
    std::string json = tri_doc("");  // buffer without uri => GLB BIN chunk
    while (json.size() % 4) json += ' ';
    std::vector<uint8_t> bin = tri;
    put<uint32_t>(glb, 0x46546C67); put<uint32_t>(glb, 2);
    put<uint32_t>(glb, uint32_t(12 + 8 + json.size() + 8 + bin.size()));
    put<uint32_t>(glb, uint32_t(json.size())); put<uint32_t>(glb, 0x4E4F534A);
    glb.insert(glb.end(), json.begin(), json.end());
    put<uint32_t>(glb, uint32_t(bin.size())); put<uint32_t>(glb, 0x004E4942);
    glb.insert(glb.end(), bin.begin(), bin.end());
    Asset a = load_memory(glb.data(), glb.size());
    CHECK(a.meshes[0].primitives[0].indices.size() == 3 && a.meshes[0].primitives[0].positions[3] == 1.f);
    // truncated / inconsistent containers are rejected
    for (size_t cut : {size_t(5), size_t(11), size_t(20), glb.size() - 3}) {
      bool t = false;
      try { load_memory(glb.data(), cut); } catch (const GltfError&) { t = true; }
      CHECK(t);
    }
  }

  // ---- external files next to the model, and path-escape protection ----
  {
    { std::ofstream f("gltf_test.bin", std::ios::binary); f.write(reinterpret_cast<const char*>(tri.data()), std::streamsize(tri.size())); }
    { std::ofstream f("gltf_test.gltf"); f << tri_doc(R"(,"uri":"gltf_test.bin")"); }
    Asset a = load_file("gltf_test.gltf");
    CHECK(a.meshes[0].primitives[0].indices.size() == 3);
    LoadOptions no_files;
    no_files.allow_external_files = false;
    CHECK(throws(tri_doc(R"(,"uri":"gltf_test.bin")"), no_files));
    for (const char* evil : {"../gltf_test.bin", "a/../../gltf_test.bin", "/etc/passwd", "C:/windows/win.ini", "..%2Fgltf_test.bin",
                             "https://example.com/x.bin", "a\\b.bin", "%2e%2e/gltf_test.bin"}) {
      LoadOptions o;
      o.base_dir = ".";
      CHECK(throws(tri_doc(std::string(R"(,"uri":")") + evil + "\""), o));
    }
    std::remove("gltf_test.bin");
    std::remove("gltf_test.gltf");
    bool missing = false;
    try { load_file("definitely_missing.gltf"); } catch (const GltfError&) { missing = true; }
    CHECK(missing);
  }

  // ---- malformed documents ----
  CHECK(throws("not json"));
  CHECK(throws("{}"));
  CHECK(throws(R"({"asset":{"version":"1.0"}})"));
  CHECK(throws(tri_doc(tri_uri, R"("extensionsRequired":["KHR_draco_mesh_compression"],)")));
  CHECK(throws(tri_doc(R"(,"uri":"data:;base64,AAAA")")));                       // buffer smaller than byteLength
  CHECK(throws(tri_doc(tri_uri, "", "", R"(,"material":4)")));                    // material index out of range
  {
    std::string d = tri_doc(tri_uri);
    auto replace = [&](const std::string& a, const std::string& b) { std::string x = d; size_t p = x.find(a); CHECK(p != std::string::npos); x.replace(p, a.size(), b); return x; };
    CHECK(throws(replace(R"("count":3,"type":"VEC3")", R"("count":30,"type":"VEC3")")));                 // reads past the view
    CHECK(throws(replace(R"("componentType":5123,"count":3)", R"("componentType":5123,"count":7)")));    // index accessor too long
    CHECK(throws(replace(R"("count":3,"type":"VEC3")", R"("count":2,"type":"VEC3")")));                 // index >= vertex count
    CHECK(throws(replace(R"("byteLength":36})", R"("byteLength":36,"byteStride":5})")));                 // bad stride
    CHECK(throws(replace(R"("byteOffset":36,"byteLength":6)", R"("byteOffset":40,"byteLength":6)")));   // view past the buffer
    CHECK(throws(replace(R"("POSITION":0)", R"("POSITION":9)")));                                        // accessor index out of range
    CHECK(throws(replace(R"("mesh":0)", R"("mesh":3)")));                                                // node -> missing mesh
    CHECK(throws(replace(R"("componentType":5126)", R"("componentType":5124)")));                        // invalid component type
    CHECK(throws(replace(R"("type":"VEC3")", R"("type":"MAT4")")));                                      // unsupported accessor type
    CHECK(throws(replace(R"("nodes":[0]}])", R"("nodes":[7]}])")));                                      // scene root out of range
    CHECK(throws(replace(R"("nodes":[{"mesh":0}])", R"("nodes":[{"mesh":0,"children":[0]}])")));        // self child
    CHECK(throws(replace(R"("nodes":[{"mesh":0}])", R"("nodes":[{"mesh":0,"children":[1]},{"children":[1]}])")));  // two parents
  }

  // ---- mutation fuzz: no crash, no out-of-bounds read, only GltfError (run under ASan for full effect) ----
  {
    std::mt19937 rng(1234);
    int rejected = 0, accepted = 0;
    for (int iter = 0; iter < 4000; ++iter) {
      std::vector<uint8_t> m = glb;
      const int edits = 1 + int(rng() % 4);
      for (int e = 0; e < edits; ++e) m[rng() % m.size()] = uint8_t(rng());
      try { load_memory(m.data(), m.size()); ++accepted; } catch (const GltfError&) { ++rejected; }
    }
    std::string base = tri_doc(tri_uri);
    for (int iter = 0; iter < 4000; ++iter) {
      std::string m = base;
      const int edits = 1 + int(rng() % 3);
      for (int e = 0; e < edits; ++e) m[rng() % m.size()] = char(32 + rng() % 95);
      try { load_memory(m.data(), m.size()); ++accepted; } catch (const GltfError&) { ++rejected; }
    }
    std::printf("fuzz: %d rejected, %d accepted\n", rejected, accepted);
    CHECK(rejected > 0);
  }
  std::puts("gltf OK");
}
