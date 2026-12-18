// Material graphs on the D3D12 backend (material_graph_checks.h). Exit code 77 = SKIP (no D3D12 device, or no DXC).
#include <cstdio>
#include <cstdlib>

#include "material_graph_checks.h"
#include "render/d3d12/d3d12_scene_renderer.h"
using namespace ignis;

int main() {
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 180;
  desc.prefer_warp = std::getenv("IGNIS_D3D12_WARP") != nullptr;
  std::string err;
  auto be = D3D12Backend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no resource binding tier 3\n"); return 77; }

  World world;
  DemoScene scene = make_demo_scene(world);
  propagate_transforms(world);
  int rc = 0;
  {
    D3D12SceneRenderer renderer(*be, scene.assets);
    auto render = [&] {
      for (int i = 0; i < 3; ++i) {
        CHECK(be->acquire());
        if (i == 2) be->request_readback();
        renderer.render(*be, world, scene.camera);
      }
      std::vector<uint8_t> px;
      uint32_t w = 0, h = 0;
      CHECK(be->read_back(px, w, h) && w == 320 && h == 180);
      return px;
    };
    GraphRendererInfo info{[&] { return renderer.material_graph_pipelines(); }, [&] { return renderer.material_graph_builds(); },
                           [&] { return renderer.material_graph_log(); }};
    rc = check_material_graphs(scene.assets, render, info);
  }
  if (rc == 0) std::puts("d3d12 material graph ok");
  return rc;
}
