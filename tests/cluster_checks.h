// Shared by the Vulkan and D3D12 cluster tests: a clustered sphere, and the checks of the GPU selection against the CPU reference (cluster::select_clusters).
#pragma once
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include "check.h"
#include "cluster/cluster.h"
#include "render/occlusion.h"
#include "render/scene_view.h"
#include "scene/transform.h"

namespace ignis {

inline MeshData cluster_test_sphere(int lon, int lat, float radius) {
  MeshData m;
  for (int j = 0; j <= lat; ++j)
    for (int i = 0; i <= lon; ++i) {
      const float t = 3.14159265f * float(j) / float(lat), a = 6.2831853f * float(i % lon) / float(lon);
      Vertex v{};
      v.normal[0] = std::sin(t) * std::cos(a); v.normal[1] = std::cos(t); v.normal[2] = std::sin(t) * std::sin(a);
      for (int k = 0; k < 3; ++k) v.pos[k] = v.normal[k] * radius;
      v.uv[0] = float(i) / float(lon); v.uv[1] = float(j) / float(lat);
      m.vertices.push_back(v);
    }
  for (int j = 0; j < lat; ++j)
    for (int i = 0; i < lon; ++i) {
      const uint32_t a = uint32_t(j * (lon + 1) + i), b = a + 1, c = a + uint32_t(lon + 1), d = c + 1;
      m.indices.insert(m.indices.end(), {a, b, c, b, d, c});
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  for (int k = 0; k < 3; ++k) { sm.bmin[k] = -radius; sm.bmax[k] = radius; }
  m.submeshes.push_back(sm);
  return m;
}

struct ClusterTestScene {
  World world;
  SceneAssets assets;
  Entity camera, wall, hidden, hidden_blend, sun;  // hidden: a plain box that the wall of the occlusion check covers
  cluster::ClusterMesh ref;  // the CPU hierarchy of the same sphere
  size_t full_tris = 0;
  ClusterTestScene() {
    MeshData sphere = cluster_test_sphere(96, 64, 10.f);  // 12288 triangles
    ref = cluster::build_cluster_mesh(sphere);
    CHECK(cluster::clusterize(&sphere));
    CHECK(sphere.clusters.size() == ref.clusters.size());
    full_tris = sphere.submeshes[0].index_count / 3;
    CHECK(full_tris == 12288);
    MaterialData mat;
    mat.base_color[0] = 0.9f; mat.base_color[1] = 0.5f; mat.base_color[2] = 0.2f;
    mat.unlit = true;
    MaterialData blend = mat;
    blend.alpha = MaterialAlpha::Blend;
    blend.base_color[3] = 0.5f;
    MaterialData lit = mat;   // unlit materials cast no shadows: the wall and the boxes use this one
    lit.unlit = false;
    assets.materials = {mat, blend, lit};
    assets.meshes.push_back(sphere);
    assets.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 0));  // 1: a unit box, the occluder of the occlusion check
    camera = world.create(Transform{}, Camera{});
    world.create(Transform{}, MeshRenderer{0, kNoAsset});
    Transform wt;
    wt.position[0] = 1e5f;  // parked far outside the view
    wall = world.create(wt, MeshRenderer{1, 2});
    hidden = world.create(wt, MeshRenderer{1, 2});
    hidden_blend = world.create(wt, MeshRenderer{1, 1});   // material 1: blended
    sun = world.create(Transform{}, Light{});               // travels along -z like the camera looks (the scene's materials are unlit: no visible effect)
  }
};

struct ClusterHarness {
  // renders one frame with the camera at (x, 0, z) (320 x 240, no shadows) and returns the stats + the picture
  std::function<SceneRenderStats(float z, float x, bool clusters, float px, std::vector<uint8_t>* img, OcclusionCuller* occ)> frame;
  std::function<void(bool)> hiz_two_phase;          // SceneRenderOptions::hiz_two_phase for the following frames (optional; needs gpu_hiz)
  std::function<std::vector<uint32_t>()> late;      // per job of the last frame: clusters the second Hi-Z phase rescued (optional)
  std::function<void(bool)> shadows;                // SceneRenderOptions::shadows for the following frames (optional)
  std::function<void(bool)> gpu_hiz;                // switches SceneRenderOptions::gpu_hiz for the following frames (optional)
  std::function<std::vector<uint32_t>()> selected;  // per cull job of the last frame: clusters chosen
};

inline void check_gpu_clusters(ClusterTestScene& sc, ClusterHarness& h) {
  const cluster::ClusterMesh& ref = sc.ref;
  const size_t full_tris = sc.full_tris;
  auto cpu_cut = [&](float z, float x, float px) {
    Transform* t = sc.world.get<Transform>(sc.camera);
    t->position[0] = x; t->position[2] = z;
    propagate_transforms(sc.world);
    ViewSpec vs;
    CHECK(view_from_camera(sc.world, sc.camera, 320.f / 240.f, &vs));
    const float scale = 0.5f * 240.f * vs.proj.at(1, 1);
    const float c[3] = {x, 0.f, z};
    std::vector<uint32_t> out;
    cluster::select_clusters(ref, c, scale, px, &out);
    return out;
  };
  auto tris_of = [&](const std::vector<uint32_t>& sel) { size_t n = 0; for (uint32_t i : sel) n += ref.clusters[i].index_count / 3; return n; };

  std::vector<uint8_t> plain, clustered;
  // near (threshold 0: the leaf level):  the picture equals the plain full-detail draw
  {
    h.frame(26.f, 0.f, false, 1.f, &plain, nullptr);
    const SceneRenderStats st = h.frame(26.f, 0.f, true, 0.f, &clustered, nullptr);
    CHECK(st.cluster_jobs == 1);
    const std::vector<uint32_t> sel = h.selected();
    CHECK(sel.size() == 1);
    const std::vector<uint32_t> cpu = cpu_cut(26.f, 0.f, 0.f);
    CHECK(cpu.size() == ref.leaf_clusters);
    std::printf("near: gpu %u clusters, cpu %zu (leaves %u)\n", sel[0], cpu.size(), ref.leaf_clusters);
    CHECK(sel[0] == cpu.size());
    size_t diff = 0;
    for (size_t i = 0; i < plain.size(); ++i) diff += plain[i] != clustered[i];
    std::printf("near: %zu differing bytes of %zu\n", diff, plain.size());
    CHECK(diff == 0);
  }
  // far: coarser clusters, same count as the CPU reference, and the silhouette still covers (almost) the same pixels
  for (float z : {150.f, 600.f, 900.f}) {
    h.frame(z, 0.f, false, 1.f, &plain, nullptr);
    h.frame(z, 0.f, true, 1.f, &clustered, nullptr);
    const std::vector<uint32_t> sel = h.selected();
    CHECK(!sel.empty());
    const std::vector<uint32_t> cpu = cpu_cut(z, 0.f, 1.f);
    std::printf("z=%.0f: gpu %u clusters, cpu %zu (%zu of %zu triangles)\n", z, sel[0], cpu.size(), tris_of(cpu), full_tris);
    CHECK(sel[0] == cpu.size());
    if (z >= 600.f) CHECK(tris_of(cpu) < full_tris);
    size_t bg_p = 0, bg_c = 0, diff = 0;  // pixels equal to the corner (background) colour
    for (size_t i = 0; i < plain.size(); i += 4) {
      bg_p += plain[i] == plain[0] && plain[i + 1] == plain[1];
      bg_c += clustered[i] == clustered[0] && clustered[i + 1] == clustered[1];
      diff += plain[i] != clustered[i] || plain[i + 1] != clustered[i + 1];
    }
    std::printf("      background pixels plain %zu, clustered %zu, differing %zu\n", bg_p, bg_c, diff);
    CHECK(std::llabs(long(bg_p) - long(bg_c)) <= 4 + long(plain.size() / 4 / 200));
  }
  // the camera far to the side, looking straight ahead: nothing is visible
  {
    h.frame(26.f, 400.f, true, 1.f, &clustered, nullptr);
    const std::vector<uint32_t> sel = h.selected();
    std::printf("offscreen: %zu jobs\n", sel.size());
    CHECK(sel.empty());  // the whole mesh failed the CPU bounds test: no draw, no job
  }
  // partly in view: the GPU drops the clusters outside the frustum but keeps the ones inside
  for (float x : {16.f, 22.f}) {
    h.frame(26.f, x, true, 0.f, &clustered, nullptr);
    const std::vector<uint32_t> sel = h.selected();
    std::printf("x=%.0f: gpu %u of %u clusters\n", x, sel.empty() ? 0u : sel[0], ref.leaf_clusters);
    CHECK(!sel.empty() && sel[0] > 0 && sel[0] < ref.leaf_clusters);
  }
  // occlusion: a wall in front of the left half of the sphere. The item as a whole stays visible; the GPU drops the clusters behind the wall, the picture does not change
  {
    Transform* wt = sc.world.get<Transform>(sc.wall);
    wt->position[0] = -12.f; wt->position[1] = 0.f; wt->position[2] = 14.f;
    wt->scale[0] = 24.f; wt->scale[1] = 60.f; wt->scale[2] = 1.f;
    propagate_transforms(sc.world);
    std::vector<uint8_t> with, without;
    h.frame(26.f, 0.f, true, 0.f, &without, nullptr);
    const std::vector<uint32_t> a = h.selected();
    SoftwareOcclusion occ;
    h.frame(26.f, 0.f, true, 0.f, &with, &occ);
    const std::vector<uint32_t> b = h.selected();
    std::printf("occlusion: %u -> %u clusters (%u occluders)\n", a.empty() ? 0u : a[0], b.empty() ? 0u : b[0], occ.stats().occluders);
    CHECK(!a.empty() && !b.empty() && b[0] < a[0] && occ.stats().occluders >= 1);
    CHECK(with == without);  // exactly the same picture
    // the same with the pyramid built on the GPU: the first frame has no history, the next ones drop the hidden clusters; still the same picture
    if (h.gpu_hiz) {
      h.gpu_hiz(true);
      std::vector<uint8_t> g0, g1, g2;
      h.frame(26.f, 0.f, true, 0.f, &g0, nullptr);
      const std::vector<uint32_t> c0 = h.selected();
      h.frame(26.f, 0.f, true, 0.f, &g1, nullptr);
      const std::vector<uint32_t> c1 = h.selected();
      h.frame(26.f, 0.f, true, 0.f, &g2, nullptr);
      const std::vector<uint32_t> c2 = h.selected();
      std::printf("gpu hi-z: %u (no history) -> %u -> %u clusters (cpu pyramid %u)\n", c0.empty() ? 0u : c0[0], c1.empty() ? 0u : c1[0], c2.empty() ? 0u : c2[0], b.empty() ? 0u : b[0]);
      CHECK(!c0.empty() && c0[0] == a[0]);
      CHECK(!c1.empty() && c1[0] < a[0] && c1[0] > 0 && c2[0] == c1[0]);
      CHECK(g0 == without && g1 == without && g2 == without);
      // whole items: the plain box behind the wall is one job with one synthetic cluster; the GPU drops it, the (visible) wall stays, the picture does not change
      {
        Transform* ht = sc.world.get<Transform>(sc.hidden);
        ht->position[0] = -10.f; ht->position[1] = 0.f; ht->position[2] = 5.f;
        ht->scale[0] = ht->scale[1] = ht->scale[2] = 2.f;
        propagate_transforms(sc.world);
        std::vector<uint8_t> i0, i1;
        SceneRenderStats steady;
        for (int i = 0; i < 3; ++i) steady = h.frame(26.f, 0.f, true, 0.f, &i1, nullptr);
        CHECK(steady.mesh_uploads == 0 && steady.mesh_upload_bytes == 0 && steady.sync_ms >= 0.f && steady.sync_ms < 1000.f);   // nothing is re-uploaded in a steady frame
        const std::vector<uint32_t> items = h.selected();
        h.gpu_hiz(false);
        h.frame(26.f, 0.f, true, 0.f, &i0, nullptr);
        h.gpu_hiz(true);
        uint32_t drawn = 0, jobs = uint32_t(items.size());
        for (size_t k = 1; k < items.size(); ++k) drawn += items[k];
        std::printf("whole items: %u item jobs, %u drawn; picture %s\n", jobs > 0 ? jobs - 1 : 0u, drawn, i0 == i1 ? "identical" : "DIFFERS");
        CHECK(jobs == 3 && drawn == 1);   // the sphere's job, then the wall (drawn) and the box (hidden)
        CHECK(i0 == i1);
        ht->position[0] = 1e5f;
        propagate_transforms(sc.world);
      }
      // blended items are occluded as well (they do not occlude anything themselves: no depth write)
      {
        Transform* bt = sc.world.get<Transform>(sc.hidden_blend);
        Transform* ht = sc.world.get<Transform>(sc.hidden);
        bt->position[0] = -8.f; bt->position[1] = 0.f; bt->position[2] = 3.f;
        bt->scale[0] = bt->scale[1] = bt->scale[2] = 2.f;
        ht->position[0] = -10.f; ht->position[1] = 0.f; ht->position[2] = 5.f;
        ht->scale[0] = ht->scale[1] = ht->scale[2] = 2.f;
        propagate_transforms(sc.world);
        std::vector<uint8_t> b0, b1;
        for (int i = 0; i < 3; ++i) h.frame(26.f, 0.f, true, 0.f, &b1, nullptr);
        const std::vector<uint32_t> jobs = h.selected();
        h.gpu_hiz(false);
        h.frame(26.f, 0.f, true, 0.f, &b0, nullptr);
        h.gpu_hiz(true);
        uint32_t zeros = 0;
        for (size_t k = 1; k < jobs.size(); ++k) zeros += jobs[k] == 0;
        std::printf("blended: %zu jobs, %u hidden; picture %s\n", jobs.size(), zeros, b0 == b1 ? "identical" : "DIFFERS");
        CHECK(jobs.size() == 4 && zeros == 2);   // sphere, wall, opaque box (hidden), blended box (hidden)
        CHECK(b0 == b1);
        ht->position[0] = 1e5f; bt->position[0] = 1e5f;
        propagate_transforms(sc.world);
      }
      // shadow casters: the sun looks along -z, so from the light the same box hides behind the same wall; the casters of each shadow cascade are tested against that cascade's
      // pyramid from the previous frame
      if (h.shadows) {
        Transform* ht = sc.world.get<Transform>(sc.hidden);
        ht->position[0] = -10.f; ht->position[1] = 0.f; ht->position[2] = 5.f;
        ht->scale[0] = ht->scale[1] = ht->scale[2] = 2.f;
        propagate_transforms(sc.world);
        auto zeros_of = [&](bool shadows) {
          h.shadows(shadows);
          std::vector<uint8_t> img;
          for (int i = 0; i < 4; ++i) h.frame(26.f, 0.f, true, 0.f, &img, nullptr);
          const std::vector<uint32_t> jobs = h.selected();
          uint32_t z = 0;
          for (uint32_t c : jobs) z += c == 0;
          return std::make_pair(z, jobs.size());
        };
        const auto off = zeros_of(false), on = zeros_of(true);
        std::printf("shadow casters: %u of %zu jobs empty without shadows, %u of %zu with\n", off.first, off.second, on.first, on.second);
        CHECK(on.second > off.second && on.first > off.first);   // caster jobs exist and the hidden box was dropped from at least one cascade
        std::vector<uint8_t> a, b;
        h.frame(26.f, 0.f, true, 0.f, &a, nullptr);
        h.gpu_hiz(false);
        h.frame(26.f, 0.f, true, 0.f, &b, nullptr);
        h.gpu_hiz(true);
        CHECK(a == b);
        h.shadows(false);
        ht->position[0] = 1e5f;
        propagate_transforms(sc.world);
      }
      // the camera moves: nothing visible may disappear (the pyramid is a frame old, so compare against a frame without it)
      std::vector<uint8_t> m1, m2;
      h.frame(24.f, 1.f, true, 0.f, &m1, nullptr);
      h.gpu_hiz(false);
      h.frame(24.f, 1.f, true, 0.f, &m2, nullptr);
      std::printf("gpu hi-z after a camera move: %s\n", m1 == m2 ? "identical" : "differs");
      CHECK(m1 == m2);
    }
    // two-phase: after a jump of the camera the clusters that were hidden a frame ago are tested again within the frame, so the picture is right at once
    if (h.gpu_hiz && h.hiz_two_phase && h.late) {
      struct Jump { float z, x; };
      bool rescued_any = false;
      for (const Jump j : {Jump{26.f, -30.f}, Jump{26.f, 30.f}, Jump{40.f, 0.f}, Jump{20.f, -8.f}}) {
        std::vector<uint8_t> exact, one, two, warm;
        uint32_t one_count = 0;
        h.gpu_hiz(false); h.hiz_two_phase(false);
        h.frame(j.z, j.x, true, 0.f, &exact, nullptr);
        for (int mode = 0; mode < 2; ++mode) {
          h.gpu_hiz(true); h.hiz_two_phase(mode == 1);
          for (int i = 0; i < 3; ++i) h.frame(26.f, 0.f, true, 0.f, &warm, nullptr);   // history: the wall hides the left half
          h.frame(j.z, j.x, true, 0.f, mode == 1 ? &two : &one, nullptr);
          if (mode == 0) { const std::vector<uint32_t> o = h.selected(); one_count = o.empty() ? 0u : o[0]; }
          if (mode == 1) {
            const std::vector<uint32_t> late = h.late(), total = h.selected();
            std::printf("two-phase jump (z %.0f, x %.0f): %u clusters drawn, %u of them rescued; picture %s (one-phase: %s)\n", j.z, j.x, total.empty() ? 0u : total[0],
                        late.empty() ? 0u : late[0], two == exact ? "exact" : "DIFFERS", one == exact ? "exact" : "differs");
            CHECK(!total.empty() && !late.empty() && total[0] == one_count + late[0]);   // the same first phase, plus what the second one brought back
            if (late[0] > 0) rescued_any = true;
          }
        }
        CHECK(two == exact);
      }
      CHECK(rescued_any);
      h.gpu_hiz(false); h.hiz_two_phase(false);
    }
    wt->position[0] = 1e5f;
    propagate_transforms(sc.world);
  }
  // a looser threshold picks fewer clusters, again like the CPU
  {
    h.frame(150.f, 0.f, true, 8.f, &clustered, nullptr);
    const std::vector<uint32_t> sel = h.selected();
    const std::vector<uint32_t> cpu = cpu_cut(150.f, 0.f, 8.f);
    std::printf("8 px: gpu %u clusters, cpu %zu\n", sel[0], cpu.size());
    CHECK(sel[0] == cpu.size());
  }
}

}  // namespace ignis
