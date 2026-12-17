#include "stream/texture_stream.h"

#include <algorithm>
#include <cmath>

namespace ignis::stream {

namespace {
uint32_t chain_length(uint32_t w, uint32_t h) {
  uint32_t n = 1;
  while (w > 1 || h > 1) { w = std::max(w >> 1, 1u); h = std::max(h >> 1, 1u); ++n; }
  return n;
}
}  // namespace

bool write_texture_pack(const std::string& path, const SceneAssets& assets, const std::vector<uint32_t>& textures, ResourceId id_base) {
  std::vector<PackEntry> entries;
  for (uint32_t t : textures) {
    if (t >= assets.textures.size()) return false;
    PackEntry e;
    e.id = id_base + t;
    e.levels = assets.textures[t].mips;
    entries.push_back(std::move(e));
  }
  return write_pack(path, entries);
}

bool TextureStreamer::add(SceneAssets& assets, uint32_t index, ResourceId id, uint32_t baseline_size) {
  if (index >= assets.textures.size()) return false;
  TextureData& t = assets.textures[index];
  const uint32_t levels = chain_length(t.width, t.height);
  if (t.mips.size() != levels) return false;
  Tex info;
  info.id = id; info.width = t.width; info.height = t.height; info.levels = levels; info.half_float = t.half_float; info.format = t.format;
  uint32_t baseline = 0;  // finest level kept resident
  // block-compressed textures keep a top level that is a whole number of blocks (D3D12 needs a multiple of 4 for the texture's own size)
  auto whole_blocks = [&](uint32_t l) { return !is_block_compressed(t.format) || (t.mip_width(l) % 4 == 0 && t.mip_height(l) % 4 == 0); };
  while (baseline + 1 < levels && std::max(t.mip_width(baseline), t.mip_height(baseline)) > std::max(baseline_size, 1u) && whole_blocks(baseline + 1)) ++baseline;
  ResourceDesc d;
  d.id = id;
  d.baseline = baseline;
  d.exact_sizes = true;   // a level of the wrong size (a stale pack) fails its load instead of breaking the chain
  for (uint32_t l = 0; l < levels; ++l) d.level_bytes.push_back(uint64_t(t.level_bytes(l)));
  // drop the mips above the baseline from the texture
  t.mips.erase(t.mips.begin(), t.mips.begin() + baseline);
  t.width = info.width >> baseline ? info.width >> baseline : 1;
  t.height = info.height >> baseline ? info.height >> baseline : 1;
  ++t.revision;
  info.rev = t.revision;
  mgr_->add(d);
  tex_[index] = info;
  return true;
}

float TextureStreamer::mesh_uv_density(const SceneAssets& assets, uint32_t mesh, uint32_t submesh) {
  const uint64_t key = (uint64_t(mesh) << 32) | submesh;
  auto it = density_.find(key);
  if (it != density_.end()) return it->second;
  const MeshData& m = assets.meshes[mesh];
  const SubMesh& sm = m.submeshes[submesh];
  // area weighted sqrt(total uv area / total world area) over up to 128 evenly spaced triangles (uv units per metre in object space)
  const uint32_t tris = sm.index_count / 3;
  double uv_sum = 0, world_sum = 0;
  uint32_t n = 0;
  const uint32_t step = std::max(tris / 128, 1u);
  for (uint32_t t = 0; t < tris; t += step) {
    const uint32_t i0 = m.indices[sm.first_index + t * 3] + uint32_t(sm.base_vertex), i1 = m.indices[sm.first_index + t * 3 + 1] + uint32_t(sm.base_vertex),
                   i2 = m.indices[sm.first_index + t * 3 + 2] + uint32_t(sm.base_vertex);
    if (i0 >= m.vertices.size() || i1 >= m.vertices.size() || i2 >= m.vertices.size()) continue;
    const Vertex &a = m.vertices[i0], &b = m.vertices[i1], &c = m.vertices[i2];
    const double e1[3] = {double(b.pos[0] - a.pos[0]), double(b.pos[1] - a.pos[1]), double(b.pos[2] - a.pos[2])};
    const double e2[3] = {double(c.pos[0] - a.pos[0]), double(c.pos[1] - a.pos[1]), double(c.pos[2] - a.pos[2])};
    const double cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
    const double world = 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
    const double u1 = double(b.uv[0] - a.uv[0]), v1 = double(b.uv[1] - a.uv[1]), u2 = double(c.uv[0] - a.uv[0]), v2 = double(c.uv[1] - a.uv[1]);
    const double uvarea = 0.5 * std::fabs(u1 * v2 - u2 * v1);
    if (world < 1e-9 || uvarea < 1e-12) continue;
    uv_sum += uvarea;
    world_sum += world;
    ++n;
  }
  const float d = n ? float(std::sqrt(uv_sum / world_sum)) : 0.f;
  density_[key] = d;
  return d;
}

void TextureStreamer::forget_from(uint32_t first) {
  std::vector<uint32_t> gone;
  for (const auto& kv : tex_) if (kv.first >= first) gone.push_back(kv.first);
  for (uint32_t i : gone) forget(i);
}

void TextureStreamer::forget(uint32_t index) {
  auto it = tex_.find(index);
  if (it == tex_.end()) return;
  mgr_->remove(it->second.id);
  tex_.erase(it);
  hints_.erase(index);
}

bool TextureStreamer::update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame) {
  {  // textures rewritten by someone else (painted terrain, a script) are no longer ours
    std::vector<uint32_t> gone;
    for (const auto& kv : tex_) if (kv.first >= assets.textures.size() || assets.textures[kv.first].revision != kv.second.rev) gone.push_back(kv.first);
    for (uint32_t i : gone) forget(i);
  }
  // demand: the finest mip any user of each streamed texture would sample
  std::unordered_map<uint32_t, std::pair<float, float>> need;  // texture -> (finest mip as float, priority)
  auto note = [&](int tex, const DrawItem& it, float uv_per_metre_scale, const SubMesh& sm) {
    if (tex < 0) return;
    auto ti = tex_.find(uint32_t(tex));
    if (ti == tex_.end()) return;
    const Tex& t = ti->second;
    float uvpm = uv_per_metre_scale;
    auto hi = hints_.find(uint32_t(tex));
    if (hi != hints_.end() && hi->second.uv_per_metre > 0.f) uvpm = hi->second.uv_per_metre;
    // distance to the item's bounds (world), uniform scale of the model
    float sc = 0.f;
    for (int c = 0; c < 3; ++c) sc = std::max(sc, std::sqrt(it.model.m[c * 4] * it.model.m[c * 4] + it.model.m[c * 4 + 1] * it.model.m[c * 4 + 1] + it.model.m[c * 4 + 2] * it.model.m[c * 4 + 2]));
    float d2 = 0.f;
    for (int a = 0; a < 3; ++a) {
      const float lo = sm.bmin[a], hi2 = sm.bmax[a];
      float c = list.camera_position[a];
      // camera in object space (rigid + uniform scale assumed)
      (void)lo; (void)hi2; (void)c;
    }
    (void)d2;
    // object-space camera
    float o[3];
    for (int a = 0; a < 3; ++a) o[a] = list.camera_position[a] - it.model.m[12 + a];
    float cam_obj[3];
    for (int a = 0; a < 3; ++a) cam_obj[a] = (it.model.m[a * 4] * o[0] + it.model.m[a * 4 + 1] * o[1] + it.model.m[a * 4 + 2] * o[2]) / std::max(sc * sc, 1e-12f);
    float dd = 0.f;
    for (int a = 0; a < 3; ++a) {
      const float v = cam_obj[a], lo = sm.bmin[a], hi3 = sm.bmax[a];
      const float e = v < lo ? lo - v : (v > hi3 ? v - hi3 : 0.f);
      dd += e * e;
    }
    const float dist = std::max(std::sqrt(dd) * sc, 0.05f);
    const float texels_per_metre = float(std::max(t.width, t.height)) * uvpm / std::max(sc, 1e-6f);
    const float pixels_per_metre = proj_scale / dist;
    const float mip = std::log2(std::max(texels_per_metre / std::max(pixels_per_metre, 1e-6f), 1.f)) + (hi != hints_.end() ? hi->second.bias : 0.f);
    auto& n = need[uint32_t(tex)];
    if (n.second == 0.f) n = {mip, 1.f / dist};
    else { n.first = std::min(n.first, mip); n.second = std::max(n.second, 1.f / dist); }
  };
  for (const auto* items : {&list.opaque, &list.blend})
    for (const DrawItem& it : *items) {
      if (it.mesh >= assets.meshes.size() || it.submesh >= assets.meshes[it.mesh].submeshes.size() || it.material >= assets.materials.size()) continue;
      const SubMesh& sm = assets.meshes[it.mesh].submeshes[it.submesh];
      const MaterialData& m = assets.materials[it.material];
      const float uvd = mesh_uv_density(assets, it.mesh, it.submesh);
      for (int tex : {m.texture, m.mr_texture, m.normal_texture, m.occlusion_texture, m.emissive_texture, m.splat_texture}) note(tex, it, uvd, sm);
      if (m.detail_texture >= 0) note(m.detail_texture, it, m.detail_scale, sm);  // sampled by world position: detail_scale repeats per metre
      note(m.splat_texture2, it, uvd, sm);
      for (uint32_t l = 0; l < std::min(m.layer_count, MaterialData::kMaxLayers); ++l)  // texture layers: 1 / tile repeats per metre
        for (int lt : {m.layers[l].albedo, m.layers[l].normal}) if (lt >= 0) note(lt, it, 1.f / std::max(m.layers[l].tile, 0.01f), sm);
    }
  for (auto& kv : tex_) {
    Tex& t = kv.second;
    auto hi = hints_.find(kv.first);
    auto it = need.find(kv.first);
    uint32_t wanted = t.levels - 1;  // not used by anything visible: the baseline
    float prio = 0.f;
    if (it != need.end()) { wanted = uint32_t(std::clamp(std::floor(it->second.first), 0.f, float(t.levels - 1))); prio = it->second.second; }
    if (hi != hints_.end() && hi->second.pinned) { wanted = 0; prio = 1e9f; }
    t.wanted = wanted;
    mgr_->demand(t.id, wanted, prio);
  }
  mgr_->update(frame);
  // apply what arrived
  bool changed = false;
  StreamEvent ev;
  while (mgr_->poll(&ev)) {
    uint32_t index = ~0u;
    for (const auto& kv : tex_) if (kv.second.id == ev.id) { index = kv.first; break; }
    if (index == ~0u || index >= assets.textures.size()) continue;
    const Tex& info = tex_[index];
    TextureData& t = assets.textures[index];
    if (ev.kind == StreamEvent::Loaded) {
      TextureData shape;
      shape.width = info.width; shape.height = info.height; shape.half_float = info.half_float; shape.format = info.format;
      if (ev.data.size() != uint64_t(shape.level_bytes(ev.level))) continue;  // wrong size: ignore
      t.mips.insert(t.mips.begin(), std::move(ev.data));
    } else {
      const uint32_t drop = ev.level - (info.levels - uint32_t(t.mips.size()));
      if (drop > 0 && drop <= t.mips.size() - 1) t.mips.erase(t.mips.begin(), t.mips.begin() + drop);
    }
    const uint32_t finest = info.levels - uint32_t(t.mips.size());
    t.width = std::max(info.width >> finest, 1u);
    t.height = std::max(info.height >> finest, 1u);
    ++t.revision;
    tex_[index].rev = t.revision;
    changed = true;
  }
  return changed;
}

uint32_t TextureStreamer::wanted_level(uint32_t index) const { auto it = tex_.find(index); return it == tex_.end() ? 0u : it->second.wanted; }
uint32_t TextureStreamer::resident_level(uint32_t index) const { auto it = tex_.find(index); return it == tex_.end() ? 0u : mgr_->resident_level(it->second.id); }
uint32_t TextureStreamer::levels(uint32_t index) const { auto it = tex_.find(index); return it == tex_.end() ? 0u : it->second.levels; }

}  // namespace ignis::stream
