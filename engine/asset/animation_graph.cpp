#include "asset/animation_graph.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "scene/json.h"

namespace ignis {

Rig make_rig(const gltf::Asset& asset, const std::vector<Entity>& nodes) {
  Rig r;
  r.nodes = nodes;
  r.rest.resize(asset.nodes.size());
  for (size_t i = 0; i < asset.nodes.size(); ++i) {
    const gltf::Node& n = asset.nodes[i];
    Transform t;
    if (n.has_matrix) {
      Mat4 m;
      std::copy(n.local, n.local + 16, m.m);
      t = decompose(m);
    } else {
      std::copy(n.translation, n.translation + 3, t.position);
      std::copy(n.rotation, n.rotation + 4, t.rotation);
      std::copy(n.scale, n.scale + 3, t.scale);
    }
    r.rest[i] = t;
  }
  return r;
}

// ---- PoseBlender ------------------------------------------------------------------------------------------------------

PoseBlender::PoseBlender(size_t node_count) : acc_(node_count) {}

void PoseBlender::add(const gltf::Animation& clip, float time, float weight) {
  if (!(weight > 0.f)) return;
  for (const gltf::AnimChannel& ch : clip.channels) {
    if (ch.node < 0 || size_t(ch.node) >= acc_.size() || ch.sampler < 0 || size_t(ch.sampler) >= clip.samplers.size()) continue;
    if (ch.path == gltf::AnimPath::Weights) continue;  // morph weights are not blended by the graph (play the clip with an Animator)
    Acc& a = acc_[size_t(ch.node)];
    float v[4];
    sample_animation(clip.samplers[size_t(ch.sampler)], time, v);
    switch (ch.path) {
      case gltf::AnimPath::Translation:
        for (int i = 0; i < 3; ++i) a.t[i] += weight * v[i];
        a.tw += weight;
        break;
      case gltf::AnimPath::Scale:
        for (int i = 0; i < 3; ++i) a.s[i] += weight * v[i];
        a.sw += weight;
        break;
      case gltf::AnimPath::Weights: break;
      case gltf::AnimPath::Rotation: {
        // q and -q are the same rotation: flip into the hemisphere of what has accumulated so far
        const float d = a.r[0] * v[0] + a.r[1] * v[1] + a.r[2] * v[2] + a.r[3] * v[3];
        const float sgn = d < 0.f ? -1.f : 1.f;
        for (int i = 0; i < 4; ++i) a.r[i] += weight * sgn * v[i];
        a.rw += weight;
        break;
      }
    }
  }
}

void PoseBlender::resolve(std::vector<Transform>* pose, std::vector<uint8_t>* mask) const {
  pose->assign(acc_.size(), Transform{});
  mask->assign(acc_.size(), 0);
  for (size_t i = 0; i < acc_.size(); ++i) {
    const Acc& a = acc_[i];
    Transform& t = (*pose)[i];
    uint8_t m = 0;
    if (a.tw > 0.f) { for (int k = 0; k < 3; ++k) t.position[k] = a.t[k] / a.tw; m |= kPoseTranslation; }
    if (a.sw > 0.f) { for (int k = 0; k < 3; ++k) t.scale[k] = a.s[k] / a.sw; m |= kPoseScale; }
    if (a.rw > 0.f) {
      const float n = std::sqrt(a.r[0] * a.r[0] + a.r[1] * a.r[1] + a.r[2] * a.r[2] + a.r[3] * a.r[3]);
      if (n > 1e-8f) for (int k = 0; k < 4; ++k) t.rotation[k] = a.r[k] / n;
      m |= kPoseRotation;
    }
    (*mask)[i] = m;
  }
}

void PoseBlender::apply(World& world, const Rig& rig) const {
  std::vector<Transform> pose;
  std::vector<uint8_t> mask;
  resolve(&pose, &mask);
  for (size_t i = 0; i < pose.size() && i < rig.nodes.size(); ++i) {
    if (!mask[i] || !rig.nodes[i].valid() || !world.alive(rig.nodes[i])) continue;
    Transform* tr = world.get<Transform>(rig.nodes[i]);
    if (!tr) continue;
    if (mask[i] & kPoseTranslation) std::copy(pose[i].position, pose[i].position + 3, tr->position);
    if (mask[i] & kPoseRotation) std::copy(pose[i].rotation, pose[i].rotation + 4, tr->rotation);
    if (mask[i] & kPoseScale) std::copy(pose[i].scale, pose[i].scale + 3, tr->scale);
  }
}

// ---- AnimationController ----------------------------------------------------------------------------------------------

AnimationController::AnimationController(Rig rig, std::vector<std::shared_ptr<const gltf::Animation>> clips) : rig_(std::move(rig)), clips_(std::move(clips)) {}

int AnimationController::add_state(const std::string& name, int clip, bool loop, float speed) {
  AnimState s;
  s.name = name;
  s.clip = clip;
  s.loop = loop;
  s.speed = speed;
  states_.push_back(std::move(s));
  return int(states_.size()) - 1;
}

std::vector<float> blend_tree_weights(int dims, const std::vector<BlendPoint>& pts, const float x[2]) {
  std::vector<float> w(pts.size(), 0.f);
  if (pts.empty()) return w;
  if (pts.size() == 1) { w[0] = 1.f; return w; }
  if (dims <= 1) {
    // the two points around x along the parameter axis (points need not be sorted)
    int lo = -1, hi = -1;
    for (size_t i = 0; i < pts.size(); ++i) {
      if (pts[i].pos[0] <= x[0] && (lo < 0 || pts[i].pos[0] > pts[size_t(lo)].pos[0])) lo = int(i);
      if (pts[i].pos[0] >= x[0] && (hi < 0 || pts[i].pos[0] < pts[size_t(hi)].pos[0])) hi = int(i);
    }
    if (lo < 0) { w[size_t(hi)] = 1.f; return w; }       // below every point
    if (hi < 0) { w[size_t(lo)] = 1.f; return w; }       // above every point
    const float a = pts[size_t(lo)].pos[0], b = pts[size_t(hi)].pos[0];
    if (lo == hi || b - a < 1e-9f) { w[size_t(lo)] = 1.f; return w; }
    const float t = (x[0] - a) / (b - a);
    w[size_t(lo)] = 1.f - t;
    w[size_t(hi)] = t;
    return w;
  }
  float sum = 0.f;
  for (size_t i = 0; i < pts.size(); ++i) {
    const float dx = x[0] - pts[i].pos[0], dy = x[1] - pts[i].pos[1], d2 = dx * dx + dy * dy;
    if (d2 < 1e-10f) { std::fill(w.begin(), w.end(), 0.f); w[i] = 1.f; return w; }   // on a point: only that clip
    w[i] = 1.f / (d2 * d2);   // inverse distance to the fourth power: points far away barely count
    sum += w[i];
  }
  for (float& v : w) v /= sum;
  return w;
}

int AnimationController::add_blend_state(const std::string& name, int dims, const std::string& px, const std::string& py, std::vector<BlendPoint> points, bool loop, float speed) {
  if (points.empty() || dims < 1 || dims > 2) return -1;
  for (const BlendPoint& p : points) if (p.clip < 0 || size_t(p.clip) >= clips_.size()) return -1;
  AnimState s;
  s.name = name;
  s.loop = loop;
  s.speed = speed;
  s.blend_dims = dims;
  s.blend_param[0] = px;
  s.blend_param[1] = py;
  s.blend = std::move(points);
  states_.push_back(std::move(s));
  return int(states_.size()) - 1;
}

void AnimationController::add_transition(AnimTransition t) {
  if (t.to < 0 || size_t(t.to) >= states_.size() || t.from >= int(states_.size())) throw std::runtime_error("animation transition: bad state index");
  transitions_.push_back(std::move(t));
}

int AnimationController::state_index(const std::string& name) const {
  for (size_t i = 0; i < states_.size(); ++i) if (states_[i].name == name) return int(i);
  return -1;
}

int AnimationController::clip_index(const std::string& name) const {
  for (size_t i = 0; i < clips_.size(); ++i) if (clips_[i]->name == name) return int(i);
  return -1;
}

void AnimationController::declare_parameter(const std::string& name, float initial) { params_[name] = initial; }
void AnimationController::set_float(const std::string& name, float v) { params_[name] = v; }
float AnimationController::get_float(const std::string& name) const {
  auto it = params_.find(name);
  return it == params_.end() ? 0.f : it->second;
}

float AnimationController::duration_of(int state) const {
  if (state < 0 || size_t(state) >= states_.size()) return 0.f;
  const AnimState& st = states_[size_t(state)];
  if (st.blend_dims > 0) {   // the weight-averaged clip length, so phase-locked clips of different lengths stay in step
    const float x[2] = {get_float(st.blend_param[0]), st.blend_dims > 1 ? get_float(st.blend_param[1]) : 0.f};
    const std::vector<float> w = blend_tree_weights(st.blend_dims, st.blend, x);
    float d = 0.f;
    for (size_t i = 0; i < w.size(); ++i) d += w[i] * clips_[size_t(st.blend[i].clip)]->duration;
    return d;
  }
  const int c = st.clip;
  return c >= 0 && size_t(c) < clips_.size() ? clips_[size_t(c)]->duration : 0.f;
}

float AnimationController::start_time_of(int state) const { return states_[size_t(state)].blend_dims > 0 ? 1.f : duration_of(state); }   // where a backwards state begins

void AnimationController::advance(int state, float* time, float* elapsed, float dt) const {
  const AnimState& s = states_[size_t(state)];
  const float d = duration_of(state), step = dt * s.speed;
  *elapsed += std::fabs(step);
  if (s.blend_dims > 0) {   // a blend tree keeps its time as a phase in [0, 1], so a changing parameter (and with it the averaged length) cannot make the legs jump
    if (d <= 0.f) { *time = 0.f; return; }
    *time += step / d;
    if (s.loop) { *time = std::fmod(*time, 1.f); if (*time < 0.f) *time += 1.f; }
    else *time = std::min(std::max(*time, 0.f), 1.f);
    return;
  }
  *time += step;
  if (d <= 0.f) { *time = 0.f; return; }
  if (s.loop) { *time = std::fmod(*time, d); if (*time < 0.f) *time += d; }
  else *time = std::min(std::max(*time, 0.f), d);
}

void AnimationController::start(int state) {
  if (state < 0 || size_t(state) >= states_.size()) return;
  current_ = state;
  next_ = -1;
  cur_time_ = states_[size_t(state)].speed < 0.f ? start_time_of(state) : 0.f;
  cur_elapsed_ = 0.f;
  fade_t_ = fade_len_ = 0.f;
}

bool AnimationController::crossfade(int state, float duration) {
  if (state < 0 || size_t(state) >= states_.size()) return false;
  if (current_ < 0 || duration <= 0.f) { start(state); return true; }
  if (next_ >= 0) {  // finish the fade in progress: the target becomes the source
    current_ = next_;
    cur_time_ = next_time_;
    cur_elapsed_ = next_elapsed_;
  }
  if (state == current_) { next_ = -1; return true; }
  next_ = state;
  next_time_ = states_[size_t(state)].speed < 0.f ? start_time_of(state) : 0.f;
  next_elapsed_ = 0.f;
  fade_t_ = 0.f;
  fade_len_ = duration;
  return true;
}

bool AnimationController::conditions_hold(const AnimTransition& t) const {
  for (const AnimCondition& c : t.conditions) {
    const float v = get_float(c.param);
    bool ok = false;
    switch (c.op) {
      case CondOp::Greater: ok = v > c.value; break;
      case CondOp::GreaterEq: ok = v >= c.value; break;
      case CondOp::Less: ok = v < c.value; break;
      case CondOp::LessEq: ok = v <= c.value; break;
      case CondOp::Equal: ok = v == c.value; break;
      case CondOp::NotEqual: ok = v != c.value; break;
      case CondOp::IsTrue: case CondOp::Trigger: ok = v != 0.f; break;
      case CondOp::IsFalse: ok = v == 0.f; break;
    }
    if (!ok) return false;
  }
  return true;
}

void AnimationController::consume_triggers(const AnimTransition& t) {
  for (const AnimCondition& c : t.conditions) if (c.op == CondOp::Trigger) params_[c.param] = 0.f;
}

void AnimationController::update(World& world, float dt) {
  if (!enabled) return;
  if (current_ < 0) { if (states_.empty()) return; start(0); }
  // advance the playing state(s)
  advance(current_, &cur_time_, &cur_elapsed_, dt);
  if (next_ >= 0) {
    advance(next_, &next_time_, &next_elapsed_, dt);
    fade_t_ += dt;
    if (fade_t_ >= fade_len_) {  // fade complete
      current_ = next_;
      cur_time_ = next_time_;
      cur_elapsed_ = next_elapsed_;
      next_ = -1;
      fade_t_ = fade_len_ = 0.f;
    }
  }
  // transitions (only while not fading); the first matching one wins
  if (next_ < 0) {
    for (const AnimTransition& t : transitions_) {
      if (t.from >= 0 && t.from != current_) continue;
      if (t.to == current_) continue;
      if (t.has_exit_time) {
        const float d = duration_of(current_);
        if (d > 0.f ? cur_elapsed_ / d < t.exit_time : false) continue;
      }
      if (!t.has_exit_time && t.conditions.empty() && t.from < 0) continue;  // an unconditional any-state transition would never settle
      if (!conditions_hold(t)) continue;
      consume_triggers(t);
      crossfade(t.to, t.duration);
      break;
    }
  }
  PoseBlender b(rig_.nodes.size());
  evaluate(&b);
  b.apply(world, rig_);
}

void AnimationController::evaluate(PoseBlender* out) const {
  if (current_ < 0) return;
  auto add_state_pose = [&](int state, float time, float weight) {
    const AnimState& st = states_[size_t(state)];
    if (st.blend_dims > 0) {
      const float x[2] = {get_float(st.blend_param[0]), st.blend_dims > 1 ? get_float(st.blend_param[1]) : 0.f};
      const std::vector<float> w = blend_tree_weights(st.blend_dims, st.blend, x);
      const float phase = time;
      for (size_t i = 0; i < w.size(); ++i)
        if (w[i] > 0.f) { const gltf::Animation& c = *clips_[size_t(st.blend[i].clip)]; out->add(c, phase * c.duration, weight * w[i]); }
      return;
    }
    const int c = states_[size_t(state)].clip;
    if (c >= 0 && size_t(c) < clips_.size()) out->add(*clips_[size_t(c)], time, weight);
  };
  const float w = next_ >= 0 ? std::min(std::max(fade_progress(), 0.f), 1.f) : 0.f;
  add_state_pose(current_, cur_time_, 1.f - w);
  if (next_ >= 0) add_state_pose(next_, next_time_, w);
}

// ---- JSON graphs ------------------------------------------------------------------------------------------------------

namespace {
[[noreturn]] void bad(const std::string& m) { throw std::runtime_error("animation graph: " + m); }
const json::Value* opt(const json::Value& o, const char* k) { return o.find(k); }
float num(const json::Value& v, const std::string& ctx) {
  if (!v.is_number()) bad(ctx + " must be a number");
  return float(v.as_number());
}
}  // namespace

void load_animation_graph(AnimationController& ctl, const std::string& text) {
  json::Value doc;
  try { doc = json::Value::parse(text); } catch (const json::ParseError& e) { bad(e.what()); }
  if (!doc.is_object()) bad("the document must be an object");
  if (const json::Value* ps = opt(doc, "parameters")) {
    if (!ps->is_object()) bad("'parameters' must be an object");
    for (const auto& [name, v] : ps->as_object()) ctl.declare_parameter(name, v.is_bool() ? (v.as_bool() ? 1.f : 0.f) : num(v, "parameter '" + name + "'"));
  }
  const json::Value* states = opt(doc, "states");
  if (!states || !states->is_array() || states->as_array().empty()) bad("'states' must be a non-empty array");
  for (const json::Value& sv : states->as_array()) {
    if (!sv.is_object()) bad("a state must be an object");
    const json::Value* name = opt(sv, "name");
    if (!name || !name->is_string() || name->as_string().empty()) bad("every state needs a 'name'");
    if (ctl.state_index(name->as_string()) >= 0) bad("duplicate state '" + name->as_string() + "'");
    if (const json::Value* bl = opt(sv, "blend")) {
      const std::string sname = name->as_string();
      if (!bl->is_object()) bad("state '" + sname + "': 'blend' must be an object");
      int dims = 1;
      std::string px, py;
      if (const json::Value* p = opt(*bl, "param")) { if (!p->is_string()) bad("state '" + sname + "': blend 'param' must be a name"); px = p->as_string(); }
      else if (const json::Value* ps = opt(*bl, "params")) {
        if (!ps->is_array() || ps->as_array().size() < 1 || ps->as_array().size() > 2 || !ps->as_array()[0].is_string() || (ps->as_array().size() == 2 && !ps->as_array()[1].is_string()))
          bad("state '" + sname + "': blend 'params' must be one or two names");
        px = ps->as_array()[0].as_string();
        if (ps->as_array().size() == 2) { dims = 2; py = ps->as_array()[1].as_string(); }
      } else bad("state '" + sname + "': blend needs 'param' or 'params'");
      const json::Value* pts = opt(*bl, "points");
      if (!pts || !pts->is_array() || pts->as_array().empty()) bad("state '" + sname + "': blend 'points' must be a non-empty array");
      std::vector<BlendPoint> points;
      for (const json::Value& pv : pts->as_array()) {
        if (!pv.is_object()) bad("state '" + sname + "': a blend point must be an object");
        const json::Value* pc = opt(pv, "clip");
        const json::Value* at = opt(pv, "at");
        if (!pc || !at) bad("state '" + sname + "': every blend point needs 'clip' and 'at'");
        BlendPoint bp;
        if (pc->is_string()) { bp.clip = ctl.clip_index(pc->as_string()); if (bp.clip < 0) bad("state '" + sname + "': no clip named '" + pc->as_string() + "'"); }
        else if (pc->is_number()) { bp.clip = int(pc->as_number()); if (bp.clip < 0 || size_t(bp.clip) >= ctl.clip_count()) bad("state '" + sname + "': clip index out of range"); }
        else bad("state '" + sname + "': blend point 'clip' must be a name or an index");
        if (dims == 1) bp.pos[0] = num(*at, "blend point 'at'");
        else {
          if (!at->is_array() || at->as_array().size() != 2) bad("state '" + sname + "': a 2D blend point's 'at' must be [x, y]");
          bp.pos[0] = num(at->as_array()[0], "blend point 'at'");
          bp.pos[1] = num(at->as_array()[1], "blend point 'at'");
        }
        points.push_back(bp);
      }
      const json::Value* lp = opt(sv, "loop");
      if (lp && !lp->is_bool()) bad("state 'loop' must be true or false");
      const json::Value* sp = opt(sv, "speed");
      if (ctl.add_blend_state(sname, dims, px, py, std::move(points), lp ? lp->as_bool() : true, sp ? num(*sp, "state 'speed'") : 1.f) < 0) bad("state '" + sname + "': bad blend tree");
      continue;
    }
    const json::Value* clip = opt(sv, "clip");
    if (!clip) bad("state '" + name->as_string() + "' needs a 'clip' or a 'blend'");
    int ci = -1;
    if (clip->is_string()) {
      ci = ctl.clip_index(clip->as_string());
      if (ci < 0) bad("state '" + name->as_string() + "': no clip named '" + clip->as_string() + "'");
    } else if (clip->is_number()) {
      ci = int(clip->as_number());
      if (ci < 0 || size_t(ci) >= ctl.clip_count()) bad("state '" + name->as_string() + "': clip index out of range");
    } else bad("state '" + name->as_string() + "': 'clip' must be a name or an index");
    const json::Value* loop = opt(sv, "loop");
    if (loop && !loop->is_bool()) bad("state 'loop' must be true or false");
    const json::Value* speed = opt(sv, "speed");
    ctl.add_state(name->as_string(), ci, loop ? loop->as_bool() : true, speed ? num(*speed, "state 'speed'") : 1.f);
  }
  if (const json::Value* ts = opt(doc, "transitions")) {
    if (!ts->is_array()) bad("'transitions' must be an array");
    for (const json::Value& tv : ts->as_array()) {
      if (!tv.is_object()) bad("a transition must be an object");
      AnimTransition t;
      const json::Value* from = opt(tv, "from");
      const json::Value* to = opt(tv, "to");
      if (!to || !to->is_string()) bad("every transition needs a 'to' state name");
      t.to = ctl.state_index(to->as_string());
      if (t.to < 0) bad("transition to unknown state '" + to->as_string() + "'");
      if (from) {
        if (!from->is_string()) bad("transition 'from' must be a state name or \"*\"");
        if (from->as_string() != "*") {
          t.from = ctl.state_index(from->as_string());
          if (t.from < 0) bad("transition from unknown state '" + from->as_string() + "'");
        }
      }
      if (const json::Value* d = opt(tv, "duration")) { t.duration = num(*d, "transition 'duration'"); if (t.duration < 0.f) bad("transition 'duration' must be >= 0"); }
      if (const json::Value* e = opt(tv, "exit_time")) { t.has_exit_time = true; t.exit_time = num(*e, "transition 'exit_time'"); }
      if (const json::Value* cs = opt(tv, "conditions")) {
        if (!cs->is_array()) bad("'conditions' must be an array");
        for (const json::Value& cv : cs->as_array()) {
          if (!cv.is_object()) bad("a condition must be an object");
          const json::Value* p = opt(cv, "param");
          if (!p || !p->is_string()) bad("every condition needs a 'param' name");
          AnimCondition c;
          c.param = p->as_string();
          int found = 0;
          struct Num { const char* key; CondOp op; };
          for (const Num& n : {Num{"greater", CondOp::Greater}, Num{"greater_equal", CondOp::GreaterEq}, Num{"less", CondOp::Less}, Num{"less_equal", CondOp::LessEq},
                               Num{"equal", CondOp::Equal}, Num{"not_equal", CondOp::NotEqual}})
            if (const json::Value* v = opt(cv, n.key)) { c.op = n.op; c.value = num(*v, std::string("condition '") + n.key + "'"); ++found; }
          if (const json::Value* v = opt(cv, "is")) { if (!v->is_bool()) bad("condition 'is' must be true or false"); c.op = v->as_bool() ? CondOp::IsTrue : CondOp::IsFalse; ++found; }
          if (const json::Value* v = opt(cv, "trigger")) { if (!v->is_bool() || !v->as_bool()) bad("condition 'trigger' must be true"); c.op = CondOp::Trigger; ++found; }
          if (found != 1) bad("condition on '" + c.param + "' needs exactly one of greater / greater_equal / less / less_equal / equal / not_equal / is / trigger");
          t.conditions.push_back(c);
        }
      }
      ctl.add_transition(std::move(t));
    }
  }
  if (const json::Value* d = opt(doc, "default")) {
    if (!d->is_string()) bad("'default' must be a state name");
    const int s = ctl.state_index(d->as_string());
    if (s < 0) bad("'default' names an unknown state '" + d->as_string() + "'");
    ctl.start(s);
  }
}

}  // namespace ignis
