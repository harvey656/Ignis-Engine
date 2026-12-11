#include "editor/ai_gizmos.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ignis::editor {

namespace {
void circle(const float c[3], float r, LineSink& out, const float col[4], float w) {
  float prev[3] = {c[0] + r, c[1], c[2]};
  for (int i = 1; i <= 32; ++i) {
    const float a = 6.2831853f * float(i) / 32.f;
    const float cur[3] = {c[0] + r * std::cos(a), c[1], c[2] + r * std::sin(a)};
    out.line(prev, cur, col, w);
    std::memcpy(prev, cur, sizeof prev);
  }
}
void cross(const float p[3], float s, LineSink& out, const float col[4], float w) {
  const float a0[3] = {p[0] - s, p[1], p[2]}, a1[3] = {p[0] + s, p[1], p[2]}, b0[3] = {p[0], p[1], p[2] - s}, b1[3] = {p[0], p[1], p[2] + s}, c0[3] = {p[0], p[1] - s, p[2]}, c1[3] = {p[0], p[1] + s, p[2]};
  out.line(a0, a1, col, w); out.line(b0, b1, col, w); out.line(c0, c1, col, w);
}
}  // namespace

void draw_ai(const Document& d, uint64_t uid, LineSink& out, bool selected) {
  World& w = const_cast<World&>(d.world);
  const Entity e = d.find(uid);
  if (!e.valid()) return;
  const WorldMatrix* wm = w.get<WorldMatrix>(e);
  if (!wm) return;
  const float pos[3] = {wm->m.m[12], wm->m.m[13], wm->m.m[14]};
  if (const ai::AIPerception* p = w.get<ai::AIPerception>(e)) {
    float fx = -wm->m.m[8], fz = -wm->m.m[10];
    const float fl = std::sqrt(fx * fx + fz * fz);
    if (fl > 1e-6f) { fx /= fl; fz /= fl; } else { fx = 0; fz = -1; }
    const float eye[3] = {pos[0], pos[1] + p->eye_height, pos[2]};
    const float sight[4] = {1.f, 0.85f, 0.2f, selected ? 0.95f : 0.5f};
    const float half = std::min(std::max(p->sight_angle, 0.f), 360.f) * 0.5f * 3.14159265f / 180.f;
    const float base = std::atan2(fz, fx);
    if (p->sight_range > 0) {
      if (half >= 3.1415f) circle(eye, p->sight_range, out, sight, 1.5f);
      else {
        const int steps = std::max(4, int(half * 2 / 0.12f));
        float prev[3];
        for (int i = 0; i <= steps; ++i) {
          const float a = base - half + 2 * half * float(i) / float(steps);
          const float cur[3] = {eye[0] + p->sight_range * std::cos(a), eye[1], eye[2] + p->sight_range * std::sin(a)};
          if (i == 0 || i == steps) out.line(eye, cur, sight, 1.5f);
          if (i > 0) out.line(prev, cur, sight, 1.5f);
          std::memcpy(prev, cur, sizeof prev);
        }
      }
    }
    const float near_col[4] = {1.f, 0.5f, 0.2f, selected ? 0.9f : 0.45f};
    if (p->near_range > 0) circle(eye, p->near_range, out, near_col, 1.2f);
    if (selected && p->hearing_range > 0) {
      const float hear[4] = {0.35f, 0.7f, 1.f, 0.55f};
      circle(pos, p->hearing_range, out, hear, 1.f);
    }
    if (p->target.valid() && w.alive(p->target)) {
      const float seen[4] = {0.3f, 1.f, 0.4f, 0.95f}, mem[4] = {1.f, 0.55f, 0.15f, 0.9f};
      out.line(eye, p->last_seen, p->visible ? seen : mem, 2.f);
      cross(p->last_seen, 0.4f, out, p->visible ? seen : mem, 2.f);
    }
    if (p->since_heard >= 0) {
      const float hc[4] = {0.35f, 0.7f, 1.f, 0.95f};
      cross(p->last_heard, 0.35f, out, hc, 2.f);
    }
  }
  if (const ai::AITarget* t = w.get<ai::AITarget>(e)) {
    if (t->noise > 0 && (selected || true)) {
      const float noise[4] = {0.35f, 0.7f, 1.f, selected ? 0.8f : 0.3f};
      circle(pos, t->noise, out, noise, 1.f);
    }
  }
}

std::string ai_node_label(const ai::Tree& tree, uint32_t id) {
  if (id >= tree.nodes.size()) return {};
  const ai::Node& n = tree.nodes[id];
  std::string s = ai::kind_name(n.kind);
  char b[64];
  switch (n.kind) {
    case ai::Kind::Action: s += " " + n.action; break;
    case ai::Kind::Wait: std::snprintf(b, sizeof b, " %gs", n.seconds); s += b; break;
    case ai::Kind::Cooldown: case ai::Kind::Timeout: std::snprintf(b, sizeof b, " %gs", n.seconds); s += b; break;
    case ai::Kind::Repeat: case ai::Kind::Retry: if (n.count > 0) { std::snprintf(b, sizeof b, " x%d", n.count); s += b; } else s += " forever"; break;
    case ai::Kind::Condition: case ai::Kind::If: if (!n.checks.empty()) s += " " + n.checks[0].key + (n.checks.size() > 1 ? " ..." : ""); break;
    case ai::Kind::Set: s += " " + n.key; break;
    case ai::Kind::Parallel: s += n.any ? " (any)" : " (all)"; break;
    case ai::Kind::Sequence: case ai::Kind::Selector: if (n.reactive) s += " (reactive)"; break;
    default: break;
  }
  if (!n.name.empty()) s = n.name + ": " + s;
  return s;
}

}  // namespace ignis::editor
