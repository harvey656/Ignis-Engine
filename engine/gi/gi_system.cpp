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

void put_half_rgba_at(uint8_t* out, const float* src, size_t texels) {
  for (size_t i = 0; i < texels * 4; ++i) {
    const float v = src[i];
    const uint16_t h = float_to_half(std::isfinite(v) ? std::clamp(v, -65000.f, 65000.f) : 0.f);
    std::memcpy(out + i * 2, &h, 2);
  }
}

}  // namespace

const char* gi_quality_name(GiQuality q) {
  switch (q) {
    case GiQuality::Low: return "low";
    case GiQuality::Medium: return "medium";
    case GiQuality::High: return "high";
    case GiQuality::Epic: return "epic";
  }
  return "high";
}

bool parse_gi_quality(const char* s, GiQuality* out) {
  static const char* const kNames[] = {"low", "medium", "high", "epic"};
  for (uint32_t i = 0; i < 4; ++i)
    if (std::strcmp(s, kNames[i]) == 0 || (s[0] == char('0' + i) && s[1] == 0)) {
      *out = GiQuality(i);
      return true;
    }
  return false;
}

gi::V3 GiSystem::sample(gi::V3 P, gi::V3 N, float* coverage) const {
  if (coverage) *coverage = 0.f;
  if (!volume_) return {};
  const float l = gi::length(N);
  if (!(l > 1e-6f)) return {};
  return volume_->irradiance(P, N * (1.f / l), {}, coverage) * intensity_;
}

void GiSystem::reset() {
  volume_.reset();
  scene_.clear();
  scene_hash_ = desc_hash_ = 0;
  stats_ = {};
  ms_per_probe_ = 0.f;
}

void GiSystem::update_bounds(const SceneAssets& assets) {
  // local bounds of every mesh (to leave out what is outside the region); redone for a mesh whose vertex count changed (streamed in, rebuilt)
  mesh_bounds_.resize(assets.meshes.size() * 6, 0.f);
  mesh_vcount_.resize(assets.meshes.size(), ~size_t(0));
  for (size_t k = 0; k < assets.meshes.size(); ++k) {
    if (mesh_vcount_[k] == assets.meshes[k].vertices.size()) continue;
    mesh_vcount_[k] = assets.meshes[k].vertices.size();
    float* b = &mesh_bounds_[k * 6];
    b[0] = b[1] = b[2] = 1e30f;
    b[3] = b[4] = b[5] = -1e30f;
    for (const Vertex& v : assets.meshes[k].vertices)
      for (int a = 0; a < 3; ++a) {
        b[a] = std::min(b[a], v.pos[a]);
        b[3 + a] = std::max(b[3 + a], v.pos[a]);
      }
  }
}

bool GiSystem::in_region(uint32_t mesh, const Mat4& m, const float lo[3], const float hi[3]) const {
  if (size_t(mesh) * 6 + 6 > mesh_bounds_.size()) return false;
  const float* b = &mesh_bounds_[size_t(mesh) * 6];
  if (b[0] > b[3]) return false;
  for (int a = 0; a < 3; ++a) {
    const float c = m.m[12 + a] + m.m[a] * (b[0] + b[3]) * 0.5f + m.m[4 + a] * (b[1] + b[4]) * 0.5f + m.m[8 + a] * (b[2] + b[5]) * 0.5f;
    const float e = std::abs(m.m[a]) * (b[3] - b[0]) * 0.5f + std::abs(m.m[4 + a]) * (b[4] - b[1]) * 0.5f + std::abs(m.m[8 + a]) * (b[5] - b[2]) * 0.5f;
    if (c + e < lo[a] || c - e > hi[a]) return false;
  }
  return true;
}

void GiSystem::build_scene(World& world, const SceneAssets& assets, const float lo[3], const float hi[3]) {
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
  update_bounds(assets);
  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size() || world.has<EditorHidden>(ent) || (skip_ && skip_(ent))) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    if (!in_region(mr.mesh, wm.m, lo, hi)) return;
    for (const SubMesh& sm : mesh.submeshes) {
      const uint32_t m = mr.material != kNoAsset ? mr.material : sm.material;
      if (m >= assets.materials.size() || assets.materials[m].alpha == MaterialAlpha::Blend) continue;
      if (sm.base_vertex < 0 || size_t(sm.base_vertex) >= mesh.vertices.size() || size_t(sm.first_index) + sm.index_count > mesh.indices.size()) continue;
      const Vertex* v = &mesh.vertices[size_t(sm.base_vertex)];
      scene_.add_mesh(v->pos, uint32_t(mesh.vertices.size() - size_t(sm.base_vertex)), sizeof(Vertex) / sizeof(float), &mesh.indices[sm.first_index], sm.index_count, wm.m,
                      material(m), assets.materials[m].double_sided);
    }
  });
  // the ground: a coarse height grid over the region, one material per (quantised) colour
  if (ground_) {
    const float ext = std::max(hi[0] - lo[0], hi[2] - lo[2]);
    const uint32_t n = std::clamp(uint32_t(ext / std::max(ground_step_, 0.25f)), 8u, 160u);
    const float sx = (hi[0] - lo[0]) / float(n), sz = (hi[2] - lo[2]) / float(n);
    std::vector<float> h(size_t(n + 1) * (n + 1));
    std::vector<V3> col(h.size());
    std::vector<uint8_t> ok(h.size());
    for (uint32_t j = 0; j <= n; ++j)
      for (uint32_t i2 = 0; i2 <= n; ++i2) {
        const size_t k = size_t(j) * (n + 1) + i2;
        float rgb[3] = {0.3f, 0.3f, 0.3f};
        ok[k] = ground_(lo[0] + sx * float(i2), lo[2] + sz * float(j), &h[k], rgb) ? 1 : 0;
        col[k] = {rgb[0], rgb[1], rgb[2]};
      }
    std::map<uint32_t, uint32_t> mats;
    auto ground_material = [&](V3 c) {
      auto q = [](float v) { return uint32_t(std::clamp(v, 0.f, 0.95f) * 15.f + 0.5f); };
      const uint32_t key = q(c.x) | q(c.y) << 4 | q(c.z) << 8;
      auto it = mats.find(key);
      if (it == mats.end()) it = mats.emplace(key, scene_.add_material({{float(key & 15) / 15.f, float(key >> 4 & 15) / 15.f, float(key >> 8 & 15) / 15.f}, {}})).first;
      return it->second;
    };
    for (uint32_t j = 0; j < n; ++j)
      for (uint32_t i2 = 0; i2 < n; ++i2) {
        const size_t k00 = size_t(j) * (n + 1) + i2, k10 = k00 + 1, k01 = k00 + n + 1, k11 = k01 + 1;
        if (!ok[k00] || !ok[k10] || !ok[k01] || !ok[k11]) continue;
        auto P = [&](size_t k, uint32_t di, uint32_t dj) { return V3{lo[0] + sx * float(i2 + di), h[k], lo[2] + sz * float(j + dj)}; };
        const uint32_t m = ground_material((col[k00] + col[k10] + col[k01] + col[k11]) * 0.25f);
        scene_.add_triangle(P(k00, 0, 0), P(k01, 0, 1), P(k10, 1, 0), m);
        scene_.add_triangle(P(k10, 1, 0), P(k01, 0, 1), P(k11, 1, 1), m);
      }
  }
  scene_.build();
  ++stats_.scene_builds;
  stats_.triangles = scene_.triangle_count();
  for (int a = 0; a < 3; ++a) {
    region_[a] = lo[a];
    region_[3 + a] = hi[a];
  }
}

void GiSystem::update(World& world, const SceneAssets& assets, const SceneRenderOptions& ro, JobSystem* jobs, const float* eye) {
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
  // quality: rays and probes per frame scale, Low keeps at most two levels and no rough reflections
  static constexpr float kWork[4] = {0.5f, 0.75f, 1.f, 2.f}, kRays[4] = {0.5f, 0.75f, 1.f, 1.5f};
  const uint32_t qi = std::min(uint32_t(quality_), 3u);
  const uint32_t levels = std::clamp(vol->cascades, 1u, quality_ == GiQuality::Low ? 2u : 4u);
  uint32_t counts[3];
  float size[3];
  for (int a = 0; a < 3; ++a) {
    size[a] = std::max(vol->size[a], 0.1f);
    counts[a] = std::clamp(uint32_t(std::floor(size[a] / want + 0.5f)), 2u, 64u);
  }
  while (uint64_t(counts[0]) * counts[1] * counts[2] * levels > 32768)
    for (uint32_t& c : counts) c = std::max(2u, c * 3 / 4);
  const bool follow = vol->follow_camera && eye;
  const V3 centre = follow ? V3{eye[0], eye[1], eye[2]} : V3{where->m.m[12], where->m.m[13], where->m.m[14]};
  d.spacing = {size[0] / float(counts[0]), size[1] / float(counts[1]), size[2] / float(counts[2])};
  for (int a = 0; a < 3; ++a) d.counts[a] = counts[a];
  const float spacing = std::min(d.spacing.x, std::min(d.spacing.y, d.spacing.z));
  d.rays = std::clamp(uint32_t(float(vol->rays) * kRays[qi] + 0.5f), 16u, 1024u);
  d.hysteresis = std::clamp(vol->hysteresis, 0.f, 0.99f);
  d.relocate = vol->relocate != 0;
  uint64_t dh = 1469598103934665603ull;
  dh = fnv(dh, d.spacing);
  dh = fnv(dh, d.counts);
  dh = fnv(dh, d.rays);
  dh = fnv(dh, d.hysteresis);
  dh = fnv(dh, d.relocate);
  dh = fnv(dh, levels);
  dh = fnv(dh, follow);
  const bool new_volume = !volume_ || dh != desc_hash_;
  if (new_volume) {
    volume_ = std::make_unique<gi::ProbeCascades>();
    volume_->configure(d, levels);
    desc_hash_ = dh;
    ++stats_.volume_builds;
    stats_.probe_updates = stats_.relocated = stats_.scrolled = 0;
  }
  bool fresh_start = new_volume;
  if (follow) {
    const uint32_t f = volume_->follow(centre);
    if (!new_volume) stats_.scrolled += f;
  } else {
    fresh_start |= volume_->place(centre);
  }

  // the region the scene is gathered from: the outermost level and half its extent around it, snapped to a quarter of the extent so
  // that the scene is rebuilt only every so often as the camera moves
  float lo[3], hi[3];
  {
    const gi::VolumeDesc& o = volume_->level(levels - 1).desc();
    const float sp[3] = {o.spacing.x, o.spacing.y, o.spacing.z}, org[3] = {o.origin.x, o.origin.y, o.origin.z};
    for (int a = 0; a < 3; ++a) {
      const float ext = sp[a] * float(o.counts[a]);
      const float q = ext * 0.25f;
      const float c = std::round((org[a] + ext * 0.5f - sp[a] * 0.5f) / q) * q;
      lo[a] = c - ext;
      hi[a] = c + ext;
    }
    ground_step_ = spacing * 0.5f;
  }

  // the scene: rebuilt when a mesh, its place, a material or the region changed
  uint64_t sh = 1469598103934665603ull;
  update_bounds(assets);
  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (world.has<EditorHidden>(ent) || (skip_ && skip_(ent)) || !in_region(mr.mesh, wm.m, lo, hi)) return;   // (only what is in the region counts)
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
  sh = fnv(sh, lo);
  sh = fnv(sh, hi);
  sh = fnv(sh, bool(ground_));
  if (sh != scene_hash_ || !scene_.built()) {
    build_scene(world, assets, lo, hi);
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

  // trace: a full update of a new volume, then the frame's share (new probes first)
  if (fresh_start)
    for (uint32_t k = 0; k < warm_; ++k) stats_.probe_updates += volume_->update(scene_, lights, 0, jobs).probes;
  uint32_t budget = vol->probes_per_frame ? std::max(1u, uint32_t(float(vol->probes_per_frame) * kWork[qi])) : 0u;
  if (vol->budget_ms > 0.f) {   // as many as fit in the time budget, by the measured cost of a probe
    const uint32_t cap = budget ? budget : volume_->probe_count();
    const uint32_t fit = ms_per_probe_ > 0.f ? uint32_t(vol->budget_ms * kWork[qi] / ms_per_probe_) : 16u;
    budget = std::clamp(fit, std::min(8u, cap), cap);
  }
  const auto t1 = std::chrono::steady_clock::now();
  const gi::UpdateStats us = volume_->update(scene_, lights, budget, jobs);
  const float trace_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t1).count();
  if (us.probes) {
    const float per = trace_ms / float(us.probes);
    ms_per_probe_ = ms_per_probe_ > 0.f ? ms_per_probe_ * 0.8f + per * 0.2f : per;
  }
  stats_.probe_updates += us.probes;
  stats_.last_probes = us.probes;
  stats_.relocated += us.relocated;
  stats_.probes = volume_->probe_count();
  stats_.active_probes = stats_.probes - us.inactive;
  stats_.levels = levels;
  stats_.reflections = vol->reflections && quality_ != GiQuality::Low;

  // the frame (layout: GiFrame)
  std::memset(frame_.v, 0, sizeof frame_.v);
  const uint32_t flags = 4u | (vol->reflections && quality_ != GiQuality::Low ? 2u : 0u);   // (bit 0, on, is pack_scene_block's)
  std::memcpy(&frame_.v[0], &flags, 4);
  std::memcpy(&frame_.v[1], &levels, 4);
  for (int a = 0; a < 3; ++a) std::memcpy(&frame_.v[4 + a], &d.counts[a], 4);
  frame_.v[7] = intensity_ = std::max(vol->intensity, 0.f);
  frame_.v[8] = d.spacing.x;
  frame_.v[9] = d.spacing.y;
  frame_.v[10] = d.spacing.z;
  frame_.v[11] = d.normal_bias;
  for (uint32_t c = 0; c < levels; ++c) {
    const V3 o = volume_->level(c).desc().origin;
    frame_.v[12 + c * 4] = o.x;
    frame_.v[13 + c * 4] = o.y;
    frame_.v[14 + c * 4] = o.z;
  }
  publish();
  stats_.last_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void GiSystem::publish() {
  // RGBA16F copies of the levels' atlases, one above the other; only the tiles of probes that changed are converted again
  const uint32_t L = volume_->levels();
  const uint32_t iw = volume_->level(0).irradiance_width(), ih = volume_->level(0).irradiance_height();
  const uint32_t dw = volume_->level(0).distance_width(), dh = volume_->level(0).distance_height();
  const bool resized = irr_tex_.width != iw || irr_tex_.height != ih * L || dist_tex_.width != dw || dist_tex_.height != dh * L || irr_tex_.mips.size() != 1;
  auto setup = [](TextureData* t, uint32_t w, uint32_t h) {
    t->width = w;
    t->height = h;
    t->srgb = false;
    t->half_float = true;
    t->format = TextureFormat::RGBA8;
    t->mips.resize(1);
    t->mips[0].assign(size_t(w) * h * 8, 0);
  };
  if (resized) {
    setup(&irr_tex_, iw, ih * L);
    setup(&dist_tex_, dw, dh * L);
  }
  // copies rows [y0, y0 + rows) x columns [x0, x0 + cols) of a level's float atlas into the texture at row offset `oy`
  auto convert = [](TextureData* t, const std::vector<float>& src, uint32_t sw, uint32_t x0, uint32_t y0, uint32_t cols, uint32_t rows, uint32_t oy) {
    for (uint32_t y = y0; y < y0 + rows; ++y)
      put_half_rgba_at(&t->mips[0][((size_t(oy) + y) * t->width + x0) * 8], &src[(size_t(y) * sw + x0) * 4], cols);
  };
  std::vector<uint32_t> dirty;
  for (uint32_t c = 0; c < L; ++c) {
    gi::ProbeVolume& v = volume_->level(c);
    bool all = false;
    v.take_dirty(&dirty, &all);
    if (all || resized) {
      convert(&irr_tex_, v.irradiance_atlas(), iw, 0, 0, iw, ih, ih * c);
      convert(&dist_tex_, v.distance_atlas(), dw, 0, 0, dw, dh, dh * c);
      continue;
    }
    const uint32_t* n = v.desc().counts;
    for (uint32_t p : dirty) {
      const uint32_t x = p % n[0], y = (p / n[0]) % n[1], z = p / (n[0] * n[1]);
      const uint32_t col = x + y * n[0];
      convert(&irr_tex_, v.irradiance_atlas(), iw, col * 8, z * 8, 8, 8, ih * c);
      convert(&dist_tex_, v.distance_atlas(), dw, col * 16, z * 16, 16, 16, dh * c);
    }
  }
  ++irr_tex_.revision;
  ++dist_tex_.revision;
  frame_.irradiance = &irr_tex_;
  frame_.distance = &dist_tex_;
  ++frame_.id;
}

}  // namespace ignis
