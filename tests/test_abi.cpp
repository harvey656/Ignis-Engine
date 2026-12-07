#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include "check.h"
#include "ignis/ignis.h"

struct P { float x, y; };

int main() {
  CHECK(ignis_abi_version() == ((IGNIS_ABI_VERSION_MAJOR << 16) | IGNIS_ABI_VERSION_MINOR));
  IgnisWorld* w = ignis_world_create();
  IgnisComponentId pid;
  CHECK(ignis_register_component(w, "P", sizeof(P), alignof(P), &pid) == IGNIS_OK);
  CHECK(ignis_register_component(w, "Bad", 0, 1, &pid) == IGNIS_ERR_INVALID_ARG);
  CHECK(ignis_register_component(w, "P", sizeof(P), alignof(P), &pid) == IGNIS_OK);  // idempotent
  IgnisEntity e;
  CHECK(ignis_entity_create(w, &e) == IGNIS_OK);
  P p{1, 2};
  CHECK(ignis_component_add(w, e, pid, &p) == IGNIS_OK);
  P* got = (P*)ignis_component_get(w, e, pid);
  CHECK(got && got->y == 2);
  CHECK(ignis_entity_destroy(w, e) == IGNIS_OK);
  CHECK(ignis_entity_destroy(w, e) == IGNIS_ERR_STALE_ENTITY);
  CHECK(!ignis_entity_alive(w, e));
  ignis_world_destroy(w);

  IgnisJobs* j = ignis_jobs_create(2);
  std::atomic<size_t> total{0};
  CHECK(ignis_jobs_parallel_for(j, 1000, 10,
        [](size_t b, size_t e2, void* u) { static_cast<std::atomic<size_t>*>(u)->fetch_add(e2 - b); }, &total) == IGNIS_OK);
  CHECK(total == 1000);
  ignis_jobs_destroy(j);
  // --- scenes through the C ABI ---
  {
    struct T { float pos[3]; IgnisEntity parent; };
    IgnisFieldDesc fields[] = {{"pos", IGNIS_FIELD_F32, 0, 3}, {"parent", IGNIS_FIELD_ENTITY, 12, 1}};
    IgnisWorld* a = ignis_world_create();
    IgnisComponentId tid;
    CHECK(ignis_scene_register(a, "T", sizeof(T), alignof(T), fields, 2, &tid) == IGNIS_OK);
    IgnisFieldDesc overlap[] = {{"x", IGNIS_FIELD_F64, 0, 1}, {"y", IGNIS_FIELD_F32, 4, 1}};
    IgnisComponentId bad;
    CHECK(ignis_scene_register(a, "Bad", 8, 4, overlap, 2, &bad) == IGNIS_ERR_SCENE);
    CHECK(std::strstr(ignis_last_error(), "overlaps"));
    IgnisEntity r, k;
    CHECK(ignis_entity_create(a, &r) == IGNIS_OK && ignis_entity_create(a, &k) == IGNIS_OK);
    T tr{{1, 2, 3}, {~0u, 0}}, tk{{0.5f, 0, 0}, r};
    CHECK(ignis_component_add(a, r, tid, &tr) == IGNIS_OK && ignis_component_add(a, k, tid, &tk) == IGNIS_OK);

    size_t need = 0;
    CHECK(ignis_scene_to_json(a, nullptr, 0, &need) == IGNIS_ERR_BUFFER_TOO_SMALL && need > 10);
    char small[4];
    CHECK(ignis_scene_to_json(a, small, sizeof small, &need) == IGNIS_ERR_BUFFER_TOO_SMALL);
    std::vector<char> json(need);
    CHECK(ignis_scene_to_json(a, json.data(), json.size(), &need) == IGNIS_OK && std::strlen(json.data()) == need - 1);

    IgnisWorld* b = ignis_world_create();
    CHECK(ignis_scene_register(b, "T", sizeof(T), alignof(T), fields, 2, &tid) == IGNIS_OK);
    IgnisEntity out[4]; size_t n = 0;
    CHECK(ignis_scene_from_json(b, json.data(), need - 1, out, 4, &n) == IGNIS_OK && n == 2);
    T* g0 = (T*)ignis_component_get(b, out[0], tid);
    T* g1 = (T*)ignis_component_get(b, out[1], tid);
    CHECK(g0 && g1);
    T* child = g0->parent.index == ~0u ? g1 : g0;
    T* root = child == g0 ? g1 : g0;
    CHECK(child->pos[0] == 0.5f && root->pos[2] == 3);
    CHECK(ignis_component_get(b, child->parent, tid) == root);

    const char* badjson = "{\"version\":1,\"entities\":[{\"components\":{\"Nope\":{}}}]}";
    size_t before = ignis_entity_count(b);
    CHECK(ignis_scene_from_json(b, badjson, std::strlen(badjson), nullptr, 0, &n) == IGNIS_ERR_SCENE);
    CHECK(std::strstr(ignis_last_error(), "Nope") && ignis_entity_count(b) == before);
    CHECK(ignis_scene_save_file(a, "abi_scene.json") == IGNIS_OK);
    CHECK(ignis_scene_load_file(b, "abi_scene.json", &n) == IGNIS_OK && n == 2);
    std::remove("abi_scene.json");
    {  // render settings round trip through the _ex entry points
      IgnisRenderSettings rs{};
      rs.shadows = 1; rs.bloom = 1; rs.bloom_threshold = 2.5f; rs.ssao_radius = 0.6f; rs.taa_blend = 0.1f; rs.ssao_strength = 1.f;
      rs.bloom_intensity = 0.35f; rs.env_intensity = 1.f; rs.sky_top[1] = 0.5f;
      CHECK(ignis_scene_save_file_ex(a, "abi_scene_r.json", &rs) == IGNIS_OK);
      IgnisRenderSettings out{};
      out.ssao = 1;
      int found = 0;
      CHECK(ignis_scene_load_file_ex(b, "abi_scene_r.json", &n, &out, &found) == IGNIS_OK && n == 2 && found == 1);
      CHECK(out.bloom == 1 && out.bloom_threshold == 2.5f && out.sky_top[1] == 0.5f);
      CHECK(ignis_scene_load_file_ex(b, "abi_scene_r.json", &n, nullptr, nullptr) == IGNIS_OK);  // block ignored without a target
      CHECK(ignis_scene_save_file_ex(a, "abi_scene_r.json", nullptr) == IGNIS_OK);  // no block written
      found = 1;
      CHECK(ignis_scene_load_file_ex(b, "abi_scene_r.json", &n, &out, &found) == IGNIS_OK && found == 0 && out.bloom == 1);
      std::remove("abi_scene_r.json");
    }
    ignis_world_destroy(a);
    ignis_world_destroy(b);
  }
  std::puts("abi OK");
}
