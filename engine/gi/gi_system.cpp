#include "gi/gi_system.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>

#include "gi/gi_component.h"
#include "render/env_map.h"
#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis {

namespace {
using gi::V3;

uint64_t fnv(uint64_t h, const void* p, size_t n) {
  const auto* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
template <class T>
uint64_t fnv(uint64_t h, const T& v) { return fnv(h, &v, sizeof v); }

float srgb_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// The average colour of a texture (linear), from its smallest stored level; block-compressed ones count as white.
V3 texture_average(const TextureData& t) {
  if (t.mips.empty() || is_block_compressed(t.format)) return {1, 1, 1};
  const size_t level = t.mips.size() - 1;
  const std::vector<uint8_t>& m = t.mips[level];
  const size_t n = size_t(t.mip_width(level)) * t.mip_height(level);
  if (!n) return {1, 1, 1};
  double s[3] = {0, 0, 0};
  for (size_t i = 0; i < n; ++i)
    for (int c = 0; c < 3; ++c) {
      float v;
      if (t.half_float) {
        uint16_t h;
        std::memcpy(&h, &m[i * 8 + size_t(c) * 2], 2);
        v = half_to_float(h);
      } else {
        v = float(m[i * 4 + size_t(c)]) / 255.f;
        if (t.srgb) v = srgb_to_linear(v);
      }
      s[c] += v;
    }
  return {float(s[0] / double(n)), float(s[1] / double(n)), float(s[2] / double(n))};
}

void put_half_rgba(std::vector<uint8_t>* out, const float* src, size_t texels, int channels) {
  out->resize(texels * 8);
  for (size_t i = 0; i < texels; ++i)
    for (int c = 0; c < 4; ++c) {
      const float v = c < channels ? src[i * size_t(channels) + size_t(c)] : 0.f;
      const uint16_t h = float_to_half(std::isfinite(v) ? std::min(v, 65000.f) : 0.f);
      std::memcpy(&(*out)[i * 8 + size_t(c) * 2], &h, 2);
    }
}
}  // namespace

void GiSystem::reset() {
  volume_.reset();
  scene_.clear();
  scene_hash_ = desc_hash_ = 0;
  stats_ = {};
}

void GiSystem::build_scene(World& world, const SceneAssets& assets) {
  scene_.clear();
  std::map<int, V3> tex_avg;
  auto avg = [&](int t) -> V3 {
    if (t < 0 || size_t(t) >= assets.textures.size()) return {1, 1, 1};
    auto it = tex_avg.find(t);
    if (it == tex_avg.end()) it = tex_avg.emplace(t, texture_average(assets.textures[size_t(t)])).first;
    return it->second;
  };
  std::vector<uint32_t> mat_index(assets.materials.size(), ~0u);
  auto material = [&](uint32_t m) {
    if (mat_index[m] != ~0u) return mat_index[m];
    const MaterialData& d = assets.materials[m];
    gi::Material g;
    const V3 base = V3{d.base_color[0], d.base_color[1], d.base_color[2]} * (d.layer_count ? V3{1, 1, 1} : avg(d.texture));
    const V3 emi = V3{d.emissive[0], d.emissive[1], d.emissive[2]} * (d.emissive_texture >= 0 ? avg(d.emissive_texture) : V3{1, 1, 1});
    if (d.unlit) {   // unlit surfaces show their colour as it is: they give light, they do not take it
      g.albedo = {};
      g.emissive = base;
    } else {
      g.albedo = {std::min(base.x, 0.95f), std::min(base.y, 0.95f), std::min(base.z, 0.95f)};
      g.emissive = emi;
    }
    return mat_index[m] = scene_.add_material(g);
  };
  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size() || world.has<EditorHidden>(ent)) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    for (const SubMesh& sm : mesh.submeshes) {
      const uint32_t m = mr.material != kNoAsset ? mr.material : sm.material;
      if (m >= assets.materials.size() || assets.materials[m].alpha == MaterialAlpha::Blend) continue;
      if (sm.base_vertex < 0 || size_t(sm.base_vertex) >= mesh.vertices.size() || size_t(sm.first_index) + sm.index_count > mesh.indices.size()) continue;
      const Vertex* v = &mesh.vertices[size_t(sm.base_vertex)];
      scene_.add_mesh(v->pos, uint32_t(mesh.vertices.size() - size_t(sm.base_vertex)), sizeof(Vertex) / sizeof(float), &mesh.indices[sm.first_index], sm.index_count, wm.m,
                      material(m), assets.materials[m].double_sided);
    }
  });
  scene_.build();
  ++stats_.scene_builds;
  stats_.triangles = scene_.triangle_count();
}

void GiSystem::update(World& world, const SceneAssets& assets, const SceneRenderOptions& ro, JobSystem* jobs) {
  const auto t0 = std::chrono::steady_clock::now();
  // the volume: the first enabled GiVolume
  const GiVolume* vol = nullptr;
  const WorldMatrix* where = nullptr;
  world.each<GiVolume, WorldMatrix>([&](Entity ent, GiVolume& v, WorldMatrix& wm) {
    if (vol || !v.enabled || world.has<EditorHidden>(ent)) return;
    vol = &v;
    where = &wm;
  });
  if (!vol) {
    if (volume_) reset();
    return;
  }
  gi::VolumeDesc d;
  // probes at the centres of the cells the box is cut into (never on its faces, where walls usually are)
  const float want = std::max(vol->spacing, 0.05f);
  uint32_t counts[3];
  float size[3];
  for (int a = 0; a < 3; ++a) {
    size[a] = std::max(vol->size[a], 0.1f);
    counts[a] = std::clamp(uint32_t(std::floor(size[a] / want + 0.5f)), 2u, 64u);
  }
  while (uint64_t(counts[0]) * counts[1] * counts[2] > 32768)
    for (uint32_t& c : counts) c = std::max(2u, c * 3 / 4);
  const V3 centre{where->m.m[12], where->m.m[13], where->m.m[14]};
  d.spacing = {size[0] / float(counts[0]), size[1] / float(counts[1]), size[2] / float(counts[2])};
  for (int a = 0; a < 3; ++a) d.counts[a] = counts[a];
  d.origin = centre - V3{size[0], size[1], size[2]} * 0.5f + d.spacing * 0.5f;
  const float spacing = std::min(d.spacing.x, std::min(d.spacing.y, d.spacing.z));
  d.rays = std::clamp(vol->rays, 16u, 1024u);
  d.hysteresis = std::clamp(vol->hysteresis, 0.f, 0.99f);
  uint64_t dh = 1469598103934665603ull;
  dh = fnv(dh, d.origin);
  dh = fnv(dh, d.spacing);
  dh = fnv(dh, d.counts);
  dh = fnv(dh, d.rays);
  dh = fnv(dh, d.hysteresis);
  const bool new_volume = !volume_ || dh != desc_hash_;
  if (new_volume) {
    volume_ = std::make_unique<gi::ProbeVolume>(d);
    desc_hash_ = dh;
    ++stats_.volume_builds;
    stats_.probe_updates = 0;
  }

  // the scene: rebuilt when a mesh, its place or a material changed
  uint64_t sh = 1469598103934665603ull;
  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (world.has<EditorHidden>(ent)) return;
    sh = fnv(sh, ent.index);
    sh = fnv(sh, mr);
    sh = fnv(sh, wm.m.m);
  });
  sh = fnv(sh, assets.meshes.size());
  for (const MaterialData& m : assets.materials) {
    sh = fnv(sh, m.base_color);
    sh = fnv(sh, m.emissive);
    sh = fnv(sh, m.texture);
    sh = fnv(sh, m.unlit);
    sh = fnv(sh, m.alpha);
  }
  if (sh != scene_hash_ || !scene_.built()) {
    build_scene(world, assets);
    scene_hash_ = sh;
  }

  // lights and sky, as the renderer sees them
  gi::Lights lights;
  for (const SceneLight& l : gather_lights(world, ro.env, true)) {
    const V3 rad{l.radiance[0], l.radiance[1], l.radiance[2]};
    if (l.type == 0) {
      lights.directional.push_back({V3{l.direction[0], l.direction[1], l.direction[2]}, rad, true});
    } else {
      gi::Lights::Point p;
      p.position = {l.position[0], l.position[1], l.position[2]};
      p.color = rad;
      p.range = l.range;
      p.direction = {l.direction[0], l.direction[1], l.direction[2]};
      if (l.type == 2) { p.spot_scale = l.spot_scale; p.spot_offset = l.spot_offset; }
      lights.points.push_back(p);
    }
  }
  const Environment env = ro.env;
  if (env.map && !env.map->texture.mips.empty()) {
    const TextureData& t = env.map->texture;
    size_t level = 0;
    while (level + 1 < t.mips.size() && t.mip_width(level) > 64) ++level;
    const uint32_t w = t.mip_width(level), h = t.mip_height(level);
    const std::vector<uint8_t>* px = &t.mips[level];
    const float rot = env.rotation, inten = env.intensity;
    lights.sky = [px, w, h, rot, inten, half = t.half_float](V3 dir) {
      const float c = std::cos(rot), s = std::sin(rot);
      const float d[3] = {c * dir.x - s * dir.z, dir.y, s * dir.x + c * dir.z};
      float u, v;
      dir_to_equirect(d, &u, &v);
      const uint32_t x = std::min(w - 1, uint32_t(std::max(0.f, u) * float(w))), y = std::min(h - 1, uint32_t(std::max(0.f, v) * float(h)));
      float rgb[3];
      for (int k = 0; k < 3; ++k) {
        if (half) {
          uint16_t hv;
          std::memcpy(&hv, &(*px)[(size_t(y) * w + x) * 8 + size_t(k) * 2], 2);
          rgb[k] = half_to_float(hv);
        } else {
          rgb[k] = float((*px)[(size_t(y) * w + x) * 4 + size_t(k)]) / 255.f;
        }
      }
      return V3{rgb[0], rgb[1], rgb[2]} * inten;
    };
  } else {
    lights.sky = [env](V3 dir) {
      const float t = std::clamp(dir.y, -1.f, 1.f);
      const float* a = env.sky_horizon;
      const float* b = t >= 0 ? env.sky_top : env.ground;
      const float f = std::sqrt(std::abs(t));
      return V3{a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f} * env.intensity;
    };
  }

  // trace
  if (new_volume)
    for (uint32_t k = 0; k < warm_; ++k) stats_.probe_updates += volume_->update(scene_, lights, 0, jobs).probes;
  const gi::UpdateStats us = volume_->update(scene_, lights, vol->probes_per_frame, jobs);
  stats_.probe_updates += us.probes;
  stats_.probes = volume_->probe_count();
  stats_.active_probes = stats_.probes - us.inactive;

  // the frame
  frame_.v[0] = d.origin.x;
  frame_.v[1] = d.origin.y;
  frame_.v[2] = d.origin.z;
  frame_.v[3] = 0.f;
  frame_.v[4] = d.spacing.x;
  frame_.v[5] = d.spacing.y;
  frame_.v[6] = d.spacing.z;
  frame_.v[7] = std::max(vol->intensity, 0.f);
  for (int a = 0; a < 3; ++a) std::memcpy(&frame_.v[8 + a], &d.counts[a], 4);
  frame_.v[11] = 0.f;
  frame_.v[12] = d.normal_bias * spacing;
  frame_.v[13] = d.view_bias * spacing;
  frame_.v[14] = frame_.v[15] = 0.f;
  publish();
  stats_.last_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void GiSystem::publish() {
  const gi::ProbeVolume& v = *volume_;
  auto fill = [](TextureData* t, uint32_t w, uint32_t h, const std::vector<float>& src, int channels) {
    t->width = w;
    t->height = h;
    t->srgb = false;
    t->half_float = true;
    t->format = TextureFormat::RGBA8;
    t->mips.resize(1);
    put_half_rgba(&t->mips[0], src.data(), size_t(w) * h, channels);
    ++t->revision;
  };
  fill(&irr_tex_, v.irradiance_width(), v.irradiance_height(), v.irradiance_atlas(), 4);
  fill(&dist_tex_, v.distance_width(), v.distance_height(), v.distance_atlas(), 2);
  frame_.irradiance = &irr_tex_;
  frame_.distance = &dist_tex_;
  ++frame_.id;
}

}  // namespace ignis
