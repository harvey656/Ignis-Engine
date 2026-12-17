// The Sky & Weather panel (Lighting workspace): the clock, date and place of the scene's Sky, a time-lapse preview, the weather presets
// with their blend, the clouds and the camera's auto exposure. Everything it changes is an undoable component edit; the preview only moves
// the sky the editor shows and never the saved scene.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "editor_icons.h"
#include "editor_ui.h"
#include "theme.h"

namespace ignis::editor {

namespace {
// The nearest cloud type's name, for the Type slider's label and the weather line.
const char* cloud_type_name(float t) {
  static const char* kNames[] = {"Stratus", "Stratocumulus", "Cumulus", "Cumulonimbus"};
  const int i = std::isfinite(t) ? int(std::lround(std::min(std::max(t, 0.f), 3.f))) : 2;
  return kNames[i];
}

const char* preset_icon(const char* name) {
  if (!std::strcmp(name, "clear")) return ICON_SUN;
  if (!std::strcmp(name, "fair")) return ICON_CLOUD_SUN;
  if (!std::strcmp(name, "cloudy")) return ICON_CLOUD;
  if (!std::strcmp(name, "overcast")) return ICON_CLOUD_FOG;
  if (!std::strcmp(name, "hazy")) return ICON_HAZE;
  if (!std::strcmp(name, "storm")) return ICON_CLOUD_LIGHTNING;
  return ICON_CLOUD;
}
}  // namespace

Entity EditorUi::scene_sky() const {
  Entity e;
  const_cast<World&>(doc_.world).each<sky::Sky>([&](Entity x, sky::Sky&) { if (!e.valid()) e = x; });
  return e;
}

uint64_t EditorUi::add_sky() {
  const uint64_t u = doc_.create_entity("Sky");
  doc_.add_component(u, doc_.sky.sky);
  const sky::Sky s;
  doc_.set_component(u, doc_.sky.sky, &s);
  doc_.add_component(u, doc_.sky.clouds);
  const sky::Clouds c;
  doc_.set_component(u, doc_.sky.clouds, &c);
  doc_.add_component(u, doc_.sky.weather);
  const sky::Weather w;
  doc_.set_component(u, doc_.sky.weather, &w);
  bool sun = false;
  doc_.world.each<Light>([&](Entity, Light& l) { sun |= l.type == uint32_t(LightType::Directional); });
  if (!sun) {   // the sky drives the first directional light: give it one
    const uint64_t lu = doc_.create_entity("Sun");
    doc_.add_component(lu, doc_.core.light);
    Light l;
    l.type = uint32_t(LightType::Directional);
    doc_.set_component(lu, doc_.core.light, &l);
  }
  doc_.select_only({u});
  log(sun ? "added a Sky with clouds and weather" : "added a Sky with clouds and weather, and a directional light for the sun");
  return u;
}

void EditorUi::sky_panel() {
  if (!ImGui::Begin(panel_id("Sky & Weather").c_str())) { ImGui::End(); return; }
  const bool locked = doc_.locked();
  const Entity e = scene_sky();
  if (!e.valid()) {
    ImGui::TextWrapped("No Sky in the scene. A Sky gives the scene a physical atmosphere, a sun and moon that follow the clock, clouds and weather.");
    ImGui::BeginDisabled(locked);
    if (ImGui::Button(ICON_SUN "  Add sky")) add_sky();
    ImGui::EndDisabled();
    ImGui::End();
    return;
  }
  const uint64_t uid = doc_.uid_of(e);
  const sky::SkyState& st = sky_.state();
  // a slider / drag edit is one undo step from press to release
  auto grouped = [&](const char* label) {
    if (ImGui::IsItemActivated()) doc_.begin_edit(label);
    if (ImGui::IsItemDeactivated() && doc_.in_edit()) doc_.end_edit();
  };
  ImGui::BeginDisabled(locked);

  // ---- time and place
  if (ImGui::CollapsingHeader(ICON_CLOCK "  Time and place", ImGuiTreeNodeFlags_DefaultOpen)) {
    sky::Sky s = *doc_.world.get<sky::Sky>(e);
    bool ch = false;
    const int mins = int(st.now.hours * 60.0 + 0.5);
    ImGui::Text("%04d-%02u-%02u  %02d:%02d", int(st.now.year), st.now.month, st.now.day, (mins / 60) % 24, mins % 60);
    ImGui::SameLine();
    ImGui::TextDisabled("sun %.1f deg, moon %.1f deg (%.0f%% lit), light from the %s", double(st.celestial.sun_elevation), double(st.celestial.moon_elevation),
                        double(st.celestial.moon_illuminated) * 100.0, !st.light.valid() ? "(none)" : st.moon_drives_light ? "moon" : "sun");
    ch |= ImGui::SliderFloat("Time of day", &s.time, 0.f, 24.f, "%.2f h");
    grouped("Sky time");
    int date[3] = {int(s.year), int(s.month), int(s.day)};
    if (ImGui::InputInt3("Date (y m d)", date)) {
      s.year = date[0];
      s.month = uint32_t(date[1] < 1 ? 1 : date[1] > 12 ? 12 : date[1]);
      s.day = uint32_t(date[2] < 1 ? 1 : date[2] > 31 ? 31 : date[2]);
      ch = true;
    }
    grouped("Sky date");
    ch |= ImGui::SliderFloat("Latitude", &s.latitude, -90.f, 90.f, "%.1f deg");
    grouped("Sky latitude");
    ch |= ImGui::SliderFloat("Longitude", &s.longitude, -180.f, 180.f, "%.1f deg");
    grouped("Sky longitude");
    ch |= ImGui::DragFloat("Time zone (UTC +h)", &s.utc_offset, 0.25f, -14.f, 14.f, "%.2f");
    grouped("Sky time zone");
    ch |= ImGui::DragFloat("Clock speed in play", &s.time_speed, 1.f, 0.f, 100000.f, "%.0f x");
    grouped("Sky clock speed");
    if (ch) doc_.set_component(uid, doc_.sky.sky, &s);
    ImGui::EndDisabled();
    // the preview: the editor's sky only, the scene keeps its time
    ImGui::BeginDisabled(doc_.simulating());
    ImGui::Checkbox(sky_preview_ ? ICON_PAUSE "  Time-lapse###tl" : ICON_PLAY "  Time-lapse###tl", &sky_preview_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::SliderFloat("hours / s", &sky_preview_speed_, 0.05f, 6.f, "%.2f", ImGuiSliderFlags_Logarithmic);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Runs the sky's clock (and weather blends) in the editor without changing the scene.");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(locked);
  }

  // ---- weather
  if (ImGui::CollapsingHeader(ICON_CLOUD_SUN "  Weather", ImGuiTreeNodeFlags_DefaultOpen)) {
    sky::Weather* wp = doc_.world.get<sky::Weather>(e);
    if (!wp) {
      ImGui::TextWrapped("No Weather: the Clouds and Sky values apply as they are.");
      if (ImGui::Button(ICON_CLOUD_SUN "  Add weather")) {
        doc_.add_component(uid, doc_.sky.weather);
        const sky::Weather w;
        doc_.set_component(uid, doc_.sky.weather, &w);
      }
    } else {
      sky::Weather w = *wp;
      size_t n = 0;
      const sky::WeatherPreset* ps = sky::weather_presets(&n);
      const float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.f) / 3.f;
      for (size_t i = 0; i < n; ++i) {
        const bool on = !std::strncmp(w.preset, ps[i].name, sizeof w.preset);
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        char lbl[64];
        std::snprintf(lbl, sizeof lbl, "%s  %s", preset_icon(ps[i].name), ps[i].label);
        if (ImGui::Button(lbl, ImVec2(bw, 0)) && !on) {
          std::memset(w.preset, 0, sizeof w.preset);
          std::snprintf(w.preset, sizeof w.preset, "%s", ps[i].name);
          doc_.set_component(uid, doc_.sky.weather, &w);
        }
        if (on) ImGui::PopStyleColor();
        if (i % 3 != 2 && i + 1 < n) ImGui::SameLine();
      }
      if (!sky::find_weather_preset(w.preset)) ImGui::TextColored(ImVec4(1.f, 0.6f, 0.3f, 1.f), "unknown preset \"%.31s\": the weather holds", w.preset);
      bool ch = ImGui::SliderFloat("Transition", &w.transition, 0.f, 600.f, "%.0f s");
      grouped("Weather transition");
      bool dw = w.drive_wind != 0;
      if (ImGui::Checkbox("Drives the wind", &dw)) { w.drive_wind = dw ? 1u : 0u; ch = true; }
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("While playing, the weather sets the speed and gusts of the scene's Wind.");
      if (ch) doc_.set_component(uid, doc_.sky.weather, &w);
      if (st.weather_active) {
        char ov[96];
        if (st.weather_progress < 1.f)
          std::snprintf(ov, sizeof ov, "%s -> %s  %.0f%%", st.weather_from[0] ? st.weather_from : "?", st.weather, double(st.weather_progress) * 100.0);
        else
          std::snprintf(ov, sizeof ov, "%s", st.weather[0] ? st.weather : "(holding)");
        ImGui::ProgressBar(st.weather_progress, ImVec2(-1, 0), ov);
        const sky::WeatherValues& v = st.weather_values;
        ImGui::TextDisabled("%s, coverage %.2f, density %.1f, base %.0f m, %.0f m thick, haze %.2f, exposure %+.1f, wind %.1f m/s", cloud_type_name(v.type),
                            double(v.coverage), double(v.density), double(v.altitude), double(v.thickness), double(v.haze), double(v.exposure),
                            double(v.wind));
        if (!doc_.simulating() && !sky_preview_) ImGui::TextDisabled("Outside play a new preset shows at once; turn on the time-lapse to watch the blend.");
      }
    }
  }

  // ---- clouds
  if (ImGui::CollapsingHeader(ICON_CLOUD "  Clouds", ImGuiTreeNodeFlags_DefaultOpen)) {
    sky::Clouds* cp = doc_.world.get<sky::Clouds>(e);
    if (!cp) {
      ImGui::TextWrapped(st.weather_active ? "No Clouds component: the weather draws volumetric clouds with default settings."
                                           : "No clouds.");
      if (ImGui::Button(ICON_CLOUD "  Add clouds")) {
        doc_.add_component(uid, doc_.sky.clouds);
        const sky::Clouds c;
        doc_.set_component(uid, doc_.sky.clouds, &c);
      }
    } else {
      sky::Clouds c = *cp;
      bool ch = false;
      int mode = int(c.mode > 2 ? 2 : c.mode);
      ch |= ImGui::RadioButton("Off", &mode, 0);
      ImGui::SameLine();
      ch |= ImGui::RadioButton("Layer (fast)", &mode, 1);
      ImGui::SameLine();
      ch |= ImGui::RadioButton("Volumetric", &mode, 2);
      c.mode = uint32_t(mode);
      if (c.mode == 2) {
        int q = int(c.quality > 3 ? 3 : c.quality);
        static const char* kQuality[] = {"Low (32 samples)", "Medium (48 samples)", "High (64 samples)", "Epic (128 samples)"};
        if (ImGui::Combo("Quality", &q, kQuality, 4)) { c.quality = uint32_t(q); ch = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Samples per pixel through the volume: more is smoother and slower.");
      }
      if (c.mode != 0) {
        int r = int(c.resolution > 2 ? 2 : c.resolution);
        static const char* kRes[] = {"Full", "Half", "Quarter"};
        if (ImGui::Combo("Resolution", &r, kRes, 3)) { c.resolution = uint32_t(r); ch = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Draw the clouds at a fraction of the screen size and scale them up: much faster, softer.");
        bool tf = c.temporal != 0;
        if (ImGui::Checkbox("Temporal", &tf)) { c.temporal = tf ? 1u : 0u; ch = true; }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Blend each frame's clouds with the previous ones: smooth even at half or quarter size; trails a little when the view turns fast.");
      }
      if (st.weather_active) {
        ImGui::TextDisabled("Type, coverage, density, height, thickness and detail come from the weather.");
      } else {
        ch |= ImGui::SliderFloat("Type", &c.type, 0.f, 3.f, cloud_type_name(c.type));
        grouped("Cloud type");
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("0 stratus (a thin, even sheet), 1 stratocumulus (low rolls), 2 cumulus (domes), 3 cumulonimbus (towers with an anvil).\n"
                            "In-between values blend the two neighbours.");
        ch |= ImGui::SliderFloat("Coverage", &c.coverage, 0.f, 1.f, "%.2f");
        grouped("Cloud coverage");
        ch |= ImGui::SliderFloat("Density", &c.density, 0.f, 5.f, "%.2f");
        grouped("Cloud density");
        ch |= ImGui::DragFloat("Base height", &c.altitude, 10.f, 0.f, 10000.f, "%.0f m");
        grouped("Cloud height");
        ch |= ImGui::DragFloat("Thickness", &c.thickness, 10.f, 10.f, 8000.f, "%.0f m");
        grouped("Cloud thickness");
        if (c.mode == 2) {
          ch |= ImGui::SliderFloat("Detail", &c.detail, 0.f, 1.f, "%.2f");
          grouped("Cloud detail");
          if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much the edges are frayed and the shapes carved by the 3D noise.");
        }
      }
      ch |= ImGui::SliderFloat("Size", &c.scale, 0.1f, 5.f, "%.2f", ImGuiSliderFlags_Logarithmic);
      grouped("Cloud size");
      ch |= ImGui::SliderFloat("Shadows", &c.shadow, 0.f, 1.f, "%.2f");
      grouped("Cloud shadows");
      ch |= ImGui::SliderFloat("Drift with the wind", &c.wind_scale, 0.f, 10.f, "%.1f x");
      grouped("Cloud drift");
      ch |= ImGui::SliderFloat("Own wind", &c.wind_speed, 0.f, 40.f, "%.1f m/s");
      grouped("Cloud wind");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("The clouds' own drift, added to the scene's wind (winds aloft often blow another way).");
      if (c.wind_speed > 0.f) {
        ch |= ImGui::SliderFloat("Own wind direction", &c.wind_direction, 0.f, 360.f, "%.0f deg");
        grouped("Cloud wind direction");
      }
      if (ch) doc_.set_component(uid, doc_.sky.clouds, &c);
      if (st.clouds.mode != sky::CloudMode::Off) {
        ImGui::TextDisabled("%.0f%% of the light gets through above the origin", double(st.cloud_transmittance) * 100.0);
        ImGui::TextDisabled("%.0f%% of the sky hidden (lit by the cloud bases)", double(st.cloud_cover) * 100.0);
      }
    }
  }

  // ---- camera
  if (ImGui::CollapsingHeader(ICON_CAMERA "  Exposure")) {
    sky::Sky s = *doc_.world.get<sky::Sky>(e);
    bool ch = false;
    bool ae = s.auto_exposure != 0;
    if (ImGui::Checkbox("Auto exposure", &ae)) { s.auto_exposure = ae ? 1u : 0u; ch = true; }
    ch |= ImGui::SliderFloat("Bias", &s.exposure_bias, -4.f, 4.f, "%+.1f stops");
    grouped("Exposure bias");
    ch |= ImGui::SliderFloat("Adaptation speed", &s.adapt_speed, 0.1f, 10.f, "%.1f / s", ImGuiSliderFlags_Logarithmic);
    grouped("Exposure speed");
    ch |= ImGui::SliderFloat("Light shafts", &s.light_shafts, 0.f, 1.f, "%.2f");
    grouped("Light shafts");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rays from the sun or moon through gaps in the clouds and past what stands in front of it");
    if (ch) doc_.set_component(uid, doc_.sky.sky, &s);
  }
  ImGui::EndDisabled();
  ImGui::End();
}

}  // namespace ignis::editor
