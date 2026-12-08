// The runtime UI through the script host ABI (IgnisHost::ui_*): events, text / value get and set per widget kind, visibility, errors.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "script/script_host.h"
using namespace ignis;

static std::shared_ptr<ui::Font> load(const char* file) {
  std::string err;
  auto f = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/" + file, &err);
  CHECK(f);
  return f;
}

int main() {
  IgnisWorld* cworld = ignis_world_create();
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, ui_pointer_over) + sizeof(void*));
  const IgnisEntity first{0xFFFFFFFFu, 0};
  float f = 0;
  char buf[64];
  IgnisUiEvent ev[8];
  // not enabled: everything refuses, nothing crashes
  CHECK(host.ui_events(host.user, ev, 8) == 0 && host.ui_pointer_over(host.user) == 0);
  CHECK(host.ui_set_text(host.user, first, "title", "x") == IGNIS_ERR_INVALID_ARG && host.ui_get_value(host.user, first, "volume", &f) == IGNIS_ERR_INVALID_ARG);

  UiHost& u = host_enable_ui(hs, load("DejaVuSans.ttf"), load("DejaVuSans-Bold.ttf"));
  World& world = cpp_world(cworld);
  ui::UiCanvas c;
  std::snprintf(c.asset, sizeof c.asset, "%s/ui/menu.ui", IGNIS_SAMPLE_ASSETS);
  Entity e = world.create(c);
  const IgnisEntity ie{e.index, e.generation};
  u.system.update(0.016f);
  u.system.build(800, 600, nullptr, nullptr);

  // text: label, button, toggle, text field
  CHECK(host.ui_get_text(host.user, first, "title", buf, sizeof buf) == IGNIS_OK && std::strcmp(buf, "Ignis") == 0);
  CHECK(host.ui_set_text(host.user, ie, "title", "Hello") == IGNIS_OK && host.ui_get_text(host.user, ie, "title", buf, sizeof buf) == IGNIS_OK && !std::strcmp(buf, "Hello"));
  CHECK(host.ui_set_text(host.user, first, "play", "Go") == IGNIS_OK && host.ui_get_text(host.user, first, "play", buf, sizeof buf) == IGNIS_OK && !std::strcmp(buf, "Go"));
  CHECK(host.ui_get_text(host.user, first, "music", buf, sizeof buf) == IGNIS_OK && !std::strcmp(buf, "Music"));
  CHECK(host.ui_set_text(host.user, first, "player", "Ada") == IGNIS_OK && host.ui_get_text(host.user, first, "player", buf, sizeof buf) == IGNIS_OK && !std::strcmp(buf, "Ada"));
  char tiny[4];
  CHECK(host.ui_get_text(host.user, first, "title", tiny, sizeof tiny) == IGNIS_OK && !std::strcmp(tiny, "Hel"));   // truncated, still terminated
  CHECK(host.ui_set_text(host.user, first, "volume", "x") == IGNIS_ERR_INVALID_ARG);                                // a slider has no text

  // values: slider, toggle, list
  CHECK(host.ui_get_value(host.user, first, "volume", &f) == IGNIS_OK && std::fabs(f - 0.6f) < 1e-4f);
  CHECK(host.ui_set_value(host.user, first, "volume", 0.9f) == IGNIS_OK && host.ui_get_value(host.user, first, "volume", &f) == IGNIS_OK && std::fabs(f - 0.9f) < 1e-4f);
  CHECK(host.ui_set_value(host.user, first, "music", 0.f) == IGNIS_OK && host.ui_get_value(host.user, first, "music", &f) == IGNIS_OK && f == 0.f);
  CHECK(host.ui_set_value(host.user, first, "levels", 2.f) == IGNIS_OK && host.ui_get_value(host.user, first, "levels", &f) == IGNIS_OK && f == 2.f);
  CHECK(host.ui_set_value(host.user, first, "title", 1.f) == IGNIS_ERR_INVALID_ARG && host.ui_get_value(host.user, first, "play", &f) == IGNIS_ERR_INVALID_ARG);
  CHECK(host.ui_set_value(host.user, first, "nope", 1.f) == IGNIS_ERR_INVALID_ARG);
  CHECK(host.ui_get_value(host.user, IgnisEntity{12345, 9}, "volume", &f) == IGNIS_ERR_INVALID_ARG);   // no such canvas
  CHECK(host.ui_events(host.user, ev, 8) == 0);   // setting through the ABI raises no events

  // visible / enabled
  CHECK(host.ui_set_visible(host.user, first, "player", 0) == IGNIS_OK);
  CHECK(!u.system.context(e)->tree[u.system.document(e)->find("player")].visible);
  CHECK(host.ui_set_enabled(host.user, first, "play", 0) == IGNIS_OK && !u.system.context(e)->widget(u.system.document(e)->find("play"))->enabled);
  CHECK(host.ui_set_enabled(host.user, first, "title", 0) == IGNIS_ERR_INVALID_ARG);   // not a widget
  CHECK(host.ui_set_visible(host.user, first, "player", 1) == IGNIS_OK && host.ui_set_enabled(host.user, first, "play", 1) == IGNIS_OK);

  // events: click Quit with the pointer, drag nothing; they appear after begin_frame, once
  u.system.build(800, 600, nullptr, nullptr);
  const ui::Rect r = u.system.context(e)->tree[u.system.document(e)->find("quit")].rect;
  const float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
  u.system.pointer_move(x, y);
  CHECK(host.ui_pointer_over(host.user) == 1);
  u.system.pointer_button(x, y, 0, true);
  u.system.pointer_button(x, y, 0, false);
  CHECK(host.ui_events(host.user, ev, 8) == 0);   // not yet: scripts see the events of the frame before their update
  u.begin_frame();
  uint32_t n = host.ui_events(host.user, ev, 8);
  bool clicked = false;
  for (uint32_t i = 0; i < n; ++i)
    if (ev[i].type == IGNIS_UI_CLICK && std::strcmp(ev[i].node, "quit") == 0 && ev[i].canvas.index == e.index) clicked = true;
  CHECK(clicked);
  CHECK(host.ui_events(host.user, ev, 1) <= 1);   // max respected
  u.begin_frame();
  CHECK(host.ui_events(host.user, ev, 8) == 0);   // consumed
  // text events carry the text
  u.system.context(e)->focus(u.system.document(e)->find("player"));
  u.system.text("Bo");
  u.begin_frame();
  n = host.ui_events(host.user, ev, 8);
  bool texted = false;
  for (uint32_t i = 0; i < n; ++i) texted |= ev[i].type == IGNIS_UI_TEXT_CHANGED && !std::strcmp(ev[i].text, "AdaBo");
  CHECK(texted);
  ignis_world_destroy(cworld);
  std::printf("ui host ok\n");
  return 0;
}
