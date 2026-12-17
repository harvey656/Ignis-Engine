// Lumina dynamic lighting, step 1: the sky. One `Sky` entity per world holds the date, the clock, the place on Earth and the atmosphere;
// SkySystem turns them into the sun, moon and star positions (celestial.h), the light that reaches the ground through the atmosphere
// and the ambient light from the whole sky (atmosphere.h). With `drive_light` on it aims and colours the world's first directional
// Light: the sun by day, the moon by night. The renderer draws the sky from SkyFrame (render/scene_view.h) in a later step.
//
// Time: the component holds the start time; while the game runs the clock advances `time_speed` game seconds per real second (60 = a
// day in 24 minutes). The editor does not move it outside play.
#pragma once
#include <cmath>
#include <cstdint>
#include <future>
#include <memory>

#include "core/ecs.h"
#include "render/env_map.h"
#include "render/scene_view.h"
#include "scene/scene.h"
#include "sky/atmosphere.h"
#include "sky/celestial.h"
#include "sky/clouds.h"
#include "sky/weather.h"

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
  // the camera: auto exposure (eye adaptation) for the views that draw this sky
  uint32_t auto_exposure = 1;
  float exposure_bias = 0.f;    // stops added to the metered exposure
  float exposure_min = -4.f, exposure_max = 6.f;   // limits of the metered exposure, stops
  float adapt_speed = 1.5f;     // 1/s to a darker image (brightening takes twice as long)
  // light shafts: rays of the sun (or moon) through gaps in the clouds and past what stands in front of it, 0 off .. 1 strong
  float light_shafts = 0.5f;
};

struct SkyComponents { ComponentId sky, clouds, weather; };   // registers Clouds (sky/clouds.h) and Weather (sky/weather.h) too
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
  bool auto_exposure = true;
  float exposure_bias = 0.f, exposure_min = -4.f, exposure_max = 6.f, adapt_speed = 1.5f;
  float star_visibility = 0.f;             // 0 by day .. 1 at night
  bool moon_drives_light = false;          // the driven light follows the moon
  CloudParams clouds;                      // the first Clouds component (mode Off: none), with its drift
  float cloud_transmittance = 1.f;         // of the driven light's path through the deck above the world origin
  float cloud_cover = 0.f, cloud_through = 0.f;   // cloud_sky_cover() above the world origin: the ambient light's cloud share and base brightness
  float light_shafts = 0.5f;               // 0..1
  Entity light;                            // the driven directional light (invalid: none / drive_light off)
  // weather (a Weather component; weather_active false: none, the Clouds / Sky fields apply as they are)
  bool weather_active = false;
  char weather[32] = {};                   // the preset it blends towards (empty: unknown name, the weather holds)
  char weather_from[32] = {};              // the preset it started from ("" when it was a blend already)
  float weather_progress = 1.f;            // 0..1 of the blend
  WeatherValues weather_values;            // what it shows now
  bool weather_drives_wind = false;        // hosts set the scene's Wind to weather_values.wind / .gust while playing
};

// The renderer's inputs, built on the CPU from the atmosphere tables: the sky view and aerial perspective tables (SkyFrame) and a small
// prefiltered environment map of the sky (and lit ground) for ambient light and reflections. Pure: safe on a worker thread.
struct SkyProducts {
  TextureData view_lut, aerial_lut;
  std::shared_ptr<EnvironmentMap> env;
  uint64_t id = 0;
};
std::shared_ptr<SkyProducts> build_sky_products(const AtmosphereLuts& luts, float height_km, const SkyLight lights[2]);
// The sky view table's direction mapping (render/scene_view.h, SkyFrame), CPU side.
void sky_view_uv(const float dir[3], float* u, float* v);
void sky_view_dir(float u, float v, float dir[3]);

class SkySystem {
 public:
  SkySystem() = default;
  ~SkySystem();
  SkySystem(const SkySystem&) = delete;
  SkySystem& operator=(const SkySystem&) = delete;
  // `advance`: let the clock run (play). Recomputes positions every call; the tables only when the atmosphere changes, the ambient
  // when the lights moved by more than a small angle.
  void update(World& world, float dt, bool advance);
  const SkyState& state() const { return state_; }
  const AtmosphereLuts& luts() const { return *luts_; }
  bool active() const { return state_.active; }
  double elapsed() const { return elapsed_; }   // game seconds the clock has run since the component's time
  void set_elapsed(double s) { elapsed_ = s; }
  void reset() { elapsed_ = 0.0; weather_t_ = 1.f; }   // also ends a weather blend: the sky shows the component as it is
  // Runs the clock at this speed (game seconds per real second) instead of Sky::time_speed; NaN: the component's (the editor's preview).
  void set_time_speed_override(float s) { speed_override_ = s; }
  // Sets the clock to `hours` (local, 0..24) of the day it shows now; the next update() shows it. False without a Sky.
  bool set_clock(World& world, float hours);
  // Changes the weather to a preset (weather_presets()), adding a Weather component to the Sky entity if there is none. It blends over
  // `seconds` (< 0: the component's transition) while the clock runs. False for an unknown name or without a Sky.
  bool set_weather(World& world, const char* preset, float seconds);
  uint32_t lut_builds() const { return lut_builds_; }
  uint32_t ambient_builds() const { return ambient_builds_; }   // sky images (and the ambient light) built
  // Rebuild the sky images on a worker thread (the editor, interactive runs): the sky then lags the clock by a frame or so. Off (the default),
  // update() builds them before it returns, so a frame always matches its time (tests, headless captures).
  void set_async(bool on) { async_ = on; }
  // The scene's mean wind (m/s, x and z) for the cloud drift; hosts pass terrain::mean_wind() each frame.
  void set_wind(float vx, float vz) { wind_[0] = std::isfinite(vx) ? vx : 0.f; wind_[1] = std::isfinite(vz) ? vz : 0.f; }
  // The renderer's view of the sky: null until the first images exist.
  const SkyFrame* frame() const { return state_.active && products_ ? &frame_ : nullptr; }
  const EnvironmentMap* environment() const { return state_.active && products_ ? products_->env.get() : nullptr; }
  // Points the render options at the sky: background, ambient and reflections from it, and the default sun (for scenes without a directional light).
  void apply(SceneRenderOptions* ro) const;

 private:
  void finish_products(std::shared_ptr<SkyProducts> p);
  void fill_frame();
  SkyState state_;
  std::shared_ptr<AtmosphereLuts> luts_ = std::make_shared<AtmosphereLuts>();
  std::shared_ptr<SkyProducts> products_;
  std::future<std::shared_ptr<SkyProducts>> pending_;
  std::future<std::shared_ptr<AtmosphereLuts>> pending_luts_;   // async: tables for changed atmosphere settings
  bool async_ = false, want_products_ = false;
  SkyFrame frame_;
  double elapsed_ = 0.0;
  float wind_[2] = {0.f, 0.f}, cloud_offset_[2] = {0.f, 0.f};
  double twinkle_clock_ = 0.0;   // seconds of real time, for the stars' twinkle
  float frame_dt_ = 0.f;   // the last update's dt, for auto exposure
  float speed_override_ = NAN;
  void update_weather(World& world, bool advance);
  bool weather_seen_ = false;
  char weather_target_[32] = {};
  WeatherValues weather_from_, weather_to_, weather_now_;
  float weather_t_ = 1.f, weather_duration_ = 0.f, weather_override_ = -1.f;
  float last_sun_[3] = {0, 0, 0}, last_moon_[3] = {0, 0, 0}, last_moon_light_ = -1.f, last_sun_light_ = -1.f, last_altitude_ = -1.f;
  uint32_t lut_builds_ = 0, ambient_builds_ = 0;
};

// The rotation (quaternion xyzw) that points a light's -Z along -to_light, i.e. shining from the body towards the scene.
void rotation_towards(const float to_light[3], float q[4]);

}  // namespace ignis::sky
