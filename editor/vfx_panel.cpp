// The editor's "Particles" panel: preview of the scene's ParticleEmitter components (play / pause / restart / burst) and an editor for the effect file
// behind the selected emitter: emitter settings, over-life curves and the colour gradient, saved back to the .vfx.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <imgui_internal.h>

#include "editor_ui.h"

namespace ignis::editor {
namespace {

ImU32 col(float r, float g, float b, float a = 1.f) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)); }

// A curve over normalised lifetime: drag keys, double-click empty space to add one, right-click a key to remove it. The value axis grows to fit.
bool curve_editor(const char* id, vfx::Curve& c, float width = 0.f) {
  using namespace vfx;
  bool changed = false;
  ImGui::PushID(id);
  ImGui::TextUnformatted(id);
  ImGui::SameLine();
  if (c.empty()) {
    if (ImGui::SmallButton("Add curve")) { c.keys = {{0.f, 1.f}, {1.f, 1.f}}; changed = true; }
    ImGui::PopID();
    return changed;
  }
  bool sm = c.smooth;
  if (ImGui::Checkbox("smooth", &sm)) { c.smooth = sm; changed = true; }
  ImGui::SameLine();
  if (ImGui::SmallButton("Remove curve")) { c.keys.clear(); ImGui::PopID(); return true; }
  const float w = width > 0.f ? width : ImGui::GetContentRegionAvail().x;
  const ImVec2 size(std::max(w, 120.f), 96.f);
  const ImVec2 o = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##canvas", size);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float vmax = 1.f;
  for (const CurveKey& k : c.keys) vmax = std::max(vmax, k.v);
  vmax *= 1.15f;
  auto to_screen = [&](float t, float v) { return ImVec2(o.x + t * size.x, o.y + size.y - (v / vmax) * size.y); };
  dl->AddRectFilled(o, ImVec2(o.x + size.x, o.y + size.y), col(0.1f, 0.1f, 0.12f));
  for (int i = 1; i < 4; ++i) dl->AddLine(ImVec2(o.x + size.x * 0.25f * float(i), o.y), ImVec2(o.x + size.x * 0.25f * float(i), o.y + size.y), col(1, 1, 1, 0.06f));
  dl->AddLine(to_screen(0, 1.f), to_screen(1, 1.f), col(1, 1, 1, 0.18f));  // the neutral value 1
  ImVec2 prev = to_screen(0, c.eval(0));
  for (int i = 1; i <= 64; ++i) {
    const float t = float(i) / 64.f;
    const ImVec2 p = to_screen(t, c.eval(t));
    dl->AddLine(prev, p, col(0.95f, 0.75f, 0.3f), 1.6f);
    prev = p;
  }
  // keys
  ImGuiStorage* st = ImGui::GetStateStorage();
  const ImGuiID drag_id = ImGui::GetID("drag");
  int drag = st->GetInt(drag_id, -1);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  int hover = -1;
  for (size_t i = 0; i < c.keys.size(); ++i) {
    const ImVec2 p = to_screen(c.keys[i].t, c.keys[i].v);
    const float d2 = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y);
    if (d2 < 49.f) hover = int(i);
  }
  const bool over = ImGui::IsItemHovered();
  if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hover >= 0) drag = hover;
  if (over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover < 0) {
    const float t = std::clamp((mouse.x - o.x) / size.x, 0.f, 1.f);
    c.keys.push_back({t, c.eval(t)});
    std::stable_sort(c.keys.begin(), c.keys.end(), [](const CurveKey& a, const CurveKey& b) { return a.t < b.t; });
    changed = true;
  }
  if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hover >= 0 && c.keys.size() > 1) {
    c.keys.erase(c.keys.begin() + hover);
    drag = -1;
    hover = -1;
    changed = true;
  }
  if (drag >= 0 && size_t(drag) < c.keys.size()) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      CurveKey& k = c.keys[size_t(drag)];
      k.t = std::clamp((mouse.x - o.x) / size.x, 0.f, 1.f);
      k.v = std::max(0.f, (1.f - (mouse.y - o.y) / size.y) * vmax);
      // keep the keys ordered: the dragged key follows its new place
      while (drag > 0 && c.keys[size_t(drag)].t < c.keys[size_t(drag - 1)].t) { std::swap(c.keys[size_t(drag)], c.keys[size_t(drag - 1)]); --drag; }
      while (size_t(drag) + 1 < c.keys.size() && c.keys[size_t(drag)].t > c.keys[size_t(drag + 1)].t) { std::swap(c.keys[size_t(drag)], c.keys[size_t(drag + 1)]); ++drag; }
      changed = true;
    } else {
      drag = -1;
    }
  } else {
    drag = -1;
  }
  st->SetInt(drag_id, drag);
  for (size_t i = 0; i < c.keys.size(); ++i) {
    const bool hot = int(i) == hover || int(i) == drag;
    dl->AddCircleFilled(to_screen(c.keys[i].t, c.keys[i].v), hot ? 5.f : 3.5f, hot ? col(1, 1, 1) : col(0.95f, 0.75f, 0.3f));
  }
  if (hover >= 0 && over) {
    ImGui::SetTooltip("t = %.2f  value = %.3f\nright-click: remove", double(c.keys[size_t(hover)].t), double(c.keys[size_t(hover)].v));
  }
  ImGui::PopID();
  return changed;
}

// The colour gradient: stops under a colour bar; click selects, drag moves, double-click the bar adds a stop, the selected stop has a colour editor.
bool gradient_editor(const char* id, vfx::Gradient& g) {
  using namespace vfx;
  bool changed = false;
  ImGui::PushID(id);
  ImGui::TextUnformatted(id);
  ImGui::SameLine();
  if (g.empty()) {
    if (ImGui::SmallButton("Add gradient")) {
      GradientKey a{0.f, {1, 1, 1, 1}}, b{1.f, {1, 1, 1, 0}};
      g.keys = {a, b};
      changed = true;
    }
    ImGui::PopID();
    return changed;
  }
  if (ImGui::SmallButton("Remove gradient")) { g.keys.clear(); ImGui::PopID(); return true; }
  const float w = std::max(ImGui::GetContentRegionAvail().x, 120.f);
  const ImVec2 size(w, 22.f), o = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##bar", ImVec2(size.x, size.y + 14.f));
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const int N = 48;
  for (int i = 0; i < N; ++i) {
    float c0[4], c1[4];
    g.eval(float(i) / N, c0);
    g.eval(float(i + 1) / N, c1);
    const float x0 = o.x + size.x * float(i) / N, x1 = o.x + size.x * float(i + 1) / N;
    dl->AddRectFilled(ImVec2(x0, o.y), ImVec2(x1, o.y + size.y), col(0.18f, 0.18f, 0.2f));  // the backdrop alpha shows against
    dl->AddRectFilledMultiColor(ImVec2(x0, o.y), ImVec2(x1, o.y + size.y), col(c0[0], c0[1], c0[2], c0[3]), col(c1[0], c1[1], c1[2], c1[3]),
                                col(c1[0], c1[1], c1[2], c1[3]), col(c0[0], c0[1], c0[2], c0[3]));
  }
  ImGuiStorage* st = ImGui::GetStateStorage();
  const ImGuiID sel_id = ImGui::GetID("sel"), drag_id = ImGui::GetID("drag");
  int sel = std::min(st->GetInt(sel_id, 0), int(g.keys.size()) - 1);
  int drag = st->GetInt(drag_id, -1);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  const bool over = ImGui::IsItemHovered();
  int hover = -1;
  for (size_t i = 0; i < g.keys.size(); ++i) {
    const float x = o.x + size.x * g.keys[i].t;
    if (std::fabs(mouse.x - x) < 6.f && mouse.y > o.y && mouse.y < o.y + size.y + 14.f) hover = int(i);
  }
  if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hover >= 0) { sel = hover; drag = hover; }
  if (over && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hover < 0) {
    const float t = std::clamp((mouse.x - o.x) / size.x, 0.f, 1.f);
    GradientKey k{t, {1, 1, 1, 1}};
    g.eval(t, k.c);
    g.keys.push_back(k);
    std::stable_sort(g.keys.begin(), g.keys.end(), [](const GradientKey& a, const GradientKey& b) { return a.t < b.t; });
    for (size_t i = 0; i < g.keys.size(); ++i) if (g.keys[i].t == t) sel = int(i);
    changed = true;
  }
  if (drag >= 0 && size_t(drag) < g.keys.size()) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      g.keys[size_t(drag)].t = std::clamp((mouse.x - o.x) / size.x, 0.f, 1.f);
      while (drag > 0 && g.keys[size_t(drag)].t < g.keys[size_t(drag - 1)].t) { std::swap(g.keys[size_t(drag)], g.keys[size_t(drag - 1)]); --drag; }
      while (size_t(drag) + 1 < g.keys.size() && g.keys[size_t(drag)].t > g.keys[size_t(drag + 1)].t) { std::swap(g.keys[size_t(drag)], g.keys[size_t(drag + 1)]); ++drag; }
      sel = drag;
      changed = true;
    } else {
      drag = -1;
    }
  } else {
    drag = -1;
  }
  for (size_t i = 0; i < g.keys.size(); ++i) {
    const float x = o.x + size.x * g.keys[i].t, y = o.y + size.y;
    const ImU32 cc = int(i) == sel ? col(1, 1, 1) : col(0.6f, 0.6f, 0.65f);
    dl->AddTriangleFilled(ImVec2(x, y + 1), ImVec2(x - 5, y + 11), ImVec2(x + 5, y + 11), cc);
  }
  st->SetInt(sel_id, sel);
  st->SetInt(drag_id, drag);
  if (sel >= 0 && size_t(sel) < g.keys.size()) {
    GradientKey& k = g.keys[size_t(sel)];
    ImGui::SetNextItemWidth(-90);
    if (ImGui::ColorEdit4("##stop", k.c, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_HDR)) changed = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(g.keys.size() <= 1);
    if (ImGui::Button("Delete stop")) { g.keys.erase(g.keys.begin() + sel); changed = true; }
    ImGui::EndDisabled();
  }
  ImGui::PopID();
  return changed;
}

bool range_ui(const char* label, vfx::Range& r, float speed, float lo = 0.f, float hi = 1e6f) {
  float v[2] = {r.lo, r.hi};
  if (ImGui::DragFloat2(label, v, speed, lo, hi, "%.3f")) {
    r.lo = v[0];
    r.hi = std::max(v[0], v[1]);
    return true;
  }
  return false;
}

}  // namespace

bool EditorUi::load_effect_file(const std::string& path) {
  fx_.error.clear();
  try {
    fx_.def = vfx::load_effect(path);
    fx_.path = path;
    fx_.loaded = true;
    fx_.dirty = false;
    fx_.emitter = 0;
    return true;
  } catch (const std::exception& e) {
    fx_.error = e.what();
    fx_.loaded = false;
    fx_.path = path;
    return false;
  }
}

const ParticleFrame* EditorUi::particle_frame() {
  const Mat4 v = view().view;
  if (doc_.simulating() && sim_) return sim_->build_particles(v, sim_paused_ ? 0.f : last_dt_);
  return vfxp_->build(v, last_dt_);
}

void EditorUi::vfx_emitter_ui(vfx::EmitterDef& e) {
  using namespace vfx;
  bool ch = false;
  ImGui::PushID(&e);
  int cap = int(e.max_particles);
  ch |= ImGui::DragInt("max particles", &cap, 10.f, 1, 1000000);
  e.max_particles = uint32_t(std::max(cap, 1));
  ch |= ImGui::DragFloat("rate /s", &e.rate, 1.f, 0.f, 1e6f);
  ch |= range_ui("lifetime", e.lifetime, 0.02f, 0.01f);
  ch |= range_ui("speed", e.speed, 0.02f);
  ch |= range_ui("size", e.size, 0.005f, 0.0001f);
  ch |= ImGui::DragFloat3("gravity", e.gravity, 0.05f);
  ch |= ImGui::DragFloat("drag", &e.drag, 0.01f, 0.f, 100.f);
  ch |= ImGui::DragFloat("turbulence", &e.turbulence.strength, 0.05f, 0.f, 100.f);
  ch |= ImGui::ColorEdit4("colour", e.color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar);
  ch |= ImGui::Checkbox("random colour", &e.random_color);
  if (e.random_color) ch |= ImGui::ColorEdit4("colour B", e.color_b, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar);
  ch |= ImGui::Checkbox("local space", &e.local_space);
  static const char* kBlend[] = {"alpha", "additive", "premultiplied"};
  int b = int(e.render.blend);
  if (ImGui::Combo("blend", &b, kBlend, 3)) { e.render.blend = BlendMode(b); ch = true; }
  static const char* kMode[] = {"billboard", "stretched", "mesh", "ribbon", "none"};
  int m = int(e.render.mode);
  if (ImGui::Combo("mode", &m, kMode, 5)) { e.render.mode = RenderMode(m); ch = true; }
  ImGui::SeparatorText("Over lifetime");
  ch |= curve_editor("size", e.size_over_life);
  ch |= curve_editor("speed", e.speed_over_life);
  ch |= curve_editor("spin", e.spin_over_life);
  ch |= gradient_editor("colour", e.color_over_life);
  ImGui::PopID();
  if (ch) fx_.dirty = true;
}

void EditorUi::vfx_panel() {
  if (!ImGui::Begin("Particles")) { ImGui::End(); return; }
  VfxPreview& pv = *vfxp_;
  const bool avail = pv.available();
  const bool active = pv.active();
  const uint64_t sel = doc_.primary();
  const vfx::ParticleEmitter* comp = sel ? doc_.world.get<vfx::ParticleEmitter>(doc_.find(sel)) : nullptr;
  if (!avail) ImGui::TextDisabled("Simulate plays the scene's emitters; the preview is off while it runs");
  ImGui::BeginDisabled(!avail);
  if (!active) {
    if (ImGui::Button("Start preview")) start_vfx_preview();
    ImGui::SameLine();
    ImGui::TextDisabled("Plays every ParticleEmitter in the scene. Nothing is saved or added to undo; Stop restores the scene.");
  } else {
    if (ImGui::Button("Stop preview")) pv.stop();
    ImGui::SameLine();
    if (ImGui::Button(pv.paused() ? "Resume" : "Pause")) pv.set_paused(!pv.paused());
    ImGui::SameLine();
    if (ImGui::Button("Restart")) pv.restart(0);
    ImGui::SameLine();
    ImGui::BeginDisabled(!comp);
    if (ImGui::Button("Restart selected")) pv.restart(sel);
    ImGui::SameLine();
    if (ImGui::Button("Burst 30")) pv.burst(sel, 30);
    ImGui::SameLine();
    if (ImGui::Button("Stop emitting")) pv.stop_emitting(sel);
    ImGui::EndDisabled();
    ImGui::SameLine();
    float sp = pv.speed();
    ImGui::SetNextItemWidth(100);
    if (ImGui::SliderFloat("Speed", &sp, 0.05f, 2.f, "%.2fx")) pv.set_speed(sp);
    ImGui::TextDisabled("%u effects, %u live particles, %u sounds started%s%s", pv.effect_count(), pv.live_particles(), pv.sounds_played(),
                        pv.last_error().empty() ? "" : "  |  ", pv.last_error().c_str());
  }
  ImGui::EndDisabled();
  ImGui::Separator();

  if (comp && comp->effect[0] && fx_.path != comp->effect) load_effect_file(comp->effect);
  if (!comp && !fx_.loaded && fx_.error.empty()) {
    ImGui::TextDisabled("Select an entity with a ParticleEmitter (Add Component > ParticleEmitter) to edit its effect.");
  }
  if (!fx_.error.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s: %s", fx_.path.c_str(), fx_.error.c_str());
  if (fx_.loaded) {
    ImGui::Text("%s%s", fx_.path.c_str(), fx_.dirty ? " *" : "");
    ImGui::SameLine();
    const bool can_save = fx_.dirty;
    ImGui::BeginDisabled(!can_save);
    if (ImGui::Button("Save")) {
      try {
        vfx::EffectDef copy = fx_.def;
        copy.finalize();  // reject what the simulation would reject, before the file is touched
        vfx::save_effect(copy, fx_.path);
        fx_.dirty = false;
        fx_.error.clear();
        log("saved " + fx_.path);
        if (pv.active()) pv.reload_effects();
      } catch (const std::exception& e) {
        fx_.error = e.what();
      }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Revert")) load_effect_file(fx_.path);
    vfx::EffectDef& d = fx_.def;
    ImGui::SetNextItemWidth(70);
    ImGui::DragFloat("duration", &d.duration, 0.05f, 0.01f, 600.f);
    if (ImGui::IsItemEdited()) fx_.dirty = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("loop", &d.loop)) fx_.dirty = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("prewarm", &d.prewarm)) fx_.dirty = true;
    ImGui::SameLine();
    bool gpu = d.simulation == vfx::Simulation::Gpu;
    if (ImGui::Checkbox("GPU simulation", &gpu)) { d.simulation = gpu ? vfx::Simulation::Gpu : vfx::Simulation::Cpu; fx_.dirty = true; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Compute-shader simulation: no sub-emitters, sounds, world collisions, ribbons, meshes or lights (Save checks)");
    ImGui::BeginChild("emitters", ImVec2(150, 0), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < d.emitters.size(); ++i)
      if (ImGui::Selectable((d.emitters[i].name + "##" + std::to_string(i)).c_str(), int(i) == fx_.emitter)) fx_.emitter = int(i);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("emitter_settings", ImVec2(0, 0));
    if (fx_scroll_ >= 0.f) { ImGui::SetScrollY(fx_scroll_); }
    if (fx_.emitter >= 0 && size_t(fx_.emitter) < d.emitters.size()) vfx_emitter_ui(d.emitters[size_t(fx_.emitter)]);
    ImGui::EndChild();
  }
  ImGui::End();
}

}  // namespace ignis::editor
