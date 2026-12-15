#include "terrain/wind.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "scene/transform.h"

namespace ignis::terrain {

WindComponents register_wind_components(World& world, SceneSchema& schema) {
  WindComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Wind, name)), 1}
  c.wind = schema.add<Wind>(world, "Wind",
                            {F(direction, F32), F(speed, F32), F(gust_strength, F32), F(gust_speed, F32), F(gust_scale, F32), F(turbulence, F32), F(turbulence_scale, F32),
                             F(shelter, U32), F(shelter_height, F32), F(grid_cell, F32), F(paused, U32)});
#undef F
  c.drag = schema.add<WindDrag>(world, "WindDrag", {{"drag", FieldType::F32, uint32_t(offsetof(WindDrag, drag)), 1}});
  return c;
}

bool set_wind_strength(World& world, float speed, float gust_strength) {
  bool found = false;
  world.each<Wind>([&](Entity, Wind& w) {
    if (found) return;
    found = true;
    if (std::isfinite(speed)) w.speed = std::max(speed, 0.f);
    if (std::isfinite(gust_strength)) w.gust_strength = std::min(std::max(gust_strength, 0.f), 1.f);
  });
  return found;
}

void mean_wind(World& world, float out_xz[2]) {
  out_xz[0] = out_xz[1] = 0.f;
  bool found = false;
  world.each<Wind>([&](Entity, Wind& w) {
    if (found) return;
    found = true;
    if (w.paused || !std::isfinite(w.direction) || !std::isfinite(w.speed)) return;
    const float a = w.direction * 0.017453293f;
    out_xz[0] = std::cos(a) * w.speed;
    out_xz[1] = std::sin(a) * w.speed;
  });
}

void wind_field(const Wind& w, float x, float z, float t, const float shelter[2], float phase, float out[2]) {
  const float a = w.direction * 3.14159265f / 180.f;
  const float dx = std::cos(a), dz = std::sin(a);
  float g = 0.5f + 0.5f * std::sin((dx * x + dz * z) * w.gust_scale - t * w.gust_speed);
  g *= g;
  const float amp = w.speed * (1.f + w.gust_strength * (g * 2.f - 1.f));
  const float sx = shelter ? shelter[0] : dx, sz = shelter ? shelter[1] : dz;
  const float tm = shelter ? std::sqrt(sx * sx + sz * sz) : 1.f;
  const float tpx = x * w.turbulence_scale, tpz = z * w.turbulence_scale, ph = phase * 6.2831853f;
  const float tx = std::sin(tpx * 1.7f + t * 1.9f + ph + std::sin(tpz)), tz = std::sin(tpz * 1.3f - t * 1.4f + ph + std::sin(tpx * 0.8f));
  out[0] = sx * amp + tx * w.turbulence * w.speed * tm;
  out[1] = sz * amp + tz * w.turbulence * w.speed * tm;
}

// ---- flow grid ------------------------------------------------------------------------------------------------------------------------
void wind_grid_build(WindGrid* g, float x0, float z0, float x1, float z1, float y0, float y1, float cell, const std::function<float(float, float)>& ground) {
  cell = std::isfinite(cell) ? std::max(cell, 0.25f) : 4.f;
  g->cell = cell;
  auto cells = [&](float extent) { const float c = std::ceil(extent / cell); return c >= 1.f ? uint32_t(std::min(c, 65536.f)) : 0u; };   // NaN / negative -> 0, then the clamp
  g->nx = std::clamp(cells(x1 - x0), 2u, 256u);
  g->nz = std::clamp(cells(z1 - z0), 2u, 256u);
  g->ny = std::clamp(cells(y1 - y0), 2u, 96u);
  g->origin[0] = x0; g->origin[1] = y0; g->origin[2] = z0;
  const size_t n = size_t(g->nx) * g->ny * g->nz;
  g->solid.assign(n, 0);
  g->u.assign(n, 0.f); g->v.assign(n, 0.f); g->w.assign(n, 0.f);
  for (uint32_t k = 0; k < g->nz; ++k)
    for (uint32_t i = 0; i < g->nx; ++i) {
      const float gh = ground(x0 + (float(i) + 0.5f) * cell, z0 + (float(k) + 0.5f) * cell);
      for (uint32_t j = 0; j < g->ny; ++j)
        if (y0 + (float(j) + 0.5f) * cell < gh) g->solid[g->index(i, j, k)] = 1;
    }
}

void wind_grid_solve(WindGrid* g, const float dir[2], int iterations) {
  const size_t n = size_t(g->nx) * g->ny * g->nz;
  if (!n) return;
  for (size_t c = 0; c < n; ++c) { g->u[c] = g->solid[c] ? 0.f : dir[0]; g->v[c] = 0.f; g->w[c] = g->solid[c] ? 0.f : dir[1]; }
  std::vector<float> p(n, 0.f), q(n, 0.f), div(n, 0.f);
  const float h = g->cell;
  const int nx = int(g->nx), ny = int(g->ny), nz = int(g->nz);
  auto fluid = [&](int x, int y, int z) { return x >= 0 && y >= 0 && z >= 0 && x < nx && y < ny && z < nz && !g->solid[g->index(uint32_t(x), uint32_t(y), uint32_t(z))]; };
  auto vel = [&](const std::vector<float>& f, int x, int y, int z, size_t self) {  // solid neighbours stop the flow, the domain edge is open (zero gradient)
    if (x < 0 || y < 0 || z < 0 || x >= nx || y >= ny || z >= nz) return f[self];
    const size_t c = g->index(uint32_t(x), uint32_t(y), uint32_t(z));
    return g->solid[c] ? 0.f : f[c];
  };
  for (int outer = 0; outer < 2; ++outer) {
    for (int y = 0; y < ny; ++y)
      for (int z = 0; z < nz; ++z)
        for (int x = 0; x < nx; ++x) {
          const size_t c = g->index(uint32_t(x), uint32_t(y), uint32_t(z));
          if (g->solid[c]) { div[c] = 0.f; continue; }
          div[c] = ((vel(g->u, x + 1, y, z, c) - vel(g->u, x - 1, y, z, c)) + (vel(g->v, x, y + 1, z, c) - vel(g->v, x, y - 1, z, c)) + (vel(g->w, x, y, z + 1, c) - vel(g->w, x, y, z - 1, c))) / (2.f * h);
        }
    std::fill(p.begin(), p.end(), 0.f);
    for (int it = 0; it < iterations; ++it) {
      for (int y = 0; y < ny; ++y)
        for (int z = 0; z < nz; ++z)
          for (int x = 0; x < nx; ++x) {
            const size_t c = g->index(uint32_t(x), uint32_t(y), uint32_t(z));
            if (g->solid[c]) { q[c] = 0.f; continue; }
            float sum = 0.f;
            int cnt = 0;
            const int d[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            for (const auto& o : d)
              if (fluid(x + o[0], y + o[1], z + o[2])) { sum += p[g->index(uint32_t(x + o[0]), uint32_t(y + o[1]), uint32_t(z + o[2]))]; ++cnt; }
            q[c] = cnt ? (sum - h * h * div[c]) / float(cnt) : 0.f;
          }
      p.swap(q);
    }
    auto pat = [&](int x, int y, int z, size_t self) { return fluid(x, y, z) ? p[g->index(uint32_t(x), uint32_t(y), uint32_t(z))] : p[self]; };
    for (int y = 0; y < ny; ++y)
      for (int z = 0; z < nz; ++z)
        for (int x = 0; x < nx; ++x) {
          const size_t c = g->index(uint32_t(x), uint32_t(y), uint32_t(z));
          if (g->solid[c]) continue;
          g->u[c] -= (pat(x + 1, y, z, c) - pat(x - 1, y, z, c)) / (2.f * h);
          g->v[c] -= (pat(x, y + 1, z, c) - pat(x, y - 1, z, c)) / (2.f * h);
          g->w[c] -= (pat(x, y, z + 1, c) - pat(x, y, z - 1, c)) / (2.f * h);
        }
  }
  for (size_t c = 0; c < n; ++c) if (g->solid[c]) g->u[c] = g->v[c] = g->w[c] = 0.f;
}

void wind_grid_map(const WindGrid& g, float height, const std::function<float(float, float)>& ground, std::vector<float>* out) {
  out->assign(size_t(g.nx) * g.nz * 2, 0.f);
  for (uint32_t k = 0; k < g.nz; ++k)
    for (uint32_t i = 0; i < g.nx; ++i) {
      const float x = g.origin[0] + (float(i) + 0.5f) * g.cell, z = g.origin[2] + (float(k) + 0.5f) * g.cell;
      const float y = ground(x, z) + height;
      const int j = std::clamp(int(std::floor((y - g.origin[1]) / g.cell)), 0, int(g.ny) - 1);
      const size_t c = g.index(i, uint32_t(j), k);
      (*out)[(size_t(k) * g.nx + i) * 2] = g.u[c];
      (*out)[(size_t(k) * g.nx + i) * 2 + 1] = g.w[c];
    }
}

// ---- system ---------------------------------------------------------------------------------------------------------------------------
namespace {
Entity first_wind(World& world) { Entity e; world.each<Wind>([&](Entity x, Wind&) { if (!e.valid()) e = x; }); return e; }
bool same_solve_params(const Wind& a, const Wind& b) {
  return a.shelter == b.shelter && std::fabs(a.direction - b.direction) < 4.f && a.shelter_height == b.shelter_height && a.grid_cell == b.grid_cell;
}
}  // namespace

void WindSystem::solve(World& world, const TerrainSystem* terrain, const Wind& w) {
  frame_.map.clear();
  frame_.map_nx = frame_.map_nz = 0;
  frame_.v[2 * 4 + 2] = frame_.v[2 * 4 + 3] = 0.f;
  params_ = w;
  if (!w.shelter || !terrain) return;
  struct T { Mat4 inv; const TerrainData* d; float ys, yt; };  // terrains are taken as translated / scaled / yawed (ground y = local height * ys + yt)
  std::vector<T> ts;
  float x0 = 1e30f, z0 = 1e30f, x1 = -1e30f, z1 = -1e30f, ymax = -1e30f, ymin = 1e30f;
  world.each<Terrain>([&](Entity e, Terrain&) {
    const TerrainData* d = terrain->data(e);
    const WorldMatrix* wm = world.get<WorldMatrix>(e);
    if (!d || !d->hf.valid() || !wm) return;
    Mat4 inv;
    if (!invert(wm->m, &inv)) return;
    ts.push_back({inv, d, wm->m.m[5], wm->m.m[13]});
    for (int cx = 0; cx < 2; ++cx)
      for (int cz = 0; cz < 2; ++cz) {  // world footprint of the terrain (its local extent through the matrix)
        const float lx = cx ? d->hf.extent_x() : 0.f, lz = cz ? d->hf.extent_z() : 0.f;
        const float wx = wm->m.m[0] * lx + wm->m.m[8] * lz + wm->m.m[12], wz = wm->m.m[2] * lx + wm->m.m[10] * lz + wm->m.m[14];
        x0 = std::min(x0, wx); x1 = std::max(x1, wx); z0 = std::min(z0, wz); z1 = std::max(z1, wz);
      }
    float lo, hi;
    d->hf.range(0, 0, d->hf.width() - 1, d->hf.height() - 1, &lo, &hi);
    ymin = std::min(ymin, wm->m.m[13] + lo * wm->m.m[5]); ymax = std::max(ymax, wm->m.m[13] + hi * wm->m.m[5]);
  });
  if (ts.empty()) return;
  auto world_ground = [&](float x, float z) {
    float best = -1e9f;
    for (const T& t : ts) {
      const float lx = t.inv.m[0] * x + t.inv.m[8] * z + t.inv.m[12], lz = t.inv.m[2] * x + t.inv.m[10] * z + t.inv.m[14];
      if (!t.d->hf.contains(lx, lz)) continue;
      best = std::max(best, t.d->hf.height_at(lx, lz) * t.ys + t.yt);
    }
    return best;
  };
  const float cell = std::isfinite(w.grid_cell) ? std::max(w.grid_cell, 0.5f) : 4.f;   // (a NaN from a file must not reach the grid's size casts)
  WindGrid g;
  wind_grid_build(&g, x0, z0, x1, z1, ymin - cell, ymax + 40.f, cell, world_ground);
  const float a = w.direction * 3.14159265f / 180.f;
  const float dir[2] = {std::cos(a), std::sin(a)};
  wind_grid_solve(&g, dir, 40);
  wind_grid_map(g, w.shelter_height, world_ground, &frame_.map);
  frame_.map_nx = g.nx;
  frame_.map_nz = g.nz;
  shelter_origin_[0] = g.origin[0]; shelter_origin_[1] = g.origin[2];
  shelter_cell_ = g.cell;
  ++solves_;
}

void WindSystem::sample(float x, float y, float z, float out[3], float phase) const {
  (void)y;
  out[0] = out[1] = out[2] = 0.f;
  if (!active_) return;
  float sh[2];
  const float* shp = nullptr;
  if (frame_.map_nx && frame_.map_nz) {
    const float qx = std::clamp((x - shelter_origin_[0]) / shelter_cell_ - 0.5f, 0.f, float(frame_.map_nx - 1));
    const float qz = std::clamp((z - shelter_origin_[1]) / shelter_cell_ - 0.5f, 0.f, float(frame_.map_nz - 1));
    const uint32_t i0 = uint32_t(qx), k0 = uint32_t(qz), i1 = std::min(i0 + 1, frame_.map_nx - 1), k1 = std::min(k0 + 1, frame_.map_nz - 1);
    const float fx = qx - float(i0), fz = qz - float(k0);
    auto m = [&](uint32_t i, uint32_t k, int c) { return frame_.map[(size_t(k) * frame_.map_nx + i) * 2 + size_t(c)]; };
    for (int c = 0; c < 2; ++c) sh[c] = (m(i0, k0, c) * (1.f - fx) + m(i1, k0, c) * fx) * (1.f - fz) + (m(i0, k1, c) * (1.f - fx) + m(i1, k1, c) * fx) * fz;
    shp = sh;
  }
  float v[2];
  wind_field(params_, x, z, time_, shp, phase, v);
  out[0] = v[0];
  out[2] = v[1];
}

bool WindSystem::update(World& world, const TerrainSystem* terrain, float dt) {
  const Entity e = first_wind(world);
  if (!e.valid()) {
    const bool was = active_;
    active_ = false;
    solved_ = false;
    frame_ = WindFrame{};
    return was;
  }
  Wind* w = world.get<Wind>(e);
  if (!active_) { active_ = true; dirty_ = true; }
  if (!w->paused) time_ += dt;
  // terrain changes / direction changes re-solve after a quiet moment
  std::vector<uint32_t> revs;
  if (terrain) world.each<Terrain>([&](Entity t, Terrain&) { if (const TerrainData* d = terrain->data(t)) revs.push_back(d->hf.revision); });
  if (revs != terrain_revs_ || !same_solve_params(*w, params_)) { dirty_ = true; quiet_ = 0.f; terrain_revs_ = revs; }
  if (dirty_) {
    quiet_ += dt;
    if (quiet_ >= 0.4f || !solved_) {
      solve(world, terrain, *w);
      dirty_ = false;
      solved_ = true;
      w->ready = 1;
    }
  }
  params_.speed = w->speed; params_.gust_strength = w->gust_strength; params_.gust_speed = w->gust_speed; params_.gust_scale = w->gust_scale;
  params_.turbulence = w->turbulence; params_.turbulence_scale = w->turbulence_scale; params_.direction = w->direction;
  // the frame the renderer packs
  const float a = w->direction * 3.14159265f / 180.f;
  frame_.v[0] = std::cos(a); frame_.v[1] = std::sin(a); frame_.v[2] = 0.f; frame_.v[3] = w->speed;
  frame_.v[4] = w->gust_strength; frame_.v[5] = w->gust_speed; frame_.v[6] = w->gust_scale; frame_.v[7] = time_;
  frame_.v[8] = w->turbulence; frame_.v[9] = w->turbulence_scale;
  frame_.v[12] = shelter_origin_[0]; frame_.v[13] = shelter_origin_[1]; frame_.v[14] = shelter_cell_;
  // bodies
  world.each<WindDrag>([&](Entity b, WindDrag& d) {
    RigidBody* rb = world.get<RigidBody>(b);
    const WorldMatrix* wm = world.get<WorldMatrix>(b);
    if (!rb || !wm || rb->type != uint32_t(BodyType::Dynamic) || d.drag <= 0.f) return;
    float wv[3];
    sample(wm->m.m[12], wm->m.m[13], wm->m.m[14], wv);
    const float k = std::min(1.f, d.drag / std::max(rb->mass, 0.01f) * dt);
    float dv2 = 0.f;
    for (int c = 0; c < 3; ++c) { const float dv = (wv[c] - rb->linear_velocity[c]) * k; rb->linear_velocity[c] += dv; dv2 += dv * dv; }
    if (dv2 > 1e-6f) rb->sleeping = 0;
  });
  return true;
}

}  // namespace ignis::terrain
