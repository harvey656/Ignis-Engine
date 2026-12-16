#include "sky/weather.h"

#include <cstddef>
#include <cstring>

namespace ignis::sky {

WeatherComponents register_weather_components(World& world, SceneSchema& schema) {
  WeatherComponents c{};
  c.weather = schema.add<Weather>(world, "Weather",
                                  {{"preset", FieldType::String, uint32_t(offsetof(Weather, preset)), uint32_t(sizeof(Weather::preset))},
                                   {"transition", FieldType::F32, uint32_t(offsetof(Weather, transition)), 1},
                                   {"drive_wind", FieldType::U32, uint32_t(offsetof(Weather, drive_wind)), 1}});
  return c;
}

namespace {
// clang-format off
//                                          coverage density altitude thickness detail type haze exposure wind gust
const WeatherPreset kPresets[] = {
  {"clear",    "Clear",    {0.00f, 1.0f, 1600.f, 1000.f, 0.5f, 2.0f, 0.8f,  0.0f,  3.f, 0.3f}},
  {"fair",     "Fair",     {0.35f, 1.0f, 1500.f, 1200.f, 0.5f, 2.0f, 1.0f,  0.0f,  5.f, 0.5f}},
  {"cloudy",   "Cloudy",   {0.62f, 1.2f, 1400.f, 1500.f, 0.6f, 1.3f, 1.3f, -0.2f,  7.f, 0.5f}},
  {"overcast", "Overcast", {0.90f, 1.6f, 1100.f, 1600.f, 0.4f, 0.3f, 1.8f, -0.4f,  6.f, 0.4f}},
  {"hazy",     "Hazy",     {0.15f, 0.8f, 1800.f,  900.f, 0.7f, 1.0f, 4.0f,  0.0f,  2.f, 0.2f}},
  {"storm",    "Storm",    {0.97f, 3.0f,  900.f, 2600.f, 0.8f, 3.0f, 2.5f, -0.9f, 16.f, 0.9f}},
};
// clang-format on
}  // namespace

const WeatherPreset* weather_presets(size_t* count) {
  if (count) *count = sizeof(kPresets) / sizeof(kPresets[0]);
  return kPresets;
}

const WeatherPreset* find_weather_preset(const char* name) {
  if (!name) return nullptr;
  for (const WeatherPreset& p : kPresets)
    if (!std::strcmp(p.name, name)) return &p;
  return nullptr;
}

WeatherValues blend_weather(const WeatherValues& a, const WeatherValues& b, float t) {
  auto m = [t](float x, float y) { return x + (y - x) * t; };
  WeatherValues r;
  r.coverage = m(a.coverage, b.coverage);
  r.density = m(a.density, b.density);
  r.altitude = m(a.altitude, b.altitude);
  r.thickness = m(a.thickness, b.thickness);
  r.detail = m(a.detail, b.detail);
  r.type = m(a.type, b.type);
  r.haze = m(a.haze, b.haze);
  r.exposure = m(a.exposure, b.exposure);
  r.wind = m(a.wind, b.wind);
  r.gust = m(a.gust, b.gust);
  return r;
}

}  // namespace ignis::sky
