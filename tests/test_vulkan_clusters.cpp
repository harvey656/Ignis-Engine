// GPU-driven cluster rendering on Vulkan: the compute selection must pick the same cut as the CPU reference (cluster::select_clusters), nearby it must draw
// exactly what the plain path draws, far away it must draw fewer triangles, and offscreen clusters are culled. Exit code 77 = SKIP.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "cluster/cluster.h"
#include "render/vulkan/vk_scene_renderer.h"
using namespace ignis;

static MeshData make_sphere(int lon, int lat, float radius) {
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

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 240;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no descriptor indexing\n"); return 77; }
  if (!be->context().indirect_count_supported) { std::printf("SKIP: no drawIndirectCount\n"); return 77; }
  std::printf("device: %s\n", be->device_name());

  MeshData sphere = make_sphere(96, 64, 10.f);  // 12288 triangles
  const cluster::ClusterMesh ref = cluster::build_cluster_mesh(sphere);
  CHECK(cluster::clusterize(&sphere));
  CHECK(sphere.clusters.size() == ref.clusters.size());
  const size_t full_tris = sphere.submeshes[0].index_count / 3;
  CHECK(full_tris == 12288);

  World world;
  SceneAssets assets;
  MaterialData mat;
  mat.base_color[0] = 0.9f; mat.base_color[1] = 0.5f; mat.base_color[2] = 0.2f;
  mat.unlit = true;
  assets.materials = {mat};
  assets.meshes.push_back(sphere);
  Entity cam = world.create(Transform{}, Camera{});
  world.create(Transform{}, MeshRenderer{0, kNoAsset});
  VkSceneRenderer renderer(*be, assets);
  CHECK(renderer.gpu_clusters());
  renderer.set_cluster_readback(true);

  auto frame = [&](float z, float x, bool clusters, float px, std::vector<uint8_t>* img) {
    Transform* t = world.get<Transform>(cam);
    t->position[0] = x; t->position[2] = z;
    propagate_transforms(world);
    SceneRenderOptions opt;
    opt.clusters = clusters;
    opt.cluster_pixels = px;
    opt.shadows = false;
    CHECK(be->acquire());
    be->request_readback();
    SceneRenderStats st = renderer.render(*be, world, cam, opt);
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(*img, w, h));
    return st;
  };
  auto cpu_cut = [&](float z, float x, float px) {
    ViewSpec vs;
    CHECK(view_from_camera(world, cam, 320.f / 240.f, &vs));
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
    frame(26.f, 0.f, false, 1.f, &plain);
    const SceneRenderStats st = frame(26.f, 0.f, true, 0.f, &clustered);
    CHECK(st.cluster_jobs == 1);
    const std::vector<uint32_t> sel = renderer.cluster_selected();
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
    frame(z, 0.f, false, 1.f, &plain);
    frame(z, 0.f, true, 1.f, &clustered);
    const std::vector<uint32_t> sel = renderer.cluster_selected();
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
    frame(26.f, 400.f, true, 1.f, &clustered);
    const std::vector<uint32_t> sel = renderer.cluster_selected();
    std::printf("offscreen: %zu jobs\n", sel.size());
    CHECK(sel.empty());  // the whole mesh failed the CPU bounds test: no draw, no job
  }
  // partly in view: the GPU drops the clusters outside the frustum but keeps the ones inside
  for (float x : {16.f, 22.f}) {
    frame(26.f, x, true, 0.f, &clustered);
    const std::vector<uint32_t> sel = renderer.cluster_selected();
    std::printf("x=%.0f: gpu %u of %u clusters\n", x, sel.empty() ? 0u : sel[0], ref.leaf_clusters);
    CHECK(!sel.empty() && sel[0] > 0 && sel[0] < ref.leaf_clusters);
  }
  // a looser threshold picks fewer clusters, again like the CPU
  {
    frame(150.f, 0.f, true, 8.f, &clustered);
    const std::vector<uint32_t> sel = renderer.cluster_selected();
    const std::vector<uint32_t> cpu = cpu_cut(150.f, 0.f, 8.f);
    std::printf("8 px: gpu %u clusters, cpu %zu\n", sel[0], cpu.size());
    CHECK(sel[0] == cpu.size());
  }
  std::puts("vulkan clusters ok");
  return 0;
}
