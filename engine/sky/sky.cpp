#include "sky/sky.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>

#include "scene/transform.h"

namespace ignis::sky {
namespace {
constexpr float kPiF = 3.14159265358979f;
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
                           F(mie, F32), F(mie_g, F32), F(ozone, F32), F(ground_albedo, F32), F(altitude, F32), F(aerial_scale, F32), F(drive_light, U32),
                           F(auto_exposure, U32), F(exposure_bias, F32), F(exposure_min, F32), F(exposure_max, F32), F(adapt_speed, F32), F(light_shafts, F32)});
#undef F
  c.clouds = register_cloud_components(world, schema).clouds;
  c.weather = register_weather_components(world, schema).weather;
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
  frame_dt_ = std::isfinite(dt) ? std::min(std::max(dt, 0.f), 1.f) : 0.f;
  twinkle_clock_ += double(frame_dt_);   // real time, also while the sky's clock stands still
  const Entity e = first_sky(world);
  if (!e.valid()) {
    state_ = SkyState{};
    return;
  }
  Sky s = *world.get<Sky>(e);
  state_.active = true;
  const float speed = std::isnan(speed_override_) ? s.time_speed : speed_override_;
  if (advance && std::isfinite(dt) && dt > 0.f) elapsed_ += double(dt) * double(std::clamp(finite_or(speed, 0.f), -1e6f, 1e6f));
  update_weather(world, advance);
  if (state_.weather_active) {   // haze in steps, so a blend rebuilds the atmosphere tables only now and then
    const float haze = std::round(std::clamp(state_.weather_values.haze, 0.f, 20.f) / kWeatherHazeStep) * kWeatherHazeStep;
    s.mie = finite_or(s.mie, 1.f) * haze;
  }

  const AtmosphereParams ap = atmosphere_from(s);
  bool rebuilt = false;
  if (pending_luts_.valid() && pending_luts_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    luts_ = pending_luts_.get();
    ++lut_builds_;
    rebuilt = true;
  }
  if (!luts_->valid() || !(luts_->params == ap)) {
    if (async_ && luts_->valid()) {   // a change (weather haze, an edit): build on a worker, keep showing the old tables until then
      if (!pending_luts_.valid())
        pending_luts_ = std::async(std::launch::async, [ap]() {
          auto l = std::make_shared<AtmosphereLuts>();
          build_luts(ap, l.get());
          return l;
        });
    } else {
      if (pending_luts_.valid()) pending_luts_.wait();   // superseded
      pending_luts_ = {};
      auto l = std::make_shared<AtmosphereLuts>();   // a new table: a build running on a worker keeps the old one
      build_luts(ap, l.get());
      luts_ = std::move(l);
      ++lut_builds_;
      rebuilt = true;
    }
  }

  state_.now = civil_time_of(s, elapsed_);
  state_.celestial = compute_celestial(state_.now, place_of(s));
  const Celestial& c = state_.celestial;
  for (int i = 0; i < 3; ++i) { state_.sun_dir[i] = c.sun_dir[i]; state_.moon_dir[i] = c.moon_dir[i]; }
  const float sun_i = std::max(finite_or(s.sun_intensity, 3.2f), 0.f);
  const float moon_i = sun_i * std::max(finite_or(s.moon_intensity, 0.05f), 0.f) * c.moon_illuminated;
  for (int i = 0; i < 3; ++i) { state_.sun_illuminance[i] = sun_i; state_.moon_illuminance[i] = moon_i; }
  state_.altitude_km = std::min(std::max(finite_or(s.altitude, 0.f), 0.f), 90000.f) * 0.001f;
  state_.sun_size = std::min(std::max(finite_or(s.sun_size, 1.f), 0.f), 50.f);
  state_.star_intensity = std::max(finite_or(s.star_intensity, 1.f), 0.f);
  state_.aerial_scale = std::min(std::max(finite_or(s.aerial_scale, 1.f), 0.f), 1000.f);
  state_.star_visibility = smooth01(-2.f, -14.f, c.sun_elevation);
  state_.auto_exposure = s.auto_exposure != 0;
  state_.exposure_bias = std::min(std::max(finite_or(s.exposure_bias, 0.f), -20.f), 20.f);
  state_.exposure_min = std::min(std::max(finite_or(s.exposure_min, -4.f), -20.f), 20.f);
  state_.exposure_max = std::min(std::max(finite_or(s.exposure_max, 6.f), state_.exposure_min), 20.f);
  state_.adapt_speed = std::min(std::max(finite_or(s.adapt_speed, 1.5f), 0.01f), 100.f);
  state_.light_shafts = std::min(std::max(finite_or(s.light_shafts, 0.5f), 0.f), 1.f);
  if (state_.weather_active) state_.exposure_bias = std::clamp(state_.exposure_bias + state_.weather_values.exposure, -20.f, 20.f);

  SkyLight lights[2];
  for (int i = 0; i < 3; ++i) {
    lights[0].dir[i] = c.sun_dir[i]; lights[0].illuminance[i] = sun_i;
    lights[1].dir[i] = c.moon_dir[i]; lights[1].illuminance[i] = moon_i;
  }
  light_at(*luts_, state_.altitude_km, lights[0], state_.sun_ground);
  light_at(*luts_, state_.altitude_km, lights[1], state_.moon_ground);

  // the sky images (and the ambient light): only when the lights have moved / changed enough to notice
  auto moved = [](const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] < 0.99999f; };   // ~0.25 degrees
  auto changed = [](float a, float b) { return std::fabs(a - b) > 0.005f * std::max(std::fabs(b), 1e-4f); };
  if (rebuilt || moved(c.sun_dir, last_sun_) || moved(c.moon_dir, last_moon_) || changed(sun_i, last_sun_light_) || changed(moon_i, last_moon_light_) ||
      std::fabs(state_.altitude_km - last_altitude_) > 1e-4f) {
    want_products_ = true;
    for (int i = 0; i < 3; ++i) { last_sun_[i] = c.sun_dir[i]; last_moon_[i] = c.moon_dir[i]; }
    last_sun_light_ = sun_i;
    last_moon_light_ = moon_i;
    last_altitude_ = state_.altitude_km;
  }
  if (pending_.valid() && (!async_ || pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) finish_products(pending_.get());
  if (want_products_ && !pending_.valid()) {
    want_products_ = false;
    std::shared_ptr<const AtmosphereLuts> l = luts_;
    const float h = state_.altitude_km;
    const SkyLight ls[2] = {lights[0], lights[1]};
    if (async_ && products_) {
      pending_ = std::async(std::launch::async, [l, h, ls]() { return build_sky_products(*l, h, ls); });
    } else {
      finish_products(build_sky_products(*l, h, ls));
    }
  }
  // the driven light: the sun until it is just under the horizon, then the moon while it is up
  state_.moon_drives_light = c.sun_elevation < -1.f && c.moon_elevation > 0.f;
  // clouds: drift with the wind while the clock runs; the driven light's path through them above the origin
  {
    const Clouds* found = nullptr;
    world.each<Clouds>([&](Entity, Clouds& x) { if (!found) found = &x; });
    Clouds weathered;   // the weather's clouds: its values over the component's (volumetric defaults without one)
    if (state_.weather_active) {
      if (found) weathered = *found;
      const WeatherValues& wv = state_.weather_values;
      weathered.coverage = wv.coverage;
      weathered.density = wv.density;
      weathered.altitude = wv.altitude;
      weathered.thickness = wv.thickness;
      weathered.detail = wv.detail;
      weathered.type = wv.type;
    }
    const Clouds* cl = state_.weather_active ? &weathered : found;
    if (cl) {
      if (advance && frame_dt_ > 0.f) {
        const float a = finite_or(cl->wind_direction, 0.f) * (kPiF / 180.f), sp = std::clamp(finite_or(cl->wind_speed, 0.f), -500.f, 500.f);
        const float ws = std::clamp(finite_or(cl->wind_scale, 3.f), -100.f, 100.f);
        const float tile = kCloudTileMetres * std::clamp(finite_or(cl->scale, 1.f), 0.01f, 100.f);
        const float v[2] = {std::cos(a) * sp + wind_[0] * ws, std::sin(a) * sp + wind_[1] * ws};
        for (int i = 0; i < 2; ++i) {
          // the shaders move the pattern against the offset: (x + offset) / tile, so drifting along v subtracts
          cloud_offset_[i] = std::fmod(cloud_offset_[i] - v[i] * frame_dt_, tile);
          if (!std::isfinite(cloud_offset_[i])) cloud_offset_[i] = 0.f;
        }
      }
      state_.clouds = cloud_params_from(*cl, cloud_offset_);
    } else {
      state_.clouds = CloudParams{};
    }
    const float origin[3] = {0.f, 0.f, 0.f};
    state_.cloud_transmittance = cloud_transmittance(state_.clouds, origin, state_.moon_drives_light ? c.moon_dir : c.sun_dir);
    cloud_sky_cover(state_.clouds, origin, &state_.cloud_cover, &state_.cloud_through);
  }
  fill_frame();

  state_.light = Entity{};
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
  float m = std::max(g[0], std::max(g[1], g[2]));
  l->intensity = m;
  // clouds dim it: per pixel through the cloud shadows (shadow strength), evenly by the transmittance above the origin for the rest
  if (state_.clouds.mode != CloudMode::Off) l->intensity *= state_.cloud_transmittance + (1.f - state_.cloud_transmittance) * state_.clouds.shadow;
  if (m > 1e-6f)
    for (int i = 0; i < 3; ++i) l->color[i] = g[i] / m;
}

namespace {
std::atomic<uint64_t> g_products_id{1};
void put_rgba16f(TextureData* t, uint32_t w, uint32_t h, const std::vector<float>& rgba) {
  t->width = w;
  t->height = h;
  t->srgb = false;
  t->half_float = true;
  t->mips.assign(1, std::vector<uint8_t>(size_t(w) * h * 8));
  auto* hp = reinterpret_cast<uint16_t*>(t->mips[0].data());
  for (size_t i = 0; i < size_t(w) * h * 4; ++i) hp[i] = float_to_half(std::isfinite(rgba[i]) ? std::min(std::max(rgba[i], 0.f), 60000.f) : 0.f);
}
constexpr float kAerialRangeKm = 32.f;
}  // namespace

void sky_view_uv(const float d[3], float* u, float* v) {
  const float lat = std::asin(std::min(std::max(d[1], -1.f), 1.f));
  *u = std::atan2(d[0], -d[2]) / (2.f * kPiF) + 0.5f;
  const float x = std::sqrt(std::fabs(lat) / (0.5f * kPiF));
  *v = 0.5f + 0.5f * (lat < 0.f ? -x : x);
}

void sky_view_dir(float u, float v, float d[3]) {
  const float x = v * 2.f - 1.f;
  const float lat = (x < 0.f ? -x * x : x * x) * 0.5f * kPiF;
  const float phi = (u - 0.5f) * 2.f * kPiF;
  d[0] = std::cos(lat) * std::sin(phi);
  d[1] = std::sin(lat);
  d[2] = -std::cos(lat) * std::cos(phi);
}

std::shared_ptr<SkyProducts> build_sky_products(const AtmosphereLuts& luts, float height_km, const SkyLight lights[2]) {
  auto p = std::make_shared<SkyProducts>();
  p->id = g_products_id++;
  // ---- the sky view
  const uint32_t W = SkyFrame::kSkyViewW, H = SkyFrame::kSkyViewH;
  std::vector<float> view(size_t(W) * H * 4, 0.f);
  for (uint32_t y = 0; y < H; ++y)
    for (uint32_t x = 0; x < W; ++x) {
      float d[3];
      sky_view_dir((float(x) + 0.5f) / float(W), (float(y) + 0.5f) / float(H), d);
      float* o = &view[(size_t(y) * W + x) * 4];
      sky_radiance(luts, height_km, d, lights, 2, 1e9f, false, o, nullptr, 24);   // no lit ground: below the horizon fades through haze to dark
      o[3] = 1.f;
    }
  put_rgba16f(&p->view_lut, W, H, view);
  // ---- aerial perspective: march once per direction, record at each slice
  const uint32_t N = SkyFrame::kAerialDirs, S = SkyFrame::kAerialSlices;
  std::vector<float> aer(size_t(N) * S * N * 4, 0.f);
  const float r0 = luts.params.bottom_radius + std::max(height_km, 0.001f);
  for (uint32_t y = 0; y < N; ++y)
    for (uint32_t x = 0; x < N; ++x) {
      float d[3];
      sky_view_dir((float(x) + 0.5f) / float(N), (float(y) + 0.5f) / float(N), d);
      float L[3] = {0, 0, 0}, T[3] = {1, 1, 1};
      float t_prev = 0.f;
      for (uint32_t s = 0; s < S; ++s) {
        const float f = (float(s) + 1.f) / float(S);
        const float t_end = kAerialRangeKm * f * f;
        for (int k = 0; k < 2; ++k) {   // two steps per slice
          const float t1 = t_prev + (t_end - t_prev) * 0.5f;
          const float dt = t1 - t_prev, t = 0.5f * (t_prev + t1);
          const float pos[3] = {d[0] * t, r0 + d[1] * t, d[2] * t};
          float Sc[3], ext[3];
          inscatter_point(luts, pos, d, lights, 2, Sc, ext);
          for (int c = 0; c < 3; ++c) {
            const float st = std::exp(-ext[c] * dt);
            L[c] += T[c] * Sc[c] * (1.f - st) / ext[c];
            T[c] *= st;
          }
          t_prev = t1;
        }
        t_prev = t_end;
        float* o = &aer[(size_t(y) * N * S + size_t(s) * N + x) * 4];
        o[0] = L[0]; o[1] = L[1]; o[2] = L[2];
        o[3] = (T[0] + T[1] + T[2]) / 3.f;
      }
    }
  put_rgba16f(&p->aerial_lut, N * S, N, aer);
  // ---- a small environment map for ambient light and reflections (from the sky view: no sun / moon discs, the lights do those)
  const uint32_t EW = 128, EH = 64;
  std::vector<float> eq(size_t(EW) * EH * 3);
  for (uint32_t y = 0; y < EH; ++y)
    for (uint32_t x = 0; x < EW; ++x) {
      const float th = (float(y) + 0.5f) / float(EH) * kPiF, ph = ((float(x) + 0.5f) / float(EW) - 0.5f) * 2.f * kPiF;
      const float d[3] = {std::sin(th) * std::sin(ph), std::cos(th), -std::sin(th) * std::cos(ph)};
      if (d[1] < 0.f) {   // below the horizon the lighting sees the lit ground (bounce light)
        sky_radiance(luts, height_km, d, lights, 2, 1e9f, true, &eq[(size_t(y) * EW + x) * 3], nullptr, 16);
        continue;
      }
      float u, v;
      sky_view_uv(d, &u, &v);
      // bilinear in the view table
      const float fx = u * float(W) - 0.5f, fy = std::min(std::max(v * float(H) - 0.5f, 0.f), float(H - 1));
      const int x0 = int(std::floor(fx)), y0 = int(fy), y1 = std::min(y0 + 1, int(H) - 1);
      const float ax = fx - float(x0), ay = fy - float(y0);
      const uint32_t xa = uint32_t((x0 % int(W) + int(W)) % int(W)), xb = (xa + 1) % W;
      for (int c = 0; c < 3; ++c) {
        auto at = [&](uint32_t xx, int yy) { return view[(size_t(yy) * W + xx) * 4 + size_t(c)]; };
        const float top = at(xa, y0) + (at(xb, y0) - at(xa, y0)) * ax, bot = at(xa, y1) + (at(xb, y1) - at(xa, y1)) * ax;
        eq[(size_t(y) * EW + x) * 3 + size_t(c)] = top + (bot - top) * ay;
      }
    }
  p->env = make_environment_map(eq.data(), EW, EH, "sky");
  return p;
}

SkySystem::~SkySystem() {
  if (pending_.valid()) pending_.wait();
  if (pending_luts_.valid()) pending_luts_.wait();
}

void SkySystem::finish_products(std::shared_ptr<SkyProducts> p) {
  if (!p) return;
  products_ = std::move(p);
  std::memcpy(state_.sh, products_->env->sh, sizeof state_.sh);
  ++ambient_builds_;
}

void SkySystem::fill_frame() {
  if (!products_) return;
  SkyFrame& f = frame_;
  f.lut_id = products_->id;
  f.view_lut = &products_->view_lut;
  f.aerial_lut = &products_->aerial_lut;
  std::memset(f.v, 0, sizeof f.v);
  const Celestial& c = state_.celestial;
  // discs: the light that reaches the eye spread over the disc's solid angle (capped so bloom stays sane), the moon's lit by the sun in the shader
  const float sun_r = 0.004654f * std::max(state_.sun_size, 0.05f), moon_r = 0.004521f * std::max(state_.sun_size, 0.05f);
  const float sun_omega = 2.f * kPiF * (1.f - std::cos(sun_r)), moon_omega = 2.f * kPiF * (1.f - std::cos(moon_r));
  for (int i = 0; i < 3; ++i) {
    f.v[i] = c.sun_dir[i];
    f.v[4 + i] = std::min(state_.sun_ground[i] / sun_omega, 2000.f);
    f.v[8 + i] = c.moon_dir[i];
    f.v[12 + i] = std::min(state_.moon_ground[i] / std::max(c.moon_illuminated, 0.02f) / moon_omega * 2.f, 200.f);   // a full moon's brightness, per lit texel
  }
  f.v[3] = std::cos(sun_r);
  f.v[11] = std::cos(moon_r);
  f.v[18] = 0.001f * state_.aerial_scale;
  f.v[19] = kAerialRangeKm;
  for (int i = 0; i < 3; ++i) { f.v[20 + i] = c.star_rotation[i]; f.v[24 + i] = c.star_rotation[3 + i]; f.v[28 + i] = c.star_rotation[6 + i]; }
  f.v[23] = state_.star_intensity * state_.star_visibility;
  f.v[15] = float(std::fmod(twinkle_clock_, 3600.0));   // the stars' twinkle
  f.v[55] = state_.weather_active ? std::clamp(state_.weather_values.haze, 0.f, 20.f) : 1.f;   // haze: how much the air dims the stars
  // clouds
  const CloudParams& cp = state_.clouds;
  f.cloud_noise = nullptr;
  f.cloud_detail = nullptr;
  f.cloud_noise_id = 0;
  f.cloud_resolution = 0;
  f.cloud_temporal = false;
  f.light_shafts = state_.light_shafts;
  if (cp.mode != CloudMode::Off) {
    f.cloud_resolution = cp.resolution;
    f.cloud_temporal = cp.temporal;
    f.cloud_noise = &cloud_noise();
    f.cloud_detail = &cloud_detail_noise();
    f.cloud_noise_id = kCloudNoiseId;
    f.v[32] = float(uint32_t(cp.mode));
    f.v[33] = cp.coverage;
    f.v[34] = cp.sigma;
    f.v[36] = cp.base;
    f.v[37] = cp.thickness;
    f.v[38] = cp.inv_tile;
    f.v[39] = cp.shadow;
    f.v[40] = cp.offset[0];
    f.v[41] = cp.offset[1];
    f.v[42] = cp.detail;
    f.v[43] = float(cp.quality);
    f.v[27] = state_.cloud_cover;     // [6].w
    f.v[31] = state_.cloud_through;   // [7].w
    float y[9];
    const float up[3] = {0.f, 1.f, 0.f};
    sh_basis(up, y);
    for (int k = 0; k < 3; ++k) {
      float a = 0.f;
      for (int i = 0; i < 9; ++i) a += state_.sh[3 * i + k] * y[i];
      f.v[44 + k] = std::max(a, 0.f);
    }
    {   // under a closed deck the clouds are lit by light scattered inside them, not by the blue sky: towards grey as the coverage grows
      const float lum = 0.2126f * f.v[44] + 0.7152f * f.v[45] + 0.0722f * f.v[46];
      const float k = 0.85f * cp.coverage * std::sqrt(cp.coverage);
      for (int i = 0; i < 3; ++i) f.v[44 + i] += (lum - f.v[44 + i]) * k;
    }
    const bool moon = state_.moon_drives_light;
    const float* g = moon ? state_.moon_ground : state_.sun_ground;
    const float* d = moon ? c.moon_dir : c.sun_dir;
    for (int k = 0; k < 3; ++k) { f.v[48 + k] = g[k]; f.v[52 + k] = d[k]; }
    if (moon) {   // moonlight on the clouds: as bright, but seen with night vision, a cool grey-blue rather than the low moon's orange
      const float lum = 0.2126f * g[0] + 0.7152f * g[1] + 0.0722f * g[2];
      const float tint[3] = {0.74f, 0.86f, 1.12f};   // luminance 0.853: divided out to keep the brightness
      for (int k = 0; k < 3; ++k) f.v[48 + k] += (lum * tint[k] / 0.8533f - f.v[48 + k]) * 0.8f;
    }
    f.v[51] = cp.type;
  }
}

void SkySystem::update_weather(World& world, bool advance) {
  const Weather* w = nullptr;
  world.each<Weather>([&](Entity, Weather& x) { if (!w) w = &x; });
  const float override_seconds = weather_override_;
  weather_override_ = -1.f;
  if (!w) {
    weather_seen_ = false;
    state_.weather_active = false;
    state_.weather_drives_wind = false;
    state_.weather[0] = state_.weather_from[0] = 0;
    state_.weather_progress = 1.f;
    return;
  }
  char name[sizeof(Weather::preset)];
  std::memcpy(name, w->preset, sizeof name);
  name[sizeof name - 1] = 0;
  const WeatherPreset* p = find_weather_preset(name);
  if (!weather_seen_) {   // the first frame with weather: show it at once
    weather_seen_ = true;
    weather_now_ = p ? p->v : WeatherValues{};
    weather_from_ = weather_to_ = weather_now_;
    weather_t_ = 1.f;
    std::memcpy(weather_target_, p ? name : "", p ? sizeof name : 1);
    state_.weather_from[0] = 0;
  } else if (p && std::strcmp(name, weather_target_) != 0) {   // a new preset: blend from what the sky shows now
    std::memcpy(state_.weather_from, weather_target_, sizeof weather_target_);
    std::memcpy(weather_target_, name, sizeof name);
    weather_from_ = weather_now_;
    weather_to_ = p->v;
    const float d = std::clamp(finite_or(override_seconds >= 0.f ? override_seconds : w->transition, 60.f), 0.f, 1e6f);
    if (advance && d > 0.f) {
      weather_t_ = 0.f;
      weather_duration_ = d;
    } else {
      weather_t_ = 1.f;   // outside play (the editor) or without a transition: at once
    }
  }
  if (advance && weather_t_ < 1.f && frame_dt_ > 0.f) weather_t_ = std::min(1.f, weather_t_ + frame_dt_ / std::max(weather_duration_, 1e-6f));
  const float e = weather_t_ * weather_t_ * (3.f - 2.f * weather_t_);
  weather_now_ = blend_weather(weather_from_, weather_to_, e);
  state_.weather_active = true;
  std::memcpy(state_.weather, weather_target_, sizeof weather_target_);
  state_.weather_progress = weather_t_;
  state_.weather_values = weather_now_;
  state_.weather_drives_wind = w->drive_wind != 0;
}

bool SkySystem::set_clock(World& world, float hours) {
  const Entity e = first_sky(world);
  if (!e.valid() || !std::isfinite(hours)) return false;
  hours = std::clamp(hours, 0.f, 24.f);
  const CivilTime now = civil_time_of(*world.get<Sky>(e), elapsed_);
  elapsed_ += (double(hours) - now.hours) * 3600.0;
  return true;
}

bool SkySystem::set_weather(World& world, const char* preset, float seconds) {
  const Entity e = first_sky(world);
  if (!e.valid() || !find_weather_preset(preset)) return false;
  Weather* w = nullptr;
  world.each<Weather>([&](Entity, Weather& x) { if (!w) w = &x; });
  if (!w) {
    world.add<Weather>(e, Weather{});
    w = world.get<Weather>(e);
    if (!w) return false;
    // blend from the clouds the scene has now (no clouds: a clear sky)
    WeatherValues v;
    v.coverage = 0.f;
    const Clouds* c = nullptr;
    world.each<Clouds>([&](Entity, Clouds& x) { if (!c) c = &x; });
    if (c) {
      v.coverage = c->mode ? finite_or(c->coverage, 0.45f) : 0.f;
      v.density = finite_or(c->density, 1.f);
      v.altitude = finite_or(c->altitude, 1500.f);
      v.thickness = finite_or(c->thickness, 1200.f);
      v.detail = finite_or(c->detail, 0.5f);
      v.type = std::clamp(finite_or(c->type, 2.f), 0.f, 3.f);
    }
    weather_seen_ = true;
    weather_now_ = weather_from_ = weather_to_ = v;
    weather_t_ = 1.f;
    weather_target_[0] = 0;
  }
  std::memset(w->preset, 0, sizeof w->preset);
  std::strncpy(w->preset, preset, sizeof w->preset - 1);
  weather_override_ = std::isfinite(seconds) ? seconds : -1.f;
  return true;
}

void SkySystem::apply(SceneRenderOptions* ro) const {
  const SkyFrame* f = frame();
  if (!f) return;
  ro->sky = f;
  ro->env.map = products_->env.get();
  ro->env.rotation = 0.f;
  ro->env.intensity = 1.f;   // the clouds' part of the ambient light and the reflections is in the shaders ([6].w, [7].w)
  ro->env.draw_background = true;
  const bool moon = state_.moon_drives_light;
  const float* g = moon ? state_.moon_ground : state_.sun_ground;
  const float* d = moon ? state_.moon_dir : state_.sun_dir;
  ro->auto_exposure = state_.auto_exposure;
  ro->ae_bias = state_.exposure_bias;
  ro->ae_min_ev = state_.exposure_min;
  ro->ae_max_ev = state_.exposure_max;
  ro->ae_speed = state_.adapt_speed;
  ro->frame_dt = frame_dt_;
  ro->env.sun_override_set = true;
  for (int i = 0; i < 3; ++i) { ro->env.sun_override_dir[i] = -d[i]; ro->env.sun_override_radiance[i] = g[i]; }
}

}  // namespace ignis::sky
