#include "nav/crowd.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace ignis::nav {

namespace {

struct V2 { float x = 0, y = 0; };
inline V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
inline V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
inline V2 operator*(float s, V2 a) { return {s * a.x, s * a.y}; }
inline V2 operator*(V2 a, float s) { return {s * a.x, s * a.y}; }
inline V2 operator/(V2 a, float s) { return {a.x / s, a.y / s}; }
inline V2 operator-(V2 a) { return {-a.x, -a.y}; }
inline float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline float det(V2 a, V2 b) { return a.x * b.y - a.y * b.x; }
inline float len2(V2 a) { return dot(a, a); }
inline float len(V2 a) { return std::sqrt(dot(a, a)); }
inline V2 norm(V2 a) { const float l = len(a); return l > 1e-9f ? a / l : V2{0, 0}; }

struct Line { V2 point, direction; };
constexpr float kEps = 1e-5f;

bool lp1(const std::vector<Line>& lines, size_t line_no, float radius, V2 opt, bool direction_opt, V2* result) {
  const float dp = dot(lines[line_no].point, lines[line_no].direction);
  const float disc = dp * dp + radius * radius - len2(lines[line_no].point);
  if (disc < 0.f) return false;
  const float sd = std::sqrt(disc);
  float t_left = -dp - sd, t_right = -dp + sd;
  for (size_t i = 0; i < line_no; ++i) {
    const float denom = det(lines[line_no].direction, lines[i].direction);
    const float numer = det(lines[i].direction, lines[line_no].point - lines[i].point);
    if (std::fabs(denom) <= kEps) {
      if (numer < 0.f) return false;
      continue;
    }
    const float t = numer / denom;
    if (denom >= 0.f) t_right = std::min(t_right, t); else t_left = std::max(t_left, t);
    if (t_left > t_right) return false;
  }
  if (direction_opt) {
    *result = dot(opt, lines[line_no].direction) > 0.f ? lines[line_no].point + t_right * lines[line_no].direction : lines[line_no].point + t_left * lines[line_no].direction;
  } else {
    const float t = dot(lines[line_no].direction, opt - lines[line_no].point);
    if (t < t_left) *result = lines[line_no].point + t_left * lines[line_no].direction;
    else if (t > t_right) *result = lines[line_no].point + t_right * lines[line_no].direction;
    else *result = lines[line_no].point + t * lines[line_no].direction;
  }
  return true;
}

size_t lp2(const std::vector<Line>& lines, float radius, V2 opt, bool direction_opt, V2* result) {
  if (direction_opt) *result = opt * radius;
  else if (len2(opt) > radius * radius) *result = norm(opt) * radius;
  else *result = opt;
  for (size_t i = 0; i < lines.size(); ++i)
    if (det(lines[i].direction, lines[i].point - *result) > 0.f) {
      const V2 temp = *result;
      if (!lp1(lines, i, radius, opt, direction_opt, result)) { *result = temp; return i; }
    }
  return lines.size();
}

void lp3(const std::vector<Line>& lines, size_t begin, float radius, V2* result) {
  float distance = 0.f;
  for (size_t i = begin; i < lines.size(); ++i)
    if (det(lines[i].direction, lines[i].point - *result) > distance) {
      std::vector<Line> proj;
      for (size_t j = 0; j < i; ++j) {
        Line line;
        const float d = det(lines[i].direction, lines[j].direction);
        if (std::fabs(d) <= kEps) {
          if (dot(lines[i].direction, lines[j].direction) > 0.f) continue;
          line.point = (lines[i].point + lines[j].point) * 0.5f;
        } else {
          line.point = lines[i].point + (det(lines[j].direction, lines[i].point - lines[j].point) / d) * lines[i].direction;
        }
        line.direction = norm(lines[j].direction - lines[i].direction);
        proj.push_back(line);
      }
      const V2 temp = *result;
      if (lp2(proj, radius, V2{-lines[i].direction.y, lines[i].direction.x}, true, result) < proj.size()) *result = temp;
      distance = det(lines[i].direction, lines[i].point - *result);
    }
}

}  // namespace

void orca_velocity(const float pos[2], const float vel[2], float radius, const float pref[2], float max_speed, const OrcaNeighbor* nb, size_t count,
                   float time_horizon, float dt, float out[2]) {
  const V2 p{pos[0], pos[1]}, v{vel[0], vel[1]}, pv{pref[0], pref[1]};
  std::vector<Line> lines;
  const float inv_h = 1.f / std::max(time_horizon, 1e-3f);
  for (size_t k = 0; k < count; ++k) {
    const V2 rel_pos = V2{nb[k].pos[0], nb[k].pos[1]} - p;
    const V2 rel_vel = v - V2{nb[k].vel[0], nb[k].vel[1]};
    const float dist_sq = len2(rel_pos), cr = radius + nb[k].radius, cr_sq = cr * cr;
    Line line;
    V2 u;
    if (dist_sq > cr_sq) {
      const V2 w = rel_vel - inv_h * rel_pos;
      const float w_sq = len2(w), dp1 = dot(w, rel_pos);
      if (dp1 < 0.f && dp1 * dp1 > cr_sq * w_sq) {
        const float wl = std::sqrt(w_sq);
        const V2 uw = w / wl;
        line.direction = V2{uw.y, -uw.x};
        u = (cr * inv_h - wl) * uw;
      } else {
        const float leg = std::sqrt(dist_sq - cr_sq);
        if (det(rel_pos, w) > 0.f) line.direction = V2{rel_pos.x * leg - rel_pos.y * cr, rel_pos.x * cr + rel_pos.y * leg} / dist_sq;
        else line.direction = -V2{rel_pos.x * leg + rel_pos.y * cr, -rel_pos.x * cr + rel_pos.y * leg} / dist_sq;
        u = dot(rel_vel, line.direction) * line.direction - rel_vel;
      }
    } else {
      const float inv_dt = 1.f / std::max(dt, 1e-3f);
      const V2 w = rel_vel - inv_dt * rel_pos;
      const float wl = std::max(len(w), 1e-6f);
      const V2 uw = w / wl;
      line.direction = V2{uw.y, -uw.x};
      u = (cr * inv_dt - wl) * uw;
    }
    line.point = v + nb[k].share * u;
    lines.push_back(line);
  }
  V2 result;
  const size_t fail = lp2(lines, max_speed, pv, false, &result);
  if (fail < lines.size()) lp3(lines, fail, max_speed, &result);
  out[0] = result.x; out[1] = result.y;
}

// ---- Crowd -----------------------------------------------------------------------------------------------------------------------
uint32_t Crowd::add_agent(const float pos[3], const AgentParams& params) {
  Agent a;
  a.id = next_++;
  a.p = params;
  std::memcpy(a.info.position, pos, sizeof(float) * 3);
  a.info.state = AgentState::Lost;
  resolve_poly(a);
  const uint32_t id = a.id;
  agents_[id] = std::move(a);
  order_.push_back(id);
  return id;
}

bool Crowd::remove_agent(uint32_t id) {
  if (!agents_.erase(id)) return false;
  order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end());
  return true;
}

bool Crowd::warp(uint32_t id, const float pos[3]) {
  auto it = agents_.find(id);
  if (it == agents_.end()) return false;
  Agent& a = it->second;
  std::memcpy(a.info.position, pos, sizeof(float) * 3);
  a.info.poly = 0;
  a.vel[0] = a.vel[1] = 0;
  std::memset(a.info.velocity, 0, sizeof(a.info.velocity));
  a.path.clear();
  resolve_poly(a);
  if (a.info.state == AgentState::Moving || a.info.state == AgentState::OffMesh) a.want_plan = true;   // keep walking to the same goal
  return true;
}

bool Crowd::set_destination(uint32_t id, const float dest[3]) {
  auto it = agents_.find(id);
  if (it == agents_.end()) return false;
  Agent& a = it->second;
  const bool same = a.info.state == AgentState::Moving && !a.want_plan && std::fabs(dest[0] - a.info.destination[0]) < 0.25f && std::fabs(dest[2] - a.info.destination[2]) < 0.25f &&
                    std::fabs(dest[1] - a.info.destination[1]) < 1.f;
  if (same) return true;
  std::memcpy(a.info.destination, dest, sizeof(float) * 3);
  a.has_dest = true;
  a.want_plan = true;
  a.info.state = a.info.poly ? AgentState::Moving : AgentState::Lost;
  return true;
}

bool Crowd::stop(uint32_t id) {
  auto it = agents_.find(id);
  if (it == agents_.end()) return false;
  Agent& a = it->second;
  a.want_plan = false;
  a.has_dest = false;
  a.path.clear();
  a.info.remaining = 0;
  a.info.state = a.info.poly ? AgentState::Idle : AgentState::Lost;
  return true;
}

AgentParams* Crowd::params(uint32_t id) { auto it = agents_.find(id); return it == agents_.end() ? nullptr : &it->second.p; }
const AgentInfo* Crowd::info(uint32_t id) const { auto it = agents_.find(id); return it == agents_.end() ? nullptr : &it->second.info; }
std::vector<uint32_t> Crowd::ids() const { return order_; }

void Crowd::resolve_poly(Agent& a) const {
  if (!mesh_ || !mesh_->valid()) { a.info.poly = 0; return; }
  const float ext[3] = {1.5f, 2.5f, 1.5f};
  PolyRef r = 0;
  float out[3];
  Filter all;
  if (mesh_->nearest_poly(a.info.position, ext, all, &r, out)) {
    a.info.poly = r;
    if (std::fabs(out[0] - a.info.position[0]) > 1e-3f || std::fabs(out[2] - a.info.position[2]) > 1e-3f || std::fabs(out[1] - a.info.position[1]) > 0.5f)
      std::memcpy(a.info.position, out, sizeof(float) * 3);
    else a.info.position[1] = out[1];
    if (a.info.state == AgentState::Lost) a.info.state = AgentState::Idle;
  } else {
    a.info.poly = 0;
    a.info.state = AgentState::Lost;
  }
}

bool Crowd::plan(Agent& a) const {
  Path path;
  a.path.clear();
  a.corner = 1;
  a.want_plan = false;
  a.plan_revision = mesh_->revision();
  if (!mesh_->find_path(a.info.position, a.info.destination, a.p.filter, &path)) {
    a.info.state = AgentState::NoPath;
    a.info.remaining = 0;
    return false;
  }
  a.path = std::move(path.points);
  a.info.partial = !path.complete;
  a.info.state = AgentState::Moving;
  if (a.path.size() < 2) a.info.state = AgentState::Arrived;
  return true;
}

void Crowd::update(float dt) {
  if (!mesh_ || !mesh_->valid() || dt <= 0) return;
  const uint32_t rev = mesh_->revision();
  uint32_t plans = 0;

  // pass 1: validity, planning, preferred velocities
  struct Pref { float v[2]; float speed; bool moving; };
  std::vector<Pref> pref(order_.size());
  for (size_t i = 0; i < order_.size(); ++i) {
    Agent& a = agents_[order_[i]];
    Pref& pr = pref[i];
    pr.v[0] = pr.v[1] = 0; pr.speed = 0; pr.moving = false;
    if (a.info.state == AgentState::Lost) {
      resolve_poly(a);
      if (a.info.state == AgentState::Lost) continue;
      if (a.has_dest) { a.want_plan = true; a.info.state = AgentState::Moving; }
    }
    if (a.plan_revision != rev || !mesh_->valid_ref(a.info.poly)) {
      const bool had_dest = a.info.state == AgentState::Moving || a.info.state == AgentState::OffMesh;
      if (a.info.state != AgentState::OffMesh) resolve_poly(a);
      if (a.info.state == AgentState::Lost) continue;
      if (had_dest && a.info.state != AgentState::OffMesh) a.want_plan = true;
      a.plan_revision = a.info.state == AgentState::OffMesh ? a.plan_revision : rev;
    }
    if (a.want_plan && plans < max_plans_per_update) {
      ++plans;
      plan(a);
    }
    a.plan_timer += dt;
    if (a.info.state == AgentState::OffMesh) continue;
    if (a.info.state != AgentState::Moving || a.path.size() < 2) {
      if (a.info.state == AgentState::Moving && a.want_plan) { /* waits for its turn */ }
      continue;
    }
    // corners
    float* pos = a.info.position;
    auto dxz = [&](const float* q) { return std::sqrt((q[0] - pos[0]) * (q[0] - pos[0]) + (q[2] - pos[2]) * (q[2] - pos[2])); };
    const size_t last = a.path.size() - 1;
    while (a.corner < last && a.path[a.corner].flag != kPathLinkStart && dxz(a.path[a.corner].p) < 0.15f) ++a.corner;
    if (a.path[a.corner].flag == kPathLinkStart && a.corner + 1 <= last && dxz(a.path[a.corner].p) < 0.2f) {
      a.link_from[0] = a.path[a.corner].p[0]; a.link_from[1] = a.path[a.corner].p[1]; a.link_from[2] = a.path[a.corner].p[2];
      const PathPoint& e = a.path[a.corner + 1];
      std::memcpy(a.link_to, e.p, sizeof(float) * 3);
      a.link_poly = e.ref;
      a.link_len = std::sqrt((a.link_to[0] - a.link_from[0]) * (a.link_to[0] - a.link_from[0]) + (a.link_to[1] - a.link_from[1]) * (a.link_to[1] - a.link_from[1]) +
                             (a.link_to[2] - a.link_from[2]) * (a.link_to[2] - a.link_from[2]));
      a.link_t = 0;
      a.info.state = AgentState::OffMesh;
      continue;
    }
    // remaining path length
    float rem = dxz(a.path[a.corner].p);
    for (size_t k = a.corner; k < last; ++k) {
      const float* p0 = a.path[k].p;
      const float* p1 = a.path[k + 1].p;
      rem += std::sqrt((p1[0] - p0[0]) * (p1[0] - p0[0]) + (p1[2] - p0[2]) * (p1[2] - p0[2]));
    }
    a.info.remaining = rem;
    std::memcpy(a.info.next_corner, a.path[a.corner].p, sizeof(float) * 3);
    if (a.corner == last && dxz(a.path[last].p) <= std::max(a.p.stopping_distance, 0.02f)) {
      a.info.state = AgentState::Arrived;
      a.path.clear();
      a.info.remaining = 0;
      continue;
    }
    const float* tc = a.path[a.corner].p;
    const V2 d = norm(V2{tc[0] - pos[0], tc[2] - pos[2]});
    float speed = a.p.max_speed;
    if (a.p.slow_radius > 0) speed *= std::min(1.f, std::max(0.12f, rem / a.p.slow_radius));
    pr.v[0] = d.x * speed; pr.v[1] = d.y * speed; pr.speed = speed; pr.moving = true;
    // pushed far off the path (or wedged): plan again
    if (a.plan_timer > 1.5f) {
      const float* p0 = a.path[a.corner - 1].p;
      const float sx = tc[0] - p0[0], sz = tc[2] - p0[2];
      const float l2 = sx * sx + sz * sz;
      float t = l2 > 1e-6f ? ((pos[0] - p0[0]) * sx + (pos[2] - p0[2]) * sz) / l2 : 0.f;
      t = std::min(1.f, std::max(0.f, t));
      const float ex = p0[0] + sx * t - pos[0], ez = p0[2] + sz * t - pos[2];
      if (ex * ex + ez * ez > 2.25f) { a.want_plan = true; a.plan_timer = 0; }
    }
  }

  // neighbour search grid
  float cell = 1.f;
  for (uint32_t id : order_) cell = std::max(cell, agents_[id].p.neighbor_dist);
  std::unordered_map<int64_t, std::vector<uint32_t>> grid;   // cell -> indices into order_
  auto key = [&](int cx, int cz) { return (int64_t(cx) << 32) ^ int64_t(uint32_t(cz)); };
  for (size_t i = 0; i < order_.size(); ++i) {
    const Agent& a = agents_[order_[i]];
    if (a.info.state == AgentState::Lost) continue;
    grid[key(int(std::floor(a.info.position[0] / cell)), int(std::floor(a.info.position[2] / cell)))].push_back(uint32_t(i));
  }

  // pass 2: avoidance -> new velocities
  std::vector<std::array<float, 2>> newv(order_.size());
  std::vector<OrcaNeighbor> nbs;
  std::vector<std::pair<float, uint32_t>> cand;
  for (size_t i = 0; i < order_.size(); ++i) {
    Agent& a = agents_[order_[i]];
    newv[i] = {a.vel[0], a.vel[1]};
    if (a.info.state == AgentState::Lost) continue;
    if (!pref[i].moving) {   // standing agents slow to a stop
      newv[i] = {0.f, 0.f};
      if (a.info.state == AgentState::OffMesh) newv[i] = {a.vel[0], a.vel[1]};
      continue;
    }
    float target[2] = {pref[i].v[0], pref[i].v[1]};
    if (a.p.avoid) {
      cand.clear();
      const int cx = int(std::floor(a.info.position[0] / cell)), cz = int(std::floor(a.info.position[2] / cell));
      for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
          auto it = grid.find(key(cx + dx, cz + dz));
          if (it == grid.end()) continue;
          for (uint32_t j : it->second) {
            if (j == i) continue;
            const Agent& o = agents_[order_[j]];
            const float ddx = o.info.position[0] - a.info.position[0], ddz = o.info.position[2] - a.info.position[2];
            const float d = std::sqrt(ddx * ddx + ddz * ddz) - a.p.radius - o.p.radius;
            if (d > a.p.neighbor_dist) continue;
            if (std::fabs(o.info.position[1] - a.info.position[1]) > std::max(a.p.height, o.p.height)) continue;
            cand.push_back({d, j});
          }
        }
      std::sort(cand.begin(), cand.end());
      if (cand.size() > a.p.max_neighbors) cand.resize(a.p.max_neighbors);
      nbs.clear();
      for (auto& c : cand) {
        const Agent& o = agents_[order_[c.second]];
        OrcaNeighbor n;
        n.pos[0] = o.info.position[0]; n.pos[1] = o.info.position[2];
        n.vel[0] = o.vel[0]; n.vel[1] = o.vel[1];
        n.radius = o.p.radius;
        const bool o_moves = pref[c.second].moving && o.p.avoid;
        n.share = o_moves ? o.p.priority / (a.p.priority + o.p.priority) : 1.f;
        if (!o_moves) { n.vel[0] = n.vel[1] = 0; }
        nbs.push_back(n);
      }
      const float p2[2] = {a.info.position[0], a.info.position[2]};
      orca_velocity(p2, a.vel, a.p.radius, pref[i].v, a.p.max_speed, nbs.data(), nbs.size(), a.p.time_horizon, dt, target);
    }
    // limited acceleration
    float dvx = target[0] - a.vel[0], dvz = target[1] - a.vel[1];
    const float dl = std::sqrt(dvx * dvx + dvz * dvz), maxd = a.p.max_accel * dt;
    if (dl > maxd && dl > 1e-9f) { dvx *= maxd / dl; dvz *= maxd / dl; }
    newv[i] = {a.vel[0] + dvx, a.vel[1] + dvz};
  }

  // pass 3: move
  for (size_t i = 0; i < order_.size(); ++i) {
    Agent& a = agents_[order_[i]];
    float* pos = a.info.position;
    if (a.info.state == AgentState::Lost) continue;
    if (a.info.state == AgentState::OffMesh) {
      const float dur = std::max(0.15f, a.link_len / std::max(a.p.max_speed, 0.1f));
      a.link_t += dt;
      const float t = std::min(1.f, a.link_t / dur);
      for (int k = 0; k < 3; ++k) pos[k] = a.link_from[k] + (a.link_to[k] - a.link_from[k]) * t;
      pos[1] += std::sin(t * 3.14159265f) * std::min(1.f, a.link_len * 0.15f);
      a.info.velocity[0] = (a.link_to[0] - a.link_from[0]) / dur; a.info.velocity[1] = 0; a.info.velocity[2] = (a.link_to[2] - a.link_from[2]) / dur;
      if (t >= 1.f) {
        std::memcpy(pos, a.link_to, sizeof(float) * 3);
        a.info.poly = a.link_poly;
        if (!mesh_->valid_ref(a.info.poly)) { a.info.state = AgentState::Moving; resolve_poly(a); a.want_plan = true; }
        a.corner += 2;
        a.info.state = a.corner >= a.path.size() ? AgentState::Arrived : AgentState::Moving;
        if (a.corner >= a.path.size()) a.corner = a.path.empty() ? 1 : a.path.size() - 1;
        a.vel[0] = a.vel[1] = 0;
        a.plan_revision = rev;
      }
      continue;
    }
    a.vel[0] = newv[i][0]; a.vel[1] = newv[i][1];
    if (a.vel[0] == 0.f && a.vel[1] == 0.f) { a.info.velocity[0] = a.info.velocity[1] = a.info.velocity[2] = 0; continue; }
    const float to[3] = {pos[0] + a.vel[0] * dt, pos[1], pos[2] + a.vel[1] * dt};
    float out[3];
    const PolyRef nr = mesh_->move_along_surface(a.info.poly, pos, to, a.p.filter, out);
    if (!nr) continue;
    const float mx = out[0] - pos[0], mz = out[2] - pos[2];
    a.info.velocity[0] = mx / dt; a.info.velocity[1] = (out[1] - pos[1]) / dt; a.info.velocity[2] = mz / dt;
    a.vel[0] = mx / dt; a.vel[1] = mz / dt;   // blocked motion loses its speed
    std::memcpy(pos, out, sizeof(float) * 3);
    a.info.poly = nr;
    // stuck: moving state but no progress for a while
    if (a.info.state == AgentState::Moving && pref[i].moving) {
      if (std::sqrt(mx * mx + mz * mz) < 0.02f * dt * 60.f * 0.1f) a.plan_timer += dt; else if (a.plan_timer > 0.f) a.plan_timer = std::max(0.f, a.plan_timer - dt);
    }
  }
}

}  // namespace ignis::nav
