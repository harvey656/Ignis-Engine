// Input actions: key names, the action map's edges, settings files with key names, and the script ABI's input_action / input_key.
#include <cstddef>
#include <cstdio>
#include <set>
#include <string>

#include "check.h"
#include "scene/input_map.h"
#include "script/script_host.h"
using namespace ignis;

int main() {
  // ---- names: unique, round trip, any case, aliases ----
  std::set<std::string> seen;
  for (size_t i = 1; i < size_t(InputKey::Count); ++i) {
    const InputKey k = InputKey(i);
    const std::string n = input_key_name(k);
    CHECK(!n.empty() && seen.insert(n).second);
    CHECK(parse_input_key(n) == k);
  }
  CHECK(parse_input_key("space") == InputKey::Space && parse_input_key("SPACE") == InputKey::Space && parse_input_key("Control") == InputKey::Ctrl);
  CHECK(parse_input_key("esc") == InputKey::Escape && parse_input_key("LMB") == InputKey::MouseLeft && parse_input_key("num4") == InputKey::Num4);
  CHECK(parse_input_key("4") == InputKey::Num4 && parse_input_key("f12") == InputKey::F12 && parse_input_key("/") == InputKey::Slash);
  CHECK(parse_input_key("") == InputKey::None && parse_input_key("Jump") == InputKey::None && parse_input_key("F13") == InputKey::None);
  CHECK(std::string(input_key_name(InputKey::None)).empty() && std::string(input_key_name(InputKey::Count)).empty());

  // ---- the map: held while any key is, pressed / released on the edge frames ----
  InputActionMap m;
  m.set_actions({{"jump", {"Space", "MouseRight"}}, {"fire", {"Ctrl"}}, {"broken", {"Nope"}}});
  bool space = false, rmb = false;
  auto down = [&](InputKey k) { return (k == InputKey::Space && space) || (k == InputKey::MouseRight && rmb); };
  uint32_t f = 99;
  CHECK(!m.action("missing", &f) && f == 0);
  m.update(down);
  CHECK(m.action("jump", &f) && f == 0 && m.action("broken", &f) && f == 0);
  space = true;
  m.update(down);
  CHECK(m.action("jump", &f) && f == (kInputHeld | kInputPressed));
  CHECK(m.key(InputKey::Space) == (kInputHeld | kInputPressed) && m.key(InputKey::W) == 0);
  rmb = true;   // a second key of a held action: no new press
  m.update(down);
  CHECK(m.action("jump", &f) && f == kInputHeld && m.key(InputKey::Space) == kInputHeld);
  space = false;   // one key still held
  m.update(down);
  CHECK(m.action("jump", &f) && f == kInputHeld && m.key(InputKey::Space) == kInputReleased);
  rmb = false;
  m.update(down);
  CHECK(m.action("jump", &f) && f == kInputReleased);
  m.update(down);
  CHECK(m.action("jump", &f) && f == 0);
  // the same list again keeps the state; a held key never makes a press for a newly bound action
  space = true;
  m.update(down);
  m.set_actions({{"jump", {"Space", "MouseRight"}}, {"fire", {"Ctrl"}}, {"broken", {"Nope"}}});
  CHECK(m.action("jump", &f) && f == (kInputHeld | kInputPressed));
  m.set_actions({{"leap", {"Space"}}});
  m.update(down);
  CHECK(!m.action("jump", &f) && m.action("leap", &f) && f == kInputHeld);
  m.update(nullptr);   // focus lost: everything goes up
  CHECK(m.action("leap", &f) && f == kInputReleased);

  // ---- settings files: key names are spelled the usual way; unknown ones are kept with a warning ----
  {
    std::vector<std::string> w;
    const ProjectSettings s = project_settings_from_json(
        R"({"format": "ignis-project-settings", "version": 1, "input": {"actions": {"jump": ["space", "lmb"], "odd": ["Hyper"], "one": "f5"}}})", &w);
    CHECK(s.find_action("jump") && s.find_action("jump")->keys == std::vector<std::string>({"Space", "MouseLeft"}));
    CHECK(s.find_action("one") && s.find_action("one")->keys == std::vector<std::string>({"F5"}));
    CHECK(s.find_action("odd") && s.find_action("odd")->keys == std::vector<std::string>({"Hyper"}));
    CHECK(w.size() == 1 && w[0].find("unknown key \"Hyper\"") != std::string::npos);
  }

  // ---- the script ABI ----
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, input_key) + sizeof(void*));
  // no input map: no actions, every key up (names still known)
  CHECK(host.input_action(host.user, "jump", &f) == 0 && f == 0);
  CHECK(host.input_key(host.user, "Space", &f) == 1 && f == 0 && host.input_key(host.user, "Nope", &f) == 0);
  CHECK(host.input_action(host.user, nullptr, nullptr) == 0 && host.input_key(host.user, nullptr, nullptr) == 0);
  InputActionMap map;
  map.set_actions({{"jump", {"Space"}}});
  hs.input = &map;
  space = true;
  rmb = false;
  map.update(down);
  CHECK(host.input_action(host.user, "jump", &f) == 1 && f == (IGNIS_INPUT_HELD | IGNIS_INPUT_PRESSED));
  CHECK(host.input_key(host.user, "space", &f) == 1 && f == (IGNIS_INPUT_HELD | IGNIS_INPUT_PRESSED));
  CHECK(host.input_action(host.user, "fire", &f) == 0 && f == 0);
  space = false;
  map.update(down);
  CHECK(host.input_action(host.user, "jump", &f) == 1 && f == IGNIS_INPUT_RELEASED);
  CHECK(host.input_action(host.user, "jump", nullptr) == 1);
  hs.input = nullptr;
  ignis_world_destroy(cworld);
  std::printf("input_actions: ok\n");
  return 0;
}
