// The UI designer model: JSON document edits (add / remove / duplicate / move / reparent / wrap), property edits with coalesced undo / redo, live preview
// (including bad values keeping the last good preview), picking, selection and save / load round trips.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>

#include "check.h"
#include "editor/ui_designer.h"
using namespace ignis;
using namespace ignis::editor;

static std::shared_ptr<ui::Font> load(const char* file) {
  std::string err;
  auto f = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/" + file, &err);
  CHECK(f);
  return f;
}
static bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }
static std::string types(const UiDesigner& d, const UiPath& parent) {
  std::string s;
  for (size_t i = 0; i < d.child_count(parent); ++i) { UiPath p = parent; p.push_back(uint32_t(i)); s += d.type_of(p)[0]; }
  return s;
}

int main() {
  UiDesigner d;
  d.theme = ui::Theme::dark(load("DejaVuSans.ttf"), load("DejaVuSans-Bold.ttf"));
  d.rebuild();
  CHECK(d.last_error().empty() && !d.dirty() && d.child_count({}) == 1 && d.type_of({}) == "panel" && d.type_of({0}) == "label");

  // ---- structure ----
  CHECK(d.add_child({}, "button") && d.selection() == UiPath({1}) && d.dirty());
  CHECK(d.add_child({}, "toggle") && d.add_child({}, "panel") && d.add_child({2}, "slider"));   // a slider inside the third child? (the toggle): allowed in JSON
  CHECK(!d.add_child({}, "carousel") && !d.add_child({9}, "label"));
  CHECK(types(d, {}) == "lbtp");   // label, button, toggle, panel
  // names stay unique
  CHECK(d.add_child({}, "button") && d.node({4})->find("name")->as_string() == "button_1");
  CHECK(d.preview_doc().find("button") != ui::kNoNode && d.preview_doc().find("button_1") != ui::kNoNode);

  // moving, duplicating, wrapping
  CHECK(d.move({1}, +1) && d.selection() == UiPath({2}) && types(d, {}) == "ltbpb");
  CHECK(!d.move({0}, -1) && !d.move({4}, +1));
  CHECK(d.duplicate({1}) && d.selection() == UiPath({2}) && d.node({2})->find("name")->as_string() == "toggle_1" && d.child_count({}) == 6);
  CHECK(d.wrap_in_panel({2}) && d.type_of({2}) == "panel" && d.type_of({2, 0}) == "toggle" && d.child_count({}) == 6);
  // reparent: into a later sibling (indices shift), into itself refused
  CHECK(!d.reparent({2}, {2, 0}) && !d.reparent({2}, {2}));
  CHECK(d.reparent({0}, {4}) && types(d, {}) == "tpbpb");   // label moved into what is now child 3 (a panel): list shrinks by one
  CHECK(d.selection().size() == 2 && d.type_of(d.selection()) == "label");
  // removal
  const size_t before = d.child_count({});
  CHECK(d.remove(d.selection()) && d.child_count({}) == before && !d.remove({}) && !d.remove({7, 7}));

  // ---- properties and undo ----
  UiDesigner e;
  e.theme = d.theme;
  e.rebuild();
  e.select({0});
  const size_t depth0 = e.undo_depth();
  CHECK(e.set_prop({0}, "text", "Hello") && e.set_prop({0}, "text_size", 30) && e.set_prop({0}, "text_size", 31) && e.set_prop({0}, "text_size", 32));
  CHECK(e.undo_depth() == depth0 + 2);   // the three text_size edits merged into one step
  CHECK(e.node({0})->find("text_size")->as_number() == 32);
  CHECK(e.undo() && e.node({0})->find("text_size")->as_number() == 24);   // back to the new_document value
  CHECK(e.undo() && e.node({0})->find("text")->as_string() == "New UI");
  CHECK(!e.can_undo() || e.undo_depth() == depth0);
  CHECK(e.redo() && e.redo() && e.node({0})->find("text_size")->as_number() == 32 && !e.can_redo());
  CHECK(e.set_prop({0}, "text", "Hello"));   // unchanged value: no new step
  const size_t depth1 = e.undo_depth();
  CHECK(e.set_prop({0}, "text", "Hello") && e.undo_depth() == depth1);
  CHECK(e.clear_prop({0}, "text_size") && !e.node({0})->find("text_size") && !e.clear_prop({0}, "text_size"));
  CHECK(e.undo() && e.node({0})->find("text_size"));
  // a different node's edit does not merge
  e.add_child({}, "slider");
  const size_t depth2 = e.undo_depth();
  CHECK(e.set_prop({1}, "value", 0.2) && e.set_prop({0}, "text", "A") && e.undo_depth() == depth2 + 2);

  // ---- the preview follows, and bad values keep the last good one ----
  ui::UiFrame ef;
  e.build_frame(640, 360, 1.f, 0.016f, &ef);
  ui::Rect r;
  CHECK(e.preview_rect({0}, &r) && r.w > 100 && r.h > 10);
  const ui::NodeId before_bad = e.preview_doc().root;
  CHECK(e.set_prop({0}, "color", "not-a-colour") && !e.last_error().empty());
  CHECK(e.preview_doc().root == before_bad);   // still the previous preview
  CHECK(e.set_prop({0}, "color", "#112233") && e.last_error().empty());
  CHECK(e.set_prop({0}, "bogus_key", 1) && e.last_error().empty() && e.warnings().size() == 1);   // unknown keys are warnings

  // ---- picking ----
  {
    UiDesigner p;
    p.theme = d.theme;
    p.rebuild();
    p.add_child({}, "button");
    p.add_child({}, "panel");
    p.add_child({2}, "label");
    ui::UiFrame fr;
    p.build_frame(640, 360, 1.f, 0.016f, &fr);
    CHECK(!fr.indices.empty());
    ui::Rect br;
    CHECK(p.preview_rect({1}, &br));
    bool found = false;
    UiPath hit = p.pick(br.x + br.w * 0.5f, br.y + br.h * 0.5f, &found);
    CHECK(found && hit == UiPath({1}));   // the button, not its internal label part, not the root
    p.pick(5000.f, 5000.f, &found);
    CHECK(!found);
    // a hidden node cannot be picked
    p.set_prop({1}, "visible", false);
    p.build_frame(640, 360, 1.f, 0.016f, &fr);
    hit = p.pick(br.x + br.w * 0.5f, br.y + br.h * 0.5f, &found);
    CHECK(!found || hit != UiPath({1}));
  }

  // ---- save / load ----
  {
    const std::string path = (std::filesystem::temp_directory_path() / "ignis_designer_test.ui").string();
    CHECK(e.dirty() && e.save(path) && !e.dirty() && e.path() == path);
    UiDesigner f;
    f.theme = d.theme;
    CHECK(f.load(path) && f.doc().dump(0) == e.doc().dump(0) && !f.dirty() && !f.can_undo() && f.last_error().empty());
    // the saved file is a valid asset for the runtime too
    ui::Context ctx(d.theme);
    std::string err;
    ui::UiDocument doc;
    CHECK(ui::load_ui_file(ctx, 0, path, {}, &doc, &err));
    std::string e2;
    CHECK(!f.load("/no/such/file.ui", &e2) && !e2.empty());
    CHECK(f.path() == path);   // a failed load changes nothing
    std::filesystem::remove(path);
    // the sample assets load and edit
    UiDesigner g;
    g.theme = d.theme;
    CHECK(g.load(std::string(IGNIS_SAMPLE_ASSETS) + "/ui/menu.ui") && g.last_error().empty() && g.child_count({}) == 8 && g.type_of({7}) == "list");
    CHECK(g.add_child({7}, "label") && g.type_of({7, 0}) == "label");
  }
  // key table sanity: every Enum has options, every key is unique
  {
    std::set<std::string> seen;
    for (const UiKeyDef& k : ui_key_defs()) {
      CHECK(seen.insert(k.key).second);
      CHECK(k.kind != UiKeyKind::Enum || !k.options.empty());
    }
  }
  std::printf("ui designer ok\n");
  return 0;
}
