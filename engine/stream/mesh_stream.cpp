#include "stream/mesh_stream.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "cluster/cluster.h"

namespace ignis::stream {

namespace {
template <class T>
void put(std::vector<uint8_t>& b, const T* p, size_t n) {
  const size_t at = b.size();
  b.resize(at + n * sizeof(T));
  if (n) std::memcpy(b.data() + at, p, n * sizeof(T));
}
void put_u32(std::vector<uint8_t>& b, uint32_t v) { put(b, &v, 1); }

// triangles of the cut at object-space error `e` (cluster is in when its error <= e < its parent's)
uint64_t cut_triangles(const cluster::ClusterMesh& cm, float e) {
  uint64_t n = 0;
  for (const auto& c : cm.clusters) if (c.error <= e && c.parent_error > e) n += c.index_count / 3;
  return n;
}
}  // namespace

std::vector<uint8_t> MeshLod::serialize() const {
  std::vector<uint8_t> b;
  put_u32(b, uint32_t(vertices.size()));
  put_u32(b, uint32_t(indices.size()));
  put_u32(b, uint32_t(ranges.size() / 2));
  put(b, ranges.data(), ranges.size());
  put(b, vertices.data(), vertices.size());
  put(b, indices.data(), indices.size());
  return b;
}

bool MeshLod::deserialize(const std::vector<uint8_t>& b) {
  if (b.size() < 12) return false;
  uint32_t nv, ni, ns;
  std::memcpy(&nv, b.data(), 4); std::memcpy(&ni, b.data() + 4, 4); std::memcpy(&ns, b.data() + 8, 4);
  const uint64_t need = 12 + uint64_t(ns) * 8 + uint64_t(nv) * sizeof(Vertex) + uint64_t(ni) * 4;
  if (b.size() != need) return false;
  size_t at = 12;
  ranges.resize(size_t(ns) * 2); std::memcpy(ranges.data(), b.data() + at, ranges.size() * 4); at += ranges.size() * 4;
  vertices.resize(nv); std::memcpy(vertices.data(), b.data() + at, size_t(nv) * sizeof(Vertex)); at += size_t(nv) * sizeof(Vertex);
  indices.resize(ni); std::memcpy(indices.data(), b.data() + at, size_t(ni) * 4);
  // the renderers trust these: every index names a vertex, every submesh range lies inside the index list and covers whole triangles
  if (ni % 3 != 0) return false;
  for (uint32_t i : indices) if (i >= nv) return false;
  for (size_t r = 0; r + 1 < ranges.size(); r += 2)
    if (ranges[r] > ni || ranges[r + 1] > ni - ranges[r] || ranges[r + 1] % 3 != 0) return false;
  return true;
}

bool build_mesh_lods(const MeshData& mesh, uint32_t levels, std::vector<MeshLod>* out) {
  out->clear();
  if (mesh.submeshes.empty() || mesh.vertices.empty() || !mesh.skin.empty() || !mesh.morphs.empty() || !mesh.clusters.empty() || levels == 0) return false;
  // per submesh: its triangles (absolute vertex ids) and the cluster hierarchy of them
  struct Sub { std::vector<uint32_t> tris; cluster::ClusterMesh cm; std::vector<float> errors; };
  std::vector<Sub> subs(mesh.submeshes.size());
  for (size_t s = 0; s < subs.size(); ++s) {
    const SubMesh& sm = mesh.submeshes[s];
    if (sm.skinned) return false;
    Sub& su = subs[s];
    for (uint32_t i = 0; i < sm.index_count; ++i) su.tris.push_back(uint32_t(int64_t(mesh.indices[sm.first_index + i]) + sm.base_vertex));
    for (uint32_t v : su.tris) if (v >= mesh.vertices.size()) return false;
  }
  auto emit = [&](const std::vector<const std::vector<uint32_t>*>& per_sub, MeshLod* lod) {
    std::unordered_map<uint32_t, uint32_t> remap;
    for (const auto* idx : per_sub) {
      lod->ranges.push_back(uint32_t(lod->indices.size()));
      lod->ranges.push_back(uint32_t(idx->size()));
      for (uint32_t v : *idx) {
        auto it = remap.find(v);
        if (it == remap.end()) { it = remap.emplace(v, uint32_t(lod->vertices.size())).first; lod->vertices.push_back(mesh.vertices[v]); }
        lod->indices.push_back(it->second);
      }
    }
  };
  std::vector<const std::vector<uint32_t>*> full;
  for (const Sub& s : subs) full.push_back(&s.tris);
  MeshLod l0;
  emit(full, &l0);
  out->push_back(std::move(l0));
  // coarser levels: cluster cuts by object-space error
  for (Sub& su : subs) {
    MeshData tmp;
    tmp.vertices = mesh.vertices;
    tmp.indices = su.tris;
    SubMesh sm;
    sm.index_count = uint32_t(su.tris.size());
    tmp.submeshes.push_back(sm);
    su.cm = cluster::build_cluster_mesh(tmp);
    for (const auto& c : su.cm.clusters) su.errors.push_back(c.error);
    std::sort(su.errors.begin(), su.errors.end());
    su.errors.erase(std::unique(su.errors.begin(), su.errors.end()), su.errors.end());
  }
  for (uint32_t l = 1; l < levels; ++l) {
    std::vector<std::vector<uint32_t>> picked(subs.size());
    bool smaller = false;
    for (size_t s = 0; s < subs.size(); ++s) {
      const Sub& su = subs[s];
      const uint64_t full_tris = su.tris.size() / 3;
      const uint64_t target = std::max<uint64_t>(full_tris >> (2 * l), 16);
      float e = su.errors.empty() ? 0.f : su.errors.back();
      if (!su.errors.empty()) {   // smallest candidate error whose cut fits the target (the count only shrinks as the error grows)
        size_t lo = 0, hi = su.errors.size() - 1;
        while (lo < hi) { const size_t mid = (lo + hi) / 2; if (cut_triangles(su.cm, su.errors[mid]) <= target) hi = mid; else lo = mid + 1; }
        e = su.errors[lo];
      }
      for (const auto& c : su.cm.clusters)
        if (c.error <= e && c.parent_error > e) picked[s].insert(picked[s].end(), su.cm.indices.begin() + c.first_index, su.cm.indices.begin() + c.first_index + c.index_count);
      if (picked[s].size() < su.tris.size()) smaller = true;
    }
    if (!smaller) break;   // nothing left to simplify
    std::vector<const std::vector<uint32_t>*> ptrs;
    for (const auto& p : picked) ptrs.push_back(&p);
    MeshLod lod;
    emit(ptrs, &lod);
    if (lod.indices.size() >= out->back().indices.size()) break;
    out->push_back(std::move(lod));
  }
  return true;
}

// ---- clustered meshes ----------------------------------------------------------------------------------------------------------

std::vector<uint8_t> ClusterLevel::serialize() const {
  std::vector<uint8_t> b;
  put_u32(b, 0x564c4349u);   // "ICLV"
  put_u32(b, vertex_base);
  put_u32(b, uint32_t(vertices.size()));
  put_u32(b, uint32_t(indices.size()));
  put_u32(b, uint32_t(clusters.size()));
  put(b, vertices.data(), vertices.size());
  put(b, indices.data(), indices.size());
  for (const Rec& r : clusters) { put(b, &r.info, 1); put_u32(b, r.submesh); put_u32(b, r.level); }
  return b;
}

bool ClusterLevel::deserialize(const std::vector<uint8_t>& b) {
  if (b.size() < 20) return false;
  uint32_t head[5];
  std::memcpy(head, b.data(), 20);
  if (head[0] != 0x564c4349u) return false;
  const uint32_t base = head[1], nv = head[2], ni = head[3], nc = head[4];
  const uint64_t rec_bytes = sizeof(ClusterInfo) + 8;
  if (b.size() != 20 + uint64_t(nv) * sizeof(Vertex) + uint64_t(ni) * 4 + uint64_t(nc) * rec_bytes) return false;
  if (ni % 3 != 0 || uint64_t(base) + nv > 0x7fffffffull) return false;
  size_t at = 20;
  vertex_base = base;
  vertices.resize(nv); std::memcpy(vertices.data(), b.data() + at, size_t(nv) * sizeof(Vertex)); at += size_t(nv) * sizeof(Vertex);
  indices.resize(ni); std::memcpy(indices.data(), b.data() + at, size_t(ni) * 4); at += size_t(ni) * 4;
  clusters.resize(nc);
  for (Rec& r : clusters) {
    std::memcpy(&r.info, b.data() + at, sizeof(ClusterInfo)); at += sizeof(ClusterInfo);
    std::memcpy(&r.submesh, b.data() + at, 4); std::memcpy(&r.level, b.data() + at + 4, 4); at += 8;
  }
  // the renderers trust these: indices name vertices (this level's or a coarser one's), every cluster lies inside the index list and covers whole triangles
  for (uint32_t i : indices) if (i >= base + nv) return false;
  uint32_t prev_sub = 0;
  for (const Rec& r : clusters) {
    if (r.info.first_index > ni || r.info.index_count > ni - r.info.first_index || r.info.index_count % 3 != 0) return false;
    if (r.submesh < prev_sub) return false;   // sorted by submesh (the rebuild looks the ranges up)
    prev_sub = r.submesh;
  }
  return true;
}

bool build_cluster_levels(const MeshData& mesh, uint32_t levels, std::vector<ClusterLevel>* out, std::vector<float>* need) {
  out->clear();
  if (need) need->clear();
  const size_t nc = mesh.clusters.size();
  if (nc == 0 || mesh.cluster_level.size() != nc || !mesh.skin.empty() || !mesh.morphs.empty() || levels < 2 || mesh.vertices.empty()) return false;
  uint32_t H = 0;
  for (uint8_t l : mesh.cluster_level) H = std::max<uint32_t>(H, l + 1u);
  const uint32_t S = std::min(levels, H);
  if (S < 2) return false;
  auto group_of = [&](uint32_t lvl) { for (uint32_t g = 0; g < S; ++g) if (lvl < (g + 1) * H / S) return g; return S - 1; };
  std::vector<uint32_t> sub_of(nc, ~0u);
  for (size_t s = 0; s < mesh.submeshes.size(); ++s) {
    const SubMesh& sm = mesh.submeshes[s];
    if (sm.skinned) return false;
    for (uint64_t c = sm.cluster_first; c < uint64_t(sm.cluster_first) + sm.cluster_count && c < nc; ++c) sub_of[c] = uint32_t(s);
  }
  std::vector<std::vector<uint32_t>> members(S);
  for (size_t i = 0; i < nc; ++i) {
    const ClusterInfo& c = mesh.clusters[i];
    if (sub_of[i] == ~0u || uint64_t(c.first_index) + c.index_count > mesh.indices.size() || c.index_count % 3) return false;
    members[group_of(mesh.cluster_level[i])].push_back(uint32_t(i));
  }
  for (auto& m : members) {
    if (m.empty()) return false;
    std::sort(m.begin(), m.end(), [&](uint32_t a, uint32_t b) {
      if (sub_of[a] != sub_of[b]) return sub_of[a] < sub_of[b];
      if (mesh.cluster_level[a] != mesh.cluster_level[b]) return mesh.cluster_level[a] < mesh.cluster_level[b];
      return a < b;
    });
  }
  out->resize(S);
  if (need) need->assign(S, 0.f);
  std::vector<uint32_t> remap(mesh.vertices.size(), ~0u);
  uint32_t total = 0;
  for (uint32_t g = S; g-- > 0;) {   // coarse to fine: a vertex belongs to the coarsest level that uses it
    ClusterLevel& L = (*out)[g];
    L.vertex_base = total;
    for (uint32_t i : members[g]) {
      const ClusterInfo& c = mesh.clusters[i];
      ClusterLevel::Rec r;
      r.info = c;
      r.info.first_index = uint32_t(L.indices.size());
      r.submesh = sub_of[i];
      r.level = mesh.cluster_level[i];
      for (uint32_t k = 0; k < c.index_count; ++k) {
        const uint32_t v = uint32_t(int64_t(mesh.indices[c.first_index + k]) + 0);
        if (v >= mesh.vertices.size()) { out->clear(); return false; }
        if (remap[v] == ~0u) { remap[v] = total++; L.vertices.push_back(mesh.vertices[v]); }
        L.indices.push_back(remap[v]);
      }
      L.clusters.push_back(r);
      if (need && c.parent_error < 3.0e38f) (*need)[g] = std::max((*need)[g], c.parent_error);
    }
  }
  return true;
}

void MeshStreamer::rebuild_clusters(MeshData& m, Mesh& info) {
  const uint32_t S = info.levels;
  std::vector<uint32_t> idx_off(S, 0);
  uint32_t off = 0;
  for (uint32_t g = S; g-- > info.finest;) { idx_off[g] = off; off += info.idx_count[g]; }
  uint32_t lo = ~0u;
  for (const auto& r : info.recs[info.finest]) lo = std::min(lo, r.level);
  if (lo == ~0u) lo = 0;
  m.clusters.clear();
  m.cluster_level.clear();
  for (size_t s = 0; s < m.submeshes.size(); ++s) {
    SubMesh& sm = m.submeshes[s];
    sm.cluster_first = uint32_t(m.clusters.size());
    uint32_t ffirst = ~0u, fcount = 0;
    for (uint32_t g = S; g-- > info.finest;) {
      const auto& R = info.recs[g];
      auto lo_it = std::partition_point(R.begin(), R.end(), [&](const ClusterLevel::Rec& r) { return r.submesh < s; });
      for (auto it = lo_it; it != R.end() && it->submesh == s; ++it) {
        ClusterInfo ci = it->info;
        ci.first_index += idx_off[g];
        if (g == info.finest && it->level == lo) {   // the finest resident level is all there is: its lowest clusters are exact as far as the cull is concerned
          ci.error = 0.f;
          if (ffirst == ~0u) ffirst = ci.first_index;
          fcount += ci.index_count;
        }
        m.clusters.push_back(ci);
        m.cluster_level.push_back(uint8_t(std::min<uint32_t>(it->level, 255)));
      }
    }
    sm.cluster_count = uint32_t(m.clusters.size()) - sm.cluster_first;
    sm.first_index = ffirst == ~0u ? 0u : ffirst;   // what a renderer without the GPU cull draws: one complete level
    sm.index_count = fcount;
    sm.base_vertex = 0;
  }
  ++m.revision;
  ++m.layout_revision;
  info.rev = m.revision;
}

bool write_mesh_pack(const std::string& path, const SceneAssets& assets, const std::vector<uint32_t>& meshes, uint32_t levels, ResourceId id_base) {
  std::vector<PackEntry> entries;
  for (uint32_t m : meshes) {
    if (m >= assets.meshes.size()) return false;
    PackEntry e;
    e.id = id_base + m;
    if (!assets.meshes[m].clusters.empty()) {
      std::vector<ClusterLevel> cls;
      if (!build_cluster_levels(assets.meshes[m], levels, &cls)) return false;
      for (const ClusterLevel& c : cls) e.levels.push_back(c.serialize());
      entries.push_back(std::move(e));
      continue;
    }
    std::vector<MeshLod> lods;
    if (!build_mesh_lods(assets.meshes[m], levels, &lods)) return false;
    for (const MeshLod& l : lods) e.levels.push_back(l.serialize());
    entries.push_back(std::move(e));
  }
  return write_pack(path, entries);
}

namespace {
void apply(MeshData& m, const MeshLod& l) {
  clear_lods(m);   // imported LODs index the old triangles; the streamer's own levels replace them
  m.uv1.clear();   // lightmap UVs belong to the full vertex list
  m.vertices = l.vertices;
  m.indices = l.indices;
  for (size_t s = 0; s < m.submeshes.size() && s * 2 + 1 < l.ranges.size(); ++s) {
    m.submeshes[s].first_index = l.ranges[s * 2];
    m.submeshes[s].index_count = l.ranges[s * 2 + 1];
    m.submeshes[s].base_vertex = 0;
  }
  ++m.revision;
  ++m.layout_revision;
}
void capture(const MeshData& m, MeshLod* l) {
  l->vertices = m.vertices;
  l->indices = m.indices;
  l->ranges.clear();
  for (const SubMesh& s : m.submeshes) { l->ranges.push_back(s.first_index); l->ranges.push_back(s.index_count); }
}
}  // namespace

bool MeshStreamer::add(SceneAssets& assets, uint32_t index, ResourceId id, uint32_t levels, MemorySource* memory) {
  if (index >= assets.meshes.size() || mesh_.count(index)) return false;
  MeshData& m = assets.meshes[index];
  if (!m.clusters.empty()) {   // a clustered mesh: stream the hierarchy
    std::vector<ClusterLevel> cls;
    std::vector<float> need;
    if (!build_cluster_levels(m, levels, &cls, &need)) return false;
    ResourceDesc d;
    d.id = id;
    d.baseline = uint32_t(cls.size() - 1);
    Mesh info;
    info.id = id; info.clustered = true; info.levels = uint32_t(cls.size()); info.need = std::move(need); info.wanted = d.baseline; info.finest = d.baseline;
    info.recs.resize(cls.size());
    for (uint32_t g = 0; g < cls.size(); ++g) {
      std::vector<uint8_t> bytes = cls[g].serialize();
      d.level_bytes.push_back(bytes.size());
      if (memory) memory->set(id, g, std::move(bytes));
      info.idx_count.push_back(uint32_t(cls[g].indices.size()));
      info.vtx_count.push_back(uint32_t(cls[g].vertices.size()));
      info.full_tris += cls[g].indices.size() / 3;
    }
    info.recs[d.baseline] = cls.back().clusters;
    clear_lods(m);
    m.uv1.clear();
    m.vertices = cls.back().vertices;      // everything finer is gone from memory until it is wanted
    m.indices = cls.back().indices;
    rebuild_clusters(m, info);
    mgr_->add(d);
    mesh_[index] = std::move(info);
    return true;
  }
  std::vector<MeshLod> lods;
  if (!build_mesh_lods(m, levels, &lods) || lods.size() < 2) return false;
  ResourceDesc d;
  d.id = id;
  d.baseline = uint32_t(lods.size() - 1);
  std::vector<std::vector<uint8_t>> bytes;
  for (const MeshLod& l : lods) { bytes.push_back(l.serialize()); d.level_bytes.push_back(bytes.back().size()); }
  if (memory) for (uint32_t l = 0; l < bytes.size(); ++l) memory->set(id, l, bytes[l]);
  Mesh info;
  info.id = id; info.levels = uint32_t(lods.size()); info.full_tris = lods[0].triangles(); info.wanted = d.baseline;
  apply(m, lods.back());
  info.rev = m.revision;
  mgr_->add(d);
  mesh_[index] = std::move(info);
  return true;
}

void MeshStreamer::forget_from(uint32_t first) {
  std::vector<uint32_t> gone;
  for (const auto& kv : mesh_) if (kv.first >= first) gone.push_back(kv.first);
  for (uint32_t i : gone) forget(i);
}

void MeshStreamer::forget(uint32_t index) {
  auto it = mesh_.find(index);
  if (it == mesh_.end()) return;
  mgr_->remove(it->second.id);
  mesh_.erase(it);
}

bool MeshStreamer::update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame) {
  {  // meshes rewritten by someone else (terrain chunks, morphing) are no longer ours
    std::vector<uint32_t> gone;
    for (const auto& kv : mesh_) if (kv.first >= assets.meshes.size() || assets.meshes[kv.first].revision != kv.second.rev) gone.push_back(kv.first);
    for (uint32_t i : gone) forget(i);
  }
  std::unordered_map<uint32_t, std::pair<float, float>> need;  // mesh -> (finest level wanted as float, priority)
  for (const auto* items : {&list.opaque, &list.blend})
    for (const DrawItem& it : *items) {
      auto mi = mesh_.find(it.mesh);
      if (mi == mesh_.end() || it.mesh >= assets.meshes.size()) continue;
      const MeshData& m = assets.meshes[it.mesh];
      if (it.submesh >= m.submeshes.size()) continue;
      const SubMesh& sm = m.submeshes[it.submesh];
      float sc = 0.f;
      for (int c = 0; c < 3; ++c) sc = std::max(sc, std::sqrt(it.model.m[c * 4] * it.model.m[c * 4] + it.model.m[c * 4 + 1] * it.model.m[c * 4 + 1] + it.model.m[c * 4 + 2] * it.model.m[c * 4 + 2]));
      float o[3], cam[3];
      for (int a = 0; a < 3; ++a) o[a] = list.camera_position[a] - it.model.m[12 + a];
      for (int a = 0; a < 3; ++a) cam[a] = (it.model.m[a * 4] * o[0] + it.model.m[a * 4 + 1] * o[1] + it.model.m[a * 4 + 2] * o[2]) / std::max(sc * sc, 1e-12f);
      float dd = 0.f, diag = 0.f;
      for (int a = 0; a < 3; ++a) {
        const float lo = sm.bmin[a], hi = sm.bmax[a], v = cam[a];
        const float e = v < lo ? lo - v : (v > hi ? v - hi : 0.f);
        dd += e * e;
        diag += (hi - lo) * (hi - lo);
      }
      const float dist = std::max(std::sqrt(dd) * sc, 0.05f);
      const float size_px = proj_scale * std::sqrt(diag) * sc / dist;
      const float area = std::min(0.6f * size_px * size_px, 4.f * proj_scale * proj_scale);
      // triangles of this mesh the item needs vs the mesh's full count (the submesh's share is the same at every level, so the mesh's total is compared)
      float lvl;
      if (mi->second.clustered) {   // the finest level whose clusters the cull could still pick at this distance
        const Mesh& cmesh = mi->second;
        const float err_obj = cluster_px_ * dist / std::max(proj_scale, 1e-6f) / std::max(sc, 1e-12f);
        lvl = float(cmesh.levels - 1);
        for (uint32_t g = 0; g + 1 < cmesh.levels; ++g)
          if (err_obj < cmesh.need[g] * cluster_margin_) { lvl = float(g); break; }
      } else {
        const float tris_needed = std::max(area / px_per_tri_, 1.f);
        const float tris_full = float(mi->second.full_tris) * float(sm.index_count) / float(std::max<size_t>(m.indices.size(), 1));
        lvl = 0.5f * std::log2(std::max(tris_full / tris_needed, 1.f));
      }
      auto& n = need[it.mesh];
      if (n.second == 0.f) n = {lvl, 1.f / dist};
      else { n.first = std::min(n.first, lvl); n.second = std::max(n.second, 1.f / dist); }
    }
  for (auto& kv : mesh_) {
    Mesh& m = kv.second;
    auto it = need.find(kv.first);
    uint32_t wanted = m.levels - 1;
    float prio = 0.f;
    if (it != need.end()) { wanted = uint32_t(std::clamp(std::floor(it->second.first), 0.f, float(m.levels - 1))); prio = it->second.second; }
    m.wanted = wanted;
    mgr_->demand(m.id, wanted, prio);
  }
  mgr_->update(frame);
  bool changed = false;
  StreamEvent ev;
  while (mgr_->poll(&ev)) {
    uint32_t index = ~0u;
    for (const auto& kv : mesh_) if (kv.second.id == ev.id) { index = kv.first; break; }
    if (index == ~0u) continue;
    Mesh& info = mesh_[index];
    MeshData& m = assets.meshes[index];
    if (info.clustered) {
      if (ev.kind == StreamEvent::Loaded) {
        ClusterLevel L;
        if (ev.level >= info.levels || ev.level + 1 != info.finest || !L.deserialize(ev.data) || L.vertex_base != m.vertices.size()) continue;
        m.vertices.insert(m.vertices.end(), L.vertices.begin(), L.vertices.end());
        m.indices.insert(m.indices.end(), L.indices.begin(), L.indices.end());
        info.idx_count[ev.level] = uint32_t(L.indices.size());
        info.vtx_count[ev.level] = uint32_t(L.vertices.size());
        info.recs[ev.level] = std::move(L.clusters);
        info.finest = ev.level;
      } else {
        while (info.finest < ev.level && info.finest + 1 < info.levels) {   // the finest levels go: their blocks are the tails of the arrays
          const uint32_t g = info.finest;
          m.vertices.resize(m.vertices.size() - info.vtx_count[g]);
          m.indices.resize(m.indices.size() - info.idx_count[g]);
          info.recs[g].clear();
          info.recs[g].shrink_to_fit();
          info.finest = g + 1;
        }
      }
      rebuild_clusters(m, info);
      changed = true;
      continue;
    }
    if (ev.kind == StreamEvent::Loaded) {
      MeshLod lod;
      if (!lod.deserialize(ev.data)) continue;
      MeshLod cur;
      capture(m, &cur);
      info.coarser[ev.level + 1] = std::move(cur);   // the LOD that was in the assets is the next coarser one
      apply(m, lod);
      info.rev = m.revision;
    } else {
      auto c = info.coarser.find(ev.level);
      if (c == info.coarser.end()) continue;
      apply(m, c->second);
      info.coarser.erase(c);
      info.rev = m.revision;
      // anything finer than the new finest level cannot be resident any more
      for (auto it = info.coarser.begin(); it != info.coarser.end();) it = it->first < ev.level ? info.coarser.erase(it) : std::next(it);
    }
    changed = true;
  }
  return changed;
}

uint32_t MeshStreamer::wanted_level(uint32_t index) const { auto it = mesh_.find(index); return it == mesh_.end() ? 0u : it->second.wanted; }
uint32_t MeshStreamer::resident_level(uint32_t index) const { auto it = mesh_.find(index); return it == mesh_.end() ? 0u : mgr_->resident_level(it->second.id); }
uint32_t MeshStreamer::levels(uint32_t index) const { auto it = mesh_.find(index); return it == mesh_.end() ? 0u : it->second.levels; }

}  // namespace ignis::stream
