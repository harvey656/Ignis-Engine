#include "sky/sky.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "scene/transform.h"

namespace ignis::sky {
namespace {
Entity first_sky(World& world) {
  Entity e;
  world.each<Sky>([&](Entity x, Sky&) { if (!e.valid()) e = x; });
  return e;
}
float smooth01(float a, float b, float x) {
  const float t = std::min(std::max((x - a) / (b - a), 0.f), 1.f);
  return t * t * (3.f - 2.f * t);
}
float finite_or(float v, float d) { return std::isfinite(v) ? v : d; }
}  // namespace

SkyComponents register_sky_components(World& world, SceneSchema& schema) {
  SkyComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Sky, name)), 1}
  c.sky = schema.add<Sky>(world, "Sky",
                          {F(year, I32), F(month, U32), F(day, U32), F(time, F32), F(utc_offset, F32), F(latitude, F32), F(longitude, F32), F(north, F32),
                           F(time_speed, F32), F(sun_intensity, F32), F(sun_size, F32), F(moon_intensity, F32), F(star_intensity, F32), F(rayleigh, F32),
                           F(mie, F32), F(mie_g, F32), F(ozone, F32), F(ground_albedo, F32), F(altitude, F32), F(aerial_scale, F32), F(drive_light, U32)});
#undef F
  return c;
}

AtmosphereParams atmosphere_from(const Sky& s) {
  AtmosphereParams a;
  const float ray = std::clamp(finite_or(s.rayleigh, 1.f), 0.f, 20.f), mie = std::clamp(finite_or(s.mie, 1.f), 0.f, 50.f);
  const float oz = std::clamp(finite_or(s.ozone, 1.f), 0.f, 20.f), alb = std::clamp(finite_or(s.ground_albedo, 0.3f), 0.f, 1.f);
  for (int c = 0; c < 3; ++c) {
    a.rayleigh_scattering[c] *= ray;
    a.ozone_absorption[c] *= oz;
    a.ground_albedo[c] = alb;
  }
  a.mie_scattering *= mie;
  a.mie_absorption *= mie;
  a.mie_g = std::clamp(finite_or(s.mie_g, 0.8f), -0.99f, 0.99f);
  return a;
}

CivilTime civil_time_of(const Sky& s, double elapsed) {
  CivilTime t;
  t.year = std::clamp(s.year, -4000, 8000);
  t.month = std::clamp(s.month, 1u, 12u);
  t.day = std::clamp(s.day, 1u, 31u);
  t.utc_offset = std::clamp(finite_or(s.utc_offset, 0.f), -14.f, 14.f);
  const double start = julian_day(CivilTime{t.year, t.month, t.day, double(finite_or(s.time, 12.f)), t.utc_offset});
  return civil_from_julian(start + (std::isfinite(elapsed) ? elapsed : 0.0) / 86400.0, t.utc_offset);
}

Place place_of(const Sky& s) {
  Place p;
  p.latitude = std::clamp(finite_or(s.latitude, 45.f), -90.f, 90.f);
  p.longitude = finite_or(s.longitude, 0.f);
  p.north_deg = finite_or(s.north, 0.f);
  return p;
}

void rotation_towards(const float to_light[3], float q[4]) {
  // +Z of the light = to_light (it shines down -Z). Build an orthonormal frame, then the quaternion of that matrix.
  float z[3] = {to_light[0], to_light[1], to_light[2]};
  const float zl = std::sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
  if (!(zl > 1e-6f)) { q[0] = q[1] = q[2] = 0.f; q[3] = 1.f; return; }
  for (float& v : z) v /= zl;
  const float up[3] = {std::fabs(z[1]) > 0.999f ? 1.f : 0.f, std::fabs(z[1]) > 0.999f ? 0.f : 1.f, 0.f};
  float x[3] = {up[1] * z[2] - up[2] * z[1], up[2] * z[0] - up[0] * z[2], up[0] * z[1] - up[1] * z[0]};
  const float xl = std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
  for (float& v : x) v /= xl;
  const float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
  // columns x, y, z
  const float m00 = x[0], m11 = y[1], m22 = z[2];
  const float tr = m00 + m11 + m22;
  if (tr > 0.f) {
    const float s = std::sqrt(tr + 1.f) * 2.f;
    q[3] = 0.25f * s; q[0] = (y[2] - z[1]) / s; q[1] = (z[0] - x[2]) / s; q[2] = (x[1] - y[0]) / s;
  } else if (m00 > m11 && m00 > m22) {
    const float s = std::sqrt(1.f + m00 - m11 - m22) * 2.f;
    q[3] = (y[2] - z[1]) / s; q[0] = 0.25f * s; q[1] = (y[0] + x[1]) / s; q[2] = (z[0] + x[2]) / s;
  } else if (m11 > m22) {
    const float s = std::sqrt(1.f + m11 - m00 - m22) * 2.f;
    q[3] = (z[0] - x[2]) / s; q[0] = (y[0] + x[1]) / s; q[1] = 0.25f * s; q[2] = (z[1] + y[2]) / s;
  } else {
    const float s = std::sqrt(1.f + m22 - m00 - m11) * 2.f;
    q[3] = (x[1] - y[0]) / s; q[0] = (z[0] + x[2]) / s; q[1] = (z[1] + y[2]) / s; q[2] = 0.25f * s;
  }
}

void SkySystem::update(World& world, float dt, bool advance) {
  const Entity e = first_sky(world);
  if (!e.valid()) {
    state_ = SkyState{};
    return;
  }
  const Sky s = *world.get<Sky>(e);
  state_.active = true;
  if (advance && std::isfinite(dt) && dt > 0.f) elapsed_ += double(dt) * double(std::clamp(finite_or(s.time_speed, 0.f), -1e6f, 1e6f));

  const AtmosphereParams ap = atmosphere_from(s);
  bool rebuilt = false;
  if (!luts_.valid() || !(luts_.params == ap)) {
    build_luts(ap, &luts_);
    ++lut_builds_;
    rebuilt = true;
  }

  state_.now = civil_time_of(s, elapsed_);
  state_.celestial = compute_celestial(state_.now, place_of(s));
  const Celestial& c = state_.celestial;
  for (int i = 0; i < 3; ++i) { state_.sun_dir[i] = c.sun_dir[i]; state_.moon_dir[i] = c.moon_dir[i]; }
  const float sun_i = std::max(finite_or(s.sun_intensity, 3.2f), 0.f);
  const float moon_i = sun_i * std::max(finite_or(s.moon_intensity, 0.05f), 0.f) * c.moon_illuminated;
  for (int i = 0; i < 3; ++i) { state_.sun_illuminance[i] = sun_i; state_.moon_illuminance[i] = moon_i; }
  state_.altitude_km = std::max(finite_or(s.altitude, 0.f), 0.f) * 0.001f;
  state_.sun_size = std::max(finite_or(s.sun_size, 1.f), 0.f);
  state_.star_intensity = std::max(finite_or(s.star_intensity, 1.f), 0.f);
  state_.aerial_scale = std::max(finite_or(s.aerial_scale, 1.f), 0.f);
  state_.star_visibility = smooth01(-2.f, -14.f, c.sun_elevation);

  SkyLight lights[2];
  for (int i = 0; i < 3; ++i) {
    lights[0].dir[i] = c.sun_dir[i]; lights[0].illuminance[i] = sun_i;
    lights[1].dir[i] = c.moon_dir[i]; lights[1].illuminance[i] = moon_i;
  }
  light_at(luts_, state_.altitude_km, lights[0], state_.sun_ground);
  light_at(luts_, state_.altitude_km, lights[1], state_.moon_ground);

  // ambient: only when the lights have moved / changed enough to notice
  auto moved = [](const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] < 0.99999f; };   // ~0.25 degrees
  auto changed = [](float a, float b) { return std::fabs(a - b) > 0.005f * std::max(std::fabs(b), 1e-4f); };
  if (rebuilt || moved(c.sun_dir, last_sun_) || moved(c.moon_dir, last_moon_) || changed(sun_i, last_sun_light_) || changed(moon_i, last_moon_light_)) {
    sky_ambient_sh(luts_, state_.altitude_km, lights, 2, state_.sh, 12);
    ++ambient_builds_;
    for (int i = 0; i < 3; ++i) { last_sun_[i] = c.sun_dir[i]; last_moon_[i] = c.moon_dir[i]; }
    last_sun_light_ = sun_i;
    last_moon_light_ = moon_i;
  }

  // the driven light: the sun until it is just under the horizon, then the moon while it is up
  state_.light = Entity{};
  state_.moon_drives_light = c.sun_elevation < -1.f && c.moon_elevation > 0.f;
  if (!s.drive_light) return;
  world.each<::ignis::Light, Transform>([&](Entity le, ::ignis::Light& l, Transform&) {
    if (!state_.light.valid() && l.type == uint32_t(LightType::Directional)) state_.light = le;
  });
  if (!state_.light.valid()) return;
  ::ignis::Light* l = world.get<::ignis::Light>(state_.light);
  Transform* t = world.get<Transform>(state_.light);
  const float* dir = state_.moon_drives_light ? c.moon_dir : c.sun_dir;
  const float* g = state_.moon_drives_light ? state_.moon_ground : state_.sun_ground;
  rotation_towards(dir, t->rotation);
  const float m = std::max(g[0], std::max(g[1], g[2]));
  l->intensity = m;
  if (m > 1e-6f)
    for (int i = 0; i < 3; ++i) l->color[i] = g[i] / m;
}

}  // namespace ignis::sky
