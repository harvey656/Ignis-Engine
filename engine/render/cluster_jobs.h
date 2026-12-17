#pragma once
// CPU side of the GPU cull jobs shared by the Vulkan and D3D12 scene renderers (layout: shaders/cluster_cull.comp). A job is 72 words; an "item job" is a plain submesh with one
// synthetic cluster record stored behind the last job; a shadow-tile job tests against the tile's own pyramid.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "scene/transform.h"
#include "render/scene_assets.h"

namespace ignis::cluster_jobs {

constexpr size_t kJobWords = 72;
constexpr uint32_t kFlagFrustumOcclusion = 1, kFlagQueueLate = 2, kFlagItem = 4, kFlagNoFrustum = 8;

inline void set_u32(float* job, size_t word, uint32_t v) { std::memcpy(job + word, &v, 4); }
inline uint32_t get_u32(const float* job, size_t word) { uint32_t v; std::memcpy(&v, job + word, 4); return v; }

// Appends a job and returns a pointer to its words (valid until the next append). `model` is the object's world matrix, rows go to words 12..23.
inline float* append_job(std::vector<float>* data, uint32_t cluster_slot, uint32_t cluster_count, uint32_t cmd_base, uint32_t flags, const Mat4& model, float px_scale,
                         float max_px, const float camera[3], const float planes[6][4]) {
  const size_t o = data->size();
  data->resize(o + kJobWords, 0.f);
  float* f = data->data() + o;
  set_u32(f, 0, cluster_slot); set_u32(f, 1, cluster_count); set_u32(f, 2, cmd_base); set_u32(f, 3, flags);
  float sc = 0.f;
  for (int c = 0; c < 3; ++c) sc = std::max(sc, std::sqrt(model.m[c * 4] * model.m[c * 4] + model.m[c * 4 + 1] * model.m[c * 4 + 1] + model.m[c * 4 + 2] * model.m[c * 4 + 2]));
  f[4] = px_scale; f[5] = max_px; f[6] = sc;
  for (int a = 0; a < 3; ++a) f[8 + a] = camera[a];
  for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) f[12 + r * 4 + c] = model.m[c * 4 + r];
  for (int k = 0; k < 6; ++k) for (int c = 0; c < 4; ++c) f[24 + k * 4 + c] = planes[k][c];
  return f;
}

// Points a job at a depth pyramid: offset inside the jobs buffer (0 with `slot1` != 0: a pyramid of its own), size, view-projection it was rendered with, bindless slot + 1 (0 = the jobs buffer).
inline void set_pyramid(float* job, uint32_t offset, uint32_t w, uint32_t h, uint32_t levels, const Mat4& vp, uint32_t slot1) {
  const uint32_t d[4] = {offset, w, h, levels};
  std::memcpy(job + 48, d, sizeof d);
  for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) job[52 + r * 4 + c] = vp.at(r, c);
  set_u32(job, 68, slot1);
}

// A shadow-tile job: occlusion by the tile's pyramid, no frustum test (the CPU culled the caster against the tile).
inline void set_tile_pyramid(float* job, uint32_t w, uint32_t h, uint32_t levels, const Mat4& vp, uint32_t slot) {
  set_u32(job, 3, get_u32(job, 3) | kFlagFrustumOcclusion | kFlagNoFrustum);
  set_pyramid(job, 0, w, h, levels, vp, slot + 1);
}

// One synthetic cluster for an item job: the submesh's bounding sphere, error 0, no parent; the base vertex rides in parent_center.x.
// `first_index` / `index_count`: the range to draw (the submesh's own, or one of its LODs; see lod_range).
inline void append_item_record(std::vector<float>* data, const SubMesh& sm, uint32_t first_index, uint32_t index_count) {
  float rec[12] = {};
  float r2 = 0.f;
  for (int a = 0; a < 3; ++a) { rec[a] = 0.5f * (sm.bmin[a] + sm.bmax[a]); const float h = 0.5f * (sm.bmax[a] - sm.bmin[a]); r2 += h * h; }
  rec[3] = std::sqrt(r2);
  const int32_t bv = sm.base_vertex;
  std::memcpy(rec + 4, &bv, 4);
  rec[9] = 3.4e38f;
  std::memcpy(rec + 10, &first_index, 4);
  std::memcpy(rec + 11, &index_count, 4);
  data->insert(data->end(), rec, rec + 12);
}

// A tile's pyramid describes the light as it looked when it was built: usable while the light still looks the same way (same kind, view axis within ~5 degrees).
inline bool shadow_view_compatible(const Mat4& old_vp, bool old_persp, const Mat4& vp, bool persp) {
  if (old_persp != persp) return false;
  auto axis = [](const Mat4& m, float* d) {
    float l = 0.f;
    for (int c = 0; c < 3; ++c) { d[c] = m.at(2, c); l += d[c] * d[c]; }
    l = std::sqrt(l);
    if (l < 1e-12f) return false;
    for (int c = 0; c < 3; ++c) d[c] /= l;
    return true;
  };
  float a[3], b[3];
  if (!axis(old_vp, a) || !axis(vp, b)) return false;
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] > 0.995f;
}

}  // namespace ignis::cluster_jobs
