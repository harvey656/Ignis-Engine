#include "scene/render_settings.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "scene/scene.h"

namespace ignis {
namespace {
double num(const json::Value& v, const std::string& key) {
  if (!v.is_number() || !std::isfinite(v.as_number())) throw SceneError("scene: render." + key + ": expected a number");
  return v.as_number();
}
uint32_t flag(const json::Value& v, const std::string& key) {
  if (v.is_bool()) return v.as_bool() ? 1u : 0u;
  if (v.is_number() && (v.as_number() == 0 || v.as_number() == 1)) return uint32_t(v.as_number());
  throw SceneError("scene: render." + key + ": expected true/false");
}
// Floats are written in their shortest decimal form, so 0.35f appears as 0.35 and reads back bit-identical.
double fl(float f) {
  char b[32];
  for (int p = 1; p <= 9; ++p) {
    std::snprintf(b, sizeof b, "%.*g", p, double(f));
    if (std::strtof(b, nullptr) == f) break;
  }
  return std::strtod(b, nullptr);
}
json::Value fv3(const float* f) {
  json::Value a = json::Value::array();
  for (int i = 0; i < 3; ++i) a.push(json::Value(fl(f[i])));
  return a;
}
}  // namespace

json::Value render_settings_to_json(const RenderSettings& r) {
  json::Value o = json::Value::object();
  o.set("shadows", json::Value(r.shadows != 0));
  o.set("shadow_softness", json::Value(fl(r.shadow_softness)));
  o.set("ssao", json::Value(r.ssao != 0));
  o.set("ssao_radius", json::Value(fl(r.ssao_radius)));
  o.set("ssao_strength", json::Value(fl(r.ssao_strength)));
  o.set("bloom", json::Value(r.bloom != 0));
  o.set("bloom_threshold", json::Value(fl(r.bloom_threshold)));
  o.set("bloom_intensity", json::Value(fl(r.bloom_intensity)));
  o.set("taa", json::Value(r.taa != 0));
  o.set("taa_blend", json::Value(fl(r.taa_blend)));
  o.set("sky_top", fv3(r.sky_top));
  o.set("sky_horizon", fv3(r.sky_horizon));
  o.set("ground", fv3(r.ground));
  o.set("env_intensity", json::Value(fl(r.env_intensity)));
  o.set("implicit_sun", json::Value(r.implicit_sun != 0));
  o.set("draw_background", json::Value(r.draw_background != 0));
  const PostSettings d;   // post keys are written only when they differ from the defaults, so older scenes round-trip unchanged
  const PostSettings& p = r.post;
  if (p.exposure != d.exposure) o.set("exposure", json::Value(fl(p.exposure)));
  if (p.contrast != d.contrast) o.set("contrast", json::Value(fl(p.contrast)));
  if (p.saturation != d.saturation) o.set("saturation", json::Value(fl(p.saturation)));
  if (p.vignette != d.vignette) o.set("vignette", json::Value(fl(p.vignette)));
  if (p.dof) {
    o.set("dof", json::Value(true));
    o.set("dof_focus", json::Value(fl(p.dof_focus)));
    o.set("dof_range", json::Value(fl(p.dof_range)));
    o.set("dof_blur", json::Value(fl(p.dof_blur)));
  }
  return o;
}

void render_settings_from_json(const json::Value& v, RenderSettings& r) {
  if (!v.is_object()) throw SceneError("scene: 'render' must be an object");
  RenderSettings out = r;  // all-or-nothing: a bad key leaves `r` untouched
  for (auto& [k, val] : v.as_object()) {
    auto f32 = [&](float& dst, double lo, double hi) {
      double d = num(val, k);
      if (d < lo || d > hi) throw SceneError("scene: render." + k + ": out of range");
      dst = float(d);
    };
    auto rgb = [&](float* dst) {
      if (!val.is_array() || val.as_array().size() != 3) throw SceneError("scene: render." + k + ": expected [r, g, b]");
      float t[3];
      for (int i = 0; i < 3; ++i) {
        double d = num(val.as_array()[i], k);
        if (d < 0) throw SceneError("scene: render." + k + ": colours cannot be negative");
        t[i] = float(d);
      }
      for (int i = 0; i < 3; ++i) dst[i] = t[i];
    };
    if (k == "shadows") out.shadows = flag(val, k);
    else if (k == "shadow_softness") f32(out.shadow_softness, 0, 1e4);
    else if (k == "ssao") out.ssao = flag(val, k);
    else if (k == "ssao_radius") f32(out.ssao_radius, 1e-4, 1e3);
    else if (k == "ssao_strength") f32(out.ssao_strength, 0, 1e3);
    else if (k == "bloom") out.bloom = flag(val, k);
    else if (k == "bloom_threshold") f32(out.bloom_threshold, 0, 1e6);
    else if (k == "bloom_intensity") f32(out.bloom_intensity, 0, 1e3);
    else if (k == "taa") out.taa = flag(val, k);
    else if (k == "taa_blend") f32(out.taa_blend, 1e-3, 1);
    else if (k == "sky_top") rgb(out.sky_top);
    else if (k == "sky_horizon") rgb(out.sky_horizon);
    else if (k == "ground") rgb(out.ground);
    else if (k == "env_intensity") f32(out.env_intensity, 0, 1e3);
    else if (k == "implicit_sun") out.implicit_sun = flag(val, k);
    else if (k == "draw_background") out.draw_background = flag(val, k);
    else if (k == "exposure") f32(out.post.exposure, 0, 1e3);
    else if (k == "contrast") f32(out.post.contrast, 0, 10);
    else if (k == "saturation") f32(out.post.saturation, 0, 10);
    else if (k == "vignette") f32(out.post.vignette, 0, 1);
    else if (k == "dof") out.post.dof = flag(val, k);
    else if (k == "dof_focus") f32(out.post.dof_focus, 1e-2, 1e5);
    else if (k == "dof_range") f32(out.post.dof_range, 0, 1e5);
    else if (k == "dof_blur") f32(out.post.dof_blur, 0, 64);
    else throw SceneError("scene: render: unknown setting '" + k + "'");
  }
  r = out;
}

}  // namespace ignis
