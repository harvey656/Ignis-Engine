// Shared by the CPU stream test and the GPU render tests: a textured ground quad plus the streamed-vs-resident render check.
#pragma once
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

#include "check.h"
#include "cluster/cluster.h"
#include "render/scene_view.h"
#include "stream/stream.h"
#include "stream/mesh_stream.h"
#include "stream/texture_stream.h"

using namespace ignis;

// a ground quad textured with a 512 px texture, the camera at different heights
struct TexScene {
  World world; SceneAssets assets; Entity cam;
  TexScene() {
    std::vector<uint8_t> px(512 * 512 * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = uint8_t((i * 7 + (i >> 9)) & 255);
    assets.textures.push_back(make_texture(px.data(), 512, 512, true));
    MaterialData md; md.texture = 0; assets.materials.push_back(md);
    assets.meshes.push_back(make_box_mesh(1.f, 0.05f, 1.f, 0));   // 2 x 2 m, uv 0..1 per face
    Transform t; t.position[1] = 0;
    world.create(t, MeshRenderer{0, kNoAsset});
    cam = world.create(Transform{}, Camera{});
  }
  DrawList list(float dist) {
    Transform* t = world.get<Transform>(cam);
    t->position[0] = 0; t->position[1] = dist; t->position[2] = 0.001f;
    t->rotation[0] = -0.7071068f; t->rotation[1] = 0; t->rotation[2] = 0; t->rotation[3] = 0.7071068f;
    propagate_transforms(world);
    return build_draw_list(world, assets, cam, 16.f / 9.f);
  }
};

// `render(world, assets, camera, img)` renders one frame with a renderer built for `assets` (a fresh renderer per call is fine).
// Streams texture 0 of a scene up from its baseline while rendering; once settled the image must be identical to a render of a scene whose texture simply holds the same mips,
// and the baseline render must differ (the streaming really changed what the GPU samples).
using RenderFn = std::function<void(World&, SceneAssets&, Entity, std::vector<uint8_t>*)>;
// Renderers are kept per SceneAssets address, and a freed scene's address is handed to the next one: a test that caches renderers sets this to drop them, and the checks
// call scenes_released() once the scenes they made are gone (without it a new scene could meet a stale renderer, depending on where the allocator puts things).
inline std::function<void()>& scene_gone_hook() { static std::function<void()> h; return h; }
inline void scenes_released() { if (scene_gone_hook()) scene_gone_hook()(); }
inline void check_streamed_render(const RenderFn& render) {
  using namespace ignis::stream;
  TexScene s;
  const TextureData full = s.assets.textures[0];
  MemorySource src;
  for (uint32_t l = 0; l < full.mips.size(); ++l) src.set(100, l, full.mips[l]);
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
  Manager m(&src, o);
  TextureStreamer ts(&m);
  CHECK(ts.add(s.assets, 0, 100, 32));
  const float proj_scale = 240.f / (2.f * std::tan(0.5f * 1.0f));
  std::vector<uint8_t> baseline, streamed, ref;
  DrawList dl = s.list(3.f);
  render(s.world, s.assets, s.cam, &baseline);
  for (uint64_t f = 1; f < 12; ++f) { dl = s.list(3.f); ts.update(s.assets, dl, proj_scale, f); }
  const uint32_t level = ts.resident_level(0);
  CHECK(level < 4);
  render(s.world, s.assets, s.cam, &streamed);
  CHECK(baseline != streamed);
  TexScene r;
  r.list(3.f);  // places the camera
  TextureData& t = r.assets.textures[0];
  t.mips.erase(t.mips.begin(), t.mips.begin() + level);
  t.width = full.mip_width(level); t.height = full.mip_height(level);
  render(r.world, r.assets, r.cam, &ref);
  CHECK(ref == streamed);
}

// Same for mesh LODs: a sphere streamed up from its coarsest LOD must render exactly like a scene whose mesh simply is that LOD, and differ from the baseline render.
inline void check_streamed_mesh_render(const RenderFn& render) {
  using namespace ignis::stream;
  auto make = [] {
    struct S { World world; SceneAssets assets; Entity cam; };
    auto s = std::make_unique<S>();
    s->assets.materials.push_back(MaterialData{});
    s->assets.meshes.push_back(make_sphere_mesh(1.f, 48, 0));
    s->world.create(Transform{}, MeshRenderer{0, kNoAsset});
    s->cam = s->world.create(Transform{}, Camera{});
    s->world.get<Transform>(s->cam)->position[2] = 3.f;
    propagate_transforms(s->world);
    return s;
  };
  auto s = make();
  const MeshData full = s->assets.meshes[0];
  MemorySource src;
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
  Manager m(&src, o);
  MeshStreamer ms(&m);
  CHECK(ms.add(s->assets, 0, 7, 3, &src));
  const float proj_scale = 240.f / (2.f * std::tan(0.5f * 1.0f));
  std::vector<uint8_t> baseline, streamed, ref;
  render(s->world, s->assets, s->cam, &baseline);
  for (uint64_t f = 1; f < 12; ++f) { DrawList dl = build_draw_list(s->world, s->assets, s->cam, 320.f / 240.f); ms.update(s->assets, dl, proj_scale, f); }
  const uint32_t level = ms.resident_level(0);
  CHECK(level == 0);
  render(s->world, s->assets, s->cam, &streamed);
  CHECK(baseline != streamed);
  auto r = make();
  render(r->world, r->assets, r->cam, &ref);   // the untouched sphere is LOD 0
  CHECK(ref == streamed);
}

// Clustered meshes: a clusterized sphere streamed to what the camera needs must render exactly like the same sphere with its whole hierarchy resident, near and far.
inline void check_streamed_cluster_render(const RenderFn& render) {
  using namespace ignis::stream;
  auto make = [](float z) {
    struct S { World world; SceneAssets assets; Entity cam; };
    auto s = std::make_unique<S>();
    s->assets.materials.push_back(MaterialData{});
    s->assets.meshes.push_back(make_sphere_mesh(1.f, 80, 0));
    CHECK(cluster::clusterize(&s->assets.meshes[0]));
    s->world.create(Transform{}, MeshRenderer{0, kNoAsset});
    s->cam = s->world.create(Transform{}, Camera{});
    s->world.get<Transform>(s->cam)->position[2] = z;
    propagate_transforms(s->world);
    return s;
  };
  const float proj_scale = 240.f / (2.f * std::tan(0.5f * 1.0f));
  for (float z : {3.f, 14.f, 60.f}) {
    auto ref = make(z);
    std::vector<uint8_t> want, got, coarse;
    render(ref->world, ref->assets, ref->cam, &want);
    auto s = make(z);
    MemorySource src;
    ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
    Manager m(&src, o);
    MeshStreamer ms(&m);
    CHECK(ms.add(s->assets, 0, 11, 4, &src));
    const size_t base_clusters = s->assets.meshes[0].clusters.size();
    CHECK(base_clusters < ref->assets.meshes[0].clusters.size());
    render(s->world, s->assets, s->cam, &coarse);   // only the roots resident
    for (uint64_t f = 1; f < 14; ++f) { DrawList dl = build_draw_list(s->world, s->assets, s->cam, 320.f / 240.f); ms.update(s->assets, dl, proj_scale, f); }
    std::printf("clustered stream z=%.0f: resident level %u of %u, %zu of %zu clusters\n", z, ms.resident_level(0), ms.levels(0), s->assets.meshes[0].clusters.size(),
                ref->assets.meshes[0].clusters.size());
    render(s->world, s->assets, s->cam, &got);
    CHECK(got == want);
    if (z < 5.f) CHECK(coarse != want);   // the baseline alone is visibly coarser up close
    s.reset();
    ref.reset();
    scenes_released();
  }
}

