#include "terrain/voxel.h"

#include "terrain/residency.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <type_traits>

#include "scene/transform.h"

namespace ignis::terrain {

// ---- volume ---------------------------------------------------------------------------------------------------------------------------
bool VoxelVolume::set(int x, int y, int z, uint8_t m) {
  if (!inside(x, y, z)) return false;
  uint8_t& c = cells[(size_t(y) * nz + uint32_t(z)) * nx + uint32_t(x)];
  if (c != m) { c = m; ++revision; }
  return true;
}

size_t VoxelVolume::solid_count() const {
  size_t n = 0;
  for (uint8_t c : cells) n += c != 0;
  return n;
}

bool VoxelVolume::height_at(float x, float z, float* y) const {
  const int ix = int(std::floor(x / voxel)), iz = int(std::floor(z / voxel));
  if (!valid() || ix < 0 || iz < 0 || uint32_t(ix) >= nx || uint32_t(iz) >= nz) return false;
  for (int iy = int(ny) - 1; iy >= 0; --iy)
    if (at(ix, iy, iz)) { *y = float(iy + 1) * voxel; return true; }
  return false;
}

size_t VoxelVolume::fill_sphere(const float c[3], float radius, uint8_t m, int32_t lo[3], int32_t hi[3]) {
  if (!valid() || radius <= 0.f) return 0;
  int32_t a[3], b[3];
  const uint32_t n[3] = {nx, ny, nz};
  for (int i = 0; i < 3; ++i) {
    a[i] = std::max(0, int32_t(std::floor((c[i] - radius) / voxel)));
    b[i] = std::min(int32_t(n[i]) - 1, int32_t(std::floor((c[i] + radius) / voxel)));
  }
  size_t changed = 0;
  const float r2 = radius * radius;
  for (int32_t y = a[1]; y <= b[1]; ++y)
    for (int32_t z = a[2]; z <= b[2]; ++z)
      for (int32_t x = a[0]; x <= b[0]; ++x) {
        const float dx = (float(x) + 0.5f) * voxel - c[0], dy = (float(y) + 0.5f) * voxel - c[1], dz = (float(z) + 0.5f) * voxel - c[2];
        if (dx * dx + dy * dy + dz * dz > r2 || at(x, y, z) == m) continue;
        cells[(size_t(y) * nz + uint32_t(z)) * nx + uint32_t(x)] = m;
        if (!changed) { for (int i = 0; i < 3; ++i) { lo[i] = hi[i] = i == 0 ? x : i == 1 ? y : z; } }
        lo[0] = std::min(lo[0], x); lo[1] = std::min(lo[1], y); lo[2] = std::min(lo[2], z);
        hi[0] = std::max(hi[0], x); hi[1] = std::max(hi[1], y); hi[2] = std::max(hi[2], z);
        ++changed;
      }
  if (changed) ++revision;
  return changed;
}

bool VoxelVolume::raycast(const float o[3], const float dir[3], float max_distance, VoxelHit* hit) const {
  if (!valid()) return false;
  const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
  if (dl < 1e-12f) return false;
  const float d[3] = {dir[0] / dl, dir[1] / dl, dir[2] / dl};
  const float ext[3] = {float(nx) * voxel, float(ny) * voxel, float(nz) * voxel};
  const int32_t n[3] = {int32_t(nx), int32_t(ny), int32_t(nz)};
  float t0 = 0.f, t1 = max_distance;
  int entry = -1;
  for (int a = 0; a < 3; ++a) {
    if (std::fabs(d[a]) < 1e-9f) {
      if (o[a] < 0.f || o[a] > ext[a]) return false;
      continue;
    }
    float ta = (0.f - o[a]) / d[a], tb = (ext[a] - o[a]) / d[a];
    if (ta > tb) std::swap(ta, tb);
    if (ta > t0) { t0 = ta; entry = a; }
    t1 = std::min(t1, tb);
    if (t0 > t1) return false;
  }
  const float ts = t0 + 1e-5f * voxel;
  int32_t cell[3], step[3];
  float tmax[3], tdelta[3];
  for (int a = 0; a < 3; ++a) {
    cell[a] = std::clamp(int32_t(std::floor((o[a] + d[a] * ts) / voxel)), 0, n[a] - 1);
    step[a] = d[a] > 0.f ? 1 : -1;
    if (std::fabs(d[a]) < 1e-9f) { tmax[a] = tdelta[a] = std::numeric_limits<float>::infinity(); }
    else {
      tmax[a] = (float(cell[a] + (step[a] > 0 ? 1 : 0)) * voxel - o[a]) / d[a];
      tdelta[a] = voxel / std::fabs(d[a]);
    }
  }
  int last = -1;
  float t = t0;
  for (;;) {
    const uint8_t m = at(cell[0], cell[1], cell[2]);
    if (m) {
      if (hit) {
        hit->material = m;
        hit->t = t;
        const int ax = last >= 0 ? last : entry;
        for (int a = 0; a < 3; ++a) { hit->cell[a] = cell[a]; hit->before[a] = cell[a]; hit->normal[a] = 0.f; }
        if (ax >= 0) { hit->before[ax] = cell[ax] - step[ax]; hit->normal[ax] = -float(step[ax]); }
        else hit->normal[1] = 1.f;  // the ray starts inside a solid cell
        for (int a = 0; a < 3; ++a) hit->point[a] = o[a] + d[a] * t;
      }
      return true;
    }
    int axis = 0;
    if (tmax[1] < tmax[axis]) axis = 1;
    if (tmax[2] < tmax[axis]) axis = 2;
    t = tmax[axis];
    if (t > t1) return false;
    cell[axis] += step[axis];
    if (cell[axis] < 0 || cell[axis] >= n[axis]) return false;
    tmax[axis] += tdelta[axis];
    last = axis;
  }
}

void fill_volume_from_noise(VoxelVolume* v, const NoiseParams& noise, float sand_height, float snow_height) {
  const Heightfield hf = make_noise_heightfield(std::max(v->nx, 2u), std::max(v->nz, 2u), v->voxel, noise);
  std::fill(v->cells.begin(), v->cells.end(), uint8_t(0));
  for (uint32_t z = 0; z < v->nz; ++z)
    for (uint32_t x = 0; x < v->nx; ++x) {
      const float h = hf.at(x, z);
      const int top = std::clamp(int(std::floor(h / v->voxel)), 0, int(v->ny));
      for (int y = 0; y < top; ++y) {
        const int depth = top - 1 - y;
        const float wy = float(y) * v->voxel;
        uint8_t m = kVoxelStone;
        if (depth == 0) m = wy < sand_height ? kVoxelSand : (wy > snow_height ? kVoxelSnow : kVoxelGrass);
        else if (depth < 4) m = wy < sand_height ? kVoxelSand : kVoxelDirt;
        v->cells[(size_t(y) * v->nz + z) * v->nx + x] = m;
      }
    }
  ++v->revision;
}

// ---- meshing --------------------------------------------------------------------------------------------------------------------------
MeshData make_voxel_mesh(const VoxelVolume& v, const int32_t c0_in[3], const int32_t c1_in[3], uint32_t material) {
  MeshData m;
  if (!v.valid()) return m;
  const int32_t n[3] = {int32_t(v.nx), int32_t(v.ny), int32_t(v.nz)};
  int32_t c0[3], c1[3];
  for (int a = 0; a < 3; ++a) { c0[a] = std::clamp(c0_in[a], 0, n[a]); c1[a] = std::clamp(c1_in[a], 0, n[a]); }
  float bmin[3] = {1e30f, 1e30f, 1e30f}, bmax[3] = {-1e30f, -1e30f, -1e30f};
  for (int32_t y = c0[1]; y < c1[1]; ++y)
    for (int32_t z = c0[2]; z < c1[2]; ++z)
      for (int32_t x = c0[0]; x < c1[0]; ++x) {
        const uint8_t mat = v.at(x, y, z);
        if (!mat) continue;
        const int32_t p[3] = {x, y, z};
        for (int a = 0; a < 3; ++a)
          for (int s = -1; s <= 1; s += 2) {
            int32_t q[3] = {x, y, z};
            q[a] += s;
            if (v.at(q[0], q[1], q[2])) continue;  // hidden face
            const int ua = (a + 1) % 3, va = (a + 2) % 3;
            const float base = float(p[a] + (s > 0 ? 1 : 0)) * v.voxel;
            const uint32_t first = uint32_t(m.vertices.size());
            const float uu = (float(mat) * 8.f + 4.f) / 64.f;
            for (int k = 0; k < 4; ++k) {
              const int i = (k == 1 || k == 2) ? 1 : 0, j = k >= 2 ? 1 : 0;  // p00, p10, p11, p01
              Vertex vert{};
              vert.pos[a] = base;
              vert.pos[ua] = float(p[ua] + i) * v.voxel;
              vert.pos[va] = float(p[va] + j) * v.voxel;
              vert.normal[a] = float(s);
              vert.uv[0] = uu; vert.uv[1] = 0.5f;
              for (int b = 0; b < 3; ++b) { bmin[b] = std::min(bmin[b], vert.pos[b]); bmax[b] = std::max(bmax[b], vert.pos[b]); }
              m.vertices.push_back(vert);
            }
            if (s > 0) { const uint32_t idx[6] = {0, 1, 2, 0, 2, 3}; for (uint32_t i : idx) m.indices.push_back(first + i); }
            else { const uint32_t idx[6] = {0, 2, 1, 0, 3, 2}; for (uint32_t i : idx) m.indices.push_back(first + i); }
          }
      }
  if (m.indices.empty()) return m;
  SubMesh sm;
  sm.first_index = 0;
  sm.index_count = uint32_t(m.indices.size());
  sm.base_vertex = 0;
  sm.material = material;
  for (int a = 0; a < 3; ++a) { sm.bmin[a] = bmin[a]; sm.bmax[a] = bmax[a]; }
  m.submeshes.push_back(sm);
  return m;
}

TextureData make_voxel_palette() {
  static const float kColors[kVoxelMaterials][3] = {{0.f, 0.f, 0.f},       {0.28f, 0.48f, 0.18f}, {0.42f, 0.29f, 0.19f}, {0.46f, 0.46f, 0.48f},
                                                    {0.78f, 0.72f, 0.50f}, {0.93f, 0.95f, 0.98f}, {0.45f, 0.30f, 0.14f}, {0.17f, 0.38f, 0.14f}};
  std::vector<uint8_t> px(64 * 8 * 4);
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 64; ++x) {
      const uint32_t mat = x / 8;
      for (int c = 0; c < 3; ++c) px[(size_t(y) * 64 + x) * 4 + size_t(c)] = uint8_t(std::lround(std::clamp(kColors[mat][c], 0.f, 1.f) * 255.f));
      px[(size_t(y) * 64 + x) * 4 + 3] = 255;
    }
  return make_texture(px.data(), 64, 8, true);
}

// ---- ECS ------------------------------------------------------------------------------------------------------------------------------
VoxelComponents register_voxel_components(World& world, SceneSchema& schema) {
  VoxelComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(VoxelTerrain, name)), 1}
  c.volume = schema.add<VoxelTerrain>(world, "VoxelTerrain",
                                      {F(size_x, U32), F(size_y, U32), F(size_z, U32), F(voxel, F32), F(chunk, U32), F(seed, U32), F(frequency, F32), F(octaves, U32),
                                       F(amplitude, F32), F(offset, F32), F(sand_height, F32), F(snow_height, F32), {"file", FieldType::String, uint32_t(offsetof(VoxelTerrain, file)), uint32_t(sizeof(VoxelTerrain::file))}, F(collide, U32), F(rebuild, U32)});
#undef F
  c.chunk = world.component<VoxelChunk>();
  return c;
}

namespace {
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
VoxelTerrain comparable(const VoxelTerrain& t) { VoxelTerrain c = t; c.rebuild = 0; c.collide = 0; c.chunks = 0; c.ready = 0; return c; }
bool same(const VoxelTerrain& a, const VoxelTerrain& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
void xform_point(const Mat4& m, const float p[3], float out[3]) { for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2] + m.m[12 + r]; }
void xform_dir(const Mat4& m, const float p[3], float out[3]) { for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2]; }
Mat4 world_matrix_of(World& world, Entity e) {
  if (const WorldMatrix* w = world.get<WorldMatrix>(e)) return w->m;
  if (const Transform* t = world.get<Transform>(e)) return compose(*t);
  return Mat4{};
}
float scale_of(const Mat4& m) { return std::sqrt(m.m[0] * m.m[0] + m.m[1] * m.m[1] + m.m[2] * m.m[2]); }
}  // namespace

VoxelSystem::Instance* VoxelSystem::find(Entity e) { auto it = inst_.find(key_of(e)); return it == inst_.end() ? nullptr : it->second.get(); }
const VoxelSystem::Instance* VoxelSystem::find(Entity e) const { auto it = inst_.find(key_of(e)); return it == inst_.end() ? nullptr : it->second.get(); }
const VoxelVolume* VoxelSystem::data(Entity e) const { const Instance* i = find(e); return i && i->vol.valid() ? &i->vol : nullptr; }
VoxelVolume* VoxelSystem::data(Entity e) { Instance* i = find(e); return i && i->vol.valid() ? &i->vol : nullptr; }
bool VoxelSystem::edited(Entity e) const { const Instance* i = find(e); return i && i->edited; }

void VoxelSystem::destroy_chunks(World& world, SceneAssets& assets, Instance& in) {
  for (int32_t id : in.mesh) if (id >= 0 && size_t(id) < assets.meshes.size()) assets.meshes[size_t(id)] = MeshData{};
  for (Entity c : in.chunks) if (world.alive(c)) world.destroy(c);
  for (uint32_t id : in.phys) if (id != ~0u) in.stale_phys.push_back(id);  // the colliders went with the entities; freed in sync_collision (the PhysicsWorld may be gone by now)
  std::fill(in.phys.begin(), in.phys.end(), ~0u);
  in.chunks.clear();
  in.mesh.clear();
  in.dirty.clear();
  in.stale.clear();
  in.free_ids.clear();
}

std::string VoxelSystem::resolve(const std::string& file) const {
  if (file.empty() || base_dir_.empty()) return file;
  const bool absolute = file[0] == '/' || file[0] == '\\' || (file.size() > 1 && file[1] == ':');
  return absolute ? file : base_dir_ + "/" + file;
}

void VoxelSystem::adopt_params(World& world, Entity volume) {
  Instance* in = find(volume);
  const VoxelTerrain* p = world.get<VoxelTerrain>(volume);
  if (in && p) { in->params = comparable(*p); in->edited = false; }
}

bool save_voxel_file(const VoxelVolume& v, const std::string& path, std::string* err) {
  if (!v.valid()) { if (err) *err = "empty volume"; return false; }
  std::vector<uint8_t> out = {'I', 'V', 'O', 'X'};
  auto u32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(x >> (8 * i))); };
  u32(1); u32(v.nx); u32(v.ny); u32(v.nz);
  uint32_t fb;
  std::memcpy(&fb, &v.voxel, 4);
  u32(fb);
  size_t i = 0;
  while (i < v.cells.size()) {
    size_t j = i + 1;
    while (j < v.cells.size() && v.cells[j] == v.cells[i] && j - i < 0xffffffffu) ++j;
    out.push_back(v.cells[i]);
    u32(uint32_t(j - i));
    i = j;
  }
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) { if (err) *err = "cannot write " + path; return false; }
  const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
  std::fclose(f);
  if (!ok && err) *err = "short write to " + path;
  return ok;
}

bool load_voxel_file(VoxelVolume* v, const std::string& path, std::string* err) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) { if (err) *err = "cannot open " + path; return false; }
  std::vector<uint8_t> d;
  uint8_t buf[65536];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
  std::fclose(f);
  auto bad = [&](const char* m) { if (err) *err = path + ": " + m; return false; };
  if (d.size() < 24 || std::memcmp(d.data(), "IVOX", 4) != 0) return bad("not a .vox file");
  auto rd = [&](size_t at) { return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 | uint32_t(d[at + 3]) << 24; };
  if (rd(4) != 1) return bad("unsupported version");
  const uint32_t nx = rd(8), ny = rd(12), nz = rd(16), fb = rd(20);
  float vs;
  std::memcpy(&vs, &fb, 4);
  if (!nx || !ny || !nz || nx > 1024 || ny > 512 || nz > 1024 || !(vs > 0.f)) return bad("bad dimensions");
  const size_t total = size_t(nx) * ny * nz;
  std::vector<uint8_t> cells;
  for (size_t at = 24; at + 5 <= d.size();) {
    const uint8_t m = d[at];
    const uint32_t run = rd(at + 1);
    at += 5;
    if (cells.size() + run > total) return bad("run past the volume");
    cells.insert(cells.end(), run, m);
  }
  if (cells.size() != total) return bad("truncated");
  v->resize(nx, ny, nz, vs);
  v->cells = std::move(cells);
  return true;
}

void VoxelSystem::build(World& world, SceneAssets& assets, Instance& in, const VoxelTerrain& p, bool keep_data) {
  destroy_chunks(world, assets, in);
  in.params = comparable(p);
  in.detached = false;
  if (in.base_mesh == ~size_t(0)) { in.base_mesh = assets.meshes.size(); in.base_material = assets.materials.size(); in.base_texture = assets.textures.size(); }
  if (!keep_data) {
    std::string err;
    if (p.file[0] && load_voxel_file(&in.vol, resolve(p.file), &err)) {
      in.edited = false;
    } else {
      if (p.file[0]) std::fprintf(stderr, "voxel: %s (generating from the parameters)\n", err.c_str());
      in.vol.resize(std::clamp(p.size_x, 1u, 1024u), std::clamp(p.size_y, 1u, 512u), std::clamp(p.size_z, 1u, 1024u), std::max(p.voxel, 1e-3f));
      NoiseParams np;
      np.seed = p.seed; np.frequency = p.frequency; np.octaves = std::clamp(p.octaves, 1u, 12u); np.amplitude = p.amplitude; np.offset = p.offset;
      fill_volume_from_noise(&in.vol, np, p.sand_height, p.snow_height);
      in.edited = false;
    }
  }
  assets.textures.push_back(make_voxel_palette());
  in.texture = uint32_t(assets.textures.size() - 1);
  MaterialData mat;
  mat.roughness = 0.95f;
  mat.metallic = 0.f;
  mat.wrap = WrapMode::Clamp;
  mat.texture = int(in.texture);
  assets.materials.push_back(mat);
  in.material = uint32_t(assets.materials.size() - 1);
  const uint32_t cs = std::clamp(p.chunk, 4u, 64u);
  in.chunks_x = (in.vol.nx + cs - 1) / cs; in.chunks_y = (in.vol.ny + cs - 1) / cs; in.chunks_z = (in.vol.nz + cs - 1) / cs;
  const size_t count = size_t(in.chunks_x) * in.chunks_y * in.chunks_z;
  in.mesh.assign(count, -1);
  in.dirty.assign(count, 1);
  in.cdirty.assign(count, 1);
  in.stale.assign(count, 1);
  in.free_ids.clear();
  in.phys.assign(count, ~0u);
  in.chunks.reserve(count);
  for (uint32_t cy = 0; cy < in.chunks_y; ++cy)
    for (uint32_t cz = 0; cz < in.chunks_z; ++cz)
      for (uint32_t cx = 0; cx < in.chunks_x; ++cx) {
        Name n;
        std::snprintf(n.text, sizeof n.text, "voxel chunk %u,%u,%u", cx, cy, cz);
        VoxelChunk vc;
        vc.volume = in.entity;
        vc.cx = int32_t(cx); vc.cy = int32_t(cy); vc.cz = int32_t(cz);
        MeshRenderer mr;
        mr.mesh = kNoAsset;
        mr.material = in.material;
        in.chunks.push_back(world.create(Transform{}, Parent{in.entity}, mr, n, vc));
      }
  if (VoxelTerrain* live = world.get<VoxelTerrain>(in.entity)) { live->chunks = uint32_t(count); live->ready = 1; live->rebuild = 0; }
}

// Puts `m` into asset slot `id` (rewritten in place: renderers see the revision and re-create the buffers), a free slot, or a new one.
static int32_t put_mesh(SceneAssets& assets, std::vector<uint32_t>& free_ids, int32_t id, MeshData&& m) {
  if (id < 0 || size_t(id) >= assets.meshes.size()) {
    id = -1;
    while (!free_ids.empty() && id < 0) { const uint32_t f = free_ids.back(); free_ids.pop_back(); if (f < assets.meshes.size()) id = int32_t(f); }
  }
  if (id < 0) { assets.meshes.push_back(std::move(m)); return int32_t(assets.meshes.size() - 1); }
  const uint32_t rev = assets.meshes[size_t(id)].revision + 1, lrev = assets.meshes[size_t(id)].layout_revision + 1;
  assets.meshes[size_t(id)] = std::move(m);
  assets.meshes[size_t(id)].revision = rev;
  assets.meshes[size_t(id)].layout_revision = lrev;
  return id;
}
static void empty_slot(SceneAssets& assets, std::vector<uint32_t>& free_ids, int32_t id) {
  if (id < 0 || size_t(id) >= assets.meshes.size()) return;
  const uint32_t rev = assets.meshes[size_t(id)].revision + 1, lrev = assets.meshes[size_t(id)].layout_revision + 1;
  assets.meshes[size_t(id)] = MeshData{};
  assets.meshes[size_t(id)].revision = rev;
  assets.meshes[size_t(id)].layout_revision = lrev;
  free_ids.push_back(uint32_t(id));
}

void VoxelSystem::remesh(World& world, SceneAssets& assets, Instance& in, size_t chunk) {
  const uint32_t cs = std::clamp(in.params.chunk, 4u, 64u);
  const VoxelChunk* vc = world.get<VoxelChunk>(in.chunks[chunk]);
  MeshRenderer* mr = world.get<MeshRenderer>(in.chunks[chunk]);
  if (!vc || !mr) return;
  const int32_t c0[3] = {vc->cx * int32_t(cs), vc->cy * int32_t(cs), vc->cz * int32_t(cs)};
  const int32_t c1[3] = {c0[0] + int32_t(cs), c0[1] + int32_t(cs), c0[2] + int32_t(cs)};
  MeshData m = make_voxel_mesh(in.vol, c0, c1, in.material);
  int32_t& id = in.mesh[chunk];
  if (m.submeshes.empty()) { empty_slot(assets, in.free_ids, id); id = -1; mr->mesh = kNoAsset; return; }
  id = put_mesh(assets, in.free_ids, id, std::move(m));
  mr->mesh = uint32_t(id);
}

uint32_t VoxelSystem::resident_chunks() const {
  uint32_t n = 0;
  for (const auto& kv : inst_) for (int32_t id : kv.second->mesh) if (id >= 0) ++n;
  return n;
}

void VoxelSystem::sync_collision(World& world, const SceneAssets& assets, Instance& in, PhysicsWorld* physics) {
  if (!physics) return;
  const VoxelTerrain* live = world.get<VoxelTerrain>(in.entity);
  const bool on = live && live->collide != 0;
  if (in.physics_for != physics) {   // another PhysicsWorld: the ids of the old one mean nothing here
    in.stale_phys.clear();
    std::fill(in.phys.begin(), in.phys.end(), ~0u);
  }
  for (uint32_t id : in.stale_phys) physics->remove_mesh(id);
  in.stale_phys.clear();
  if (in.physics_for != physics || on != in.collided) {
    in.physics_for = physics;
    in.collided = on;
    std::fill(in.cdirty.begin(), in.cdirty.end(), uint8_t(1));
  }
  for (size_t c = 0; c < in.chunks.size() && c < in.cdirty.size(); ++c) {
    if (!in.cdirty[c]) continue;
    in.cdirty[c] = 0;
    const Entity e = in.chunks[c];
    if (!world.alive(e)) continue;
    uint32_t id = ~0u;
    if (on) {
      const MeshData* rm = in.mesh[c] >= 0 && size_t(in.mesh[c]) < assets.meshes.size() && !in.stale[c] ? &assets.meshes[size_t(in.mesh[c])] : nullptr;
      MeshData own;
      if (!rm) {   // no current render mesh (the chunk is far away, or about to be remeshed): the collider comes straight from the volume
        const uint32_t cs = std::clamp(in.params.chunk, 4u, 64u);
        const VoxelChunk* vc = world.get<VoxelChunk>(e);
        if (vc) {
          const int32_t c0[3] = {vc->cx * int32_t(cs), vc->cy * int32_t(cs), vc->cz * int32_t(cs)};
          const int32_t c1[3] = {c0[0] + int32_t(cs), c0[1] + int32_t(cs), c0[2] + int32_t(cs)};
          own = make_voxel_mesh(in.vol, c0, c1, in.material);
        }
      }
      const MeshData& m = rm ? *rm : own;
      std::vector<float> xyz;
      xyz.reserve(m.vertices.size() * 3);
      for (const Vertex& v : m.vertices) { xyz.push_back(v.pos[0]); xyz.push_back(v.pos[1]); xyz.push_back(v.pos[2]); }
      if (!m.indices.empty()) id = physics->add_mesh(xyz.data(), m.vertices.size(), m.indices.data(), m.indices.size() / 3);
    }
    const uint32_t old = in.phys[c];
    in.phys[c] = id;
    if (old != ~0u && old != id) physics->remove_mesh(old);  // the replaced triangle mesh is no longer referenced (the collider below points at the new one)
    if (id == ~0u) { if (world.has<Collider>(e)) world.remove<Collider>(e); }
    else if (Collider* col = world.get<Collider>(e)) { col->shape = uint32_t(ColliderShape::Mesh); col->mesh = id; }
    else { Collider nc; nc.shape = uint32_t(ColliderShape::Mesh); nc.mesh = id; world.add(e, nc); }
  }
}

bool VoxelSystem::update(World& world, SceneAssets& assets, PhysicsWorld* physics) {
  bool appended = false;
  std::vector<Entity> live;
  world.each<VoxelTerrain>([&](Entity e, VoxelTerrain&) { live.push_back(e); });
  for (auto it = inst_.begin(); it != inst_.end();) {
    if (!world.alive(it->second->entity) || !world.has<VoxelTerrain>(it->second->entity)) { destroy_chunks(world, assets, *it->second); it = inst_.erase(it); }
    else ++it;
  }
  for (Entity e : live) {
    VoxelTerrain* tp = world.get<VoxelTerrain>(e);
    std::unique_ptr<Instance>& slot = inst_[key_of(e)];
    if (!slot) { slot = std::make_unique<Instance>(); slot->entity = e; }
    Instance& in = *slot;
    const bool first = in.chunks.empty() && !in.detached;
    if (first || tp->rebuild || !same(comparable(*tp), in.params)) { build(world, assets, in, *tp, false); appended = true; }
    else if (in.detached) { build(world, assets, in, *tp, true); appended = true; }
    for (size_t c = 0; c < in.dirty.size(); ++c)
      if (in.dirty[c]) { in.dirty[c] = 0; in.cdirty[c] = 1; in.stale[c] = 1; }   // geometry changed: the collider and the render mesh are both out of date
    // which chunks are wanted: all, or those near the camera (volume-local distance to the chunk's box)
    const bool limited = radius_ > 0.f && has_cam_;
    float lc[3] = {0, 0, 0}, lr = 0.f, ld[3] = {0, 0, 0};
    const bool directional = limited && has_view_;
    if (limited) {
      const Mat4 wm = world_matrix_of(world, e);
      const Mat4 inv = affine_inverse(wm);
      xform_point(inv, cam_, lc);
      lr = radius_ / std::max(scale_of(wm), 1e-6f);
      if (directional) {   // the view direction in the volume's space (only its sign against a plane matters)
        const float tip[3] = {cam_[0] + view_[0], cam_[1] + view_[1], cam_[2] + view_[2]};
        float lt[3];
        xform_point(inv, tip, lt);
        for (int a = 0; a < 3; ++a) ld[a] = lt[a] - lc[a];
      }
    }
    const uint32_t cs = std::clamp(in.params.chunk, 4u, 64u);
    const float ext = float(cs) * in.vol.voxel;
    for (size_t c = 0; c < in.chunks.size() && c < in.stale.size(); ++c) {
      bool near = true, far = false;
      if (limited) {
        const VoxelChunk* vc = world.get<VoxelChunk>(in.chunks[c]);
        if (vc) {
          const float lo[3] = {float(vc->cx) * ext, float(vc->cy) * ext, float(vc->cz) * ext};
          float d2 = 0.f;
          for (int a = 0; a < 3; ++a) { const float v = lc[a], dd = v < lo[a] ? lo[a] - v : (v > lo[a] + ext ? v - lo[a] - ext : 0.f); d2 += dd * dd; }
          const float hi[3] = {lo[0] + ext, lo[1] + ext, lo[2] + ext};
          const float rr = directional && box_behind(lo, hi, lc, ld) ? lr * behind_scale_ : lr;   // content behind the camera is given back sooner
          near = d2 <= rr * rr;
          far = d2 > rr * rr * hysteresis_ * hysteresis_;
        }
      }
      if (in.stale[c] && near) { remesh(world, assets, in, c); in.stale[c] = 0; appended = true; }
      else if (far && in.mesh[c] >= 0) {   // given back; its collider (if any) stays
        empty_slot(assets, in.free_ids, in.mesh[c]);
        in.mesh[c] = -1;
        in.stale[c] = 1;
        if (MeshRenderer* mr = world.get<MeshRenderer>(in.chunks[c])) mr->mesh = kNoAsset;
        appended = true;
      }
    }
    sync_collision(world, assets, in, physics);
  }
  return appended;
}

void VoxelSystem::detach(World& world, SceneAssets& assets) {
  size_t m = ~size_t(0), mat = ~size_t(0), tex = ~size_t(0);
  for (auto& kv : inst_) {
    Instance& in = *kv.second;
    for (Entity c : in.chunks) if (world.alive(c)) world.destroy(c);
    for (uint32_t id : in.phys) if (id != ~0u) in.stale_phys.push_back(id);
    in.chunks.clear(); in.mesh.clear(); in.dirty.clear(); in.cdirty.clear(); in.stale.clear(); in.free_ids.clear(); in.phys.clear();
    if (in.base_mesh != ~size_t(0)) { m = std::min(m, in.base_mesh); mat = std::min(mat, in.base_material); tex = std::min(tex, in.base_texture); }
    in.material = in.texture = kNoAsset;
    in.base_mesh = in.base_material = in.base_texture = ~size_t(0);
    in.detached = true;
  }
  if (m != ~size_t(0) && m <= assets.meshes.size()) assets.meshes.resize(m);
  if (mat != ~size_t(0) && mat <= assets.materials.size()) assets.materials.resize(mat);
  if (tex != ~size_t(0) && tex <= assets.textures.size()) assets.textures.resize(tex);
}

void VoxelSystem::mark_cell(Instance& in, int x, int y, int z) {
  const int cs = int(std::clamp(in.params.chunk, 4u, 64u));
  for (int dz = -1; dz <= 1; ++dz)
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {  // a face on a chunk border belongs to the chunk of the solid cell; the neighbour's mesh changes too
        const int cx = (x + dx) / cs, cy = (y + dy) / cs, cz = (z + dz) / cs;
        if (x + dx < 0 || y + dy < 0 || z + dz < 0 || cx >= int(in.chunks_x) || cy >= int(in.chunks_y) || cz >= int(in.chunks_z)) continue;
        const size_t idx = (size_t(cy) * in.chunks_z + size_t(cz)) * in.chunks_x + size_t(cx);
        if (idx < in.dirty.size()) in.dirty[idx] = 1;
      }
  in.edited = true;
}

bool VoxelSystem::set_cell(Entity e, int x, int y, int z, uint8_t material) {
  Instance* in = find(e);
  if (!in || !in->vol.valid() || !in->vol.set(x, y, z, material)) return false;
  mark_cell(*in, x, y, z);
  return true;
}

size_t VoxelSystem::edit_sphere(World& world, Entity e, const float center[3], float radius, uint8_t material) {
  Instance* in = find(e);
  if (!in || !in->vol.valid()) return 0;
  Mat4 inv;
  const Mat4 wm = world_matrix_of(world, e);
  if (!invert(wm, &inv)) return 0;
  float lc[3];
  xform_point(inv, center, lc);
  int32_t lo[3] = {}, hi[3] = {};
  const size_t n = in->vol.fill_sphere(lc, radius / std::max(scale_of(wm), 1e-6f), material, lo, hi);
  if (!n) return 0;
  for (int y = lo[1]; y <= hi[1]; ++y)
    for (int z = lo[2]; z <= hi[2]; ++z)
      for (int x = lo[0]; x <= hi[0]; ++x) mark_cell(*in, x, y, z);
  return n;
}

bool VoxelSystem::raycast(World& world, const float origin[3], const float dir[3], float max_distance, VoxelHit* hit, Entity* volume) const {
  const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
  if (dl < 1e-12f) return false;
  bool any = false;
  float best = max_distance;
  for (const auto& [key, up] : inst_) {
    const Instance& in = *up;
    if (!world.alive(in.entity) || !in.vol.valid()) continue;
    const Mat4 wm = world_matrix_of(world, in.entity);
    Mat4 inv;
    if (!invert(wm, &inv)) continue;
    float lo[3], ld[3];
    xform_point(inv, origin, lo);
    xform_dir(inv, dir, ld);
    const float ll = std::sqrt(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
    if (ll < 1e-12f) continue;
    VoxelHit h;
    if (!in.vol.raycast(lo, ld, best * ll / dl, &h)) continue;  // local distance is in units of the unit local direction
    const float tw = h.t * dl / ll;
    if (tw > best) continue;
    best = tw;
    any = true;
    if (volume) *volume = in.entity;
    if (hit) {
      *hit = h;
      hit->t = tw;
      xform_point(wm, h.point, hit->point);
      float n[3];
      for (int r = 0; r < 3; ++r) n[r] = inv.m[r * 4] * h.normal[0] + inv.m[r * 4 + 1] * h.normal[1] + inv.m[r * 4 + 2] * h.normal[2];
      const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      for (int r = 0; r < 3; ++r) hit->normal[r] = nl > 1e-12f ? n[r] / nl : h.normal[r];
    }
  }
  return any;
}

bool VoxelSystem::height_at(World& world, float x, float z, float* y) const {
  for (const auto& [key, up] : inst_) {
    const Instance& in = *up;
    if (!world.alive(in.entity) || !in.vol.valid()) continue;
    const Mat4 wm = world_matrix_of(world, in.entity);
    const float top = wm.m[13] + (float(in.vol.ny) * in.vol.voxel + 1.f) * std::max(scale_of(wm), 1e-6f) + 1.f;
    const float o[3] = {x, top, z}, d[3] = {0.f, -1.f, 0.f};
    VoxelHit h;
    if (raycast(world, o, d, top * 4.f + 1e4f, &h)) {
      // only this instance's hit counts when several overlap: raycast() picks the nearest
      *y = h.point[1];
      return true;
    }
  }
  return false;
}

}  // namespace ignis::terrain
