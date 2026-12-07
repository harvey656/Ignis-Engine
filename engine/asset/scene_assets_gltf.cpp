#include "asset/scene_assets_gltf.h"

#include <algorithm>
#include <map>

#include "asset/image.h"

namespace ignis {

GltfAppend append_gltf(SceneAssets& out, const gltf::Asset& asset, std::vector<std::string>* warnings) {
  GltfAppend base;
  base.mesh_base = uint32_t(out.meshes.size());
  base.material_base = uint32_t(out.materials.size());
  base.texture_base = uint32_t(out.textures.size());

  // Images become textures once per (image, colour space): base colour / emissive are sRGB, the rest linear.
  std::map<std::pair<int, bool>, int> image_to_tex;
  auto texture_for = [&](const gltf::TextureRef& ref, bool srgb) -> int {
    if (!ref.valid() || ref.texture >= int(asset.textures.size())) return -1;
    const int img = asset.textures[size_t(ref.texture)].image;
    if (img < 0 || img >= int(asset.images.size())) return -1;
    if (auto it = image_to_tex.find({img, srgb}); it != image_to_tex.end()) return it->second;
    int idx = -1;
    try {
      DecodedImage d = decode_image(asset.images[size_t(img)]);
      out.textures.push_back(make_texture(d.rgba.data(), d.width, d.height, srgb));
      idx = int(out.textures.size()) - 1;
    } catch (const std::exception& e) {
      if (warnings) warnings->push_back("image " + std::to_string(img) + " skipped: " + e.what());
    }
    image_to_tex[{img, srgb}] = idx;
    return idx;
  };

  for (const gltf::Material& gm : asset.materials) {
    MaterialData m;
    std::copy(gm.base_color, gm.base_color + 4, m.base_color);
    m.texture = texture_for(gm.base_color_tex, true);
    m.metallic = gm.metallic;
    m.roughness = gm.roughness;
    std::copy(gm.emissive, gm.emissive + 3, m.emissive);
    m.mr_texture = texture_for(gm.metal_rough_tex, false);
    m.normal_texture = texture_for(gm.normal_tex, false);
    m.occlusion_texture = texture_for(gm.occlusion_tex, false);
    m.emissive_texture = texture_for(gm.emissive_tex, true);
    m.normal_scale = gm.normal_tex.scale;
    m.occlusion_strength = gm.occlusion_tex.scale;
    const gltf::TextureRef* first = nullptr;  // the sampler of the first texture the material uses sets its wrap mode
    for (const gltf::TextureRef* r : {&gm.base_color_tex, &gm.metal_rough_tex, &gm.normal_tex, &gm.occlusion_tex, &gm.emissive_tex})
      if (!first && r->valid() && r->texture < int(asset.textures.size())) first = r;
    if (first) {
      const int s = asset.textures[size_t(first->texture)].sampler;
      if (s >= 0 && s < int(asset.samplers.size())) {
        const uint32_t w = asset.samplers[size_t(s)].wrap_s;
        m.wrap = w == 33071 ? WrapMode::Clamp : w == 33648 ? WrapMode::Mirror : WrapMode::Repeat;
      }
    }
    m.alpha = gm.alpha_mode == gltf::AlphaMode::Mask ? MaterialAlpha::Mask : gm.alpha_mode == gltf::AlphaMode::Blend ? MaterialAlpha::Blend : MaterialAlpha::Opaque;
    m.alpha_cutoff = gm.alpha_cutoff;
    m.unlit = gm.unlit;
    m.double_sided = gm.double_sided;
    out.materials.push_back(m);
  }
  const uint32_t default_material = uint32_t(out.materials.size());
  out.materials.push_back(MaterialData{});  // for primitives without a material

  for (const gltf::Mesh& gm : asset.meshes) {
    MeshData mesh;
    for (const gltf::Primitive& p : gm.primitives) {
      const size_t vn = p.vertex_count();
      if (vn == 0 || p.indices.empty()) continue;
      SubMesh sm;
      sm.first_index = uint32_t(mesh.indices.size());
      sm.index_count = uint32_t(p.indices.size());
      sm.base_vertex = int32_t(mesh.vertices.size());
      sm.skinned = !p.joints.empty();
      if (sm.skinned && mesh.skin.size() != mesh.vertices.size()) mesh.skin.resize(mesh.vertices.size(), SkinVertex{{0, 0, 0, 0}, {1.f, 0.f, 0.f, 0.f}});  // earlier static primitives
      sm.material = p.material >= 0 && p.material < int(asset.materials.size()) ? base.material_base + uint32_t(p.material) : default_material;
      for (int a = 0; a < 3; ++a) { sm.bmin[a] = 1e30f; sm.bmax[a] = -1e30f; }
      for (size_t i = 0; i < vn; ++i) {
        Vertex v{};
        for (int a = 0; a < 3; ++a) {
          v.pos[a] = p.positions[i * 3 + size_t(a)];
          v.normal[a] = p.normals.size() >= (i + 1) * 3 ? p.normals[i * 3 + size_t(a)] : (a == 1 ? 1.f : 0.f);
          sm.bmin[a] = std::min(sm.bmin[a], v.pos[a]);
          sm.bmax[a] = std::max(sm.bmax[a], v.pos[a]);
        }
        if (p.uv0.size() >= (i + 1) * 2) { v.uv[0] = p.uv0[i * 2]; v.uv[1] = p.uv0[i * 2 + 1]; }
        mesh.vertices.push_back(v);
        if (sm.skinned) {
          SkinVertex sv{};
          for (size_t k = 0; k < 4; ++k) { sv.joints[k] = p.joints[i * 4 + k]; sv.weights[k] = p.weights[i * 4 + k]; }
          mesh.skin.push_back(sv);
        } else if (!mesh.skin.empty()) {
          mesh.skin.push_back(SkinVertex{{0, 0, 0, 0}, {1.f, 0.f, 0.f, 0.f}});
        }
      }
      if (!p.targets.empty()) {  // morph deltas live in whole-mesh arrays (zero outside this primitive's vertices)
        if (mesh.morphs.size() != p.targets.size()) mesh.morphs.resize(p.targets.size());
        for (size_t t = 0; t < p.targets.size(); ++t) {
          MorphTargetData& md = mesh.morphs[t];
          md.dpos.resize(mesh.vertices.size() * 3, 0.f);
          if (!p.targets[t].positions.empty()) std::copy(p.targets[t].positions.begin(), p.targets[t].positions.end(), md.dpos.begin() + std::ptrdiff_t(sm.base_vertex) * 3);
          if (!p.targets[t].normals.empty()) {
            md.dnorm.resize(mesh.vertices.size() * 3, 0.f);
            std::copy(p.targets[t].normals.begin(), p.targets[t].normals.end(), md.dnorm.begin() + std::ptrdiff_t(sm.base_vertex) * 3);
          }
        }
      }
      mesh.indices.insert(mesh.indices.end(), p.indices.begin(), p.indices.end());
      mesh.submeshes.push_back(sm);
    }
    if (!mesh.morphs.empty()) {  // (primitives without targets in a morphing mesh do not exist: counts must match)
      for (MorphTargetData& md : mesh.morphs) {
        md.dpos.resize(mesh.vertices.size() * 3, 0.f);
        if (!md.dnorm.empty()) md.dnorm.resize(mesh.vertices.size() * 3, 0.f);
      }
      mesh.base = mesh.vertices;
    }
    out.meshes.push_back(std::move(mesh));
  }
  return base;
}

}  // namespace ignis
