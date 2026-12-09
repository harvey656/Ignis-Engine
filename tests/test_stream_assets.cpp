// Mesh LOD streaming and audio clip residency (stream/mesh_stream.h, stream/audio_stream.h). CPU only, inline manager.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "audio/engine.h"
#include "check.h"
#include "stream/audio_stream.h"
#include "stream/mesh_stream.h"
using namespace ignis;
using namespace ignis::stream;

namespace {
void test_lods() {
  MeshData sphere = make_sphere_mesh(1.f, 64, 0);   // ~8k triangles
  std::vector<MeshLod> lods;
  CHECK(build_mesh_lods(sphere, 4, &lods));
  CHECK(lods.size() >= 3);
  CHECK(lods[0].triangles() == sphere.indices.size() / 3);
  for (size_t i = 1; i < lods.size(); ++i) CHECK(lods[i].triangles() < lods[i - 1].triangles());
  for (const MeshLod& l : lods) {
    CHECK(l.ranges.size() == 2 && l.ranges[0] == 0 && l.ranges[1] == l.indices.size());
    for (uint32_t i : l.indices) CHECK(i < l.vertices.size());
    MeshLod back;
    CHECK(back.deserialize(l.serialize()) && back.indices == l.indices && back.vertices.size() == l.vertices.size());
  }
  // the coarse levels still cover the sphere: bounds stay close
  for (const MeshLod& l : lods) {
    float mx = 0;
    for (const Vertex& v : l.vertices) mx = std::max(mx, std::fabs(v.pos[1]));
    CHECK(mx > 0.9f);
  }
}

struct MeshScene {
  World world; SceneAssets assets; Entity cam;
  MeshScene() {
    assets.materials.push_back(MaterialData{});
    assets.meshes.push_back(make_sphere_mesh(1.f, 64, 0));
    world.create(Transform{}, MeshRenderer{0, kNoAsset});
    cam = world.create(Transform{}, Camera{});
  }
  DrawList list(float z) {
    world.get<Transform>(cam)->position[2] = z;
    propagate_transforms(world);
    return build_draw_list(world, assets, cam, 16.f / 9.f);
  }
};

void test_mesh_streamer() {
  MeshScene s;
  const size_t full_tris = s.assets.meshes[0].indices.size() / 3;
  MemorySource src;
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
  auto pol = std::make_shared<BudgetPolicy>(); pol->idle_frames = 100; o.policy = pol;
  Manager m(&src, o);
  MeshStreamer ms(&m);
  CHECK(ms.add(s.assets, 0, 5, 4, &src));
  const uint32_t levels = ms.levels(0);
  CHECK(levels >= 3);
  const size_t base_tris = s.assets.meshes[0].indices.size() / 3;
  CHECK(base_tris < full_tris / 8);                       // only the coarse LOD is in the assets
  const float proj_scale = 720.f / (2.f * std::tan(0.5f));
  uint64_t f = 1;
  auto run = [&](float z, int n) { bool any = false; for (int i = 0; i < n; ++i) { DrawList dl = s.list(z); any |= ms.update(s.assets, dl, proj_scale, f++); } return any; };
  const uint32_t rev0 = s.assets.meshes[0].revision;
  CHECK(run(2.5f, 12));                                    // close: full detail
  CHECK(ms.resident_level(0) == 0 && s.assets.meshes[0].indices.size() / 3 == full_tris);
  CHECK(s.assets.meshes[0].revision > rev0);
  CHECK(s.assets.meshes[0].submeshes[0].index_count == s.assets.meshes[0].indices.size());
  run(200.f, 5);
  CHECK(ms.wanted_level(0) >= 2);                          // far away it asks for little
  run(200.f, 200);                                         // and after the idle time gives the detail back
  CHECK(ms.resident_level(0) == levels - 1);
  CHECK(s.assets.meshes[0].indices.size() / 3 == base_tris);
  run(2.5f, 12);                                           // back close: full detail again, same geometry as before
  CHECK(s.assets.meshes[0].indices.size() / 3 == full_tris);
  // refused: skinned / clustered
  MeshData sk = make_sphere_mesh(1.f, 32, 0);
  sk.skin.resize(sk.vertices.size());
  std::vector<MeshLod> l;
  CHECK(!build_mesh_lods(sk, 3, &l));
}

void test_pack_roundtrip() {
  SceneAssets a;
  a.materials.push_back(MaterialData{});
  a.meshes.push_back(make_sphere_mesh(1.f, 48, 0));
  CHECK(write_mesh_pack("test_mesh.pak", a, {0}, 3, 10));
  PackSource p;
  CHECK(p.open("test_mesh.pak") && p.has(10) && p.level_count(10) >= 2);
  std::vector<MeshLod> lods;
  CHECK(build_mesh_lods(a.meshes[0], 3, &lods));
  std::vector<uint8_t> b;
  CHECK(p.load(10, 1, &b) && b == lods[1].serialize());
  std::remove("test_mesh.pak");
}

void test_audio() {
  const std::string path = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/mono22k.wav";
  audio::EngineConfig ec; ec.stream_thread = false;
  audio::Engine eng(ec);
  AudioFileSource src;
  ManagerOptions o; o.workers = 2;
  auto pol = std::make_shared<BudgetPolicy>(); pol->idle_frames = 30; o.policy = pol;
  Manager m(&src, o);
  AudioStreamer as(&m, &eng, &src);
  CHECK(as.add(1, path));
  CHECK(!as.add(2, path + ".missing"));
  auto streaming = as.clip(1);
  CHECK(streaming && streaming->streaming && !as.resident(1));
  // playable while only streamed
  audio::PlayParams pp; pp.clip = as.clip(1); pp.bus = "sfx";
  CHECK(eng.play(pp) != 0);
  uint64_t f = 1;
  for (int i = 0; i < 200 && !as.resident(1); ++i) { as.demand(1, 1.f); as.update(f++); m.wait_idle(); }
  CHECK(as.resident(1));
  auto decoded = as.clip(1);
  CHECK(decoded && !decoded->streaming && decoded->fmt.frames > 0 && decoded->data.size() == decoded->fmt.frames * decoded->fmt.channels);
  // same samples as the engine's own decode
  audio::Engine eng2(ec);
  auto ref = eng2.load_clip(path, nullptr, audio::StreamMode::Never);
  CHECK(ref && ref->data == decoded->data);
  audio::PlayParams p2; p2.clip = decoded; p2.bus = "sfx";
  CHECK(eng.play(p2) != 0);
  // idle: drops back to the streamed clip, the decoded one stays alive for its voice
  for (int i = 0; i < 100; ++i) as.update(f++);
  CHECK(!as.resident(1) && as.clip(1)->streaming);
  CHECK(decoded->data.size() > 0);
  CHECK(as.clip(99) == nullptr);
  eng.render_offline(4800);
}
}  // namespace

int main() {
  test_lods();
  test_mesh_streamer();
  test_pack_roundtrip();
  test_audio();
  std::printf("stream assets ok\n");
  return 0;
}
