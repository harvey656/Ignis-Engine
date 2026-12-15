// Lumina dynamic lighting, step 1: the sky. One `Sky` entity per world holds the date, the clock, the place on Earth and the atmosphere;
// SkySystem turns them into the sun, moon and star positions (celestial.h), the light that reaches the ground through the atmosphere
// and the ambient light from the whole sky (atmosphere.h). With `drive_light` on it aims and colours the world's first directional
// Light: the sun by day, the moon by night. The renderer draws the sky from SkyFrame (render/scene_view.h) in a later step.
//
// Time: the component holds the start time; while the game runs the clock advances `time_speed` game seconds per real second (60 = a
// day in 24 minutes). The editor does not move it outside play.
#pragma once
#include <cstdint>

#include "core/ecs.h"
#include "scene/scene.h"
#include "sky/atmosphere.h"
#include "sky/celestial.h"

namespace ignis::sky {

struct Sky {
  // when and where
  int32_t year = 2026;
  uint32_t month = 6, day = 21;
  float time = 10.f;            // local clock hours, 0..24
  float utc_offset = 0.f;       // hours (time zone)
  float latitude = 45.f, longitude = 0.f;   // degrees
  float north = 0.f;            // compass bearing of the world's -Z axis, degrees
  float time_speed = 0.f;       // game seconds per real second while playing (0: the clock stands still)
  // lights
  float sun_intensity = 3.2f;   // above the atmosphere, in Light::intensity units (about 3 at the ground at noon)
  float sun_size = 1.f;         // disc radius as a multiple of the real sun (0.27 degrees)
  float moon_intensity = 0.05f; // full moon, relative to the sun
  float star_intensity = 1.f;
  // atmosphere (multiples of Earth's)
  float rayleigh = 1.f;         // clear-air scattering: the blue sky, the red sunsets
  float mie = 1.f;              // haze / aerosols
  float mie_g = 0.8f;           // haze forward scattering, -1..1 (the glow around the sun)
  float ozone = 1.f;
  float ground_albedo = 0.3f;
  float altitude = 0.f;         // metres above sea level of the world's y = 0
  float aerial_scale = 1.f;     // world metres -> atmosphere metres for aerial perspective (bigger = hazier distance)
  uint32_t drive_light = 1;     // aim / colour the first directional Light
};

struct SkyComponents { ComponentId sky; };
SkyComponents register_sky_components(World& world, SceneSchema& schema);

AtmosphereParams atmosphere_from(const Sky& s);
CivilTime civil_time_of(const Sky& s, double elapsed_seconds);
Place place_of(const Sky& s);

// What the renderer and gameplay read each frame.
struct SkyState {
  bool active = false;
  Celestial celestial;
  CivilTime now;                // the local date / time the sky shows
  float sun_dir[3] = {0, 1, 0}, moon_dir[3] = {0, -1, 0};
  float sun_illuminance[3] = {0, 0, 0};    // above the atmosphere (colourless: the sun's intensity)
  float moon_illuminance[3] = {0, 0, 0};   // above the atmosphere, after the phase
  float sun_ground[3] = {0, 0, 0};         // what reaches y = 0 through the air
  float moon_ground[3] = {0, 0, 0};
  float sh[27] = {};                       // ambient (irradiance / pi), EnvironmentMap::sh layout
  float sun_size = 1.f, star_intensity = 1.f, aerial_scale = 1.f, altitude_km = 0.f;
  float star_visibility = 0.f;             // 0 by day .. 1 at night
  bool moon_drives_light = false;          // the driven light follows the moon
  Entity light;                            // the driven directional light (invalid: none / drive_light off)
};

class SkySystem {
 public:
  // `advance`: let the clock run (play). Recomputes positions every call; the tables only when the atmosphere changes, the ambient
  // when the lights moved by more than a small angle.
  void update(World& world, float dt, bool advance);
  const SkyState& state() const { return state_; }
  const AtmosphereLuts& luts() const { return luts_; }
  bool active() const { return state_.active; }
  double elapsed() const { return elapsed_; }   // game seconds the clock has run since the component's time
  void set_elapsed(double s) { elapsed_ = s; }
  void reset() { elapsed_ = 0.0; }
  uint32_t lut_builds() const { return lut_builds_; }
  uint32_t ambient_builds() const { return ambient_builds_; }

 private:
  SkyState state_;
  AtmosphereLuts luts_;
  double elapsed_ = 0.0;
  float last_sun_[3] = {0, 0, 0}, last_moon_[3] = {0, 0, 0}, last_moon_light_ = -1.f, last_sun_light_ = -1.f;
  uint32_t lut_builds_ = 0, ambient_builds_ = 0;
};

// The rotation (quaternion xyzw) that points a light's -Z along -to_light, i.e. shining from the body towards the scene.
void rotation_towards(const float to_light[3], float q[4]);

}  // namespace ignis::sky
