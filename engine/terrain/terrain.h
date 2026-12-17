// Terrain content: the Terrain component's parameters, the data built from them (heightfield + splat weights), chunk meshes at several levels of
// detail, and the baked albedo texture. Render-agnostic: everything ends up as ordinary SceneAssets meshes / textures / materials, so both GPU
// backends draw terrain without any terrain-specific shader (see terrain_scene.h for the ECS system that drives it).
//
// Chunks: the grid is cut into square chunks of `chunk_cells` cells. Chunk meshes exist at LOD 0 (every sample) .. max_lod (every 2^lod-th
// sample); they use the same triangulation as Heightfield, so a coarse chunk is exactly the coarse version of the fine surface. Vertical skirts
// around every chunk hide the cracks between neighbours drawn at different LODs. A chunk's LOD is chosen from its projected geometric error.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "render/scene_assets.h"
#include "terrain/heightfield.h"

namespace ignis::terrain {

// The Terrain component. Plain data, so it has a scene schema (terrain_scene.cpp). Layers: 0 = ground (grass), 1 = rock (steep slopes),
// 2 = sand (low ground), 3 = snow (high ground).
struct Terrain {
  char heightmap[128] = {};          // path of a raw 16-bit little-endian height file (samples_x * samples_z); empty = procedural noise
  char splatmap[128] = {};           // path of a raw RGBA8 splat file (samples_x * samples_z * 4: layer weights); empty = generated from the slope / height rules
  char height_tiles[128] = {};       // path of an IHTL tile file (height_tiles.h): the terrain is paged - only tiles near the camera are in memory, the rest comes from a coarse grid.
                                     // Size / cell come from the file (samples_x / z / cell are ignored), the splat weights follow the height / slope rules, the terrain is read-only
                                     // (no brushes, no collider); see docs/STREAMING.md. Empty = dense heights from `heightmap` / noise.
  uint32_t samples_x = 257, samples_z = 257;
  float cell = 2.f;                  // metres between samples
  float height_scale = 120.f;        // heightmap file: 0..65535 maps to [height_base, height_base + height_scale]
  float height_base = 0.f;
  // procedural heights (no heightmap file): see NoiseParams
  uint32_t seed = 1;
  float frequency = 0.004f;
  uint32_t octaves = 6;
  float lacunarity = 2.f;
  float gain = 0.5f;
  float amplitude = 40.f;
  float offset = 20.f;
  uint32_t ridged = 0;
  // chunking / level of detail
  uint32_t chunk_cells = 32;         // cells per chunk side (power of two, 4..256)
  uint32_t max_lod = 4;              // coarsest level (each level halves the resolution); limited by what the chunk size allows
  float lod_error_px = 2.5f;         // a chunk is drawn at the coarsest level whose geometric error stays below this many pixels
  // Cluster geometry (docs/CLUSTERS.md): 1 = chunks near the camera are full-resolution cluster meshes whose detail the GPU picks per cluster (instead of the
  // chunk-level LODs above, which still cover chunks whose clusters are not built yet); needs a renderer with gpu_clusters(), otherwise the full-resolution mesh is drawn.
  uint32_t clustered = 0;
  float cluster_pixels = 1.f;        // screen-space error budget of the cluster cut, pixels (a renderer option: set SceneRenderOptions::cluster_pixels from it)
  // materials
  uint32_t texture_size = 1024;      // baked albedo resolution over the whole terrain (power of two, 64..4096)
  float layer_color[12] = {0.27f, 0.40f, 0.17f,   // ground
                           0.43f, 0.40f, 0.37f,   // rock
                           0.70f, 0.64f, 0.46f,   // sand
                           0.92f, 0.94f, 0.97f};  // snow  (sRGB display colours)
  float layer_detail[4] = {0.30f, 0.35f, 0.20f, 0.08f};  // colour variation per layer (0..1)
  float layer_scale[4] = {3.f, 4.f, 2.5f, 6.f};          // size in metres of the variation's features
  float roughness = 0.92f;
  float detail_strength = 0.6f;      // fine tiling detail (grain, cracks, ripples) multiplied into the albedo by the shader, per layer (0 = off)
  float detail_scale = 0.25f;        // detail pattern repeats per metre
  float rock_start = 28.f, rock_full = 44.f;   // slope in degrees where rock starts to show / fully covers
  float sand_height = 8.f, sand_blend = 5.f;   // metres: sand below sand_height, fading out over sand_blend
  float snow_height = 70.f, snow_blend = 12.f; // metres: snow above snow_height, fading in over snow_blend
  uint32_t collide = 1;              // 1: the system gives the entity a heightfield Collider (when it is given a PhysicsWorld), so bodies and ray casts hit the ground
  uint32_t rebuild = 0;              // set to 1 to rebuild from the parameters / file; cleared by the system
  // state, written by the system
  uint32_t chunks = 0;
  uint32_t ready = 0;
};

constexpr uint32_t kTerrainLayers = 4;      // layers of the slope / height rules and of the baked albedo
constexpr uint32_t kMaxTerrainLayers = 8;   // texture layers (TerrainLayers): the splat map then has a second RGBA8 plane for layers 4..7

// Texture layers for a Terrain (optional, on the same entity): with `count` > 0 the terrain is shaded per pixel from up to 8 tiling albedo + normal
// texture pairs blended by the splat weights, instead of the baked colours. Layers 0..3 start from the slope / height rules (ground, rock, sand, snow);
// layers 4..7 show only where painted. A layer without an albedo image gets a generated texture of `color` (and a generated normal map) with the
// pattern of layer (index % 4) of the rules. Paths are relative to the project (TerrainSystem::set_base_dir); images load through
// TerrainSystem::set_image_loader (ignis_run and the editor install one), otherwise the generated textures are used.
struct TerrainLayers {
  uint32_t count = 4;                                      // layers used (0..8; 0 = off)
  char albedo[kMaxTerrainLayers][128] = {};                 // sRGB colour image per layer (empty: generated)
  char normal[kMaxTerrainLayers][128] = {};                 // tangent-space normal map per layer (empty: generated from the pattern)
  float tile[kMaxTerrainLayers] = {4, 6, 3, 8, 4, 5, 3, 4}; // metres per repeat
  float normal_strength[kMaxTerrainLayers] = {1, 1, 1, 1, 1, 1, 1, 1};
  float color[kMaxTerrainLayers * 3] = {0.27f, 0.40f, 0.17f,  0.43f, 0.40f, 0.37f,  0.70f, 0.64f, 0.46f,  0.92f, 0.94f, 0.97f,
                                        0.36f, 0.27f, 0.18f,  0.20f, 0.28f, 0.12f,  0.52f, 0.50f, 0.47f,  0.30f, 0.24f, 0.20f};  // sRGB, generated textures
                                        // (ground, rock, sand, snow, dirt, forest floor, gravel, mud)
};

// Inclusive rectangle of samples; empty when i0 > i1.
struct DirtyRect {
  uint32_t i0 = ~0u, j0 = ~0u, i1 = 0, j1 = 0;
  bool empty() const { return i0 > i1 || j0 > j1; }
  void add(uint32_t i, uint32_t j) { i0 = i < i0 ? i : i0; j0 = j < j0 ? j : j0; i1 = i > i1 ? i : i1; j1 = j > j1 ? j : j1; }
  void merge(const DirtyRect& o) { if (!o.empty()) { add(o.i0, o.j0); add(o.i1, o.j1); } }
};

// Everything a built terrain holds besides GPU assets.
struct TerrainData {
  Heightfield hf;
  Terrain rules;   // paged terrains: the parameters the splat weights are computed from on the fly (no dense splat map)
  bool paged() const { return hf.paged(); }
  // RGBA8 layer weights (r = layer 0 .. a = layer 3, summing to 255), one texel per height sample.
  std::vector<uint8_t> splat;
  // RGBA8 weights of layers 4..7 (TerrainLayers), the same size as `splat`; empty while no sample has weight there. Both planes together sum to 255.
  std::vector<uint8_t> splat2;
  uint32_t splat_revision = 0;
  // The 8 layer weights of sample `key` (j * width + i); set_weights8 allocates `splat2` when a weight of layers 4..7 becomes non-zero.
  void weights8(size_t key, uint8_t out[kMaxTerrainLayers]) const;
  void set_weights8(size_t key, const uint8_t in[kMaxTerrainLayers]);
  uint32_t splat_width() const { return hf.width(); }
  uint32_t splat_height() const { return hf.height(); }
  // Bilinear weights at local (x, z), normalised to sum to 1.
  void splat_at(float x, float z, float w[kTerrainLayers]) const;
};

// Loads the heightmap file / generates the noise heights and the rule-based splat map. Empty heightfield (and `*err`) on failure.
bool build_terrain_data(const Terrain& t, TerrainData* out, std::string* err);
// The rule-based layer weights for a surface point of slope `slope_deg` degrees at height `h` (sum 1).
void rule_weights(const Terrain& t, float slope_deg, float h, float w[kTerrainLayers]);
// Fills `data.splat` from slope / height rules of `t`.
void generate_splat(const Terrain& t, TerrainData* data, const DirtyRect* region = nullptr);  // region: only those samples (the rest keep their weights)
// Writes the heights as a raw 16-bit file and the splat map as a raw RGBA8 file (either path may be empty to skip it). `*lo` / `*hi` receive the height range the
// 16-bit values span: set the component's height_base = lo and height_scale = hi - lo to read the file back. Writes through a temporary file.
bool save_terrain_files(const TerrainData& data, const std::string& heightmap_path, const std::string& splatmap_path, float* lo, float* hi, std::string* err);
// 256-ish RGBA tileable pattern texture (linear, mean about 0.5): one pattern per layer, blotches for ground, cracks for rock, ripples for sand, soft noise for snow.
TextureData make_detail_texture(uint32_t size);
// The splat weights as a linear RGBA8 texture (one texel per height sample, mipmapped).
TextureData make_splat_texture(const TerrainData& data);
// Layers 4..7 (TerrainData::splat2) the same way; all zero while splat2 is empty.
TextureData make_splat_texture2(const TerrainData& data);
// Generated layer textures (TerrainLayers without images): a tiling albedo of `srgb_color` with the pattern `pattern` (0..3, as make_detail_texture's
// channels) and the matching tangent-space normal map (linear), `size` texels square with mips.
TextureData make_layer_albedo(const float srgb_color[3], uint32_t pattern, uint32_t size);
TextureData make_layer_normal(uint32_t pattern, uint32_t size);
// Loads a raw RGBA8 splat file for `data` (size must be hf.width * hf.height * 4); weights are renormalised to sum 255.
bool load_splat_file(const std::string& path, TerrainData* data, std::string* err);

// Resolved chunk layout of a heightfield.
struct ChunkGrid {
  uint32_t chunks_x = 0, chunks_z = 0, chunk_cells = 0;
  uint32_t count() const { return chunks_x * chunks_z; }
};
ChunkGrid make_chunk_grid(const Heightfield& hf, uint32_t chunk_cells);
// Cells of chunk (cx, cz) along x / z (chunks at the far edge may be smaller).
void chunk_cells_of(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t* nx, uint32_t* nz);
// The finest `max_lod`-capped level count a chunk of nx x nz cells supports (each level needs both counts divisible by 2^level): levels 0..result.
uint32_t chunk_max_lod(uint32_t nx, uint32_t nz, uint32_t max_lod);

struct ChunkInfo {
  float bmin[3] = {}, bmax[3] = {};  // local-space bounds of the full-resolution surface
  float error[16] = {};              // max vertical deviation (metres) of each LOD's surface from LOD 0; non-decreasing
  uint32_t lods = 1;                 // number of usable levels
};
// Bounds and per-level geometric error of one chunk (no mesh is built).
ChunkInfo analyze_chunk(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t max_lod);

// Mesh of one chunk at `lod`. Vertices are relative to the chunk's origin (sample cx * chunk_cells, cz * chunk_cells); UVs span the whole terrain
// (0..1). `skirt` = how far the edge skirts hang down in metres. One submesh using `material`.
MeshData make_chunk_mesh(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t lod, float skirt, uint32_t material);

// Picks the level to draw. `distance` = metres from the camera to the chunk's bounds, `px_per_metre_at_1m` = viewport_height / (2 tan(fov/2)),
// `tau` = pixel tolerance. Hysteresis: it only gets finer when the current level's error exceeds 1.1 * tau, and only coarser when the coarser
// level is under 0.8 * tau. `current` >= lods means none yet.
uint32_t select_lod(const ChunkInfo& info, float distance, float px_per_metre_at_1m, float tau, uint32_t current);

// Bakes the albedo of the whole terrain (size x size, sRGB RGBA8 with mips) from the splat map and the layer colours, with per-layer
// procedural variation. u = x / extent_x, v = z / extent_z (row 0 = z 0).
TextureData bake_albedo(const Terrain& t, const TerrainData& data, uint32_t size);
// Re-bakes the texels covered by the inclusive sample rectangle [i0, i1] x [j0, j1] (with a margin for filtering) into `tex` (as made by bake_albedo for the
// same terrain), rebuilds the mip chain and bumps tex->revision.
void bake_albedo_region(const Terrain& t, const TerrainData& data, TextureData* tex, uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1);

}  // namespace ignis::terrain
