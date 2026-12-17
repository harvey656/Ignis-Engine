#include "asset/scene_assets_gltf.h"

#include <algorithm>
#include <map>

#include "asset/image.h"
#include "asset/texture_process.h"

namespace ignis {

namespace {

// The use an image is processed for: uncompressed, the linear uses share one RGBA8 texture (e.g. a packed occlusion-roughness-metal image).
TextureUse effective_use(const gltf::Asset& asset, TextureUse use) {
  if (asset.texture_compression == 0 && use != TextureUse::Color && !(use == TextureUse::Normal && asset.normal_renormalize)) return TextureUse::Linear;
  return use;
}

int image_of(const gltf::Asset& asset, const gltf::TextureRef& ref) {
  if (!ref.valid() || ref.texture >= int(asset.textures.size())) return -1;
  const int img = asset.textures[size_t(ref.texture)].image;
  return img >= 0 && img < int(asset.images.size()) ? img : -1;
}

TextureData process_image(const gltf::Asset& asset, int img, TextureUse use) {
  DecodedImage d = decode_image(asset.images[size_t(img)]);
  TextureProcessOptions o;
  o.use = use;
  o.compression = TextureCompression(std::min<uint8_t>(asset.texture_compression, 2));
  o.max_size = asset.max_texture_size;
  o.renormalize = asset.normal_renormalize;
  return process_texture(d.rgba.data(), d.width, d.height, o);
}

// Every (image, use) the materials ask for, in the order append_gltf meets them.
std::vector<std::pair<int, TextureUse>> image_uses(const gltf::Asset& asset) {
  std::vector<std::pair<int, TextureUse>> out;
  for (const gltf::Material& gm : asset.materials) {
    const std::pair<const gltf::TextureRef*, TextureUse> slots[] = {{&gm.base_color_tex, TextureUse::Color}, {&gm.metal_rough_tex, TextureUse::Linear},
                                                                   {&gm.normal_tex, TextureUse::Normal}, {&gm.occlusion_tex, TextureUse::Mask},
                                                                   {&gm.emissive_tex, TextureUse::Color}};
    for (const auto& [ref, use] : slots) {
      const int img = image_of(asset, *ref);
      if (img < 0) continue;
      const std::pair<int, TextureUse> k{img, effective_use(asset, use)};
      if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
    }
  }
  return out;
}

}  // namespace

size_t prepare_textures(gltf::Asset& asset, bool drop_images) {
  asset.prepared_textures.clear();
  std::vector<char> failed(asset.images.size(), 0), used(asset.images.size(), 0);
  for (const auto& [img, use] : image_uses(asset)) {
    used[size_t(img)] = 1;
    try {
      TextureData t = process_image(asset, img, use);
      gltf::Asset::PreparedTexture p;
      p.image = img;
      p.use = uint8_t(use);
      p.width = t.width;
      p.height = t.height;
      p.format = uint8_t(t.format);
      p.srgb = t.srgb;
      p.half_float = t.half_float;
      p.mips = std::move(t.mips);
      asset.prepared_textures.push_back(std::move(p));
    } catch (const std::exception&) {
      failed[size_t(img)] = 1;   // left encoded: append_gltf tries again and reports it
    }
  }
  if (drop_images)
    for (size_t i = 0; i < asset.images.size(); ++i)
      if (!failed[i]) { asset.images[i].data.clear(); asset.images[i].data.shrink_to_fit(); }   // unused images too: nothing reads them
  return asset.prepared_textures.size();
}

GltfAppend append_gltf(SceneAssets& out, const gltf::Asset& asset, std::vector<std::string>* warnings) {
  GltfAppend base;
  base.mesh_base = uint32_t(out.meshes.size());
  base.material_base = uint32_t(out.materials.size());
  base.texture_base = uint32_t(out.textures.size());

  // Images become textures once per (image, use): base colour / emissive are sRGB colour, metal-roughness linear, normal maps and occlusion masks
  // get their own formats when compressed (asset/texture_process.h). A cooked asset carries them processed already (prepared_textures).
  std::map<std::pair<int, TextureUse>, int> image_to_tex;
  auto texture_for = [&](const gltf::TextureRef& ref, TextureUse use) -> int {
    const int img = image_of(asset, ref);
    if (img < 0) return -1;
    use = effective_use(asset, use);
    if (auto it = image_to_tex.find({img, use}); it != image_to_tex.end()) return it->second;
    int idx = -1;
    const gltf::Asset::PreparedTexture* prep = nullptr;
    for (const auto& p : asset.prepared_textures)
      if (p.image == img && p.use == uint8_t(use)) { prep = &p; break; }
    if (prep) {
      TextureData t;
      t.width = prep->width;
      t.height = prep->height;
      t.format = TextureFormat(prep->format);
      t.srgb = prep->srgb;
      t.half_float = prep->half_float;
      t.mips = prep->mips;
      out.textures.push_back(std::move(t));
      idx = int(out.textures.size()) - 1;
    } else {
      try {
        out.textures.push_back(process_image(asset, img, use));
        idx = int(out.textures.size()) - 1;
      } catch (const std::exception& e) {
        if (warnings) warnings->push_back("image " + std::to_string(img) + " skipped: " + e.what());
      }
    }
    image_to_tex[{img, use}] = idx;
    return idx;
  };

  for (const gltf::Material& gm : asset.materials) {
    MaterialData m;
    std::copy(gm.base_color, gm.base_color + 4, m.base_color);
    m.texture = texture_for(gm.base_color_tex, TextureUse::Color);
    m.metallic = gm.metallic;
    m.roughness = gm.roughness;
    std::copy(gm.emissive, gm.emissive + 3, m.emissive);
    m.mr_texture = texture_for(gm.metal_rough_tex, TextureUse::Linear);
    m.normal_texture = texture_for(gm.normal_tex, TextureUse::Normal);
    m.occlusion_texture = texture_for(gm.occlusion_tex, TextureUse::Mask);
    m.emissive_texture = texture_for(gm.emissive_tex, TextureUse::Color);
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
        if (p.uv1.size() == vn * 2) {   // lightmap UVs: kept for the whole mesh once any primitive has them
          mesh.uv1.resize(mesh.vertices.size() * 2, 0.f);
          mesh.uv1.push_back(p.uv1[i * 2]);
          mesh.uv1.push_back(p.uv1[i * 2 + 1]);
        } else if (!mesh.uv1.empty()) {
          mesh.uv1.push_back(0.f);
          mesh.uv1.push_back(0.f);
        }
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
      if (!p.lods.empty()) {  // LOD index lists follow the mesh's own ranges (same vertices, same base_vertex)
        sm.lod_first = uint32_t(mesh.lods.size());
        for (const gltf::Primitive::Lod& l : p.lods) {
          bool ok = !l.indices.empty() && l.indices.size() % 3 == 0;
          for (uint32_t i : l.indices) ok = ok && i < vn;
          if (!ok) continue;
          LodRange r;
          r.first_index = uint32_t(mesh.indices.size());
          r.index_count = uint32_t(l.indices.size());
          r.screen_size = l.screen_size;
          r.error = l.error;
          mesh.indices.insert(mesh.indices.end(), l.indices.begin(), l.indices.end());
          mesh.lods.push_back(r);
          ++sm.lod_count;
        }
      }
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
