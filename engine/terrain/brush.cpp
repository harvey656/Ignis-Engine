#include "terrain/brush.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ignis::terrain {

float brush_weight(const Brush& b, float d) {
  if (!(b.radius > 0.f) || d >= b.radius) return 0.f;
  const float inner = std::clamp(b.hardness, 0.f, 0.999f) * b.radius;
  if (d <= inner) return 1.f;
  const float t = 1.f - (d - inner) / (b.radius - inner);
  return t * t * (3.f - 2.f * t);
}

namespace {
// Samples whose distance to (x, z) is below the radius lie inside this rectangle.
DirtyRect brush_rect(const Heightfield& hf, const Brush& b, float x, float z) {
  DirtyRect r;
  if (!hf.valid() || !(b.radius > 0.f)) return r;
  const float c = hf.cell();
  const float fi0 = std::floor((x - b.radius) / c), fi1 = std::ceil((x + b.radius) / c);
  const float fj0 = std::floor((z - b.radius) / c), fj1 = std::ceil((z + b.radius) / c);
  if (fi1 < 0.f || fj1 < 0.f || fi0 > float(hf.width() - 1) || fj0 > float(hf.height() - 1)) return r;
  r.i0 = uint32_t(std::max(fi0, 0.f)); r.i1 = uint32_t(std::min(fi1, float(hf.width() - 1)));
  r.j0 = uint32_t(std::max(fj0, 0.f)); r.j1 = uint32_t(std::min(fj1, float(hf.height() - 1)));
  return r;
}

// A fixed pseudo-random value in [0, 1) per sample: dithers the rounding of small splat changes so slow painting still accumulates.
float dither(uint32_t i, uint32_t j) {
  uint32_t h = i * 0x9E3779B1u ^ (j + 0x7F4A7C15u) * 0x85EBCA77u;
  h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
  return float(h & 0xFFFFu) / 65536.f;
}
}  // namespace

BrushResult apply_brush(TerrainData* data, const Brush& b, float x, float z, float dt, TerrainHistory* history) {
  BrushResult out;
  Heightfield& hf = data->hf;
  DirtyRect r = brush_rect(hf, b, x, z);
  if (hf.paged() || r.empty() || !(dt > 0.f)) return out;   // paged terrain is read-only
  if (history && history->in_stroke()) history->capture(*data, r);
  const float cell = hf.cell();
  auto weight_at = [&](uint32_t i, uint32_t j) {
    const float dx = float(i) * cell - x, dz = float(j) * cell - z;
    return brush_weight(b, std::sqrt(dx * dx + dz * dz));
  };

  if (b.mode == BrushMode::Paint) {
    if (data->splat.size() != size_t(hf.width()) * hf.height() * 4) return out;
    const uint32_t layer = std::min(b.layer, kMaxTerrainLayers - 1);
    for (uint32_t j = r.j0; j <= r.j1; ++j)
      for (uint32_t i = r.i0; i <= r.i1; ++i) {
        const float w = weight_at(i, j);
        if (w <= 0.f) continue;
        const size_t key = size_t(j) * hf.width() + i;
        uint8_t s[kMaxTerrainLayers];
        data->weights8(key, s);
        float p[kMaxTerrainLayers];
        for (uint32_t c = 0; c < kMaxTerrainLayers; ++c) p[c] = float(s[c]) / 255.f;
        const float grown = std::min(1.f, p[layer] + w * b.strength * dt * 2.f);
        const float others_old = 1.f - p[layer], others_new = 1.f - grown;
        for (uint32_t c = 0; c < kMaxTerrainLayers; ++c) {
          if (c == layer) p[c] = grown;
          else p[c] = others_old > 1e-6f ? p[c] * others_new / others_old : 0.f;
        }
        const float d = dither(i, j);
        int q[kMaxTerrainLayers], sum = 0;
        uint32_t best = 0;
        for (uint32_t c = 0; c < kMaxTerrainLayers; ++c) { q[c] = int(std::floor(p[c] * 255.f + d)); sum += q[c]; if (p[c] > p[best]) best = c; }
        q[best] = std::clamp(q[best] + (255 - sum), 0, 255);
        uint8_t qn[kMaxTerrainLayers];
        bool changed = false;
        for (uint32_t c = 0; c < kMaxTerrainLayers; ++c) { qn[c] = uint8_t(q[c]); if (s[c] != qn[c]) changed = true; }
        if (changed) { data->set_weights8(key, qn); out.splat.add(i, j); }
      }
    if (!out.splat.empty()) ++data->splat_revision;
    return out;
  }

  // smoothing reads the neighbourhood as it was before the dab: a copy of the rectangle plus a one-sample border (clamped at the grid's edge)
  std::vector<float> src;
  const uint32_t sw = r.i1 - r.i0 + 3;
  if (b.mode == BrushMode::Smooth) {
    const uint32_t sh = r.j1 - r.j0 + 3;
    src.resize(size_t(sw) * sh);
    for (uint32_t j = 0; j < sh; ++j)
      for (uint32_t i = 0; i < sw; ++i) {
        const int ii = std::max(0, int(r.i0) + int(i) - 1), jj = std::max(0, int(r.j0) + int(j) - 1);
        src[size_t(j) * sw + i] = hf.at(uint32_t(ii), uint32_t(jj));  // at() clamps the far edge
      }
  }
  for (uint32_t j = r.j0; j <= r.j1; ++j)
    for (uint32_t i = r.i0; i <= r.i1; ++i) {
      const float w = weight_at(i, j);
      if (w <= 0.f) continue;
      float& h = hf.heights[size_t(j) * hf.width() + i];
      const float before = h;
      switch (b.mode) {
        case BrushMode::Raise: h += w * b.strength * dt; break;
        case BrushMode::Lower: h -= w * b.strength * dt; break;
        case BrushMode::Smooth: {
          float sum = 0.f;
          for (int dj = 0; dj < 3; ++dj)
            for (int di = 0; di < 3; ++di) sum += src[size_t(j - r.j0 + uint32_t(dj)) * sw + (i - r.i0 + uint32_t(di))];
          h += (sum / 9.f - h) * std::min(1.f, w * b.strength * dt * 4.f);
          break;
        }
        case BrushMode::Flatten: h += (b.flatten_height - h) * std::min(1.f, w * b.strength * dt * 4.f); break;
        case BrushMode::Paint: break;
      }
      if (h != before) out.heights.add(i, j);
    }
  if (!out.heights.empty()) hf.touch();
  return out;
}

// ---- history ----------------------------------------------------------------------------------------------------------------
void TerrainHistory::begin_stroke() {
  saved_.clear();
  stroking_ = true;
}

void TerrainHistory::capture(const TerrainData& data, const DirtyRect& r) {
  const uint32_t w = data.hf.width();
  const bool has_splat = data.splat.size() == size_t(w) * data.hf.height() * 4;
  for (uint32_t j = r.j0; j <= r.j1; ++j)
    for (uint32_t i = r.i0; i <= r.i1; ++i) {
      const uint64_t key = uint64_t(j) * w + i;
      if (saved_.count(key)) continue;
      Saved s{};
      s.h = data.hf.heights[key];
      if (has_splat) data.weights8(key, s.s);
      saved_.emplace(key, s);
    }
}

bool TerrainHistory::end_stroke(const TerrainData& data) {
  stroking_ = false;
  const uint32_t w = data.hf.width();
  const bool has_splat = data.splat.size() == size_t(w) * data.hf.height() * 4;
  Patch p;
  DirtyRect box;
  for (const auto& [key, sv] : saved_) {
    const bool h_diff = data.hf.heights[key] != sv.h;
    bool s_diff = false;
    if (has_splat) { uint8_t cur[kMaxTerrainLayers]; data.weights8(key, cur); s_diff = std::memcmp(cur, sv.s, sizeof cur) != 0; }
    if (!h_diff && !s_diff) continue;
    p.heights_changed |= h_diff;
    p.splat_changed |= s_diff;
    box.add(uint32_t(key % w), uint32_t(key / w));
  }
  if (box.empty()) { saved_.clear(); return false; }
  p.rect = box;
  p.w = box.i1 - box.i0 + 1;
  const uint32_t ph = box.j1 - box.j0 + 1;
  p.h_before.resize(size_t(p.w) * ph);
  p.h_after.resize(p.h_before.size());
  if (has_splat) { p.s_before.resize(p.h_before.size() * kMaxTerrainLayers); p.s_after.resize(p.s_before.size()); }
  for (uint32_t j = 0; j < ph; ++j)
    for (uint32_t i = 0; i < p.w; ++i) {
      const uint64_t key = uint64_t(box.j0 + j) * w + (box.i0 + i);
      const size_t k = size_t(j) * p.w + i;
      const auto it = saved_.find(key);  // cells the stroke never captured did not change: before == after
      p.h_after[k] = data.hf.heights[key];
      p.h_before[k] = it != saved_.end() ? it->second.h : p.h_after[k];
      if (has_splat) {
        data.weights8(key, &p.s_after[k * kMaxTerrainLayers]);
        for (uint32_t c = 0; c < kMaxTerrainLayers; ++c)
          p.s_before[k * kMaxTerrainLayers + c] = it != saved_.end() ? it->second.s[c] : p.s_after[k * kMaxTerrainLayers + c];
      }
    }
  saved_.clear();
  undo_.push_back(std::move(p));
  redo_.clear();
  if (undo_.size() > max_depth) undo_.erase(undo_.begin());
  return true;
}

BrushResult TerrainHistory::apply_patch(const Patch& p, bool before, TerrainData* data) {
  BrushResult out;
  const uint32_t w = data->hf.width();
  const std::vector<float>& hs = before ? p.h_before : p.h_after;
  const std::vector<uint8_t>& ss = before ? p.s_before : p.s_after;
  const bool has_splat = !ss.empty() && data->splat.size() == size_t(w) * data->hf.height() * 4;
  const uint32_t ph = p.rect.j1 - p.rect.j0 + 1;
  for (uint32_t j = 0; j < ph; ++j)
    for (uint32_t i = 0; i < p.w; ++i) {
      const uint64_t key = uint64_t(p.rect.j0 + j) * w + (p.rect.i0 + i);
      const size_t k = size_t(j) * p.w + i;
      if (p.heights_changed && data->hf.heights[key] != hs[k]) { data->hf.heights[key] = hs[k]; out.heights.add(p.rect.i0 + i, p.rect.j0 + j); }
      if (has_splat && p.splat_changed) {
        uint8_t cur[kMaxTerrainLayers];
        data->weights8(key, cur);
        if (std::memcmp(cur, &ss[k * kMaxTerrainLayers], sizeof cur) != 0) { data->set_weights8(key, &ss[k * kMaxTerrainLayers]); out.splat.add(p.rect.i0 + i, p.rect.j0 + j); }
      }
    }
  if (!out.heights.empty()) data->hf.touch();
  if (!out.splat.empty()) ++data->splat_revision;
  return out;
}

BrushResult TerrainHistory::undo(TerrainData* data) {
  if (undo_.empty()) return {};
  Patch p = std::move(undo_.back());
  undo_.pop_back();
  BrushResult r = apply_patch(p, true, data);
  redo_.push_back(std::move(p));
  return r;
}

BrushResult TerrainHistory::redo(TerrainData* data) {
  if (redo_.empty()) return {};
  Patch p = std::move(redo_.back());
  redo_.pop_back();
  BrushResult r = apply_patch(p, false, data);
  undo_.push_back(std::move(p));
  return r;
}

}  // namespace ignis::terrain
