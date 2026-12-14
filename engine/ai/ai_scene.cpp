#include "ai/ai_scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ignis::ai {

AIComponents register_ai_components(World& world, SceneSchema& schema) {
  AIComponents c{};
#define F(T, name, type) {#name, FieldType::type, uint32_t(offsetof(T, name)), 1}
#define FA(T, name, type, n) {#name, FieldType::type, uint32_t(offsetof(T, name)), n}
#define FS(T, name) {#name, FieldType::String, uint32_t(offsetof(T, name)), uint32_t(sizeof(T::name))}
  c.agent = schema.add<AIAgent>(world, "AIAgent", {FS(AIAgent, file), FS(AIAgent, tree), F(AIAgent, enabled, U32), F(AIAgent, interval, F32), F(AIAgent, seed, U32), F(AIAgent, status, U32), F(AIAgent, ticks, U32)});
  // (`target` is not a scene field: it is an output, and a component with an Entity field starts out zeroed in the editor instead of with its defaults)
  c.perception = schema.add<AIPerception>(world, "AIPerception",
      {F(AIPerception, sight_range, F32), F(AIPerception, sight_angle, F32), F(AIPerception, eye_height, F32), F(AIPerception, near_range, F32), F(AIPerception, hearing_range, F32),
       F(AIPerception, memory, F32), F(AIPerception, hear_hold, F32), F(AIPerception, interval, F32), F(AIPerception, target_mask, U32), F(AIPerception, occluder_mask, U32),
       F(AIPerception, visible, U32), F(AIPerception, heard, U32), FA(AIPerception, last_seen, F32, 3), FA(AIPerception, last_heard, F32, 3),
       F(AIPerception, since_seen, F32), F(AIPerception, since_heard, F32), F(AIPerception, distance, F32)});
  c.target = schema.add<AITarget>(world, "AITarget", {F(AITarget, team, U32), F(AITarget, visibility, F32), F(AITarget, noise, F32), F(AITarget, height, F32)});
#undef F
#undef FA
#undef FS
  return c;
}

namespace {

constexpr uint64_t kNoSource = ~0ull;   // (entity key 0 is a real entity)

void world_pos(World& w, Entity e, float out[3]) {
  if (const WorldMatrix* wm = w.get<WorldMatrix>(e)) { out[0] = wm->m.m[12]; out[1] = wm->m.m[13]; out[2] = wm->m.m[14]; return; }
  if (const Transform* t = w.get<Transform>(e)) { std::memcpy(out, t->position, sizeof(float) * 3); return; }
  out[0] = out[1] = out[2] = 0;
}
// The entity's -Z axis in world space, flattened to xz and normalised (0, 0, -1 when degenerate).
void forward_xz(World& w, Entity e, float out[2]) {
  float fx = 0, fz = -1;
  if (const WorldMatrix* wm = w.get<WorldMatrix>(e)) { fx = -wm->m.m[8]; fz = -wm->m.m[10]; }
  else if (const Transform* t = w.get<Transform>(e)) {
    const float* q = t->rotation;   // rotate (0, 0, -1) by q
    fx = -2.f * (q[0] * q[2] + q[3] * q[1]);
    fz = -(1.f - 2.f * (q[0] * q[0] + q[1] * q[1]));
  }
  const float l = std::sqrt(fx * fx + fz * fz);
  if (l < 1e-6f) { out[0] = 0; out[1] = -1; return; }
  out[0] = fx / l; out[1] = fz / l;
}
float dist3(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }
float dist_xz(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }

}  // namespace

AISystem::AISystem(const AIComponents& c) : comp_(c) { install_actions(); }

void AISystem::note(const std::string& s) {
  log.push_back(s);
  if (log.size() > 256) log.erase(log.begin(), log.begin() + 64);
}

AISystem::Doc* AISystem::doc_for(const std::string& path) {
  auto it = docs_.find(path);
  if (it != docs_.end() && (it->second.tried || it->second.doc.names().size())) return &it->second;
  if (it == docs_.end()) it = docs_.emplace(path, Doc()).first;
  it->second.tried = true;
  if (path.empty()) return &it->second;
  std::string err;
  if (!load_document(path, &err)) note(err);
  return &docs_[path];
}
bool AISystem::load_document(const std::string& path, std::string* error) {
  Doc& d = docs_[path];
  d.tried = true;
  std::string err;
  Document next;
  bool ok = false;
  if (!base_dir_.empty()) ok = next.load_file(base_dir_ + "/" + path, &err);
  if (!ok) { std::string e2; ok = next.load_file(path, &e2); if (!ok && base_dir_.empty()) err = e2; }
  if (!ok) { d.error = err; if (error) *error = "AI document '" + path + "': " + err; return false; }
  d.doc = std::move(next);
  d.error.clear();
  ++d.generation;
  return true;
}
void AISystem::set_document(const std::string& path, Document doc) {
  Doc& d = docs_[path];
  d.doc = std::move(doc);
  d.tried = true;
  ++d.generation;
}
Document* AISystem::document(const std::string& path) { auto it = docs_.find(path); return it == docs_.end() ? nullptr : &it->second.doc; }
Blackboard* AISystem::blackboard(Entity e) { auto it = rt_.find(key_of(e)); return it == rt_.end() ? nullptr : &it->second.bb; }
const Runner* AISystem::runner(Entity e) const { auto it = rt_.find(key_of(e)); return it == rt_.end() ? nullptr : &it->second.runner; }
void AISystem::forget() { rt_.clear(); sounds_.clear(); time_ = 0; }
void AISystem::emit_sound(const float pos[3], float loudness, Entity source) {
  Sound s{{pos[0], pos[1], pos[2]}, loudness, source.valid() ? key_of(source) : kNoSource, time_ + 1e-6};
  sounds_.push_back(s);
  if (sounds_.size() > 512) sounds_.erase(sounds_.begin(), sounds_.begin() + 128);
}

// ---------------------------------------------------------------------------------------------- perception

void AISystem::perceive(World& world, Entity e, AIPerception& p, AgentRt& rt, float dt) {
  float eye[3];
  world_pos(world, e, eye);
  float fwd[2];
  forward_xz(world, e, fwd);
  eye[1] += p.eye_height;
  const float cos_half = std::cos(std::min(std::max(p.sight_angle, 0.f), 360.f) * 0.5f * 3.14159265f / 180.f);

  // sight: the nearest visible target
  Entity best;
  float best_d = 1e30f, best_pos[3] = {0, 0, 0};
  world.each<AITarget>([&](Entity t, AITarget& tg) {
    if (t == e || !(tg.team & p.target_mask)) return;
    float tp[3];
    world_pos(world, t, tp);
    float aim[3] = {tp[0], tp[1] + tg.height, tp[2]};
    const float d = dist3(eye, aim);
    const float range = p.sight_range * std::max(tg.visibility, 0.f);
    if (d > std::max(range, p.near_range * std::max(tg.visibility, 0.f)) || d >= best_d) return;
    if (d > p.near_range) {                      // inside the near radius the cone does not matter
      const float dx = aim[0] - eye[0], dz = aim[2] - eye[2];
      const float l = std::sqrt(dx * dx + dz * dz);
      if (l > 1e-4f && (dx * fwd[0] + dz * fwd[1]) / l < cos_half) return;
    }
    if (in_.physics && d > 1e-3f) {
      const float dir[3] = {(aim[0] - eye[0]) / d, (aim[1] - eye[1]) / d, (aim[2] - eye[2]) / d};
      RayHit hit;
      if (in_.physics->raycast(world, eye, dir, d, &hit, p.occluder_mask) && hit.entity != t && hit.entity != e && hit.distance < d - 0.05f) return;   // something is in the way
    }
    best = t; best_d = d;
    std::memcpy(best_pos, tp, sizeof(best_pos));
  });
  if (best.valid()) {
    p.target = best;
    p.visible = 1;
    std::memcpy(p.last_seen, best_pos, sizeof(best_pos));
    p.since_seen = 0;
  } else {
    p.visible = 0;
    if (p.since_seen >= 0) {
      p.since_seen += dt;
      if (p.since_seen > p.memory) { p.since_seen = -1; p.target = Entity{}; }   // forgotten
    }
    if (p.target.valid() && !world.alive(p.target)) { p.target = Entity{}; p.since_seen = -1; }
  }
  p.distance = p.target.valid() ? dist3(eye, p.last_seen) : 0.f;

  // hearing: queued sounds plus the constant noise of targets
  const uint64_t self = key_of(e);
  bool heard_now = false;
  auto hear = [&](const float pos[3], float loud, uint64_t source) {
    if (source == self) return;
    if (dist3(eye, pos) <= std::min(loud, p.hearing_range)) { heard_now = true; std::memcpy(p.last_heard, pos, sizeof(float) * 3); p.since_heard = 0; }
  };
  for (const Sound& s : sounds_) {
    if (s.time <= rt.last_perceive) continue;   // heard by an earlier perception update
    if (s.source != kNoSource) {
      const Entity src = entity_of(s.source);
      if (world.alive(src)) if (const AITarget* tg = world.get<AITarget>(src)) if (!(tg->team & p.target_mask)) continue;
    }
    hear(s.pos, s.loudness, s.source);
  }
  world.each<AITarget>([&](Entity t, AITarget& tg) {
    if (tg.noise <= 0 || t == e || !(tg.team & p.target_mask)) return;
    float tp[3];
    world_pos(world, t, tp);
    hear(tp, tg.noise, key_of(t));
  });
  if (!heard_now && p.since_heard >= 0) {
    p.since_heard += dt;
    if (p.since_heard > p.hear_hold) p.since_heard = -1;
  }
  p.heard = p.since_heard >= 0 ? 1 : 0;
  rt.last_perceive = time_;
}

// ---------------------------------------------------------------------------------------------- update

void AISystem::update(World& world, float dt, const AIInputs& in) {
  world_ = &world;
  in_ = in;
  ++frame_;
  time_ += dt;
  // perception first, so agents see this frame's positions
  struct Todo { Entity e; };
  std::vector<Entity> agents;
  world.each<AIAgent, Transform>([&](Entity e, AIAgent& a, Transform&) { if (a.enabled) agents.push_back(e); });

  for (Entity e : agents) {
    AIAgent* a = world.get<AIAgent>(e);
    if (!a) continue;
    AgentRt& rt = rt_[key_of(e)];
    rt.seen = frame_;
    // (re)bind the tree when the name, the file or the document changed
    Doc* d = doc_for(a->file);
    const std::string tree_name = a->tree;
    if (!rt.tree || rt.tree_name != tree_name || rt.file != a->file || rt.doc_generation != d->generation) {
      rt.tree = d->doc.find(tree_name);
      rt.tree_name = tree_name; rt.file = a->file; rt.doc_generation = d->generation;
      rt.runner.set_tree(rt.tree, a->seed ? a->seed : 0x9E3779B9u ^ e.index * 2654435761u);
      rt.bb.clear();
      if (rt.tree) for (const auto& kv : rt.tree->defaults.all()) rt.bb.set(kv.first, kv.second);
      else if (!tree_name.empty()) note("AIAgent: no tree '" + tree_name + "' in '" + a->file + "'");
    }
    float pos[3];
    world_pos(world, e, pos);
    rt.bb.set_entity("self", key_of(e));
    rt.bb.set_vec3("self_pos", pos);
    rt.bb.set_number("time", time_);

    if (AIPerception* p = world.get<AIPerception>(e)) {
      rt.perception_acc += dt;
      if (rt.perception_acc >= p->interval) {
        perceive(world, e, *p, rt, rt.perception_acc);
        rt.perception_acc = 0;
      }
      rt.bb.set_bool("visible", p->visible != 0);
      if (p->target.valid()) {
        rt.bb.set_bool("has_target", true);
        rt.bb.set_entity("target", key_of(p->target));
        rt.bb.set_vec3("target_pos", p->last_seen);
        rt.bb.set_number("target_dist", p->distance);
        rt.bb.set_number("since_seen", p->since_seen);
      } else {
        rt.bb.set_bool("has_target", false);
        rt.bb.erase("target"); rt.bb.erase("target_pos"); rt.bb.erase("target_dist"); rt.bb.erase("since_seen");
      }
      rt.bb.set_bool("heard", p->since_heard >= 0);
      if (p->since_heard >= 0) rt.bb.set_vec3("heard_pos", p->last_heard); else rt.bb.erase("heard_pos");
    }
    if (const nav::NavAgent* na = world.get<nav::NavAgent>(e)) { rt.bb.set_number("nav_state", na->state); rt.bb.set_number("nav_remaining", na->remaining); }
  }
  sounds_.erase(std::remove_if(sounds_.begin(), sounds_.end(), [&](const Sound& s) { return s.time < time_ - 1.0; }), sounds_.end());   // every perception interval is shorter than this

  // trees
  for (Entity e : agents) {
    AIAgent* a = world.get<AIAgent>(e);
    auto it = rt_.find(key_of(e));
    if (!a || it == rt_.end()) continue;
    AgentRt& rt = it->second;
    rt.acc += dt;
    if (a->interval > 0 && rt.acc < a->interval) continue;
    if (rt.tree) {
      TickContext tc;
      tc.bb = &rt.bb; tc.actions = &actions_; tc.agent = key_of(e); tc.dt = rt.acc; tc.time = time_;
      a->status = uint32_t(rt.runner.tick(tc));
      ++a->ticks;
    }
    rt.acc = 0;
  }
  // agents that disappeared
  for (auto it = rt_.begin(); it != rt_.end();) {
    if (it->second.seen != frame_) it = rt_.erase(it); else ++it;
  }
  for (const std::string& m : actions_.missing) {
    static std::set<std::string> told;
    if (told.insert(m).second) note("AI action '" + m + "' is not registered");
  }
}

// ---------------------------------------------------------------------------------------------- built-in actions

void AISystem::install_actions() {
  // resolves the point an action refers to: "to": [x,y,z], or "key": a vec3 / entity blackboard value
  auto point = [this](ActionCall& c, float out[3]) -> bool {
    if (const json::Value* to = c.args.find("to")) {
      if (!to->is_array() || to->as_array().size() != 3) return false;
      for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(to->as_array()[i].as_number());
      return true;
    }
    const json::Value* k = c.args.find("key");
    if (!k || !k->is_string()) return false;
    const Value* v = c.bb.get(k->as_string());
    if (!v) return false;
    if (v->type == Value::Type::Vec3) { std::memcpy(out, v->v, sizeof(float) * 3); return true; }
    if (v->type == Value::Type::Entity && world_) { const Entity t = entity_of(v->entity); if (world_->alive(t)) { world_pos(*world_, t, out); return true; } }
    return false;
  };
  auto arg_num = [](const ActionCall& c, const char* k, double def) { const json::Value* v = c.args.find(k); return v && v->is_number() ? v->as_number() : def; };

  actions_.add("move_to", [this, point, arg_num](ActionCall& c) {
    if (!world_) return Status::Failure;
    const Entity e = entity_of(c.agent);
    nav::NavAgent* na = world_->get<nav::NavAgent>(e);
    if (!na) return Status::Failure;
    if (c.phase == Phase::Abort) { na->move = 0; return Status::Failure; }
    float dest[3];
    if (!point(c, dest)) { na->move = 0; return Status::Failure; }
    const float range = static_cast<float>(arg_num(c, "range", 0));
    float me[3];
    world_pos(*world_, e, me);
    if (range > 0 && dist_xz(me, dest) <= range) { na->move = 0; return Status::Success; }
    const bool moved = std::fabs(na->destination[0] - dest[0]) > 0.25f || std::fabs(na->destination[1] - dest[1]) > 0.25f || std::fabs(na->destination[2] - dest[2]) > 0.25f;
    if (c.first || !na->move || moved) { std::memcpy(na->destination, dest, sizeof(dest)); na->move = 1; }
    if (c.first || moved) return Status::Running;     // the nav state still describes the previous trip
    switch (na->state) {
      case 2: na->move = 0; return Status::Success;
      case 3: case 5: na->move = 0; return Status::Failure;
      default: return Status::Running;
    }
  });
  actions_.add("stop", [this](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort) return Status::Failure;
    if (nav::NavAgent* na = world_->get<nav::NavAgent>(entity_of(c.agent))) na->move = 0;
    return Status::Success;
  });
  actions_.add("set_speed", [this, arg_num](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort) return Status::Failure;
    nav::NavAgent* na = world_->get<nav::NavAgent>(entity_of(c.agent));
    if (!na) return Status::Failure;
    na->speed = static_cast<float>(arg_num(c, "value", na->speed));
    return Status::Success;
  });
  actions_.add("face", [this, point, arg_num](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort) return Status::Failure;
    const Entity e = entity_of(c.agent);
    Transform* t = world_->get<Transform>(e);
    float to[3], me[3];
    if (!t || !point(c, to)) return Status::Failure;
    world_pos(*world_, e, me);
    const float dx = to[0] - me[0], dz = to[2] - me[2];
    if (dx * dx + dz * dz < 1e-6f) return Status::Success;
    const float want = std::atan2(-dx, -dz);
    float cur = 2.f * std::atan2(t->rotation[1], t->rotation[3]);
    float diff = want - cur;
    while (diff > 3.14159265f) diff -= 6.2831853f;
    while (diff < -3.14159265f) diff += 6.2831853f;
    const float tol = static_cast<float>(arg_num(c, "tolerance", 5)) * 3.14159265f / 180.f;
    if (std::fabs(diff) <= tol) return Status::Success;
    const float step = static_cast<float>(arg_num(c, "speed", 360)) * 3.14159265f / 180.f * c.dt;
    cur += std::max(-step, std::min(step, diff));
    t->rotation[0] = 0; t->rotation[1] = std::sin(cur * 0.5f); t->rotation[2] = 0; t->rotation[3] = std::cos(cur * 0.5f);
    return std::fabs(diff) <= step ? Status::Success : Status::Running;
  });
  actions_.add("pick_point", [this, point, arg_num](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort || !in_.nav || !in_.nav->ready()) return Status::Failure;
    const json::Value* kv = c.args.find("key");
    if (!kv || !kv->is_string()) return Status::Failure;
    float centre[3];
    world_pos(*world_, entity_of(c.agent), centre);
    if (const json::Value* around = c.args.find("around")) {
      if (around->is_string() && around->as_string() != "self") {
        const Value* v = c.bb.get(around->as_string());
        if (v && v->type == Value::Type::Vec3) std::memcpy(centre, v->v, sizeof(centre));
      }
    }
    (void)point;
    uint32_t rng = (uint32_t(c.agent * 2654435761u) ^ uint32_t(time_ * 1000.0) ^ (frame_ * 97u)) | 1u;
    nav::PolyRef ref; float out[3];
    if (!in_.nav->mesh.random_point(centre, static_cast<float>(arg_num(c, "radius", 10)), &rng, in_.nav->default_filter(), &ref, out)) return Status::Failure;
    c.bb.set_vec3(kv->as_string(), out);
    return Status::Success;
  });
  actions_.add("patrol_next", [this](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort) return Status::Failure;
    const json::Value* pv = c.args.find("prefix");
    const json::Value* kv = c.args.find("key");
    if (!pv || !pv->is_string() || !kv || !kv->is_string()) return Status::Failure;
    std::vector<std::pair<std::string, Entity>> pts;
    world_->each<Name>([&](Entity e, Name& n) { if (std::strncmp(n.text, pv->as_string().c_str(), pv->as_string().size()) == 0) pts.push_back({n.text, e}); });
    if (pts.empty()) return Status::Failure;
    std::sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const std::string idx_key = kv->as_string() + "_index";
    const double prev = c.bb.number(idx_key, -1);
    const size_t next = static_cast<size_t>(prev + 1) % pts.size();
    c.bb.set_number(idx_key, double(next));
    float p[3];
    world_pos(*world_, pts[next].second, p);
    c.bb.set_vec3(kv->as_string(), p);
    return Status::Success;
  });
  actions_.add("emit_sound", [this, arg_num](ActionCall& c) {
    if (!world_ || c.phase == Phase::Abort) return Status::Failure;
    const Entity e = entity_of(c.agent);
    float p[3];
    world_pos(*world_, e, p);
    emit_sound(p, static_cast<float>(arg_num(c, "loudness", 10)), e);
    return Status::Success;
  });
  actions_.add("log", [this](ActionCall& c) {
    if (c.phase == Phase::Abort) return Status::Failure;
    const json::Value* t = c.args.find("text");
    note(t && t->is_string() ? t->as_string() : "");
    return Status::Success;
  });
}

}  // namespace ignis::ai
