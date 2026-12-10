// CPU heightfield: a regular grid of heights (metres) with the queries every terrain consumer needs - height, normal, bounds, ray casts - plus
// procedural generation and 8/16-bit import. The renderer's chunk meshes, the physics collider and the editor's brushes all read this one grid, so
// they agree exactly.
//
// Layout: sample (i, j) sits at local x = i * cell, z = j * cell (i along +X, j along +Z, row-major `heights[j * width + i]`); the origin is the
// terrain's minimum corner and y is up. Every cell (i..i+1, j..j+1) is split into two triangles along the diagonal from (i, j) to (i+1, j+1):
//   (i,j) (i,j+1) (i+1,j+1)   and   (i,j) (i+1,j+1) (i+1,j)      (both counter-clockwise seen from +Y)
// height_at() interpolates on exactly those triangles, so it equals the rendered surface and the physics surface, not just something close to it.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace ignis::terrain {

class HeightPager;   // height_tiles.h

struct HeightHit {
  float t = 0;          // distance along the (normalised) ray
  float point[3] = {};  // local-space hit position
  float normal[3] = {0, 1, 0};  // geometric normal of the triangle that was hit (always the upward-facing one)
  uint32_t cell_x = 0, cell_z = 0;
};

class Heightfield {
 public:
  Heightfield() = default;
  // `width` x `height` samples (each >= 2), `cell` metres apart, all at `fill`.
  Heightfield(uint32_t width, uint32_t height, float cell, float fill = 0.f);

  bool valid() const { return width_ >= 2 && height_ >= 2 && cell_ > 0.f && (pager_ || heights.size() == size_t(width_) * height_); }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  float cell() const { return cell_; }
  float extent_x() const { return float(width_ - 1) * cell_; }
  float extent_z() const { return float(height_ - 1) * cell_; }

  std::vector<float> heights;  // row-major; edit freely, then call touch(). Empty while a pager is attached (see below)
  uint32_t revision = 0;       // bump (touch) after editing so caches (meshes, colliders) know to rebuild
  void touch() { ++revision; }

  float at(uint32_t i, uint32_t j) const;        // sample, indices clamped to the grid
  void set(uint32_t i, uint32_t j, float h);     // ignored outside the grid; does not bump `revision`
  bool contains(float x, float z) const { return x >= 0.f && z >= 0.f && x <= extent_x() && z <= extent_z(); }

  // Height of the triangulated surface at local (x, z); positions outside the grid are clamped to its edge.
  float height_at(float x, float z) const;
  // Geometric (flat) normal of the triangle under (x, z), unit length, y > 0.
  void normal_at(float x, float z, float out[3]) const;
  // Smooth normal at a grid vertex (central differences), unit length. Used for vertex normals so lighting does not show the facets.
  void vertex_normal(uint32_t i, uint32_t j, float out[3]) const;
  // Lowest / highest sample in the inclusive sample rectangle [i0, i1] x [j0, j1] (clamped to the grid).
  void range(uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1, float* lo, float* hi) const;

  // Nearest intersection of the ray (origin o, direction d - need not be unit length) with the surface within `max_distance` metres. Two-sided: a
  // ray starting below the surface hits it from underneath. Walks the grid cells the ray crosses (3D DDA), so cost grows with the cells crossed,
  // not with the grid size.
  bool raycast(const float o[3], const float d[3], float max_distance, HeightHit* hit) const;

 // Paged mode (height_tiles.h): the grid lives in a tile file; `heights` stays empty and every read goes through the pager (resident tile = exact, otherwise the coarse
 // grid). Read-only: set() does nothing and brushes refuse a paged terrain. The size comes from the file.
 void attach_pager(std::shared_ptr<HeightPager> pager);
 bool paged() const { return pager_ != nullptr; }
 HeightPager* pager() const { return pager_.get(); }

 private:
  std::shared_ptr<HeightPager> pager_;
  uint32_t width_ = 0, height_ = 0;
  float cell_ = 1.f;
};

// ---- procedural generation ------------------------------------------------------------------------------------------------
struct NoiseParams {
  uint32_t seed = 1;
  float frequency = 0.01f;   // cycles per metre of the first octave
  uint32_t octaves = 5;      // 1..12
  float lacunarity = 2.f;    // frequency multiplier per octave
  float gain = 0.5f;         // amplitude multiplier per octave
  float amplitude = 40.f;    // metres: the result of fbm() is scaled by this
  float offset = 0.f;        // metres added to every height
  bool ridged = false;       // sharp ridges (1 - |noise|) instead of rolling hills
};

// 2D gradient noise in about [-1, 1]; deterministic for a given (x, z, seed) on every platform.
float gradient_noise(float x, float z, uint32_t seed);
// Fractal sum of gradient_noise octaves, normalised to about [-1, 1] before `amplitude` / `offset` are applied.
float fbm(float x, float z, const NoiseParams& p);
// A width x height grid of `cell`-spaced samples with height = offset + amplitude * fbm(x, z).
Heightfield make_noise_heightfield(uint32_t width, uint32_t height, float cell, const NoiseParams& p);

// ---- import / export ------------------------------------------------------------------------------------------------------
// 16-bit (0..65535) and 8-bit samples map linearly to [base, base + scale] metres. `samples` holds width * height values, row 0 first (z = 0).
Heightfield from_u16(const uint16_t* samples, uint32_t width, uint32_t height, float cell, float scale, float base = 0.f);
Heightfield from_u8(const uint8_t* samples, uint32_t width, uint32_t height, float cell, float scale, float base = 0.f);
// Quantises to 16 bits over [lo, hi] (the grid's own range when lo >= hi); returns the range used, so from_u16(..., hi - lo, lo) reproduces it.
std::vector<uint16_t> to_u16(const Heightfield& hf, float* lo, float* hi);
// Raw little-endian 16-bit "R16" files as used by most terrain tools: width * height * 2 bytes. Returns an empty (invalid) Heightfield when the size does not match.
Heightfield from_r16_bytes(const uint8_t* bytes, size_t size, uint32_t width, uint32_t height, float cell, float scale, float base = 0.f);
std::vector<uint8_t> to_r16_bytes(const Heightfield& hf, float* lo, float* hi);

}  // namespace ignis::terrain
