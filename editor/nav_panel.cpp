// The Navigation panel: bake the scene's navmesh, see it, test paths between two entities, add obstacles / areas / links to the selection.
#include <chrono>
#include <cstdio>
#include <cstring>

#include "editor_ui.h"

namespace ignis::editor {

bool EditorUi::bake_navmesh() {
  if (doc_.simulating()) { error("stop the simulation before baking"); return false; }
  doc_.update();   // world matrices of the volume and the geometry
  const auto t0 = std::chrono::steady_clock::now();
  std::string err;
  nav_.forget_entities();
  nav::NavInputs in;
  in.terrain = &terrain_;
  in.assets = &doc_.assets;
  const bool ok = nav_.bake(doc_.world, in, false, &err);
  nav_bake_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  nav_error_ = ok ? std::string() : err;
  if (!ok) { error("navigation: " + err); return false; }
  const nav::Stats st = nav_.mesh.stats();
  char msg[160];
  std::snprintf(msg, sizeof msg, "navigation: baked %u polygons in %u tiles (%.1f ms)", st.polygons, st.tiles, nav_bake_ms_);
  log(msg);
  nav_update_test();
  return true;
}

void EditorUi::set_nav_test(uint64_t from, uint64_t to) {
  nav_test_a_ = from;
  nav_test_b_ = to;
  nav_update_test();
}

void EditorUi::nav_update_test() {
  nav_test_path_ = nav::Path();
  if (!nav_.mesh.valid() || !nav_test_a_ || !nav_test_b_) return;
  const Entity a = doc_.find(nav_test_a_), b = doc_.find(nav_test_b_);
  const WorldMatrix *wa = a.valid() ? doc_.world.get<WorldMatrix>(a) : nullptr, *wb = b.valid() ? doc_.world.get<WorldMatrix>(b) : nullptr;
  if (!wa || !wb) return;
  const float pa[3] = {wa->m.m[12], wa->m.m[13], wa->m.m[14]}, pb[3] = {wb->m.m[12], wb->m.m[13], wb->m.m[14]};
  nav_.mesh.find_path(pa, pb, nav_.default_filter(), &nav_test_path_);
}

void EditorUi::nav_panel() {
  if (!ImGui::Begin(panel_id("Navigation").c_str())) { ImGui::End(); return; }
  const bool locked = doc_.locked();
  Entity volume;
  doc_.world.each<nav::NavMeshVolume>([&](Entity e, nav::NavMeshVolume& v) { if (!volume.valid() && v.enabled) volume = e; });
  if (!volume.valid()) {
    ImGui::TextWrapped("No NavMesh volume in the scene. A volume marks the area to bake and the size of the agents that will walk it.");
    ImGui::BeginDisabled(locked);
    if (ImGui::Button("Add NavMesh volume")) {
      Transform t;
      t.position[1] = 10.f;
      const uint64_t u = doc_.create_entity("NavMesh", 0, &t);
      nav::NavMeshVolume v;
      doc_.add_component(u, doc_.nav.mesh);
      doc_.set_component(u, doc_.nav.mesh, &v);
      doc_.select_only({u});
      log("added a NavMesh volume: size and agent settings are in the Inspector");
    }
    ImGui::EndDisabled();
    ImGui::End();
    return;
  }
  const nav::NavMeshVolume* vol = doc_.world.get<nav::NavMeshVolume>(volume);
  ImGui::Text("Volume: %.0f x %.0f x %.0f m, agent radius %.2f, height %.2f, climb %.2f, slope %.0f deg", vol->size[0], vol->size[1], vol->size[2], vol->agent_radius, vol->agent_height, vol->max_climb, vol->max_slope);
  ImGui::BeginDisabled(locked);
  if (ImGui::Button("Bake")) bake_navmesh();
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (nav_.mesh.valid()) {
    const nav::Stats st = nav_.mesh.stats();
    ImGui::Text("%u polygons, %u tiles, %.1f KB (baked in %.1f ms)", st.polygons, st.tiles, double(st.bytes) / 1024.0, nav_bake_ms_);
  } else {
    ImGui::TextDisabled("not baked");
  }
  if (!nav_error_.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", nav_error_.c_str());
  ImGui::Checkbox("Show navmesh", &show_navmesh_);
  ImGui::SameLine();
  ImGui::Checkbox("Show nav gizmos", &show_nav_gizmos_);
  // baked file
  const bool has_file = vol->file[0] != 0;
  ImGui::BeginDisabled(!nav_.mesh.valid());
  if (ImGui::Button("Save baked mesh")) {
    std::string path = vol->file;
    if (path.empty()) {
      path = "navmesh.ignisnav";
      nav::NavMeshVolume v = *vol;
      std::snprintf(v.file, sizeof v.file, "%s", path.c_str());
      doc_.set_component(doc_.uid_of(volume), doc_.nav.mesh, &v);
    }
    std::string err;
    if (nav_.save(doc_.world, path, &err)) log("navigation: saved " + path + " (the scene now loads it instead of baking)"); else error("navigation: " + err);
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextDisabled(has_file ? "file: %s" : "no file: the mesh is baked when the scene loads", vol->file);

  ImGui::Separator();
  ImGui::TextUnformatted("Path test");
  const std::vector<uint64_t>& sel = doc_.selection();
  ImGui::BeginDisabled(sel.empty());
  if (ImGui::Button("Start = selection")) { nav_test_a_ = doc_.primary(); nav_update_test(); }
  ImGui::SameLine();
  if (ImGui::Button("Goal = selection")) { nav_test_b_ = doc_.primary(); nav_update_test(); }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Clear")) { nav_test_a_ = nav_test_b_ = 0; nav_test_path_ = nav::Path(); }
  auto name_of = [&](uint64_t u) { return u ? doc_.name_of(u) : std::string("-"); };
  ImGui::Text("%s  ->  %s", name_of(nav_test_a_).c_str(), name_of(nav_test_b_).c_str());
  if (nav_test_path_.found()) ImGui::Text("%zu corners, %.1f m%s", nav_test_path_.points.size(), nav_test_path_.length(), nav_test_path_.complete ? "" : "  (the goal is unreachable: path ends at the nearest point)");
  else if (nav_test_a_ && nav_test_b_) ImGui::TextDisabled("no path (bake first, and keep both entities near the mesh)");

  ImGui::Separator();
  ImGui::TextUnformatted("Add to the selected entity");
  ImGui::BeginDisabled(locked || sel.empty());
  if (ImGui::Button("Agent")) doc_.add_component(doc_.primary(), doc_.nav.agent);
  ImGui::SameLine();
  if (ImGui::Button("Obstacle")) doc_.add_component(doc_.primary(), doc_.nav.obstacle);
  ImGui::SameLine();
  if (ImGui::Button("Area")) doc_.add_component(doc_.primary(), doc_.nav.area);
  ImGui::SameLine();
  if (ImGui::Button("Link") && doc_.add_component(doc_.primary(), doc_.nav.link)) {   // the far end starts 3 m to the side
    nav::NavLink l;
    if (const WorldMatrix* wm = doc_.world.get<WorldMatrix>(doc_.find(doc_.primary()))) { l.end[0] = wm->m.m[12] + 3.f; l.end[1] = wm->m.m[13]; l.end[2] = wm->m.m[14]; }
    doc_.set_component(doc_.primary(), doc_.nav.link, &l);
  }
  ImGui::EndDisabled();
  ImGui::TextDisabled("Agents walk while the simulation plays (F5): set NavAgent.move and its destination in the Inspector, or drive them from a script.");
  ImGui::End();
}

}  // namespace ignis::editor
