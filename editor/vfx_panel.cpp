// The editor's "Particles" panel: preview of the scene's ParticleEmitter components (play / pause / restart / burst) and an editor for the effect file
// behind the selected emitter: emitter settings, over-life curves and the colour gradient, saved back to the .vfx.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <imgui_internal.h>

#include <filesystem>

#include "editor_ui.h"

namespace ignis::editor {
namespace fs = std::filesystem;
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

bool text_ui(const char* label, std::string& s) {
  char buf[256];
  std::snprintf(buf, sizeof buf, "%s", s.c_str());
  if (ImGui::InputText(label, buf, sizeof buf)) { s = buf; return true; }
  return false;
}
bool combo_ui(const char* label, int& v, const char* const* names, int n) { return ImGui::Combo(label, &v, names, n); }
bool bool_ui(const char* label, bool& v) { return ImGui::Checkbox(label, &v); }
bool uint_ui(const char* label, uint32_t& v, float speed = 1.f, int lo = 0, int hi = 1000000) {
  int x = int(v);
  if (ImGui::DragInt(label, &x, speed, lo, hi)) { v = uint32_t(std::max(x, lo)); return true; }
  return false;
}
const char* const kShapes[] = {"point", "sphere", "box", "cone", "disc", "mesh"};
const char* const kDirs[] = {"shape", "up", "outward", "random"};
const char* const kEvents[] = {"birth", "death", "collision"};
const char* const kColl[] = {"none", "plane", "world"};
const char* const kBlends[] = {"alpha", "additive", "premultiplied"};
const char* const kModes[] = {"billboard", "stretched", "mesh", "ribbon", "none"};

}  // namespace

bool EditorUi::load_effect_file(const std::string& path) {
  fx_.error.clear();
  fx_.undo.clear();
  fx_.redo.clear();
  fx_.in_edit = false;
  try {
    fx_.def = vfx::load_effect(path);
    fx_.last = fx_.def;
    fx_.path = path;
    fx_.loaded = true;
    fx_.dirty = false;
    fx_.emitter = 0;
    fx_.check_pending = true;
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

// A path chosen in a file dialog goes into the emitter's field, relative to the effect's directory when it lies below it.
void EditorUi::set_effect_path(int emitter, int kind, const std::string& chosen) {
  if (!fx_.loaded || emitter < 0 || size_t(emitter) >= fx_.def.emitters.size()) return;
  std::string p = chosen;
  std::error_code ec;
  const fs::path base = fx_.def.dir.empty() ? fs::path(".") : fs::path(fx_.def.dir);
  const fs::path rel = fs::relative(fs::path(chosen), base, ec);
  if (!ec && !rel.empty() && *rel.begin() != "..") p = rel.generic_string();
  fx_.undo.push_back(fx_.last);  // (the dialog's answer arrives outside the panel's own change tracking)
  fx_.redo.clear();
  fx_.dirty = true;
  fx_.check_pending = true;
  vfx::EmitterDef& e = fx_.def.emitters[size_t(emitter)];
  if (kind == 0) e.render.texture = p;
  else if (kind == 1) e.render.mesh = p;
  else if (kind >= 100 && size_t(kind - 100) < e.sounds.size()) e.sounds[size_t(kind - 100)].sound = p;
}

void EditorUi::vfx_emitter_ui(vfx::EmitterDef& e) {
  using namespace vfx;
  bool ch = false;
  const int ei = fx_.emitter;
  auto header = [&](const char* name, ImGuiTreeNodeFlags flags = 0) {
    if (fx_open_all_) ImGui::SetNextItemOpen(true);
    return ImGui::CollapsingHeader(name, flags);
  };
  ImGui::PushID(&e);
  auto path_row = [&](const char* label, std::string& s, int kind, std::vector<std::string> exts) {
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(-60);
    ch |= text_ui("##path", s);
    ImGui::SameLine();
    if (ImGui::Button("..."))
      dialog_.open(FileDialog::Mode::Open, std::string("Choose ") + label, fx_.def.dir.empty() ? files_.dir() : fs::path(fx_.def.dir), std::move(exts), "",
                   [this, ei, kind](const std::string& p) { set_effect_path(ei, kind, p); });
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
    ImGui::PopID();
  };

  if (header("Emission", ImGuiTreeNodeFlags_DefaultOpen)) {
    ch |= uint_ui("max particles", e.max_particles, 10.f, 1);
    ch |= ImGui::DragFloat("rate /s", &e.rate, 1.f, 0.f, 1e6f);
    ch |= ImGui::DragFloat("rate per metre", &e.rate_over_distance, 0.5f, 0.f, 1e6f);
    ch |= ImGui::DragFloat("start delay", &e.start_delay, 0.02f, 0.f, 600.f);
    ch |= bool_ui("local space", e.local_space);
    ch |= ImGui::DragFloat("inherit velocity", &e.inherit_velocity, 0.01f, 0.f, 2.f);
    ImGui::TextDisabled("Bursts");
    int del = -1;
    for (size_t i = 0; i < e.bursts.size(); ++i) {
      Burst& b = e.bursts[i];
      ImGui::PushID(int(i));
      ImGui::SetNextItemWidth(70);
      ch |= ImGui::DragFloat("##t", &b.time, 0.02f, 0.f, 600.f, "t %.2f");
      ImGui::SameLine();
      float c[2] = {b.count.lo, b.count.hi};
      ImGui::SetNextItemWidth(110);
      if (ImGui::DragFloat2("##n", c, 1.f, 0.f, 1e5f, "%.0f")) { b.count.lo = c[0]; b.count.hi = std::max(c[0], c[1]); ch = true; }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ch |= uint_ui("##cy", b.cycles, 0.2f, 0, 10000);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("cycles (0 = repeat until the effect ends)");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ch |= ImGui::DragFloat("##iv", &b.interval, 0.02f, 0.f, 600.f, "every %.2f");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70);
      ch |= ImGui::DragFloat("##pr", &b.probability, 0.01f, 0.f, 1.f, "p %.2f");
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) del = int(i);
      ImGui::PopID();
    }
    if (del >= 0) { e.bursts.erase(e.bursts.begin() + del); ch = true; }
    if (ImGui::SmallButton("Add burst")) { Burst b; b.count = {10.f, 10.f}; e.bursts.push_back(b); ch = true; }
  }

  if (header("Shape")) {
    ShapeDef& sh = e.shape;
    int t = int(sh.type);
    if (combo_ui("type", t, kShapes, 6)) { sh.type = ShapeType(t); ch = true; }
    if (sh.type == ShapeType::Sphere || sh.type == ShapeType::Disc || sh.type == ShapeType::Cone) ch |= ImGui::DragFloat("radius", &sh.radius, 0.01f, 0.f, 1000.f);
    if (sh.type == ShapeType::Box) ch |= ImGui::DragFloat3("size", sh.size, 0.02f, 0.f, 1000.f);
    if (sh.type == ShapeType::Cone) ch |= ImGui::DragFloat("angle", &sh.angle, 0.5f, 0.f, 89.f);
    if (sh.type == ShapeType::Mesh) ImGui::TextDisabled("%zu vertices (the mesh is edited in the JSON; the editor keeps it)", sh.positions.size() / 3);
    if (sh.type != ShapeType::Point && sh.type != ShapeType::Mesh) ch |= bool_ui("surface only", sh.surface);
    int d = int(sh.direction);
    if (combo_ui("direction", d, kDirs, 4)) { sh.direction = Direction(d); ch = true; }
    ch |= ImGui::DragFloat("spread", &sh.spread, 0.5f, 0.f, 180.f);
  }

  if (header("Particle", ImGuiTreeNodeFlags_DefaultOpen)) {
    ch |= range_ui("lifetime", e.lifetime, 0.02f, 0.01f);
    ch |= range_ui("speed", e.speed, 0.02f);
    ch |= range_ui("size", e.size, 0.005f, 0.0001f);
    ch |= range_ui("rotation (rad)", e.rotation, 0.02f, -100.f);
    ch |= range_ui("spin (rad/s)", e.angular_velocity, 0.05f, -1000.f);
    ch |= ImGui::ColorEdit4("colour", e.color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar);
    ch |= bool_ui("random colour", e.random_color);
    if (e.random_color) ch |= ImGui::ColorEdit4("colour B", e.color_b, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_AlphaBar);
  }

  if (header("Forces")) {
    ch |= ImGui::DragFloat3("gravity", e.gravity, 0.05f);
    ch |= ImGui::DragFloat("drag", &e.drag, 0.01f, 0.f, 100.f);
    Turbulence& tb = e.turbulence;
    ch |= ImGui::DragFloat("turbulence", &tb.strength, 0.05f, 0.f, 100.f);
    if (tb.strength != 0.f) {
      ch |= ImGui::DragFloat("  frequency", &tb.frequency, 0.02f, 0.01f, 100.f);
      ch |= ImGui::DragFloat3("  scroll", tb.scroll, 0.02f);
      ch |= uint_ui("  octaves", tb.octaves, 0.1f, 1, 4);
    }
    ImGui::TextDisabled("Attractors");
    int del = -1;
    for (size_t i = 0; i < e.attractors.size(); ++i) {
      Attractor& a = e.attractors[i];
      ImGui::PushID(int(i));
      ch |= ImGui::DragFloat3("position", a.position, 0.05f);
      ch |= ImGui::DragFloat("strength", &a.strength, 0.05f);
      ch |= ImGui::DragFloat("radius", &a.radius, 0.05f, 0.f, 1000.f);
      ch |= ImGui::DragFloat("swirl", &a.swirl, 0.05f);
      ch |= ImGui::DragFloat("kill radius", &a.kill_radius, 0.01f, 0.f, 1000.f);
      if (ImGui::SmallButton("Remove attractor")) del = int(i);
      ImGui::Separator();
      ImGui::PopID();
    }
    if (del >= 0) { e.attractors.erase(e.attractors.begin() + del); ch = true; }
    if (ImGui::SmallButton("Add attractor")) { e.attractors.push_back(Attractor{}); ch = true; }
  }

  if (header("Collision")) {
    Collision& c = e.collision;
    int m = int(c.mode);
    if (combo_ui("mode", m, kColl, 3)) { c.mode = CollisionMode(m); ch = true; }
    if (c.mode != CollisionMode::None) {
      if (c.mode == CollisionMode::Plane) {
        ch |= ImGui::DragFloat3("normal", c.normal, 0.02f, -1.f, 1.f);
        ch |= ImGui::DragFloat("offset", &c.offset, 0.02f);
      }
      ch |= ImGui::DragFloat("bounce", &c.bounce, 0.01f, 0.f, 2.f);
      ch |= ImGui::DragFloat("friction", &c.friction, 0.01f, 0.f, 1.f);
      ch |= ImGui::DragFloat("lifetime loss", &c.lifetime_loss, 0.01f, 0.f, 1.f);
      ch |= ImGui::DragFloat("radius", &c.radius, 0.005f, 0.f, 10.f);
      ch |= bool_ui("kill on hit", c.kill);
      ch |= uint_ui("max hits", c.max_hits, 0.2f, 0, 10000);
    }
    if (c.mode == CollisionMode::World && !fx_.def.emitters.empty()) ImGui::TextDisabled("World collisions use the physics colliders (Simulate / ignis_run); the preview has none.");
  }

  if (header("Events")) {
    ImGui::TextDisabled("Sub-emitters");
    int del = -1;
    for (size_t i = 0; i < e.sub_emitters.size(); ++i) {
      SubEmitter& s = e.sub_emitters[i];
      ImGui::PushID(int(i));
      int on = int(s.on);
      ImGui::SetNextItemWidth(100);
      if (combo_ui("##on", on, kEvents, 3)) { s.on = EventKind(on); ch = true; }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(130);
      if (ImGui::BeginCombo("##em", s.emitter.empty() ? "(emitter)" : s.emitter.c_str())) {
        for (const EmitterDef& o : fx_.def.emitters)
          if (&o != &e && ImGui::Selectable(o.name.c_str(), o.name == s.emitter)) { s.emitter = o.name; ch = true; }
        ImGui::EndCombo();
      }
      ImGui::SameLine();
      float c[2] = {s.count.lo, s.count.hi};
      ImGui::SetNextItemWidth(100);
      if (ImGui::DragFloat2("##n", c, 0.2f, 0.f, 1e4f, "%.0f")) { s.count.lo = c[0]; s.count.hi = std::max(c[0], c[1]); ch = true; }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(60);
      ch |= ImGui::DragFloat("##p", &s.probability, 0.01f, 0.f, 1.f, "p %.2f");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(60);
      ch |= ImGui::DragFloat("##iv", &s.inherit_velocity, 0.01f, 0.f, 2.f, "v %.2f");
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) del = int(i);
      ImGui::PopID();
    }
    if (del >= 0) { e.sub_emitters.erase(e.sub_emitters.begin() + del); ch = true; }
    if (ImGui::SmallButton("Add sub-emitter")) { e.sub_emitters.push_back(SubEmitter{}); ch = true; }
    ImGui::TextDisabled("Sounds");
    del = -1;
    for (size_t i = 0; i < e.sounds.size(); ++i) {
      SoundHook& h = e.sounds[i];
      ImGui::PushID(int(i) + 1000);
      int on = int(h.on);
      ImGui::SetNextItemWidth(100);
      if (combo_ui("##on", on, kEvents, 3)) { h.on = EventKind(on); ch = true; }
      ImGui::SameLine();
      path_row("sound", h.sound, 100 + int(i), {".sound", ".wav", ".ogg", ".flac", ".mp3"});
      ImGui::SetNextItemWidth(70);
      ch |= ImGui::DragFloat("##db", &h.volume_db, 0.1f, -60.f, 24.f, "%.1f dB");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(80);
      ch |= ImGui::DragFloat("##mi", &h.min_interval, 0.005f, 0.f, 10.f, "every %.2fs");
      if (h.on == EventKind::Collision) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80);
        ch |= ImGui::DragFloat("##ms", &h.min_speed, 0.05f, 0.f, 100.f, "> %.1f m/s");
      }
      ImGui::SameLine();
      ImGui::SetNextItemWidth(60);
      ch |= ImGui::DragFloat("##pr", &h.probability, 0.01f, 0.f, 1.f, "p %.2f");
      ImGui::SameLine();
      if (ImGui::SmallButton("x")) del = int(i);
      ImGui::PopID();
    }
    if (del >= 0) { e.sounds.erase(e.sounds.begin() + del); ch = true; }
    if (ImGui::SmallButton("Add sound")) { e.sounds.push_back(SoundHook{}); ch = true; }
  }

  if (header("Render", ImGuiTreeNodeFlags_DefaultOpen)) {
    RenderDef& r = e.render;
    int m = int(r.mode);
    if (combo_ui("mode", m, kModes, 5)) { r.mode = RenderMode(m); ch = true; }
    int b = int(r.blend);
    if (combo_ui("blend", b, kBlends, 3)) { r.blend = BlendMode(b); ch = true; }
    if (r.mode == RenderMode::Mesh) path_row("mesh", r.mesh, 1, {".gltf", ".glb"});
    else path_row("texture", r.texture, 0, {".png", ".jpg", ".jpeg", ".tga", ".bmp"});
    uint32_t cols = r.flipbook_columns, rows = r.flipbook_rows;
    ImGui::SetNextItemWidth(70);
    if (uint_ui("##fc", cols, 0.2f, 1, 64)) { r.flipbook_columns = cols; ch = true; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    if (uint_ui("##fr", rows, 0.2f, 1, 64)) { r.flipbook_rows = rows; ch = true; }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ch |= ImGui::DragFloat("flipbook cols x rows, fps", &r.flipbook_fps, 0.1f, 0.f, 240.f);
    ch |= ImGui::DragFloat("soft distance", &r.soft_distance, 0.01f, 0.f, 10.f);
    ch |= bool_ui("lit", r.lit);
    ch |= bool_ui("sort (alpha only)", r.sort);
    if (r.mode == RenderMode::Stretched) {
      ch |= ImGui::DragFloat("stretch speed scale", &r.stretch_speed, 0.005f, 0.f, 10.f);
      ch |= ImGui::DragFloat("stretch length scale", &r.stretch_length, 0.01f, 0.f, 100.f);
    }
    if (r.mode == RenderMode::Ribbon) {
      ch |= ImGui::DragFloat("trail lifetime", &r.trail_lifetime, 0.01f, 0.01f, 30.f);
      ch |= ImGui::DragFloat("trail width", &r.trail_width, 0.01f, 0.f, 10.f);
      ch |= ImGui::DragFloat("trail min distance", &r.trail_min_distance, 0.002f, 0.0005f, 5.f);
      ch |= uint_ui("trail max points", r.trail_max_points, 0.5f, 2, 1024);
    }
  }

  if (header("Light")) {
    LightDef& l = e.light;
    ch |= ImGui::DragFloat("intensity", &l.intensity, 0.05f, 0.f, 1000.f);
    if (l.intensity > 0.f) {
      ch |= ImGui::DragFloat("range", &l.range, 0.05f, 0.f, 1000.f);
      ch |= ImGui::DragFloat("fraction", &l.fraction, 0.01f, 0.f, 1.f);
      ch |= uint_ui("max lights", l.max_lights, 0.2f, 1, 16);
      ch |= ImGui::ColorEdit3("colour (black = particle's)", l.color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
      ch |= curve_editor("intensity over life", l.intensity_over_life);
    }
  }

  if (header("Over lifetime", ImGuiTreeNodeFlags_DefaultOpen)) {
    ch |= curve_editor("size", e.size_over_life);
    ch |= curve_editor("speed", e.speed_over_life);
    ch |= curve_editor("spin", e.spin_over_life);
    ch |= gradient_editor("colour", e.color_over_life);
  }
  ImGui::PopID();
  if (ch) fx_.changed = true;
}

void EditorUi::vfx_panel() {
  if (!ImGui::Begin(panel_id("Particles").c_str())) { ImGui::End(); return; }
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
    ImGui::TextDisabled("Select an entity with a ParticleEmitter (Add Component > ParticleEmitter) to edit its effect, or:");
    if (ImGui::Button("Open effect...")) dialog_.open(FileDialog::Mode::Open, "Open effect", files_.dir(), {".vfx"}, "", [this](const std::string& p) { load_effect_file(p); });
    ImGui::SameLine();
    if (ImGui::Button("New effect...")) dialog_.open(FileDialog::Mode::Save, "New effect", files_.dir(), {".vfx"}, "effect.vfx", [this](const std::string& p) {
      vfx::EffectDef d;
      vfx::EmitterDef e;
      e.name = "emitter";
      e.rate = 20.f;
      e.lifetime = {1.f, 1.5f};
      e.speed = {1.f, 2.f};
      e.size = {0.1f, 0.15f};
      e.shape.type = vfx::ShapeType::Cone;
      e.shape.radius = 0.1f;
      e.shape.direction = vfx::Direction::Up;
      d.emitters.push_back(e);
      try { vfx::save_effect(d, p); load_effect_file(p); } catch (const std::exception& ex) { fx_.error = ex.what(); }
    });
  }
  if (!fx_.error.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s: %s", fx_.path.c_str(), fx_.error.c_str());
  if (fx_.loaded) {
    fx_.changed = false;
    vfx::EffectDef& d = fx_.def;
    ImGui::Text("%s%s", fx_.path.c_str(), fx_.dirty ? " *" : "");
    ImGui::SameLine();
    ImGui::BeginDisabled(!fx_.dirty);
    if (ImGui::Button("Save")) {
      try {
        vfx::EffectDef copy = d;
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
    if (ImGui::Button("Revert")) { load_effect_file(fx_.path); ImGui::End(); return; }
    ImGui::SameLine();
    ImGui::BeginDisabled(fx_.undo.empty());
    if (ImGui::Button("Undo")) { fx_.redo.push_back(d); d = fx_.undo.back(); fx_.undo.pop_back(); fx_.last = d; fx_.dirty = true; fx_.check_pending = true; fx_.in_edit = false; }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(fx_.redo.empty());
    if (ImGui::Button("Redo")) { fx_.undo.push_back(d); d = fx_.redo.back(); fx_.redo.pop_back(); fx_.last = d; fx_.dirty = true; fx_.check_pending = true; fx_.in_edit = false; }
    ImGui::EndDisabled();
    if (!fx_.warning.empty()) ImGui::TextColored(ImVec4(1.f, 0.75f, 0.35f, 1.f), "Save would be refused: %s", fx_.warning.c_str());

    ImGui::SetNextItemWidth(70);
    ImGui::DragFloat("duration", &d.duration, 0.05f, 0.01f, 600.f);
    if (ImGui::IsItemEdited()) fx_.changed = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("loop", &d.loop)) fx_.changed = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("prewarm", &d.prewarm)) fx_.changed = true;
    ImGui::SameLine();
    bool gpu = d.simulation == vfx::Simulation::Gpu;
    if (ImGui::Checkbox("GPU simulation", &gpu)) { d.simulation = gpu ? vfx::Simulation::Gpu : vfx::Simulation::Cpu; fx_.changed = true; }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Compute-shader simulation: no sub-emitters, sounds, world collisions, ribbons, meshes or lights (Save checks)");
    ImGui::SameLine();
    int seed = int(d.seed);
    ImGui::SetNextItemWidth(80);
    if (ImGui::DragInt("seed", &seed, 1.f, 0, 1 << 30)) { d.seed = uint64_t(seed); fx_.changed = true; }

    ImGui::BeginChild("emitters", ImVec2(170, 0), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < d.emitters.size(); ++i)
      if (ImGui::Selectable((d.emitters[i].name + "##" + std::to_string(i)).c_str(), int(i) == fx_.emitter)) fx_.emitter = int(i);
    ImGui::Separator();
    const size_t cur = size_t(std::clamp(fx_.emitter, 0, std::max(int(d.emitters.size()) - 1, 0)));
    if (ImGui::SmallButton("+")) {
      vfx::EmitterDef e;
      e.name = "emitter " + std::to_string(d.emitters.size() + 1);
      e.rate = 20.f;
      e.lifetime = {1.f, 1.5f};
      e.speed = {1.f, 2.f};
      e.size = {0.1f, 0.15f};
      e.shape.type = vfx::ShapeType::Cone;
      e.shape.radius = 0.1f;
      e.shape.direction = vfx::Direction::Up;
      d.emitters.push_back(e);
      fx_.emitter = int(d.emitters.size()) - 1;
      fx_.changed = true;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(d.emitters.empty());
    if (ImGui::SmallButton("dup")) {
      vfx::EmitterDef e = d.emitters[cur];
      e.name += " copy";
      d.emitters.insert(d.emitters.begin() + long(cur) + 1, e);
      fx_.emitter = int(cur) + 1;
      fx_.changed = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("del")) {
      const std::string gone = d.emitters[cur].name;
      d.emitters.erase(d.emitters.begin() + long(cur));
      for (auto& o : d.emitters)  // sub-emitters that pointed at it go with it
        o.sub_emitters.erase(std::remove_if(o.sub_emitters.begin(), o.sub_emitters.end(), [&](const vfx::SubEmitter& s) { return s.emitter == gone; }), o.sub_emitters.end());
      fx_.emitter = std::max(0, int(cur) - 1);
      fx_.changed = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("^") && cur > 0) { std::swap(d.emitters[cur], d.emitters[cur - 1]); fx_.emitter = int(cur) - 1; fx_.changed = true; }
    ImGui::SameLine();
    if (ImGui::SmallButton("v") && cur + 1 < d.emitters.size()) { std::swap(d.emitters[cur], d.emitters[cur + 1]); fx_.emitter = int(cur) + 1; fx_.changed = true; }
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("emitter_settings", ImVec2(0, 0));
    if (fx_scroll_ >= 0.f) ImGui::SetScrollY(fx_scroll_);
    if (fx_.emitter >= 0 && size_t(fx_.emitter) < d.emitters.size()) {
      vfx::EmitterDef& e = d.emitters[size_t(fx_.emitter)];
      const std::string old_name = e.name;
      ImGui::SetNextItemWidth(-1);
      if (text_ui("##name", e.name) && e.name != old_name) {
        for (auto& o : d.emitters)  // keep sub-emitter references pointing at it
          for (auto& s : o.sub_emitters)
            if (s.emitter == old_name) s.emitter = e.name;
        fx_.changed = true;
      }
      vfx_emitter_ui(e);
    }
    ImGui::EndChild();

    // history and validation: one undo step per drag / edit session, the state before it is what was last frame's
    if (fx_.changed) {
      if (!fx_.in_edit) {
        fx_.undo.push_back(fx_.last);
        if (fx_.undo.size() > 64) fx_.undo.erase(fx_.undo.begin());
        fx_.redo.clear();
        fx_.in_edit = true;
      }
      fx_.dirty = true;
      fx_.check_pending = true;
    }
    if (!ImGui::IsAnyItemActive() && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) fx_.in_edit = false;
    fx_.last = d;
    if (fx_.check_pending) {
      fx_.check_pending = false;
      fx_.warning.clear();
      try { vfx::EffectDef copy = d; copy.finalize(); } catch (const std::exception& e) { fx_.warning = e.what(); }
    }
  }
  ImGui::End();
}

}  // namespace ignis::editor
