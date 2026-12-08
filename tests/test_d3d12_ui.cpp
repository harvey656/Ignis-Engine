// D3D12 twin of test_vulkan_ui: the same pixel expectations (ui_checks.h) on the HLSL path. Exit code 77 = SKIP (no D3D12 device / no binding tier 3).
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "png_write.h"
#include "render/d3d12/d3d12_ui_renderer.h"
#include "ui_checks.h"
using namespace ignis;

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.width = 480;
  desc.height = 270;
  desc.prefer_warp = std::getenv("IGNIS_D3D12_WARP") != nullptr;
  std::string err;
  auto be = D3D12Backend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no resource binding tier 3\n"); return 77; }
  std::printf("adapter: %s, debug layer: %s\n", be->adapter_name(), be->validation_active() ? "active" : "NOT active");
  auto font = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans.ttf", &err);
  CHECK(font);
  int shots = 0;
  {
    D3D12UiRenderer renderer(*be);
    UiRenderFn r;
    r.add_texture = [&](const uint8_t* p, uint32_t w, uint32_t h) { return renderer.add_texture(p, w, h); };
    r.render = [&](const ui::UiFrame& f, ui::GlyphAtlas& a) {
      const float clear[4] = {0, 0, 0, 1};
      for (int i = 0; i < 3; ++i) {
        CHECK(be->acquire());
        if (i == 2) be->request_readback();
        renderer.render(*be, f, a, clear);
      }
      std::vector<uint8_t> px;
      uint32_t w = 0, h = 0;
      CHECK(be->read_back(px, w, h) && w == 480 && h == 270);
      if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/d3d12_ui_" + std::to_string(shots++) + ".png", px.data(), w, h);
      return px;
    };
    check_ui_render(r, font, 480, 270);
    be->wait_idle();
  }
  CHECK(be->validation_messages() == 0);
  std::puts("d3d12 ui ok");
  return 0;
}
