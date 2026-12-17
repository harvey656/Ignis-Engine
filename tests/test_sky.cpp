// Lumina sky, step 1: calendar, sun / moon / star positions, the atmosphere model (tables, radiance, ambient) and SkySystem.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <algorithm>

#include "check.h"
#include "render/env_map.h"
#include "render/scene_view.h"
#include "scene/transform.h"
#include "sky/sky.h"
#include "terrain/wind.h"
using namespace ignis;
using namespace ignis::sky;

static bool near(double a, double b, double e) { return std::fabs(a - b) < e; }
static float lum(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

int main() {
  // ---- calendar
  {
    CHECK(near(julian_day(CivilTime{2000, 1, 1, 12.0, 0.f}), 2451545.0, 1e-9));
    CHECK(near(julian_day(CivilTime{1987, 1, 27, 0.0, 0.f}), 2446822.5, 1e-9));   // Meeus example 7.a
    CHECK(near(julian_day(CivilTime{2024, 3, 1, 0.0, 0.f}) - julian_day(CivilTime{2024, 2, 28, 0.0, 0.f}), 2.0, 1e-9));   // a leap year
    CHECK(near(julian_day(CivilTime{2026, 6, 21, 14.0, 2.f}), julian_day(CivilTime{2026, 6, 21, 12.0, 0.f}), 1e-9));        // time zones
    const CivilTime t = civil_from_julian(julian_day(CivilTime{2026, 12, 31, 23.5, 1.f}) + 1.0 / 24.0, 1.f);
    CHECK(t.year == 2027 && t.month == 1 && t.day == 1 && near(t.hours, 0.5, 1e-6));
  }
  // ---- the sun
  {
    // Greenwich at the June 2024 solstice, 12:00 UTC: solar noon is about 12:02, elevation 90 - 51.48 + 23.44
    const Celestial c = compute_celestial(CivilTime{2024, 6, 20, 12.0, 0.f}, Place{51.4769f, 0.f, 0.f});
    std::printf("greenwich solstice noon: elevation %.2f azimuth %.2f\n", c.sun_elevation, c.sun_azimuth);
    CHECK(near(c.sun_elevation, 61.96, 0.2) && near(c.sun_azimuth, 180.0, 2.0));
    CHECK(c.sun_dir[2] > 0.4f && std::fabs(c.sun_dir[0]) < 0.05f);   // due south = +Z
    // the afternoon sun is in the west (-X), the morning sun in the east
    CHECK(compute_celestial(CivilTime{2024, 6, 20, 16.0, 0.f}, Place{51.4769f, 0.f, 0.f}).sun_dir[0] < -0.3f);
    CHECK(compute_celestial(CivilTime{2024, 6, 20, 8.0, 0.f}, Place{51.4769f, 0.f, 0.f}).sun_dir[0] > 0.3f);
    // turning the world: with north on +X, south is -X
    CHECK(compute_celestial(CivilTime{2024, 6, 20, 12.0, 0.f}, Place{51.4769f, 0.f, 90.f}).sun_dir[0] < -0.4f);
    // the equator at the March equinox: overhead at noon (within the equation of time), rising at 6 and setting at 18 (solar)
    const Place eq{0.f, 0.f, 0.f};
    CHECK(compute_celestial(CivilTime{2024, 3, 20, 12.12, 0.f}, eq).sun_elevation > 88.5f);
    CHECK(near(compute_celestial(CivilTime{2024, 3, 20, 6.12, 0.f}, eq).sun_elevation, 0.0, 0.6));
    CHECK(near(compute_celestial(CivilTime{2024, 3, 20, 18.12, 0.f}, eq).sun_elevation, 0.0, 0.6));
    // longitude moves the clock: 15 degrees east is an hour earlier in UTC
    const float a = compute_celestial(CivilTime{2024, 9, 1, 10.0, 0.f}, Place{40.f, 15.f, 0.f}).sun_elevation;
    const float b = compute_celestial(CivilTime{2024, 9, 1, 11.0, 0.f}, Place{40.f, 0.f, 0.f}).sun_elevation;
    CHECK(near(a, b, 0.1));
    // southern hemisphere midsummer noon sun is in the north (-Z)
    CHECK(compute_celestial(CivilTime{2024, 12, 21, 12.0, 0.f}, Place{-35.f, 0.f, 0.f}).sun_dir[2] < -0.1f);
  }
  // ---- the moon: phases of January 2024 and its place opposite the sun when full
  {
    const Place p{45.f, 0.f, 0.f};
    const Celestial full = compute_celestial(CivilTime{2024, 1, 25, 17.9, 0.f}, p);
    const Celestial fresh = compute_celestial(CivilTime{2024, 1, 11, 11.95, 0.f}, p);
    const Celestial first = compute_celestial(CivilTime{2024, 1, 18, 3.9, 0.f}, p);
    std::printf("moon: full %.3f (phase %.3f), new %.3f, first quarter %.3f (phase %.3f)\n", full.moon_illuminated, full.moon_phase,
                fresh.moon_illuminated, first.moon_illuminated, first.moon_phase);
    CHECK(full.moon_illuminated > 0.98f && near(full.moon_phase, 0.5, 0.02));
    CHECK(fresh.moon_illuminated < 0.02f);
    CHECK(near(first.moon_illuminated, 0.5, 0.05) && near(first.moon_phase, 0.25, 0.02));
    const float d = full.sun_dir[0] * full.moon_dir[0] + full.sun_dir[1] * full.moon_dir[1] + full.sun_dir[2] * full.moon_dir[2];
    CHECK(d < -0.99f);
  }
  // ---- stars: Polaris stands at the latitude, due north; the rotation matrix agrees with the direct transform
  {
    const CivilTime t{2026, 2, 3, 21.0, 0.f};
    const Place p{45.f, 10.f, 0.f};
    float dir[3], el = 0, az = 0;
    equatorial_to_world(37.95, 89.264, julian_day(t), p, dir, &el, &az);
    CHECK(near(el, 45.0, 1.0) && (az < 2.f || az > 358.f) && dir[2] < -0.6f);
    const Celestial c = compute_celestial(t, p);
    const double ra = 279.23 * 3.14159265358979 / 180, dec = 38.78 * 3.14159265358979 / 180;   // Vega
    const float e[3] = {float(std::cos(dec) * std::cos(ra)), float(std::cos(dec) * std::sin(ra)), float(std::sin(dec))};
    float w[3];
    for (int i = 0; i < 3; ++i) w[i] = c.star_rotation[i] * e[0] + c.star_rotation[3 + i] * e[1] + c.star_rotation[6 + i] * e[2];
    equatorial_to_world(279.23, 38.78, c.julian_day, p, dir);
    CHECK(near(w[0], dir[0], 1e-4) && near(w[1], dir[1], 1e-4) && near(w[2], dir[2], 1e-4));
  }
  // ---- the atmosphere
  const AtmosphereParams ap;
  AtmosphereLuts luts;
  const auto t0 = std::chrono::steady_clock::now();
  build_luts(ap, &luts);
  std::printf("luts built in %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  {
    // the table against brute force, from the ground and from 30 km, over a range of angles
    float worst = 0.f;
    for (float h : {0.01f, 1.f, 30.f})
      for (float mu : {1.f, 0.5f, 0.2f, 0.05f, 0.f}) {
        float a[3], b[3];
        sample_transmittance(luts, ap.bottom_radius + h, mu, a);
        transmittance_reference(ap, ap.bottom_radius + h, mu, b);
        for (int c = 0; c < 3; ++c) worst = std::max(worst, std::fabs(a[c] - b[c]));
      }
    std::printf("transmittance table error: %.4f\n", worst);
    CHECK(worst < 0.01f);
    float z[3], hz[3];
    transmittance_reference(ap, ap.bottom_radius, 1.f, z);
    transmittance_reference(ap, ap.bottom_radius, 0.02f, hz);
    std::printf("zenith transmittance %.3f %.3f %.3f, near the horizon %.3f %.3f %.3f\n", z[0], z[1], z[2], hz[0], hz[1], hz[2]);
    CHECK(z[0] > z[1] && z[1] > z[2] && near(z[2], 0.76, 0.04) && z[0] > 0.9f);   // blue is scattered most
    CHECK(hz[2] < 0.1f && hz[0] > hz[2] * 4.f);
  }
  {
    // noon: a blue sky, about a few percent of the sun per steradian at the zenith, white-ish sunlight at the ground
    SkyLight sun;
    const float el = 60.f * 3.14159265f / 180.f;
    sun.dir[0] = 0.f; sun.dir[1] = std::sin(el); sun.dir[2] = std::cos(el);
    const float up[3] = {0, 1, 0};
    float zen[3];
    sky_radiance(luts, 0.f, up, &sun, 1, 1e9f, false, zen);
    std::printf("noon zenith radiance %.4f %.4f %.4f\n", zen[0], zen[1], zen[2]);
    CHECK(zen[2] > zen[1] && zen[1] > zen[0]);
    CHECK(lum(zen) > 0.02f * 3.f * 0.2f && lum(zen) < 0.2f * 3.f);
    float g[3];
    light_at(luts, 0.f, sun, g);
    CHECK(g[0] > 2.5f && g[0] < 3.f && g[2] > 0.7f * g[0]);
    // sunset: the sun 2 degrees up is red, so is the sky towards it near the horizon; the sky opposite stays bluer
    SkyLight low;
    const float e2 = 2.f * 3.14159265f / 180.f;
    low.dir[0] = 0.f; low.dir[1] = std::sin(e2); low.dir[2] = std::cos(e2);
    light_at(luts, 0.f, low, g);
    std::printf("sunset sunlight %.3f %.3f %.3f\n", g[0], g[1], g[2]);
    CHECK(g[0] > 2.f * g[2] && g[0] < 3.f);
    const float toward[3] = {0.f, 0.05f, 0.9987f}, away[3] = {0.f, 0.05f, -0.9987f};
    float lt[3], la[3];
    sky_radiance(luts, 0.f, toward, &low, 1, 1e9f, false, lt);
    sky_radiance(luts, 0.f, away, &low, 1, 1e9f, false, la);
    std::printf("sunset horizon towards the sun %.4f %.4f %.4f, away %.4f %.4f %.4f\n", lt[0], lt[1], lt[2], la[0], la[1], la[2]);
    CHECK(lt[0] > lt[2] && lum(lt) > lum(la));
    // below the horizon: the sun gives no light at the ground, the sky dims to nothing
    SkyLight night;
    night.dir[0] = 0.f; night.dir[1] = -0.3f; night.dir[2] = 0.954f;
    light_at(luts, 0.f, night, g);
    CHECK(g[0] == 0.f && g[1] == 0.f && g[2] == 0.f);
    sky_radiance(luts, 0.f, up, &night, 1, 1e9f, false, zen);
    CHECK(lum(zen) < 1e-3f);
    // multiple scattering adds light, but not most of it at noon
    AtmosphereLuts single = luts;
    for (float& v : single.multiscatter) v = 0.f;
    float zs[3];
    sky_radiance(single, 0.f, up, &sun, 1, 1e9f, false, zs);
    sky_radiance(luts, 0.f, up, &sun, 1, 1e9f, false, zen);
    std::printf("zenith luminance single %.4f, with multiple scattering %.4f\n", lum(zs), lum(zen));
    CHECK(lum(zen) > lum(zs) * 1.1f && lum(zen) < lum(zs) * 1.8f);
    // aerial perspective: a short segment barely changes the view, a long one hazes it
    const float flat[3] = {1.f, 0.f, 0.f};
    float near_t[3], far_t[3], ins[3];
    sky_radiance(luts, 0.f, flat, &sun, 1, 0.05f, false, ins, near_t);
    sky_radiance(luts, 0.f, flat, &sun, 1, 20.f, false, ins, far_t);
    CHECK(near_t[1] > 0.99f && far_t[1] < 0.9f && far_t[2] < far_t[0]);
    // ambient: lit from above more than below, bluish, and the irradiance at a fraction of the sun's
    float sh[27];
    sky_ambient_sh(luts, 0.f, &sun, 1, sh, 12);
    const float b_up[9] = {0.282095f, 0.488603f, 0, 0, 0, 0, 0.315392f * -1.f, 0, 0.546274f * -1.f};
    const float b_dn[9] = {0.282095f, -0.488603f, 0, 0, 0, 0, 0.315392f * -1.f, 0, 0.546274f * -1.f};
    float irr_up[3] = {0, 0, 0}, irr_dn[3] = {0, 0, 0};
    for (int i = 0; i < 9; ++i)
      for (int c = 0; c < 3; ++c) { irr_up[c] += sh[3 * i + c] * b_up[i]; irr_dn[c] += sh[3 * i + c] * b_dn[i]; }
    std::printf("ambient (irradiance / pi) up %.4f %.4f %.4f, down %.4f %.4f %.4f\n", irr_up[0], irr_up[1], irr_up[2], irr_dn[0], irr_dn[1], irr_dn[2]);
    // from above: the blue sky; from below: the sunlit grey ground (brighter than the sky: it bounces 30% of the sun)
    CHECK(irr_up[2] > 2.f * irr_up[0] && irr_dn[0] > 0.f && std::fabs(irr_dn[0] - irr_dn[2]) < 0.3f * irr_dn[0]);
    CHECK(lum(irr_up) * 3.14159f > 0.05f * 2.6f && lum(irr_up) * 3.14159f < 0.5f * 2.6f);
  }
  // ---- the system: the time, the date rolling over, the light it drives
  {
    World world;
    SceneSchema schema;
    register_sky_components(world, schema);
    SkySystem ss;
    ss.update(world, 0.016f, true);
    CHECK(!ss.active());
    Transform lt;
    ::ignis::Light light;
    const Entity le = world.create(lt, light);
    Sky s;
    s.year = 2026; s.month = 6; s.day = 21; s.time = 23.5f; s.utc_offset = 2.f; s.latitude = 48.f; s.longitude = 11.f;
    s.time_speed = 3600.f;   // an hour a second
    const Entity se = world.create(s);
    ss.update(world, 0.f, true);
    CHECK(ss.active() && ss.lut_builds() == 1 && ss.state().now.day == 21);
    const uint32_t amb = ss.ambient_builds();
    ss.update(world, 0.f, true);
    CHECK(ss.lut_builds() == 1 && ss.ambient_builds() == amb);   // nothing moved: no rebuilds
    ss.update(world, 1.f, false);
    CHECK(near(ss.elapsed(), 0.0, 1e-9));                            // the editor outside play: the clock stands still
    ss.update(world, 1.f, true);
    CHECK(ss.state().now.day == 22 && near(ss.state().now.hours, 0.5, 1e-4));
    CHECK(ss.state().star_visibility > 0.9f && ss.state().sun_ground[0] == 0.f);
    // midday: the light points along the sun, white-ish and bright
    world.get<Sky>(se)->time = 13.f;
    ss.reset();
    ss.update(world, 0.f, false);
    const SkyState& st = ss.state();
    CHECK(st.light == le && !st.moon_drives_light && st.star_visibility == 0.f);
    const Mat4 m = compose(*world.get<Transform>(le));
    const float fwd[3] = {-m.m[8], -m.m[9], -m.m[10]};   // -Z: where the light shines
    CHECK(near(fwd[0], -st.sun_dir[0], 1e-4) && near(fwd[1], -st.sun_dir[1], 1e-4) && near(fwd[2], -st.sun_dir[2], 1e-4));
    const ::ignis::Light* l = world.get<::ignis::Light>(le);
    std::printf("midday light: intensity %.3f colour %.3f %.3f %.3f, sun elevation %.1f\n", l->intensity, l->color[0], l->color[1], l->color[2],
                st.celestial.sun_elevation);
    CHECK(l->intensity > 2.5f && l->intensity < 3.2f && l->color[2] > 0.75f);
    // a late evening with the moon up drives the moon's light instead; switching drive_light off leaves the light alone
    world.get<Sky>(se)->year = 2024; world.get<Sky>(se)->month = 1; world.get<Sky>(se)->day = 25; world.get<Sky>(se)->time = 23.f;
    world.get<Sky>(se)->utc_offset = 0.f; world.get<Sky>(se)->longitude = 0.f;
    ss.update(world, 0.f, false);
    std::printf("full moon night: moon elevation %.1f, light %.4f\n", ss.state().celestial.moon_elevation, world.get<::ignis::Light>(le)->intensity);
    CHECK(ss.state().moon_drives_light && world.get<::ignis::Light>(le)->intensity > 0.f && world.get<::ignis::Light>(le)->intensity < 0.2f);
    world.get<::ignis::Light>(le)->intensity = 7.f;
    world.get<Sky>(se)->drive_light = 0;
    ss.update(world, 0.f, false);
    CHECK(world.get<::ignis::Light>(le)->intensity == 7.f && !ss.state().light.valid());
    // garbage in the component stays harmless
    Sky* bad = world.get<Sky>(se);
    bad->month = 99; bad->day = 0; bad->time = NAN; bad->latitude = 500.f; bad->rayleigh = -3.f; bad->mie_g = 7.f; bad->time_speed = INFINITY;
    ss.update(world, 1.f, true);
    CHECK(std::isfinite(ss.state().sun_dir[0]) && std::isfinite(ss.state().sh[0]));
    // the schema knows the component (scenes save and load it)
    CHECK(schema.find("Sky") != kInvalidComponent);
  }
  // ---- step 2: the sky images the renderer draws (view table, aerial perspective table, environment map) and the frame it reads
  {
    AtmosphereLuts luts;
    build_luts(AtmosphereParams{}, &luts);
    float sd[3] = {0.f, std::sin(0.4f), -std::cos(0.4f)};   // 23 degrees up, due north
    SkyLight lights[2] = {{{sd[0], sd[1], sd[2]}, {2.6f, 2.6f, 2.6f}}, {{0.f, -1.f, 0.f}, {0.f, 0.f, 0.f}}};
    const auto p = build_sky_products(luts, 0.1f, lights);
    CHECK(p && p->view_lut.width == SkyFrame::kSkyViewW && p->view_lut.height == SkyFrame::kSkyViewH);
    CHECK(p->aerial_lut.width == SkyFrame::kAerialDirs * SkyFrame::kAerialSlices && p->aerial_lut.height == SkyFrame::kAerialDirs);
    CHECK(p->env && p->env->mips() > 0 && p->id != 0);
    // the view table round-trips directions and reads like the reference radiance
    const auto texel = [](const TextureData& t, uint32_t x, uint32_t y, float out[4]) {
      const uint16_t* h = reinterpret_cast<const uint16_t*>(t.mips[0].data()) + (size_t(y) * t.width + x) * 4;
      for (int i = 0; i < 4; ++i) out[i] = half_to_float(h[i]);
    };
    float u, v, d2[3];
    const float up45[3] = {0.5f, 0.70710678f, -0.5f};
    sky_view_uv(up45, &u, &v);
    sky_view_dir(u, v, d2);
    CHECK(near(d2[0], up45[0], 1e-4) && near(d2[1], up45[1], 1e-4) && near(d2[2], up45[2], 1e-4));
    const uint32_t tx = std::min<uint32_t>(uint32_t(u * SkyFrame::kSkyViewW), SkyFrame::kSkyViewW - 1);
    const uint32_t ty = std::min<uint32_t>(uint32_t(v * SkyFrame::kSkyViewH), SkyFrame::kSkyViewH - 1);
    float c[4], ref[3], tr[3];
    texel(p->view_lut, tx, ty, c);
    sky_view_dir((tx + 0.5f) / SkyFrame::kSkyViewW, (ty + 0.5f) / SkyFrame::kSkyViewH, d2);
    sky_radiance(luts, 0.1f, d2, lights, 2, 1e9f, false, ref, tr, 64);
    std::printf("view table %.4f %.4f %.4f vs reference %.4f %.4f %.4f\n", c[0], c[1], c[2], ref[0], ref[1], ref[2]);
    for (int i = 0; i < 3; ++i) CHECK(std::isfinite(c[i]) && near(c[i], ref[i], 0.1 * ref[i] + 1e-3));
    // the aerial table: nothing in front of the camera at the first slice, more air (less transmittance, more light) further away
    float a0[4], a1[4];
    texel(p->aerial_lut, 16, 16, a0);
    texel(p->aerial_lut, 15 * SkyFrame::kAerialDirs + 16, 16, a1);
    std::printf("aerial: near %.4f t %.3f, far %.4f t %.3f\n", a0[2], a0[3], a1[2], a1[3]);
    CHECK(a0[3] > 0.95f && a1[3] < a0[3] && a1[3] > 0.f && a1[2] > a0[2]);
    // the same input builds the same images
    const auto q = build_sky_products(luts, 0.1f, lights);
    CHECK(q->view_lut.mips[0] == p->view_lut.mips[0] && q->aerial_lut.mips[0] == p->aerial_lut.mips[0]);
    // the system hands the renderer a frame, the environment and the default sun
    World world;
    SceneSchema schema;
    register_sky_components(world, schema);
    SkySystem ss;
    SceneRenderOptions ro;
    ss.apply(&ro);
    CHECK(ro.sky == nullptr && !ro.env.draw_background);   // no sky: nothing changes
    Sky s;
    s.year = 2026; s.month = 6; s.day = 21; s.time = 12.f; s.utc_offset = 2.f; s.latitude = 48.f; s.longitude = 11.f;
    world.create(s);
    ss.update(world, 0.f, false);
    ss.apply(&ro);
    CHECK(ro.sky == ss.frame() && ro.sky && ro.env.map == ss.environment() && ro.env.draw_background && ro.env.sun_override_set);
    CHECK(near(ro.sky->v[0], ss.state().sun_dir[0], 1e-6) && near(ro.sky->v[1], ss.state().sun_dir[1], 1e-6) && ro.sky->v[4] > 0.f);
    CHECK(near(ro.env.sun_override_dir[1], -ss.state().sun_dir[1], 1e-6) && ro.sky->lut_id != 0);
    // step 3: auto exposure on by default, with the component's limits and the last update's time step
    CHECK(ro.auto_exposure && ro.ae_min_ev == -4.f && ro.ae_max_ev == 6.f && ro.frame_dt == 0.f);
    world.each<Sky>([](Entity, Sky& k) { k.auto_exposure = 0; k.exposure_min = 3.f; k.exposure_max = -9.f; k.adapt_speed = NAN; });
    ss.update(world, 0.25f, false);
    ss.apply(&ro);
    CHECK(!ro.auto_exposure && ro.ae_max_ev >= ro.ae_min_ev && std::isfinite(ro.ae_speed) && ro.frame_dt == 0.25f);
    world.each<Sky>([](Entity, Sky& k) { k.auto_exposure = 1; k.exposure_min = -4.f; k.exposure_max = 6.f; k.adapt_speed = 1.5f; });
    // an hour later the images are rebuilt (with a new id); async rebuilds land within a few updates
    const uint64_t id0 = ro.sky->lut_id;
    world.each<Sky>([](Entity, Sky& k) { k.time = 13.f; });
    ss.update(world, 0.f, false);
    CHECK(ss.frame()->lut_id != id0);
    ss.set_async(true);
    const uint64_t id1 = ss.frame()->lut_id;
    world.each<Sky>([](Entity, Sky& k) { k.time = 14.f; });
    bool changed = false;
    for (int i = 0; i < 400 && !changed; ++i) {
      ss.update(world, 0.f, false);
      changed = ss.frame()->lut_id != id1;
      if (!changed) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(changed);
    // atmosphere changes (weather haze, edits) build the tables on the worker too: the old ones stay until then
    const uint32_t lb = ss.lut_builds();
    world.each<Sky>([](Entity, Sky& k) { k.mie = 2.f; });
    ss.update(world, 0.f, false);
    CHECK(ss.lut_builds() == lb);
    bool built = false;
    for (int i = 0; i < 400 && !built; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      ss.update(world, 0.f, false);
      Sky now;
      world.each<Sky>([&](Entity, Sky& k) { now = k; });
      built = ss.lut_builds() == lb + 1 && ss.luts().params == atmosphere_from(now);
    }
    CHECK(built);
  }
  // ---- step 4: clouds (noise, shape, shadows, drift, the dimmed light, the frame)
  {
    const TextureData& n = cloud_noise();
    CHECK(n.width == 128 && n.height == 128 && !n.srgb && n.mips.size() == 8);
    Clouds cc;
    const float zero[2] = {0.f, 0.f};
    CloudParams cp = cloud_params_from(cc, zero);
    CHECK(cp.mode == CloudMode::Volume && near(cp.sigma, kCloudSigma, 1e-7) && near(cp.inv_tile, 1.0 / kCloudTileMetres, 1e-12));
    // the pattern tiles
    for (float x : {0.f, 1234.f, -777.f}) CHECK(near(cloud_shape(cp, x, 50.f), cloud_shape(cp, x + kCloudTileMetres, 50.f - 2.f * kCloudTileMetres), 1e-4));
    // more coverage, more cloud; none at 0 (off), nearly all at 1
    auto cloudy = [&](float cov) {
      Clouds c2 = cc;
      c2.coverage = cov;
      const CloudParams q = cloud_params_from(c2, zero);
      int k = 0;
      for (int j = 0; j < 64; ++j)
        for (int i = 0; i < 64; ++i) k += cloud_shape(q, i * 190.f, j * 190.f) > 0.f;
      return k / 4096.f;
    };
    const float f0 = cloudy(0.f), f2 = cloudy(0.2f), f45 = cloudy(0.45f), f8 = cloudy(0.8f), f1 = cloudy(1.f);
    std::printf("cloud cover at coverage 0/0.2/0.45/0.8/1: %.2f %.2f %.2f %.2f %.2f\n", f0, f2, f45, f8, f1);
    CHECK(f0 == 0.f && f2 < f45 && f45 < f8 && f8 <= f1 && f45 > 0.15f && f45 < 0.7f && f1 > 0.97f);
    CHECK(cloud_params_from(Clouds{0}, zero).mode == CloudMode::Off);
    {   // the clouds' own pass: full size by default, half / quarter on request, anything larger clamps to quarter
      CHECK(cp.resolution == 0 && !cp.temporal);
      Clouds r = cc;
      r.resolution = 7;
      r.temporal = 5;
      const CloudParams rp = cloud_params_from(r, zero);
      CHECK(rp.resolution == 2 && rp.temporal);
    }
    // shadows: find a clear and a cloudy spot straight under the deck at noon
    const float up[3] = {0.f, 1.f, 0.f};
    float clear_t = 0.f, cloud_t = 1.f;
    for (int i = 0; i < 400; ++i) {
      const float p[3] = {i * 97.f, 0.f, i * 53.f};
      const float t = cloud_transmittance(cp, p, up);
      clear_t = std::max(clear_t, t);
      cloud_t = std::min(cloud_t, t);
    }
    CHECK(clear_t == 1.f && cloud_t < 0.2f);
    const float above[3] = {0.f, 5000.f, 0.f}, low_sun[3] = {0.f, 0.01f, -0.99995f};
    CHECK(cloud_transmittance(cp, above, up) == 1.f);
    const float at0[3] = {0.f, 0.f, 0.f};
    CHECK(cloud_transmittance(cp, at0, low_sun) == 1.f);   // a sun at the horizon is not shadowed (the shaders agree)
    // how much of the sky the deck hides (the ambient light from the cloud bases), rising with the coverage; nothing from above the deck
    {
      float cov = -1.f, thr = -1.f, cov_lo = 0.f, thr_lo = 0.f, cov_hi = 0.f, thr_hi = 0.f;
      cloud_sky_cover(cloud_params_from(Clouds{0}, zero), at0, &cov, &thr);
      CHECK(cov == 0.f && thr == 0.f);
      Clouds lo = cc, hi = cc;
      lo.coverage = 0.15f;
      hi.coverage = 0.9f;
      cloud_sky_cover(cloud_params_from(lo, zero), at0, &cov_lo, &thr_lo);
      cloud_sky_cover(cloud_params_from(hi, zero), at0, &cov_hi, &thr_hi);
      std::printf("sky hidden by clouds at coverage 0.15 / 0.9: %.2f %.2f (through %.3f %.3f)\n", cov_lo, cov_hi, thr_lo, thr_hi);
      CHECK(cov_lo >= 0.f && cov_lo < cov_hi && cov_hi <= 1.f && cov_hi > 0.5f);
      CHECK(thr_hi > 0.f && thr_hi < 0.2f && thr_lo >= thr_hi * 0.5f);
      cloud_sky_cover(cloud_params_from(hi, zero), above, &cov, &thr);
      CHECK(cov == 0.f && thr == 0.f);
    }
    // cloud types: the rows at whole numbers, blends between, clamped outside 0..3; cumulus keeps the old column (= shape)
    {
      const CloudTypeParams st = cloud_type_params(0.f), cu = cloud_type_params(2.f), cb = cloud_type_params(9.f), mid = cloud_type_params(1.5f);
      CHECK(near(st.top_min, 0.12, 1e-6) && near(cu.top_shape, 1.0, 1e-6) && cu.top_min == 0.f && near(cb.anvil, 1.0, 1e-6));
      CHECK(near(mid.top_shape, 0.65, 1e-6) && cloud_type_params(-3.f).top_min == st.top_min && std::isfinite(cloud_type_params(NAN).billow));
      CHECK(cloud_column(cp, 0.f) == 0.f && near(cloud_column(cp, 0.4f), 0.4, 1e-6) && near(cloud_column(cp, 1.f), 1.0, 1e-6));
      Clouds sc = cc;
      sc.type = 0.f;
      const CloudParams sp = cloud_params_from(sc, zero);
      CHECK(sp.type == 0.f && cloud_column(sp, 1.f) < 0.25f && cloud_column(sp, 0.05f) < cloud_column(sp, 0.3f));   // a thin sheet, no walls
      sc.type = 7.f;
      CHECK(cloud_params_from(sc, zero).type == 3.f);
      // a stratus deck shades less than towering cumulus over the same spot
      float p0[3] = {0.f, 0.f, 0.f}, best = 2.f;
      for (int i = 0; i < 400; ++i) {
        const float p[3] = {i * 97.f, 0.f, i * 53.f};
        const float t = cloud_transmittance(cp, p, up);
        if (t < best) { best = t; p0[0] = p[0]; p0[2] = p[2]; }
      }
      CHECK(best < 0.2f && cloud_transmittance(sp, p0, up) > 0.25f);
    }
    // the 3D noise: an atlas of bordered slices, wrapping in all three axes, trilinear between texel centres
    {
      const TextureData& dn = cloud_detail_noise();
      CHECK(dn.width == kCloud3DSlice * kCloud3DCols && dn.height == kCloud3DSlice * kCloud3DRows && !dn.srgb && !dn.mips.empty());
      float a[4], b[4], lo = 1.f, hi = 0.f;
      bool wraps = true, varies = false, inside = true;
      for (int i = 0; i < 200; ++i) {
        const float p[3] = {i * 0.0371f - 2.f, i * 0.0213f + 0.5f, 1.f - i * 0.0187f};
        const float q[3] = {p[0] + 1.f, p[1] - 2.f, p[2] + 3.f};
        cloud_detail_sample(p, a);
        cloud_detail_sample(q, b);
        for (int c = 0; c < 4; ++c) {
          wraps = wraps && near(a[c], b[c], 2e-3);
          inside = inside && a[c] >= 0.f && a[c] <= 1.f;
        }
        lo = std::min(lo, a[0]); hi = std::max(hi, a[0]);
      }
      varies = hi - lo > 0.3f;
      CHECK(wraps && varies && inside);
      // across the seam of a slice (x = 0 = 1) and between slices (z) the noise is continuous
      float e0[4], e1[4];
      const float s0[3] = {0.9995f, 0.3f, 0.6f}, s1[3] = {0.0005f, 0.3f, 0.6f};
      cloud_detail_sample(s0, e0); cloud_detail_sample(s1, e1);
      const float z0[3] = {0.3f, 0.7f, 0.9995f}, z1[3] = {0.3f, 0.7f, 0.0005f};
      cloud_detail_sample(z0, a); cloud_detail_sample(z1, b);
      bool seam = true;
      for (int c = 0; c < 4; ++c) seam = seam && near(e0[c], e1[c], 0.03) && near(a[c], b[c], 0.03);
      CHECK(seam);
      // the texel at a voxel centre is that voxel: the border repeats the opposite edge
      const uint8_t* m = dn.mips[0].data();
      CHECK(m[(size_t(1) * dn.width + 0) * 4] == m[(size_t(1) * dn.width + kCloud3DSize) * 4] &&
            m[(size_t(1) * dn.width + kCloud3DSize + 1) * 4] == m[(size_t(1) * dn.width + 1) * 4]);
    }
    // the system: drift with the wind (only while the clock runs), the frame, the dimmed light, the brighter ambient
    World world;
    SceneSchema schema;
    register_sky_components(world, schema);
    CHECK(schema.find("Clouds") != kInvalidComponent);
    Transform lt;
    ::ignis::Light light;
    const Entity le = world.create(lt, light);
    Sky s;
    s.year = 2026; s.month = 6; s.day = 21; s.time = 13.f; s.utc_offset = 2.f; s.latitude = 48.f; s.longitude = 11.f;
    Clouds c;
    c.shadow = 0.f;     // dim the light evenly
    c.wind_scale = 3.f;
    const Entity se = world.create(s, c);
    SkySystem ss;
    ss.update(world, 0.f, false);
    const float lit = ss.state().cloud_transmittance;
    CHECK(ss.state().clouds.mode == CloudMode::Volume && ss.frame() && ss.frame()->cloud_noise == &cloud_noise() && ss.frame()->v[32] == 2.f);
    CHECK(near(ss.frame()->v[52], ss.state().sun_dir[0], 1e-6) && ss.frame()->v[48] > 0.f && ss.frame()->v[45] > 0.f);
    float ground[3];
    for (int i = 0; i < 3; ++i) ground[i] = ss.state().sun_ground[i];
    const float full = std::max(ground[0], std::max(ground[1], ground[2]));
    std::printf("clouds over the origin let %.3f of the sun through; light %.3f of %.3f\n", lit, world.get<::ignis::Light>(le)->intensity, full);
    CHECK(near(world.get<::ignis::Light>(le)->intensity, full * lit, 1e-4));
    world.get<Clouds>(se)->shadow = 1.f;   // per pixel instead: the light keeps its strength
    ss.update(world, 0.f, false);
    CHECK(near(world.get<::ignis::Light>(le)->intensity, full, 1e-4));
    ss.set_wind(10.f, -4.f);
    ss.update(world, 1.f, false);
    CHECK(ss.state().clouds.offset[0] == 0.f);
    ss.update(world, 0.5f, true);
    CHECK(near(ss.state().clouds.offset[0], -15.0, 1e-3) && near(ss.state().clouds.offset[1], 6.0, 1e-3));
    world.get<Clouds>(se)->wind_speed = 2.f; world.get<Clouds>(se)->wind_direction = 90.f;   // its own drift, along +Z
    ss.update(world, 1.f, true);
    CHECK(near(ss.state().clouds.offset[0], -45.0, 1e-3) && near(ss.state().clouds.offset[1], 6.0 + 12.0 - 2.0, 1e-3));
    SceneRenderOptions ro;
    ss.apply(&ro);
    CHECK(ro.env.intensity == 1.f);   // the clouds go into the ambient light in the shaders now, not by a brighter environment
    CHECK(ss.state().cloud_cover > 0.f && ss.frame()->v[27] == ss.state().cloud_cover && ss.frame()->v[31] == ss.state().cloud_through);
    CHECK(near(ss.frame()->light_shafts, 0.5, 1e-6));
    // a layer, then off
    world.get<Clouds>(se)->mode = 1;
    ss.update(world, 0.f, false);
    CHECK(ss.frame()->v[32] == 1.f);
    world.get<Clouds>(se)->mode = 0;
    ss.update(world, 0.f, false);
    ss.apply(&ro);
    CHECK(ss.frame()->cloud_noise == nullptr && ss.frame()->v[32] == 0.f && ro.env.intensity == 1.f && ss.state().cloud_transmittance == 1.f);
    CHECK(ss.frame()->v[27] == 0.f && ss.frame()->v[31] == 0.f);
    // light shafts: where the light is on screen, fading out off it, none behind the camera or below the horizon
    {
      SkyFrame f = *ss.frame();
      f.light_shafts = 0.8f;
      const Mat4 vp = perspective(1.0f, 16.f / 9.f, 0.1f, 1000.f);   // looking down -Z
      auto aim = [&](float x, float y, float z) {
        const float n = std::sqrt(x * x + y * y + z * z);
        f.v[52] = x / n; f.v[53] = y / n; f.v[54] = z / n;
      };
      float p[8];
      aim(0.f, 0.2f, -1.f);
      CHECK(light_shafts_params(f, vp, 1600, 900, p));
      CHECK(near(p[0], 0.5, 1e-4) && p[1] < 0.5f && p[1] > 0.f && near(p[2], 0.8, 1e-5) && p[3] == 0.f && near(p[4], 16.0 / 9.0, 1e-5));
      aim(0.f, 0.2f, 1.f);
      CHECK(!light_shafts_params(f, vp, 1600, 900, p));   // behind
      aim(1.f, 0.05f, -0.2f);
      CHECK(!light_shafts_params(f, vp, 1600, 900, p));   // far off to the side
      aim(1.2f, 0.05f, -1.f);
      CHECK(light_shafts_params(f, vp, 1600, 900, p) && p[0] > 1.f && p[3] > 0.f && p[3] < 1.f);   // just off screen: fading
      aim(0.f, -0.1f, -1.f);
      CHECK(!light_shafts_params(f, vp, 1600, 900, p));   // set
      aim(0.f, 0.2f, -1.f);
      f.light_shafts = 0.f;
      CHECK(!light_shafts_params(f, vp, 1600, 900, p));
      f.light_shafts = NAN;
      CHECK(!light_shafts_params(f, vp, 1600, 900, p));
    }
    // garbage stays harmless
    Clouds* bad = world.get<Clouds>(se);
    bad->mode = 2; bad->coverage = NAN; bad->density = INFINITY; bad->altitude = -INFINITY; bad->thickness = 0.f; bad->scale = 0.f;
    bad->wind_speed = NAN; bad->wind_scale = INFINITY; bad->shadow = 9.f;
    ss.update(world, 1.f, true);
    CHECK(std::isfinite(ss.state().cloud_transmittance) && std::isfinite(ss.state().clouds.offset[0]) && std::isfinite(ss.frame()->v[34]));
    CHECK(std::isfinite(world.get<::ignis::Light>(le)->intensity));
  }

  // ---- step 5: weather presets, blending, the clock and weather setters
  {
    size_t np = 0;
    const WeatherPreset* ps = weather_presets(&np);
    CHECK(np >= 6 && find_weather_preset("storm") && !find_weather_preset("Storm") && !find_weather_preset(nullptr) && find_weather_preset("clear")->v.coverage == 0.f);
    for (size_t i = 0; i < np; ++i) CHECK(find_weather_preset(ps[i].name) == &ps[i] && ps[i].v.coverage >= 0.f && ps[i].v.coverage <= 1.f);
    const WeatherValues half = blend_weather(find_weather_preset("fair")->v, find_weather_preset("storm")->v, 0.5f);
    CHECK(near(half.coverage, 0.5 * (0.35 + 0.97), 1e-5) && near(half.wind, 0.5 * (5.0 + 16.0), 1e-5));

    World world;
    SceneSchema schema;
    const SkyComponents sc = register_sky_components(world, schema);
    CHECK(schema.find("Weather") == sc.weather && sc.weather != kInvalidComponent);
    Sky s;
    s.time = 12.f; s.time_speed = 0.f;
    const Entity se = world.create(s);
    SkySystem ss;
    ss.update(world, 0.f, false);
    CHECK(!ss.state().weather_active && ss.state().clouds.mode == CloudMode::Off);
    // the clock
    CHECK(ss.set_clock(world, 18.5f));
    ss.update(world, 0.f, false);
    CHECK(near(ss.state().now.hours, 18.5, 1e-4) && ss.state().now.day == 21);
    CHECK(ss.set_clock(world, 6.f));
    ss.update(world, 0.f, false);
    CHECK(near(ss.state().now.hours, 6.0, 1e-4) && ss.state().now.day == 21);
    CHECK(!ss.set_clock(world, NAN));
    // a Weather component: shown at once on the first frame, volumetric clouds without a Clouds component
    Weather w;
    std::snprintf(w.preset, sizeof w.preset, "overcast");
    w.transition = 10.f;
    world.add(se, w);
    ss.update(world, 0.f, false);
    CHECK(ss.state().weather_active && !std::strcmp(ss.state().weather, "overcast") && ss.state().weather_progress == 1.f);
    CHECK(ss.state().clouds.mode == CloudMode::Volume && near(ss.state().clouds.coverage, 0.9, 1e-6));
    CHECK(near(ss.state().exposure_bias, -0.4, 1e-6) && ss.state().weather_drives_wind);
    {   // what a rebuild costs (the blend does a few dozen of them)
      AtmosphereLuts tl;
      const auto t0 = std::chrono::steady_clock::now();
      build_luts(AtmosphereParams{}, &tl);
      std::printf("atmosphere tables built in %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    const uint32_t builds0 = ss.lut_builds();
    // a new preset while playing blends over its transition
    std::snprintf(world.get<Weather>(se)->preset, sizeof w.preset, "clear");
    ss.update(world, 0.f, true);
    CHECK(!std::strcmp(ss.state().weather, "clear") && !std::strcmp(ss.state().weather_from, "overcast") && ss.state().weather_progress == 0.f);
    CHECK(near(ss.state().clouds.coverage, 0.9, 1e-6));
    for (int i = 0; i < 50; ++i) ss.update(world, 0.1f, true);   // half of it
    CHECK(near(ss.state().weather_progress, 0.5, 1e-4) && near(ss.state().weather_values.coverage, 0.45, 1e-4));
    for (int i = 0; i < 60; ++i) ss.update(world, 0.1f, true);
    CHECK(ss.state().weather_progress == 1.f && ss.state().clouds.mode == CloudMode::Off && near(ss.state().weather_values.haze, 0.8, 1e-6));
    const uint32_t blend_builds = ss.lut_builds() - builds0;
    std::printf("weather overcast -> clear: %u atmosphere builds over the blend\n", blend_builds);
    CHECK(blend_builds >= 2 && blend_builds <= 25);   // haze 1.8 -> 0.8 in 0.05 steps
    // outside play a change shows at once; an unknown name holds the weather
    std::snprintf(world.get<Weather>(se)->preset, sizeof w.preset, "storm");
    ss.update(world, 0.f, false);
    CHECK(ss.state().weather_progress == 1.f && near(ss.state().clouds.coverage, 0.97, 1e-6));
    std::snprintf(world.get<Weather>(se)->preset, sizeof w.preset, "snow?");
    ss.update(world, 1.f, true);
    CHECK(!std::strcmp(ss.state().weather, "storm") && near(ss.state().clouds.coverage, 0.97, 1e-6));
    CHECK(near(ss.state().clouds.type, 3.0, 1e-6) && ss.frame()->v[51] == 3.f && ss.frame()->cloud_detail == &cloud_detail_noise());   // storm: cumulonimbus
    CHECK(near(ss.frame()->v[55], ss.state().weather_values.haze, 1e-6));   // the haze dims the stars
    CHECK(ss.frame()->cloud_resolution == 0 && !ss.frame()->cloud_temporal);
    {   // the stars' twinkle clock runs in real time, also while the sky's clock stands still
      const float t0 = ss.frame()->v[15];
      ss.update(world, 0.25f, false);
      CHECK(near(ss.frame()->v[15], t0 + 0.25, 1e-4));
    }
    // the setter: a transition of its own; the Clouds component keeps its mode
    Clouds c;
    c.mode = 1;
    c.resolution = 1;
    c.temporal = 1;
    world.add(se, c);
    CHECK(ss.set_weather(world, "fair", 2.f) && !ss.set_weather(world, "nope", 1.f) && !std::strcmp(world.get<Weather>(se)->preset, "fair"));
    ss.update(world, 1.f, true);
    CHECK(ss.state().clouds.mode == CloudMode::Layer && near(ss.state().weather_progress, 0.5, 1e-5));
    CHECK(ss.frame()->cloud_resolution == 1 && ss.frame()->cloud_temporal);   // the weather keeps the clouds' pass settings
    ss.update(world, 1.f, true);
    CHECK(ss.state().weather_progress == 1.f && near(ss.state().clouds.coverage, 0.35, 1e-6));
    // a sky without Weather: set_weather adds one and blends from the clouds it has
    World w2;
    SceneSchema sc2;
    register_sky_components(w2, sc2);
    Clouds c2;
    c2.coverage = 0.2f;
    const Entity s2 = w2.create(Sky{}, c2);
    SkySystem s2s;
    s2s.update(w2, 0.f, false);
    CHECK(s2s.frame()->v[55] == 1.f);   // no weather: haze 1
    CHECK(s2s.set_weather(w2, "storm", 4.f) && w2.get<Weather>(s2));
    s2s.update(w2, 1.f, true);
    CHECK(s2s.state().weather_active && near(s2s.state().weather_progress, 0.25, 1e-5));
    CHECK(s2s.state().clouds.coverage > 0.2f && s2s.state().clouds.coverage < 0.97f);
    // garbage
    Weather* bw = w2.get<Weather>(s2);
    std::memset(bw->preset, 'x', sizeof bw->preset);   // no terminator
    bw->transition = NAN;
    s2s.update(w2, 1.f, true);
    CHECK(s2s.set_weather(w2, "hazy", INFINITY));
    s2s.update(w2, 1.f, true);
    CHECK(std::isfinite(s2s.state().weather_values.coverage) && std::isfinite(s2s.state().exposure_bias) && s2s.state().weather_progress <= 1.f);
    // the wind follows the weather (hosts call it while playing)
    World w3;
    SceneSchema sc3;
    terrain::register_wind_components(w3, sc3);
    CHECK(!terrain::set_wind_strength(world, 3.f, 0.2f));
    w3.create(terrain::Wind{});
    CHECK(terrain::set_wind_strength(w3, 16.f, 0.9f));
    float mw[2];
    terrain::mean_wind(w3, mw);
    CHECK(near(std::hypot(mw[0], mw[1]), 16.0, 1e-4));
  }
  std::printf("sky: ok\n");
  return 0;
}
