// Weather presets (Lumina, weather part 2): a `Weather` component names a preset ("clear", "fair", "cloudy", "overcast", "hazy",
// "storm"); SkySystem blends from the weather it shows towards that preset over `transition` seconds while the clock runs. A preset sets
// the clouds (coverage, density, height, thickness, detail and type: fair weather cumulus, overcast stratus, storm cumulonimbus), the haze of the atmosphere, the exposure and, with `drive_wind`, the
// scene's wind. The Clouds component keeps the rest (mode, scale, drift, shadow); without one the weather uses volumetric clouds.
#pragma once
#include <cstddef>
#include <cstdint>

#include "core/ecs.h"
#include "scene/scene.h"

namespace ignis::sky {

struct Weather {
  char preset[32] = "fair";   // a name of weather_presets(); an unknown name keeps the current weather
  float transition = 60.f;    // seconds to blend to a new preset while the clock runs (0: at once); outside play it changes at once
  uint32_t drive_wind = 1;    // 1: the preset sets the speed and gusts of the scene's first Wind while playing
};
struct WeatherComponents { ComponentId weather; };
WeatherComponents register_weather_components(World& world, SceneSchema& schema);

// What a preset sets; the blend runs on these numbers.
struct WeatherValues {
  float coverage = 0.35f, density = 1.f, altitude = 1500.f, thickness = 1200.f, detail = 0.5f;   // the Clouds fields of the same name
  float type = 2.f;       // Clouds::type: 0 stratus, 1 stratocumulus, 2 cumulus, 3 cumulonimbus
  float haze = 1.f;       // multiplies Sky::mie (aerosols: a hazy sky is whiter, the distance fades sooner)
  float exposure = 0.f;   // stops added to the auto exposure bias (a storm stays dark instead of being metered up to mid grey)
  float wind = 5.f;       // m/s: Wind::speed
  float gust = 0.5f;      // Wind::gust_strength
};
struct WeatherPreset {
  const char* name;
  const char* label;
  WeatherValues v;
};
const WeatherPreset* weather_presets(size_t* count);
const WeatherPreset* find_weather_preset(const char* name);   // nullptr when unknown (case sensitive)
// a + (b - a) * t for every value
WeatherValues blend_weather(const WeatherValues& a, const WeatherValues& b, float t);
// Haze is rounded to this step before it changes the atmosphere, so a blend rebuilds the atmosphere tables a few dozen times, not every frame.
inline constexpr float kWeatherHazeStep = 0.05f;

}  // namespace ignis::sky
