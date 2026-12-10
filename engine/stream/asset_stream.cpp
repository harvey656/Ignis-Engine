#include "stream/asset_stream.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace ignis::stream {

// Texture packs, one per adopt() batch; ids are texture indexes, unique across batches.
class AssetStreamer::PackSet : public Source {
 public:
  ~PackSet() override { std::error_code ec; for (const auto& f : files_) std::filesystem::remove(f, ec); }
  bool add(const std::string& path) {
    auto p = std::make_unique<PackSource>();
    if (!p->open(path)) return false;
    std::lock_guard<std::mutex> l(m_);
    packs_.push_back(std::move(p));
    files_.push_back(path);
    return true;
  }
  bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) override {
    PackSource* p = nullptr;
    {
      std::lock_guard<std::mutex> l(m_);
      for (auto& s : packs_) if (s->has(id)) { p = s.get(); break; }
    }
    return p && p->load(id, level, out);
  }

 private:
  std::mutex m_;
  std::vector<std::unique_ptr<PackSource>> packs_;
  std::vector<std::string> files_;
};

namespace {
constexpr ResourceId kMeshIdBase = 1ull << 32;
}

AssetStreamer::AssetStreamer(const AssetStreamOptions& opt) : opt_(opt) {
  packs_ = std::make_unique<PackSet>();
  mesh_src_ = std::make_unique<MemorySource>();
  ManagerOptions mo;
  mo.workers = opt.workers;
  mo.budget_bytes = opt.texture_budget;
  tex_mgr_ = std::make_unique<Manager>(packs_.get(), mo);
  mo.workers = opt.workers ? 1 : 0;
  mo.budget_bytes = opt.mesh_budget;
  mesh_mgr_ = std::make_unique<Manager>(mesh_src_.get(), mo);
  tex_stream_ = std::make_unique<TextureStreamer>(tex_mgr_.get());
  mesh_stream_ = std::make_unique<MeshStreamer>(mesh_mgr_.get());
}

AssetStreamer::~AssetStreamer() {
  tex_stream_.reset(); mesh_stream_.reset();
  tex_mgr_.reset(); mesh_mgr_.reset();   // stop the workers before the sources go
}

void AssetStreamer::adopt(SceneAssets& assets) {
  if (assets.textures.size() < seen_textures_) { seen_textures_ = assets.textures.size(); tex_stream_->forget_from(uint32_t(seen_textures_)); }   // the lists were truncated (a system detached): start over from there
  if (assets.meshes.size() < seen_meshes_) { seen_meshes_ = assets.meshes.size(); mesh_stream_->forget_from(uint32_t(seen_meshes_)); }
  if (assets.textures.size() == seen_textures_ && assets.meshes.size() == seen_meshes_) return;
  std::vector<char> skip_mesh(assets.meshes.size(), 0), skip_tex(assets.textures.size(), 0);
  if (exclude) exclude(assets, &skip_mesh, &skip_tex);
  // textures
  std::vector<uint32_t> big;
  for (size_t t = seen_textures_; t < assets.textures.size(); ++t) {
    const TextureData& td = assets.textures[t];
    if (skip_tex[t] || td.half_float || std::max(td.width, td.height) <= opt_.min_texture_size) continue;
    uint32_t levels = 1;
    for (uint32_t w = td.width, h = td.height; w > 1 || h > 1; ++levels) { w = std::max(w >> 1, 1u); h = std::max(h >> 1, 1u); }
    if (td.mips.size() != levels) continue;   // needs the full chain
    big.push_back(uint32_t(t));
  }
  if (!big.empty()) {
    const std::filesystem::path dir = opt_.spill_dir.empty() ? std::filesystem::temp_directory_path() : std::filesystem::path(opt_.spill_dir);
    const std::string file = (dir / ("ignis_stream_" + std::to_string(uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())) + "_" + std::to_string(batch_++) + ".pak")).string();
    if (write_texture_pack(file, assets, big) && packs_->add(file)) {
      for (uint32_t t : big) tex_stream_->add(assets, t, t, opt_.texture_baseline);
    } else {
      std::error_code ec;
      std::filesystem::remove(file, ec);
      std::fprintf(stderr, "stream: could not write the texture pack %s\n", file.c_str());
    }
  }
  seen_textures_ = assets.textures.size();
  // meshes
  for (size_t m = seen_meshes_; m < assets.meshes.size(); ++m) {
    if (skip_mesh[m] || assets.meshes[m].indices.size() < size_t(opt_.min_mesh_triangles) * 3) continue;
    mesh_stream_->add(assets, uint32_t(m), kMeshIdBase + m, opt_.mesh_levels, mesh_src_.get());
  }
  seen_meshes_ = assets.meshes.size();
}

bool AssetStreamer::update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame) {
  bool changed = tex_stream_->update(assets, list, proj_scale, frame);
  changed |= mesh_stream_->update(assets, list, proj_scale, frame);
  return changed;
}

AssetStreamer::Stats AssetStreamer::stats() const {
  Stats s;
  s.textures = tex_stream_->managed();
  s.meshes = mesh_stream_->managed();
  s.texture_io = tex_mgr_->stats();
  s.mesh_io = mesh_mgr_->stats();
  return s;
}

}  // namespace ignis::stream
