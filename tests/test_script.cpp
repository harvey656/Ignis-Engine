// Script runtime: loading a plugin, driving it, hot reload, failure paths, and the ABI's core components.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "abi/abi_internal.h"
#include "check.h"
#include "scene/transform.h"
#include "script/script_runtime.h"

using namespace ignis;
namespace fs = std::filesystem;

static uint32_t g_primitive_calls = 0;
static IgnisHost make_host() {
  IgnisHost h{};
  h.mesh_primitive = [](void*, uint32_t kind) { ++g_primitive_calls; return 40u + kind; };
  h.create_material = [](void*, const IgnisMaterialDesc*) { return 0u; };
  h.load_gltf = [](void*, const char*) { return IGNIS_ERR_INTERNAL; };
  h.quit = [](void*) {};
  h.log = [](void*, const char* m) { std::printf("[plugin] %s\n", m); };
  return h;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::setvbuf(stderr, nullptr, _IONBF, 0);
  // ---- core components through the C ABI ----
  {
    IgnisWorld* w = ignis_world_create();
    IgnisCore core;
    CHECK(ignis_world_register_core(w, &core) == IGNIS_OK);
    IgnisCore again;
    CHECK(ignis_world_register_core(w, &again) == IGNIS_OK && std::memcmp(&core, &again, sizeof core) == 0);
    IgnisEntity parent, child;
    CHECK(ignis_entity_create(w, &parent) == IGNIS_OK && ignis_entity_create(w, &child) == IGNIS_OK);
    IgnisTransform tp{{1, 2, 3}, {0, 0, 0, 1}, {1, 1, 1}}, tc{{0, 1, 0}, {0, 0, 0, 1}, {2, 2, 2}};
    IgnisParent par{parent};
    CHECK(ignis_component_add(w, parent, core.transform, &tp) == IGNIS_OK);
    CHECK(ignis_component_add(w, child, core.transform, &tc) == IGNIS_OK);
    CHECK(ignis_component_add(w, child, core.parent, &par) == IGNIS_OK);
    CHECK(ignis_propagate_transforms(w) == IGNIS_OK);
    const auto* wm = static_cast<const IgnisWorldMatrix*>(ignis_component_get(w, child, core.world_matrix));
    CHECK(wm != nullptr);
    CHECK(std::fabs(wm->m[12] - 1.f) < 1e-5f && std::fabs(wm->m[13] - 3.f) < 1e-5f && std::fabs(wm->m[14] - 3.f) < 1e-5f);  // translation
    CHECK(std::fabs(wm->m[0] - 2.f) < 1e-5f);                                                                                // scale
    // the world (with derived WorldMatrix present) still saves to JSON, and the matrices are not part of it
    size_t need = 0;
    CHECK(ignis_scene_to_json(w, nullptr, 0, &need) == IGNIS_ERR_BUFFER_TOO_SMALL && need > 1);
    std::string json(need, '\0');
    CHECK(ignis_scene_to_json(w, json.data(), json.size(), &need) == IGNIS_OK);
    CHECK(json.find("Transform") != std::string::npos && json.find("WorldMatrix") == std::string::npos);
    IgnisWorld* w2 = ignis_world_create();
    CHECK(ignis_world_register_core(w2, &core) == IGNIS_OK);
    size_t n = 0;
    CHECK(ignis_scene_from_json(w2, json.c_str(), need - 1, nullptr, 0, &n) == IGNIS_OK && n == 2);
    ignis_world_destroy(w2);
    IgnisWorld* bare = ignis_world_create();
    CHECK(ignis_propagate_transforms(bare) == IGNIS_ERR_INVALID_ARG);  // core not registered
    ignis_world_destroy(bare);
    ignis_world_destroy(w);
  }

  // ---- plugin lifecycle + hot reload ----
  const fs::path dir = fs::temp_directory_path() / "ignis_script_test";
  fs::create_directories(dir);
  const std::string live = (dir / ("live" + fs::path(IGNIS_TEST_PLUGIN_1).extension().string())).string();
  fs::copy_file(IGNIS_TEST_PLUGIN_1, live, fs::copy_options::overwrite_existing);

  IgnisWorld* world = ignis_world_create();
  {
    ScriptRuntime rt(world, make_host());
    World& cw = cpp_world(world);
    CHECK(cw.entity_count() == 1);  // the camera
    std::string err;
    CHECK(!rt.load((dir / "missing.so").string(), &err) && err.find("not found") != std::string::npos);
      std::puts("step: lifecycle");
CHECK(rt.load(live, &err));
    CHECK(rt.running() && cw.entity_count() == 2 && g_primitive_calls == 1);
    CHECK(rt.context().render.bloom == 1);
    IgnisInput in{};
    for (int i = 0; i < 3; ++i) rt.update(0.016f, in);
    // find the cube: the entity that is not the camera
    IgnisEntity cube{};
    bool found = false;
    cw.each<Transform>([&](Entity e, Transform&) {
      if (e.index != rt.context().camera.index) { cube = {e.index, e.generation}; found = true; }
    });
    CHECK(found);
    auto* t = static_cast<IgnisTransform*>(ignis_component_get(world, cube, rt.context().core.transform));
    CHECK(t && t->position[0] == 1.f && t->position[1] == 2.f);  // variant 1, third frame (frame counter 0, 1, 2)

    // replace the file with variant 2: the next poll reloads it (stop despawns the old cube, start makes a new one)
    std::puts("step: reload2");
    fs::copy_file(IGNIS_TEST_PLUGIN_2, live, fs::copy_options::overwrite_existing);
    rt.update(0.3f, in);
    CHECK(rt.reload_count() == 1 && rt.context().render.bloom == 2);
    CHECK(cw.entity_count() == 2);
    found = false;
    cw.each<Transform>([&](Entity e, Transform&) {
      if (e.index != rt.context().camera.index) { cube = {e.index, e.generation}; found = true; }
    });
    t = static_cast<IgnisTransform*>(ignis_component_get(world, cube, rt.context().core.transform));
    CHECK(found && t && t->position[0] == 2.f);

    // a plugin whose start fails is rejected on reload and the old script is gone until the file changes again
    std::puts("step: reload3");
    fs::copy_file(IGNIS_TEST_PLUGIN_3, live, fs::copy_options::overwrite_existing);
    rt.update(0.3f, in);
    CHECK(rt.reload_count() == 1 && !rt.last_error().empty());
    // ...and a good one brings it back
    std::puts("step: reload1b");
    fs::copy_file(IGNIS_TEST_PLUGIN_1, live, fs::copy_options::overwrite_existing);
    rt.update(0.3f, in);
    CHECK(rt.running() && rt.reload_count() == 2 && rt.context().render.bloom == 1);

    std::puts("step: junk");
    // not a plugin at all
    std::string err2;
    {
      const std::string junk = (dir / "junk.txt").string();
      FILE* f = std::fopen(junk.c_str(), "wb");
      std::fputs("not a library", f);
      std::fclose(f);
      CHECK(!rt.load(junk, &err2) && !err2.empty());
    }
    std::puts("step: shutdown");
    rt.shutdown();
    CHECK(cw.entity_count() == 1);
  }
  ignis_world_destroy(world);
  std::error_code ec;
  fs::remove_all(dir, ec);
  std::puts("script ok");
  return 0;
}
