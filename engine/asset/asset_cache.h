// Cooked models and the asset cache.
//
// Importing a model can be slow: decoding images, mip chains and BC7 compression, simplifying LODs, lightmap UVs. A *cooked* model (.icm, Ignis
// cooked model) is the result of all that: the gltf::Asset after its import settings, with every texture processed (prepared_textures) and the
// encoded images dropped, stored as one deflated binary file. Loading it is a read and a copy.
//
// load_model() (asset/import_settings.h) uses cooked models in two ways:
//   * the cache: with a cache folder set (set_asset_cache_dir; the editor and `ignis_run --project` use <project>/.cache/cooked), the first load of
//     a model cooks it and writes <folder>/<key>.icm, where the key is the model's absolute path, its import settings and the engine version.
//     Later loads check the files it was made from (the model, its buffers, images and .mtl files: size and time, then content when those
//     changed) and use it while they are unchanged, else cook it again. Least recently used files go once the folder is over its size limit.
//   * a cooked manifest: a packaged game (editor/package.h) has no model sources, only <game>/cooked/manifest.json naming the cooked file of each
//     model path. With the manifest set (set_cooked_manifest; `ignis_run` does it when the project has one), those paths load from it unchecked.
//
// The .icm reader checks every size and count (a damaged or hostile file fails with a message, never reads out of bounds).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "asset/gltf.h"

namespace ignis {

struct ImportSettings;

// Bump when anything that cooking does changes its output (the processing code, the format): every cached file is then made again.
inline constexpr uint32_t kCookedModelVersion = 1;

struct CookedDependency {
  std::string path;     // as the loader opened it
  uint64_t size = 0;
  int64_t mtime = 0;    // file time, in the file system clock's ticks
  uint64_t hash = 0;    // FNV-1a 64 of the content
};

struct CookedModel {
  gltf::Asset asset;
  std::string settings_json;               // the import settings it was made with (import_settings_to_json)
  std::string engine_version;
  std::vector<CookedDependency> dependencies;
};

// Loads `path` with `settings` applied and every texture processed; the encoded images are dropped. Throws what loading throws.
gltf::Asset cook_model(const std::string& path, const ImportSettings& settings);
// The stamps of the asset's files_read (missing files are left out).
std::vector<CookedDependency> stamp_dependencies(const std::vector<std::string>& files);
// True when every dependency still has its size and time, or else its content hash.
bool dependencies_current(const std::vector<CookedDependency>& deps);

std::vector<uint8_t> write_cooked_model(const CookedModel& m);
bool write_cooked_model_file(const std::string& path, const CookedModel& m, std::string* error = nullptr);   // via a temporary file and rename
bool read_cooked_model(const uint8_t* data, size_t size, CookedModel* out, std::string* error = nullptr);
bool read_cooked_model_file(const std::string& path, CookedModel* out, std::string* error = nullptr);

uint64_t fnv1a64(const void* data, size_t size, uint64_t h = 1469598103934665603ull);
bool hash_file(const std::string& path, uint64_t* hash, uint64_t* size = nullptr);

// ---- the cache ----
// "" turns it off (the default). The folder is made when the first file is written.
void set_asset_cache_dir(const std::string& dir);
std::string asset_cache_dir();
void set_asset_cache_limit(uint64_t bytes);   // default 4 GiB; 0 = no limit
uint64_t asset_cache_limit();
// The cache file a model would use with these settings ("" with the cache off).
std::string asset_cache_file(const std::string& model_path, const std::string& settings_json);

// ---- packaged games ----
// Reads `manifest` ({"format": "ignis-cooked", "version": 1, "models": {"<path relative to root>": "<file relative to the manifest>"}}); model
// paths given to load_model are matched relative to `root` (default: the current folder). "" clears it. False and *error when it cannot be read.
bool set_cooked_manifest(const std::string& manifest, const std::string& root = "", std::string* error = nullptr);
std::string cooked_manifest_path();
// The cooked file the manifest names for a model path ("" when there is none).
std::string manifest_cooked_file(const std::string& model_path);

struct AssetCacheStats {
  uint32_t hits = 0;           // loaded from a cached file
  uint32_t cooked = 0;         // made and written
  uint32_t stale = 0;          // cached file out of date (counted in `cooked` too)
  uint32_t manifest_hits = 0;  // loaded through the cooked manifest
  uint32_t failures = 0;       // unreadable cached / manifest files and failed writes (the model then loads from its source)
};
AssetCacheStats asset_cache_stats();
void reset_asset_cache_stats();

// Total size of the .icm files in the cache folder, and removing them (returns how many). Prune removes the least recently used until the
// folder is within `bytes`.
uint64_t asset_cache_size(size_t* files = nullptr);
size_t clear_asset_cache();
size_t prune_asset_cache(uint64_t bytes);

// What load_model does: the manifest, then the cache, then the source. `settings` are the model's (already read from its sidecar); the
// returned asset has them applied. `used_json` (optional) receives the settings the result was made with.
gltf::Asset load_model_cached(const std::string& path, const ImportSettings& settings, std::string* used_json = nullptr);

}  // namespace ignis
