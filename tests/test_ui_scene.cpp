// `.ui` assets and the UI in the ECS: JSON -> tree (types, sizes, colours, defaults, warnings, errors), theme blocks, hot reload that keeps widget state,
// the UiCanvas component (scene defaults), screen and world canvases (layout size, projection, ray-cast input, events).
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "scene/transform.h"
#include "ui/ui_scene.h"
using namespace ignis;
using namespace ignis::ui;

static bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }
static std::shared_ptr<Font> load(const char* file) {
  std::string err;
  auto f = Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/" + file, &err);
  CHECK(f);
  return f;
}
static std::string menu_path() { return std::string(IGNIS_SAMPLE_ASSETS) + "/ui/menu.ui"; }
static void write(const std::string& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }

int main() {
  auto regular = load("DejaVuSans.ttf"), bold = load("DejaVuSans-Bold.ttf");
  Theme base = Theme::dark(regular, bold);

  // ---- the sample menu builds every widget kind ----
  {
    Context ctx(base);
    UiDocument doc;
    std::string err;
    CHECK(load_ui_file(ctx, 0, menu_path(), {}, &doc, &err));
    CHECK(doc.warnings.empty());
    CHECK(doc.root != kNoNode && ctx.tree[doc.root].name == "menu");
    const NodeId play = doc.find("play"), music = doc.find("music"), vol = doc.find("volume"), player = doc.find("player"), levels = doc.find("levels");
    CHECK(play != kNoNode && music != kNoNode && vol != kNoNode && player != kNoNode && levels != kNoNode && doc.find("nothing") == kNoNode);
    CHECK(ctx.widget(play)->kind == WidgetKind::Button && ctx.widget(music)->checked && near(ctx.widget(vol)->value, 0.6f));
    CHECK(ctx.widget(player)->max_chars == 16 && ctx.widget(player)->placeholder == "Player name");
    CHECK(ctx.list_size(levels) == 3 && ctx.widget(levels)->selected == 0);
    CHECK(ctx.theme.accent.r > 0.2f && ctx.theme.accent.r < 0.25f);   // "#3a7bf5" from the theme block
    ctx.tree.layout(800, 600);
    const Rect m = ctx.tree[doc.root].rect;
    CHECK(near(m.x, 24) && near(m.y, 24) && near(m.w, 300) && m.h > 200);   // fixed width, fit height, offset from the top-left anchor
    CHECK(near(ctx.tree[doc.find("title")].text_style.size, 28.f) && ctx.tree[doc.find("title")].text_style.font == bold);
    // the button label takes the button text; clicking it raises an event
    ctx.on_pointer_move(m.x + 50, ctx.tree[play].rect.y + 5);
    ctx.on_pointer_button(m.x + 50, ctx.tree[play].rect.y + 5, 0, true);
    ctx.on_pointer_button(m.x + 50, ctx.tree[play].rect.y + 5, 0, false);
    bool clicked = false;
    for (const auto& e : ctx.take_events()) clicked |= e.type == UiEvent::Type::Click && e.node == play;
    CHECK(clicked);
  }

  // ---- value syntax and layout keys ----
  {
    Context ctx(base);
    UiDocument doc;
    std::string err;
    CHECK(load_ui_text(ctx, 0, R"({ "root": { "type": "panel", "layout": "row", "padding": [4, 8], "margin": [1, 2, 3, 4], "children": [
        { "name": "a", "width": 100, "height": "50%", "color": "#f00" },
        { "name": "b", "width": "fit", "grow": 2, "color": [0, 1, 0], "opacity": 0.5, "text": "x" },
        { "name": "c", "type": "image", "image_mode": "slice", "slice": 4, "tint": "#ffffff80" } ] } })", {}, &doc, &err, false));
    const Node& r = ctx.tree[doc.root];
    CHECK(r.layout == LayoutKind::Row && near(r.padding[0], 4) && near(r.padding[1], 8) && near(r.padding[2], 4) && near(r.padding[3], 8));
    CHECK(near(r.margin[0], 1) && near(r.margin[1], 2) && near(r.margin[2], 3) && near(r.margin[3], 4));
    const Node &a = ctx.tree[doc.find("a")], &b = ctx.tree[doc.find("b")], &c = ctx.tree[doc.find("c")];
    CHECK(a.width.mode == SizeMode::Fixed && near(a.width.value, 100) && a.height.mode == SizeMode::Percent && near(a.height.value, 0.5f));
    CHECK(near(a.color.r, 1) && near(a.color.g, 0) && near(a.color.a, 1));
    CHECK(b.width.mode == SizeMode::Auto && near(b.grow, 2) && near(b.color.g, 1) && near(b.opacity, 0.5f) && b.text == "x");
    CHECK(c.image_mode == ImageMode::Slice && near(c.slice[3], 4) && near(c.tint.a, 128.f / 255.f, 0.005f));
      CHECK(doc.warnings.empty());
  }

  // ---- warnings and errors ----
  {
    Context ctx(base);
    UiDocument doc;
    std::string err;
    CHECK(load_ui_text(ctx, 0, R"({ "root": { "colour": "#fff", "children": [ { "type": "button", "text": "ok", "bogus": 1, "image": "x.png" } ] } })", {}, &doc, &err, false));
    CHECK(doc.warnings.size() == 3);   // colour, bogus, "no image loader"
    bool names_path = false;
    for (const auto& w : doc.warnings) names_path |= w.find("root/0") != std::string::npos && w.find("bogus") != std::string::npos;
    CHECK(names_path);
    const size_t nodes = ctx.tree.node_count();
    for (const char* bad : {R"({ "root": { "type": "carousel" } })", R"({ "root": { "width": "wide" } })", R"({ "root": { "color": "red" } })",
                            R"({ "root": { "children": [ { "layout": "diagonal" } ] } })", R"({ "nothing": 1 })", R"([1, 2])", "{ not json"}) {
      UiDocument d2;
      std::string e2;
      CHECK(!load_ui_text(ctx, 0, bad, {}, &d2, &e2, false));
      CHECK(!e2.empty() && d2.root == kNoNode);
    }
    CHECK(ctx.tree.node_count() == nodes);   // failed loads leave nothing behind
  }

  // ---- UiCanvas in scenes and the system ----
  World world;
  SceneSchema schema;
  register_core_components(world, schema);
  register_ui_components(world, schema);
  {
    auto ents = scene_from_string(world, schema, R"({ "format": "ignis-scene", "version": 1, "entities": [ { "components": { "UiCanvas": { "asset": "a.ui", "ref_height": 720 } } } ] })");
    CHECK(ents.size() == 1);
    const UiCanvas* c = world.get<UiCanvas>(ents[0]);
    CHECK(c && std::string(c->asset) == "a.ui" && c->ref_height == 720.f && c->scale == 1.f && c->enabled == 1 && c->width == 640.f && c->pixels_per_meter == 200.f);
    CHECK(scene_to_string(world, schema).find("ref_height") != std::string::npos);
    world.destroy(ents[0]);
  }

  GlyphAtlas atlas;
  UiSystem sys(world);
  sys.theme = base;
  sys.atlas = &atlas;
  std::vector<std::string> clicks;
  sys.on_event = [&](const UiSystemEvent& e) { if (e.event.type == UiEvent::Type::Click) clicks.push_back(e.name); };

  // a screen canvas
  UiCanvas sc;
  std::snprintf(sc.asset, sizeof sc.asset, "%s", menu_path().c_str());
  sc.ref_height = 300.f;   // a 600 px tall target => scale 2
  Entity screen = world.create(sc);
  sys.update(0.016f);
  CHECK(sys.last_error().empty() && sys.context(screen) && sys.document(screen) && sys.reload_count() == 1);
  sys.build(800, 600, nullptr, nullptr);
  CHECK(!sys.frame.vertices.empty() && sys.frame.width == 800 && sys.frame.height == 600);
  {
    const Context& cx = *sys.context(screen);
    CHECK(near(cx.tree.layout_width(), 400.f) && near(cx.tree.layout_height(), 300.f));   // logical size = target / scale
    for (const UiVertex& v : sys.frame.vertices) CHECK(v.sw == 0.f);
    // clicking the Play button (device pixels = logical * 2)
    const Rect r = cx.tree[sys.document(screen)->find("play")].rect;
    const float px = (r.x + r.w * 0.5f) * 2.f, py = (r.y + r.h * 0.5f) * 2.f;
    CHECK(sys.pointer_move(px, py) && sys.pointer_over_ui());
    CHECK(sys.pointer_button(px, py, 0, true) && sys.pointer_button(px, py, 0, false));
    CHECK(clicks.size() == 1 && clicks[0] == "play");
    auto evs = sys.take_events();
    CHECK(!evs.empty() && evs[0].name == "play");
    CHECK(!sys.pointer_move(790, 590) && !sys.pointer_over_ui());   // empty corner: the game keeps the pointer
  }

  // a world canvas: a 2 m x 1.125 m panel 2 m in front of a camera at the origin looking down -Z
  Transform pt;
  pt.position[2] = -2.f;
  UiCanvas wc;
  std::snprintf(wc.asset, sizeof wc.asset, "%s", menu_path().c_str());
  wc.world_space = 1;
  wc.width = 640.f;
  wc.height = 360.f;
  wc.pixels_per_meter = 320.f;
  Entity panel = world.create(pt, wc);
  propagate_transforms(world);
  sys.update(0.016f);
  const Mat4 view = Mat4{}, proj = perspective(1.0471976f, 800.f / 600.f, 0.1f, 100.f);
  sys.build(800, 600, &view, &proj);
  {
    size_t projected = 0;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (const UiVertex& v : sys.frame.vertices)
      if (v.sw > 0.f) {
        ++projected;
        minx = std::min(minx, v.sx); maxx = std::max(maxx, v.sx); miny = std::min(miny, v.sy); maxy = std::max(maxy, v.sy);
        CHECK(near(v.sw, 2.f, 0.01f));   // facing the camera: clip w == distance
      }
    CHECK(projected > 0);
    // the menu node (24..324 x 24..24+h of the 640 x 360 canvas) lands where a pinhole camera puts it
    const float t = 1.f / std::tan(0.5235988f);
    auto scr_x = [&](float panel_px) { return ((panel_px - 320.f) / 320.f / 2.f * t / (800.f / 600.f) * 0.5f + 0.5f) * 800.f; };
    auto scr_y = [&](float panel_py) { return (0.5f - (180.f - panel_py) / 320.f / 2.f * t * 0.5f) * 600.f; };
    const Rect mr = sys.context(panel)->tree[sys.document(panel)->find("menu")].rect;
    CHECK(near(minx, scr_x(mr.x), 1.5f) && near(maxx, scr_x(mr.x + mr.w), 1.5f));
    CHECK(near(miny, scr_y(mr.y), 1.5f) && near(maxy, scr_y(mr.y + mr.h), 1.5f));
    const float half_w = 1.f / (2.f * std::tan(0.5235988f) * (800.f / 600.f)) * 400.f;   // half the width of the panel in pixels
    // glyphs of a world panel are drawn filtered
    bool filtered = false, plain_glyph = false;
    for (const UiVertex& v : sys.frame.vertices) {
      filtered |= v.mode == float(DrawMode::GlyphFiltered);
      plain_glyph |= v.sw > 0.f && v.mode == float(DrawMode::Glyph);
    }
    CHECK(filtered && !plain_glyph);
    float px, py;
    CHECK(sys.world_hit(panel, 400.f, 300.f, &px, &py) && near(px, 320.f, 0.5f) && near(py, 180.f, 0.5f));
    CHECK(sys.world_hit(panel, 400.f - half_w * 0.5f, 300.f, &px, &py) && near(px, 160.f, 0.5f));
    // the world panel is drawn first (screen canvases on top): the first vertices are projected, the last are not
    CHECK(sys.frame.vertices.front().sw > 0.f && sys.frame.vertices.back().sw == 0.f);
  }
  {
    // hovering a world widget: aim at the Play button of the panel
    const Context& cx = *sys.context(panel);
    const Rect r = cx.tree[sys.document(panel)->find("play")].rect;
    // panel pixel -> metres -> screen
    const float mx = (r.x + r.w * 0.5f - 320.f) / 320.f, my = (180.f - (r.y + r.h * 0.5f)) / 320.f;
    const float t = 1.f / std::tan(0.5235988f);
    const float sx = (mx / 2.f * t / (800.f / 600.f) * 0.5f + 0.5f) * 800.f, sy = (0.5f - my / 2.f * t * 0.5f) * 600.f;
    clicks.clear();
    // the screen canvas also covers this spot? the menu sits at (24,24) logical: its Play button is far from the panel centre, so the ray reaches the panel
    CHECK(sys.pointer_move(sx, sy));
    CHECK(sys.pointer_button(sx, sy, 0, true) && sys.pointer_button(sx, sy, 0, false));
    CHECK(clicks.size() == 1 && clicks[0] == "play");
  }
  {
    // a panel behind the camera is skipped
    Transform behind;
    behind.position[2] = 3.f;
    *world.get<Transform>(panel) = behind;
    propagate_transforms(world);
    sys.update(0.016f);
    sys.build(800, 600, &view, &proj);
    for (const UiVertex& v : sys.frame.vertices) CHECK(v.sw == 0.f);
  }

  // ---- hot reload keeps widget state ----
  {
    world.destroy(panel);
    world.destroy(screen);
    sys.update(0.016f);
    const std::string dir = std::filesystem::temp_directory_path().string();
    const std::string path = dir + "/ignis_test_reload.ui";
    write(path, R"({ "root": { "children": [ { "type": "label", "name": "t", "text": "one" }, { "type": "slider", "name": "s", "value": 0.2 },
                                              { "type": "toggle", "name": "k", "text": "k" }, { "type": "text_field", "name": "f" } ] } })");
    UiCanvas rc;
    std::snprintf(rc.asset, sizeof rc.asset, "%s", path.c_str());
    Entity re = world.create(rc);
    sys.reload_interval = 0.1;
    const uint32_t before = sys.reload_count();
    sys.update(0.016f);
    CHECK(sys.reload_count() == before + 1 && sys.find_canvas(path) == re);
    Context* cx = sys.context(re);
    cx->set_value(sys.document(re)->find("s"), 0.9f);
    cx->set_checked(sys.document(re)->find("k"), true);
    cx->set_text(sys.document(re)->find("f"), "typed");
    sys.update(0.5f);
    CHECK(sys.reload_count() == before + 1);   // unchanged file: no reload
    write(path, R"({ "root": { "children": [ { "type": "label", "name": "t", "text": "two" }, { "type": "slider", "name": "s", "value": 0.2 },
                                              { "type": "toggle", "name": "k", "text": "k" }, { "type": "text_field", "name": "f" }, { "type": "label", "name": "extra", "text": "new" } ] } })");
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(20));   // coarse clocks: make the change visible
    sys.update(0.2f);
    CHECK(sys.reload_count() == before + 2);
    cx = sys.context(re);
    const UiDocument* d = sys.document(re);
    CHECK(d->find("extra") != kNoNode && cx->tree[d->find("t")].text == "two");
    CHECK(near(cx->widget(d->find("s"))->value, 0.9f) && cx->widget(d->find("k"))->checked && cx->widget(d->find("f"))->text == "typed");
    // a broken edit keeps the last good UI and reports the error
    write(path, "{ broken");
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(40));
    sys.update(0.2f);
    CHECK(!sys.last_error().empty() && sys.document(re) && sys.document(re)->find("extra") != kNoNode);
    // ... and the fix loads again
    write(path, R"({ "root": { "children": [ { "type": "label", "name": "t", "text": "three" } ] } })");
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(60));
    sys.update(0.2f);
    CHECK(sys.last_error().empty() && sys.context(re)->tree[sys.document(re)->find("t")].text == "three");
    // changing the component's asset switches canvases; destroying the entity drops it
    world.destroy(re);
    sys.update(0.016f);
    CHECK(sys.context(re) == nullptr);
    std::filesystem::remove(path);
  }
  std::printf("ui scene ok\n");
  return 0;
}
