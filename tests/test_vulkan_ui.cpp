// UI rendering on the Vulkan backend (see ui_checks.h). Exit code 77 = SKIP (no Vulkan 1.3 device). Set IGNIS_DUMP_DIR to also write a PNG.
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "png_write.h"
#include "render/vulkan/vk_ui_renderer.h"
#include "ui_checks.h"
using namespace ignis;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 480;
  desc.height = 270;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no descriptor indexing\n"); return 77; }
  std::printf("device: %s, validation layer: %s\n", be->device_name(), be->validation_active() ? "active" : "NOT active");
  auto font = ui::Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans.ttf", &err);
  CHECK(font);
  int shots = 0;
  {
    VkUiRenderer renderer(*be);
    UiRenderFn r;
    r.add_texture = [&](const uint8_t* p, uint32_t w, uint32_t h) { return renderer.add_texture(p, w, h); };
    r.render = [&](const ui::UiFrame& f, ui::GlyphAtlas& a) {
      const float clear[4] = {0, 0, 0, 1};
      for (int i = 0; i < 2; ++i) {   // two frames: ring buffers and frame-in-flight cycling
        CHECK(be->acquire());
        if (i == 1) be->request_readback();
        renderer.render(*be, f, a, clear);
      }
      std::vector<uint8_t> px;
      uint32_t w = 0, h = 0;
      CHECK(be->read_back(px, w, h) && w == 480 && h == 270);
      if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_ui_" + std::to_string(shots++) + ".png", px.data(), w, h);
      return px;
    };
    check_ui_render(r, font, 480, 270);
    be->wait_idle();
  }
  CHECK(be->validation_messages() == 0);
  std::puts("vulkan ui ok");
  return 0;
}
