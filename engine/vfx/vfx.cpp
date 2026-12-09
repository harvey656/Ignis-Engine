#include "vfx/vfx.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <stdexcept>

namespace ignis::vfx {
namespace {

constexpr float kDeg = 3.14159265358979f / 180.f;

[[noreturn]] void bad(const std::string& key, const std::string& what) { throw std::runtime_error("vfx: '" + key + "' " + what); }

float num(const json::Value& v, const std::string& key) {
  if (!v.is_number()) bad(key, "must be a number");
  return float(v.as_number());
}
bool boolean(const json::Value& v, const std::string& key) {
  if (v.is_bool()) return v.as_bool();
  bad(key, "must be true or false");
}
uint32_t u32v(const json::Value& v, const std::string& key) {
  const double d = v.is_number() ? v.as_number() : -1;
  if (d < 0 || d > 4294967295.0 || d != std::floor(d)) bad(key, "must be a non-negative integer");
  return uint32_t(d);
}
const std::string& str(const json::Value& v, const std::string& key) {
  if (!v.is_string()) bad(key, "must be a string");
  return v.as_string();
}
void vec(const json::Value& v, const std::string& key, float* out, size_t n) {
  if (!v.is_array() || v.as_array().size() != n) bad(key, "must be an array of " + std::to_string(n) + " numbers");
  for (size_t i = 0; i < n; ++i) out[i] = num(v.as_array()[i], key);
}
Range range(const json::Value& v, const std::string& key, float scale = 1.f) {
  Range r;
  if (v.is_number()) r.lo = r.hi = float(v.as_number()) * scale;
  else if (v.is_array() && v.as_array().size() == 2) {
    r.lo = num(v.as_array()[0], key) * scale;
    r.hi = num(v.as_array()[1], key) * scale;
  } else bad(key, "must be a number or [min, max]");
  if (r.lo > r.hi) std::swap(r.lo, r.hi);
  return r;
}
void keys_ok(const json::Value& o, const std::string& ctx, std::initializer_list<const char*> known) {
  if (!o.is_object()) bad(ctx, "must be an object");
  for (const auto& kv : o.as_object()) {
    bool ok = false;
    for (const char* k : known) ok = ok || kv.first == k;
    if (!ok) bad(ctx.empty() ? kv.first : ctx + "." + kv.first, "is not a known key");
  }
}
template <size_t N>
uint32_t choice(const json::Value& v, const std::string& key, const char* const (&names)[N]) {
  if (!v.is_string()) bad(key, "must be a string");
  for (size_t i = 0; i < N; ++i)
    if (v.as_string() == names[i]) return uint32_t(i);
  std::string all;
  for (size_t i = 0; i < N; ++i) all += (i ? ", " : "") + std::string(names[i]);
  bad(key, "must be one of: " + all);
}

const char* const kShapeNames[] = {"point", "sphere", "box", "cone", "disc", "mesh"};
const char* const kDirNames[] = {"shape", "up", "outward", "random"};
const char* const kCollNames[] = {"none", "plane", "world"};
const char* const kEventNames[] = {"birth", "death", "collision"};
const char* const kSimNames[] = {"cpu", "gpu"};
const char* const kRenderNames[] = {"billboard", "stretched", "mesh", "ribbon", "none"};
const char* const kBlendNames[] = {"alpha", "additive", "premultiplied"};

Curve curve_from(const json::Value& v, const std::string& key) {
  Curve c;
  const json::Value* list = &v;
  if (v.is_number()) {
    c.keys = {{0.f, float(v.as_number())}, {1.f, float(v.as_number())}};
    return c;
  }
  if (v.is_object()) {
    keys_ok(v, key, {"keys", "smooth"});
    if (const auto* s = v.find("smooth")) c.smooth = boolean(*s, key + ".smooth");
    list = v.find("keys");
    if (!list) bad(key + ".keys", "is missing");
  }
  if (!list->is_array()) bad(key, "must be a number, a list of [t, value] keys or {keys, smooth}");
  for (const auto& k : list->as_array()) {
    if (!k.is_array() || k.as_array().size() != 2) bad(key, "keys must be [t, value]");
    CurveKey ck{num(k.as_array()[0], key), num(k.as_array()[1], key)};
    if (ck.t < 0.f || ck.t > 1.f) bad(key, "key times must be within 0..1");
    if (!c.keys.empty() && ck.t < c.keys.back().t) bad(key, "key times must not decrease");
    c.keys.push_back(ck);
  }
  return c;
}
json::Value curve_to(const Curve& c) {
  json::Value keys = json::Value::array();
  for (const auto& k : c.keys) {
    json::Value p = json::Value::array();
    p.push(k.t);
    p.push(k.v);
    keys.push(std::move(p));
  }
  if (!c.smooth) return keys;
  json::Value o = json::Value::object();
  o.set("keys", std::move(keys));
  o.set("smooth", true);
  return o;
}

Gradient gradient_from(const json::Value& v, const std::string& key) {
  Gradient g;
  if (!v.is_array()) bad(key, "must be [r, g, b, a] or a list of [t, r, g, b, a] keys");
  const auto& a = v.as_array();
  if (a.size() == 4 && a[0].is_number()) {
    GradientKey k{0.f, {}};
    vec(v, key, k.c, 4);
    g.keys.push_back(k);
    return g;
  }
  for (const auto& e : a) {
    if (!e.is_array() || e.as_array().size() != 5) bad(key, "keys must be [t, r, g, b, a]");
    GradientKey k{num(e.as_array()[0], key), {}};
    for (int i = 0; i < 4; ++i) k.c[i] = num(e.as_array()[size_t(i) + 1], key);
    if (k.t < 0.f || k.t > 1.f) bad(key, "key times must be within 0..1");
    if (!g.keys.empty() && k.t < g.keys.back().t) bad(key, "key times must not decrease");
    g.keys.push_back(k);
  }
  return g;
}
json::Value gradient_to(const Gradient& g) {
  json::Value keys = json::Value::array();
  for (const auto& k : g.keys) {
    json::Value p = json::Value::array();
    p.push(k.t);
    for (float c : k.c) p.push(c);
    keys.push(std::move(p));
  }
  return keys;
}

json::Value fvec(const float* p, size_t n) {
  json::Value a = json::Value::array();
  for (size_t i = 0; i < n; ++i) a.push(double(p[i]));
  return a;
}
json::Value range_to(const Range& r, float scale = 1.f) {
  if (r.lo == r.hi) return json::Value(double(r.lo * scale));
  json::Value a = json::Value::array();
  a.push(double(r.lo * scale));
  a.push(double(r.hi * scale));
  return a;
}

ShapeDef shape_from(const json::Value& v) {
  ShapeDef s;
  keys_ok(v, "shape", {"type", "radius", "size", "angle", "surface", "direction", "spread", "positions", "indices"});
  if (const auto* x = v.find("type")) s.type = ShapeType(choice(*x, "shape.type", kShapeNames));
  if (const auto* x = v.find("radius")) s.radius = num(*x, "shape.radius");
  if (const auto* x = v.find("size")) vec(*x, "shape.size", s.size, 3);
  if (const auto* x = v.find("angle")) s.angle = num(*x, "shape.angle");
  if (const auto* x = v.find("surface")) s.surface = boolean(*x, "shape.surface");
  if (const auto* x = v.find("direction")) s.direction = Direction(choice(*x, "shape.direction", kDirNames));
  if (const auto* x = v.find("spread")) s.spread = num(*x, "shape.spread");
  if (const auto* x = v.find("positions")) {
    if (!x->is_array() || x->as_array().size() % 3) bad("shape.positions", "must be a flat array of x, y, z triplets");
    for (const auto& e : x->as_array()) s.positions.push_back(num(e, "shape.positions"));
  }
  if (const auto* x = v.find("indices")) {
    if (!x->is_array() || x->as_array().size() % 3) bad("shape.indices", "must be a flat array of triangle indices");
    for (const auto& e : x->as_array()) s.indices.push_back(u32v(e, "shape.indices"));
  }
  if (s.radius < 0.f) bad("shape.radius", "must not be negative");
  if (s.angle < 0.f || s.angle > 90.f) bad("shape.angle", "must be within 0..90 degrees");
  if (s.type == ShapeType::Mesh) {
    if (s.positions.size() < 9) bad("shape.positions", "a mesh shape needs at least one triangle");
    const uint32_t verts = uint32_t(s.positions.size() / 3);
    for (uint32_t i : s.indices)
      if (i >= verts) bad("shape.indices", "refers to a vertex that does not exist");
  }
  return s;
}
json::Value shape_to(const ShapeDef& s) {
  json::Value o = json::Value::object();
  o.set("type", kShapeNames[uint32_t(s.type)]);
  o.set("radius", double(s.radius));
  o.set("size", fvec(s.size, 3));
  o.set("angle", double(s.angle));
  o.set("surface", s.surface);
  o.set("direction", kDirNames[uint32_t(s.direction)]);
  o.set("spread", double(s.spread));
  if (!s.positions.empty()) o.set("positions", fvec(s.positions.data(), s.positions.size()));
  if (!s.indices.empty()) {
    json::Value a = json::Value::array();
    for (uint32_t i : s.indices) a.push(double(i));
    o.set("indices", std::move(a));
  }
  return o;
}

EmitterDef emitter_from(const json::Value& v, size_t index) {
  const std::string ctx = "emitters[" + std::to_string(index) + "]";
  keys_ok(v, ctx, {"name", "max_particles", "rate", "rate_over_distance", "bursts", "start_delay", "local_space", "inherit_velocity", "shape",
                    "lifetime", "speed", "size", "rotation", "angular_velocity", "color", "color_b", "gravity", "drag", "wind", "turbulence", "attractors",
                    "collision", "size_over_life", "speed_over_life", "spin_over_life", "color_over_life", "sub_emitters", "sounds", "events",
                    "render", "light"});
  EmitterDef e;
  if (const auto* x = v.find("name")) e.name = str(*x, ctx + ".name");
  if (const auto* x = v.find("max_particles")) e.max_particles = u32v(*x, ctx + ".max_particles");
  if (const auto* x = v.find("rate")) e.rate = num(*x, ctx + ".rate");
  if (const auto* x = v.find("rate_over_distance")) e.rate_over_distance = num(*x, ctx + ".rate_over_distance");
  if (const auto* x = v.find("start_delay")) e.start_delay = num(*x, ctx + ".start_delay");
  if (const auto* x = v.find("local_space")) e.local_space = boolean(*x, ctx + ".local_space");
  if (const auto* x = v.find("inherit_velocity")) e.inherit_velocity = num(*x, ctx + ".inherit_velocity");
  if (const auto* x = v.find("shape")) e.shape = shape_from(*x);
  if (const auto* x = v.find("lifetime")) e.lifetime = range(*x, ctx + ".lifetime");
  if (const auto* x = v.find("speed")) e.speed = range(*x, ctx + ".speed");
  if (const auto* x = v.find("size")) e.size = range(*x, ctx + ".size");
  if (const auto* x = v.find("rotation")) e.rotation = range(*x, ctx + ".rotation", kDeg);
  if (const auto* x = v.find("angular_velocity")) e.angular_velocity = range(*x, ctx + ".angular_velocity", kDeg);
  if (const auto* x = v.find("color")) vec(*x, ctx + ".color", e.color, 4);
  if (const auto* x = v.find("color_b")) {
    vec(*x, ctx + ".color_b", e.color_b, 4);
    e.random_color = true;
  }
  if (const auto* x = v.find("gravity")) vec(*x, ctx + ".gravity", e.gravity, 3);
  if (const auto* x = v.find("drag")) e.drag = num(*x, ctx + ".drag");
  if (const auto* x = v.find("wind")) e.wind = num(*x, ctx + ".wind");
  if (const auto* x = v.find("size_over_life")) e.size_over_life = curve_from(*x, ctx + ".size_over_life");
  if (const auto* x = v.find("speed_over_life")) e.speed_over_life = curve_from(*x, ctx + ".speed_over_life");
  if (const auto* x = v.find("spin_over_life")) e.spin_over_life = curve_from(*x, ctx + ".spin_over_life");
  if (const auto* x = v.find("color_over_life")) e.color_over_life = gradient_from(*x, ctx + ".color_over_life");

  if (const auto* x = v.find("bursts")) {
    if (!x->is_array()) bad(ctx + ".bursts", "must be an array");
    for (const auto& b : x->as_array()) {
      keys_ok(b, ctx + ".bursts", {"time", "count", "cycles", "interval", "probability"});
      Burst bu;
      if (const auto* y = b.find("time")) bu.time = num(*y, ctx + ".bursts.time");
      if (const auto* y = b.find("count")) bu.count = range(*y, ctx + ".bursts.count");
      if (const auto* y = b.find("cycles")) bu.cycles = u32v(*y, ctx + ".bursts.cycles");
      if (const auto* y = b.find("interval")) bu.interval = num(*y, ctx + ".bursts.interval");
      if (const auto* y = b.find("probability")) bu.probability = num(*y, ctx + ".bursts.probability");
      e.bursts.push_back(bu);
    }
  }
  if (const auto* x = v.find("turbulence")) {
    keys_ok(*x, ctx + ".turbulence", {"strength", "frequency", "scroll", "octaves"});
    if (const auto* y = x->find("strength")) e.turbulence.strength = num(*y, ctx + ".turbulence.strength");
    if (const auto* y = x->find("frequency")) e.turbulence.frequency = num(*y, ctx + ".turbulence.frequency");
    if (const auto* y = x->find("scroll")) vec(*y, ctx + ".turbulence.scroll", e.turbulence.scroll, 3);
    if (const auto* y = x->find("octaves")) e.turbulence.octaves = u32v(*y, ctx + ".turbulence.octaves");
  }
  if (const auto* x = v.find("attractors")) {
    if (!x->is_array()) bad(ctx + ".attractors", "must be an array");
    for (const auto& a : x->as_array()) {
      keys_ok(a, ctx + ".attractors", {"position", "strength", "radius", "swirl", "kill_radius"});
      Attractor at;
      if (const auto* y = a.find("position")) vec(*y, ctx + ".attractors.position", at.position, 3);
      if (const auto* y = a.find("strength")) at.strength = num(*y, ctx + ".attractors.strength");
      if (const auto* y = a.find("radius")) at.radius = num(*y, ctx + ".attractors.radius");
      if (const auto* y = a.find("swirl")) at.swirl = num(*y, ctx + ".attractors.swirl");
      if (const auto* y = a.find("kill_radius")) at.kill_radius = num(*y, ctx + ".attractors.kill_radius");
      e.attractors.push_back(at);
    }
  }
  if (const auto* x = v.find("collision")) {
    keys_ok(*x, ctx + ".collision", {"mode", "normal", "offset", "bounce", "friction", "lifetime_loss", "radius", "kill", "max_hits", "mask"});
    Collision& c = e.collision;
    if (const auto* y = x->find("mode")) c.mode = CollisionMode(choice(*y, ctx + ".collision.mode", kCollNames));
    if (const auto* y = x->find("normal")) vec(*y, ctx + ".collision.normal", c.normal, 3);
    if (const auto* y = x->find("offset")) c.offset = num(*y, ctx + ".collision.offset");
    if (const auto* y = x->find("bounce")) c.bounce = num(*y, ctx + ".collision.bounce");
    if (const auto* y = x->find("friction")) c.friction = num(*y, ctx + ".collision.friction");
    if (const auto* y = x->find("lifetime_loss")) c.lifetime_loss = num(*y, ctx + ".collision.lifetime_loss");
    if (const auto* y = x->find("radius")) c.radius = num(*y, ctx + ".collision.radius");
    if (const auto* y = x->find("kill")) c.kill = boolean(*y, ctx + ".collision.kill");
    if (const auto* y = x->find("max_hits")) c.max_hits = u32v(*y, ctx + ".collision.max_hits");
    if (const auto* y = x->find("mask")) c.mask = u32v(*y, ctx + ".collision.mask");
  }
  if (const auto* x = v.find("sub_emitters")) {
    if (!x->is_array()) bad(ctx + ".sub_emitters", "must be an array");
    for (const auto& s : x->as_array()) {
      keys_ok(s, ctx + ".sub_emitters", {"on", "emitter", "count", "probability", "inherit_velocity"});
      SubEmitter se;
      if (const auto* y = s.find("on")) se.on = EventKind(choice(*y, ctx + ".sub_emitters.on", kEventNames));
      if (const auto* y = s.find("emitter")) se.emitter = str(*y, ctx + ".sub_emitters.emitter");
      if (const auto* y = s.find("count")) se.count = range(*y, ctx + ".sub_emitters.count");
      if (const auto* y = s.find("probability")) se.probability = num(*y, ctx + ".sub_emitters.probability");
      if (const auto* y = s.find("inherit_velocity")) se.inherit_velocity = num(*y, ctx + ".sub_emitters.inherit_velocity");
      e.sub_emitters.push_back(se);
    }
  }
  if (const auto* x = v.find("sounds")) {
    if (!x->is_array()) bad(ctx + ".sounds", "must be an array");
    for (const auto& s : x->as_array()) {
      keys_ok(s, ctx + ".sounds", {"on", "sound", "volume_db", "min_interval", "min_speed", "probability"});
      SoundHook h;
      if (const auto* y = s.find("on")) h.on = EventKind(choice(*y, ctx + ".sounds.on", kEventNames));
      if (const auto* y = s.find("sound")) h.sound = str(*y, ctx + ".sounds.sound");
      if (const auto* y = s.find("volume_db")) h.volume_db = num(*y, ctx + ".sounds.volume_db");
      if (const auto* y = s.find("min_interval")) h.min_interval = num(*y, ctx + ".sounds.min_interval");
      if (const auto* y = s.find("min_speed")) h.min_speed = num(*y, ctx + ".sounds.min_speed");
      if (const auto* y = s.find("probability")) h.probability = num(*y, ctx + ".sounds.probability");
      e.sounds.push_back(h);
    }
  }
  if (const auto* x = v.find("events")) {
    if (!x->is_array()) bad(ctx + ".events", "must be an array of event names");
    for (const auto& n : x->as_array()) e.event_mask |= 1u << choice(n, ctx + ".events", kEventNames);
  }
  if (const auto* x = v.find("render")) {
    keys_ok(*x, ctx + ".render", {"mode", "blend", "texture", "flipbook", "soft_distance", "lit", "stretch", "mesh", "sort", "trail"});
    RenderDef& r = e.render;
    if (const auto* y = x->find("mode")) r.mode = RenderMode(choice(*y, ctx + ".render.mode", kRenderNames));
    if (const auto* y = x->find("blend")) r.blend = BlendMode(choice(*y, ctx + ".render.blend", kBlendNames));
    if (const auto* y = x->find("texture")) r.texture = str(*y, ctx + ".render.texture");
    if (const auto* y = x->find("soft_distance")) r.soft_distance = num(*y, ctx + ".render.soft_distance");
    if (const auto* y = x->find("lit")) r.lit = boolean(*y, ctx + ".render.lit");
    if (const auto* y = x->find("mesh")) r.mesh = str(*y, ctx + ".render.mesh");
    if (const auto* y = x->find("sort")) r.sort = boolean(*y, ctx + ".render.sort");
    if (const auto* y = x->find("flipbook")) {
      keys_ok(*y, ctx + ".render.flipbook", {"columns", "rows", "fps"});
      if (const auto* z = y->find("columns")) r.flipbook_columns = u32v(*z, ctx + ".render.flipbook.columns");
      if (const auto* z = y->find("rows")) r.flipbook_rows = u32v(*z, ctx + ".render.flipbook.rows");
      if (const auto* z = y->find("fps")) r.flipbook_fps = num(*z, ctx + ".render.flipbook.fps");
    }
    if (const auto* y = x->find("stretch")) {
      keys_ok(*y, ctx + ".render.stretch", {"speed_scale", "length_scale"});
      if (const auto* z = y->find("speed_scale")) r.stretch_speed = num(*z, ctx + ".render.stretch.speed_scale");
      if (const auto* z = y->find("length_scale")) r.stretch_length = num(*z, ctx + ".render.stretch.length_scale");
    }
    if (const auto* y = x->find("trail")) {
      keys_ok(*y, ctx + ".render.trail", {"lifetime", "width", "min_distance", "max_points"});
      if (const auto* z = y->find("lifetime")) r.trail_lifetime = num(*z, ctx + ".render.trail.lifetime");
      if (const auto* z = y->find("width")) r.trail_width = num(*z, ctx + ".render.trail.width");
      if (const auto* z = y->find("min_distance")) r.trail_min_distance = num(*z, ctx + ".render.trail.min_distance");
      if (const auto* z = y->find("max_points")) r.trail_max_points = u32v(*z, ctx + ".render.trail.max_points");
    }
  }
  if (const auto* x = v.find("light")) {
    keys_ok(*x, ctx + ".light", {"color", "intensity", "range", "fraction", "max_lights", "intensity_over_life"});
    LightDef& l = e.light;
    if (const auto* y = x->find("color")) vec(*y, ctx + ".light.color", l.color, 3);
    if (const auto* y = x->find("intensity")) l.intensity = num(*y, ctx + ".light.intensity");
    if (const auto* y = x->find("range")) l.range = num(*y, ctx + ".light.range");
    if (const auto* y = x->find("fraction")) l.fraction = num(*y, ctx + ".light.fraction");
    if (const auto* y = x->find("max_lights")) l.max_lights = u32v(*y, ctx + ".light.max_lights");
    if (const auto* y = x->find("intensity_over_life")) l.intensity_over_life = curve_from(*y, ctx + ".light.intensity_over_life");
  }
  return e;
}

json::Value emitter_to(const EmitterDef& e) {
  json::Value o = json::Value::object();
  o.set("name", e.name);
  o.set("max_particles", double(e.max_particles));
  o.set("rate", double(e.rate));
  o.set("rate_over_distance", double(e.rate_over_distance));
  json::Value bursts = json::Value::array();
  for (const auto& b : e.bursts) {
    json::Value x = json::Value::object();
    x.set("time", double(b.time));
    x.set("count", range_to(b.count));
    x.set("cycles", double(b.cycles));
    x.set("interval", double(b.interval));
    x.set("probability", double(b.probability));
    bursts.push(std::move(x));
  }
  o.set("bursts", std::move(bursts));
  o.set("start_delay", double(e.start_delay));
  o.set("local_space", e.local_space);
  o.set("inherit_velocity", double(e.inherit_velocity));
  o.set("shape", shape_to(e.shape));
  o.set("lifetime", range_to(e.lifetime));
  o.set("speed", range_to(e.speed));
  o.set("size", range_to(e.size));
  o.set("rotation", range_to(e.rotation, 1.f / kDeg));
  o.set("angular_velocity", range_to(e.angular_velocity, 1.f / kDeg));
  o.set("color", fvec(e.color, 4));
  if (e.random_color) o.set("color_b", fvec(e.color_b, 4));
  o.set("gravity", fvec(e.gravity, 3));
  o.set("drag", double(e.drag));
  if (e.wind != 0.f) o.set("wind", double(e.wind));
  {
    json::Value t = json::Value::object();
    t.set("strength", double(e.turbulence.strength));
    t.set("frequency", double(e.turbulence.frequency));
    t.set("scroll", fvec(e.turbulence.scroll, 3));
    t.set("octaves", double(e.turbulence.octaves));
    o.set("turbulence", std::move(t));
  }
  json::Value atts = json::Value::array();
  for (const auto& a : e.attractors) {
    json::Value x = json::Value::object();
    x.set("position", fvec(a.position, 3));
    x.set("strength", double(a.strength));
    x.set("radius", double(a.radius));
    x.set("swirl", double(a.swirl));
    x.set("kill_radius", double(a.kill_radius));
    atts.push(std::move(x));
  }
  o.set("attractors", std::move(atts));
  {
    const Collision& c = e.collision;
    json::Value x = json::Value::object();
    x.set("mode", kCollNames[uint32_t(c.mode)]);
    x.set("normal", fvec(c.normal, 3));
    x.set("offset", double(c.offset));
    x.set("bounce", double(c.bounce));
    x.set("friction", double(c.friction));
    x.set("lifetime_loss", double(c.lifetime_loss));
    x.set("radius", double(c.radius));
    x.set("kill", c.kill);
    x.set("max_hits", double(c.max_hits));
    x.set("mask", double(c.mask));
    o.set("collision", std::move(x));
  }
  if (!e.size_over_life.empty()) o.set("size_over_life", curve_to(e.size_over_life));
  if (!e.speed_over_life.empty()) o.set("speed_over_life", curve_to(e.speed_over_life));
  if (!e.spin_over_life.empty()) o.set("spin_over_life", curve_to(e.spin_over_life));
  if (!e.color_over_life.empty()) o.set("color_over_life", gradient_to(e.color_over_life));
  json::Value subs = json::Value::array();
  for (const auto& s : e.sub_emitters) {
    json::Value x = json::Value::object();
    x.set("on", kEventNames[uint32_t(s.on)]);
    x.set("emitter", s.emitter);
    x.set("count", range_to(s.count));
    x.set("probability", double(s.probability));
    x.set("inherit_velocity", double(s.inherit_velocity));
    subs.push(std::move(x));
  }
  o.set("sub_emitters", std::move(subs));
  json::Value snds = json::Value::array();
  for (const auto& s : e.sounds) {
    json::Value x = json::Value::object();
    x.set("on", kEventNames[uint32_t(s.on)]);
    x.set("sound", s.sound);
    x.set("volume_db", double(s.volume_db));
    x.set("min_interval", double(s.min_interval));
    x.set("min_speed", double(s.min_speed));
    x.set("probability", double(s.probability));
    snds.push(std::move(x));
  }
  o.set("sounds", std::move(snds));
  {
    json::Value ev = json::Value::array();
    for (uint32_t k = 0; k < 3; ++k)
      if (e.event_mask & (1u << k)) ev.push(kEventNames[k]);
    o.set("events", std::move(ev));
  }
  {
    const RenderDef& r = e.render;
    json::Value x = json::Value::object();
    x.set("mode", kRenderNames[uint32_t(r.mode)]);
    x.set("blend", kBlendNames[uint32_t(r.blend)]);
    x.set("texture", r.texture);
    json::Value fb = json::Value::object();
    fb.set("columns", double(r.flipbook_columns));
    fb.set("rows", double(r.flipbook_rows));
    fb.set("fps", double(r.flipbook_fps));
    x.set("flipbook", std::move(fb));
    x.set("soft_distance", double(r.soft_distance));
    x.set("lit", r.lit);
    json::Value st = json::Value::object();
    st.set("speed_scale", double(r.stretch_speed));
    st.set("length_scale", double(r.stretch_length));
    x.set("stretch", std::move(st));
    x.set("mesh", r.mesh);
    x.set("sort", r.sort);
    json::Value tr = json::Value::object();
    tr.set("lifetime", double(r.trail_lifetime));
    tr.set("width", double(r.trail_width));
    tr.set("min_distance", double(r.trail_min_distance));
    tr.set("max_points", double(r.trail_max_points));
    x.set("trail", std::move(tr));
    o.set("render", std::move(x));
  }
  {
    const LightDef& l = e.light;
    json::Value x = json::Value::object();
    x.set("color", fvec(l.color, 3));
    x.set("intensity", double(l.intensity));
    x.set("range", double(l.range));
    x.set("fraction", double(l.fraction));
    x.set("max_lights", double(l.max_lights));
    if (!l.intensity_over_life.empty()) x.set("intensity_over_life", curve_to(l.intensity_over_life));
    o.set("light", std::move(x));
  }
  return o;
}

}  // namespace

float Curve::eval(float t) const {
  if (keys.empty()) return 1.f;
  if (t <= keys.front().t) return keys.front().v;
  if (t >= keys.back().t) return keys.back().v;
  size_t i = 1;
  while (i + 1 < keys.size() && keys[i].t < t) ++i;
  const CurveKey& a = keys[i - 1];
  const CurveKey& b = keys[i];
  const float span = b.t - a.t;
  if (span <= 0.f) return b.v;
  float u = (t - a.t) / span;
  if (smooth) u = u * u * (3.f - 2.f * u);
  return a.v + (b.v - a.v) * u;
}

void Gradient::eval(float t, float out[4]) const {
  if (keys.empty()) {
    for (int i = 0; i < 4; ++i) out[i] = 1.f;
    return;
  }
  if (t <= keys.front().t || keys.size() == 1) {
    for (int i = 0; i < 4; ++i) out[i] = keys.front().c[i];
    return;
  }
  if (t >= keys.back().t) {
    for (int i = 0; i < 4; ++i) out[i] = keys.back().c[i];
    return;
  }
  size_t i = 1;
  while (i + 1 < keys.size() && keys[i].t < t) ++i;
  const GradientKey& a = keys[i - 1];
  const GradientKey& b = keys[i];
  const float span = b.t - a.t;
  const float u = span > 0.f ? (t - a.t) / span : 1.f;
  for (int k = 0; k < 4; ++k) out[k] = a.c[k] + (b.c[k] - a.c[k]) * u;
}

int EffectDef::find(const std::string& n) const {
  for (size_t i = 0; i < emitters.size(); ++i)
    if (emitters[i].name == n) return int(i);
  return -1;
}

void EffectDef::finalize() {
  if (!(duration > 0.f)) bad("duration", "must be positive");
  for (size_t i = 0; i < emitters.size(); ++i) {
    EmitterDef& e = emitters[i];
    const std::string ctx = "emitters[" + std::to_string(i) + "]" + (e.name.empty() ? "" : " ('" + e.name + "')");
    if (e.max_particles == 0) bad(ctx + ".max_particles", "must be at least 1");
    if (e.rate < 0.f || e.rate_over_distance < 0.f) bad(ctx + ".rate", "must not be negative");
    if (e.lifetime.lo <= 0.f) bad(ctx + ".lifetime", "must be positive");
    if (e.drag < 0.f) bad(ctx + ".drag", "must not be negative");
    if (e.turbulence.octaves < 1 || e.turbulence.octaves > 4) bad(ctx + ".turbulence.octaves", "must be 1..4");
    if (e.collision.bounce < 0.f) bad(ctx + ".collision.bounce", "must not be negative");
    if (e.collision.mode == CollisionMode::Plane) {
      const float* n = e.collision.normal;
      const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (l < 1e-6f) bad(ctx + ".collision.normal", "must not be zero");
      for (int k = 0; k < 3; ++k) e.collision.normal[k] /= l;
      e.collision.offset /= l;
    }
    if (e.render.flipbook_columns < 1 || e.render.flipbook_rows < 1) bad(ctx + ".render.flipbook", "columns and rows must be at least 1");
    if (e.render.mode == RenderMode::Mesh && e.render.mesh.empty()) bad(ctx + ".render.mesh", "is required for mode \"mesh\"");
    for (auto& s : e.sub_emitters) {
      s.target = find(s.emitter);
      if (s.target < 0) bad(ctx + ".sub_emitters.emitter", "'" + s.emitter + "' is not an emitter of this effect");
      e.event_mask |= 1u << uint32_t(s.on);
    }
    for (const auto& h : e.sounds) {
      if (h.sound.empty()) bad(ctx + ".sounds.sound", "is empty");
      e.event_mask |= 1u << uint32_t(h.on);
    }
  }
  if (simulation == Simulation::Gpu) {
    for (size_t i = 0; i < emitters.size(); ++i) {
      const EmitterDef& e = emitters[i];
      const std::string ctx = "emitters[" + std::to_string(i) + "]" + (e.name.empty() ? "" : " ('" + e.name + "')");
      auto no = [&](const std::string& what) { bad(ctx, what + " is not supported by the GPU simulation (set \"simulation\": \"cpu\")"); };
      if (!e.sub_emitters.empty()) no("sub_emitters");
      if (!e.sounds.empty()) no("sounds");
      if (e.event_mask) no("events");
      if (e.collision.mode == CollisionMode::World) no("world collisions (collision.mode \"world\"; \"plane\" works)");
      if (e.render.mode == RenderMode::Mesh) no("mesh particles");
      if (e.render.mode == RenderMode::Ribbon) no("ribbons");
      if (e.light.intensity > 0.f) no("particle lights");
      if (e.attractors.size() > kGpuMaxAttractors) no("more than " + std::to_string(kGpuMaxAttractors) + " attractors");
      for (const Curve* c : {&e.size_over_life, &e.speed_over_life, &e.spin_over_life})
        if (c->keys.size() > kGpuMaxKeys) no("more than " + std::to_string(kGpuMaxKeys) + " curve keys");
      if (e.color_over_life.keys.size() > kGpuMaxKeys) no("more than " + std::to_string(kGpuMaxKeys) + " gradient keys");
    }
  }
  // sub-emitter cycles would spawn forever
  for (size_t i = 0; i < emitters.size(); ++i) {
    std::vector<int> stack{int(i)};
    std::vector<char> seen(emitters.size(), 0);
    while (!stack.empty()) {
      const int cur = stack.back();
      stack.pop_back();
      for (const auto& s : emitters[size_t(cur)].sub_emitters) {
        if (s.target == int(i)) bad("emitters[" + std::to_string(i) + "].sub_emitters", "form a cycle through '" + emitters[i].name + "'");
        if (!seen[size_t(s.target)]) {
          seen[size_t(s.target)] = 1;
          stack.push_back(s.target);
        }
      }
    }
  }
}

EffectDef effect_from_json(const json::Value& v) {
  keys_ok(v, "", {"format", "version", "simulation", "duration", "loop", "prewarm", "seed", "emitters"});
  if (const auto* f = v.find("format"); f && (!f->is_string() || f->as_string() != "ignis-vfx")) bad("format", "must be \"ignis-vfx\"");
  if (const auto* f = v.find("version"); f && (!f->is_number() || f->as_number() != 1)) bad("version", "unsupported (this build reads version 1)");
  EffectDef d;
  if (const auto* x = v.find("simulation")) d.simulation = Simulation(choice(*x, "simulation", kSimNames));
  if (const auto* x = v.find("duration")) d.duration = num(*x, "duration");
  if (const auto* x = v.find("loop")) d.loop = boolean(*x, "loop");
  if (const auto* x = v.find("prewarm")) d.prewarm = boolean(*x, "prewarm");
  if (const auto* x = v.find("seed")) d.seed = uint64_t(u32v(*x, "seed"));
  if (const auto* x = v.find("emitters")) {
    if (!x->is_array()) bad("emitters", "must be an array");
    for (size_t i = 0; i < x->as_array().size(); ++i) d.emitters.push_back(emitter_from(x->as_array()[i], i));
  }
  d.finalize();
  return d;
}

json::Value effect_to_json(const EffectDef& d) {
  json::Value o = json::Value::object();
  o.set("format", "ignis-vfx");
  o.set("version", 1);
  if (d.simulation != Simulation::Cpu) o.set("simulation", kSimNames[uint32_t(d.simulation)]);
  o.set("duration", double(d.duration));
  o.set("loop", d.loop);
  o.set("prewarm", d.prewarm);
  o.set("seed", double(d.seed));
  json::Value es = json::Value::array();
  for (const auto& e : d.emitters) es.push(emitter_to(e));
  o.set("emitters", std::move(es));
  return o;
}

EffectDef load_effect(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("vfx: cannot open '" + path + "'");
  std::stringstream ss;
  ss << f.rdbuf();
  EffectDef d = effect_from_json(json::Value::parse(ss.str()));
  d.dir = std::filesystem::path(path).parent_path().generic_string();
  return d;
}

void save_effect(const EffectDef& d, const std::string& path) {
  std::ofstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("vfx: cannot write '" + path + "'");
  f << effect_to_json(d).dump(2) << "\n";
}

}  // namespace ignis::vfx
